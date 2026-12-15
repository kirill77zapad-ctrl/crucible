# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 David Behnke
"""The debug link's view section numbers (docs/spec/debuglink.md 3.7): fixed, the same in the firmware and in
tools/rfoundry_debug.py. No radio: these run anywhere, and tools/ci.sh runs them."""
import os
import re
import struct

import pytest

from rfoundry_hil import ROOT  # first: puts tools/ on sys.path
from rfoundry_debug import DebugLink, GET_VIEW, VIEW_SECTIONS  # noqa: E402

# Crucible v0.9.0's complete map, kept apart from the firmware's table and the tool's list on purpose: those two
# can be reordered together, and this list makes a move a visible edit to a test. A host asks by number, so an entry
# here never moves, is never removed and is never renamed: a new section is appended, with the next number
PINNED = [
    "core", "channel", "dmr", "dmr_call", "dmr_stats", "hotspot", "link", "features", "dmr_data", "storage",
    "dmr_ext", "dmr_data_stats", "roam", "aprs", "aprs_set", "dmr_ip", "net", "snmp", "usrp", "sfr", "tasks",
    "crash", "watchdog", "reset", "air", "net_svc", "net_link", "cps", "board", "audio", "t3", "t3_svc",
    "t3_roam", "voice_cap", "t3_msg", "t3_ra", "p25", "p25_trunk", "nxdn", "dmr_tx_audio", "power", "ysf",
    "m17", "txmic", "scan", "dstar", "vprompt", "hotspot_air", "dmrip", "roam_extra",
]
RELEASED = list(PINNED)
# Added since: RadioFoundry's sections that Crucible hasn't released, at the next free number. RadioFoundry numbers
# them its own way (sensors is its 41); a host reads the names from the tool, never from RadioFoundry's numbers
PINNED += [
    "sensors",
    # Crucible's: the p25 section's parrot and voice path keys, so the p25 section stays under the reply's size
    "p25_parrot", "p25_voice",
]


def _read(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
        return f.read()


def _firmware():
    """The firmware's sections as {number: name}, from DL_VIEW_TABLE in debuglink.h"""
    h = _read("core/debuglink/debuglink.h")
    marker = "#define DL_VIEW_TABLE(X)"
    assert marker in h, "DL_VIEW_TABLE not found in debuglink.h"
    start = h.index(marker)
    body = h[start:h.index("\n\n", start)]
    body = re.sub(r"/\*.*?\*/", "", body)
    rows = re.findall(r"\bX\(([^)]*)\)", body)
    out = {}
    for row in rows:
        m = re.fullmatch(r"\s*(\w+)\s*,\s*(\d+)\s*,\s*\"(\w+)\"\s*", row)
        assert m, f"DL_VIEW_TABLE row not X(ID, decimal number, \"name\"): X({row})"
        assert m.group(1).lower() == m.group(3), f"dispatcher ID and wire name differ: X({row})"
        num = int(m.group(2))
        assert num not in out, f"two sections numbered {num}"
        out[num] = m.group(3)
    assert out, "DL_VIEW_TABLE not found in debuglink.h"
    return out


def test_numbers_are_contiguous():
    fw = _firmware()
    assert sorted(fw) == list(range(len(fw))), f"gaps in the section numbers: {sorted(fw)}"


def test_released_numbers_never_move():
    fw = _firmware()
    for num, name in enumerate(PINNED):
        assert fw.get(num) == name, f"section {num} is {fw.get(num)!r}, released as {name!r}: append new sections"


def test_new_sections_are_pinned():
    assert len(_firmware()) == len(PINNED), "a new section: append its name to PINNED here"


def test_tool_matches_firmware():
    fw = _firmware()
    assert VIEW_SECTIONS == [fw[i] for i in range(len(fw))], "tools/rfoundry_debug.py VIEW_SECTIONS differs"


@pytest.mark.parametrize("map_source", ["v0.9.0", "candidate"])
@pytest.mark.parametrize("pages", [False, True], ids=["whole-reply", "paged"])
def test_tool_reads_released_wire_sections(map_source, pages):
    names = RELEASED if map_source == "v0.9.0" else _firmware()
    link = DebugLink.__new__(DebugLink)
    requests = []

    def request(cmd, payload):
        assert cmd == GET_VIEW
        index = payload[0]
        requests.append(index)
        name = names[index]
        nxt = index + 1 if index + 1 < len(names) else 0xFF
        text = f"section={name}\n{name}.number={index}\n{name}.flag=1\n"
        if pages and len(payload) > 1:
            offset, limit = struct.unpack_from("<HH", payload, 1)
            assert limit == 64 and payload[5:] == b"power."
            if offset == 0:
                text = f"section={name}\n{name}.number={index}\nmore=16\n"
            else:
                assert offset == 16
                text = f"section={name}\n{name}.flag=1\n"
        return 0, struct.pack("<IB", 123, nxt) + text.encode("ascii")

    link.request = request
    assert link.view_section("power") == (123, 41, {"section": "power", "power.number": "40", "power.flag": "1"})
    assert link.view_prefix("power", "power.", limit=64) == {"power.number": "40", "power.flag": "1"}
    assert requests == [40] * (3 if pages else 2)
    requests.clear()
    merged = link.view()
    assert requests == list(range(len(names)))
    assert merged["dmr_tx_audio.number"] == "39" and merged["roam_extra.number"] == "49"
