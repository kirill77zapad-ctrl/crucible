# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""The key function count the radio reports (VERSION keys=, docs/spec/debuglink.md; docs/spec/ui.md 3.1) against what
the Codeplug Editor offers (site/static/js/codeplug/keys.js FUNCTIONS). The editor offers a key only the functions
below keys=, so a count that is off hides a function or offers one the radio reads as Default. Nothing is written.

The tree is the one the firmware was built from: run it on a radio with this tree's build."""
import re
from pathlib import Path

import pytest

from rfoundry_hil import skip

ROOT = Path(__file__).resolve().parents[2]
KEYASSIGN_H = ROOT / "core/input/keyassign.h"
KEYS_JS = ROOT / "site/static/js/codeplug/keys.js"


def keyfn_count():
    """KEYFN_COUNT: its place in keyassign.h's enum"""
    text = KEYASSIGN_H.read_text()
    body = re.search(r"enum\s*\{([^}]*KEYFN_COUNT[^}]*)\}", text).group(1)
    names = re.findall(r"^\s*(KEYFN_\w+)\s*[,=]?", body, re.M)
    return names.index("KEYFN_COUNT")


def editor_ids():
    return [int(i) for i in re.findall(r"\{\s*id:\s*(\d+)\s*,", KEYS_JS.read_text())]


def test_tree_counts_agree():
    """Off the radio: the editor's table lists every function keyassign.h has (the retired 9 and 10 aside)."""
    count, ids = keyfn_count(), editor_ids()
    assert sorted(ids) == [i for i in range(count) if i not in (9, 10)], (count, sorted(ids))


@pytest.mark.feature("key_assign")
@pytest.mark.needs_switch("KEY_ASSIGN")
def test_version_keys(radio):
    if "KEY_ASSIGN" not in radio.features():
        skip("not_built", "built without CONFIG_KEY_ASSIGN: VERSION sends no keys=")
    keys = radio.version().get("keys")
    if keys is None:
        skip("not_built", "firmware before VERSION keys= (the editor then offers 0.8.0's 29)")
    count, ids = keyfn_count(), editor_ids()
    assert int(keys) == count, f"VERSION keys={keys}, this tree's KEYFN_COUNT is {count}: is the radio on this build?"
    hidden = [i for i in ids if i >= int(keys)]
    assert not hidden, f"the editor would hide functions {hidden} from this radio"
    press = radio.view(["link"]).get("key.first.press")
    if press is not None:
        assert int(press) < int(keys), f"the first side key holds function {press}, past keys={keys}"
