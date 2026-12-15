# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""The NXDN ID directory on the radio (docs/spec/nxdn-iddb.md): the callsign the radio shows for an NXDN unit ID
(DL_CMD_IDDB with the NXDN namespace byte, debuglink.md 3.23) against the directory's own records, read through the
fast codeplug protocol (tools/cps_fast.py) and decoded by tools/nxdn_iddb_read.py from the spec. Read only: the radio's
directory is the test data, written beforehand with the web Codeplug Editor (NXDN caller ID); without one the test
skips. Unit IDs between two records and the special IDs are misses, and the DMR database reads the same after."""
from rfoundry_hil import skip
import pytest

import cps_fast
import nxdn_iddb_read


@pytest.mark.feature("nxdn_id_lookup")
def test_nxdn_directory_lookup(radio):
    if "NXDN_ID_LOOKUP" not in radio.features():
        skip("not_built", "built without CONFIG_NXDN_ID_LOOKUP")
    if "CPS_FAST" not in radio.features():
        skip("not_built", "built without CONFIG_CPS_FAST: the test reads the directory through it")
    info = radio.link.iddb(nxdn=True)
    if info["format"] != "X":
        skip("state", "the radio holds no NXDN ID directory: add one with the web Codeplug Editor (NXDN caller ID) "
                      "and write the radio")
    dmr = radio.link.iddb()
    with radio.released() as port:
        link = cps_fast.open_link(port=port, timeout=3.0)
        try:
            blocks = {}

            def get(addr, n):
                out = b""
                while n:
                    blk = addr & ~(cps_fast.BLOCK - 1)
                    if blk not in blocks:
                        blocks[blk] = link.read_block(blk)
                    k = min(n, blk + cps_fast.BLOCK - addr)
                    out += blocks[blk][addr - blk:addr - blk + k]
                    addr, n = addr + k, n - k
                return out

            d = nxdn_iddb_read.Directory(get, flash_start=link.info()["flash_start"])
            assert d.count == info["records"], f"read {d.count} records; the radio says {info}"
            runs = d.sample()
            bad = [(u, c, got["text"]) for run in runs for u, c in run
                   if not (got := link.iddb(u, nxdn=True))["found"] or got["text"] != c]
            misses = [a + 1 for run in runs for (a, _), (b, _) in zip(run, run[1:]) if b - a > 1][:10]
            misses += [0, 65520, 65535]
            found = [u for u in misses if link.iddb(u, nxdn=True)["found"]]
            after = link.iddb()
        finally:
            link.close()
    print(f"\n# NXDN directory: {d.count} units from offset {d.start:#x}, {sum(map(len, runs))} looked up, "
          f"{len(misses)} misses, {len(blocks)} blocks read; DMR database {dmr['format'] or 'none'} {dmr['records']}")
    assert not bad, f"{len(bad)} lookups differ: {bad[:3]}"
    assert not found, f"unit IDs in no record found: {found}"
    assert (after["format"], after["records"]) == (dmr["format"], dmr["records"]), "the DMR database changed"
