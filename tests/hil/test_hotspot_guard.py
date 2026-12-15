# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""The hotspot's transmit guard (docs/spec/mmdvm-protocol.md 2.15) on the radio: its debug link keys hs.cooling,
hs.guard_trips, hs.guard_duty_trips and hs.duty_fill (debuglink.md, section 5).

test_hotspot_guard_keys: no RF. An MMDVM session with DMR (SET_CONFIG, SET_MODE idle; no SET_FREQ and no frame, so
the radio's keying is never armed). Pass: the four keys are there; hs.cooling is 0 or 1, hs.duty_fill 0-100, the
trip counters whole numbers; over a few idle seconds no trip counter moves and the bucket does not fill; GET_STATUS
agrees with hs.cooling (in a cool-down no space in any mode, else DMR slot space).

test_hotspot_guard_trip: radio_tx (--allow-rf), at the lowest power on --dmr-freq, into a dummy load: it transmits for
the board's longest key-up (180 s unless the board sets its own) and a little more. The host sends one DMR group call
and keeps it fed, each voice burst as GET_STATUS shows slot space, until the guard cuts the key-up off. Pass: within
TRIP_WAIT_S hs.guard_trips rises by one; hs.cooling is 1; GET_STATUS shows no space in any mode and a host voice
burst is NAKed with 2 (wrong mode); hs.duty_fill is above 0; the cool-down ends (hs.cooling 0) within COOL_WAIT_S and
GET_STATUS shows DMR space again. The key-up's length and the bucket are printed for the board's hardware page."""
import struct
import time

import pytest

from rfoundry_hil import as_int, skip
from hil_config import rig

from mmdvm_cmd import GET_VERSION, GET_STATUS, SET_CONFIG, SET_MODE, SET_FREQ, DMR_DATA2
NAK_WRONG_MODE = 2
SYNC_AUDIO, SYNC_DATA = 0x20, 0x40
DT_VOICE_LC_HEADER = 1
GUARD_KEYS = ("hs.cooling", "hs.guard_trips", "hs.guard_duty_trips", "hs.duty_fill")
TRIP_WAIT_S = 420.0             # the default 180 s key-up with room for a board's longer one
COOL_WAIT_S = 120.0             # 20 s by default, and until the bucket is half empty
SRC_ID, TG = 9990001, 9


def config(cc=1):
    # simplex, DMR alone, TX delay 100 ms, CC, the levels 128
    return bytes([0x80, 0x02, 10, 2, 128, 128, cc, 0, 128, 0, 128, 0, 0, 128, 128] + [0] * 8)


def freq(hz, rf_level):
    return bytes([0]) + struct.pack("<II", hz, hz) + bytes([rf_level]) + struct.pack("<I", hz)


def guard(radio):
    v = radio.view(["hotspot"])
    return {k: v.get(k) for k in GUARD_KEYS}


def _need(radio):
    if "HOTSPOT" not in radio.features():
        skip("not_built", "built without the hotspot")
    g = guard(radio)
    if any(x is None for x in g.values()):
        skip("not_built", "firmware without the transmit guard's view keys")
    return g


def _check_sane(g):
    assert g["hs.cooling"] in ("0", "1"), g
    assert 0 <= as_int(g["hs.duty_fill"], -1) <= 100, g
    assert as_int(g["hs.guard_trips"]) is not None and as_int(g["hs.guard_duty_trips"]) is not None, g


def _status(link):
    kind, st = link.request(GET_STATUS, timeout=1.0)
    assert kind == "reply" and len(st) >= 13, f"GET_STATUS: {kind} {st!r}"
    return st


def _no_space(st):
    return not any(st[6:13])


def frame(cmd, payload):
    return bytes([0xE0, len(payload) + 3, cmd]) + bytes(payload)


@pytest.mark.feature("hotspot")
def test_hotspot_guard_keys(radio):
    _need(radio)
    radio.go_home()
    import mmdvm_probe
    with radio.released() as port:
        link = mmdvm_probe.Link(port, dtr=False)
        try:
            assert link.request(GET_VERSION, timeout=2.0)[0] == "reply"
            assert link.request(SET_CONFIG, config())[0] == "ack"
            assert link.request(SET_MODE, b"\x00")[0] == "ack"
            g0 = guard(radio)
            _check_sane(g0)
            time.sleep(3.0)
            st = _status(link)
            g1 = guard(radio)
            _check_sane(g1)
        finally:
            link.s.close()
    radio.link.hotspot_exit()
    radio.wait_for(lambda v: v.get("hostlink") == "idle", 5, sections=("hotspot",), what="hotspot left")
    print(f"\nguard: {g1}")
    assert g1["hs.guard_trips"] == g0["hs.guard_trips"] and g1["hs.guard_duty_trips"] == g0["hs.guard_duty_trips"], \
        (g0, g1)
    assert as_int(g1["hs.duty_fill"]) <= as_int(g0["hs.duty_fill"]), f"the bucket filled while idle: {g0} {g1}"
    if g1["hs.cooling"] == "1":
        assert _no_space(st), f"in a cool-down GET_STATUS still shows space: {st.hex()}"
    else:
        assert st[8] > 0, f"no DMR slot space outside a cool-down: {st.hex()}"


def _call_bursts(cc):
    """The voice LC header, then voice bursts A-F for ever: (control byte, 33-byte burst). The hotspot takes the
    header's LC and each voice burst's payload on unchecked (hotspot_net_frame): the voice need not be speech"""
    import dmr_burst            # tools/bench, on the path rfoundry_hil sets
    lc = bytes([0x00, 0x00, 0x00]) + TG.to_bytes(3, "big") + SRC_ID.to_bytes(3, "big")
    yield SYNC_DATA | DT_VOICE_LC_HEADER, dmr_burst.burst(lc + bytes(3), DT_VOICE_LC_HEADER, cc)
    n = 0
    while True:
        i = n % 6
        yield (SYNC_AUDIO if i == 0 else i), bytes((n * 7 + k) & 0xFF for k in range(33))
        n += 1


@pytest.mark.feature("hotspot")
@pytest.mark.radio_tx
@pytest.mark.needs_switch("HOTSPOT")
def test_hotspot_guard_trip(radio, pytestconfig):
    _need(radio)
    import mmdvm_probe
    hz = round(rig(pytestconfig, "dmr-freq") * 1e6)
    radio.go_home()
    radio.find_channel(hz, "dmr")
    radio.lowest_power()
    rf_level = radio.hotspot_rf_level()
    g0 = guard(radio)
    _check_sane(g0)
    if g0["hs.cooling"] == "1":
        skip("state", "the guard is in a cool-down already")
    trips0 = as_int(g0["hs.guard_trips"])
    with radio.released() as port:
        link = mmdvm_probe.Link(port, dtr=False)
        try:
            assert link.request(GET_VERSION, timeout=2.0)[0] == "reply"
            assert link.request(SET_CONFIG, config())[0] == "ack"
            assert link.request(SET_FREQ, freq(hz, rf_level))[0] == "ack"
            assert link.request(SET_MODE, b"\x02")[0] == "ack"
            bursts = _call_bursts(1)
            t0 = time.monotonic()
            tripped = None
            g = g0
            while time.monotonic() - t0 < TRIP_WAIT_S:
                st = _status(link)
                for _ in range(st[8]):
                    c, b = next(bursts)
                    link.s.write(frame(DMR_DATA2, bytes([c]) + b))
                if time.monotonic() - t0 > 5.0:
                    g = guard(radio)
                    if as_int(g["hs.guard_trips"]) > trips0:
                        tripped = time.monotonic() - t0
                        break
                time.sleep(0.2)
            assert tripped is not None, f"no guard trip after {TRIP_WAIT_S:.0f} s of one key-up: {g}"
            print(f"\nguard: cut off after {tripped:.0f} s; {g}")
            assert g["hs.cooling"] == "1" and as_int(g["hs.duty_fill"]) > 0, g
            st = _status(link)
            assert _no_space(st), f"in the cool-down GET_STATUS still shows space: {st.hex()}"
            c, b = next(bursts)
            kind, f = link.request(DMR_DATA2, bytes([c]) + b)
            assert kind == "nak" and f[4] == NAK_WRONG_MODE, f"a voice burst in the cool-down: {kind} {f!r}"
            t1 = time.monotonic()
            while time.monotonic() - t1 < COOL_WAIT_S and guard(radio)["hs.cooling"] == "1":
                time.sleep(1.0)
            g = guard(radio)
            print(f"guard: cool-down {time.monotonic() - t1:.0f} s; {g}")
            assert g["hs.cooling"] == "0", f"still cooling after {COOL_WAIT_S:.0f} s: {g}"
            st = _status(link)
            assert st[8] > 0, f"no DMR slot space after the cool-down: {st.hex()}"
        finally:
            link.request(SET_MODE, b"\x00")
            link.s.close()
    radio.link.hotspot_exit()
    radio.wait_for(lambda v: v.get("hostlink") == "idle", 5, sections=("hotspot",), what="hotspot left")
