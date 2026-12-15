# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""The MMDVM hotspot's D-STAR mode without transmitting (docs/spec/hotspot-dstar.md): SET_CONFIG with D-Star alone,
the 13-byte status with the D-Star space at offset 6 once D-Star holds the radio (the debug link's hsair.on: the
hotspot screen shows D-STAR), SET_MODE 01, and back to DMR with a DMR-only SET_CONFIG. No SET_FREQ and no D-Star header or frame is sent, so the
radio's keying is never armed and nothing goes on air; --allow-rf is not needed."""
import time

import pytest

from rfoundry_hil import skip

from mmdvm_cmd import GET_STATUS, SET_CONFIG, SET_MODE


def config(modes):
    # A host's 23 bytes: simplex, the modes, TX delay 100 ms, state 00, CC 1, the levels 80, TX hang 5
    return bytes([0x80, modes, 0x0A, 0x00, 0x80, 0x80, 0x01, 0x00, 0x80, 0x80, 0x80, 0x80,
                  0x80, 0x80, 0x80, 0x80, 0x04, 0x80, 0x80, 0x05, 0x05, 0x80, 0x05])


@pytest.mark.feature("hotspot_dstar")
def test_hotspot_dstar_status(radio):
    if "HOTSPOT_DSTAR" not in radio.features():
        skip("not_built", "built without the hotspot's D-STAR mode")
    if "D-STAR" not in radio.view(["hotspot_air"]).get("hsair.modes", "").split(","):
        skip("no_hw", "the board's air interface provider doesn't fit D-STAR, or its vocoder lends too little")
    import mmdvm_probe
    with radio.released() as port:
        link = mmdvm_probe.Link(port, dtr=False)
        try:
            kind, f = link.request(SET_CONFIG, config(0x01))
            assert kind == "ack", f"SET_CONFIG modes 01: {kind} {f!r}"
            kind, f = link.request(SET_MODE, b"\x00")
            assert kind == "ack", f"SET_MODE 00: {kind} {f!r}"
            # Once D-Star holds the radio: still 13 bytes, offset 6 the D-Star space, no DMR space at offset 8
            space = 0
            for _ in range(8):
                kind, f = link.request(GET_STATUS, timeout=1.0)
                assert kind == "reply" and len(f) == 13, f"GET_STATUS: {kind} {f!r}"
                space = f[6]
                if space > 0 and f[8] == 0:
                    break
                time.sleep(0.25)
            assert space >= 2 and f[3] == 0x01 and f[4] == 0 and not (f[5] & 0x01), f"GET_STATUS: {f.hex()}"
            v = radio.view(["hotspot_air"])
            assert v.get("hsair.on") == "D-STAR" and int(v.get("hsair.opens", "0")) >= 1, v
            kind, f = link.request(SET_MODE, b"\x01")
            assert kind == "ack", f"SET_MODE 01: {kind} {f!r}"
            kind, f = link.request(SET_CONFIG, config(0x02))
            assert kind == "ack", f"SET_CONFIG modes 02: {kind} {f!r}"
            for _ in range(8):
                kind, f = link.request(GET_STATUS, timeout=1.0)
                if kind == "reply" and len(f) == 13 and f[8] > 0:
                    break
                time.sleep(0.25)
            assert kind == "reply" and len(f) == 13 and f[8] > 0 and f[6] == 0, f"GET_STATUS: {kind} {f!r}"
            assert radio.view(["hotspot_air"]).get("hsair.on") == ""
        finally:
            link.s.close()
    radio.link.hotspot_exit()
    radio.wait_for(lambda x: x.get("hostlink") == "idle", 5, sections=("hotspot",), what="hotspot left")
    radio.wait_for(lambda x: x.get("hotspot") == "0", 5, what="radio core back from hotspot")
