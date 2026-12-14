// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// What Write to Radio sends (editor/writeparts.js): the editor's own load, read check and write code, without a page,
// against simulated radios. Crucible issue 237: a name changed in the editor wasn't written.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { runInNewContext } from "node:vm";
import { CodeplugImage, EDITOR_REGIONS, IDDB_HEADER } from "../static/js/codeplug/image.js";
import { decode, encode, empty, newChannel } from "../static/js/codeplug/model.js";
import { decodeGeneral } from "../static/js/codeplug/records.js";
import { areaForWrite, decodeArea, getValue, putArea, setValue, encodeArea } from "../static/js/codeplug/kv.js";
import { CpsSerial, idDbEnd, iddbRanges, dbRanges, dbEnd, NXDN_ONLY, callerIdKey } from "../static/js/codeplug/transport.js";
import { readHeaderAt as nxdnHeader, ranges as nxdnRanges } from "../static/js/codeplug/nxdnid.js";
import * as nxdn from "../static/js/codeplug/nxdnid.js";
import { FakeCpsRadio } from "../static/js/codeplug/fakecps.js";
import { readHeader, write as writeDb, convert as convertDb } from "../static/js/codeplug/iddb.js";
import { readSlots, writeSlots, MARKER } from "../static/js/codeplug/keys.js";
import { equal } from "../static/js/flasher/bytes.js";
import { usableUid } from "../static/js/editor/identity.js";
import * as P from "../static/js/editor/writeparts.js";
import * as callerid from "../static/js/codeplug/callerid.js";
import { planIddb, commitIddb, importOp } from "../static/js/codeplug/sources/output.js";

const RADIOS = [{ id: "r", name: "Radio", codeplug: { base: 0, end: 0xE00000, names: ["r"] } }];
const app = readFileSync(new URL("../static/js/editor/app.js", import.meta.url), "utf8");
function source(from, to) {
	const a = app.indexOf(from), b = app.indexOf(to, a);
	assert.ok(a >= 0 && b > a, `${from} ... ${to} in app.js`);
	return app.slice(a, b);
}
const code = source("function load(", "// A codeplug made by another editor") +
	source("async function onLine(", "// The radio's bytes as now known kept") +
	source("async function planWrite(", "// The ID database rewritten") +
	source("function writeChosen(", "const list =") + source("function undo(", "document.addEventListener(\"keydown\"");

const NUMBER_KEYS = 0x000A, YSF = 0x0A06, UNKNOWN = 0x7001;
const keys = (n) => [MARKER, n, 0, 0, 0, 0, 0, 0, 0, 0];
const area = (img, vals) => putArea(img.bytes, Object.entries(vals).map(([k, v]) => ({ key: Number(k), value: Uint8Array.from(v) })));
// A codeplug whose every part says who made it
function codeplug(name, id, n) {
	const m = empty();
	m.channels.push(newChannel({ name: `${name} 1` }));
	Object.assign(m.general, { radioName: name, dmrId: id, bootLine1: name, bootLine2: "", groupHang: n });
	const img = encode(m);
	writeSlots(img.bytes, keys(n));
	area(img, { [NUMBER_KEYS]: [n, 1, 2], [YSF]: [n, n], [UNKNOWN]: [n] });
	return img;
}
const radio = (name, id, n, opts = {}) => new FakeCpsRadio({ board: "r", image: codeplug(name, id, n).bytes, uid: n * 0x11, ...opts });
const A = (o) => radio("ALPHA", 9990001, 1, o), B = (o) => radio("BRAVO", 9990002, 2, o);
const val = (b, k) => { const v = getValue(decodeArea(b).entries, k); return v ? [...v] : null; };
// what each part of a radio or image holds, by whose it is: the first word of every field agrees, or it is mixed
function who(b) {
	const g = decodeGeneral(b), m = decode(CodeplugImage.from(b));
	return {
		other: [m.channels.map((c) => c.name).join(), val(b, UNKNOWN)?.[0]].join(" "),
		identity: [g.radioName, g.dmrId, g.bootLine1, val(b, YSF)?.[0]].join(" "),
		radio: g.groupHang,
		keys: [readSlots(b)[1], val(b, NUMBER_KEYS)?.[0]].join(" "),
	};
}
const ALPHA = who(codeplug("ALPHA", 9990001, 1).bytes), BRAVO = who(codeplug("BRAVO", 9990002, 2).bytes);

// The editor with one codeplug open
function editor() {
	const e = { said: null, dialog: null, offered: null };
	const S = { conn: null, areaSource: null, history: { reset() {} }, iddbChanged: false, dbEdits: { dmr: false, nxdn: false } };
	const ctx = {
		S, ...P, areaForWrite, usableUid, encode, decodeArea, identityText: (g) => `${g.radioName} ${g.dmrId}`, idDbEnd, iddbRanges, dbRanges, dbEnd, nxdnHeader,
		IDDB_HEADER, NXDN_ONLY, callerIdKey, nxdnRanges, nxdnErase: nxdn.erase, nxdnRead: nxdn.read, project: callerid.project, sourceOf: callerid.sourceOf,
		applyNxdn: callerid.apply, against: callerid.against, idList: callerid.idList,
		offerNxdnFit: (c, x, ticks) => { e.reduced = { x, ticks: { ...ticks } }; }, NXDN_MIN: nxdn.MIN_NAME, confirmDialog: (text, label, go) => { e.confirm = { text, go }; }, hasDb: (b) => !!readHeader(b) || !!nxdnHeader(b), equal, decodeGeneral, CodeplugImage, convertDb, RangeError,
		RADIOS, dbHeader: readHeader, readSlots, keysReview: () => null, estimate: () => 1, fmtNum: String, madeFor: () => [],
		problems: () => [], t: (k) => k, list: (x) => x.join(), diag: { note() {} }, sizedRadio: (tr) => tr.radio,
		loadRadioImage: async () => null, keepRadioImage() {}, otherLayoutNote() {}, refresh() {}, show() {},
		draftSoon() { e.drafts = (e.drafts ?? 0) + 1; }, ensureStorage: async () => true, connect: async () => S.conn,
		exclusive: (fn) => fn(), withProgress: (title, fn) => fn({ set() {} }, undefined),
		fail: async (stage, err) => { throw err; },
		focusWrite() {},
		offerFit: (c, ticks) => { e.offered = { ...ticks }; },
		say: (text) => { e.said = text; },
		writeForm: (f) => ({ body: [], check: () => true, bind() { e.form = f; } }),
		partNames: ({ parts, db, ticked }) => ({ sent: [], kept: [...P.PARTS.filter((p) => parts[p].differs && !ticked[p]), ...(db.offered && !ticked.iddb ? ["iddb"] : [])] }),
		dialog: (title, body, ok, go) => { e.dialog = { go }; },
	};
	S.radios = RADIOS;
	runInNewContext(code, ctx);
	e.S = S;
	e.ctx = ctx;
	// another connection: to another radio, or to the same one plugged in again
	e.plug = (r) => {
		S.conn = { transport: new CpsSerial(r.stream()), radio: RADIOS[0], image: null, uid: null, cable: false, dbKnown: false };
	};
	e.swap = (r) => {
		S.conn.transport = new CpsSerial(r.stream());
	};
	e.open = (img, opts) => ctx.load(decode(img.clone()), "file", opts);
	e.read = async ({ iddb = true } = {}) => {
		const c = S.conn;
		await ctx.onLine(c);
		const img = await c.transport.read({ iddb });
		c.image = img.clone();
		c.dbKnown = true;
		ctx.load(decode(img), "radio", { fromRadio: true });
	};
	e.model = () => S.model;
	// Write to Radio: the dialog's boxes as they start, or null when it doesn't open
	e.ask = async () => {
		e.said = e.dialog = e.form = null;
		await ctx.planWrite();
		return e.form ? { ...e.form.ticked } : null;
	};
	// the boxes set and Write pressed
	e.write = async (boxes = {}) => {
		Object.assign(e.form.ticked, boxes);
		e.said = null;
		e.dialog.go(() => {});
		for (let i = 0; i < 500 && !e.said && !e.offered; i++) await new Promise((done) => setTimeout(done, 5));
		return e.said;
	};
	return e;
}
const NONE = { other: false, identity: false, radio: false, keys: false, iddb: false, person: null };
const ALL = { other: true, identity: true, radio: true, keys: true, iddb: false, person: null };
// over the CPS; simradios.test.mjs writes the parts with the fast protocol too
test("each part ticked alone goes, and the others stay the radio's", async () => {
	for (const part of P.PARTS) {
		const e = editor(), b = B();
		e.open(codeplug("ALPHA", 9990001, 1));
		e.plug(b);
		await e.ask();
		await e.write({ ...NONE, [part]: true });
		assert.deepEqual(who(b.spi), { ...BRAVO, [part]: ALPHA[part] }, part);
		// what wasn't sent is still the editor's, to save or send
		assert.deepEqual(who(encode(e.model()).bytes), ALPHA, part);
		await e.ask();
		await e.write(ALL);
		assert.deepEqual(who(b.spi), ALPHA, part);
		await e.ask();
		const left = e.form.choose();
		assert.ok(left.nothing && left.same, "nothing left to write");
	}
});

test("the radio's own VFOs stay when the other data isn't ticked, even where nothing else in it differs", async () => {
	const e = editor(), b = B(), live = 0x7590;
	e.open(codeplug("ALPHA", 9990001, 1));
	e.plug(b);
	await e.ask();
	await e.write({ ...NONE, other: true });
	b.spi[live] ^= 0xFF;
	const was = b.spi[live];
	await e.ask();
	assert.equal(e.form.parts.other.differs, false);
	await e.write({ ...NONE, keys: true });
	assert.equal(b.spi[live], was);
	assert.equal(who(b.spi).keys, ALPHA.keys);
});

test("keys and settings changed on the radio since it was read aren't put back", async () => {
	const e = editor(), b = B();
	e.plug(b);
	await e.read();
	writeSlots(b.spi, keys(7));
	const img = new CodeplugImage(b.spi);
	img.bytes.set(encodeArea(setValue(decodeArea(b.spi).entries, YSF, [9, 9]), b.spi.slice(0xE000, 0xF000)), 0xE000);
	e.model().channels[0].name = "Two";
	const start = await e.ask();
	assert.deepEqual(start, { ...NONE, other: true });
	await e.write();
	assert.equal(readSlots(b.spi)[1], 7);
	assert.deepEqual(val(b.spi, YSF), [9, 9]);
	// nor by a second write
	e.model().channels[0].name = "Three";
	await e.ask();
	await e.write();
	assert.equal(readSlots(b.spi)[1], 7);
	assert.deepEqual(val(b.spi, YSF), [9, 9]);
	assert.equal(who(b.spi).other.split(" ")[0], "Three");
});

test("a name changed in the editor starts ticked and is written (issue 237)", async () => {
	const e = editor(), a = A();
	e.plug(a);
	await e.read();
	e.model().general.radioName = "NEW";
	assert.deepEqual(await e.ask(), { ...NONE, identity: true });
	await e.write();
	assert.equal(decodeGeneral(a.spi).radioName, "NEW");
	assert.equal(e.said, "editor.write_done");
	// written: no longer a change for the next radio
	e.plug(B());
	assert.equal((await e.ask()).identity, false);
});

test("a name left unticked stays a change, and the codeplug unsaved", async () => {
	const e = editor(), a = A();
	e.plug(a);
	await e.read();
	e.model().general.radioName = "NEW";
	e.model().channels[0].name = "Two";
	e.S.dirty = true;
	await e.ask();
	await e.write({ identity: false });
	assert.equal(decodeGeneral(a.spi).radioName, "ALPHA");
	assert.equal(e.said, "editor.write.done_parts");
	assert.equal(e.S.dirty, true);
	assert.equal((await e.ask()).identity, true);
	await e.write();
	assert.equal(decodeGeneral(a.spi).radioName, "NEW");
	assert.equal(e.S.dirty, false);
});

test("one codeplug into several radios: each keeps its own name, and that is no unsaved change", async () => {
	const e = editor();
	e.open(codeplug("ALPHA", 9990001, 1));
	e.S.dirty = true;
	for (const r of [B(), radio("CHARLIE", 9990003, 3)]) {
		const before = who(r.spi);
		e.plug(r);
		const start = await e.ask();
		assert.equal(start.identity, false);
		assert.equal(start.keys, false);
		await e.write();
		assert.deepEqual(who(r.spi), { ...before, other: ALPHA.other });
		assert.equal(e.S.dirty, false);
	}
});

test("a radio with no DMR ID, or no name and the same ID, starts with the codeplug's identity", async () => {
	for (const [name, id, ticked] of [["", 0, true], ["BRAVO", 0, true], ["", 9990001, true], ["", 9990002, false], ["BRAVO", 9990002, false]]) {
		const e = editor();
		e.open(codeplug("ALPHA", 9990001, 1));
		e.plug(radio(name, id, 2));
		assert.equal((await e.ask()).identity, ticked, `${name} ${id}`);
	}
});

test("a draft: a change from before the reload is still one; one without its texts counts as changed", async () => {
	const img = codeplug("ALPHA", 9990001, 1), texts = P.partTexts(codeplug("OLD", 9990001, 1).bytes);
	for (const [opts, want] of [[{ texts }, [true, false]], [{ texts: null }, [true, true]], [undefined, [false, false]]]) {
		const e = editor();
		e.open(img, opts);
		e.plug(B());
		const s = await e.ask();
		assert.deepEqual([s.identity, s.keys], want);
	}
});

test("an opened file's systems and tags wait for Other data", async () => {
	const e = editor(), b = B();
	e.open(codeplug("ALPHA", 9990001, 1));
	e.plug(b);
	await e.ask();
	await e.write({ ...NONE, keys: true });
	await e.ask();
	await e.write({ ...NONE, other: true });
	assert.deepEqual(who(b.spi), { ...BRAVO, other: ALPHA.other, keys: ALPHA.keys });
});

test("a radio with no settings area, or a bad one, gets only the keys of the parts sent", async () => {
	for (const fill of [0xFF, 0x00]) {
		const e = editor(), b = B();
		b.spi.fill(fill, 0xE000, 0xF000);
		e.open(codeplug("ALPHA", 9990001, 1));
		e.plug(b);
		await e.ask();
		await e.write({ ...NONE, other: true });
		assert.equal(val(b.spi, YSF), null);
		assert.equal(val(b.spi, NUMBER_KEYS), null);
		assert.deepEqual(val(b.spi, UNKNOWN), [1]);
	}
});

test("a settings area of a later version is left as it is", async () => {
	const e = editor(), b = B();
	b.spi[0xE004] = 9;
	const was = b.spi.slice(0xE000, 0xF000);
	e.open(codeplug("ALPHA", 9990001, 1));
	e.plug(b);
	await e.ask();
	await e.write(ALL);
	assert.deepEqual(b.spi.slice(0xE000, 0xF000), was);
});

test("settings that don't fit together aren't written", async () => {
	const e = editor(), b = B(), img = codeplug("ALPHA", 9990001, 1);
	area(img, { [UNKNOWN]: new Array(2500).fill(1) });
	const r = new CodeplugImage(b.spi);
	area(r, { [YSF]: new Array(2500).fill(2) });
	b.spi.set(r.bytes.subarray(0xE000, 0xF000), 0xE000);
	e.open(img);
	e.plug(b);
	await e.ask();
	Object.assign(e.form.ticked, { ...NONE, other: true });
	assert.equal(e.form.choose().want, null);
	const n = b.writes.length;
	e.dialog.go(() => assert.fail("closed"));
	assert.equal(b.writes.length, n);
});

test("nothing ticked writes nothing", async () => {
	const e = editor(), b = B();
	e.open(codeplug("ALPHA", 9990001, 1));
	e.plug(b);
	await e.ask();
	Object.assign(e.form.ticked, NONE);
	assert.equal(e.form.choose().nothing, true);
	e.dialog.go(() => assert.fail("closed"));
	assert.deepEqual(who(b.spi), BRAVO);
});

test("a radio swapped on the cable, with a blank UID or its own, is read first", async () => {
	for (const uid of [0x00, 0xFF, 0x22]) {
		const e = editor(), b = B({ uid });
		e.plug(A({ uid: uid === 0x22 ? 0x11 : uid }));
		await e.read();
		e.swap(b);
		e.model().channels[0].name = "Two";
		await e.ask();
		await e.write({ ...NONE, other: true });
		assert.equal(who(b.spi).identity, BRAVO.identity);
		assert.equal(who(b.spi).keys, BRAVO.keys);
	}
});

// --- Another person's radio ---

const CHARLIE = { general: { radioName: "CHARLIE", dmrId: 9990003, bootLine1: "Hello", bootLine2: "" }, modes: { 103: { callsign: "K3CHA" } } };
const YSF_CALL = 0x0A00 + 103;
const call = (b) => val(b, YSF_CALL)?.map((x) => String.fromCharCode(x)).join("").replace(/\0+$/, "");

test("another person's identity goes out in this write, and the codeplug keeps its own", async () => {
	for (const other of [true, false]) {
		const e = editor(), b = B();
		e.open(codeplug("ALPHA", 9990001, 1));
		e.plug(b);
		await e.ask();
		await e.write({ ...NONE, other, person: CHARLIE });
		const g = decodeGeneral(b.spi);
		assert.deepEqual([g.radioName, g.dmrId, g.bootLine1, g.groupHang, call(b.spi)], ["CHARLIE", 9990003, "Hello", 2, "K3CHA"]);
		// a mode the form doesn't show keeps the radio's own
		assert.deepEqual(val(b.spi, YSF), [2, 2]);
		assert.equal(who(b.spi).other, (other ? ALPHA : BRAVO).other);
		assert.deepEqual(who(encode(e.model()).bytes), ALPHA);
		assert.match(e.said, /editor\.write\.done_person/);
		// the next write starts over: this radio stays whose it is, and the codeplug's identity is all its own
		const next = await e.ask();
		assert.deepEqual([next.identity, next.person], [false, null]);
		await e.write({ ...NONE, identity: true });
		assert.equal(who(b.spi).identity, ALPHA.identity);
		assert.equal(call(b.spi), undefined);
	}
});

test("a codeplug read from a radio, sent to it for another person, is the codeplug's again when asked", async () => {
	const e = editor(), a = A();
	e.plug(a);
	await e.read();
	await e.ask();
	await e.write({ ...NONE, person: CHARLIE });
	assert.equal(call(a.spi), "K3CHA");
	assert.equal((await e.ask()).identity, false);
	await e.write({ ...NONE, identity: true });
	assert.equal(who(a.spi).identity, ALPHA.identity);
	assert.equal(call(a.spi), undefined, "not one person's callsign beside another's name");
});

test("a codeplug with no settings area: the radio's callsign isn't left beside the codeplug's name", async () => {
	for (const fill of [0xFF, 0x00]) {
		const e = editor(), b = B(), own = codeplug("ALPHA", 9990001, 1);
		own.bytes.fill(fill, 0xE000, 0xF000);
		e.open(own);
		e.plug(b);
		await e.ask();
		await e.write({ ...NONE, other: true });
		assert.deepEqual(val(b.spi, YSF), [2, 2], "the radio's, while its identity is");
		await e.ask();
		await e.write({ ...NONE, person: CHARLIE });
		assert.equal(call(b.spi), "K3CHA");
		await e.ask();
		await e.write({ ...NONE, identity: true });
		assert.equal(decodeGeneral(b.spi).radioName, "ALPHA");
		assert.deepEqual([call(b.spi), val(b.spi, YSF)], [undefined, null]);
		assert.deepEqual(val(b.spi, UNKNOWN), [2], "what isn't the identity's stays");
	}
});

test("a name changed here and then sent as another person's stays unsaved", async () => {
	const e = editor(), a = A();
	e.plug(a);
	await e.read();
	e.model().general.radioName = "NEW";
	e.S.dirty = true;
	await e.ask();
	await e.write({ ...NONE, person: CHARLIE });
	assert.equal(e.S.dirty, true);
	assert.equal((await e.ask()).identity, true);
});

test("another person's identity that is the radio's own is nothing to write", async () => {
	const e = editor(), a = A();
	e.plug(a);
	await e.read();
	await e.ask();
	Object.assign(e.form.ticked, { ...NONE, person: P.personOf(a.spi, P.identityKinds("YSF")) });
	assert.equal(e.form.choose().nothing, true);
	assert.deepEqual(P.identityKinds("FM,YSF,NXDN").map((k) => k.short), ["NXDN", "YSF"]);
});

test("another person's identity on a radio with no settings area, or a later one", async () => {
	for (const fill of [0xFF, 0x00, "newer"]) {
		const e = editor(), b = B();
		if (fill === "newer") b.spi[0xE004] = 9;
		else b.spi.fill(fill, 0xE000, 0xF000);
		const was = b.spi.slice(0xE000, 0xF000);
		e.open(codeplug("ALPHA", 9990001, 1));
		e.plug(b);
		await e.ask();
		await e.write({ ...NONE, person: CHARLIE });
		assert.equal(decodeGeneral(b.spi).radioName, "CHARLIE");
		if (fill === "newer") assert.deepEqual(b.spi.slice(0xE000, 0xF000), was);
		else assert.equal(call(b.spi), "K3CHA");
		assert.equal(val(b.spi, UNKNOWN), null);
	}
});

// --- The DMR ID database ---

const DB = [{ id: 9990001, text: "ALPHA One" }, { id: 9990002, text: "BRAVO Two" }];
const withDb = (img, list = DB) => {
	writeDb(img, list, { format: "N", textLen: 16, end: 0xE00000, fresh: true });
	return img;
};
const db = (b) => iddbRanges({ bytes: b }).map(([x, y]) => [...b.slice(x, y)]);

test("the database left unticked isn't sent, and the codeplug keeps it", async () => {
	const e = editor(), b = B(), file = withDb(codeplug("ALPHA", 9990001, 1));
	const was = b.spi.slice(0x50000, 0x51000);
	e.open(file);
	e.plug(b);
	const s = await e.ask();
	assert.equal(s.iddb, false);
	assert.equal(e.form.db.state, "unknown");
	await e.write();
	assert.deepEqual(b.spi.slice(0x50000, 0x51000), was);
	assert.deepEqual(db(encode(e.model()).bytes), db(file.bytes));
	// the rest is the same: the dialog still offers the database
	await e.ask();
	await e.write({ iddb: true });
	assert.deepEqual(db(b.spi), db(file.bytes));
	await e.ask();
	assert.equal(e.form?.db.state ?? "same", "same");
});

test("a database changed here starts ticked, and stays a change while it isn't sent", async () => {
	const e = editor(), b = B();
	e.plug(b);
	await e.read();
	withDb(e.model().base);
	e.model().iddb = readHeader(e.model().base.bytes);
	e.S.iddbChanged = true;
	assert.equal((await e.ask()).iddb, true);
	e.model().channels[0].name = "Two";
	await e.ask();
	await e.write({ iddb: false });
	assert.equal(readHeader(b.spi), null);
	assert.equal(e.S.iddbChanged, true);
	await e.ask();
	await e.write();
	assert.equal(readHeader(b.spi).count, 2);
	assert.equal(e.S.iddbChanged, false);
});

test("a database is erased only when it was removed here", () => {
	const s = (o) => P.iddbState({ header: null, known: false, changed: false, skipped: false, ...o });
	assert.deepEqual(s({}), { state: "none", offered: false, start: false, nxdnOnly: false });
	assert.deepEqual(s({ skipped: true }), { state: "unread", offered: false, start: false, nxdnOnly: false });
	assert.deepEqual(s({ changed: true }), { state: "erase", offered: true, start: true, nxdnOnly: false });
	assert.deepEqual(s({ header: {}, known: true }), { state: "same", offered: false, start: false, nxdnOnly: false });
	assert.deepEqual(s({ header: {} }), { state: "unknown", offered: true, start: false, nxdnOnly: false });
	assert.deepEqual(s({ header: {}, known: true, changed: true }), { state: "changed", offered: true, start: true, nxdnOnly: false });
});

test("a database too big for the radio is in the way only when ticked, and the boxes are kept", async () => {
	const e = editor(), b = B();
	e.open(withDb(codeplug("ALPHA", 9990001, 1)));
	e.plug(b);
	await e.ask();
	Object.defineProperty(e.S.conn.transport, "end", { value: 0x50010 });
	assert.equal(e.form.choose().tooBig, false);
	await e.write({ ...NONE, iddb: true, keys: true });
	assert.deepEqual(e.offered, { ...NONE, iddb: true, keys: true });
	assert.deepEqual(who(b.spi), BRAVO);
});

test("undo to another database offers it again", () => {
	const e = editor(), m = decode(withDb(codeplug("ALPHA", 9990001, 1)));
	e.ctx.load(m, "file");
	const old = withDb(codeplug("ALPHA", 9990001, 1), [DB[0]]);
	e.S.history = { undo: (x) => { x.base = m.base.clone(); return ""; } };
	e.ctx.undo();
	assert.equal(e.S.iddbChanged, false, "the same database");
	e.S.history = { undo: (x) => { x.base = old; return ""; } };
	e.ctx.undo();
	assert.equal(e.S.iddbChanged, true);
	// to before there was one, as when the database was read after the change undone: never an erase
	e.S.history = { undo: (x) => { x.base = codeplug("ALPHA", 9990001, 1); return ""; } };
	e.ctx.undo();
	assert.equal(e.S.iddbChanged, false);
});

test("a draft keeps that its database was changed, but not that one was removed", () => {
	const e = editor();
	e.open(withDb(codeplug("ALPHA", 9990001, 1)), { iddbChanged: true });
	assert.equal(e.S.iddbChanged, true);
	e.open(codeplug("ALPHA", 9990001, 1), { iddbChanged: true });
	assert.equal(e.S.iddbChanged, false);
});

// --- The NXDN ID directory alone (nxdn-iddb.md 5.3): never a DMR byte, over the CPS FakeCpsRadio speaks ---

const CALLS = [{ id: 7, call: "N0AAA" }, { id: 300, call: "K9ZZ" }];
// Firmware the editor sends a directory to (nxdn-iddb.md 5.4)
const NXDN_FW = { features: "FM,DMR,NXDN,NXDN_ID_LOOKUP", release: "v0.15.0" };
// A radio holding a DMR database and a directory; fw: its VERSION features and release
function withBoth(fw = NXDN_FW) {
	const img = withDb(codeplug("BRAVO", 9990002, 2));
	nxdn.place(img, CALLS);
	return new FakeCpsRadio({ board: "r", image: img.bytes, uid: 0x22, ...fw });
}
// the sectors a write sends
function sectors(e) {
	const sent = [], tr = e.S.conn.transport, ws = tr.writeSector.bind(tr);
	tr.writeSector = (a, runs) => {
		sent.push(a);
		return ws(a, runs);
	};
	return sent;
}
const dmrSector = (b) => (a) => iddbRanges({ bytes: b }).some(([x, y]) => a + 4096 > x && a < y);

test("an NXDN change alone, added, replaced or removed in the editor, is written without a DMR sector", async () => {
	const adds = (m) => nxdn.place(m.base, [...CALLS, { id: 9, call: "N0NEW" }]);
	for (const edit of [adds, (m) => nxdn.place(m.base, [{ id: 7, call: "N0BBB" }]), (m) => nxdn.erase(m.base)]) {
		const e = editor(), b = withBoth();
		e.plug(b);
		await e.read();
		const was = db(b.spi);
		edit(e.model());
		e.ctx.iddbEdited("nxdn");
		assert.equal((await e.ask()).iddb, true);
		const sent = sectors(e);
		e.confirm = null;
		await e.write();
		// a replacement or removal that drops callsigns the radio holds is said first, by unit ID (read this session)
		if (e.confirm) {
			assert.equal(e.confirm.text, "editor.callerid.loss_ids");
			e.confirm.go();
			for (let i = 0; i < 500 && !e.said; i++) await new Promise((done) => setTimeout(done, 5));
		} else assert.equal(edit, adds, "only an addition loses nothing");
		assert.equal(e.said, "editor.write_done");
		assert.ok(sent.length && !sent.some(dmrSector(b.spi)), `no DMR sector: ${sent.map((x) => x.toString(16))}`);
		assert.deepEqual(db(b.spi), was);
		assert.deepEqual(nxdn.read(b.spi)?.units ?? null, nxdn.read(encode(e.model()).bytes)?.units ?? null);
		assert.equal(e.S.iddbChanged, false);
	}
});

// Every question a write asks answered yes, in order; the texts asked
async function yesToAll(e) {
	const asked = [];
	for (let k = 0; k < 5 && e.confirm && !e.said; k++) {
		const c = e.confirm;
		e.confirm = null;
		asked.push(c.text);
		c.go();
		for (let i = 0; i < 500 && !e.said && !e.confirm; i++) await new Promise((done) => setTimeout(done, 5));
	}
	return asked;
}

test("an NXDN change after a read that skipped the DMR database goes after the radio's, with no DMR sector", async () => {
	const e = editor(), b = withBoth();
	e.plug(b);
	await e.read();
	// as readRadio() leaves a skipped database: the model's header erased, the radio's database not known
	e.model().base.bytes.fill(0xFF, IDDB_HEADER[0], IDDB_HEADER[1]);
	e.S.conn.dbKnown = false;
	e.S.iddbSkipped = { count: 2, nxdn: 0, bytes: 1, seconds: 60 };
	nxdn.place(e.model().base, [{ id: 5, call: "N5SKIP" }]);
	e.ctx.iddbEdited("nxdn");
	const was = db(b.spi);
	await e.ask();
	const x = e.form.choose();
	assert.equal(x.scope.scope, NXDN_ONLY);
	assert.equal(x.proj.start, nxdn.start(b.spi.subarray(0)), "placed after the radio's DMR database, not at page 1");
	const sent = sectors(e);
	e.confirm = null;
	await e.write({ iddb: true });
	// the radio's two callsigns, read alone just now: the write names the unit IDs it drops
	assert.deepEqual(await yesToAll(e), ["editor.callerid.loss_ids"]);
	assert.equal(e.said, "editor.write_done");
	assert.ok(sent.length && !sent.some(dmrSector(b.spi)), "no DMR sector");
	assert.deepEqual(db(b.spi), was);
	assert.deepEqual(nxdn.read(b.spi).units, [{ id: 5, call: "N5SKIP" }]);
	assert.ok(e.S.iddbSkipped?.count, "the DMR database is still unread");
});

test("an NXDN change after the radio's DMR database changed since it was read is refused, nothing written", async () => {
	const e = editor(), b = withBoth();
	e.plug(b);
	await e.read();
	nxdn.place(e.model().base, [{ id: 5, call: "N5LATE" }]);
	e.ctx.iddbEdited("nxdn");
	// another program wrote the radio's DMR database in the meantime
	const other = CodeplugImage.from(b.spi.slice());
	writeDb(other, [DB[0], { id: 3100999, text: "X" }, { id: 3101000, text: "Y" }], { format: "N", textLen: 16 });
	b.spi.set(other.bytes.subarray(0x50000, 0x51000), 0x50000);
	const before = b.spi.slice();
	await e.ask();
	const sent = sectors(e);
	assert.equal(await e.write({ iddb: true }), "editor.nxdn.dmr_changed");
	assert.deepEqual(sent, []);
	assert.ok(equal(b.spi, before));
});

test("an NXDN change on a file's own DMR database is asked first, then replaces the radio's whole", async () => {
	const e = editor(), b = withBoth();
	const file = withDb(codeplug("ALPHA", 9990001, 1), [DB[0]]);
	e.open(file);
	e.plug(b);
	nxdn.place(e.model().base, [{ id: 5, call: "N5FILE" }]);
	e.ctx.iddbEdited("nxdn");
	await e.ask();
	const before = b.spi.slice();
	await e.write({ iddb: true });
	assert.ok(e.confirm && equal(b.spi, before), "asked, nothing written yet");
	e.said = null;
	assert.deepEqual(await yesToAll(e), ["editor.callerid.loss_ids", "editor.nxdn.replace_dmr"]);
	assert.equal(readHeader(b.spi).count, 1);
	assert.deepEqual(nxdn.read(b.spi).units, [{ id: 5, call: "N5FILE" }]);
});

test("NXDN callsigns on a blank codeplug go to a blank radio at page 1, with no DMR header written", async () => {
	const e = editor();
	const r = new FakeCpsRadio({ board: "r", image: codeplug("BRAVO", 9990002, 2).bytes, uid: 0x22, ...NXDN_FW });
	e.open(codeplug("ALPHA", 9990001, 1));
	e.plug(r);
	nxdn.place(e.model().base, CALLS);
	e.ctx.iddbEdited("nxdn");
	await e.ask();
	const x = e.form.choose();
	assert.equal(x.scope.scope, NXDN_ONLY);
	assert.equal(x.proj.start, 4096);
	const sent = sectors(e);
	await e.write({ ...NONE, iddb: true });
	assert.equal(e.said, "editor.write.done_parts", "the codeplug's other parts left as the radio has them");
	assert.ok(sent.length && !sent.includes(0x50000), "the DMR header's sector is never written");
	assert.ok(r.spi.subarray(0x50000, 0x50020).every((v) => v === 0xFF), "no dummy DMR database");
	assert.equal(readHeader(r.spi), null);
	assert.deepEqual(nxdn.read(r.spi).units, CALLS);
	assert.equal(nxdn.read(r.spi).start, 4096);
});

test("NXDN callsigns from a codeplug without DMR go after an existing radio's DMR database, which stays byte for byte", async () => {
	const e = editor(), b = withBoth();
	const was = db(b.spi);
	e.open(codeplug("ALPHA", 9990001, 1));
	e.plug(b);
	nxdn.place(e.model().base, [{ id: 3101, call: "N3101" }]);	// placed at page 1 in the codeplug: re-planned at the write
	e.ctx.iddbEdited("nxdn");
	await e.ask();
	const x = e.form.choose();
	assert.equal(x.scope.scope, NXDN_ONLY);
	assert.equal(x.proj.start, nxdn.start(b.spi), "after the radio's DMR database, never page 1");
	const sent = sectors(e);
	e.confirm = null;
	await e.write({ ...NONE, iddb: true });
	// the radio's two callsigns weren't read before: the write reads them and names the unit IDs that go
	assert.deepEqual(await yesToAll(e), ["editor.callerid.loss_ids"]);
	assert.equal(e.said, "editor.write.done_parts");
	assert.ok(!sent.some(dmrSector(b.spi)), "no DMR sector");
	assert.deepEqual(db(b.spi), was);
	assert.equal(readHeader(b.spi).count, 2);
	assert.deepEqual(nxdn.read(b.spi).units, [{ id: 3101, call: "N3101" }]);
	// DMR ID 3101 isn't in the radio's database: the same number stays two stations
	assert.ok(!DB.some((d) => d.id === 3101));
});

test("a smaller radio: DMR goes whole, fewer NXDN callsigns are asked first, and nothing is written before the answer", async () => {
	const e = editor(), b = B(NXDN_FW);
	const file = withDb(codeplug("ALPHA", 9990001, 1));
	nxdn.place(file, Array.from({ length: 600 }, (_, i) => ({ id: i + 1, call: `N${i + 1}` })));
	e.open(file);
	e.plug(b);
	// the radio's room ends 100 records of width 4 after the directory's header page
	const start = nxdn.start(file.bytes);
	Object.defineProperty(e.S.conn.transport, "end", { value: 0x50000 + start + 4096 + 100 * 6 });
	const before = b.spi.slice();
	await e.ask();
	e.form.ticked.iddb = true;
	const x = e.form.choose();
	assert.equal(x.tooBig, false, "DMR fits: nothing is cut from it");
	assert.equal(x.proj.reduced, true);
	assert.equal(x.proj.kept.length, 100);
	await e.write({ ...NONE, iddb: true });
	assert.ok(e.reduced, "asked which NXDN callsigns to keep");
	assert.equal(e.reduced.x.proj.kept.at(-1).id, 100, "the lowest unit IDs");
	assert.ok(equal(b.spi, before), "nothing written before the answer");
});

test("after a swap the codeplug's DMR database is not the new radio's: replacing it is asked, and cancel writes nothing", async () => {
	const e = editor(), a = withBoth();
	e.plug(a);
	await e.read();
	nxdn.place(e.model().base, [{ id: 8, call: "N8SWAP" }]);
	e.ctx.iddbEdited("nxdn");
	// another radio on the same cable, with another DMR database
	const other = withDb(codeplug("CHARLIE", 9990003, 3), [{ id: 9990003, text: "CHARLIE" }]);
	const b = new FakeCpsRadio({ board: "r", image: other.bytes, uid: 0x33, ...NXDN_FW });
	e.swap(b);
	const before = b.spi.slice();
	await e.ask();
	e.confirm = null;
	await e.write({ iddb: true });
	assert.ok(e.confirm, "asked first");
	assert.ok(equal(b.spi, before), "cancel: nothing written");
});

// --- The radio's NXDN callsigns at the write: read alone, unit by unit, every time (review of #515) ---

// Another program's write of the radio's directory, in place
function rewriteNxdn(r, list) {
	const other = CodeplugImage.from(r.spi.slice());
	nxdn.place(other, list);
	for (const [x, y] of nxdn.ranges(other.bytes)) r.spi.set(other.bytes.subarray(x, y), x);
}
// As readRadio() leaves a read that skipped the DMR database: the model's DMR header erased, the radio's NXDN
// callsigns read alone and placed in the codeplug, the radio's DMR header kept to measure the room
function skippedRead(e, r) {
	const m = e.model();
	m.base.bytes.fill(0xFF, IDDB_HEADER[0], IDDB_HEADER[1]);
	nxdn.erase(m.base);
	const live = nxdn.read(r.spi);
	if (live) nxdn.place(m.base, live.units);
	e.S.conn.dbKnown = false;
	e.S.conn.liveHead = r.spi.slice(IDDB_HEADER[0], IDDB_HEADER[1]);
	e.S.iddbSkipped = { count: readHeader(r.spi).count, nxdn: 0, bytes: 1, seconds: 60 };
}
// a value from the editor's context, as plain data
const plain = (v) => JSON.parse(JSON.stringify(v));
const waitSaid = async (e) => { for (let i = 0; i < 500 && !e.said; i++) await new Promise((done) => setTimeout(done, 5)); };
const failInto = (e) => {
	e.ctx.fail = async (stage, err) => {
		e.failed = err;
		e.said = err.code ?? err.message;
	};
};

test("NXDN callsigns changed on the radio since the read, with the same count and place, are named by unit ID", async () => {
	const e = editor(), b = withBoth();
	e.plug(b);
	await e.read();
	// another program: unit 7 replaced by unit 8 on the radio, the count and the start unchanged
	rewriteNxdn(b, [{ id: 8, call: "N8NEW" }, { id: 300, call: "K9ZZ" }]);
	assert.equal(nxdn.readHeaderAt(b.spi).count, 2);
	nxdn.place(e.model().base, [CALLS[0], { id: 9, call: "N9ADD" }, CALLS[1]]);
	e.ctx.iddbEdited("nxdn");
	await e.ask();
	e.form.ticked.iddb = true;
	const x = e.form.choose();
	assert.deepEqual(plain(x.nxLoss), { ids: [8], count: 1 }, "the radio's own unit 8, read just now, not the cached read's");
	e.confirm = null;
	await e.write({ iddb: true });
	assert.deepEqual(await yesToAll(e), ["editor.callerid.loss_ids"]);
	assert.equal(e.said, "editor.write_done");
	assert.deepEqual(nxdn.read(b.spi).units.map((u) => u.id), [7, 9, 300]);
});

test("an equal-count NXDN replacement after a skipped read names the unit it drops, and leaves DMR alone", async () => {
	const e = editor(), b = withBoth();
	e.plug(b);
	await e.read();
	skippedRead(e, b);
	// [7, 300] on the radio, [300, 9] here: the same count, unit 7 lost
	nxdn.erase(e.model().base);
	nxdn.place(e.model().base, [{ id: 9, call: "N9ADD" }, { id: 300, call: "K9ZZ" }]);
	e.ctx.markIddb("nxdn");
	const was = db(b.spi);
	await e.ask();
	e.form.ticked.iddb = true;
	const x = e.form.choose();
	assert.equal(x.scope.scope, NXDN_ONLY);
	assert.deepEqual(plain(x.nxLoss), { ids: [7], count: 1 });
	e.confirm = null;
	await e.write({ iddb: true });
	assert.deepEqual(await yesToAll(e), ["editor.callerid.loss_ids"]);
	assert.deepEqual(db(b.spi), was);
	assert.deepEqual(nxdn.read(b.spi).units.map((u) => u.id), [9, 300]);
});

test("a DMR-only update after a skipped read keeps the radio's NXDN callsigns, placed again after the new DMR database", async () => {
	const e = editor(), b = withBoth();
	e.plug(b);
	await e.read();
	skippedRead(e, b);
	// a new DMR database built here: the codeplug's NXDN callsigns (the radio's, read alone) planned after it
	const users = Array.from({ length: 900 }, (_, i) => ({ id: 3100000 + i, call: `W${i}`, name: "A", last: "", city: "", state: "", country: "" }));
	const p = planIddb(e.model(), importOp(users, { template: "{call}", textLen: 16 }), 0xE00000);
	assert.equal(p.proj.reduced, false);
	commitIddb(e.model(), p);
	e.ctx.markIddb("dmr");
	await e.ask();
	e.form.ticked.iddb = true;
	const x = e.form.choose();
	assert.equal(x.scope.scope, true, "a DMR change replaces the database whole");
	assert.equal(x.nxLoss ?? null, null, "nothing lost, nothing asked");
	e.confirm = null;
	await e.write({ iddb: true });
	assert.equal(e.confirm, null);
	assert.equal(readHeader(b.spi).count, 900);
	assert.deepEqual(nxdn.read(b.spi).units, CALLS);
	assert.ok(nxdn.read(b.spi).start > 4096, "after the new DMR database");
});

test("a file with a DMR database and no NXDN callsigns keeps the radio's callsigns instead of dropping them", async () => {
	const e = editor(), b = withBoth();
	e.open(withDb(codeplug("ALPHA", 9990001, 1), [DB[0]]));
	e.plug(b);
	await e.ask();
	e.form.ticked.iddb = true;
	const x = e.form.choose();
	assert.equal(x.scope.scope, true);
	assert.deepEqual(plain(x.source.units), CALLS, "no NXDN change asked here: the radio's own are the source");
	e.confirm = null;
	await e.write({ iddb: true });
	assert.equal(e.confirm, null, "nothing lost, nothing asked");
	assert.equal(readHeader(b.spi).count, 1);
	assert.deepEqual(nxdn.read(b.spi).units, CALLS);
});

test("the radio's own callsigns kept on a smaller radio are asked first, the full list offered, nothing written before", async () => {
	const e = editor();
	const img = withDb(codeplug("BRAVO", 9990002, 2));
	const many = Array.from({ length: 600 }, (_, i) => ({ id: i + 1, call: `N${i + 1}` }));
	nxdn.place(img, many);
	const b = new FakeCpsRadio({ board: "r", image: img.bytes, uid: 0x22, ...NXDN_FW });
	// a file with a bigger DMR database and no callsigns: the radio's 600 no longer all fit after it
	const file = withDb(codeplug("ALPHA", 9990001, 1), Array.from({ length: 600 }, (_, i) => ({ id: 3100000 + i, text: `T${i}` })));
	assert.ok(nxdn.start(file.bytes) > nxdn.start(img.bytes), "the file's DMR database ends later than the radio's");
	e.open(file);
	e.plug(b);
	Object.defineProperty(e.S.conn.transport, "end", { value: 0x50000 + nxdn.start(file.bytes) + 4096 + 100 * 6 });
	const before = b.spi.slice();
	await e.ask();
	await e.write({ ...NONE, iddb: true });
	assert.ok(e.reduced, "asked which to keep");
	assert.equal(e.reduced.x.source.units.length, 600, "the radio's full list, to keep whole in the codeplug");
	assert.equal(e.reduced.x.proj.kept.length, 100);
	assert.deepEqual(e.reduced.x.installed.length, 600, "the losses known unit by unit");
	assert.ok(equal(b.spi, before), "cancel: nothing written");
});

test("caller ID data changed on the radio while the questions waited is refused before anything is sent", async () => {
	const e = editor(), b = withBoth();
	e.plug(b);
	await e.read();
	nxdn.place(e.model().base, [{ id: 7, call: "N0AAA" }]);
	e.ctx.iddbEdited("nxdn");
	await e.ask();
	e.confirm = null;
	await e.write({ iddb: true });
	assert.equal(e.confirm?.text, "editor.callerid.loss_ids");
	// another program writes the radio's callsigns while the question is open
	rewriteNxdn(b, [{ id: 7, call: "N0AAA" }, { id: 300, call: "K9ZZ" }, { id: 301, call: "K9ZY" }]);
	const before = b.spi.slice();
	failInto(e);
	e.said = null;
	e.confirm.go();
	await waitSaid(e);
	assert.equal(e.said, "callerid_changed");
	assert.ok(equal(b.spi, before), "nothing written");
});

test("a radio plugged in again while a question waited gets nothing: the write is planned again", async () => {
	const e = editor(), b = withBoth();
	e.plug(b);
	await e.read();
	nxdn.place(e.model().base, [{ id: 7, call: "N0AAA" }]);
	e.ctx.iddbEdited("nxdn");
	await e.ask();
	e.confirm = null;
	await e.write({ iddb: true });
	const go = e.confirm.go;
	e.plug(b);
	const before = b.spi.slice();
	e.said = null;
	go();
	await waitSaid(e);
	assert.equal(e.said, "editor.callerid.plan_stale");
	assert.ok(equal(b.spi, before));
});

test("callsigns on the radio that fail their checksum: a DMR change is refused, an NXDN change replaces them after saying so", async () => {
	const bad = () => {
		const r = withBoth();
		r.spi[0x50000 + nxdn.start(r.spi) + 4096 + 2] ^= 1;
		return r;
	};
	const e = editor(), b = bad();
	e.open(withDb(codeplug("ALPHA", 9990001, 1), [DB[0]]));
	e.plug(b);
	const before = b.spi.slice();
	await e.ask();
	assert.equal(await e.write({ iddb: true }), "editor.callerid.radio_bad_write");
	assert.ok(equal(b.spi, before), "nothing written");
	const f = editor(), c = bad();
	f.plug(c);
	await f.read();
	nxdn.place(f.model().base, [{ id: 5, call: "N5NEW" }]);
	f.ctx.iddbEdited("nxdn");
	await f.ask();
	f.confirm = null;
	await f.write({ iddb: true });
	assert.deepEqual(await yesToAll(f), ["editor.callerid.loss_count"]);
	assert.deepEqual(nxdn.read(c.spi).units, [{ id: 5, call: "N5NEW" }]);
});

test("undo and drafts keep whether the DMR database or only the directory changed", () => {
	const e = editor(), m = decode(withDb(codeplug("ALPHA", 9990001, 1)));
	e.ctx.load(m, "file");
	const nx = m.base.clone();
	nxdn.place(nx, CALLS);
	e.S.history = { undo: (x) => { x.base = nx; return ""; } };
	e.ctx.undo();
	assert.deepEqual({ ...e.S.dbEdits }, { dmr: false, nxdn: true });
	e.S.history = { undo: (x) => { x.base = withDb(codeplug("ALPHA", 9990001, 1), [DB[0]]); return ""; } };
	e.ctx.undo();
	assert.deepEqual({ ...e.S.dbEdits }, { dmr: true, nxdn: true });
	e.S.history = { reset() {} };
	e.open(withDb(codeplug("ALPHA", 9990001, 1)), { iddbChanged: true, dbEdits: { dmr: false, nxdn: true } });
	assert.deepEqual({ ...e.S.dbEdits }, { dmr: false, nxdn: true });
	// a draft from before the editor kept it: a DMR change, written whole as before
	e.open(withDb(codeplug("ALPHA", 9990001, 1)), { iddbChanged: true });
	assert.deepEqual({ ...e.S.dbEdits }, { dmr: true, nxdn: false });
});

// --- The parts ---

test("every byte a write may change is in one part", () => {
	const blank = CodeplugImage.blank();
	for (const [a, b] of EDITOR_REGIONS.filter(([x]) => x !== 0xE000)) {
		for (let i = a; i < b; i += 101) {
			const x = blank.clone();
			x.bytes[i] ^= 0x5A;
			const parts = P.PARTS.filter((p) => P.partDiffers(x.bytes, blank.bytes, p));
			const live = (i >= 0x7590 && i < 0x7600) || (i >= 0x6000 && i < 0x6060);
			assert.equal(parts.length, live ? 0 : 1, `0x${i.toString(16)}: ${parts}`);
		}
	}
	for (const [key, part] of [[1, "radio"], [9, "radio"], [10, "keys"], [11, "other"], [0x0400, "other"], [0x09FF, "other"], [0x0A00, "identity"], [0x0AFF, "identity"], [0x0B00, "other"]]) assert.equal(P.partOfKey(key), part);
});

test("a chip UID that reads blank says nothing", () => {
	for (const none of [null, undefined, "", "0".repeat(24), "f".repeat(24), "00000000" + "f".repeat(16)]) assert.ok(!usableUid(none));
	assert.equal(usableUid("0123456789abcdef01234567"), "0123456789abcdef01234567");
});

// --- Firmware not verified for the directory (nxdn-iddb.md 5.4): said first, the directory left out, the rest written ---

const OLD_FW = [
	["older release", { features: "FM,DMR,NXDN,NXDN_ID_LOOKUP", release: "v0.14.0" }, "editor.nxdn.held.old"],
	["no release", { features: "FM,DMR,NXDN,NXDN_ID_LOOKUP", release: null }, "editor.nxdn.held.unknown"],
	["no lookup", { features: "FM,DMR,NXDN", release: "v0.15.0" }, "editor.nxdn.held.no_feature"],
];
const settle = async (e) => { for (let i = 0; i < 500 && !e.said; i++) await new Promise((done) => setTimeout(done, 5)); };

// Firmware not verified for the directory (nxdn-iddb.md 5.4) holding one left by earlier firmware. The editor sends it
// none, so a DMR write removes it: asked by unit ID after the codeplug's own are said to be held back. list: "foreign"
// (a file with its own callsigns) or "local" (the radio's own, read, then a DMR change here); stop: the question
// answered Cancel ("held", "loss") or none (every answer yes)
async function heldWrite([name, fw, key], list, stop) {
	const e = editor(), b = withBoth(fw);
	const own = list === "foreign" ? [{ id: 5, call: "N5FILE" }] : CALLS;
	if (list === "foreign") {
		const file = withDb(codeplug("ALPHA", 9990001, 1), [DB[0]]);
		nxdn.place(file, own);
		e.open(file, { iddbChanged: true });
		e.plug(b);
	} else {
		e.plug(b);
		await e.read();
		const users = Array.from({ length: 40 }, (_, i) => ({ id: 3100000 + i, call: `W${i}`, name: "A", last: "", city: "", state: "", country: "" }));
		commitIddb(e.model(), planIddb(e.model(), importOp(users, { template: "{call}", textLen: 16 }), 0xE00000));
		e.ctx.markIddb("dmr");
	}
	const before = b.spi.slice();
	const tag = `${name}, ${list}, cancel at ${stop}`;
	await e.ask();
	e.confirm = null;
	await e.write({ ...ALL, iddb: true });
	assert.equal(e.confirm?.text, key, `${tag}: the codeplug's callsigns held back, said first`);
	assert.ok(equal(b.spi, before), `${tag}: nothing written before the first answer`);
	if (stop !== "held") {
		const held = e.confirm;
		e.confirm = null;
		held.go();
		assert.equal(e.confirm?.text, "editor.callerid.loss_ids", `${tag}: the radio's own callsigns, by unit ID`);
		assert.ok(equal(b.spi, before), `${tag}: nothing written before the second answer`);
		if (stop !== "loss") {
			e.said = null;
			const loss = e.confirm;
			e.confirm = null;
			loss.go();
			await waitSaid(e);
			assert.equal(e.said, "editor.write_done", tag);
		}
	}
	if (stop) {
		assert.ok(equal(b.spi, before), `${tag}: cancel writes nothing`);
		assert.deepEqual(nxdn.read(b.spi).units, CALLS, `${tag}: the radio's directory kept`);
	} else {
		assert.equal(nxdn.read(b.spi), null, `${tag}: the radio's directory gone, with consent`);
		assert.equal(readHeader(b.spi).count, list === "foreign" ? 1 : 40, `${tag}: the codeplug's DMR database`);
		if (list === "foreign") assert.deepEqual(who(b.spi), ALPHA, `${tag}: the codeplug went`);
	}
	// the codeplug's own callsigns stay its own either way, to save or to write to a radio that can show them
	assert.deepEqual(plain(nxdn.read(encode(e.model()).bytes).units), own, tag);
	assert.equal(e.S.iddbChanged, true, tag);
}

test("firmware not verified for NXDN: a file's or the radio's own callsigns held back, then the radio's loss asked; cancel at either writes nothing", async () => {
	for (const fw of OLD_FW) {
		for (const list of ["foreign", "local"]) {
			for (const stop of ["held", "loss", null]) await heldWrite(fw, list, stop);
		}
	}
});

test("an NXDN change alone to firmware not verified for it sends no ID database byte", async () => {
	for (const [name, fw, key] of OLD_FW) {
		const e = editor(), b = withBoth(fw);
		e.plug(b);
		await e.read();
		const was = db(b.spi), dir = nxdn.read(b.spi).units;
		nxdn.place(e.model().base, [...CALLS, { id: 9, call: "N0NEW" }]);
		e.ctx.iddbEdited("nxdn");
		await e.ask();
		const sent = sectors(e);
		await e.write({ iddb: true });
		assert.equal(e.confirm?.text, key, name);
		e.said = null;
		e.confirm.go();
		await settle(e);
		assert.ok(!sent.some(dmrSector(b.spi)), `${name}: no DMR sector`);
		assert.ok(!sent.includes(nxdn.headAddr(b.spi)), `${name}: no directory sector`);
		assert.deepEqual(db(b.spi), was, name);
		assert.deepEqual(nxdn.read(b.spi).units, dir, `${name}: the radio's directory as it was`);
	}
});

test("a codeplug without NXDN callsigns writes its DMR database to older firmware as before, without asking", async () => {
	const e = editor(), b = B(OLD_FW[0][1]);
	e.open(withDb(codeplug("ALPHA", 9990001, 1), [DB[0]]), { iddbChanged: true });
	e.plug(b);
	await e.ask();
	e.confirm = null;
	assert.equal(await e.write({ ...ALL, iddb: true }), "editor.write_done");
	assert.equal(e.confirm, null);
	assert.equal(readHeader(b.spi).count, 1);
});

test("a DMR-only write to firmware not verified for NXDN never removes the radio's callsigns unasked", async () => {
	for (const [name, fw] of OLD_FW) {
		for (const answer of ["cancel", "yes"]) {
			const e = editor(), b = withBoth(fw);
			// an opened file with a DMR database and no NXDN callsigns
			e.open(withDb(codeplug("ALPHA", 9990001, 1), [DB[0]]), { iddbChanged: true });
			e.plug(b);
			const before = b.spi.slice();
			await e.ask();
			e.form.ticked.iddb = true;
			assert.deepEqual(JSON.parse(JSON.stringify(e.form.choose().nxLoss)), { ids: [7, 300], count: 2 }, name);
			e.confirm = null;
			await e.write({ ...ALL, iddb: true });
			assert.equal(e.confirm?.text, "editor.callerid.loss_ids", `${name}: asked first, by unit ID`);
			assert.ok(equal(b.spi, before), `${name}: nothing written before the answer`);
			if (answer === "cancel") {
				assert.deepEqual(nxdn.read(b.spi).units, CALLS, `${name}: kept`);
				continue;
			}
			assert.deepEqual(await yesToAll(e), ["editor.callerid.loss_ids"]);
			assert.equal(readHeader(b.spi).count, 1, name);
			assert.equal(nxdn.read(b.spi), null, `${name}: the radio's directory gone, with consent`);
		}
	}
});
