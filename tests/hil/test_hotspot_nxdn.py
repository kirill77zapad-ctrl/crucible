# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""The MMDVM hotspot's NXDN mode without transmitting (docs/spec/hotspot-nxdn.md): SET_CONFIG with NXDN alone, the
13-byte status with the NXDN space at offset 11 once NXDN holds the radio (the debug link's hsair.on: the hotspot screen
shows NXDN), SET_MODE 05, and back to DMR with a DMR-only SET_CONFIG. No SET_FREQ and no NXDN frame is sent, so the
radio's keying is never armed and nothing goes on air; --allow-rf is not needed."""
import time

import pytest

from rfoundry_hil import skip

from mmdvm_cmd import GET_STATUS, SET_CONFIG, SET_MODE


def config(modes):
    # A host's 23 bytes: simplex, the modes, TX delay 100 ms, state 00, CC 1, the levels 80, TX hang 5
    return bytes([0x80, modes, 0x0A, 0x00, 0x80, 0x80, 0x01, 0x00, 0x80, 0x80, 0x80, 0x80,
                  0x80, 0x80, 0x80, 0x80, 0x04, 0x80, 0x80, 0x05, 0x05, 0x80, 0x05])


@pytest.mark.feature("hotspot_nxdn")
def test_hotspot_nxdn_status(radio):
    if "HOTSPOT_NXDN" not in radio.features():
        skip("not_built", "built without the hotspot's NXDN mode")
    if "NXDN" not in radio.view(["hotspot_air"]).get("hsair.modes", "").split(","):
        skip("no_hw", "the board's air interface provider doesn't fit NXDN48")
    import mmdvm_probe
    with radio.released() as port:
        link = mmdvm_probe.Link(port, dtr=False)
        try:
            kind, f = link.request(SET_CONFIG, config(0x10))
            assert kind == "ack", f"SET_CONFIG modes 10: {kind} {f!r}"
            kind, f = link.request(SET_MODE, b"\x00")
            assert kind == "ack", f"SET_MODE 00: {kind} {f!r}"
            # Once NXDN holds the radio: still 13 bytes, offset 11 the NXDN space, no DMR space at offset 8
            space = 0
            for _ in range(8):
                kind, f = link.request(GET_STATUS, timeout=1.0)
                assert kind == "reply" and len(f) == 13, f"GET_STATUS: {kind} {f!r}"
                space = f[11]
                if space > 0 and f[8] == 0:
                    break
                time.sleep(0.25)
            assert space >= 2 and f[3] == 0x10 and f[4] == 0 and not (f[5] & 0x01), f"GET_STATUS: {f.hex()}"
            v = radio.view(["hotspot_air"])
            assert v.get("hsair.on") == "NXDN" and int(v.get("hsair.opens", "0")) >= 1, v
            kind, f = link.request(SET_MODE, b"\x05")
            assert kind == "ack", f"SET_MODE 05: {kind} {f!r}"
            kind, f = link.request(SET_CONFIG, config(0x02))
            assert kind == "ack", f"SET_CONFIG modes 02: {kind} {f!r}"
            for _ in range(8):
                kind, f = link.request(GET_STATUS, timeout=1.0)
                if kind == "reply" and len(f) == 13 and f[8] > 0:
                    break
                time.sleep(0.25)
            assert kind == "reply" and len(f) == 13 and f[8] > 0 and f[11] == 0, f"GET_STATUS: {kind} {f!r}"
            assert radio.view(["hotspot_air"]).get("hsair.on") == ""
        finally:
            link.s.close()
    radio.link.hotspot_exit()
    radio.wait_for(lambda x: x.get("hostlink") == "idle", 5, sections=("hotspot",), what="hotspot left")
    radio.wait_for(lambda x: x.get("hotspot") == "0", 5, what="radio core back from hotspot")
