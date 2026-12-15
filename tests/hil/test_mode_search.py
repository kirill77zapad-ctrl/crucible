# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Mode search (docs/spec/radio-features.md 2.4; CONFIG_MODE_SEARCH).

test_mode_search_screen (no transmission): Tools > Mode search in the VFO opens screen=modesearch; Start search runs
(msearch=run) and tries more than one mode; BACK ends it (msearch=idle) with the VFO's mode and frequency as they
were."""
import pytest

from rfoundry_hil import skip
from hil_config import rig


@pytest.mark.feature("mode_search")
@pytest.mark.needs_switch("MODE_SEARCH")
def test_mode_search_screen(radio, pytestconfig):
    if "MODE_SEARCH" not in radio.features() or "VFO_FM" not in radio.features():
        skip("not_built", "built without mode search or the FM VFO")
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    if radio.core().get("msearch") is None:
        skip("not_built", "firmware without the msearch view key")
    hz = round(rig(pytestconfig, "fm-mhz") * 1e6)
    radio.skip_out_of_band(hz)
    with radio.vfo_session():
        radio.link.vfo_set(hz)
        radio.wait_for(lambda v: v.get("rx_hz") == str(hz) and v.get("mode") == "fm", what="VFO tuned")
        radio.press("ok")
        radio.press("6")
        for _ in range(20):
            if radio.view(["link"]).get("ui.row") in ("Identify signal", "Mode search"):	# the older name too
                break
            radio.press("up")
        else:
            radio.go_home()
            skip("state", "no 'Identify signal' row in Tools (a translated UI?)")
        radio.press("ok")
        radio.wait_for(lambda v: radio.screen() == "modesearch", 3, what="Mode search open")
        radio.press("ok")       # Start search
        first = radio.wait_for(lambda v: v.get("msearch") == "run", 3, what="search started") or radio.core()
        radio.wait_for(lambda v: v.get("msearch") == "run" and v.get("msearch.mode") != first.get("msearch.mode"), 8,
                       what="another mode tried")
        radio.press("back")
        radio.wait_for(lambda v: v.get("msearch") == "idle" and v.get("mode") == "fm" and v.get("rx_hz") == str(hz), 3,
                       what="BACK ends the search, the VFO as it was")
        radio.go_home()
