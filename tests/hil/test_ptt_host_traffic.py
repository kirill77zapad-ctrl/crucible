# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 David Behnke
"""Host traffic on the debug link never makes a PTT press, radio only, never transmits.

On radios whose PTT pin is also the programming cable's host-to-radio serial line, every 0 bit the host sends pulls
the pin low. The firmware ignores the pin while bytes arrive and for 50 ms after, and then needs it low for 20 ms
(drivers/input/sharedptt, docs/spec/gotchas.md 16.2). The test polls the radio in bursts whose gaps fall on both sides
of the 50 ms gate, the pattern that keyed a radio during PPP (2026-10-22, hardware-dm32.md 6.2), with some requests back to back. The
engine's PTT press count (`input.ptt_downs`) must not move and the radio must never show `tx`. TX inhibit is on for
the run (RAM, put back after), so a press, if one came, transmits nothing. On a radio with no shared pin the test
passes trivially, so it runs on every board.

The line-noise test drives a 3 kHz square wave through a local serial cable. It requires --mic-inject and
verifies the radio is idle with the RAM-only transmit block active before sending noise.
"""
import random
import time

import pytest

from rfoundry_hil import skip
from test_mic_uart_inject import resync

POLL_S = 30.0               # the owner's first gate check was 30 s of polling (hardware-db25d.md); the PPP
                            # failure made about one press a minute
GAP_MIN_S, GAP_MAX_S = 0.040, 0.120     # around the 50 ms gate
BACK_TO_BACK = 0.15         # share of requests sent with no gap
NOISE_BAUD = 6000           # 0x55: a 3 kHz square, exactly 30 cycles per 10 ms key scan
NOISE_S = 2.0               # per run: 10 s of it hung a radio (issue #878), 2.5 s never did
NOISE_RUNS = 8              # whether the scans land on the low half is chance (2 runs of 4 pressed before the fix)


def ptt_downs(radio):
    v = radio.view(["link"])
    if "input.ptt_downs" not in v:
        skip("not_built", "this build has no input.ptt_downs")
    return int(v["input.ptt_downs"])


def test_host_traffic_no_ptt(radio):
    before_inhibit = radio.view().get("set.tx_inhibit")
    if before_inhibit is None:
        skip("not_built", "this build has no set.tx_inhibit")
    radio.link.setting("tx_inhibit", 1)
    try:
        radio.log()                     # empty the ring
        downs = ptt_downs(radio)
        rnd = random.Random(126)
        polls, states = 0, set()
        end = time.monotonic() + POLL_S
        while time.monotonic() < end:
            states.add(radio.core().get("state"))
            polls += 1
            if rnd.random() >= BACK_TO_BACK:
                time.sleep(rnd.uniform(GAP_MIN_S, GAP_MAX_S))
        after = ptt_downs(radio)
        _, log = radio.log()
    finally:
        time.sleep(0.06)                # the radio request rate limit
        radio.link.setting("tx_inhibit", int(before_inhibit))
    print(f"\n{polls} polls in {POLL_S:g} s, input.ptt_downs {downs} -> {after}, states {sorted(map(str, states))}")
    presses = [line for line in log.splitlines() if "input: PTT down" in line]
    assert after == downs, f"{after - downs} PTT press(es) during host traffic alone: {presses}"
    assert "tx" not in states, states


@pytest.mark.feature("debuglink", optional=True)
def test_line_noise_no_ptt(radio, pytestconfig):
    if not pytestconfig.getoption("--mic-inject"):
        skip("opt_in", "drives a 3 kHz square wave on the serial line: run with --mic-inject")
    import serial

    port = str(radio.link.port)
    s = getattr(radio.link, "s", None)
    if "://" in port or not isinstance(s, serial.Serial):
        skip("bench", f"the radio is on {port}: the noise test requires the local serial device path")
    if not radio.tx_gate(False):
        skip("not_built", "the firmware has no RAM-only transmit block")
    core = radio.core()
    if core.get("txlim") != "block" or core.get("state") != "idle":
        skip("bench", "the radio must be idle and confirm its RAM-only transmit block")
    downs = ptt_downs(radio)
    burst = b"\x55" * int(NOISE_BAUD / 10 * NOISE_S)
    baud = s.baudrate
    for _ in range(NOISE_RUNS):
        core = radio.core()
        assert core.get("txlim") == "block" and core.get("state") == "idle", core
        time.sleep(0.1)                 # wait past the quiet gate after the last debug request
        try:
            s.baudrate = NOISE_BAUD
            s.write(burst)
            s.flush()
        finally:
            s.baudrate = baud
        time.sleep(0.3)
        resync(radio)
    core = radio.core()
    assert core.get("txlim") == "block" and core.get("state") == "idle", core
    after = ptt_downs(radio)
    print(f"\n{NOISE_RUNS} x {NOISE_S:g} s of 0x55 at {NOISE_BAUD} baud, input.ptt_downs {downs} -> {after}")
    assert after == downs, f"{after - downs} PTT press(es) from noise on the serial line alone"
