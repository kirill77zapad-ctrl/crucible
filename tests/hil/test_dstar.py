# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""D-STAR DV on the radio (docs/spec/dstar.md): the Tools > D-STAR heard page (9.1) and, below it, transmit.

The helpers at the top are shared by every test here: _need_dstar(radio) skips without D-STAR, _dstar(radio) reads
the dstar view section (debuglink.md, section dstar).

Pass criteria:
- test_dstar_heard_page (no RF): Tools > D-STAR heard opens (ui.screen dstar-heard) and Back returns to Tools. The
  kept message and position keys are there and agree with each other: no message means no sender and no time, a
  message at most 20 characters with a sender of at most 8; no position means no sender and 0, 0; a position in range.
- test_dstar_heard_call (manual): a D-STAR radio with a TX message and its GPS on (D-PRS) calls this one on a kind 9
  channel, then a second call without a message. After the first: dstar.last.msg is the message, dstar.last.msg_my the
  caller (dstar.rx.my), dstar.last.pos 1 with the caller's position, both times set. After the second: the message and
  position stay, their times unchanged. The page opens with them.
- test_dstar_tx_no_callsign (radio_tx, --allow-rf: it keys only if the refusal fails): with no callsign to send as
  (dstar.tx.no_call=1), PTT on the FM VFO in D-STAR at the lowest power: the state never shows tx and dstar.tx_calls
  stays put. Skipped while a callsign is set.
- test_dstar_tx (radio_tx, --allow-rf, a dummy load on the radio): the FM VFO on --fm-mhz in D-STAR at the lowest
  power, keyed for PTT_S over the debug link. dstar.tx_calls one more and no dstar.tx_underruns; at least
  MIN_FRAMES_S voice frames a second (dstar.tx.frames, 50 a second on air) and dstar.tx_syms grown by at least the header,
  and those frames; the slow data (dstar.tx.slow_*): the header in some frames, the message in some
  frames when one is set (dstar.tx.msg) and in none when not, a D-PRS line in some frames when one was sent
  (dstar.tx.dprs_len) and in none when not, and no more of them than frames. Skipped without a callsign, or where
  the radio's air interface can't transmit D-STAR (dstar.fit without TX).
"""
import time

import pytest

from hil_config import rig
from rfoundry_hil import as_int, skip

HEARD_ROW = "D-STAR heard"
CALL_WAIT_S = 120.0
MSG_LEN, CALL_LEN = 20, 8
AIR_FIT_TX = 0x2
PTT_S = 3.0
MIN_FRAMES_S = 40               # of the 50 voice frames a second: the 100 ms lead-in and the header come first
HEAD_SYMS = 64 + 15 + 660       # preamble, frame sync, coded header (dstar_tx.h; the lead-in not counted)
FRAME_SYMS = 96


def _dstar(radio):
    return radio.view(["dstar"])


def _need_dstar(radio):
    radio.go_home()
    if radio.core().get("hotspot") == "1":
        skip("state", "the radio is in hotspot mode")
    v = _dstar(radio)
    if v.get("dstar.built") != "1":
        skip("not_built", "built without CONFIG_DSTAR")
    return v


def _need_heard(radio):
    v = _need_dstar(radio)
    if "dstar.last.msg_ms" not in v:
        skip("not_built", "firmware without the D-STAR heard keys (dstar.last.*)")
    if radio.view(["link"]).get("ui.row") is None:
        skip("not_built", "firmware without the ui.row view key")
    return v


def _open_heard(radio):
    """Menu > Tools, then Down until the focused row is D-STAR heard (OK is never pressed on another row)"""
    radio.go_home()
    radio.press("ok")
    radio.press("6")
    radio.wait_for(lambda v: v.get("ui.screen") == "tools", 3, sections=("link",), what="Tools open")
    if "MENU_GRID" in radio.features():
        radio.press("9")        # More
    for _ in range(30):
        if radio.view(["link"]).get("ui.row") == HEARD_ROW:
            break
        radio.press("down")
    else:
        radio.go_home()
        skip("state", f"no '{HEARD_ROW}' row in Tools (a translated UI?)")
    radio.press("ok")
    radio.wait_for(lambda v: v.get("ui.screen") == "dstar-heard", 3, sections=("link",), what="D-STAR heard open")


def _check_kept(v):
    msg, my, ms = v.get("dstar.last.msg", ""), v.get("dstar.last.msg_my", ""), as_int(v.get("dstar.last.msg_ms"))
    if msg == "":
        assert my == "" and ms == 0, f"a sender or time without a message: {my!r} {ms}"
    else:
        assert len(msg) <= MSG_LEN and 0 < len(my.strip()) <= CALL_LEN and ms, (msg, my, ms)
    pos, pmy = v.get("dstar.last.pos"), v.get("dstar.last.pos_my", "")
    lat, lon, pms = (as_int(v.get(k)) for k in ("dstar.last.lat_e7", "dstar.last.lon_e7", "dstar.last.pos_ms"))
    assert pos in ("0", "1"), pos
    if pos == "0":
        assert pmy == "" and lat == 0 and lon == 0 and pms == 0, f"a position kept without pos=1: {v}"
    else:
        assert 0 < len(pmy.strip()) <= CALL_LEN and pms, (pmy, pms)
        assert -900000000 <= lat <= 900000000 and -1800000000 <= lon <= 1800000000, (lat, lon)


@pytest.mark.feature("dstar_heard")
def test_dstar_heard_page(radio):
    v = _need_heard(radio)
    _check_kept(v)
    try:
        _open_heard(radio)
        radio.press("back")
        radio.wait_for(lambda x: x.get("ui.screen") == "tools", 3, sections=("link",), what="back to Tools")
    finally:
        radio.go_home()


@pytest.mark.feature("dstar_heard", owner="put the radio on a kind 9 (D-STAR) channel; from an Icom or Kenwood D-STAR "
                                        "radio with a TX message and its GPS on, call it, then call again with the TX "
                                        "message cleared")
@pytest.mark.manual
def test_dstar_heard_call(radio):
    v0 = _need_heard(radio)
    if v0.get("dstar.on") != "1":
        skip("state", "the channel on view is not a D-STAR channel")
    calls0 = as_int(v0.get("dstar.rx_calls"), 0)

    def wait_call(after, what):
        print(f"\n{what} within {CALL_WAIT_S:.0f} s")
        end = time.monotonic() + CALL_WAIT_S
        while time.monotonic() < end:
            v = _dstar(radio)
            if as_int(v.get("dstar.rx_calls"), 0) > after and v.get("dstar.rx") == "0":
                return v                # heard and ended: the slow data is in
            time.sleep(0.5)
        pytest.fail(f"no D-STAR call heard in {CALL_WAIT_S:.0f} s")

    v1 = wait_call(calls0, "call this radio with a TX message and GPS on")
    print({k: v1[k] for k in v1 if k.startswith(("dstar.last.", "dstar.rx.my"))})
    _check_kept(v1)
    assert v1["dstar.last.msg"] != "", "no message kept from the first call"
    assert v1["dstar.last.msg_my"].strip() == v1["dstar.rx.my"].strip(), v1
    assert v1["dstar.last.pos"] == "1", "no position kept from the first call (D-PRS on at the sender?)"
    v2 = wait_call(as_int(v1["dstar.rx_calls"], 0), "call again with the TX message cleared")
    _check_kept(v2)
    for k in ("dstar.last.msg", "dstar.last.msg_my", "dstar.last.msg_ms"):
        assert v2[k] == v1[k], f"{k} changed by a call without a message: {v1[k]!r} -> {v2[k]!r}"
    try:
        _open_heard(radio)
    finally:
        radio.go_home()


# ── transmit (CONFIG_DSTAR_TX): the FM VFO in D-STAR, keyed over the debug link at the lowest power ──

def _need_tx(radio):
    v = _need_dstar(radio)
    if v.get("dstar.tx.built") != "1":
        skip("not_built", "built without CONFIG_DSTAR_TX")
    if "dstar.tx.frames" not in v:
        skip("not_built", "firmware without the D-STAR transmit view keys (dstar.tx.frames, dstar.tx.slow_*)")
    return v


@pytest.fixture
def dstar_vfo(radio, pytestconfig):
    """The FM VFO on --fm-mhz in D-STAR at the lowest power; the VFO's mode and frequency put back after"""
    if "VFO_FM" not in radio.features():
        skip("not_built", "built without the FM VFO")
    _need_tx(radio)
    hz = round(rig(pytestconfig, "fm-mhz") * 1e6)
    with radio.vfo_session():
        L = radio.link
        mode0 = radio.core().get("mode")
        try:
            L.vfo_set(hz)
            radio.wait_for(lambda x: x.get("rx_hz") == str(hz), what="VFO tuned")
            L.dmr_fields(mode="dstar")
            try:
                v = radio.wait_for(lambda x: x.get("mode") == "dstar" and x.get("dstar.on") == "1", 3.0,
                                   sections=("core", "dstar"), what="D-STAR running on the VFO")
            except AssertionError:
                skip("state", f"the VFO kept mode {radio.core().get('mode')} (no D-STAR on this band?)")
            if (as_int(v.get("dstar.fit"), 0) & AIR_FIT_TX) == 0:
                skip("no_hw", "the radio's air interface can't transmit D-STAR")
            assert v.get("tx_hz") == str(hz), f"the VFO transmits on {v.get('tx_hz')}, not {hz}"
            radio.lowest_power()
            yield radio
        finally:
            L.ptt(False)
            radio.wait_for(lambda x: x.get("state") != "tx", 3.0, what="TX ended")
            if mode0 and mode0 != "dstar":
                L.dmr_fields(mode=mode0)


@pytest.mark.feature("dstar")
@pytest.mark.feature("dstar_tx", owner="clear the D-STAR callsign (My radio > D-STAR > MY, and no YSF callsign of up "
                                      "to 8 characters to fall back on); a dummy load on the radio")
@pytest.mark.radio_tx
@pytest.mark.needs_switch("VFO")
def test_dstar_tx_no_callsign(radio, dstar_vfo):
    v0 = _dstar(radio)
    if v0.get("dstar.tx.no_call") != "1":
        skip("state", "a D-STAR callsign is set (the refusal needs none)")
    radio.link.ptt(True)
    try:
        seen = set()
        end = time.monotonic() + 1.0
        while time.monotonic() < end:
            seen.add(radio.core().get("state"))
            if "tx" in seen:
                break
            time.sleep(0.05)
    finally:
        radio.link.ptt(False)
    v1 = _dstar(radio)
    assert "tx" not in seen, f"keyed with no callsign: states {seen}"
    assert as_int(v1.get("dstar.tx_calls"), 0) == as_int(v0.get("dstar.tx_calls"), 0), "a transmission counted"
    assert v1.get("dstar.tx.no_call") == "1", v1


@pytest.mark.feature("dstar")
@pytest.mark.feature("dstar_tx", owner="set a D-STAR callsign (My radio > D-STAR > MY); for the message and D-PRS "
                                      "parts, a TX message and Send D-PRS with a position; a dummy load on the radio")
@pytest.mark.radio_tx
@pytest.mark.needs_switch("VFO")
def test_dstar_tx(radio, dstar_vfo):
    v0 = _dstar(radio)
    if v0.get("dstar.tx.no_call") == "1":
        skip("state", "no D-STAR callsign to send as (My radio > D-STAR > MY)")
    radio.ptt_for(PTT_S)
    radio.wait_for(lambda x: x.get("state") != "tx", 3.0, what="TX ended")
    v = radio.wait_for(lambda x: x.get("dstar.tx") == "0", 3.0, sections=("dstar",), what="D-STAR transmit idle")
    grew = {k: as_int(v.get(f"dstar.{k}"), 0) - as_int(v0.get(f"dstar.{k}"), 0)
            for k in ("tx_calls", "tx_underruns", "tx_filler", "tx_syms")}
    frames = as_int(v.get("dstar.tx.frames"), 0)
    slow = {k: as_int(v.get(f"dstar.tx.slow_{k}"), 0) for k in ("hdr", "msg", "dprs")}
    msg, dprs_on, dprs_len = v.get("dstar.tx.msg"), v.get("dstar.tx.dprs_on"), as_int(v.get("dstar.tx.dprs_len"), 0)
    print(f"\ndstar tx: {grew}; frames {frames}; slow {slow}; message {msg}, Send D-PRS {dprs_on}, line {dprs_len}")
    assert grew["tx_calls"] == 1, f"{grew['tx_calls']} transmissions counted"
    assert grew["tx_underruns"] == 0, "the air ran dry during the transmission"
    assert frames >= PTT_S * MIN_FRAMES_S, f"{frames} voice frames in a {PTT_S} s over"
    assert grew["tx_syms"] >= HEAD_SYMS + frames * FRAME_SYMS, \
        f"{grew['tx_syms']} symbols for the header and {frames} frames"
    assert slow["hdr"] > 0, "no frame repeated the header in the slow data (a late receiver can't join)"
    assert (slow["msg"] > 0) == (msg == "1"), f"message set {msg}, frames carrying it {slow['msg']}"
    assert (slow["dprs"] > 0) == (dprs_len > 0), f"D-PRS line {dprs_len} bytes, frames carrying it {slow['dprs']}"
    assert sum(slow.values()) <= frames, (slow, frames)
    if dprs_on == "1" and dprs_len == 0:
        print("Send D-PRS is on but no line went out: the radio has no position")
