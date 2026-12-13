// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The NXDN ID directory (static/js/codeplug/nxdnid.js, docs/spec/nxdn-iddb.md): the nxdn.csv check, the bytes, where they
// go after each DMR ID database, the room, and writes to a simulated radio (tests/host/cpsSim) read back by the radio's
// own lookup: the same number in both namespaces, an update that leaves the DMR database alone, a write cut short and
// tried again. Every entry is made up; no registry data.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, writeFileSync, mkdtempSync, rmSync } from "node:fs";
import { spawn, spawnSync } from "node:child_process";
import { join } from "node:path";
import { tmpdir } from "node:os";

import { CodeplugImage } from "../static/js/codeplug/image.js";
import * as iddb from "../static/js/codeplug/iddb.js";
import * as nxdn from "../static/js/codeplug/nxdnid.js";
import { CpsSerial, dbEnd } from "../static/js/codeplug/transport.js";
import { writeNxdn, eraseNxdn } from "../static/js/codeplug/sources/output.js";
import { iddbState } from "../static/js/editor/writeparts.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const fx = JSON.parse(readFileSync(join(DIR, "codeplug.json"), "utf8"));
const RADIOS = [{ id: "sim", codeplug: { base: 0, end: 0xE00000, names: ["sim"] } }];
const AREA1 = 0x50000, AREA2 = 0xD8000;

const CSV = "RADIO_ID,CALLSIGN,FIRST_NAME,LAST_NAME,CITY,STATE,COUNTRY\r\n";
const units = (n, from = 1, step = 3) => Array.from({ length: n }, (_, i) => ({ id: from + step * i, call: `N${i % 10}X${String.fromCharCode(65 + (i % 26))}${i}`.slice(0, 8) }));
const csvOf = (list) => CSV + list.map((u) => `${u.id},${u.call},Test,Person,Town,ST,Nowhere`).join("\r\n") + "\r\n";
const blank = () => CodeplugImage.from(new Uint8Array(0));
const dmrRecs = (n, from = 1000, step = 1) => Array.from({ length: n }, (_, i) => ({ id: from + step * i, text: `D${from + step * i} Name` }));

test("nxdn.csv: columns by name, quoting, BOM, and every kind of bad row reported once", () => {
	const text = "﻿radio_id,\"Callsign\",FIRST_NAME,LAST_NAME,CITY,STATE,COUNTRY\n" +
		"100,n0abc,Ann,\"Smith, Jr\",\"Pine \"\"Grove\"\"\",CA,United States\n" +
		"5, K9XYZ ,Bob,,,,\n" +
		"5,K9XYZ,Bob,,,,\n" +		// the same row again
		"5,W1OTHER,Carl,,,,\n" +		// another callsign for an ID taken
		"0,K0ZERO,,,,,\n" +
		"65520,K0BIG,,,,,\n" +
		"65519,K9LAST,,,,,\n" +
		"12a,K0BAD,,,,,\n" +
		"77,,,,,,\n" +
		"78,K0 SPACE,,,,,\n" +
		"79,ABCDEFGHIJKLMNOPQ,,,,,\n" +
		"80\n" +
		"81,VE3ABC/P,,,,,\n";
	const r = nxdn.parseCsv(text);
	assert.deepEqual(r.units, [{ id: 5, call: "K9XYZ" }, { id: 81, call: "VE3ABC/P" }, { id: 100, call: "N0ABC" }, { id: 65519, call: "K9LAST" }]);
	assert.equal(r.rows, 13);
	assert.equal(r.duplicates, 1);
	assert.deepEqual(r.problems.map((p) => [p.row, p.code]), [[5, "conflict"], [6, "id_range"], [7, "id_range"], [9, "id"], [10, "call_missing"],
		[11, "call"], [12, "call_long"], [13, "short"]]);
	assert.deepEqual(r.problems[0].params, { id: 5, kept: "K9XYZ", value: "W1OTHER" });
	// semicolons (a spreadsheet in a decimal-comma locale) and a file of the wrong kind
	assert.deepEqual(nxdn.parseCsv("RADIO_ID;CALLSIGN\n7;k1aa\n").units, [{ id: 7, call: "K1AA" }]);
	assert.deepEqual(nxdn.parseCsv("RADIO_ID,NAME\n1,x\n").problems, [{ row: 1, code: "no_columns" }]);
	assert.deepEqual(nxdn.parseCsv("").problems, [{ row: 1, code: "no_columns" }]);
});

test("the directory's bytes round-trip, and a damaged one reads as none", () => {
	const list = units(500);
	const img = blank();
	const r = nxdn.place(img, list);
	assert.equal(r.count, 500);
	assert.equal(r.bytes, nxdn.PAGE + 500 * (2 + nxdn.widthOf(list)));
	const got = nxdn.read(img.bytes);
	assert.equal(got.start, nxdn.PAGE);	// no DMR database: page 1
	assert.deepEqual(got.units, list);
	assert.equal(nxdn.extent(img.bytes), AREA1 + nxdn.PAGE + r.bytes);
	const bad = img.clone();
	bad.bytes[AREA1 + nxdn.PAGE + nxdn.PAGE + 7] ^= 1;
	assert.equal(nxdn.read(bad.bytes), null);
	const head = img.clone();
	head.bytes[AREA1 + nxdn.PAGE + 4] ^= 1;
	assert.equal(nxdn.readHeaderAt(head.bytes), null);
	nxdn.erase(img);
	assert.equal(nxdn.read(img.bytes), null);
	assert.deepEqual(nxdn.ranges(img.bytes), [[AREA1 + nxdn.PAGE, AREA1 + nxdn.PAGE + nxdn.HEADER]]);
});

test("the directory follows each DMR database format, and moves with it", () => {
	for (const format of ["N", "C"]) {
		const img = blank();
		iddb.write(img, dmrRecs(2000), { format });
		const end = nxdn.dmrEnd(img.bytes);
		assert.ok(end > 0);
		const list = units(300);
		nxdn.place(img, list);
		assert.equal(nxdn.read(img.bytes).start, Math.ceil(end / nxdn.PAGE) * nxdn.PAGE, format);
		// the DMR database rewritten bigger: the directory goes after its new end, whole
		const r = iddb.write(img, dmrRecs(9000), { format });
		assert.equal(r.nxdnDropped, undefined);
		const moved = nxdn.read(img.bytes);
		assert.ok(moved.start >= nxdn.dmrEnd(img.bytes), format);
		assert.deepEqual(moved.units, list);
		assert.equal(iddb.read(img.bytes).length, 9000, `${format}: the DMR database kept whole`);
		// and back to page 1 when the DMR database goes
		iddb.erase(img);
		assert.equal(nxdn.read(img.bytes).start, nxdn.PAGE);
		assert.deepEqual(nxdn.read(img.bytes).units, list);
	}
	// format n (area 2 in the voice prompts) and a header nobody reads: no place, nothing written
	const n = blank();
	iddb.write(n, dmrRecs(10), { format: "N" });
	n.bytes[AREA1 + 2] = 0x6E;
	assert.equal(nxdn.start(n.bytes), null);
	assert.throws(() => nxdn.place(n, units(3)), /nxdn_no_place/);
	assert.deepEqual(nxdn.ranges(n.bytes), []);
	const odd = blank();
	odd.bytes.set([0x49, 0x64, 0x4E, 0x10], AREA1);
	assert.equal(nxdn.start(odd.bytes), null);
});

test("the room: combined size shown, a directory past it refused, the DMR database never cut for it", () => {
	const img = blank();
	iddb.write(img, dmrRecs(28000), { format: "N", textLen: 16 });	// 12 + 28000 x 15 bytes: into area 2
	const dmr = nxdn.dmrEnd(img.bytes);
	const list = units(2000);
	const size = nxdn.sizeOf(list);
	const start = Math.ceil(dmr / nxdn.PAGE) * nxdn.PAGE;
	const fits = AREA2 + (start + size - 0x40000);	// an end that just holds both
	const p = nxdn.plan(img.bytes, list, fits);
	assert.deepEqual([p.start, p.bytes, p.dmr, p.total, p.fits], [start, size, dmr, start + size, true]);
	assert.equal(nxdn.plan(img.bytes, list, fits - 1).fits, false);
	const m = { base: img };
	const before = img.bytes.slice();
	assert.throws(() => writeNxdn(m, list, fits - 1), /nxdn_no_room/);
	assert.equal(m.base, img);
	assert.deepEqual(img.bytes, before);
	writeNxdn(m, list, fits);
	assert.equal(dbEnd(m.base.bytes), fits);
	assert.equal(iddb.read(m.base.bytes).length, 28000);
	// a DMR rebuild that leaves no room after it drops the directory and says so, never the reverse
	const r = iddb.write(m.base, dmrRecs(28300), { format: "N", textLen: 16, end: fits });	// past the page it ended in
	assert.equal(r.count, 28300);
	assert.equal(r.nxdnDropped, 2000);
	assert.equal(nxdn.read(m.base.bytes), null);
	// the editor's sizing on a file the size of RadioID's (20,355 usable rows; synthetic callsigns up to 6 characters)
	const big = Array.from({ length: 20355 }, (_, i) => ({ id: 1 + 3 * i, call: `K${String(i).padStart(5, "0")}` }));
	assert.equal(nxdn.sizeOf(big), 4096 + 20355 * 8);
});

test("the write box counts a directory alone, and undo of a removal offers the write", () => {
	const nx = { count: 12 };
	assert.equal(iddbState({ header: null, nxdn: nx, known: false, changed: true, skipped: false }).state, "changed");
	assert.equal(iddbState({ header: null, nxdn: null, known: false, changed: true, skipped: false }).state, "erase");
	const m = { base: blank() };
	writeNxdn(m, units(4));
	eraseNxdn(m);
	assert.equal(nxdn.readHeaderAt(m.base.bytes), null);
});

// cpsSim as a radio (codeplug.test.mjs simRadio)
function simRadio(args = []) {
	const d = mkdtempSync(join(tmpdir(), "rfoundry-nxdn-"));
	const dump = join(d, "flash.bin");
	const p = spawn(fx.cpssim, [...args, "--dump", dump], { stdio: ["pipe", "pipe", "inherit"] });
	const s = {
		buf: new Uint8Array(0),
		clear() { s.buf = new Uint8Array(0); },
		take(n) {
			const o = s.buf.slice(0, n);
			s.buf = s.buf.slice(n);
			return o;
		},
		async write(data) { p.stdin.write(data); },
		async close() {
			const done = new Promise((r) => p.on("close", r));
			p.stdin.end();
			await done;
			const flash = new Uint8Array(readFileSync(dump));
			rmSync(d, { recursive: true, force: true });
			return flash;
		},
	};
	p.stdout.on("data", (b) => {
		const n = new Uint8Array(s.buf.length + b.length);
		n.set(s.buf);
		n.set(b, s.buf.length);
		s.buf = n;
	});
	return s;
}

function withFlash(flash, fn) {
	const d = mkdtempSync(join(tmpdir(), "rfoundry-nxdn-img-"));
	try {
		const f = join(d, "flash.bin");
		writeFileSync(f, flash);
		return fn(f);
	} finally {
		rmSync(d, { recursive: true, force: true });
	}
}

// What the radio's own lookups say (dmr_iddb.c): the DMR database's and the directory's lines
function lookups(flash, dmr = [], units = []) {
	return withFlash(flash, (f) => {
		const r = spawnSync(fx.cpssim, ["--image", f, "--detail", ...dmr.flatMap((id) => ["--iddb", String(id)]),
			...units.flatMap((id) => ["--nxdn", String(id)])], { encoding: "utf8" });
		assert.equal(r.status, 0, r.stderr);
		return r.stdout.split("\n").filter((l) => /^(iddb|nxdn) /.test(l));
	});
}

// A radio started on a flash image; its file goes when the radio closes
async function radioFrom(flash) {
	const d = mkdtempSync(join(tmpdir(), "rfoundry-nxdn-img-"));
	const f = join(d, "flash.bin");
	writeFileSync(f, flash);
	const s = simRadio(["--image", f]);
	const close = s.close;
	s.close = async () => {
		const out = await close();
		rmSync(d, { recursive: true, force: true });
		return out;
	};
	const tr = new CpsSerial(s);
	await tr.identify(RADIOS);
	return { s, tr };
}

test("written to a radio: the same number names two stations, an update leaves the DMR database alone, a cut write is retried", async () => {
	// a DMR database and a directory, written fast in one go
	const s = simRadio(["--populate"]);
	const tr = new CpsSerial(s);
	await tr.identify(RADIOS);
	assert.equal(tr.nxdn, true);
	const have = await tr.read();
	const want = have.clone();
	iddb.write(want, dmrRecs(30000, 1000, 2), { format: "C" });
	const list = units(1500, 1000, 7);	// unit 1000 and DMR ID 1000 are two stations
	nxdn.place(want, nxdn.parseCsv(csvOf(list)).units, tr.end);
	const res = await tr.write(want, have, { iddb: true });
	await tr.verify(want, res.plan);
	await tr.finish();
	let flash = await s.close();
	assert.deepEqual(lookups(flash, [1000, 1001], [1000, 1007, 1001, 65520]), ["iddb count 30000", 'iddb 1000 "D1000 Name"', "iddb 1001 -",
		"nxdn count 1500", `nxdn 1000 "${list[0].call}"`, `nxdn 1007 "${list[1].call}"`, "nxdn 1001 -", "nxdn 65520 -"]);

	// read back: the editor gets the directory whole, by the same blocks
	let { s: s2, tr: tr2 } = await radioFrom(flash);
	const head = await tr2.readIddbHeader();
	assert.ok(tr2.iddbBytes(head) > nxdn.sizeOf(list));
	const back = await tr2.read();
	assert.deepEqual(nxdn.read(back.bytes).units, list);
	assert.equal(iddb.read(back.bytes).length, 30000);
	const part = await tr2.read({ iddb: false });
	await tr2.readIddb(await tr2.readIddbHeader());
	assert.equal(nxdn.read(part.bytes), null, "a read without the database leaves the directory too");

	// an update of the directory alone: no block of the DMR database, its header least of all
	const next = back.clone();
	const list2 = [...list.slice(1), { id: 65519, call: "K9LAST" }];
	nxdn.place(next, list2, tr2.end);
	const p = await tr2.plan(next, back, { iddb: true });
	const dmrTop = iddb.extent(next.bytes);
	assert.ok(p.plan.length > 0 && p.plan.every(([a]) => a >= Math.ceil(dmrTop / 4096) * 4096), "only the directory's blocks");
	const r2 = await tr2.write(next, back, { iddb: true });
	await tr2.verify(next, r2.plan);
	await tr2.finish();
	flash = await s2.close();
	assert.deepEqual(lookups(flash, [1000], [1000, 65519]), ["iddb count 30000", 'iddb 1000 "D1000 Name"', "nxdn count 1500", "nxdn 1000 -", 'nxdn 65519 "K9LAST"']);

	// cut short after a few blocks: the DMR database still reads, the directory reads as none (never a mix)
	({ s: s2, tr: tr2 } = await radioFrom(flash));
	const now = await tr2.read();
	const list3 = units(3000, 2, 5);
	const third = now.clone();
	nxdn.place(third, list3, tr2.end);
	const ctrl = new AbortController();
	let steps = 0;
	await assert.rejects(tr2.write(third, now, { iddb: true, signal: ctrl.signal, progress: () => { if (++steps === 3) ctrl.abort(); } }),
		(e) => e.code === "stopped");
	flash = await s2.close();
	assert.deepEqual(lookups(flash, [1000], [2, 1000]), ["iddb count 30000", 'iddb 1000 "D1000 Name"', "nxdn count 0", "nxdn 2 -", "nxdn 1000 -"]);

	// tried again: whole
	({ s: s2, tr: tr2 } = await radioFrom(flash));
	const again = await tr2.read();
	const r3 = await tr2.write(third, again, { iddb: true });
	await tr2.verify(third, r3.plan);
	await tr2.finish();
	flash = await s2.close();
	assert.deepEqual(lookups(flash, [1000], [2, 7, 3]), ["iddb count 30000", 'iddb 1000 "D1000 Name"', "nxdn count 3000",
		`nxdn 2 "${list3[0].call}"`, `nxdn 7 "${list3[1].call}"`, "nxdn 3 -"]);

	// over the CPS (a radio without the fast protocol): the same order, the DMR database whole
	const old = simRadio(["--populate", "--features", "FM,DMR,IDDB_COMPACT,NXDN_ID_LOOKUP"]);
	const tr4 = new CpsSerial(old);
	await tr4.identify(RADIOS);
	assert.equal(tr4.fast, null);
	const h4 = await tr4.read();
	const w4 = h4.clone();
	iddb.write(w4, dmrRecs(500), { format: "C" });
	nxdn.place(w4, units(40, 9, 11), tr4.end);
	const r4 = await tr4.write(w4, null, { iddb: true });
	await tr4.verify(w4, r4.plan);
	await tr4.finish();
	assert.deepEqual(lookups(await old.close(), [1000], [9, 20]), ["iddb count 500", 'iddb 1000 "D1000 Name"', "nxdn count 40",
		`nxdn 9 "${units(40, 9, 11)[0].call}"`, `nxdn 20 "${units(40, 9, 11)[1].call}"`]);
});

test("a directory too big for the radio's room is refused before anything is sent", async () => {
	const s = simRadio(["--populate"]);
	const tr = new CpsSerial(s);
	await tr.identify(RADIOS);
	const have = await tr.read();
	const want = have.clone();
	iddb.write(want, dmrRecs(100), { format: "C" });
	nxdn.place(want, units(10));
	// the image claims a room the radio doesn't have: the write is refused, the radio untouched
	const at = nxdn.headAddr(want.bytes);
	const small = Object.create(Object.getPrototypeOf(tr), Object.getOwnPropertyDescriptors(tr));
	Object.defineProperty(small, "end", { get: () => at + 100 });
	await assert.rejects(small.write(want, have, { iddb: true }), (e) => e.code === "iddb_too_big");
	const flash = await s.close();
	assert.deepEqual(lookups(flash, [], [1]), ["iddb count 0", "nxdn count 0", "nxdn 1 -"]);
});
