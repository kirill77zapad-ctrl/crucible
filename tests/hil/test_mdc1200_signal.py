# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""mdc1200.py, the HIL tests' MDC-1200 bursts and finder, on synthetic audio: no radio and no bench, tools/ci.sh runs
them. The frames are the firmware's (core/mdc/mdc1200.c, as tests/host/mdc1200Test.c builds them)."""
import numpy as np

import mdc1200

RATE = 16000        # the bench board's FM audio stream


def test_frames_match_the_firmware():
    assert mdc1200.frame(op=1, arg=0x80, unit=0x0644).hex() == "5555555555555507092a446f869b26320a8f261b202316b40484"
    assert mdc1200.frame(op=1, arg=0x00, unit=0xBEEF).hex() == "5555555555555507092a446f92860a011a893c353e20388e3096"


def test_audio_length_and_tones():
    x = mdc1200.audio(1, 0x80, 0x0644, RATE)
    assert len(x) == round(208 * RATE / 1200)
    # the preamble alternates, so every bit changes: 1800 Hz, a cycle and a half a bit
    pre = x[:round(56 * RATE / 1200)]
    crossings = np.count_nonzero(np.diff(np.signbit(pre)))
    assert abs(crossings - 3 * 56) <= 2


def _channel(burst, at_s, noise, seed=1):
    rng = np.random.default_rng(seed)
    x = np.zeros(RATE * 2)
    i = round(at_s * RATE)
    x[i:i + len(burst)] += burst
    t = np.arange(len(x)) / RATE
    return 2000.0 * x + 300.0 * np.sin(2 * np.pi * 67.0 * t) + rng.normal(0.0, noise, len(x))


def test_found_where_it_is():
    burst = mdc1200.audio(1, 0x80, 0x0644, RATE)
    (f,) = mdc1200.find(_channel(burst, 0.4, 300.0), RATE, 1, 0x80, 0x0644)
    assert abs(f["t_s"] - 0.4) <= 0.002 and f["match"] > 0.65


def test_inverted_audio_is_found():
    burst = mdc1200.audio(1, 0x00, 0xBEEF, RATE)
    assert len(mdc1200.find(-_channel(burst, 0.9, 300.0), RATE, 1, 0x00, 0xBEEF)) == 1


def test_another_id_or_argument_is_not():
    burst = mdc1200.audio(1, 0x80, 0x0644, RATE)
    x = _channel(burst, 0.4, 300.0)
    assert mdc1200.find(x, RATE, 1, 0x80, 0x0645) == []
    assert mdc1200.find(x, RATE, 1, 0x00, 0x0644) == []


def test_two_bursts_and_silence():
    a = mdc1200.audio(1, 0x80, 0x0644, RATE)
    x = _channel(a, 0.1, 300.0) + _channel(a, 1.5, 0.0, seed=2) - 300.0 * np.sin(
        2 * np.pi * 67.0 * np.arange(RATE * 2) / RATE)
    assert [round(f["t_s"], 1) for f in mdc1200.find(x, RATE, 1, 0x80, 0x0644)] == [0.1, 1.5]
    assert mdc1200.find(np.random.default_rng(3).normal(0, 300.0, RATE * 2), RATE, 1, 0x80, 0x0644) == []
