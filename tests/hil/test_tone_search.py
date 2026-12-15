# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Receive tone search (docs/spec/radio-features.md 2.3; CONFIG_TONE_SEARCH, CAP_TONE_SEARCH).

test_tone_search_screen (no transmission): Tools > Tone search on an FM VFO opens screen=tonesearch; Search CTCSS
starts a search that waits for a carrier (tsearch=wait); BACK ends it (tsearch=idle) with the VFO's RX tone as it was.

test_tone_search_bench (rf, bench_service): the same search with the bench board's FM transmitter on --fm-mhz sending a
1 kHz tone with CTCSS 100.0 Hz, then a DCS search with D023N: each finds its tone (tsearch=found, tsearch.found) within
a few keys of the bench. Up to 4 keys each, since a key is under 10 s and DCS has 208 candidates."""
import pytest

from rfoundry_hil import skip
from hil_config import rig

BENCH_S = 8.0
PROGRAM = [{"kind": "tone", "hz": 1000, "s": BENCH_S, "level": 0.6}]


def _open(radio):
    """Tools > Tone search from Home"""
    radio.go_home()
    radio.press("ok")
    radio.press("6")
    for _ in range(20):
        if radio.view(["link"]).get("ui.row") == "Tone search":
            break
        radio.press("up")
    else:
        radio.go_home()
        skip("state", "no 'Tone search' row in Tools (a translated UI?)")
    radio.press("ok")
    radio.wait_for(lambda v: radio.screen() == "tonesearch", 3, what="Tone search open")


def _vfo_fm(radio, hz):
    radio.link.vfo_set(hz)
    radio.wait_for(lambda v: v.get("rx_hz") == str(hz) and v.get("mode") == "fm", what="VFO tuned")


def _need(radio):
    if "TONE_SEARCH" not in radio.features() or "VFO_FM" not in radio.features():
        skip("not_built", "built without tone search or the FM VFO")
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    if radio.core().get("tsearch") is None:
        skip("not_built", "firmware without the tsearch view key")


@pytest.mark.feature("tone_search")
@pytest.mark.needs_switch("TONE_SEARCH")
def test_tone_search_screen(radio, pytestconfig):
    _need(radio)
    mhz = rig(pytestconfig, "fm-mhz")
    hz = round(mhz * 1e6)
    radio.skip_out_of_band(hz)
    with radio.vfo_session():
        _vfo_fm(radio, hz)
        tone0 = radio.view(["channel"])["ch.rx_tone"]
        _open(radio)
        radio.press("ok")       # Search CTCSS
        radio.wait_for(lambda v: v.get("tsearch") in ("wait", "check"), 3, what="search started")
        radio.press("back")
        radio.wait_for(lambda v: v.get("tsearch") == "idle", 3, what="BACK ends the search")
        assert radio.view(["channel"])["ch.rx_tone"] == tone0
        radio.go_home()


@pytest.mark.feature("tone_search")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.needs_switch("TONE_SEARCH")
@pytest.mark.parametrize("row, sub, want", [
    (0, {"ctcss": 100.0}, "ctcss:1000"),
    (1, {"dcs": "023N"}, "dcs:19"),
], ids=["ctcss", "dcs"])
def test_tone_search_bench(radio, sdr_bench, pytestconfig, row, sub, want):
    _need(radio)
    mhz = rig(pytestconfig, "fm-mhz")
    hz = round(mhz * 1e6)
    radio.skip_out_of_band(hz)
    with radio.vfo_session():
        _vfo_fm(radio, hz)
        _open(radio)
        for _ in range(row):
            radio.press("down")
        radio.press("ok")
        radio.wait_for(lambda v: v.get("tsearch") == "wait", 3, what="search waits for a carrier")
        with sdr_bench.lease():
            for key in range(4):
                done = sdr_bench.fm_tx_start(mhz, PROGRAM, **sub).wait(BENCH_S + 5)
                v = radio.core()
                print(f"key {key + 1}: tsearch={v.get('tsearch')} found={v.get('tsearch.found')}; bench {done}")
                if v.get("tsearch") != "wait" and v.get("tsearch") != "check":
                    break
        v = radio.core()
        assert v.get("tsearch") == "found", f"{sub}: no tone found: {v.get('tsearch')}"
        assert v.get("tsearch.found") == want, f"{sub}: found {v.get('tsearch.found')}, want {want}"
        radio.go_home()
