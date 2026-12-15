# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""The mic level tester (Settings > Talk & listen > Mic test; docs/spec/radio-features.md 3.6; CONFIG_MIC_TEST).

test_mic_test_screen (no transmission): the Mic test row, found by its label (ui.row), opens screen=mictest. The tester
holds the receiver (mictest.state=2) and the mic's blocks arrive (mictest.running=1, mictest.blocks grows). BACK gives
the receiver back on the frequency and in the mode it had. The room's sound is metered; no level is asserted.

test_mic_test_speech (manual, -s): a person talks into the mic for about 5 s at a normal distance. The speech level
must leave the floor (mictest.speech_db above -96); the verdict and the levels are printed for the bring-up record."""
import time

import pytest

from rfoundry_hil import skip

MIC_TEST_ON = 2         # radio.h MIC_TEST_ON
VERDICTS = ("talk", "quiet", "good", "loud", "clip")    # dsp/mic_meter.h mic_verdict_t
ROW = "Mic test"


def _need(radio):
    if radio.view(["txmic"]).get("mictest.built") != "1":
        skip("not_built", "firmware without the mic tester (CONFIG_MIC_TEST)")
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    if radio.view(["link"]).get("ui.row") is None:
        skip("not_built", "firmware without the ui.row view key")


def _open(radio):
    """Settings > Talk & listen, then Down until the focused row is Mic test (OK is never pressed on another row)"""
    radio.go_home()
    for k in radio.menu_keys("talk"):
        radio.press(k, settle=0.4)
    for _ in range(40):
        if radio.view(["link"]).get("ui.row") == ROW:
            break
        radio.press("down", settle=0.4)
    else:
        radio.go_home()
        skip("state", f"no '{ROW}' row in Talk & listen (a translated UI?)")
    radio.press("ok")
    radio.wait_for(lambda v: v.get("ui.screen") == "mictest", 3, sections=("link",), what="Mic test open")


def _tester(radio):
    v = radio.view(["txmic"])
    return {k[len("mictest."):]: v[k] for k in v if k.startswith("mictest.")}


@pytest.mark.feature("mic_test")
@pytest.mark.needs_switch("MIC_TEST")
def test_mic_test_screen(radio):
    _need(radio)
    core = radio.core()
    hz, mode = core.get("rx_hz"), core.get("mode")
    _open(radio)
    try:
        radio.wait_for(lambda v: v.get("mictest.state") == str(MIC_TEST_ON) and v.get("mictest.running") == "1", 3,
                       sections=("txmic",), what="the tester holds the receiver, its stream running")
        first = int(_tester(radio)["blocks"])
        # Keep the live meter drawing long enough to catch a watchdog reset during Mic test.
        time.sleep(5.0)
        t = _tester(radio)
        # 50 blocks a second: a stalled stream stops the meter (the radio core's 200 ms stall check)
        assert int(t["blocks"]) - first >= 125, f"mic blocks didn't arrive: {t}"
        assert t["running"] == "1", f"the tester's stream stopped: {t}"
        assert 0 <= int(t["verdict"]) < len(VERDICTS)
    finally:
        radio.press("back")
    radio.wait_for(lambda v: v.get("mictest.state") == "0", 3, sections=("txmic",), what="the tester closed")
    radio.wait_for(lambda v: v.get("rx_hz") == hz and v.get("mode") == mode, 3,
                   what="the receiver back on its frequency and mode")
    radio.go_home()


@pytest.mark.feature("mic_test", owner="a person talks into the mic for 5 s")
@pytest.mark.needs_switch("MIC_TEST")
@pytest.mark.manual
def test_mic_test_speech(radio):
    _need(radio)
    _open(radio)
    try:
        radio.wait_for(lambda v: v.get("mictest.running") == "1", 3, sections=("txmic",), what="the tester running")
        input("\nTalk into the microphone at a normal distance for about 5 s, then press Enter: ")
        t = _tester(radio)
        print(f"\nmic test: verdict={VERDICTS[int(t['verdict'])]} speech={t['speech_db']} dBFS "
              f"peak={t['peak_db']} dBFS gain={t['gain_db']} dB clips={t['clips']}")
        assert int(t["speech_db"]) > -96, f"no speech heard: the mic doesn't reach the stream ({t})"
    finally:
        radio.press("back")
    radio.go_home()
