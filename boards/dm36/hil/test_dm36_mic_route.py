# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Mic test uses the digital microphone route without keying the DM-36."""
import pytest

from test_mic_test import _need, _open

GPIOB_DR = 0x14100000
MIC_PATH = 1 << 14  # PTB14, boards/dm36/pins.h. High selects the digital microphone route.


@pytest.mark.feature("mic_test")
@pytest.mark.needs_switch("MIC_TEST")
def test_mic_test_preserves_digital_mic_route(radio):
    _need(radio)
    try:
        _open(radio)
        radio.wait_for(lambda view: view.get("mictest.running") == "1", 3,
                       sections=("txmic",), what="mic test stream running")
        pins = int.from_bytes(radio.link.read_mem(GPIOB_DR, 4), "little")
        assert pins & MIC_PATH, "Mic test overrode the mode-selected digital microphone route"
    finally:
        radio.go_home()
