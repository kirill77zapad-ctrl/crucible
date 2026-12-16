# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 David Behnke
"""YSF on the radio (docs/spec/ysf.md 5): DN, and V/D mode 1 and VW (ADR 005).

test_ysf_mode_switch: the channel on view becomes YSF by a temporary mode change (the debug link's mode request,
debuglink.md 3.8 op 31); the ysf view section must show the engine running (`ysf.on=1`, no new `begin_fails`).
Undoing the change brings the channel's own mode back with the engine stopped. Nothing is sent.

test_ysf_settings: the YSF DG-IDs (op 44, RAM only) round trip through the ysf view and are put back.

test_ysf_voice_tile (nothing is sent): on a channel in YSF for now, quick settings tile 6 flips the voice mode in force
between DN and VW (`ysf.run.voice_mode`), the path follows (`ysf.path`: 2 IMBE for VW, 1 AMBE for DN), and the VFO's
stored mode (`ysf.voice_mode`) never changes: a channel's choice is for now. Pressed again it comes back. Skipped in
the VFO (the tile stores the choice there), without VW in the build (`ysf.vw`) and with V/D mode 1 in force (the flip
doesn't come back to it).

test_ysf_stored_channel (opt-in: --allow-codeplug-write; nothing is sent): the channel on view is made a stored YSF
channel over CPS (ysf-codeplug.md 2): its record the safe stand-in (DMR, receive only), a tag of kind 103 with no
system and receive only, transmit DG-ID STORED_TX_DGID and receive DG-ID STORED_RX_DGID. A settings area that is
erased is made new. The radio must read it back as that kind (`ch.kind=103`), run YSF on it (`mode=ysf`, `ysf.on=1`)
with the channel's DG-IDs, not the settings' (`ysf.run.*`), and drop it again once the backup is written back.

test_ysf_tx_off_air (opt-in: --allow-rf --allow-service-stop --ysf-mhz MHz; the radio transmits, the bench only
receives): the VFO on --ysf-mhz in YSF at the lowest power, transmit DG-ID TEST_DGID, keys for PTT_S through the
debug link while the bench's 4FSK receiver (the rx op, mode fsk4: 4800 baud, root raised cosine, the frame sync
D471C9634D as its 20-symbol sync) slices it. tools/bench/ysftool.py (the firmware's own framer and call layer, built
for the host) decodes the symbols. Pass criteria:
- one call from the radio's callsign (`ysf.callsign`) and radio ID (`ysf.rid`), DG-ID TEST_DGID, DN voice;
- at least as many frames as the over's length gives, less MISSING_FRAMES (100 ms a frame);
- voice frames handed on; at most MAX_FICH_FAIL FICH failures;
- on the radio: ysf.tx_calls one more, no ysf.tx_underruns.
Skipped where the radio's air interface can't transmit YSF (`ysf.fit` without TX) or the radio has no callsign
(`ysf.callsign` empty: PTT is refused, ysf.md 5.2). The repeat DN check keeps the same VFO open. It requires fresh
FM copy samples between calls and verifies continuous uptime and watchdog feeds.

test_ysf_vw_tx, test_ysf_vd1_tx (opt-in as test_ysf_tx_off_air): the same with the VFO's voice mode VW or V/D mode 1
(op 44's voice, ysf.md 4.4). The call decodes as that data type (VW 3, V/D mode 1 0) with its voice frames: IMBE for
VW, AMBE for V/D mode 1. VW needs CONFIG_YSF_VW and the IMBE path as the VFO's home path before PTT (`ysf.path=2`,
ysf.md 5.5). The voice mode is put back.

test_ysf_vw_rx, test_ysf_vd1_rx (opt-in: --allow-rf --allow-service-stop --ysf-mhz MHz; the bench transmits, the radio
only receives): the VFO on --ysf-mhz in YSF DN, every DG-ID, while the bench's 4FSK transmitter plays one call that
tools/bench/ysftool.py gen writes in VW or V/D mode 1 (the firmware's own transmit path, standing in for a Yaesu
radio): RX_FRAMES voice frames from RX_CALL on DG-ID RX_DGID. Pass criteria:
- one call counted (`ysf.rx_calls`), from RX_CALL, its voice frames of that mode handed on (`ysf.vw_frames`,
  `ysf.vd1_frames`) less what the first frame's path switch loses (VW) or the sync takes (RX_LOST);
- VW: the IMBE path taken for the call and the DMR side's again after it (`ysf.path_switches` two more,
  `ysf.path_fails` none, `ysf.path=1`), and no more than MAX_VW_ERRS bits per frame corrected (`ysf.vw_fec_bits`).

test_ysf_wiresx_status_rx uses the same opt-in bench setup. It sends the synthetic status from ysfTest and
checks that the radio reports the node and room with the link state unknown.
test_ysf_wiresx_room_recovery asks for one page at the lowest power. The bench replies with a synthetic page
of three rooms and one damaged interior FICH. The radio must report both the failure and the recovered page.
These check the radio's receive against our own transmit; a Yaesu radio's signal is the on-air check (ADR 005 5).
"""
import os
from pathlib import Path
import subprocess
import tempfile
import json
import time

import pytest

from rfoundry_hil import as_int, skip
from hil_config import rig

AIR_FIT_RX, AIR_FIT_TX = 0x1, 0x2
PTT_S = 3.0
FRAME_MS = 100.0
MISSING_FRAMES = 4      # the bench receiver's sync takes a frame or two, the header and terminator end it
MAX_FICH_FAIL = 1
TEST_DGID = 23
YSF_SYNC = "D471C9634D"     # the frame sync, 20 symbols (ysf.md 2)
SYNC_LEN = 20
BAUD, DEV_HZ = 4800, 2700   # ysf_air_mode: 4800 symbols/s, outer deviation


def ysf_view(radio):
    radio.go_home()
    if radio.core().get("hotspot") == "1":
        skip("state", "the radio is in hotspot mode")
    v = radio.view(["ysf"])
    if v.get("ysf.built") != "1":
        skip("not_built", "built without CONFIG_YSF")
    if (as_int(v.get("ysf.fit")) or 0) & (AIR_FIT_RX | AIR_FIT_TX) == 0:
        skip("no_hw", "the radio's air interface doesn't carry YSF")
    return v


VOICE = {"dn": 0, "vw": 1, "vd1": 2}            # ysf_cp_voice_t (ysf-codeplug.md), op 44's voice
MODE_DT = {"dn": 2, "vw": 3, "vd1": 0}          # FICH DT (ysf.md 3.2)
PATH_AMBE, PATH_IMBE = 1, 2                     # ysf.path (ysf.md 5.5)


def settings_of(v):
    """op 44's arguments for the settings in v: the DG-IDs, and the voice mode and deviation where the firmware has
    them (ADR 005 step 3)"""
    s = {"tx_dgid": int(v["ysf.tx_dgid"]), "rx_dgid": int(v["ysf.rx_dgid"])}
    if "ysf.voice_mode" in v:
        # The op carries its fields in order: the soft modem's options in force go with the voice mode
        s.update(bench=as_int(v.get("ysf.rx_bench_off")) or 0, voice=int(v["ysf.voice_mode"]),
                 narrow=v.get("ysf.narrow") == "1")
    return s


def need_voice_mode(v, mode):
    """Skips where the firmware can't set mode: no voice mode on the debug link, or VW not built"""
    if mode == "dn":
        return
    if "ysf.voice_mode" not in v:
        skip("not_built", "the debug link has no YSF voice mode (firmware before ADR 005 step 3)")
    if mode == "vw" and v.get("ysf.vw") != "1":
        skip("not_built", "built without CONFIG_YSF_VW")


@pytest.mark.feature("ysf")
def test_ysf_mode_switch(radio):
    v = ysf_view(radio)
    snap = radio.snapshot()
    mode0 = radio.core().get("mode")
    if mode0 == "ysf":
        skip("state", "the channel is YSF already")
    fails0 = as_int(v.get("ysf.begin_fails")) or 0
    try:
        radio.link.dmr_fields(mode="ysf")
        try:
            v = radio.wait_for(lambda x: x.get("mode") == "ysf" and x.get("ysf.on") == "1", 3.0,
                               sections=("core", "ysf"), what="YSF running on the channel")
        except AssertionError:
            v = radio.view(["core", "ysf"])
            if v.get("mode") != "ysf":
                skip("state", f"the radio kept mode {v.get('mode')} (a listen-only band, or the VFO without "
                              "both modes)")
            raise
        assert (as_int(v.get("ysf.begin_fails")) or 0) == fails0, "the engine did not start (begin_fails)"
        print(f"\nysf: DG-ID {v.get('ysf.run.tx_dgid')}/{v.get('ysf.run.rx_dgid')} fit {v.get('ysf.fit')} "
              f"callsign {v.get('ysf.callsign') or '-'} state {v.get('state')}")
        assert radio.core().get("state") in ("idle", "rx")
    finally:
        if snap["vfo"] == "1":      # the VFO's mode is its own: restore() only drops a channel's mode for now
            radio.link.dmr_fields(mode=mode0)
        radio.restore(snap)
    radio.wait_for(lambda x: x.get("mode") == mode0 and x.get("ysf.on") == "0", 3.0, sections=("core", "ysf"),
                   what=f"mode {mode0} back, YSF stopped")
    if mode0 == "dmr" and "DMR" in radio.features():
        radio.wait_for(lambda x: x.get("dmr.active") == "1", 3.0, sections=("dmr",), what="the DMR stack back")


@pytest.mark.feature("ysf_vw")
def test_ysf_voice_tile(radio):
    v = ysf_view(radio)
    if v.get("ysf.vw") != "1":
        skip("not_built", "built without CONFIG_YSF_VW")
    snap = radio.snapshot()
    if snap["vfo"] == "1":
        skip("state", "in the VFO tile 6 stores the choice: run on a channel")
    mode0 = radio.core().get("mode")
    if mode0 == "ysf":
        skip("state", "the channel is YSF already (a stored YSF channel's mode would be overridden)")
    stored0 = v.get("ysf.voice_mode")
    try:
        radio.link.dmr_fields(mode="ysf")
        v = radio.wait_for(lambda x: x.get("mode") == "ysf" and x.get("ysf.on") == "1", 3.0,
                           sections=("core", "ysf"), what="YSF running on the channel")
        run0 = int(v["ysf.run.voice_mode"])
        if run0 == VOICE["vd1"]:
            skip("state", "V/D mode 1 in force (Settings > Talk & listen > YSF): the tile flips DN and VW only")
        other = VOICE["dn"] if run0 == VOICE["vw"] else VOICE["vw"]
        for want in (other, run0):
            path = PATH_IMBE if want == VOICE["vw"] else PATH_AMBE
            radio.go_home()
            radio.press("quick")
            radio.press("6")
            v = radio.wait_for(lambda x: x.get("ysf.run.voice_mode") == str(want) and x.get("ysf.path") == str(path),
                               3.0, sections=("ysf",), what=f"voice mode {want} on path {path}")
            assert v.get("ysf.voice_mode") == stored0, "a channel's quick voice mode changed the VFO's stored one"
    finally:
        radio.go_home()
        radio.restore(snap)
    radio.wait_for(lambda x: x.get("mode") == mode0 and x.get("ysf.on") == "0", 3.0, sections=("core", "ysf"),
                   what=f"mode {mode0} back, YSF stopped")
    assert radio.view(["ysf"]).get("ysf.voice_mode") == stored0


@pytest.mark.feature("ysf")
def test_ysf_settings(radio):
    old = settings_of(ysf_view(radio))
    try:
        radio.link.ysf_settings_update(tx_dgid=12, rx_dgid=34)
        v = radio.wait_for(lambda x: x.get("ysf.rx_dgid") == "34", 2.0, sections=("ysf",), what="settings taken")
        assert v.get("ysf.tx_dgid") == "12", v
        radio.link.ysf_settings_update(rx_dgid=0)
        v = radio.wait_for(lambda x: x.get("ysf.rx_dgid") == "0", 2.0, sections=("ysf",), what="one field changed")
        assert v.get("ysf.tx_dgid") == "12", "a field not given changed"
    finally:
        radio.link.ysf_settings(**old)
    radio.wait_for(lambda x: x.get("ysf.tx_dgid") == str(old["tx_dgid"]) and
                   x.get("ysf.rx_dgid") == str(old["rx_dgid"]), 2.0, sections=("ysf",), what="settings put back")


# --- A stored YSF channel (ysf-codeplug.md 2, channel-modes.md 2) ---

KIND_YSF = 103
KEY_CH_TAG = 0x0400         # codeplug-settings.md 3: channel tags, 0x0400 + channel - 1
STORED_TX_DGID = 17
STORED_RX_DGID = 42


def make_ysf(img, number):
    """Channel number of img made a stored YSF channel, receive only: the stand-in record, then its tag"""
    import cps_client
    from test_p25 import area_with, name_check
    from test_nxdn import new_area
    _, a = cps_client.channel_addr(number)
    img[a + 0x18] = 1                   # DMR
    img[a + 0x33] |= 0x04               # receive only: the stand-in, whatever the tag allows
    tag = bytes([KIND_YSF, 0xFF]) + name_check(img[a:a + 16]).to_bytes(2, "little") + bytes([0])
    lo, hi = cps_client.SETTINGS_AREA
    area = img[lo:hi]
    if cps_client.area_state(area) != "valid":
        area = new_area(hi - lo)
    img[lo:hi] = area_with(area, KEY_CH_TAG + number - 1, tag + bytes([STORED_TX_DGID, STORED_RX_DGID]))


@pytest.mark.feature("ysf")
@pytest.mark.codeplug_write
def test_ysf_stored_channel(radio, backup_dir):
    old = settings_of(ysf_view(radio))
    if "YSF" not in radio.features():
        skip("not_built", "YSF isn't in the radio's feature list")
    import cps_client
    from test_cps import codeplug_edited, pick_channel, read_backup
    regions = cps_client.REGIONS["radio"]      # with the settings area, where the tag goes
    probe, _ = read_backup(radio, backup_dir, "ysfprobe", regions)
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the restore couldn't take the tag back")
    core = radio.core()
    number = pick_channel(radio, probe)
    if core.get("vfo") == "1" or number != as_int(core.get("channel_number"), 0):
        skip("state", "the radio isn't on a stored channel")
    if core.get("am") == "1" or core.get("bcast") == "1":
        skip("state", "the channel is in a listen-only band: no YSF there")
    with codeplug_edited(radio, backup_dir, lambda img: make_ysf(img, number), "ysf", regions):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_YSF) and x.get("ysf.on") == "1", 5.0,
                           sections=("core", "channel", "ysf"), what="the stored YSF channel running")
        assert v.get("mode") == "ysf", v
        assert v.get("ysf.run.tx_dgid") == str(STORED_TX_DGID), v
        assert v.get("ysf.run.rx_dgid") == str(STORED_RX_DGID), v
        assert settings_of(v) == old, "the channel's DG-IDs went into the settings"
    radio.wait_for(lambda x: x.get("ch.kind") == "0" and x.get("ysf.on") != "1", 5.0,
                   sections=("core", "channel", "ysf"), what="the channel back as it was, YSF stopped")


# --- Transmit, decoded off air ---

def ysf_decode(job, done=None):
    """ysftool's JSON lines for an fsk4 rx job's records; done (the job's last record) says why there are none"""
    import ysftool
    recs = [r for r in job.records if any(isinstance(r.get(k), (str, dict)) for k in ("dibits", "syms", "symbols"))]
    if not recs:
        what = (done or {}).get("summary")
        if what and what.get("carrier") is False and not what.get("keyings"):
            raise AssertionError(f"the bench board heard no carrier while the radio keyed: {what}")
        skip("bench", f"the bench board sent no symbols (the fsk4 rx op's records): {what}")
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "rx.jsonl")
        with open(path, "w") as f:
            for r in job.records:
                f.write(json.dumps({"rec": r}) + "\n")
        try:
            return ysftool.decode(path, records=True)
        except SystemExit as e:
            pytest.fail(f"ysftool: {e}")


def tx_off_air(radio, sdr_bench, pytestconfig, mode, repeats=1):
    """The VFO on --ysf-mhz in YSF, voice mode mode, keyed for PTT_S while the bench's 4FSK receiver slices it; asserts
    the module docstring's pass criteria"""
    import ysftool
    mhz = rig(pytestconfig, "ysf-mhz")
    hz = round(mhz * 1e6)
    v = ysf_view(radio)
    if (as_int(v.get("ysf.fit")) or 0) & AIR_FIT_TX == 0:
        skip("no_hw", "the radio's air interface can't transmit YSF")
    if not v.get("ysf.callsign"):
        skip("state", "the radio has no YSF callsign: PTT is refused (ysf.md 5.2)")
    need_voice_mode(v, mode)
    if not sdr_bench.can_fsk4_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no 4FSK receive")
    old = settings_of(v)
    want_set = {"tx_dgid": TEST_DGID, "rx_dgid": 0}
    if "voice" in old:
        want_set.update(bench=old["bench"], voice=VOICE[mode], narrow=False)
    if repeats > 1 and "voice" not in old:
        skip("not_built", "the debug link cannot verify wide DN")
    with radio.vfo_session():
        L = radio.link
        try:
            L.vfo_set(hz)
            radio.wait_for(lambda x: x.get("rx_hz") == str(hz), what="VFO tuned")
            L.ysf_settings(**want_set)
            if radio.core().get("mode") != "ysf":
                L.dmr_fields(mode="ysf")
            home = PATH_IMBE if mode == "vw" else PATH_AMBE

            def ready(x):
                return (x.get("mode") == "ysf" and x.get("ysf.on") == "1" and
                        x.get("ysf.run.tx_dgid") == str(TEST_DGID) and
                        ("voice" not in old or (x.get("ysf.run.voice_mode") == str(VOICE[mode]) and
                                                x.get("ysf.run.narrow") == "0" and x.get("ysf.path") == str(home))))
            v0 = radio.wait_for(ready, 3.0, sections=("core", "ysf"), what=f"YSF {mode} on the VFO")
            assert v0.get("tx_hz") == str(hz), f"the VFO transmits on {v0.get('tx_hz')}, not {hz}"
            radio.lowest_power()
            before_time = time.monotonic()
            if repeats > 1:
                before = radio.view(["link", "watchdog"])
                if before.get("watchdog.built") != "1":
                    skip("not_built", "the watchdog counters are unavailable")
                if "airp.rx_span_us" not in radio.view(["air"]):
                    skip("no_hw", "wide DN is not receiving through the FM copy")
            with sdr_bench.lease():
                for _ in range(repeats):
                    job = sdr_bench.fsk4_rx_start(mhz, PTT_S + 4, baud=BAUD, shape="rrc", sync=YSF_SYNC,
                                                  sync_len=SYNC_LEN, nominal_dev_hz=DEV_HZ)
                    time.sleep(0.5)
                    radio.ptt_for(PTT_S)
                    v1 = radio.wait_for(lambda x: x.get("state") != "tx" and ready(x), timeout=3,
                                        sections=("core", "ysf"), what="TX ended in the same YSF session")
                    if repeats > 1:
                        # Take the baseline after PTT release, so the next count proves fresh receive work.
                        span = as_int(radio.view(["air"]).get("airp.rx_span_us")) or 0
                        radio.wait_for(lambda x: (as_int(x.get("airp.rx_span_us")) or 0) > span, timeout=3,
                                       sections=("air",), what="fresh FM copy samples processed after PTT")
                    done = job.wait(PTT_S + 20)
                    check_off_air(ysftool, job, done, v0, v1, mode)
                    v0 = v1
            if repeats > 1:
                after = radio.view(["link", "watchdog"])
                elapsed_ms = (time.monotonic() - before_time) * 1000
                assert int(after["uptime_ms"]) - int(before["uptime_ms"]) >= elapsed_ms - 1000, (before, after)
                assert int(after["watchdog.feeds"]) > int(before["watchdog.feeds"]), (before, after)
        finally:
            L.ysf_settings(**old)


def check_off_air(ysftool, job, done, v0, v1, mode):
    grew = {k: (as_int(v1.get(f"ysf.{k}")) or 0) - (as_int(v0.get(f"ysf.{k}")) or 0) for k in ("tx_calls", "tx_underruns")}
    lines = ysf_decode(job, done)
    calls = [x for x in lines if x["ev"] in ("call_start", "call_update")]
    stats = next(x for x in lines if x["ev"] == "stats")
    print(f"\nysf {mode} tx: radio {grew}; bench {done.get('summary')}; decoded {stats}")
    assert sum(1 for x in lines if x["ev"] == "call_start") == 1, f"not one call: {calls}"
    last = calls[-1]
    assert last["src"] == v0.get("ysf.callsign") and last["src_id"] == v0.get("ysf.rid"), last
    assert last["dgid"] == TEST_DGID and last["dt"] == MODE_DT[mode], last
    want = int(PTT_S * 1000 / FRAME_MS) - MISSING_FRAMES
    assert stats["call"]["frames"] >= want, f"{stats['call']['frames']} frames, want {want} or more"
    assert ysftool.voice_frames(stats, mode) > 0, "no voice frames handed on"
    assert stats["call"]["fich_fail"] <= MAX_FICH_FAIL, stats
    assert grew["tx_calls"] == 1 and grew["tx_underruns"] == 0, grew


@pytest.mark.feature("ysf")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("VFO")
def test_ysf_tx_off_air(radio, sdr_bench, pytestconfig):
    tx_off_air(radio, sdr_bench, pytestconfig, "dn")


@pytest.mark.feature("ysf")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("VFO")
def test_ysf_repeat_dn_tx(radio, sdr_bench, pytestconfig):
    """Two opt-in off-air DN calls, with a return to receive and no watchdog reset."""
    tx_off_air(radio, sdr_bench, pytestconfig, "dn", repeats=2)


@pytest.mark.feature("ysf_vw")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("VFO")
def test_ysf_vw_tx(radio, sdr_bench, pytestconfig):
    tx_off_air(radio, sdr_bench, pytestconfig, "vw")


@pytest.mark.feature("ysf")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("VFO")
def test_ysf_vd1_tx(radio, sdr_bench, pytestconfig):
    tx_off_air(radio, sdr_bench, pytestconfig, "vd1")


# --- Receive: a call the bench plays ---

RX_CALL, RX_DGID = "N0YSF", 0
RX_FRAMES = 60          # voice frames: 1.2 s of voice, a call of 13 to 14 frames
RX_LOST = 10            # voice frames: the bench's first symbols and, for VW, the path switch (under 100 ms)
MAX_VW_ERRS = 1.0       # bits corrected per VW voice frame, on average
FSK4_HEX_MAX = 8192     # symbols the bench takes in the request itself (fsk4_bench.py)


def rx_from_bench(radio, sdr_bench, pytestconfig, mode):
    """The VFO on --ysf-mhz in YSF DN, every DG-ID, while the bench plays one call ysftool.py gen writes in mode.
    Returns the view's core and ysf sections before and after."""
    import ysftool
    mhz = rig(pytestconfig, "ysf-mhz")
    hz = round(mhz * 1e6)
    v = ysf_view(radio)
    rooms = mode == "wx-rooms"
    if (as_int(v.get("ysf.fit")) or 0) & AIR_FIT_RX == 0:
        skip("no_hw", "the radio's air interface can't receive YSF")
    if rooms:
        if "ysf.wx_recovered" not in v:
            skip("not_built", "the radio does not report WIRES-X room recovery")
        if (as_int(v.get("ysf.fit")) or 0) & AIR_FIT_TX == 0:
            skip("no_hw", "the radio's air interface can't request a room list")
        if not v.get("ysf.callsign"):
            skip("state", "the radio needs a YSF callsign to request a room list")
        radio.skip_out_of_band(hz)
    if mode == "vw" and v.get("ysf.vw") != "1":
        skip("not_built", "built without CONFIG_YSF_VW")
    old = settings_of(v)
    want_set = {"tx_dgid": 0, "rx_dgid": 0}
    if "voice" in old:
        want_set.update(bench=old["bench"], voice=VOICE["dn"], narrow=False)     # DN at home: a VW call takes the IMBE path for itself
    with radio.vfo_session():
        L = radio.link
        try:
            L.vfo_set(hz)
            radio.wait_for(lambda x: x.get("rx_hz") == str(hz), what="VFO tuned")
            L.ysf_settings(**want_set)
            if radio.core().get("mode") != "ysf":
                L.dmr_fields(mode="ysf")
            v0 = radio.wait_for(lambda x: x.get("mode") == "ysf" and x.get("ysf.on") == "1" and
                                x.get("ysf.run.rx_dgid") == "0" and x.get("ysf.path") == str(PATH_AMBE), 3.0,
                                sections=("core", "ysf"), what="YSF DN on the VFO")
            with tempfile.TemporaryDirectory() as tmp:
                path = os.path.join(tmp, "call.dibits")
                if mode in ("wx", "wx-rooms"):
                    host = Path(__file__).resolve().parents[1] / "host"
                    subprocess.run(["make", "-s", "-C", str(host), "ysfTest"], check=True)
                    fixture = "--write-wx-rooms" if rooms else "--write-wx-status"
                    subprocess.run([str(host / "ysfTest"), fixture, path], check=True)
                else:
                    ysftool.gen(path, RX_CALL, RX_DGID, RX_FRAMES, mode)
                with open(path, "rb") as f:
                    data = f.read()
                n = len(data) * 4
                assert n <= FSK4_HEX_MAX, f"the call holds {n} symbols, past {FSK4_HEX_MAX}"
                # clip_hz: a bench board's deviation limit, which the root raised cosine's overshoot passes
                with sdr_bench.lease():
                    if rooms:
                        assert v0.get("tx_hz") == str(hz), v0
                        radio.go_home()
                        radio.lowest_power(absolute=True)
                        radio.press("quick")
                        radio.press("3")
                        radio.wait_for(lambda x: x.get("ui.screen") == "rooms",
                                       sections=("link",), what="WIRES-X menu")
                        for _ in range(6):
                            radio.press("down")
                        radio.wait_for(lambda x: x.get("ui.focus") == "6" and x.get("ui.screen") == "rooms",
                                       sections=("link",), what="Room list action")
                        radio.press("ok")
                        sent = int(v0["ysf.wx_asked"]) + 1
                        radio.wait_for(lambda x: x.get("state") != "tx" and x.get("ysf.wx_asked") == str(sent),
                                       3.0, sections=("core", "ysf"), what="Room list request sent")
                    tx = sdr_bench.tx_start("fsk4", mhz, None, max_s=n / BAUD + 2, symbols=n, hex=data.hex(),
                                            shape="rrc", baud=BAUD, dev_hz=DEV_HZ, clip_hz=4064)
                    tx.wait(n / BAUD + 30)
            v1 = radio.wait_for(lambda x: x.get("ysf.rx") != "1" and x.get("ysf.path") == str(PATH_AMBE), 3.0,
                                sections=("core", "ysf"), what="the reception ended, the DMR side's path back")
        finally:
            if rooms:
                radio.go_home()
            L.ysf_settings(**old)
    return v0, v1


def rx_check(v0, v1, mode):
    def grew(key):
        return (as_int(v1.get(f"ysf.{key}")) or 0) - (as_int(v0.get(f"ysf.{key}")) or 0)

    frames = grew("vw_frames" if mode == "vw" else "vd1_frames")
    print(f"\nysf {mode} from the bench: calls {grew('rx_calls')}, frames {grew('frames')} (FICH failed "
          f"{grew('fich_fail')}), voice frames {frames} of {RX_FRAMES}, VW bits corrected {grew('vw_fec_bits')}, "
          f"path switches {grew('path_switches')} (failed {grew('path_fails')}, dropped {grew('path_drops')}), "
          f"from {v1.get('ysf.src')} ({v1.get('ysf.src_rid')}), RSSI {v1.get('rssi_dbm')} dBm")
    assert grew("rx_calls") == 1, f"{grew('rx_calls')} receptions counted"
    assert v1.get("ysf.src") == RX_CALL, f"the call from {v1.get('ysf.src')!r}, sent from {RX_CALL}"
    assert frames >= RX_FRAMES - RX_LOST, f"{frames} voice frames handed on of {RX_FRAMES}"
    if mode == "vw":
        assert grew("path_switches") == 2 and grew("path_fails") == 0, \
            f"path switches {grew('path_switches')}, failed {grew('path_fails')}: want to IMBE and back"
        assert grew("vw_fec_bits") <= MAX_VW_ERRS * frames, f"{grew('vw_fec_bits')} bits corrected in {frames} frames"
    else:
        assert grew("path_switches") == 0, "V/D mode 1 is AMBE: no path switch"


@pytest.mark.feature("ysf_vw")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("VFO")
def test_ysf_vw_rx(radio, sdr_bench, pytestconfig):
    rx_check(*rx_from_bench(radio, sdr_bench, pytestconfig, "vw"), "vw")


@pytest.mark.feature("ysf")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("VFO")
def test_ysf_vd1_rx(radio, sdr_bench, pytestconfig):
    rx_check(*rx_from_bench(radio, sdr_bench, pytestconfig, "vd1"), "vd1")


@pytest.mark.feature("ysf", optional=True)
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("VFO")
def test_ysf_wiresx_status_rx(radio, sdr_bench, pytestconfig):
    """Receive a synthetic long status reply. The bench transmits and the radio only listens."""
    before, after = rx_from_bench(radio, sdr_bench, pytestconfig, "wx")
    assert as_int(after.get("ysf.wx_serial")) == (as_int(before.get("ysf.wx_serial")) or 0) + 1
    assert after.get("ysf.wx_node") == "TEST-NODE"
    assert after.get("ysf.wx_room") == "27299 TEST-ROOM"
    assert after.get("ysf.wx_link_known") == "0"


@pytest.mark.feature("ysf", optional=True)
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("VFO")
def test_ysf_wiresx_room_recovery(radio, sdr_bench, pytestconfig):
    before, after = rx_from_bench(radio, sdr_bench, pytestconfig, "wx-rooms")
    for key in ("fich_fail", "wx_recovered", "wx_serial", "wx_asked"):
        assert int(after[f"ysf.{key}"]) == int(before[f"ysf.{key}"]) + 1, key
    assert after.get("ysf.wx_rooms") == after.get("ysf.wx_rooms_total") == "3"
