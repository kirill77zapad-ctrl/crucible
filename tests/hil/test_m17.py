# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""M17 on the radio (docs/spec/m17.md).

test_m17_bench: the Codec 2 benchmark (debuglink.md 3.8 op 45, m17.md 5), the CPU gate of ADR 006 5. The channel on
view becomes FM by a temporary mode change if it isn't (the benchmark runs in memory another air mode holds), the
benchmark runs to its end, and the channel's mode is put back. Pass: every frame run and both hashes as a host
computes them (m17.bench_ok=1). The RTOS heap (the tasks view: free now, and the least since start, which then counts
the benchmark task's 2 KB stack) is printed before and after the run. The share of the 20 ms frame is printed, not
judged: the owner records it per radio in the bring-up records, and the gate decides M17 per platform (encode at
most 50 %; the receive path, step 2, at most 60 %). Nothing is sent.

test_m17_rx_caller (manual): a second M17 radio calls this one on the channel on view (an M17 channel). Pass: within
CALL_WAIT_S m17.rx_calls rises; the call's m17.rx.src is a callsign (1 to 9 characters of A-Z, 0-9, space, /, - and
.), m17.rx.dst one too or @ALL (BROADCAST), m17.rx.can 0-15 and, when the radio does not hear every CAN
(m17.run.any=0), the channel's CAN (m17.run.can) with m17.rx.deny none. The three are printed for the bring-up record.
Nothing is sent.
"""
import re
import time

import pytest

from rfoundry_hil import as_int, skip

BENCH_S = 60.0
CALL_WAIT_S = 120.0
M17_CALL = re.compile(r"[A-Z0-9 /.\-]{1,9}")


@pytest.mark.feature("m17")
def test_m17_bench(radio):
    radio.go_home()
    if radio.core().get("hotspot") == "1":
        skip("state", "the radio is in hotspot mode")
    if radio.view(["m17"]).get("m17.built") != "1":
        skip("not_built", "built without CONFIG_M17")
    snap = radio.snapshot()
    mode0 = radio.core().get("mode")
    h0 = radio.view(["tasks"])
    try:
        if mode0 != "fm":
            radio.link.dmr_fields(mode="fm")
            radio.wait_for(lambda x: x.get("mode") == "fm", 3.0, what="the channel in FM")
        v = radio.link.m17_bench(timeout=BENCH_S)
    finally:
        if mode0 != "fm":
            if snap["vfo"] == "1":      # the VFO's mode is its own: restore() only drops a channel's mode for now
                radio.link.dmr_fields(mode=mode0)
            radio.restore(snap)
    h1 = radio.view(["tasks"])
    print(f"\nm17 heap: free {h0.get('tasks.heap_free')} B before, {h1.get('tasks.heap_free')} B after; least since "
          f"start {h0.get('tasks.heap_min_free')} B before, {h1.get('tasks.heap_min_free')} B after the run")
    print(f"m17 bench: encode {v.get('m17.enc_us')} us avg ({v.get('m17.enc_pct')} %), "
          f"{v.get('m17.enc_max_us')} us max ({v.get('m17.enc_max_pct')} %); "
          f"decode {v.get('m17.dec_us')} us avg ({v.get('m17.dec_pct')} %), "
          f"{v.get('m17.dec_max_us')} us max ({v.get('m17.dec_max_pct')} %)")
    assert v.get("m17.bench") == "done", f"the benchmark did not finish: {v.get('m17.bench')}"
    assert (as_int(v.get("m17.enc_frames")) or 0) == 300 and (as_int(v.get("m17.dec_frames")) or 0) == 64, v
    assert v.get("m17.bench_ok") == "1", \
        f"the codec computed other values than on a host: enc {v.get('m17.enc_hash')} dec {v.get('m17.dec_hash')}"
    if mode0 != "fm":
        radio.wait_for(lambda x: x.get("mode") == mode0, 3.0, what=f"mode {mode0} back")


@pytest.mark.feature("m17", owner="put the radio on an M17 channel, then call it from a second M17 radio: a voice call "
                                  "of a few seconds, the second radio's CAN the channel's")
@pytest.mark.manual
def test_m17_rx_caller(radio):
    radio.go_home()
    if radio.core().get("hotspot") == "1":
        skip("state", "the radio is in hotspot mode")
    v0 = radio.view(["m17"])
    if v0.get("m17.built") != "1":
        skip("not_built", "built without CONFIG_M17")
    if "m17.rx.can" not in v0:
        skip("not_built", "firmware without the m17.rx.src, .dst and .can view keys")
    if v0.get("m17.on") != "1":
        skip("state", "the channel on view is not an M17 channel")
    calls0 = as_int(v0.get("m17.rx_calls")) or 0
    print(f"\ncall this radio from a second M17 radio within {CALL_WAIT_S:.0f} s")
    end = time.monotonic() + CALL_WAIT_S
    v = v0
    while time.monotonic() < end:
        v = radio.view(["m17"])
        if (as_int(v.get("m17.rx_calls")) or 0) > calls0 and v.get("m17.rx") == "0":
            break                       # the call heard and ended: its fields are complete
        time.sleep(0.5)
    else:
        pytest.fail(f"no M17 call heard in {CALL_WAIT_S:.0f} s (m17.rx_calls {v.get('m17.rx_calls')})")
    src, dst, can = v.get("m17.rx.src", ""), v.get("m17.rx.dst", ""), as_int(v.get("m17.rx.can"))
    print(f"m17 caller: src {src!r} dst {dst!r} can {can} (deny {v.get('m17.rx.deny')}, played {v.get('m17.rx.played')})")
    assert M17_CALL.fullmatch(src) and src.strip(), f"m17.rx.src is not a callsign: {src!r}"
    assert dst == "@ALL" or (M17_CALL.fullmatch(dst) and dst.strip()), f"m17.rx.dst is not a callsign or @ALL: {dst!r}"
    assert can is not None and 0 <= can <= 15, f"m17.rx.can out of range: {v.get('m17.rx.can')}"
    if v.get("m17.run.any") == "0":
        assert can == as_int(v.get("m17.run.can")), f"CAN {can} heard, the channel's is {v.get('m17.run.can')}"
        assert v.get("m17.rx.deny") == "none" and v.get("m17.rx.played") == "1", v
