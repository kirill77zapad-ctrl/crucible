# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Transmit power tuning on the radio (hal/hal_pa_tune.h, docs/spec/debuglink.md 3.31): the description and each band's
values read back whole, the factory rows rising at every point, the view key agreeing; then one own value stored, read
back and removed, with the radio's own values put back as they were. Nothing transmits: the tuning sector is the only
thing written, and only the drive of a later transmission would change."""
import struct

import pytest

from rfoundry_debug import DebugLinkError, PATUNE, PATUNE_OP_INFO, PATUNE_OP_LEVEL_INFO, PATUNE_OP_SLOT_LIST, parse_kv
import rfoundry_hil


def info(radio):
    try:
        return radio.link.patune_info()
    except DebugLinkError as e:
        if e.status in (1, 4):
            rfoundry_hil.skip("not_built", "no power tuning on this radio or build (CONFIG_PA_TUNE, board.pa_tune)")
        raise


@pytest.mark.feature("pa_tune")
def test_pa_tune_reads(radio):
    d = info(radio)
    assert d["unit"] and d["rows"] and d["levels"] > 0 and d["bands"], d
    saved = [point for i, point in enumerate(d["guided"])
             if radio.link.patune_guided_get(i, d["levels"])["saved"]]
    view = radio.view(["board"]).get("board.patune", "")
    states = view.split("/") if view else []
    for b, band in enumerate(d["bands"]):
        assert band["hz"] == sorted(band["hz"]) and 0 < band["min"] < band["max"], band
        v = radio.link.patune_get(b, d)
        ordered = [r for r in range(len(d["rows"])) if r not in d["unordered"] and r not in band["unused"]]
        presets = [d["rows"][r] for r in d["unordered"]]
        for p in range(len(band["hz"])):
            col = [v["factory"][r][p] for r in ordered]
            assert None not in col and col == sorted(col) and len(set(col)) == len(col), (band["name"], p, col)
            for r in range(len(d["rows"])):
                o = v["own"][r][p]
                assert o is None or band["min"] <= o <= band["max"], (band["name"], r, p, o)
            drives = [v["levels"][lv][p] for lv in range(d["levels"])]
            assert None not in drives and drives == sorted(drives), (band["name"], p, drives)
            if presets == ["-L", "L", "M", "H", "H+"] and not any(
                    slot["low"] <= band["hz"][p] <= slot["high"] for slot in saved):
                expected = []
                for row, preset in zip(ordered, d["unordered"][1:4]):
                    assert v["factory"][row][p] == v["factory"][preset][p]
                    own = None if band["ignored"] else v["own"][preset][p] or v["own"][row][p]
                    expected.append(16 * (v["factory"][row][p] if own is None else own))
                low = None if band["ignored"] else v["own"][d["unordered"][0]][p]
                high = None if band["ignored"] else v["own"][d["unordered"][-1]][p]
                assert drives == [expected[0] if low is None else 16 * low, *expected,
                                  expected[-1] if high is None else 16 * high]
        if b < len(states):
            own = any(o is not None for row in v["own"] for o in row)
            want = "ignored" if band["ignored"] else "own" if own else "factory"
            assert states[b] == want, (band["name"], view)


@pytest.mark.feature("pa_tune")
def test_pa_tune_guided_reads(radio):
    """Read the advertised ranges and active profiles without staging a trial or writing flash."""
    d = info(radio)
    if not d["guided"]:
        rfoundry_hil.skip("not_built", "the board does not offer guided power calibration")
    for i, slot in enumerate(d["guided"]):
        live = radio.link.patune_guided_get(i, d["levels"])
        assert slot["low"] <= live["hz"] <= slot["high"]
        if live["saved"]:
            assert all(0 < step <= live["max"] for step in live["steps"])
            assert live["steps"] == sorted(live["steps"])
        else:
            assert live["hz"] == slot["hz"]
        outside = radio.link.patune_guided_get(i, d["levels"], slot["high"] + 10)
        assert outside["max"] == 0 and not outside["saved"]


@pytest.mark.feature("pa_level_guide")
def test_pa_level_guide_reads(radio):
    """Check advertised levels and aliases without arming a trial or writing settings."""
    try:
        _, data = radio.link.request(PATUNE, bytes([PATUNE_OP_LEVEL_INFO]))
    except DebugLinkError as e:
        if e.status in (1, 4):
            rfoundry_hil.skip("not_built", "no exact-frequency power calibration on this radio")
        raise
    values = parse_kv(data.decode("ascii", "replace"))
    count = int(values["levels"])
    assert 0 < count <= 8 and int(values["pulse_ms"]) == 2000
    for index in range(count):
        base, low, high, saved, name = values[f"level.{index}"].split("|")
        alias = int(values.get(f"alias.{index}", index))
        assert name and 0 <= alias <= index
        if alias != index:
            assert int(saved) == 0
        elif int(base):
            assert 0 < int(low) <= int(base) <= int(high)


@pytest.mark.feature("pa_level_guide")
def test_pa_slots_read(radio):
    """Read the advertised slots and compare the tuned preset with the level view. Nothing is written."""
    try:
        _, data = radio.link.request(PATUNE, bytes([PATUNE_OP_INFO]))
    except DebugLinkError as e:
        if e.status in (1, 4):
            rfoundry_hil.skip("not_built", "no power tuning on this radio")
        raise
    info_values = parse_kv(data.decode("ascii", "replace"))
    if info_values.get("patune.level_slots") != "1":
        rfoundry_hil.skip("not_built", "this firmware does not list the exact-frequency slots")
    _, data = radio.link.request(PATUNE, bytes([PATUNE_OP_SLOT_LIST]))
    assert len(data) == 60
    slots = list(struct.iter_unpack("<I8H", data))
    occupied = [hz for hz, *drives in slots if hz]
    assert len(occupied) == len(set(occupied))
    assert all(bool(hz) == any(drives) for hz, *drives in slots)

    _, data = radio.link.request(PATUNE, bytes([PATUNE_OP_LEVEL_INFO]))
    values = parse_kv(data.decode("ascii", "replace"))
    count = int(values["levels"])
    hz = int(values["hz"])
    expected = next((steps for freq, *steps in slots if freq and freq == hz), [0] * 8)
    for index in range(count):
        saved = int(values[f"level.{index}"].split("|")[3])
        assert saved == expected[index]


@pytest.mark.feature("pa_tune")
def test_pa_tune_set_and_back(radio):
    """One own value (the top row at the first point, one step down), read back; the refusals; then the band's own
    values as they were. A step down only lowers the drive, and nothing keys"""
    d = info(radio)
    before = radio.link.patune_get(0, d)
    flat = [o for row in before["own"] for o in row]
    points = len(d["bands"][0]["hz"])
    top = max(r for r in range(len(d["rows"])) if r not in d["unordered"] and r not in d["bands"][0]["unused"])
    cur = before["own"][top][0] if before["own"][top][0] is not None else before["factory"][top][0]
    trial = list(flat)
    trial[top * points] = cur - 1
    try:
        radio.link.patune_set(0, trial, len(d["rows"]))
        after = radio.link.patune_get(0, d)
        assert after["own"][top][0] == cur - 1 and after["factory"] == before["factory"]
        assert after["levels"][-1][0] <= before["levels"][-1][0]
        bad = list(flat)
        bad[0] = d["bands"][0]["max"] + 1
        with pytest.raises(DebugLinkError) as e:
            radio.link.patune_set(0, bad, len(d["rows"]))
        assert e.value.status == 2
        assert radio.link.patune_get(0, d)["own"][top][0] == cur - 1     # nothing stored
    finally:
        if d["guided"] or any(o is not None for o in flat):
            radio.link.patune_set(0, flat, len(d["rows"]))
        elif not any(o is not None for b in range(1, len(d["bands"])) for row in radio.link.patune_get(b, d)["own"]
                     for o in row):
            radio.link.patune_clear()
        else:
            radio.link.patune_set(0, flat, len(d["rows"]))
    assert radio.link.patune_get(0, d)["own"] == before["own"]
