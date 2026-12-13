#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Reading the NXDN ID directory (docs/spec/nxdn-iddb.md) from the codeplug image through a callback that reads image
bytes, as tools/iddb_read.py reads the DMR ID database it follows. Written from the spec, apart from the radio's reader
(core/codeplug/dmr_iddb.c) and the web editor's (site/static/js/codeplug/nxdnid.js): tests/hil/test_nxdn_iddb.py
holds the records read here against the callsign the radio shows (DL_CMD_IDDB with the NXDN namespace byte).

    d = Directory(lambda addr, n: image[addr:addr + n])
    d.start, d.count, d.sample(), d.records()
"""
import zlib

import iddb_read

PAGE = 4096
UNIT_MAX = 65519
CALL_MAX = 16
RECORD_MAX = 4 + 3 * 48 // 4 + 8    # DMR_IDDB_RECORD_MAX: the longest DMR record the radio reads
COUNT_MAX = 0x400000                # the most DMR records the radio takes


class Directory:
    def __init__(self, get, flash_start=iddb_read.FLASH_START):
        """get(image address, n) -> n bytes. count stays 0 without a whole directory; start is None when the DMR
        database's end can't be told (nothing is looked for then)"""
        self.db = iddb_read.Database(get, flash_start=flash_start)
        self.count, self.start, self.width = 0, None, 0
        self.start = self._start(get(self.db.area1, iddb_read.HEADER))
        if self.start is None:
            return
        hd = self.db._db(self.start, 16)
        if hd[:3] != b"NX\x01" or int.from_bytes(hd[12:16], "little") != zlib.crc32(hd[:12]):
            return
        width, count = hd[3], int.from_bytes(hd[4:8], "little")
        if not 1 <= width <= CALL_MAX or not 1 <= count <= UNIT_MAX:
            return
        self.width, self.crc = width, int.from_bytes(hd[8:12], "little")
        self.count = count

    def _start(self, h):
        """The directory's database offset after the DMR database whose header is h (nxdn-iddb.md 2), or None where the
        radio doesn't look: format n, or a header it rejects (dmr_iddb.c). iddb_read.Database reads format C and N
        records only; the directory's place needs just the record size and count, which every format but C gives the
        same way (open-firmware-cps.md 7.5: N with 3-byte IDs, any other letter with 4-byte BCD IDs)"""
        if h[:2] != b"Id":
            return PAGE
        if h[2:4] == b"C\0":
            return self.db.size if self.db.format == "C" else None
        if h[2:3] == b"n" or h[3] < 0x4A:
            return None
        rec, n = h[3] - 0x4A, int.from_bytes(h[8:12], "little")
        if not (3 if h[2:3] == b"N" else 4) < rec <= RECORD_MAX or not 1 <= n <= COUNT_MAX:
            return None
        per1 = (iddb_read.AREA1_SIZE - iddb_read.HEADER) // rec
        end = iddb_read.HEADER + n * rec if n <= per1 else iddb_read.AREA1_SIZE + (n - per1) * rec
        return (end + PAGE - 1) // PAGE * PAGE

    def record(self, i):
        """Record i as (unit ID, callsign)"""
        rec = 2 + self.width
        r = self.db._db(self.start + PAGE + i * rec, rec)
        return int.from_bytes(r[:2], "little"), r[2:].split(b"\0", 1)[0].decode("ascii")

    def sample(self):
        """Runs of three records from the start, the middle and the end"""
        starts = sorted({max(0, min(c, self.count - 3)) for c in (0, self.count // 2, self.count - 1)})
        return [[self.record(i) for i in range(s, min(s + 3, self.count))] for s in starts] if self.count else []

    def records(self):
        """Every record, checked against the header's CRC (reads the whole directory)"""
        rec = 2 + self.width
        raw = self.db._db(self.start + PAGE, self.count * rec)
        if zlib.crc32(raw) != self.crc:
            raise ValueError("the records' CRC differs from the header's")
        return [self.record(i) for i in range(self.count)]
