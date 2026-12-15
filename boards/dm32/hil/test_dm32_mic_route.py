# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Check the microphone switch on the DM-32UV while Mic test records without RF."""
import pytest

from test_mic_test import _need, _open

GPIOB_DR = 0x14100000
MIC_PATH = 1 << 14  # PTB14, boards/dm32/pins.h. Low connects the mic to the codec.


@pytest.mark.feature("mic_test")
@pytest.mark.needs_switch("MIC_TEST")
def test_mic_test_routes_the_microphone(radio):
    _need(radio)
    try:
        _open(radio)
        radio.wait_for(lambda v: v.get("mictest.running") == "1", 3,
                       sections=("txmic",), what="mic test stream running")
        pins = int.from_bytes(radio.link.read_mem(GPIOB_DR, 4), "little")
        assert not (pins & MIC_PATH), "Mic test left the microphone on the analog FM path"
    finally:
        radio.go_home()
