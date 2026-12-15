# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""DMR talkgroups on a channel (Crucible ADR 010; docs/spec/ui.md, docs/spec/dmr-voice.md). The first side key is set
in Settings > Keys and put back after each test (key.first.press).

test_tg_keys_step: on the first DMR channel whose talkgroup list has two or more entries (its talkgroup, then its RX
group list), Next talkgroup steps the talk target through the list for now (dmr.target_manual 1) and wraps to the
channel's talkgroup (target_manual 0). Back on Home ends a target chosen for now. Prev talkgroup from the channel's
talkgroup goes to the list's last entry. Radio only; nothing transmits.

test_call_back_toggle: the bench sends a call the channel at --dmr-freq plays. Call back targets it for now; a second
press returns to the channel's talkgroup (ADR 010 D4). The bench transmits, so it needs --allow-rf; the radio does not.

The inverted talkgroup line and the call screen's hint need eyes: Dave's checks (features.toml manual)."""
import time

import pytest

from rfoundry_hil import skip
from test_dmr_audio_smoke import dmr_channel
from test_fm_tx import set_first_side_key

KEYFN_CALL_BACK, KEYFN_TG_NEXT, KEYFN_TG_PREV = 12, 29, 30   # core/input/keyassign.h, docs/spec/ui.md 3.1
MAX_CHANNELS = 64       # DMR channels tried for a talkgroup list before the test skips


def _need(radio, function):
    for feature in ("DMR", "KEY_ASSIGN", "UI_SETTINGS"):
        if feature not in radio.features():
            skip("not_built", f"built without CONFIG_{feature}")
    v = radio.view(["link"])
    if "key.first.bit" not in v:
        skip("not_built", "no key.first view (an older firmware, or no assignable key)")
    keys = radio.version().get("keys")
    if keys is None or int(keys) <= function:
        skip("not_built", f"firmware without key function {function} (VERSION keys={keys})")
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    return int(v["key.first.bit"]), int(v["key.first.press"])


def _target(radio):
    d = radio.view(["dmr"])
    return d.get("dmr.target_id"), d.get("dmr.target_private"), d.get("dmr.target_manual")


def _tap(radio, bit):
    before = _target(radio)
    radio.link.keys_mask(1 << bit, 100)
    radio.link.wait_keys_idle()
    try:
        return radio.wait_for(lambda v: (v.get("dmr.target_id"), v.get("dmr.target_private"),
                                         v.get("dmr.target_manual")) != before, 1.5, sections=("dmr",),
                              what="the talk target changed")
    except AssertionError:
        return None


def _channel_with_list(radio, bit):
    """Select the first DMR channel where Next talkgroup chooses a target for now, and put it back on the channel's
    talkgroup. Skips (state) when no channel has a list of two or more."""
    L = radio.link
    radio.leave_vfo()
    tried = 0
    count = int(radio.core().get("zone_count") or 1)
    for zone in range(count):
        L.zone(zone)
        radio.wait_for(lambda v: v.get("zone_index") == str(zone), what=f"zone {zone}")
        for pos in range(int(radio.core().get("zone_size") or 0)):
            L.zone_pos(pos)
            v = radio.wait_for(lambda x: x.get("zone_pos") == str(pos), what=f"position {pos}")
            if v.get("mode") != "dmr":
                continue
            radio.go_home()
            if _tap(radio, bit) and _target(radio)[2] == "1":
                radio.press("back")         # Back on Home ends the target chosen for now
                radio.wait_for(lambda x: x.get("dmr.target_manual") == "0", 1.5, sections=("dmr",),
                               what="Back ended the target for now")
                return
            tried += 1
            if tried >= MAX_CHANNELS:
                break
    skip("state", f"no DMR channel with an RX group list of a second talkgroup in {tried} DMR channels")


@pytest.mark.feature("dmr_talkgroups")
@pytest.mark.needs_switch("DMR")
def test_tg_keys_step(radio):
    bit, saved = _need(radio, KEYFN_TG_PREV)
    try:
        set_first_side_key(radio, KEYFN_TG_NEXT)
        _channel_with_list(radio, bit)
        default = _target(radio)
        assert default[2] == "0", f"the channel's talkgroup is not a target for now: {default}"
        seen = []
        for _ in range(MAX_CHANNELS):
            assert _tap(radio, bit), f"Next talkgroup changed nothing after {seen}"
            t = _target(radio)
            if t[2] == "0":
                break
            assert t[:2] not in seen, f"Next talkgroup came back to {t[:2]} before the wrap: {seen}"
            seen.append(t[:2])
        else:
            raise AssertionError(f"Next talkgroup never wrapped to the channel's talkgroup: {seen}")
        assert seen, "the list had no second talkgroup"
        assert _target(radio)[:2] == default[:2], f"the wrap did not return to the channel's talkgroup {default}"
        print(f"channel talkgroup {default[:2]}, list {seen}")

        assert _tap(radio, bit) and _target(radio)[:2] == seen[0]
        radio.press("back")
        radio.wait_for(lambda v: v.get("dmr.target_manual") == "0", 1.5, sections=("dmr",),
                       what="Back on Home ended the target for now")
        assert _target(radio)[:2] == default[:2], "Back did not return to the channel's talkgroup"

        set_first_side_key(radio, KEYFN_TG_PREV)    # a key save reloads the codeplug: the channel stays selected
        radio.go_home()
        assert _target(radio)[2] == "0", _target(radio)
        assert _tap(radio, bit), "Prev talkgroup changed nothing"
        t = _target(radio)
        assert t[2] == "1" and t[:2] == seen[-1], f"Prev talkgroup from the channel's talkgroup gave {t}, " \
                                                 f"not the list's last {seen[-1]}"
    finally:
        radio.go_home()
        if radio.view(["dmr"]).get("dmr.target_manual") == "1":
            radio.press("back")
        set_first_side_key(radio, saved)


@pytest.mark.feature("dmr_talkgroups")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("DMR")
def test_call_back_toggle(radio, sdr_bench, pytestconfig):
    bit, saved = _need(radio, KEYFN_CALL_BACK)
    try:
        set_first_side_key(radio, KEYFN_CALL_BACK)
        freq, cc, dst, private, _ = dmr_channel(radio, pytestconfig)
        radio.go_home()
        before = _target(radio)
        src = 3100999                               # a caller no codeplug names
        with sdr_bench.lease():
            sdr_bench.voice_call(freq, cc, dst, calls=1, private=private, src=src)
        time.sleep(1.0)
        want = (str(src), "1") if private else (str(dst), "0")
        assert _tap(radio, bit), "Call back changed nothing after a call was heard"
        t = _target(radio)
        assert t[2] == "1" and t[:2] == want, f"Call back gave {t}, not {want} for now (before: {before})"
        assert _tap(radio, bit), "a second Call back changed nothing"
        t = _target(radio)
        assert t[2] == "0" and t[:2] == before[:2], f"a second Call back gave {t}, not the channel's {before}"
    finally:
        radio.go_home()
        if radio.view(["dmr"]).get("dmr.target_manual") == "1":
            radio.press("back")
        set_first_side_key(radio, saved)
