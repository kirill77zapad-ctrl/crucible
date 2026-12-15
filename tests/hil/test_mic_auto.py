# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Mic input auto (docs/spec/radio-features.md 3.6, Mic input; CONFIG_MIC_AUTO). Nothing transmits; no setting is written.

test_mic_auto_view: the micauto view keys are there and sane: the step in force inside HAL_MIC_INPUT_MIN..MAX, the
counters numbers. On a board without a mic input step the loop is never in force (micauto.on=0). micauto.fm says
whether the board reads its FM mic; without it, micauto.fm_reads stays 0.

test_mic_auto_reset_asks: My radio > Reset mic level opens screen=micreset on No; OK there leaves the step as it was.

The loop itself (a clip steps down, quiet speech climbs to about -25 dBFS, FM readings arrive in FM transmit) needs a
transmission: Dave's radio checks (features.toml manual)."""
import pytest

from rfoundry_hil import skip

STEP_MIN, STEP_MAX = -7, 8      # hal_radio.h HAL_MIC_INPUT_MIN, HAL_MIC_INPUT_MAX
ROW = "Reset mic level"


def _need(radio):
    if "MIC_AUTO" not in radio.features():
        skip("not_built", "built without Mic input auto (CONFIG_MIC_AUTO)")
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    if radio.view(["txmic"]).get("micauto.built") != "1":
        skip("not_built", "firmware without the micauto view keys")


def _loop(radio):
    v = radio.view(["txmic"])
    return {k[len("micauto."):]: v[k] for k in v if k.startswith("micauto.")}


@pytest.mark.feature("mic_auto")
@pytest.mark.needs_switch("MIC_AUTO")
def test_mic_auto_view(radio):
    _need(radio)
    a = _loop(radio)
    assert a.get("on") in ("0", "1"), a
    assert STEP_MIN <= int(a["step"]) <= STEP_MAX, f"step out of range: {a}"
    assert -96 <= int(a["avg_db"]) <= 0, a
    assert int(a["clips"]) >= 0 and int(a["changes"]) >= 0, a
    if "fm" in a:                       # firmware with the FM reading (hal_radio_t.fm_mic_level)
        assert a["fm"] in ("0", "1") and int(a["fm_reads"]) >= 0, a
        if a["fm"] == "0":
            assert a["fm_reads"] == "0", f"FM readings without the board's hook: {a}"


@pytest.mark.feature("mic_auto")
@pytest.mark.needs_switch("MIC_AUTO")
def test_mic_auto_reset_asks(radio):
    _need(radio)
    if radio.view(["link"]).get("ui.row") is None:
        skip("not_built", "firmware without the ui.row view key")
    before = _loop(radio)["step"]
    for k in radio.menu_keys("my radio"):
        radio.press(k)
    for _ in range(40):
        if radio.view(["link"]).get("ui.row") == ROW:
            break
        radio.press("down")
    else:
        radio.go_home()
        skip("state", f"no '{ROW}' row in My radio (a translated UI?)")
    try:
        radio.press("ok")
        v = radio.wait_for(lambda v: v.get("ui.screen") == "micreset", 3, sections=("link",), what="the confirmation")
        assert v.get("ui.row") == "No, keep it", f"the confirmation must start on No: {v.get('ui.row')}"
        radio.press("ok")
        radio.wait_for(lambda v: v.get("ui.screen") == "group", 3, sections=("link",), what="back in My radio")
        assert _loop(radio)["step"] == before, "No changed the learned step"
    finally:
        radio.go_home()
