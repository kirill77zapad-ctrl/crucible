// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Caller ID planning (static/js/codeplug/callerid.js, docs/spec/nxdn-iddb.md 6): the NXDN projection after each DMR
// ID database in each radio's room, exact fits and variable widths, DMR priority through growth to zero and back,
// the user's answer to a reduction, the full source through undo, drafts, export and reopen, and the read prompt for
// a radio with NXDN callsigns and no DMR database. Every unit ID and callsign is made up. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { runInNewContext } from "node:vm";

// just enough DOM for dom.js h() (the reduction dialog's body)
class El {
	constructor(tag) {
		this.tag = tag;
		this.children = [];
		this.attrs = {};
	}
	append(...cs) { this.children.push(...cs); }
	setAttribute(k, v) { this.attrs[k] = v; }
	addEventListener(ev, f) { (this.listeners ??= {})[ev] = f; }
	get text() { return [this.textContent ?? "", ...this.children.map((c) => (typeof c === "string" ? c : c.text))].join(" "); }
}
globalThis.Node = El;
globalThis.document = { createElement: (t) => new El(t), body: { dataset: {} }, getElementById: () => null };
const { reductionDialog } = await import("../static/js/editor/nxdnpart.js");

import { CodeplugImage, IDDB_HEADER, EDITOR_REGIONS } from "../static/js/codeplug/image.js";
import { decode, encode, empty } from "../static/js/codeplug/model.js";
import * as iddb from "../static/js/codeplug/iddb.js";
import * as nxdn from "../static/js/codeplug/nxdnid.js";
import * as callerid from "../static/js/codeplug/callerid.js";
import { planIddb, commitIddb, planNxdn, commitNxdn, importOp, eraseOp, fitOp, eraseIddb, writeIddb } from "../static/js/codeplug/sources/output.js";
import { CpsSerial } from "../static/js/codeplug/transport.js";
import { FakeCpsRadio } from "../static/js/codeplug/fakecps.js";
import { History } from "../static/js/editor/undo.js";
import { equal } from "../static/js/flasher/bytes.js";

const AREA1 = 0x50000, AREA2 = 0xD8000, PAGE = 4096;
// Every radio's room as an image address (radios.json codeplug: end - base), the smallest included
const FIXTURES = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const ROOMS = Object.fromEntries(JSON.parse(readFileSync(`${FIXTURES}/radios.json`, "utf8")).radios
	.filter((r) => r.codeplug).map((r) => [r.id, r.codeplug.end - r.codeplug.base]));
const units = (n, from = 1, step = 1, len = 6) => Array.from({ length: n }, (_, i) => {
	const id = from + step * i;
	return { id, call: `N${String(id).padStart(len - 1, "0")}`.slice(0, len) };
});
const blank = () => CodeplugImage.from(new Uint8Array(0));
// A DMR header alone, as the radio measures the database: format N with rec-byte records, count of them
function dmrHeader(img, count, rec = 15, letter = 0x4E) {
	img.ensure(IDDB_HEADER[1]);
	img.bytes.fill(0xFF, IDDB_HEADER[0], IDDB_HEADER[1]);
	img.bytes.set([0x49, 0x64, letter, rec + 0x4A, 0x30, 0x30, 0x31, 0, count & 0xFF, (count >> 8) & 0xFF, (count >> 16) & 0xFF, count >>> 24], AREA1);
	return img;
}
const per1 = (rec) => Math.floor((0x40000 - 12) / rec);
const model = () => decode(encode(empty()));
const src = (list, cap = null) => ({ units: list, name: "nxdn.csv", cap });

// --- The projection ---

test("an exact fit: the last unit that fits is kept, one byte less leaves it out, and the width is the kept units' own", () => {
	const img = blank();
	// widths grow with the IDs: the 101st unit's 12-character callsign would widen every record
	const list = [...units(100, 1, 1, 6), { id: 500, call: "N0WIDECALL12" }];
	const p0 = callerid.project(img.bytes, src(list));
	assert.equal(p0.start, PAGE, "no DMR database: page 1, no dummy DMR header");
	assert.equal(p0.width, 12);
	assert.equal(p0.bytes, PAGE + 101 * 14);
	// a room that ends exactly after 100 records of width 6: the wide one doesn't fit, and the 100 keep width 6
	const end = AREA1 + PAGE + PAGE + 100 * 8;
	const p = callerid.project(img.bytes, src(list), end);
	assert.deepEqual([p.kept.length, p.width, p.bytes, p.reduced, p.excluded.map((u) => u.id)], [100, 6, PAGE + 800, true, [500]]);
	assert.equal(callerid.project(img.bytes, src(list), end - 1).kept.length, 99, "one byte less: one unit less");
	// room for the header page alone: none fit, and the plan says so (fit reaches zero)
	const zero = callerid.project(img.bytes, src(list), AREA1 + PAGE + PAGE + 7);
	assert.deepEqual([zero.kept.length, zero.bytes, zero.reduced], [0, 0, true]);
	// less than the header page: still nothing, never a negative room
	assert.equal(callerid.project(img.bytes, src(list), AREA1 + PAGE + 10).kept.length, 0);
	// the same inputs always give the same projection
	assert.deepEqual(callerid.project(img.bytes, src(list), end), p);
});

test("every DMR layout is measured as the radio measures it, across the seam, and the directory starts on the next page", () => {
	for (const [rec, count, letter] of [[15, 100, 0x4E], [15, per1(15) + 2525, 0x4E], [36, 7281 + 3, 0x41], [36, 100, 0x43]]) {
		const img = dmrHeader(blank(), count, rec, letter);
		const end = count <= per1(rec) ? 12 + count * rec : 0x40000 + (count - per1(rec)) * rec;
		assert.equal(nxdn.dmrEnd(img.bytes), end, `rec ${rec} count ${count}`);
		const p = callerid.project(img.bytes, src(units(10)));
		assert.equal(p.start, Math.ceil(end / PAGE) * PAGE);
		assert.equal(p.start % PAGE, 0);
		assert.ok(p.start >= end, "never inside the DMR database");
	}
	// format C's compact header: its size, already on a page
	const c = blank();
	iddb.write(c, Array.from({ length: 3000 }, (_, i) => ({ id: 1000 + i, text: `D${i}` })), { format: "C" });
	assert.equal(callerid.project(c.bytes, src(units(3))).start, iddb.readHeader(c.bytes).size);
	// format n (in the voice prompt area) or a header nobody reads: nothing placed, and the plan says why
	const n = dmrHeader(blank(), 10, 15, 0x6E);
	const p = callerid.project(n.bytes, src(units(3)));
	assert.deepEqual([p.place, p.kept.length, p.reduced], [false, 0, true]);
});

test("each radio's room: DMR keeps all it needs, NXDN fits in the rest down to none", () => {
	assert.ok(Object.keys(ROOMS).length > 3);
	const all = units(nxdn.UNIT_MAX, 1, 1, 8);	// every standard unit ID, 8-character callsigns
	assert.equal(nxdn.sizeOf(all), PAGE + nxdn.UNIT_MAX * 10);
	for (const [radio, end] of Object.entries(ROOMS)) {
		const room = nxdn.space(end);
		// an empty DMR database: page 1 on, as many as the room holds (on most radios every standard unit ID)
		assert.equal(callerid.project(blank().bytes, src(all), end).kept.length, Math.min(nxdn.UNIT_MAX, Math.floor((room - 2 * PAGE) / 10)), radio);
		// a DMR database that leaves room for exactly 1000 records after its last page
		const rec = 15, room1000 = PAGE + 1000 * 10;
		const dmrPages = Math.floor((room - room1000) / PAGE);
		const count = per1(rec) + Math.floor((dmrPages * PAGE - 0x40000) / rec);
		const img = dmrHeader(blank(), count, rec);
		const p = callerid.project(img.bytes, src(all), end);
		assert.ok(p.start + p.bytes <= room, `${radio}: inside the room`);
		assert.ok(p.kept.length >= 1000 && p.kept.length < 1000 + PAGE / 10, `${radio}: ${p.kept.length}`);
		assert.deepEqual(p.kept, all.slice(0, p.kept.length), "the lowest unit IDs");
		// the DMR database grows to the end of the room: no NXDN callsign fits, DMR loses nothing
		const full = dmrHeader(blank(), per1(rec) + Math.floor((room - 0x40000) / rec), rec);
		const z = callerid.project(full.bytes, src(all), end);
		assert.deepEqual([z.kept.length, z.reduced], [0, true], radio);
		assert.equal(nxdn.dmrEnd(full.bytes) <= room, true);
	}
	// 1 to 65519 unique IDs: an ID past the last, or a repeat, never reaches a projection
	assert.equal(callerid.cleanSource({ units: [{ id: 65520, call: "N0X" }] }), null);
	assert.equal(callerid.cleanSource({ units: [{ id: 0, call: "N0X" }] }), null);
	assert.equal(callerid.cleanSource({ units: [{ id: 5, call: "N0X" }, { id: 5, call: "N0Y" }] }), null);
	assert.equal(callerid.cleanSource({ units: [{ id: 5, call: "ABCDEFGHIJKLMNOPQ" }] }), null, "17 characters");
	assert.equal(callerid.cleanSource({ units: [{ id: 5, call: "n0x" }] }), null, "as stored: capitals");
	assert.deepEqual(callerid.cleanSource({ units: [{ id: 9, call: "B" }, { id: 2, call: "ABCDEFGHIJKLMNOP" }], cap: 1 }),
		{ units: [{ id: 2, call: "ABCDEFGHIJKLMNOP" }, { id: 9, call: "B" }], name: null, cap: 1 });
});

test("the same number in both namespaces: a DMR ID and an NXDN unit ID never take each other's place", () => {
	const m = model();
	writeIddb(m, [{ id: 3101, call: "D3101", name: "", last: "", city: "", state: "", country: "" }], { template: "{call}", textLen: 16 });
	const p = planNxdn(m, src([{ id: 3101, call: "N3101" }]));
	commitNxdn(m, p);
	assert.deepEqual(iddb.read(m.base.bytes), [{ id: 3101, text: "D3101" }]);
	assert.deepEqual(nxdn.read(m.base.bytes).units, [{ id: 3101, call: "N3101" }]);
});

// --- Plans on the model: DMR first, a reduction asked, the full list kept ---

const dmrUsers = (n) => Array.from({ length: n }, (_, i) => ({ id: 1000000 + i, call: `D${i}`, name: "", last: "", city: "", state: "", country: "" }));
// a room that holds the given DMR users in format N at 16 characters, the page after them, and n NXDN records of width 6
const roomFor = (dmrCount, nx) => {
	const end = 12 + dmrCount * 15;
	const at = Math.ceil(end / PAGE) * PAGE + PAGE + nx * 8;
	return at <= 0x40000 ? AREA1 + at : AREA2 + (at - 0x40000);
};

test("a DMR import that grows into the NXDN room is asked first; the answer keeps the full NXDN list, and room returns", () => {
	const m = model();
	const list = units(3000, 1, 2);
	commitNxdn(m, planNxdn(m, src(list)));
	assert.equal(nxdn.read(m.base.bytes).count, 3000);
	const end = roomFor(4000, 1200);
	// planned on a copy: nothing changes until the answer
	const before = m.base;
	const p = planIddb(m, importOp(dmrUsers(4000), { template: "{call}", textLen: 16, end, fmt: "N" }), end);
	assert.equal(m.base, before);
	assert.ok(p.proj.reduced);
	assert.equal(p.proj.kept.length, 1200);
	assert.throws(() => commitIddb(m, p), /nxdn_reduce_unapproved/, "never without an answer");
	assert.equal(m.base, before, "unchanged after the refusal");
	// the answer: the lowest 1200 unit IDs, and the DMR database whole
	const r = commitIddb(m, p, "subset");
	assert.deepEqual([r.count, r.dropped, r.nxdn, r.excluded], [4000, 0, 1200, 1800]);
	assert.deepEqual(nxdn.read(m.base.bytes).units, list.slice(0, 1200));
	assert.equal(iddb.read(m.base.bytes).length, 4000);
	assert.deepEqual(callerid.sourceOf(m).units, list, "the full list is kept");
	assert.equal(callerid.sourceOf(m).cap, 1200);
	// the DMR database grows to the end of the room: DMR only, zero NXDN callsigns, still the full list
	const end0 = roomFor(4000, 0) - PAGE;
	const p0 = planIddb(m, importOp(dmrUsers(4000 + Math.floor((end0 - roomFor(4000, 0) + PAGE) / 15) + 200), { template: "{call}", textLen: 16, end: end0, fmt: "N" }), end0);
	assert.deepEqual([p0.proj.kept.length, p0.proj.reduced], [0, true]);
	commitIddb(m, p0, "dmr_only");
	assert.equal(nxdn.readHeaderAt(m.base.bytes), null);
	assert.equal(callerid.sourceOf(m).units.length, 3000);
	// the DMR database removed: the user's choice holds (DMR only), until they place more
	eraseIddb(m, end);
	assert.equal(nxdn.readHeaderAt(m.base.bytes), null);
	const more = planNxdn(m, { ...callerid.sourceOf(m), cap: null }, end);
	assert.equal(more.proj.reduced, false);
	commitNxdn(m, more);
	assert.deepEqual(nxdn.read(m.base.bytes).units, list, "restored whole when room returns");
	assert.equal(nxdn.read(m.base.bytes).start, PAGE);
});

test("a plan made on another image than the model's now is never applied", () => {
	const m = model();
	const p = planNxdn(m, src(units(5)));
	commitNxdn(m, planNxdn(m, src(units(2))));
	assert.throws(() => commitNxdn(m, p), /plan_stale/);
	assert.equal(nxdn.read(m.base.bytes).count, 2);
	const q = planIddb(m, eraseOp(), Infinity);
	commitNxdn(m, planNxdn(m, src(units(3))));
	assert.throws(() => commitIddb(m, q), /plan_stale/);
});

test("a DMR cut to fit (fitOp) never cuts DMR for NXDN, and plans the NXDN callsigns in what is left", () => {
	const m = model();
	writeIddb(m, dmrUsers(30000), { template: "{call}", textLen: 16 });
	commitNxdn(m, planNxdn(m, src(units(400))));
	// a smaller radio: the DMR database cut to what it has room for, by its own rule; NXDN gets what is left, here none
	const end = AREA2 + 100000;
	const p = planIddb(m, fitOp(end), end);
	assert.equal(p.res.count, iddb.capacity(15, end), "DMR alone decides its own cut");
	assert.equal(p.proj.kept.length, callerid.fitCount(units(400), nxdn.space(end) - p.proj.start - PAGE));
	assert.ok(p.proj.reduced);
	commitIddb(m, p, "dmr_only");
	assert.equal(iddb.readHeader(m.base.bytes).count, p.res.count);
	assert.equal(nxdn.readHeaderAt(m.base.bytes), null);
	assert.equal(callerid.sourceOf(m).units.length, 400);
});

test("undo and redo bring the source back with the image; a draft keeps it, a saved file keeps what is placed", () => {
	const m = model(), hist = new History();
	const list = units(50);
	hist.record(m, "add");
	commitNxdn(m, planNxdn(m, src(list)));
	hist.record(m, "fit");
	const end = AREA1 + PAGE + PAGE + 20 * 8;
	commitNxdn(m, planNxdn(m, src(list), end), "subset");
	assert.equal(nxdn.read(m.base.bytes).count, 20);
	assert.equal(callerid.sourceOf(m).cap, 20);
	hist.undo(m);
	assert.equal(nxdn.read(m.base.bytes).count, 50);
	assert.equal(callerid.sourceOf(m).cap, null);
	hist.redo(m);
	assert.equal(callerid.sourceOf(m).cap, 20);
	hist.undo(m);
	hist.undo(m);
	assert.equal(nxdn.readHeaderAt(m.base.bytes), null);
	assert.equal(callerid.sourceOf(m).units.length, 0);
	hist.redo(m);
	hist.redo(m);
	// a draft: the image and the source as stored (structured clone), checked on the way back
	const draft = structuredClone({ bytes: encode(m).bytes, nxdnSource: m.nxdnSource });
	const back = decode(CodeplugImage.from(draft.bytes));
	back.nxdnSource = callerid.cleanSource(draft.nxdnSource);
	assert.deepEqual(callerid.sourceOf(back), { units: list, name: "nxdn.csv", cap: 20 });
	// a damaged or old draft: the image's own callsigns
	back.nxdnSource = callerid.cleanSource({ units: "x" });
	assert.equal(callerid.sourceOf(back).units.length, 20);
	// a saved codeplug keeps its format: the placed callsigns only; the export keeps the full list
	const reopened = decode(CodeplugImage.from(encode(m).bytes));
	assert.equal(callerid.sourceOf(reopened).units.length, 20);
	const csv = callerid.toCsv(callerid.sourceOf(m).units);
	assert.deepEqual(nxdn.parseCsv(csv).units, list, "the export reads back as an import");
	assert.equal(nxdn.parseCsv(csv).problems.length, 0);
});

test("the reduction question: keep the ones that fit, DMR only, or cancel with nothing changed", () => {
	const shown = [];
	const api = {
		t: (k, p) => (p ? `${k} ${JSON.stringify(p)}` : k),
		dialog: (title, body, ok, onOk) => {
			const d = { title, body, ok, onOk, closed: false, close() { d.closed = true; } };
			shown.push(d);
			return d;
		},
	};
	const img = blank();
	const proj = callerid.project(img.bytes, src(units(30)), AREA1 + PAGE + PAGE + 10 * 8);
	const answers = [];
	reductionDialog(api, proj, (c) => answers.push(c), { radio: "Radio", installed: units(30), liveNx: { count: 30 } });
	const d = shown.pop();
	assert.match(d.ok, /editor\.callerid\.keep_fit/);
	const text = d.body.map((x) => x.text).join(" ");
	assert.match(text, /editor\.callerid\.excluded \{"n":20/);
	assert.match(text, /editor\.callerid\.lost \{"n":20/);
	assert.match(text, /editor\.callerid\.reduce_keep/);
	// cancel: the dialog closes without an answer
	assert.deepEqual(answers, []);
	d.onOk(() => {});
	assert.deepEqual(answers, ["subset"]);
	// DMR only, from its own button
	reductionDialog(api, proj, (c) => answers.push(c));
	const only = shown.pop().body.at(-1).children[0];
	only.listeners.click();
	assert.deepEqual(answers, ["subset", "dmr_only"]);
	// none fit: DMR only is the only answer offered
	reductionDialog(api, callerid.project(img.bytes, src(units(3)), AREA1 + PAGE + 100), (c) => answers.push(c));
	assert.equal(shown.pop().ok, null);
});

// --- The read prompt and what a read that skips the DMR database keeps (app.js readRadio) ---

const app = readFileSync(new URL("../static/js/editor/app.js", import.meta.url), "utf8");
const cut = (from, to) => {
	const a = app.indexOf(from), b = app.indexOf(to, a);
	assert.ok(a >= 0 && b > a, `${from} ... ${to}`);
	return app.slice(a, b);
};
const READ = cut("const IDDB_ASK", "const UPDATE_GAINS");
const RADIOS = [{ id: "r", name: "Radio", codeplug: { base: 0, end: 0xE00000, names: ["r"] } }];

// readRadio() against a simulated radio; skip: the answer to the long read's question
async function readWith(radio, { skip, rate = 100 }) {
	const S = { conn: null, dirty: false, history: { reset() {} } };
	const e = { asked: null, loaded: null };
	const tr = new CpsSerial(radio.stream());
	await tr.identify(RADIOS);
	S.conn = { transport: tr, radio: RADIOS[0], image: null, uid: null, cable: false, dbKnown: false, rate };
	const ctx = {
		S, performance, IDDB_HEADER, EDITOR_REGIONS, equal, h: (tag, attrs, ...c) => ({ tag, c }), t: (k, p) => (p ? `${k} ${JSON.stringify(p)}` : k),
		dbHeader: iddb.readHeader, nxdnHeader: nxdn.readHeaderAt, nxdnRanges: nxdn.ranges, nxdnPlace: nxdn.place, dbRanges: () => [], decode, diag: { note() {} },
		exclusive: (fn) => (e.run = fn()), connect: async () => S.conn, onLine: async () => {}, keepRadioImage() {}, refresh() {}, draftSoon() {},
		withProgress: (title, fn) => fn({ set() {} }, undefined), say() {}, offerUpdate() {}, convertDue: () => false, iddbEdited() {},
		confirmDialog() {}, upgradeIddb() {}, fail: async (stage, err) => { throw err; },
		load: (m, name, opts) => { e.loaded = m; S.model = m; S.iddbSkipped = null; },
		dialog: (title, body, ok, onOk, onClose) => {
			e.asked = { title, text: body.map((x) => x.c.join(" ")).join(" ") };
			if (!skip) onOk(() => {});
			onClose();
		},
	};
	runInNewContext(READ, ctx);
	await ctx.readRadio();
	await e.run;
	return { ...e, S, tr };
}

test("a radio with NXDN callsigns and no DMR database is read whole without asking: only the DMR database is offered", async () => {
	const img = encode(empty());
	const list = units(3000, 1, 3);
	nxdn.place(img, list);
	const radio = new FakeCpsRadio({ board: "r", image: img.bytes, features: "FM,DMR,NXDN,NXDN_ID_LOOKUP", release: "v0.15.0" });
	const r = await readWith(radio, { skip: true, rate: 100 });
	assert.equal(r.asked, null, "no question, even at a slow rate");
	assert.equal(r.S.iddbSkipped, null);
	assert.equal(r.S.conn.dbKnown, true);
	assert.deepEqual(nxdn.read(r.loaded.base.bytes).units, list);
});

// A radio with a DMR database of 2000 names and 500 NXDN callsigns
function radioWithBoth() {
	const img = encode(empty());
	iddb.write(img, Array.from({ length: 2000 }, (_, i) => ({ id: 1000 + i, text: `D${i}` })), { format: "N", textLen: 16 });
	nxdn.place(img, units(500));
	return { img, radio: new FakeCpsRadio({ board: "r", image: img.bytes, features: "FM,DMR,NXDN,NXDN_ID_LOOKUP", release: "v0.15.0" }) };
}

test("a slow read that skips the DMR database still reads the NXDN callsigns alone, unit by unit", async () => {
	const { img, radio } = radioWithBoth();
	const r = await readWith(radio, { skip: true, rate: 100 });
	// asked about the DMR database alone, its own size
	assert.match(r.asked.text, /editor\.iddb_read\.text .*"n":2000/);
	assert.deepEqual([r.S.iddbSkipped.count, r.S.iddbSkipped.nxdn], [2000, 0]);
	assert.equal(iddb.readHeader(r.loaded.base.bytes), null, "the model's DMR header erased: a write leaves the radio's");
	// the radio's callsigns are the codeplug's, placed after its own (no) DMR database, as a saved file holds them
	assert.deepEqual(nxdn.read(r.loaded.base.bytes).units, units(500));
	assert.equal(nxdn.read(r.loaded.base.bytes).start, PAGE);
	// and the radio's bytes as known hold them where the radio does, after its DMR database
	assert.deepEqual(nxdn.read(r.S.conn.image.bytes).units, units(500));
	assert.equal(nxdn.read(r.S.conn.image.bytes).start, nxdn.start(img.bytes));
	assert.ok(equal(r.S.conn.liveHead, img.bytes.slice(IDDB_HEADER[0], IDDB_HEADER[1])), "the radio's DMR header kept to measure the room");
	assert.ok(equal(radio.spi.subarray(AREA1, AREA1 + 12), img.bytes.subarray(AREA1, AREA1 + 12)), "the radio untouched");
});

test("NXDN callsigns the radio holds that don't match their checksum are never taken into the codeplug", async () => {
	const { img, radio } = radioWithBoth();
	// one record byte changed on the radio: its records no longer match the header's CRC
	const at = 0x50000 + nxdn.start(img.bytes) + PAGE + 2;
	radio.spi[at] ^= 0x01;
	const r = await readWith(radio, { skip: true, rate: 100 });
	assert.deepEqual([r.S.iddbSkipped.count, r.S.iddbSkipped.nxdn], [2000, 500], "said to be on the radio, unread");
	assert.equal(nxdn.readHeaderAt(r.loaded.base.bytes), null);
});

// --- One path for every caller ID plan (app.js runPlan) and the room after a skipped DMR database (nxdnMeasure) ---

const PLAN = cut("function runPlan(", "// A DMR change (an output.js op)");

// runPlan() with a model and a connection; a reduction's question kept to answer later (e.answer)
function planner(m) {
	const S = { model: m, conn: { id: 1 }, iddbSkipped: null, dbEdits: { dmr: false, nxdn: false } };
	const e = { said: null, changes: 0, marked: null };
	const ctx = {
		S, t: (k) => k, IDDB_HEADER, dbHeader: iddb.readHeader, refresh() {}, api: () => ({}),
		say: (text) => { e.said = text; },
		change: (label, fn) => { fn(); e.changes++; },
		iddbEdited: (kind) => { e.marked = kind; },
		reductionDialog: (api, proj, go) => { e.answer = go; },
	};
	runInNewContext(PLAN, ctx);
	return { e, S, ctx };
}

test("a reduction's answer is taken only for the codeplug, connection and room it was asked on; cancel changes nothing", () => {
	const list = units(50);
	const small = AREA1 + PAGE + PAGE + 20 * 8;
	const ask = (room) => {
		const r = planner(model());
		r.room = room;
		const plan = () => planNxdn(r.S.model, src(list), r.room);
		r.ctx.runPlan(plan(), { label: "add", kind: "nxdn", commit: commitNxdn, replan: plan });
		assert.ok(r.e.answer, "asked first");
		assert.equal(r.e.changes, 0, "nothing changed before the answer");
		return r;
	};
	// the radio plugged in again while the question waited
	let r = ask(small);
	r.S.conn = { id: 2 };
	r.e.answer("subset");
	assert.equal(r.e.said, "editor.callerid.plan_stale");
	assert.equal(nxdn.readHeaderAt(r.S.model.base.bytes), null);
	// another radio's room
	r = ask(small);
	r.room = small + 10 * 8;
	r.e.answer("subset");
	assert.equal(r.e.said, "editor.callerid.plan_stale");
	assert.equal(r.e.changes, 0);
	// another change to the codeplug meanwhile
	r = ask(small);
	r.S.model.base = r.S.model.base.clone();
	r.e.answer("dmr_only");
	assert.equal(r.e.said, "editor.callerid.plan_stale");
	// cancel: no answer, nothing changed
	r = ask(small);
	assert.equal(r.e.changes, 0);
	assert.equal(callerid.sourceOf(r.S.model).units.length, 0);
	// the same codeplug, connection and room: the subset placed, the full list kept, then restored whole when room returns
	r = ask(small);
	r.e.answer("subset");
	assert.equal(r.e.said, null);
	assert.equal(r.e.marked, "nxdn");
	assert.equal(nxdn.read(r.S.model.base.bytes).count, 20);
	assert.deepEqual(callerid.sourceOf(r.S.model), { units: list, name: "nxdn.csv", cap: 20 });
	const all = planNxdn(r.S.model, { ...callerid.sourceOf(r.S.model), cap: null }, Infinity);
	r.ctx.runPlan(all, { label: "more", kind: "nxdn", commit: commitNxdn, replan: () => null });
	assert.deepEqual(nxdn.read(r.S.model.base.bytes).units, list, "full restore");
	assert.deepEqual(nxdn.parseCsv(callerid.toCsv(callerid.sourceOf(r.S.model).units)).units, list, "and its export");
});

test("after a read that skipped the DMR database, the NXDN room is measured after the radio's DMR header", () => {
	const r = planner(model());
	const radio = dmrHeader(blank(), 20000);
	r.S.conn.liveHead = radio.bytes.slice(IDDB_HEADER[0], IDDB_HEADER[1]);
	r.S.iddbSkipped = { count: 20000, nxdn: 0 };
	const measure = r.ctx.nxdnMeasure();
	assert.ok(measure, "measured after the radio's DMR database");
	const end = nxdn.headAddr(radio.bytes) + PAGE + 30 * 8;
	const p = planNxdn(r.S.model, src(units(50)), end, measure);
	assert.equal(p.proj.start, nxdn.start(radio.bytes), "never page 1: the radio's DMR database is there");
	assert.deepEqual([p.proj.kept.length, p.proj.excluded.length], [30, 20], "the exclusions exact before any change");
	commitNxdn(r.S.model, p, "subset");
	assert.equal(nxdn.read(r.S.model.base.bytes).count, 30, "the codeplug places what the radio has room for");
	assert.equal(callerid.sourceOf(r.S.model).units.length, 50);
	// a codeplug with a DMR database of its own measures after its own; no skipped read, no live header
	dmrHeader(r.S.model.base, 10);
	assert.equal(r.ctx.nxdnMeasure(), null);
	const q = planner(model());
	assert.equal(q.ctx.nxdnMeasure(), null);
});
