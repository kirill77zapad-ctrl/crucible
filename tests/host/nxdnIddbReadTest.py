#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""tools/nxdn_iddb_read.py against the radio's own reader (core/codeplug/dmr_iddb.c in cpsSim): an NXDN ID directory
(docs/spec/nxdn-iddb.md 2) after a DMR ID database in each layout the spec places it after, format N and the 4-byte
BCD formats (open-firmware-cps.md 7.5: any format letter but N and n), built here byte by byte with synthetic
entries, and the layouts the radio rejects (format n, a record too short or too long, no records), where neither
looks. Run by `make -C tests/host`."""
import os
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import iddb_read  # noqa: E402
import nxdn_iddb_read  # noqa: E402

AREA1 = iddb_read.FLASH_START + iddb_read.AREA1_OFF
FLASH = 16 * 1024 * 1024
failures = 0


def check(cond, what):
    global failures
    if not cond:
        print(f"FAIL {what}")
        failures += 1


def dmr(fmt, rec, count):
    """A DMR database header and count records of rec bytes (contents don't matter to the directory's place)"""
    return b"Id" + fmt + bytes([rec + 0x4A]) + b"001\0" + count.to_bytes(4, "little") + bytes(rec * count)


def directory(units):
    width = max(len(c) for _, c in units)
    recs = b"".join(u.to_bytes(2, "little") + c.encode().ljust(width, b"\0") for u, c in units)
    h = b"NX\x01" + bytes([width]) + len(units).to_bytes(4, "little") + zlib.crc32(recs).to_bytes(4, "little")
    return (h + zlib.crc32(h).to_bytes(4, "little")).ljust(nxdn_iddb_read.PAGE, b"\xff") + recs


def image_addr(o):
    """A database offset's image address: area 1, then area 2 (iddb-compact.md 2)"""
    if o < iddb_read.AREA1_SIZE:
        return AREA1 + o
    return iddb_read.FLASH_START + iddb_read.AREA2_OFF + o - iddb_read.AREA1_SIZE


def radio(flash, units):
    """The radio's directory count and the callsign it gives each unit ID ("-": none)"""
    with tempfile.TemporaryDirectory() as d:
        f = os.path.join(d, "flash.bin")
        with open(f, "wb") as out:
            out.write(flash)
        args = [os.path.join(HERE, "cpsSim"), "--image", f, "--detail"] + [a for u in units for a in ("--nxdn", str(u))]
        r = subprocess.run(args, capture_output=True, text=True, check=True)
    lines = [ln.split(" ", 2) for ln in r.stdout.splitlines() if ln.startswith("nxdn ")]
    count = int(next(ln[2] for ln in lines if ln[1] == "count"))
    return count, {int(ln[1]): ln[2].strip('"') for ln in lines if ln[1] != "count"}


UNITS = [(7, "N0AAA"), (300, "K9ZZ/P"), (65519, "W1LAST")]
CASES = [
    # (what, DMR database bytes, where the directory goes as a database offset, or None where nobody looks)
    ("no DMR database", b"", nxdn_iddb_read.PAGE),
    ("format N", dmr(b"N", 15, 20000), 12 + 15 * 20000),
    ("format - (4-byte BCD)", dmr(b"-", 20, 100), 12 + 20 * 100),
    ("format C letter with a record size (4-byte BCD)", dmr(b"C", 36, 9000), iddb_read.AREA1_SIZE + (9000 - (iddb_read.AREA1_SIZE - 12) // 36) * 36),
    ("format U (4-byte BCD), records into area 2", dmr(b"U", 48, 6000), iddb_read.AREA1_SIZE + (6000 - (iddb_read.AREA1_SIZE - 12) // 48) * 48),
    ("format n (area 2 in the voice prompts)", dmr(b"n", 15, 10), None),
    ("4-byte BCD record with no text", dmr(b"-", 4, 10), None),
    ("record longer than the radio reads", dmr(b"-", 49, 10), None),
    ("no records", dmr(b"-", 20, 0), None),
]

for what, db, start in CASES:
    flash = bytearray(b"\xff" * FLASH)
    flash[AREA1:AREA1 + len(db)] = db
    # where the directory is written: where the spec puts it, or where a reader that wrongly took this layout would
    at = start if start is not None else nxdn_iddb_read.PAGE * ((12 + 15 * 10) // nxdn_iddb_read.PAGE + 1)
    at = (at + nxdn_iddb_read.PAGE - 1) // nxdn_iddb_read.PAGE * nxdn_iddb_read.PAGE
    data = directory(UNITS)
    for i, x in enumerate(data):
        flash[image_addr(at + i)] = x
    get = lambda a, n: bytes(flash[a:a + n])  # noqa: E731
    d = nxdn_iddb_read.Directory(get)
    count, calls = radio(bytes(flash), [u for u, _ in UNITS] + [8])
    if start is None:
        check(d.start is None and d.count == 0, f"{what}: the tool looks for no directory (start {d.start})")
        check(count == 0, f"{what}: the radio looks for no directory ({count})")
        continue
    check(d.start == (start + nxdn_iddb_read.PAGE - 1) // nxdn_iddb_read.PAGE * nxdn_iddb_read.PAGE, f"{what}: start {d.start}")
    check(d.count == len(UNITS) and count == len(UNITS), f"{what}: count tool {d.count}, radio {count}")
    if d.count:
        check(d.records() == UNITS, f"{what}: records {d.records()}")
    check(all(calls.get(u) == c for u, c in UNITS) and calls.get(8) == "-", f"{what}: the radio's lookups {calls}")

print(f"nxdnIddbReadTest: {len(CASES)} layouts, {failures} failures")
sys.exit(1 if failures else 0)
