# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 David Behnke
"""Copy memory channels to the VFO over the debug link without transmitting."""
from contextlib import contextmanager
from time import monotonic, sleep

import pytest

from rfoundry_debug import OP_VFO_COPY, RADIO
from rfoundry_hil import DebugLinkError, skip


def _channel(radio):
    v = radio.view(["core", "channel"])
    return {k: v.get(k) for k in ("mode", "rx_hz", "tx_hz", "ch.bw", "ch.rx_tone", "ch.tx_tone", "channel_number")}


def _find_channel(radio, mode, *, simplex=False):
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    try:
        return radio.find_channel(None, mode, simplex=simplex)
    except AssertionError:
        kind = " simplex" if simplex else ""
        skip("state", f"no{kind} {mode.upper()} channel in any zone")


def _has_detour(radio):
    try:
        return radio.view(["dmrip"]).get("dmrip.built") == "1"
    except DebugLinkError:
        return False


@contextmanager
def _copied_vfo(radio):
    # A detour holds settings writes and restores the original VFO, including any copied profile.
    link = radio.link
    if link.detour_status()["phase"] != "idle":
        skip("state", "another detour is active")
    link.detour_run(30, [(RADIO, bytes([OP_VFO_COPY]))])
    try:
        v = radio.wait_for(lambda v: v.get("vfo") == "1", what="the VFO opened")
        assert v["temporary"] == "0" and v["channel_number"] == "0"
        yield
    finally:
        if link.detour_status()["phase"] != "idle":
            link.detour_return()
        end = monotonic() + 5
        st = link.detour_status()
        while st["phase"] != "idle" and monotonic() < end:
            sleep(0.1)
            st = link.detour_status()
        assert st["phase"] == "idle" and st["last"]["restored"], st


@contextmanager
def _fm_copy_without_detour(radio):
    core = radio.core()
    if core.get("vfo_profile", "0") != "0":
        skip("state", "the VFO has a copied profile that this build cannot restore without a detour")
    if core.get("temporary") == "1":
        skip("state", "temporary channel settings need a detour")
    source = radio.view(["channel"])
    if source.get("ch.rx_only") == "1":
        skip("state", "copying this receive-only channel creates a profile that needs a detour to restore")
    channel = _channel(radio)
    if channel["rx_hz"] != channel["tx_hz"]:
        skip("state", "restoring a split frequency needs a detour")
    link = radio.link
    with radio.vfo_session():
        before = _channel(radio)
        if before["rx_hz"] != before["tx_hz"]:
            skip("state", "restoring the existing split VFO needs a detour")
        settings = radio.view(["channel"])
        if settings["ch.power"] != source["ch.power"] or settings["ch.sfr"] != "0,0" or source["ch.sfr"] != "0,0":
            skip("state", "restoring different VFO power or an SFR role needs a detour")
        radio.leave_vfo()
        try:
            link.vfo_copy()
            v = radio.wait_for(lambda v: v.get("vfo") == "1", what="the VFO opened")
            assert v["temporary"] == "0" and v["channel_number"] == "0"
            yield
        finally:
            if radio.core().get("vfo") != "1":
                link.vfo(True)
                radio.wait_for(lambda v: v.get("vfo") == "1", what="the VFO")
            link.bandwidth(before["ch.bw"] == "25k")
    radio.leave_vfo()


@pytest.mark.feature("vfo")
def test_copy_to_vfo(radio):
    if "VFO_FM" not in radio.features():
        skip("not_built", "built without the FM VFO")
    detour = _has_detour(radio)
    pos = _find_channel(radio, "fm", simplex=not detour)
    chan = _channel(radio)
    link = radio.link
    copied = _copied_vfo if detour else _fm_copy_without_detour
    with copied(radio):
        now = _channel(radio)
        del now["channel_number"]
        assert now == {k: chan[k] for k in now}
        with pytest.raises(DebugLinkError):
            link.vfo_copy()
        link.vfo(False)
        radio.wait_for(lambda v: v.get("vfo") == "0" and v.get("zone_pos") == str(pos), what="the channel again")
        assert _channel(radio) == chan
        link.vfo(True)
        radio.wait_for(lambda v: v.get("vfo") == "1", what="the VFO again")
        assert _channel(radio) == dict(now, channel_number="0")
    assert _channel(radio) == chan


@pytest.mark.feature("m17")
def test_copy_m17_to_vfo(radio):
    if radio.view(["m17"]).get("m17.built") != "1":
        skip("not_built", "built without M17")
    if not _has_detour(radio):
        skip("not_built", "detour support is needed to restore the original VFO")
    _find_channel(radio, "m17")
    chan = _channel(radio)
    before = radio.view(["m17"])
    assert before["m17.on"] == "1"
    with _copied_vfo(radio):
        now = _channel(radio)
        for key in ("mode", "rx_hz", "tx_hz"):
            assert now[key] == chan[key], key
        during = radio.view(["m17"])
        assert during["m17.on"] == "1"
        for key in ("m17.run.can", "m17.run.any", "m17.run.dst"):
            assert during[key] == before[key], key
    assert _channel(radio) == chan
