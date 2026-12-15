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

import { CodeplugImage, IDDB_HEADER } from "../static/js/codeplug/image.js";
import * as iddb from "../static/js/codeplug/iddb.js";
import * as nxdn from "../static/js/codeplug/nxdnid.js";
import { CpsSerial, dbEnd, iddbRanges, NXDN_ONLY, callerIdKey } from "../static/js/codeplug/transport.js";
import { FastError, REASON } from "../static/js/codeplug/fastlink.js";
import { writeNxdn, eraseNxdn } from "../static/js/codeplug/sources/output.js";
import { iddbState, iddbScope } from "../static/js/editor/writeparts.js";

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

// cpsSim as a radio (codeplug.test.mjs simRadio). release: VERSION's release= (null: none, a development build); by
// default the first release the editor sends a directory to (nxdn-iddb.md 5.4)
function simRadio(args = [], { release = nxdn.MIN_NAME } = {}) {
	const d = mkdtempSync(join(tmpdir(), "rfoundry-nxdn-"));
	const dump = join(d, "flash.bin");
	const p = spawn(fx.cpssim, [...(release ? ["--release", release] : []), ...args, "--dump", dump], { stdio: ["pipe", "pipe", "inherit"] });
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

// A radio started on a flash image; its file goes when the radio closes. args: more of cpsSim's (its features)
async function radioFrom(flash, args = [], opts = {}) {
	const d = mkdtempSync(join(tmpdir(), "rfoundry-nxdn-img-"));
	const f = join(d, "flash.bin");
	writeFileSync(f, flash);
	const s = simRadio(["--image", f, ...args], opts);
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

// --- An NXDN change alone never writes the DMR database (nxdn-iddb.md 5.3) ---

// The 4 KB sectors of the DMR database in an image: its header's sector and every record's
const dmrSectors = (img) => new Set(iddbRanges(img).flatMap(([a, b]) => {
	const out = [];
	for (let s = Math.floor(a / 4096) * 4096; s < b; s += 4096) out.push(s);
	return out;
}));
// The DMR database's bytes in an image, to compare before and after
const dmrBytes = (img) => iddbRanges(img).map(([a, b]) => Array.from(img.bytes.subarray(a, b)).join(","));
const headOf = (img) => img.bytes.slice(IDDB_HEADER[0], IDDB_HEADER[1]);
const NONE = { dmr: false, nxdn: false }, NX = { dmr: false, nxdn: true };

test("an NXDN change alone is planned as the directory alone, on every path; add, update and delete", () => {
	const before = blank();
	iddb.write(before, dmrRecs(1), { format: "C" });
	nxdn.place(before, [{ id: 7, call: "N0AAA" }]);
	const dmr = dmrSectors(before);
	const cases = {
		update: (m) => nxdn.place(m.base, [{ id: 7, call: "N0BBB" }]),
		add: (m) => nxdn.place(m.base, [{ id: 7, call: "N0AAA" }, { id: 9, call: "N0CCC" }]),
		delete: (m) => eraseNxdn(m),
	};
	for (const [name, edit] of Object.entries(cases)) {
		const m = { base: before.clone() };
		edit(m);
		const after = m.base;
		// the editor's choice: the radio's DMR header is the codeplug's, so the directory goes alone
		const s = iddbScope({ iddb: true, edits: NX, live: headOf(before), want: headOf(after), known: true, dmr: true });
		assert.deepEqual(s, { scope: NXDN_ONLY, ask: null, refuse: null }, name);
		// the CPS (a radio without the fast protocol, or the fast protocol's fallback) plans no DMR sector
		const { plan } = CpsSerial.prototype.cpsPlan(after, before, { iddb: s.scope });
		const sectors = plan.map(([a]) => a);
		assert.ok(sectors.includes(nxdn.headAddr(after.bytes)), `${name}: the directory's header page`);
		assert.ok(!sectors.some((a) => dmr.has(a)), `${name}: no DMR sector (${sectors.map((x) => x.toString(16))})`);
		// a full replacement still covers the DMR database whole, as before
		assert.ok(CpsSerial.prototype.cpsPlan(after, before, { iddb: true }).plan.some(([a]) => a === AREA1), `${name}: full replacement`);
	}
});

test("which ID database write the editor asks for: DMR edits replace whole, an NXDN edit alone never writes or assumes a DMR header", () => {
	const radio = blank();
	iddb.write(radio, dmrRecs(5), { format: "C" });
	const live = headOf(radio), same = live.slice();
	const other = blank();
	iddb.write(other, dmrRecs(9), { format: "C" });
	const stale = headOf(other), none = new Uint8Array(32).fill(0xFF);
	const sc = (o) => iddbScope({ iddb: true, edits: NX, live, known: true, dmr: true, ...o });
	assert.deepEqual(iddbScope({ iddb: false, edits: NX, live, want: same, known: true, dmr: true }).scope, false);
	assert.equal(sc({ edits: { dmr: true, nxdn: true } }).scope, true, "a DMR edit: the database replaced whole");
	assert.equal(sc({ edits: NONE, want: stale }).scope, true, "no edit: the codeplug's database as it is, as before");
	assert.equal(sc({ want: same }).scope, NXDN_ONLY);
	assert.equal(sc({ want: stale }).refuse, "nxdn_dmr_changed", "the radio's DMR database changed since it was read");
	// a codeplug with no DMR database of its own (blank, a file with NXDN callsigns only, a read that skipped it): the
	// directory alone, placed after the radio's DMR header as read at the write; never an erase of the radio's database
	assert.deepEqual(sc({ want: none, known: false, dmr: false }), { scope: NXDN_ONLY, ask: null, refuse: null }, "a file with no DMR database");
	assert.deepEqual(sc({ want: none, known: false, dmr: false, skipped: true }), { scope: NXDN_ONLY, ask: null, refuse: null }, "a read that skipped the DMR database");
	assert.deepEqual(sc({ edits: NONE, want: none, known: false, dmr: false }), { scope: NXDN_ONLY, ask: null, refuse: null }, "nothing edited, no DMR database");
	assert.equal(sc({ want: none, known: true, dmr: false }).refuse, "nxdn_dmr_changed", "read with a DMR database the codeplug no longer has: stale");
	assert.equal(sc({ want: same, live: null }).refuse, "nxdn_dmr_changed", "an unread radio header");
	assert.deepEqual(sc({ want: stale, known: false, dmr: true }), { scope: true, ask: "replace", refuse: null }, "a file's own DMR database: asked");
});

// A radio holding a DMR database and a directory, written whole; features: the radio's (no CPS_FAST: the CPS only)
async function radioWithBoth(features = null) {
	const s = simRadio(["--populate", ...(features ? ["--features", features] : [])]);
	const tr = new CpsSerial(s);
	await tr.identify(RADIOS);
	const have = await tr.read();
	const want = have.clone();
	iddb.write(want, dmrRecs(3000, 1000, 2), { format: "C" });
	nxdn.place(want, units(200, 1000, 7), tr.end);
	const r = await tr.write(want, null, { iddb: true });
	await tr.verify(want, r.plan);
	await tr.finish();
	return s.close();
}

// Every sector or block a transport sends, by address
function recordWrites(tr) {
	const sent = [];
	const ws = tr.writeSector.bind(tr);
	tr.writeSector = (sector, runs) => {
		sent.push(sector);
		return ws(sector, runs);
	};
	if (tr.fl) {
		const fw = tr.fl.write.bind(tr.fl);
		tr.fl.write = (a, b, base) => {
			sent.push(a);
			return fw(a, b, base);
		};
	}
	return sent;
}

test("over the CPS: an NXDN update cut short and tried again writes no DMR sector, and the DMR database stays readable and the same", async () => {
	const CPS = "FM,DMR,IDDB_COMPACT,NXDN_ID_LOOKUP", only = ["--features", CPS];
	let flash = await radioWithBoth(CPS);
	let { s, tr } = await radioFrom(flash, only);
	assert.equal(tr.fast, null);
	const before = await tr.read();
	const dmr = dmrSectors(before), was = dmrBytes(before);
	const next = before.clone();
	const list = units(2500, 3, 9);
	nxdn.place(next, list, tr.end);
	const scope = iddbScope({ iddb: true, edits: NX, live: headOf(before), want: headOf(next), known: true, dmr: true }).scope;
	assert.equal(scope, NXDN_ONLY);
	let sent = recordWrites(tr);
	const ctrl = new AbortController();
	let steps = 0;
	// the editor's call: the CPS gets no baseline, so the codeplug goes whole, but the database never does
	await assert.rejects(tr.write(next, null, { iddb: scope, signal: ctrl.signal, progress: () => { if (++steps === 4) ctrl.abort(); } }),
		(e) => e.code === "stopped");
	assert.ok(sent.length > 0 && !sent.some((a) => dmr.has(a)), `no DMR sector: ${sent.map((x) => x.toString(16))}`);
	flash = await s.close();
	assert.deepEqual(lookups(flash, [1000, 6998], [3]), ["iddb count 3000", 'iddb 1000 "D1000 Name"', 'iddb 6998 "D6998 Name"', "nxdn count 0", "nxdn 3 -"]);

	// tried again, from what the radio holds now
	({ s, tr } = await radioFrom(flash, only));
	assert.equal(tr.fast, null);
	const now = await tr.read();
	assert.deepEqual(dmrBytes(now), was, "the DMR database byte for byte after the cut");
	sent = recordWrites(tr);
	const r = await tr.write(next, null, { iddb: scope });
	await tr.verify(next, r.plan);
	await tr.finish();
	assert.ok(!sent.some((a) => dmr.has(a)), "no DMR sector on the retry");
	flash = await s.close();
	assert.deepEqual(lookups(flash, [1000], [3, 12]), ["iddb count 3000", 'iddb 1000 "D1000 Name"', "nxdn count 2500",
		`nxdn 3 "${list[0].call}"`, `nxdn 12 "${list[1].call}"`]);
	({ s, tr } = await radioFrom(flash, only));
	assert.deepEqual(dmrBytes(await tr.read()), was, "the DMR database byte for byte after the retry");
	await s.close();
});

test("the fast protocol's fallback to the CPS keeps an NXDN change to the directory too", async () => {
	let flash = await radioWithBoth();
	const { s, tr } = await radioFrom(flash);
	assert.ok(tr.fast);
	const before = await tr.read();
	const dmr = dmrSectors(before), was = dmrBytes(before);
	const next = before.clone();
	nxdn.place(next, [{ id: 42, call: "N4FALL" }], tr.end);
	// the radio refuses the fast write as out of range: fastOr() hands the write to the CPS
	tr.fastWrite = async () => { throw new FastError("BEGIN", 0, REASON.RANGE); };
	const sent = recordWrites(tr);
	const r = await tr.write(next, before, { iddb: NXDN_ONLY });
	assert.ok(!r.plan.fast, "written by the CPS");
	assert.ok(sent.length > 0 && !sent.some((a) => dmr.has(a)), `no DMR sector: ${sent.map((x) => x.toString(16))}`);
	await tr.verify(next, r.plan);
	await tr.finish();
	flash = await s.close();
	assert.deepEqual(lookups(flash, [1000], [42, 1000]), ["iddb count 3000", 'iddb 1000 "D1000 Name"', "nxdn count 1", 'nxdn 42 "N4FALL"', "nxdn 1000 -"]);
	const again = await radioFrom(flash);
	assert.deepEqual(dmrBytes(await again.tr.read()), was);
	await again.s.close();
});

test("a blank radio: NXDN callsigns alone at page 1, no DMR header written, fast and CPS, read back by the radio's lookup", async () => {
	for (const features of [null, "FM,DMR,IDDB_COMPACT,NXDN_ID_LOOKUP"]) {
		const s = simRadio(["--populate", ...(features ? ["--features", features] : [])]);
		const tr = new CpsSerial(s);
		await tr.identify(RADIOS);
		assert.equal(!!tr.fast, !features);
		const have = await tr.read();
		assert.equal(iddb.readHeader(have.bytes), null);
		const want = have.clone();
		const list = units(700, 2, 4);
		nxdn.place(want, list, tr.end);
		assert.equal(nxdn.headAddr(want.bytes), AREA1 + 4096);
		const sent = recordWrites(tr);
		const r = await tr.write(want, have, { iddb: NXDN_ONLY });
		await tr.verify(want, r.plan);
		await tr.finish();
		assert.ok(!sent.includes(AREA1), "the DMR header's block never written");
		const flash = await s.close();
		assert.ok(flash.subarray(AREA1, AREA1 + 32).every((v) => v === 0xFF), "no dummy DMR database");
		assert.deepEqual(lookups(flash, [2], [2, 6, 3]), ["iddb count 0", "iddb 2 -", "nxdn count 700", `nxdn 2 "${list[0].call}"`,
			`nxdn 6 "${list[1].call}"`, "nxdn 3 -"]);
	}
});

test("the fast protocol's fallback cut short and tried again: no DMR sector either time, the DMR database byte for byte", async () => {
	let flash = await radioWithBoth();
	let { s, tr } = await radioFrom(flash);
	const before = await tr.read();
	const dmr = dmrSectors(before), was = dmrBytes(before);
	const next = before.clone();
	const list = units(2000, 5, 3);
	nxdn.place(next, list, tr.end);
	tr.fastWrite = async () => { throw new FastError("BEGIN", 0, REASON.RANGE); };
	let sent = recordWrites(tr);
	const ctrl = new AbortController();
	let steps = 0;
	await assert.rejects(tr.write(next, before, { iddb: NXDN_ONLY, signal: ctrl.signal, progress: () => { if (++steps === 3) ctrl.abort(); } }),
		(e) => e.code === "stopped");
	assert.ok(sent.length && !sent.some((a) => dmr.has(a)), "no DMR sector on the cut write");
	flash = await s.close();
	assert.deepEqual(lookups(flash, [1000], [5]), ["iddb count 3000", 'iddb 1000 "D1000 Name"', "nxdn count 0", "nxdn 5 -"]);
	({ s, tr } = await radioFrom(flash));
	const now = await tr.read();
	assert.deepEqual(dmrBytes(now), was, "after the cut");
	tr.fastWrite = async () => { throw new FastError("BEGIN", 0, REASON.RANGE); };
	sent = recordWrites(tr);
	const r = await tr.write(next, now, { iddb: NXDN_ONLY });
	await tr.verify(next, r.plan);
	await tr.finish();
	assert.ok(!sent.some((a) => dmr.has(a)), "no DMR sector on the retry");
	flash = await s.close();
	assert.deepEqual(lookups(flash, [1000], [5, 8]), ["iddb count 3000", 'iddb 1000 "D1000 Name"', "nxdn count 2000", `nxdn 5 "${list[0].call}"`, `nxdn 8 "${list[1].call}"`]);
	({ s, tr } = await radioFrom(flash));
	assert.deepEqual(dmrBytes(await tr.read()), was, "after the retry");
	await s.close();
});

test("the directory alone is checked again at the write: placement after the live DMR header, and inside the room", async () => {
	const flash = await radioWithBoth();
	const { s, tr } = await radioFrom(flash);
	const before = await tr.read();
	const want = before.clone();
	nxdn.place(want, units(50), tr.end);
	const sent = recordWrites(tr);
	// a room smaller than the directory: refused before anything is sent
	const small = Object.create(Object.getPrototypeOf(tr), Object.getOwnPropertyDescriptors(tr));
	Object.defineProperty(small, "end", { get: () => nxdn.extent(want.bytes) - 1 });
	await assert.rejects(small.write(want, before, { iddb: NXDN_ONLY }), (e) => e.code === "iddb_too_big" || e.code === "nxdn_no_place");
	assert.deepEqual(sent, []);
	await s.close();
});

test("an NXDN write placed after a missing or stale DMR header is refused before anything is sent, fast or CPS", async () => {
	for (const features of [null, "FM,DMR,IDDB_COMPACT,NXDN_ID_LOOKUP"]) {
		const flash = await radioWithBoth(features);
		const { s, tr } = await radioFrom(flash, features ? ["--features", features] : []);
		assert.equal(!!tr.fast, !features);
		const before = await tr.read();
		// a read that skipped the DMR database: the codeplug's header erased, so its directory would go to page 1
		const skipped = before.clone();
		skipped.bytes.fill(0xFF, IDDB_HEADER[0], IDDB_HEADER[1]);
		nxdn.place(skipped, [{ id: 5, call: "N5SKIP" }], tr.end);
		assert.equal(nxdn.headAddr(skipped.bytes), AREA1 + 4096, "inside the radio's DMR database");
		// a stale image: another DMR database than the radio's
		const stale = before.clone();
		iddb.write(stale, dmrRecs(10), { format: "C" });
		nxdn.place(stale, [{ id: 5, call: "N5OLD" }], tr.end);
		const sent = recordWrites(tr);
		for (const want of [skipped, stale]) {
			await assert.rejects(tr.write(want, before, { iddb: NXDN_ONLY }), (e) => e.code === "nxdn_dmr_changed");
		}
		assert.deepEqual(sent, [], "nothing sent");
		const out = await s.close();
		assert.deepEqual(lookups(out, [1000], [5, 1000]), ["iddb count 3000", 'iddb 1000 "D1000 Name"', "nxdn count 200", "nxdn 5 -", `nxdn 1000 "${units(200, 1000, 7)[0].call}"`]);
	}
});

test("the radio's NXDN callsigns read alone, checked as the radio checks them, and a write planned on other headers is refused", async () => {
	for (const features of [null, "FM,DMR,IDDB_COMPACT,NXDN_ID_LOOKUP"]) {
		const flash = await radioWithBoth(features);
		const { s, tr } = await radioFrom(flash, features ? ["--features", features] : []);
		const moved = tr.moved;
		const live = await tr.readNxdnLive();
		assert.equal(live.state, "ok");
		assert.deepEqual(live.dir.units, units(200, 1000, 7));
		// the directory alone: the DMR database's records (3000 of them) never cross the link
		assert.ok(tr.moved - moved < 64 * 1024, `moved ${tr.moved - moved} bytes`);
		const before = await tr.read();
		const key = callerIdKey(live.head);
		// a write planned on these headers, then the radio's directory rewritten by something else: refused, nothing sent
		const want = before.clone();
		nxdn.place(want, units(20, 5000, 1), tr.end);
		const other = before.clone();
		nxdn.place(other, units(200, 2000, 7), tr.end);
		const sent = recordWrites(tr);
		const swap = await tr.write(other, before, { iddb: NXDN_ONLY, expect: key }).then(() => null, (e) => e);
		assert.equal(swap, null, "the headers it was planned on: written");
		const after = await tr.read();
		sent.length = 0;
		await assert.rejects(tr.write(want, after, { iddb: NXDN_ONLY, expect: key }), (e) => e.code === "callerid_changed");
		await assert.rejects(tr.write(want, after, { iddb: true, expect: key }), (e) => e.code === "callerid_changed");
		assert.deepEqual(sent, [], "nothing sent");
		const out = await s.close();
		assert.deepEqual(lookups(out, [], [2000]), ["iddb count 3000", "nxdn count 200", `nxdn 2000 "${units(200, 2000, 7)[0].call}"`]);
	}
	// records that no longer match their CRC: "bad", never taken as the radio's
	const flash = await radioWithBoth();
	const at = nxdn.headAddr(flash) + nxdn.PAGE + 1;
	flash[at] ^= 0x40;
	const { s, tr } = await radioFrom(flash);
	const live = await tr.readNxdnLive();
	assert.deepEqual([live.state, live.dir], ["bad", null]);
	await s.close();
});

test("a 4-byte BCD DMR database whose format letter is C is measured by its records, as the radio measures it", () => {
	const b = blank();
	b.ensure(AREA1 + 12 + 36 * 100);
	// "Id", "C", record size 36 + 0x4A, version, 100 records: not format C's compact header (its byte 3 is 0)
	b.bytes.set([0x49, 0x64, 0x43, 36 + 0x4A, 0x30, 0x30, 0x31, 0, 100, 0, 0, 0], AREA1);
	assert.equal(nxdn.dmrEnd(b.bytes), 12 + 36 * 100);
	assert.equal(nxdn.start(b.bytes), 4096);
});

// --- The firmware the editor sends a directory to (nxdn-iddb.md 5.4): a release of at least v0.15.0 with the lookup ---

test("only a Crucible release of at least v0.15.0 that lists NXDN_ID_LOOKUP is verified for the directory", () => {
	const fw = (release, features = "FM,DMR,NXDN_ID_LOOKUP") => nxdn.firmware({ features, version: release === undefined ? {} : { release } });
	for (const r of ["v0.15.0", "v0.15.1", "v0.16.0", "v1.0.0", "v10.2.3"]) assert.deepEqual(fw(r), { ok: true, why: null, release: r }, r);
	for (const r of ["v0.14.9", "v0.14.0", "v0.9.99", "v0.0.1"]) assert.equal(fw(r).why, "old", r);
	// no release (a development build), RadioFoundry's calendar names, a suffix, a short or padded version
	for (const r of [undefined, null, "", "v26.11", "v26.12b1", "v0.15.0-beta.1", "v0.15", "0.15.0", "v0.015.0", " v0.15.0"]) assert.equal(fw(r).why, "unknown", String(r));
	assert.equal(fw("v0.15.0", "FM,DMR,NXDN").why, "no_feature");
	assert.equal(fw("v0.15.0", "").why, "no_feature");
	assert.deepEqual(nxdn.firmware(null), { ok: false, why: "unknown", release: null });
	assert.deepEqual(nxdn.releaseOf("v0.15.0"), [0, 15, 0]);
	assert.equal(nxdn.MIN_NAME, "v0.15.0");
});

test("firmware not verified for the directory gets none of it, fast, CPS or fallback; the DMR database still goes", async () => {
	const CPS = "FM,DMR,IDDB_COMPACT,NXDN_ID_LOOKUP";
	const cases = [
		{ name: "older release, fast", args: [], release: "v0.14.0", why: "old" },
		{ name: "no release, fast", args: [], release: null, why: "unknown" },
		{ name: "calendar release, CPS", args: ["--features", CPS], release: "v26.11", why: "unknown" },
		{ name: "release without the lookup, CPS", args: ["--features", "FM,DMR,IDDB_COMPACT"], release: "v0.15.0", why: "no_feature" },
		{ name: "older release, fallback", args: [], release: "v0.14.0", why: "old", fallback: true },
	];
	const start = await radioWithBoth();
	for (const c of cases) {
		const { s, tr } = await radioFrom(start, c.args, { release: c.release });
		assert.equal(tr.nxdn, false, c.name);
		assert.equal(tr.nxdnFw.why, c.why, c.name);
		if (c.fallback) tr.fastWrite = async () => { throw new FastError("BEGIN", 0, REASON.RANGE); };
		const before = await tr.read();
		const was = dmrBytes(before);
		const next = before.clone();
		nxdn.place(next, [{ id: 77, call: "N7NEW" }], tr.end);
		const full = before.clone();
		iddb.write(full, dmrRecs(40, 5000, 1), { format: "C" });
		nxdn.place(full, [{ id: 78, call: "N7FULL" }], tr.end);
		const sent = recordWrites(tr);
		for (const [want, scope] of [[next, NXDN_ONLY], [full, true]]) {
			await assert.rejects(tr.write(want, before, { iddb: scope }), (e) => e.code === "nxdn_unsupported" && e.params.why === c.why && e.params.min === "v0.15.0", `${c.name}: ${scope}`);
		}
		// a directory removed (header erased) is still the directory alone: refused too
		const gone = before.clone();
		nxdn.erase(gone);
		await assert.rejects(tr.write(gone, before, { iddb: NXDN_ONLY }), (e) => e.code === "nxdn_unsupported");
		assert.deepEqual(sent, [], `${c.name}: nothing sent`);
		// the DMR database without a directory still goes, as for any older firmware
		const dmrOnly = full.clone();
		nxdn.erase(dmrOnly);
		const r = await tr.write(dmrOnly, before, { iddb: true });
		await tr.verify(dmrOnly, r.plan);
		await tr.finish();
		const out = await s.close();
		assert.notDeepEqual(dmrBytes(CodeplugImage.from(out)), was, `${c.name}: the DMR database was written`);
		const look = lookups(out, [5000], [77, 78]);
		assert.equal(look[0], "iddb count 40", c.name);
		assert.ok(!look.some((l) => /N7NEW|N7FULL/.test(l)), `${c.name}: no new directory: ${look}`);
	}
	// the same radio on v0.15.0 takes the directory
	const { s, tr } = await radioFrom(start);
	assert.equal(tr.nxdn, true);
	const before = await tr.read();
	const next = before.clone();
	nxdn.place(next, [{ id: 77, call: "N7NEW" }], tr.end);
	const r = await tr.write(next, before, { iddb: NXDN_ONLY });
	await tr.verify(next, r.plan);
	await tr.finish();
	const look = lookups(await s.close(), [], [77]);
	assert.ok(look.includes("nxdn count 1") && look.includes('nxdn 77 "N7NEW"'), String(look));
});
