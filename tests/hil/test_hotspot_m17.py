# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Henri Lavikainen OH6HL
# Copyright (c) 2026 David Behnke
"""The MMDVM hotspot's M17 mode without transmitting (docs/spec/hotspot-m17.md): the version marker, SET_CONFIG with
M17 alone, the 14-byte status with the M17 space once M17 holds the radio (the debug link's hsair.on: the hotspot screen
shows M17), and back to DMR with a DMR-only SET_CONFIG. On an idle channel, noise doesn't go up as M17
frames. No SET_FREQ and no M17 frame is sent, so the radio's keying is never armed and
nothing goes on air; --allow-rf is not needed."""
import time

import pytest

from rfoundry_hil import skip

from mmdvm_cmd import GET_VERSION, GET_STATUS, SET_CONFIG, SET_MODE


def config(modes):
    # A host's 23 bytes: simplex, the modes, TX delay 100 ms, state 00, CC 1, M17 level 80 and TX hang 5 at 21 and 22
    return bytes([0x80, modes, 0x0A, 0x00, 0x80, 0x80, 0x01, 0x00, 0x80, 0x80, 0x80, 0x80,
                  0x80, 0x80, 0x80, 0x80, 0x04, 0x80, 0x80, 0x05, 0x05, 0x80, 0x05])


@pytest.mark.feature("hotspot_m17")
def test_hotspot_m17_status(radio):
    if "HOTSPOT_M17" not in radio.features():
        skip("not_built", "built without the hotspot's M17 mode")
    if "M17" not in radio.view(["hotspot_air"]).get("hsair.modes", "").split(","):
        skip("no_hw", "the board's air interface provider doesn't fit M17")
    import mmdvm_probe
    with radio.released() as port:
        link = mmdvm_probe.Link(port, dtr=False)
        try:
            kind, f = link.request(GET_VERSION, timeout=2.0)
            assert kind == "reply" and b"v1.6." in f, f"GET_VERSION: {kind} {f!r}"
            assert b" ModeOffsets" not in f and b" Lights" not in f, f
            kind, f = link.request(SET_CONFIG, config(0x40))
            assert kind == "ack", f"SET_CONFIG modes 40: {kind} {f!r}"
            kind, f = link.request(SET_MODE, b"\x00")
            assert kind == "ack", f"SET_MODE 00: {kind} {f!r}"
            # Once M17 holds the radio: 14 bytes, offset 13 the M17 space, no DMR space at offset 8
            space = 0
            for _ in range(8):
                kind, f = link.request(GET_STATUS, timeout=1.0)
                assert kind == "reply" and len(f) == 14, f"GET_STATUS: {kind} {f!r}"
                space = f[13]
                if space > 0 and f[8] == 0:
                    break
                time.sleep(0.25)
            assert space >= 2 and f[3] == 0x40 and f[4] == 0 and not (f[5] & 0x01), f"GET_STATUS: {f.hex()}"
            # M17 holds the radio, and the hotspot screen shows M17 (section hotspot_air)
            v = radio.view(["hotspot_air"])
            assert v.get("hsair.on") == "M17" and int(v.get("hsair.opens", "0")) >= 1, v
            # SET_MODE 07 taken, then DMR alone gives the radio back: 13 bytes again
            kind, f = link.request(SET_MODE, b"\x07")
            assert kind == "ack", f"SET_MODE 07: {kind} {f!r}"
            kind, f = link.request(SET_CONFIG, config(0x02))
            assert kind == "ack", f"SET_CONFIG modes 02: {kind} {f!r}"
            for _ in range(8):
                kind, f = link.request(GET_STATUS, timeout=1.0)
                if kind == "reply" and len(f) == 13 and f[8] > 0:
                    break
                time.sleep(0.25)
            assert kind == "reply" and len(f) == 13 and f[8] > 0, f"GET_STATUS: {kind} {f!r}"
            assert radio.view(["hotspot_air"]).get("hsair.on") == ""
        finally:
            link.s.close()
    radio.link.hotspot_exit()
    radio.wait_for(lambda x: x.get("hostlink") == "idle", 5, sections=("hotspot",), what="hotspot left")
    radio.wait_for(lambda x: x.get("hotspot") == "0", 5, what="radio core back from hotspot")


@pytest.mark.feature("hotspot_m17")
def test_hotspot_m17_idle_quiet(radio):
    """M17 alone on an idle channel, nothing transmitted: noise must not go up as M17 frames. Before the receiver's
    lock rules (docs/spec/hotspot-m17.md 6) the radio sent about 160 M17_PACKET and flywheel frames a minute here.
    Listens on the frequency the radio is on (no SET_FREQ): run it where nobody transmits M17."""
    if "HOTSPOT_M17" not in radio.features():
        skip("not_built", "built without the hotspot's M17 mode")
    if "M17" not in radio.view(["hotspot_air"]).get("hsair.modes", "").split(","):
        skip("no_hw", "the board's air interface provider doesn't fit M17")
    import mmdvm_probe
    seen = {}
    with radio.released() as port:
        link = mmdvm_probe.Link(port, dtr=False)
        try:
            kind, f = link.request(GET_VERSION, timeout=2.0)
            assert kind == "reply", f"GET_VERSION: {kind} {f!r}"
            assert link.request(SET_CONFIG, config(0x40))[0] == "ack"
            assert link.request(SET_MODE, b"\x00")[0] == "ack"
            end = time.monotonic() + 30.0
            while time.monotonic() < end:
                link.s.write(mmdvm_probe.frame(GET_STATUS))      # a host polls every 250 ms
                stop = time.monotonic() + 0.25
                while time.monotonic() < stop:
                    f = link.read_frame(stop - time.monotonic())
                    if f is not None and 0x45 <= f[2] <= 0x49:
                        seen[f[2]] = seen.get(f[2], 0) + 1
            v = radio.view(["hotspot_air"])
            print(f"M17 frames up in 30 s: {seen}, late entries dropped: {v.get('hsm17.rx_unconfirmed')}")
            assert v.get("hsair.on") == "M17", v
        finally:
            link.s.close()
    radio.link.hotspot_exit()
    radio.wait_for(lambda x: x.get("hostlink") == "idle", 5, sections=("hotspot",), what="hotspot left")
    radio.wait_for(lambda x: x.get("hotspot") == "0", 5, what="radio core back from hotspot")
    # No packet frame ever (a packet transmission starts with an LSF); a chance late entry now and then at most
    assert seen.get(0x47, 0) == 0, seen
    assert seen.get(0x46, 0) + seen.get(0x45, 0) <= 8, seen
