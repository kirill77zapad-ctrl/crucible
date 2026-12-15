# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke

"""Acoustic DTMF qualification with the internal keypad and microphone.

Use --manual -s --allow-rf --allow-service-stop and the rig's FM frequency.
For each channel width, send two keypad 5s with the programming cable out,
first in quiet and then with a steady acoustic 1 kHz tone at the microphone.
Both overs must decode 55 over one unbroken carrier. Digit peak deviation
must be 300–2500 Hz at 12.5 kHz or 300–5000 Hz at 25 kHz, with received twist
from -8 to +4 dB. The 1 kHz amplitude must reach 300 PCM counts before,
between, and after the digits. During either digit it must be no more than
one quarter of the lowest of those three amplitudes (at least 12 dB down).
Repeat the paired baseline and candidate runs on both bands and RF setups.
"""
import numpy as np
import pytest

from hil_config import rig
from rfoundry_hil import diag_lines, find, skip
from test_fm_tx import fm_vfo, set_fm  # noqa: F401 (fm_vfo is a fixture)
from test_mic_gain import wait_link

STIMULUS_HZ = 1000
CAPTURE_S = 20


def _stimulus_level(samples, sample_rate, start, end):
    """Measure the acoustic stimulus separately from digit 5 (770 and 1336 Hz)."""
    start += 0.08
    end -= 0.08
    assert end - start >= 0.18, "hold PTT and each digit longer, with a longer gap"
    pcm = samples[round(start * sample_rate):round(end * sample_rate)]
    assert len(pcm) >= 0.17 * sample_rate, "FM audio stream did not cover the keyed segment"
    window = np.hanning(len(pcm))
    carrier = np.exp(-2j * np.pi * STIMULUS_HZ * np.arange(len(pcm)) / sample_rate)
    return float(2 * abs(np.dot(pcm * window, carrier)) / sum(window))


def _manual_over(radio, sdr_bench, mhz, bw, stimulus):
    with sdr_bench.lease():
        job = sdr_bench.fm_over_start(mhz, CAPTURE_S, bw_khz=bw, audio=True, dtmf=True)
        print(f"GO ({CAPTURE_S} s). Unplug the programming cable. {stimulus} Hold PTT for about one second, "
              "hold 5 for one second, wait one second, hold 5 again for one second, wait one second, "
              "and release PTT. Reconnect the cable.", flush=True)
        try:
            report = sdr_bench.fm_over_result(job)
        finally:
            wait_link(radio)
    assert len(report["spans"]) == 1, f"expected a continuous FM carrier: {report['spans']}"
    assert "".join(d[0] for d in report["dtmf"]) == "55", report["dtmf"]
    for digit, start, end, deviation, twist, received_twist in report["dtmf"]:
        assert 300 <= deviation <= (2500 if bw == 12.5 else 5000), (digit, deviation)
        assert -8 <= received_twist <= 4, (digit, twist, received_twist)
        print(f"{digit} {end - start:.3f} s, {deviation} Hz peak, twist {twist:.1f} dB "
              f"({received_twist:.1f} dB after de-emphasis)")
    stream = next((s for s in (job.header or {}).get("streams", []) if s.get("name") == "audio"), None)
    if not stream or not stream.get("rate"):
        skip("bench", "the bench board did not report the FM audio sample rate")
    return report, np.frombuffer(bytes(job.pcm["audio"]), dtype="<i2"), float(stream["rate"])


@pytest.mark.feature("dtmf", owner="unplug the programming cable and send two 5 digits from the keypad, "
                                   "once in quiet and once with a steady acoustic 1 kHz tone")
@pytest.mark.manual
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
def test_fm_tx_dtmf_microphone_route(fm_vfo, sdr_bench, pytestconfig):
    if "DTMF" not in fm_vfo.features():
        skip("not_built", "built without DTMF")
    print(f"firmware {fm_vfo.version()}, board diagnostics {find(diag_lines(fm_vfo), 'flash ')}")
    mhz = rig(pytestconfig, "fm-mhz")
    for wide in (False, True):
        bw = 25 if wide else 12.5
        set_fm(fm_vfo, wide, "none", 0)
        _manual_over(fm_vfo, sdr_bench, mhz, bw, "Keep the room quiet.")
        report, samples, rate = _manual_over(fm_vfo, sdr_bench, mhz, bw,
                                              "Play a steady 1 kHz tone at the internal microphone throughout.")
        _, first_start, first_end, *_ = report["dtmf"][0]
        _, last_start, last_end, *_ = report["dtmf"][1]
        start, end = report["spans"][0][:2]
        before = _stimulus_level(samples, rate, start, first_start)
        between = _stimulus_level(samples, rate, first_end, last_start)
        after = _stimulus_level(samples, rate, last_end, end)
        during = max(_stimulus_level(samples, rate, first_start, first_end),
                     _stimulus_level(samples, rate, last_start, last_end))
        print(f"{bw:g} kHz, 1 kHz PCM amplitudes before/during/between/after: "
              f"{before:.1f}/{during:.1f}/{between:.1f}/{after:.1f}")
        voice = min(before, between, after)
        assert voice >= 300, "acoustic stimulus missing before, between or after digits"
        assert during <= voice / 4, "acoustic stimulus reached FM transmit during a digit"
