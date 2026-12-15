// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Transmit power tuning in the Codeplug Editor: the link's PATUNE calls (flasher/link.js) against a simulated radio
// (codeplug/fakepatune.js) that refuses any request over 64 bytes, the dialog's checks (editor/patune.js), and the
// dialog itself: nothing before the warnings are accepted, a review of every change before a store, its own
// confirmation for back to factory; a radio's values saved to a file and loaded back (only into the boxes), a file for
// another kind of radio refused, another radio's factory values asked about first. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";

// ---- just enough DOM for dom.js h() and the dialog
class El {
	constructor(tag) {
		this.tagName = tag.toUpperCase();
		this.children = [];
		this.attrs = {};
		this.listeners = {};
		this.className = "";
		this.hidden = false;
		this.disabled = false;
		this.checked = false;
		this.value = "";
		this.dataset = {};
		this.classList = { add() {}, remove() {}, contains: () => false, toggle() {} };
	}
	append(...cs) { for (const c of cs) this.children.push(c instanceof El ? c : { text: String(c) }); }
	prepend(...cs) { this.children.unshift(...cs); }
	insertBefore(child, next) { this.children.splice(this.children.indexOf(next), 0, child); }
	replaceChildren(...cs) { this.children = []; this.append(...cs.filter((c) => c != null)); }
	setAttribute(k, v) {
		this.attrs[k] = v;
		if (k === "value") this.value = v;
		if (k === "id") this.id = v;
		if (k === "disabled") this.disabled = true;
	}
	getAttribute(k) { return this.attrs[k] ?? null; }
	removeAttribute(k) { delete this.attrs[k]; }
	addEventListener(ev, f) { (this.listeners[ev] ||= []).push(f); }
	removeEventListener(ev, f) { this.listeners[ev] = (this.listeners[ev] || []).filter((listener) => listener !== f); }
	dispatch(ev) { for (const f of this.listeners[ev] || []) f({ target: this, preventDefault() {} }); }
	click() { if (!this.disabled) this.dispatch("click"); }
	focus() {}
	showModal() { this.open = true; }
	close() { this.open = false; this.dispatch("close"); }
	remove() { document.body.children = document.body.children.filter((c) => c !== this); }
	get textContent() { return this.children.map((c) => (c instanceof El ? c.textContent : c.text)).join(""); }
	set textContent(v) { this.children = [{ text: String(v) }]; }
	all(pick, out = []) {
		for (const c of this.children) {
			if (!(c instanceof El)) continue;
			if (pick(c)) out.push(c);
			c.all(pick, out);
		}
		return out;
	}
	find(pick) { return this.all(pick)[0] ?? null; }
}
globalThis.Node = El;
globalThis.document = { createElement: (t) => new El(t), createElementNS: (_ns, t) => new El(t), body: new El("body"),
	hasFocus: () => false, getElementById: () => null };

const { Link, LinkError } = await import("../static/js/flasher/link.js");
const { FakeCpsRadio } = await import("../static/js/codeplug/fakecps.js");
const { FakePaTune, REQ_MAX, REFUSED_FIRST, UNUSED_ROWS } = await import("../static/js/codeplug/fakepatune.js");
const { patuneDialog, checkBand, scaleRow, changes, toFile, fromFile, fileName, FILE_FORMAT, rowUsed } = await import("../static/js/editor/patune.js");

const t = (k, p) => (p ? `${k} ${JSON.stringify(p)}` : k);

function radio(opts = {}) {
	const pt = new FakePaTune(opts);
	const link = new Link(new FakeCpsRadio({ board: "Test", patune: pt }).stream(), { timeout: 200 });
	return { pt, link };
}

async function readAll(link, info) {
	const out = [];
	for (let b = 0; b < info.bands.length; b++) out.push(await link.patuneGet(b, info.rows.length, info.bands[b].hz.length, info.levels));
	return out;
}

test("the link reads the description and a band's factory, own and level values", async () => {
	const { link } = radio({ ignored: [0] });
	const info = await link.patuneInfo();
	assert.deepEqual(info.rows, ["5 W", "10 W", "25 W", "40 W"]);
	assert.equal(info.levels, 6);
	assert.equal(info.unit, "drive step");
	assert.deepEqual(info.bands.map((b) => [b.name, b.hz.length, b.min, b.max, b.ignored]), [["VHF", 5, 55, 218, true], ["UHF", 9, 28, 218, false]]);
	const uhf = await link.patuneGet(1, 4, 9, 6);
	assert.deepEqual(uhf.factory[2].slice(4, 6), [93, 101]);
	assert.ok(uhf.own.every((r) => r.every((v) => v === null)), "no own values yet");
	assert.equal(uhf.levels.length, 6);
	assert.ok(uhf.levels.every((r) => r.length === 9 && r.every((v) => v > 0)));
});

test("the link reads which levels have a fixed drive; none when the radio lists none", async () => {
	assert.deepEqual((await radio({ fixed: [0, 1] }).link.patuneInfo()).fixed, [0, 1]);
	assert.deepEqual((await radio().link.patuneInfo()).fixed, []);
});

test("a radio without power tuning answers none, not an error", async () => {
	const link = new Link(new FakeCpsRadio({ board: "Test" }).stream(), { timeout: 200 });
	assert.equal(await link.patuneInfo(), null);
});

test("a band is stored a row at a time, every request within the 64-byte limit, then read back", async () => {
	const { pt, link } = radio();
	const own = [Array(9).fill(null), Array(9).fill(null), Array(9).fill(null), Array(9).fill(null)];
	own[2][4] = 84;
	own[2][5] = 92;
	await link.patuneSet(1, own);
	assert.ok(pt.requests.every((n) => n <= REQ_MAX), `request lengths ${pt.requests}`);
	assert.equal(pt.commits, 1);
	const uhf = await link.patuneGet(1, 4, 9, 6);
	assert.deepEqual(uhf.own[2].slice(3, 7), [null, 84, 92, null]);
	assert.equal(uhf.factory[2][4], 93, "the factory value stays");
	await link.patuneClear();
	assert.ok((await link.patuneGet(1, 4, 9, 6)).own.every((r) => r.every((v) => v === null)));
});

test("the radio's refusals come back as LinkError status 2 (values) and 7 (transmitting); nothing stored", async () => {
	const { pt, link } = radio();
	const own = Array.from({ length: 4 }, () => Array(9).fill(null));
	own[0][0] = 300;
	await assert.rejects(link.patuneSet(1, own), (e) => e instanceof LinkError && e.status === 2);
	own[0][0] = null;
	own[1][0] = 30;	// under the 5 W row's factory 42: rows no longer rise
	await assert.rejects(link.patuneSet(1, own), (e) => e instanceof LinkError && e.status === 2);
	own[1][0] = null;
	own[3][0] = 100;
	pt.transmitting = true;
	await assert.rejects(link.patuneSet(1, own), (e) => e instanceof LinkError && e.status === 7);
	await assert.rejects(link.patuneClear(), (e) => e instanceof LinkError && e.status === 7);
	assert.equal(pt.commits, 0);
	// a request over the limit is refused by the radio, as the real one refuses it
	await assert.rejects(link.request(0x29, new Uint8Array(REQ_MAX + 1)), (e) => e instanceof LinkError && e.status === 6);
});

test("the dialog's checks: range, rising rows with factory values where none is given, a scaled row", () => {
	const band = { hz: [1, 2], min: 28, max: 218 };
	const factory = [[40, 50], [60, 70]];
	assert.equal(checkBand(band, factory, [[null, null], [null, null]]).size, 0);
	const whys = (m) => [...m].map(([k, w]) => [k, w.why]);
	assert.deepEqual(whys(checkBand(band, factory, [[20, null], [null, null]])), [["0,0", "range"]]);
	assert.deepEqual(whys(checkBand(band, factory, [[null, 80], [null, null]])), [["1,1", "order"]]);
	assert.deepEqual(whys(checkBand(band, factory, [[NaN, null], [null, null]])), [["0,0", "range"]]);
	// the values that would pass: over the row above, under the row below
	assert.deepEqual(checkBand(band, factory, [[null, 80], [null, null]]).get("1,1"),
		{ why: "order", v: 70, factory: true, prev: 80, lo: 81, hi: 218 });
	assert.deepEqual(scaleRow(band, [40, 50, 200], 90), [36, 45, 180]);
	assert.deepEqual(scaleRow(band, [40, 50, 200], 100), [null, null, null], "100 % is the factory value");
	assert.deepEqual(scaleRow(band, [30, 200], 50), [28, 100], "kept in range");
});

test("the dialog's checks with a first-row minimum: factory values count, each refused cell says what passes", () => {
	// a two-row band whose first row must be 56 or more, as PATUNE INFO's first_min says
	const band = { hz: [1, 2, 3], min: 55, max: 218, first_min: 56 };
	const factory = [[53, 60, 56], [61, 70, 57]];
	const own = [[null, null, null], [null, null, null]];
	const bad = checkBand(band, factory, own);
	assert.deepEqual([...bad.keys()], ["0,0"], "only the factory 53; 56 under 57 passes");
	assert.deepEqual(bad.get("0,0"), { why: "first", v: 53, factory: true, prev: null, lo: 56, hi: 60 });
	own[0][0] = 56;
	assert.equal(checkBand(band, factory, own).size, 0, "an own value over it fixes the cell");
	own[0][0] = 55;	// in the band's range, still under the first row's minimum
	assert.deepEqual(checkBand(band, factory, own).get("0,0").factory, false);
	// no value fits when the row below leaves no room
	own[0][0] = null;
	own[1][2] = null;
	const tight = checkBand(band, [[50, 60, 56], [56, 70, 57]], own).get("0,0");
	assert.ok(tight.lo > tight.hi);
	// a missing factory value: the radio can't transmit there, so it refuses the band
	assert.equal(checkBand(band, [[60, null, 60], [70, 70, 70]], [[null, null, null], [null, null, null]]).get("0,1").why, "none");
	// without first_min (older firmware) the first row's minimum is min
	assert.equal(checkBand({ ...band, first_min: 0 }, [[55, 60, 56], [61, 70, 57]], own).size, 0);
	assert.deepEqual(scaleRow(band, [60, 80], 50, 0), [56, 56], "a scaled first row stays at first_min or more");
	assert.deepEqual(scaleRow(band, [40, 200], 150), [60, 218]);
	assert.deepEqual(changes([[[null, 1]]], [[[5, 1]]]), [{ band: 0, row: 0, point: 0, from: null, to: 5 }]);
});

const find = (dlg, pick) => dlg.find(pick);
const buttonNamed = (dlg, key) => dlg.find((e) => e.tagName === "BUTTON" && e.textContent.startsWith(key));
const tick = async () => { for (let i = 0; i < 20; i++) await new Promise((r) => setTimeout(r, 0)); };

// The dialog on a simulated radio; before(link) runs first (own values already stored)
const RADIO = { board: "RADIO-A", name: "Test Radio A", firmware: "v0.7.0" };

async function open(before = async () => {}, { radio: who = RADIO, fake = {}, factory } = {}) {
	const { pt, link } = radio({ ...fake, ...(factory ? { factory } : {}) });
	await before(link, pt);
	const info = await link.patuneInfo();
	const data = await readAll(link, info);
	const calls = [], files = [];
	const dlg = patuneDialog({ info, data, t, reload: () => readAll(link, info), radio: who,
		guide: {
			read: (point, hz) => link.patuneGuideRead(point, hz, info.levels),
			test: (point, hz, step, dmr) => link.patuneGuideTest(point, hz, step, dmr),
			store: (point, hz, steps) => link.patuneGuideSet(point, hz, steps),
		},
		levelGuide: info.levelGuide ? {
			read: (token) => link.patuneLevelInfo(token),
			trial: (...args) => link.patuneLevelTrial(...args),
			store: (...args) => link.patuneLevelStore(...args),
			readSlots: info.levelSlots ? () => link.patuneLevelSlots() : null,
			storeSlot: info.levelSlots ? (...args) => link.patuneLevelStoreSlot(...args) : null,
		} : null,
		download: (name, bytes, type) => files.push({ name, type, text: new TextDecoder().decode(bytes) }),
		store: (b, own) => (calls.push(["store", b, own.map((r) => [...r])]), link.patuneSet(b, own)),
		clear: () => (calls.push(["clear"]), link.patuneClear()),
		error: (e) => `refused ${e.status}` });
	return { pt, link, info, data, dlg, calls, files };
}

test("the dialog shows the warnings first: nothing to edit until they are accepted", async () => {
	const { dlg } = await open();
	assert.ok(dlg.open);
	for (const k of ["warn_damage", "warn_license", "warn_warranty", "warn_meter"]) assert.ok(dlg.textContent.includes(`editor.patune.${k}`), k);
	assert.equal(find(dlg, (e) => e.className === "patune-in"), null, "no table yet");
	const go = buttonNamed(dlg, "editor.patune.continue");
	assert.ok(go.disabled);
	const ok = find(dlg, (e) => e.tagName === "INPUT" && e.attrs.type === "checkbox");
	ok.checked = true;
	ok.dispatch("change");
	assert.ok(!go.disabled);
	go.click();
	assert.ok(find(dlg, (e) => e.id === "guide-factory-drive"), "guided calibration opens first");
	assert.equal(find(dlg, (e) => e.className === "patune-in"), null, "the table is under Advanced");
	buttonNamed(dlg, "editor.patune.advanced").click();
	assert.ok(find(dlg, (e) => e.className === "patune-in"), "the table");
});

function accept(dlg, advanced = true) {
	const ok = find(dlg, (e) => e.tagName === "INPUT" && e.attrs.type === "checkbox");
	ok.checked = true;
	ok.dispatch("change");
	buttonNamed(dlg, "editor.patune.continue").click();
	if (advanced && find(dlg, (e) => e.id === "guide-factory-band")) buttonNamed(dlg, "editor.patune.advanced").click();
}

const cell = (dlg, band, r, i) => find(dlg, (e) => e.id === `patune-${band}-${r}-${i}`);

test("the factory-point guide reviews, stores and restores a single adjustment", async () => {
	const { pt, link, info, dlg, calls } = await open();
	accept(dlg, false);
	const part = (id) => find(dlg, (e) => e.id === `guide-factory-${id}`);
	const select = (id, i) => {
		const el = part(id);
		el.value = String(i);
		el.dispatch("change");
	};
	select("band", 1);
	select("point", 4);
	select("row", 2);
	assert.equal(Number(part("drive").value), pt.bands[1].factory[2][4]);
	part("drive").value = "84";
	part("drive").dispatch("input");
	assert.equal(calls.length, 0);
	buttonNamed(dlg, "editor.patune.review").click();
	assert.match(dlg.textContent, /"row":"25 W"/);
	assert.equal(calls.length, 0);
	buttonNamed(dlg, "editor.patune.store").click();
	await tick();
	assert.equal(calls.length, 1);
	assert.equal(pt.bands[1].own[2][4], 84);
	assert.equal(pt.bands[1].factory[2][4], 93);
	assert.equal((await readAll(link, info))[1].own[2][3], null);
	assert.ok(info.bands[1].hz.includes(440e6));
	assert.equal(Number(part("drive").value), 84);
	buttonNamed(dlg, "editor.patune.guide_factory_reset").click();
	buttonNamed(dlg, "editor.patune.review").click();
	buttonNamed(dlg, "editor.patune.store").click();
	await tick();
	assert.equal((await readAll(link, info))[1].own[2][4], null);
	assert.equal(Number(part("drive").value), 93);
});

test("the factory-point guide identifies the neighboring row that blocks an adjustment", async () => {
	const { dlg, pt, calls } = await open();
	accept(dlg, false);
	const drive = find(dlg, (e) => e.id === "guide-factory-drive");
	drive.value = String(pt.bands[0].factory[1][1]);
	drive.dispatch("input");
	assert.equal(buttonNamed(dlg, "editor.patune.review").disabled, true);
	assert.match(dlg.textContent, /why_order/);
	assert.match(dlg.textContent, /145\.5/);
	assert.equal(calls.length, 0);
});

test("the guide keeps factory frequencies exact when returning from a different Advanced band", async () => {
	const { dlg } = await open((_link, pt) => {
		pt.bands[0].hz = [136000000, 146125000, 155000000, 164500000, 174000000];
	});
	accept(dlg, false);
	const part = (id) => find(dlg, (e) => e.id === `guide-factory-${id}`);
	part("band").value = "1";
	part("band").dispatch("change");
	part("point").value = "8";
	part("point").dispatch("change");
	buttonNamed(dlg, "editor.patune.advanced").click();
	find(dlg, (e) => e.attrs.role === "tab" && e.textContent.startsWith("VHF")).click();
	buttonNamed(dlg, "editor.patune.guide_title").click();
	assert.ok(part("point").textContent.includes("146.125"));
	assert.equal(Number(part("drive").value), 66);
	part("drive").value = "65";
	part("drive").dispatch("input");
	buttonNamed(dlg, "editor.patune.review").click();
	assert.match(dlg.textContent, /"mhz":"146\.125"/);
});

test("guided calibration measures at a custom frequency, confirms PTT, and stores only the selected range", async () => {
	const { pt, link, info, dlg } = await open(undefined, { fake: { guided: true } });
	assert.deepEqual(info.guided.map((p) => p.hz), [146000000, 446000000, 436000000]);
	assert.deepEqual(info.guided[2], { hz: 436000000, low: 430000000, high: 439999990 });
	accept(dlg);
	await tick();
	assert.equal(find(dlg, (e) => e.className === "patune-in"), null, "the drive table is hidden by default");
	assert.equal(buttonNamed(dlg, "editor.patune.guide_bench_title"), null);
	const click = async (name) => {
		const b = buttonNamed(dlg, `editor.patune.guide_${name}`);
		assert.ok(b && !b.disabled, name);
		b.click();
		await tick();
	};
	const field = (name) => find(dlg, (el) => el.id === `guide-${name}`);
	assert.equal(field("frequency").value, "146.000");
	buttonNamed(dlg, "editor.patune.advanced").click();
	assert.ok(cell(dlg, 0, 0, 0), "Advanced opens the drive table");
	await click("title");
	field("slot").value = "1";
	field("slot").dispatch("change");
	await tick();
	assert.equal(field("frequency").value, "446.000");
	field("frequency").value = "436";
	await click("start");
	assert.match(dlg.textContent, /guide_bad_frequency/);
	const hz = 446012500;
	field("frequency").value = "446.0125";
	await click("start");
	await click("arm");
	await click("back");
	assert.equal(pt.consumeTrial(hz), 0, "going back cancels the prepared test");
	assert.equal(field("frequency").value, "446.0125");
	await click("start");
	await link.patuneGuideSet(2, 436000000, [12, 20, 53, 120, 141]);
	const measure = async (step, watts, missed = false) => {
		field("drive").value = String(step);
		await click("arm");
		assert.match(dlg.textContent, /guide_one_transmission/);
		assert.match(dlg.textContent, /guide_armed/);
		field("watts").value = String(watts);
		if (missed) {
			await click("read");
			assert.match(dlg.textContent, /guide_missed_trial/);
			assert.equal(buttonNamed(dlg, "editor.patune.guide_use").disabled, true);
		}
		assert.equal(pt.consumeTrial(hz), step);
		assert.equal(pt.consumeTrial(hz), 0, "the next transmission cannot reuse the test value");
		await click("read");
		await click("use");
	};
	await measure(16, 1, true);
	await measure(154, 5);
	assert.match(dlg.textContent, /guide_target \{"watts":3\}/);
	await measure(98, 3);
	await measure(8, 0.5);
	assert.match(dlg.textContent, /guide_review/);
	await click("dmr_arm");
	assert.equal(pt.consumeTrial(hz, true), 8);
	await click("dmr_check");
	assert.match(dlg.textContent, /guide_dmr_done/);
	assert.equal(pt.profiles.size, 1);
	await click("save");
	assert.match(dlg.textContent, /guide_saved/);
	assert.deepEqual(await link.patuneGuideRead(1, 0, 5),
		{ hz, max: 154, steps: [8, 16, 98, 154, 154], tested: false, saved: true });
	assert.deepEqual((await link.patuneGuideRead(2, 0, 5)).steps, [12, 20, 53, 120, 141]);
	assert.equal(find(field("slot"), (e) => e.tagName === "OPTION" && "selected" in e.attrs).attrs.value, 1);
	assert.equal(field("frequency").value, "446.0125");
	await click("remove");
	assert.equal(pt.profiles.size, 2, "removal waits for confirmation");
	await click("remove");
	assert.match(dlg.textContent, /guide_removed/);
	assert.equal((await link.patuneGuideRead(1, 0, 5)).saved, false);
	assert.equal((await link.patuneGuideRead(2, 0, 5)).saved, true);
	assert.ok(pt.requests.every((n) => n <= REQ_MAX));
	await link.patuneClear();
	assert.equal((await link.patuneGuideRead(1, 0, 5)).saved, false);
	assert.equal((await link.patuneGuideRead(2, 0, 5)).saved, false);
	dlg.close();
});

test("bench firmware offers the full drive byte only for temporary FM trials", async () => {
	const { pt, link, info, dlg } = await open(undefined, { fake: { guided: true, benchMax: 255 } });
	const hz = 146000000;
	assert.equal(info.benchMax, 255);
	const click = async (name) => {
		const control = buttonNamed(dlg, `editor.patune.guide_${name}`);
		assert.ok(control && !control.disabled);
		control.click();
		await tick();
	};
	accept(dlg);
	await tick();
	await click("bench_title");
	const drive = find(dlg, (el) => el.id === "guide-bench-drive");
	assert.equal(drive.value, 154);
	drive.value = "255";
	await click("arm");
	assert.equal(pt.consumeTrial(hz), 255);
	assert.equal(pt.consumeTrial(hz), 0);
	await click("bench_check");
	assert.match(dlg.textContent, /guide_bench_used/);
	await click("arm");
	drive.value = "0";
	await click("arm");
	assert.match(dlg.textContent, /guide_bench_cleared/);
	assert.equal(pt.consumeTrial(hz), 0);
	await assert.rejects(link.patuneGuideTest(0, hz, 256), (e) => e.status === 2);
	await assert.rejects(link.patuneGuideTest(0, hz, 255, true), (e) => e.status === 2);
	await assert.rejects(link.patuneGuideSet(0, hz, [10, 20, 30, 40, 255]), (e) => e.status === 2);
	assert.equal(pt.profiles.size, 0);
	dlg.close();
});

test("five power levels and the raw calibration rows are editable in separate groups", async () => {
	const rows = ["Low", "Mid", "High", "-L", "L", "M", "H", "H+"];
	const unordered = [3, 4, 5, 6, 7];
	const factory = [5, 9].map((n) => [62, 90, 179, 70, 70, 95, 125, 125].map((v) => Array(n).fill(v)));
	const { dlg, info, calls } = await open(undefined, { fake: { rows, unordered }, factory });
	assert.deepEqual(info.unordered, unordered);
	accept(dlg);
	assert.ok(dlg.textContent.indexOf("editor.patune.presets") < dlg.textContent.indexOf("editor.patune.calibration_rows"));
	assert.match(dlg.textContent, /editor\.patune\.default_n/);
	const min = cell(dlg, 0, 3, 0), max = cell(dlg, 0, 7, 0);
	min.value = "65";
	min.dispatch("input");
	max.value = "140";
	max.dispatch("input");
	const review = buttonNamed(dlg, "editor.patune.review");
	assert.ok(!review.disabled);
	assert.match(review.textContent, /"n":2/);
	review.click();
	buttonNamed(dlg, "editor.patune.store").click();
	await tick();
	assert.equal(calls[0][2][3][0], 65);
	assert.equal(calls[0][2][7][0], 140);
	assert.equal(calls[0][2][2][0], null);
	dlg.close();
});

test("a changed value is reviewed, then the whole band is stored; the table shows the radio's values after", async () => {
	const { pt, dlg, calls } = await open();
	accept(dlg);
	// the first band shown is VHF (no own values anywhere): go to UHF
	find(dlg, (e) => e.attrs.role === "tab" && e.textContent.startsWith("UHF")).click();
	const c = cell(dlg, 1, 2, 4);
	assert.equal(c.attrs.placeholder, undefined, "an empty box is empty: no factory value that looks typed in");
	assert.ok(dlg.textContent.includes('editor.patune.factory_n {"n":93}'), "and is shown under the box");
	c.value = "84";
	c.dispatch("input");
	const review = buttonNamed(dlg, "editor.patune.review");
	assert.ok(review.textContent.includes('"n":1'));
	assert.ok(!review.disabled);
	review.click();
	assert.ok(dlg.textContent.includes("editor.patune.review_warn"));
	assert.match(dlg.textContent, /editor\.patune\.change \{"band":"UHF","mhz":"440\.0","row":"25 W","from":"editor\.patune\.factory_v \{\\"n\\":93\}","to":"84"\}/);
	assert.equal(calls.length, 0, "nothing stored before Store");
	buttonNamed(dlg, "editor.patune.store").click();
	await tick();
	assert.equal(calls.length, 1);
	assert.equal(calls[0][1], 1);
	assert.equal(calls[0][2][2][4], 84);
	assert.equal(calls[0][2][0][0], null, "the factory value elsewhere");
	assert.equal(pt.bands[1].own[2][4], 84);
	assert.ok(dlg.textContent.includes("editor.patune.stored"));
	assert.equal(cell(dlg, 1, 2, 4).value, "84", "read back from the radio");
	assert.ok(buttonNamed(dlg, "editor.patune.review").disabled, "nothing left to store");
});

test("a value out of range or rows that don't rise can't be reviewed", async () => {
	const { dlg } = await open();
	accept(dlg);
	const c = cell(dlg, 0, 0, 0);
	c.value = "300";
	c.dispatch("input");
	assert.ok(dlg.textContent.includes("editor.patune.why_range"));
	assert.ok(buttonNamed(dlg, "editor.patune.review").disabled);
	const c2 = cell(dlg, 0, 0, 0);
	c2.value = "70";	// above the 10 W row's 64
	c2.dispatch("input");
	assert.ok(dlg.textContent.includes("editor.patune.why_order"));
	assert.ok(buttonNamed(dlg, "editor.patune.review").disabled);
	const c3 = cell(dlg, 0, 0, 0);
	c3.value = "";
	c3.dispatch("input");
	assert.ok(buttonNamed(dlg, "editor.patune.review").disabled, "back to factory: no change");
});

test("the radio's refusal is shown and the table keeps the person's edits", async () => {
	const { pt, dlg } = await open();
	accept(dlg);
	const c = cell(dlg, 0, 3, 0);
	c.value = "100";
	c.dispatch("input");
	pt.transmitting = true;
	buttonNamed(dlg, "editor.patune.review").click();
	buttonNamed(dlg, "editor.patune.store").click();
	await tick();
	assert.ok(dlg.textContent.includes("refused 7"));
	assert.equal(cell(dlg, 0, 3, 0).value, "100");
	assert.equal(pt.commits, 0);
});

test("the scale helper sets a row to a percentage of its factory values", async () => {
	const { dlg } = await open();
	accept(dlg);
	const row = find(dlg, (e) => e.id === "patune-scale-row");
	row.value = "3";
	find(dlg, (e) => e.id === "patune-scale-pct").value = "90";
	buttonNamed(dlg, "editor.apply").click();
	assert.equal(cell(dlg, 0, 3, 0).value, "81", "90 % of the 40 W row's 90");
	assert.equal(cell(dlg, 0, 2, 0).value, "", "other rows stay");
});

test("back to factory has its own confirmation and removes every own value", async () => {
	const own = Array.from({ length: 4 }, () => Array(9).fill(null));
	own[3][8] = 140;
	const { pt, dlg, calls } = await open((link) => link.patuneSet(1, own));
	accept(dlg);
	assert.ok(dlg.textContent.includes("editor.patune.state_own"));
	assert.equal(cell(dlg, 1, 3, 8).value, "140", "the band with own values is shown first");
	buttonNamed(dlg, "editor.patune.all_factory").click();
	assert.ok(dlg.textContent.includes("editor.patune.clear_text"));
	assert.equal(pt.clears, 0, "nothing removed before the confirmation");
	buttonNamed(dlg, "editor.patune.all_factory").click();
	await tick();
	assert.deepEqual(calls, [["clear"]]);
	assert.equal(pt.clears, 1);
	assert.ok(dlg.textContent.includes("editor.patune.cleared"));
	assert.equal(cell(dlg, 1, 3, 8).value, "");
	assert.ok(buttonNamed(dlg, "editor.patune.all_factory").disabled, "nothing left to remove");
});

test("without own values, back to factory is not offered", async () => {
	const { dlg } = await open();
	accept(dlg);
	assert.ok(buttonNamed(dlg, "editor.patune.all_factory").disabled);
});

// ---- Save and load a file

// Pick a file in the dialog's file input, as a person does
async function pick(dlg, text) {
	const input = find(dlg, (e) => e.id === "patune-file");
	input.files = [{ text: async () => text }];
	input.dispatch("change");
	await tick();
}

const uhfOwn = (pt) => pt.bands[1].own.map((r) => r.map((v) => (v === 0xFFFF ? null : v)));

test("a file keeps the radio's own and factory values, the board, firmware and date; read back it gives the own values", async () => {
	const { info, data, link } = await open(async (l) => {
		const own = Array.from({ length: 4 }, () => Array(9).fill(null));
		own[2][4] = 84;
		await l.patuneSet(1, own);
	});
	const now = new Date("2026-12-03T00:30:00.123Z");
	const f = toFile({ info, data, radio: RADIO, now });
	assert.equal(f.format, FILE_FORMAT);
	assert.equal(f.version, 1);
	assert.equal(f.saved, "2026-12-03T00:30:00Z");
	assert.deepEqual([f.board, f.radio, f.firmware, f.unit], ["RADIO-A", "Test Radio A", "v0.7.0", "drive step"]);
	assert.deepEqual(f.rows, info.rows);
	assert.equal(f.bands[1].name, "UHF");
	assert.equal(f.bands[1].own[2][4], 84);
	assert.equal(f.bands[1].factory[2][4], 93);
	assert.equal(fileName(RADIO, now), "crucible-power-radio-a-2026-12-03.json");
	const got = fromFile(JSON.stringify(f), { info, data, board: "RADIO-A" });
	assert.deepEqual(got.differ, []);
	assert.equal(got.own[1][2][4], 84);
	assert.equal(got.own[0][0][0], null);
	void link;
});

test("a file that can't be used is refused with the reason", async () => {
	const { info, data } = await open();
	const good = toFile({ info, data, radio: RADIO });
	const load = (f) => fromFile(typeof f === "string" ? f : JSON.stringify(f), { info, data, board: "RADIO-A" });
	assert.equal(load("{not json").error, "file_bad");
	assert.equal(load({ ...good, format: "other" }).error, "file_bad");
	assert.deepEqual(load({ ...good, version: 2 }), { error: "file_version", params: { v: "2" } });
	assert.deepEqual(load({ ...good, board: "RADIO-B", radio: "Test Radio B" }),
		{ error: "file_board", params: { file: "Test Radio B", board: "RADIO-A" } });
	assert.equal(load({ ...good, rows: good.rows.slice(1) }).error, "file_shape", "a row fewer");
	assert.equal(load({ ...good, rows: ["L (5 W)", "M (10 W)", "H (25 W)", "H+ (40 W)"] }).error, undefined,
		"renamed rows load by position");
	assert.equal(load({ ...good, unit: "DAC count" }).error, "file_shape");
	const hz = structuredClone(good);
	hz.bands[1].hz[0] = 401000000;
	assert.equal(load(hz).error, "file_shape");
	const frac = structuredClone(good);
	frac.bands[0].own[0][0] = 60.5;
	assert.equal(load(frac).error, "file_shape");
	const short = structuredClone(good);
	short.bands[0].own.pop();
	assert.equal(load(short).error, "file_shape");
});

test("an own value equal to this radio's factory value loads as the factory value; other factory values are counted", async () => {
	const { info, data } = await open();
	const f = toFile({ info, data, radio: RADIO });
	f.bands[1].own[2][4] = 93;	// this radio's factory value
	f.bands[1].own[2][5] = 92;
	f.bands[1].factory[0][0] = 41;
	f.bands[1].factory[3][8] = 140;
	const got = fromFile(JSON.stringify(f), { info, data, board: "RADIO-A" });
	assert.equal(got.own[1][2][4], null);
	assert.equal(got.own[1][2][5], 92);
	assert.deepEqual(got.differ, [{ band: 1, n: 2 }]);
});

test("Save to file saves what the radio has, not the unsaved edits, and says so", async () => {
	const { dlg, files, pt } = await open(async (l) => {
		const own = Array.from({ length: 4 }, () => Array(9).fill(null));
		own[2][4] = 84;
		await l.patuneSet(1, own);
	});
	accept(dlg);
	buttonNamed(dlg, "editor.patune.save").click();
	assert.equal(files.length, 1);
	assert.match(files[0].name, /^crucible-power-radio-a-\d{4}-\d\d-\d\d\.json$/);
	assert.equal(files[0].type, "application/json");
	assert.deepEqual(JSON.parse(files[0].text).bands[1].own, uhfOwn(pt));
	assert.ok(dlg.textContent.includes("editor.patune.saved {"));
	const c = cell(dlg, 1, 2, 5);
	c.value = "92";
	c.dispatch("input");
	buttonNamed(dlg, "editor.patune.save").click();
	assert.equal(JSON.parse(files[1].text).bands[1].own[2][5], null, "the radio's value, not the edit");
	assert.ok(dlg.textContent.includes("editor.patune.saved_pending"));
});

test("Load from file only fills the boxes; Review changes and Store in radio write it", async () => {
	const saved = await open(async (l) => {
		const own = Array.from({ length: 4 }, () => Array(9).fill(null));
		own[2][4] = 84;
		own[2][5] = 92;
		await l.patuneSet(1, own);
	});
	accept(saved.dlg);
	buttonNamed(saved.dlg, "editor.patune.save").click();
	const text = saved.files[0].text;

	const { dlg, calls, pt } = await open();	// a radio at factory
	accept(dlg);
	await pick(dlg, text);
	assert.deepEqual(calls, [], "nothing sent");
	assert.equal(pt.commits, 0);
	assert.ok(dlg.textContent.includes('editor.patune.loaded {"n":2}'));
	assert.equal(cell(dlg, 1, 2, 4).value, "84", "the band with the values is shown");
	buttonNamed(dlg, "editor.patune.review").click();
	buttonNamed(dlg, "editor.patune.store").click();
	await tick();
	assert.equal(pt.bands[1].own[2][4], 84);
	assert.equal(pt.bands[1].own[2][5], 92);
});

test("a file for another kind of radio is refused and changes nothing", async () => {
	const other = await open(undefined, { radio: { board: "RADIO-B", name: "Test Radio B", firmware: "x" } });
	accept(other.dlg);
	buttonNamed(other.dlg, "editor.patune.save").click();
	const { dlg, calls } = await open();
	accept(dlg);
	await pick(dlg, other.files[0].text);
	assert.ok(dlg.textContent.includes("editor.patune.file_board"));
	assert.equal(buttonNamed(dlg, "editor.patune.review").disabled, true);
	assert.deepEqual(calls, []);
});

test("another radio's factory values: a warning first, Cancel loads nothing, Load anyway fills the boxes", async () => {
	const { dlg, info, data, calls } = await open();
	const f = toFile({ info, data, radio: RADIO });
	f.bands[1].factory[2][4] = 90;
	f.bands[1].own[2][4] = 84;
	accept(dlg);
	await pick(dlg, JSON.stringify(f));
	assert.ok(dlg.textContent.includes("editor.patune.differ_head"));
	assert.ok(dlg.textContent.includes('editor.patune.differ_band {"band":"UHF","n":1}'));
	assert.equal(find(dlg, (e) => e.className === "patune-in"), null, "no table behind the warning");
	buttonNamed(dlg, "editor.cancel").click();
	find(dlg, (e) => e.attrs.role === "tab" && e.textContent.startsWith("UHF")).click();
	assert.equal(cell(dlg, 1, 2, 4).value, "", "nothing filled");
	await pick(dlg, JSON.stringify(f));
	buttonNamed(dlg, "editor.patune.differ_load").click();
	assert.equal(cell(dlg, 1, 2, 4).value, "84");
	assert.deepEqual(calls, [], "still nothing sent");
});

test("a loaded value outside the range shows the usual error and blocks Review", async () => {
	const { dlg, info, data } = await open();
	const f = toFile({ info, data, radio: RADIO });
	f.bands[1].own[0][0] = 300;
	accept(dlg);
	await pick(dlg, JSON.stringify(f));
	assert.ok(dlg.textContent.includes("editor.patune.why_range"));
	assert.equal(buttonNamed(dlg, "editor.patune.review").disabled, true);
});

test("after a load the band with a problem shows first; from another band, the error says where it is", async () => {
	const { dlg, info, data } = await open();
	const f = toFile({ info, data, radio: RADIO });
	f.bands[1].own[2][4] = 84;	// a fine change on UHF
	f.bands[0].own[0][0] = 20;	// below the VHF range
	accept(dlg);
	await pick(dlg, JSON.stringify(f));
	assert.ok(cell(dlg, 0, 0, 0), "VHF, the band with the problem, is shown");
	assert.ok(dlg.textContent.includes("editor.patune.why_range"));
	find(dlg, (e) => e.attrs.role === "tab" && e.textContent.startsWith("UHF")).click();
	assert.ok(dlg.textContent.includes('editor.patune.bad_other {"bands":"VHF"}'));
	assert.equal(buttonNamed(dlg, "editor.patune.review").disabled, true);
});

test("levels with a fixed drive are marked in the level table and named under the range; none without them", async () => {
	const { dlg } = await open(async () => {}, { fake: { fixed: [0, 1] } });
	accept(dlg);
	assert.ok(dlg.textContent.includes('editor.patune.fixed_note {"levels":"1, 2"}'));
	const rows = [];
	dlg.find((e) => { if (e.tagName === "TR" && e.className === "patune-fixed") rows.push(e); return false; });
	assert.equal(rows.length, 2);
	assert.ok(rows.every((r) => r.textContent.includes("editor.patune.fixed")));
	const plain = await open();
	accept(plain.dlg);
	assert.ok(!plain.dlg.textContent.includes("editor.patune.fixed"));
});

// A VHF table from a real radio (u120): its factory L row is 53 at 136 MHz and 54 at 155 MHz, under the 56 the L level
// needs to drive over the fixed -L level, so the radio refused every store of the band and the editor marked only the
// cell the person typed
const VHF_REFUSED = REFUSED_FIRST;

test("factory values the radio refuses are marked with a reason and what passes; Review waits for them", async () => {
	const { pt, dlg, calls, data } = await open(async () => {}, { factory: [VHF_REFUSED] });
	accept(dlg);
	assert.ok(cell(dlg, 0, 0, 0), "VHF is shown");
	// the levels on the L row read back as not transmitting there
	assert.equal(data[0].levels[1][0], null);
	assert.ok(dlg.textContent.includes("editor.patune.no_tx"));
	// both factory cells, named, with the values that pass; told before any change
	assert.ok(dlg.textContent.includes('editor.patune.bad_head_now {"band":"VHF"}'));
	assert.ok(dlg.textContent.includes('editor.patune.why_first {"cell":"editor.patune.cell {\\"row\\":\\"5 W\\",\\"mhz\\":\\"136.0\\"}","value":"editor.patune.v_factory {\\"n\\":53}","n":56,"row":"5 W"}'));
	assert.ok(dlg.textContent.includes('editor.patune.fix_range {"lo":56,"hi":60}'));
	assert.ok(dlg.textContent.includes('editor.patune.fix_range {"lo":56,"hi":57}'), "155 MHz: under M's 58");
	assert.equal(cell(dlg, 0, 0, 0).attrs["aria-invalid"], "true");
	assert.equal(cell(dlg, 0, 0, 2).attrs["aria-invalid"], "true");
	assert.equal(cell(dlg, 0, 0, 1).attrs["aria-invalid"], undefined);
	assert.match(cell(dlg, 0, 0, 0).attrs["aria-describedby"], /patune-0-0-0-why/);
	// a change elsewhere in the band can't be reviewed while they fail: the radio would refuse it
	const m = cell(dlg, 0, 1, 4);
	m.value = "72";
	m.dispatch("input");
	assert.ok(dlg.textContent.includes('editor.patune.bad_head {"band":"VHF"}'));
	assert.ok(buttonNamed(dlg, "editor.patune.review").disabled);
	// one fixed, one left: still blocked
	const a = cell(dlg, 0, 0, 0);
	a.value = "56";
	a.dispatch("input");
	assert.ok(buttonNamed(dlg, "editor.patune.review").disabled);
	assert.equal(cell(dlg, 0, 0, 0).attrs["aria-invalid"], undefined);
	const b = cell(dlg, 0, 0, 2);
	b.value = "56";
	b.dispatch("input");
	const review = buttonNamed(dlg, "editor.patune.review");
	assert.ok(!review.disabled, "both fixed: Review");
	review.click();
	buttonNamed(dlg, "editor.patune.store").click();
	await tick();
	assert.equal(calls.length, 1);
	assert.equal(pt.commits, 1, "the simulated radio takes it, as the radio did with 56 in both cells");
	assert.deepEqual(pt.bands[0].own[0], [56, 0xFFFF, 56, 0xFFFF, 0xFFFF]);
	assert.ok(!dlg.textContent.includes("editor.patune.no_tx"), "every level transmits now");
});

test("the simulated radio refuses a band whose first row is under first_min, factory or own", async () => {
	const { link } = radio({ factory: [VHF_REFUSED] });
	const info = await link.patuneInfo();
	assert.deepEqual(info.bands.map((b) => b.first_min), [56, 29]);
	const own = Array.from({ length: 4 }, () => Array(5).fill(null));
	own[1][4] = 72;
	await assert.rejects(link.patuneSet(0, own), (e) => e instanceof LinkError && e.status === 2);
	own[0][0] = 56;
	await assert.rejects(link.patuneSet(0, own), (e) => e instanceof LinkError && e.status === 2, "155 MHz still 54");
	own[0][2] = 56;
	await link.patuneSet(0, own);
});

test("a band left unchanged doesn't block Review on another band", async () => {
	const { dlg } = await open(async () => {}, { factory: [VHF_REFUSED] });
	accept(dlg);
	find(dlg, (e) => e.attrs.role === "tab" && e.textContent.startsWith("UHF")).click();
	const c = cell(dlg, 1, 2, 4);
	c.value = "84";
	c.dispatch("input");
	assert.ok(!buttonNamed(dlg, "editor.patune.review").disabled);
	assert.ok(!dlg.textContent.includes("editor.patune.bad_other"));
});

// ---- rows no level uses (PATUNE INFO unused): a radio whose levels on a band come from some rows only

test("the link reads each band's unused rows; none from a radio that doesn't list them", async () => {
	assert.deepEqual((await radio({ unused: UNUSED_ROWS }).link.patuneInfo()).bands.map((b) => b.unused), [[], [0, 1, 2]]);
	assert.deepEqual((await radio().link.patuneInfo()).bands.map((b) => b.unused), [[], []]);
});

test("the dialog's checks skip unused rows in the order and refuse an own value on one", () => {
	// three rows, the first two feed no level: the top row may go under them
	const band = { hz: [1, 2], min: 55, max: 200, unused: [0, 1] };
	const factory = [[90, 92], [120, 125], [170, 175]];
	assert.ok(!rowUsed(band, 0) && !rowUsed(band, 1) && rowUsed(band, 2) && rowUsed({ hz: [] }, 0));
	assert.equal(checkBand(band, factory, [[null, null], [null, null], [80, null]]).size, 0, "under the unused rows: fine");
	const bad = checkBand(band, factory, [[100, null], [null, null], [null, null]]);
	assert.deepEqual([...bad].map(([k, w]) => [k, w.why]), [["0,0", "unused"]]);
	// with an unused row between two in use, the order compares the rows around it
	const mid = { hz: [1], min: 10, max: 200, unused: [1] };
	assert.equal(checkBand(mid, [[60], [50], [70]], [[null], [null], [null]]).size, 0, "the unused 50 isn't compared");
	assert.deepEqual(checkBand(mid, [[60], [50], [70]], [[null], [null], [60]]).get("2,0"),
		{ why: "order", v: 60, factory: false, prev: 60, lo: 61, hi: 200 });
});

test("the simulated radio refuses an own value on an unused row and doesn't compare those rows", async () => {
	const { link, pt } = radio({ unused: UNUSED_ROWS });
	const own = Array.from({ length: 4 }, () => Array(9).fill(null));
	own[3][4] = 80;	// the top row under the unused 25 W row's factory 93
	await link.patuneSet(1, own);
	assert.equal(pt.bands[1].own[3][4], 80);
	own[1][4] = 60;
	await assert.rejects(link.patuneSet(1, own), (e) => e instanceof LinkError && e.status === 2);
	assert.equal(pt.bands[1].own[1][4], 0xFFFF, "nothing stored");
});

test("a single active row has a band-scale slider and keeps its per-frequency inputs", async () => {
	const { pt, dlg, calls, data } = await open(async () => {}, { fake: { unused: UNUSED_ROWS } });
	accept(dlg);
	assert.ok(!dlg.textContent.includes("editor.patune.unused_note"), "VHF uses every row");
	assert.ok(dlg.textContent.includes("editor.patune.how_first"), "VHF's first row has its minimum");
	assert.ok(!cell(dlg, 0, 0, 0).disabled);
	assert.equal(find(dlg, (e) => e.attrs.type === "range"), null, "VHF keeps the row picker");
	find(dlg, (e) => e.attrs.role === "tab" && e.textContent.startsWith("UHF")).click();
	assert.match(dlg.textContent, /editor\.patune\.how_single \{"band":"UHF","row":"40 W"/);
	assert.ok(dlg.textContent.includes('editor.patune.unused_note {"band":"UHF","rows":"5\u00a0W, 10\u00a0W, 25\u00a0W"}'));
	assert.ok(!dlg.textContent.includes("editor.patune.how_first"), "UHF's first row is unused: no minimum to name");
	assert.match(cell(dlg, 1, 0, 4).attrs["aria-describedby"], /patune-unused-note/, "a screen reader hears why");
	for (let r = 0; r < 3; r++) assert.ok(cell(dlg, 1, r, 4).disabled, `row ${r} off`);
	assert.ok(!cell(dlg, 1, 3, 4).disabled, "the top row is in use");
	const grid = find(dlg, (e) => e.className === "patune-table");
	assert.equal(grid.find((e) => e.tagName === "TBODY").children[0].children[0].textContent, "40 W", "the editable row is first");
	const rows = dlg.all((e) => e.tagName === "TR" && e.className === "patune-unused");
	assert.equal(rows.length, 3);
	assert.ok(rows[0].textContent.includes("editor.patune.unused"), "each off cell says so");
	assert.equal(find(dlg, (e) => e.id === "patune-scale-row"), null, "the active row is already known");
	const slider = find(dlg, (e) => e.attrs.type === "range");
	const pct = find(dlg, (e) => e.id === "patune-scale-pct");
	assert.equal(slider.value, "100");
	pct.value = "95";
	pct.dispatch("input");
	assert.equal(slider.value, "95");
	slider.value = "90";
	slider.dispatch("input");
	assert.equal(pct.value, "90");
	assert.ok(buttonNamed(dlg, "editor.patune.review").disabled, "dragging doesn't change the table until Apply");
	buttonNamed(dlg, "editor.apply").click();
	for (const [i, f] of data[1].factory[3].entries()) {
		assert.equal(cell(dlg, 1, 3, i).value, String(Math.round(f * 0.9)));
		assert.equal(cell(dlg, 1, 2, i).value, "");
	}
	assert.deepEqual(calls, [], "Apply only stages the edits");
	// the top row under the unused rows' factory values: no error, Review, Store
	const c = cell(dlg, 1, 3, 4);
	c.value = "80";
	c.dispatch("input");
	assert.ok(!dlg.textContent.includes("editor.patune.why_order"));
	const review = buttonNamed(dlg, "editor.patune.review");
	assert.ok(!review.disabled);
	review.click();
	assert.deepEqual(calls, [], "Review only lists the edits");
	buttonNamed(dlg, "editor.patune.store").click();
	await tick();
	assert.equal(calls.length, 1);
	assert.equal(pt.bands[1].own[3][4], 80);
});

test("a loaded value on an unused row is named, its box stays open to clear it, and Review waits", async () => {
	const { dlg, info, data } = await open(async () => {}, { fake: { unused: UNUSED_ROWS } });
	accept(dlg);
	const file = toFile({ info, data, radio: RADIO });
	file.bands[1].own[1][4] = 60;
	await pick(dlg, JSON.stringify(file));
	assert.ok(dlg.textContent.includes("editor.patune.why_unused"));
	assert.ok(dlg.textContent.includes("editor.patune.fix_clear"));
	const c = cell(dlg, 1, 1, 4);
	assert.ok(!c.disabled, "open, so the value can be cleared");
	assert.equal(c.attrs["aria-invalid"], "true");
	assert.ok(buttonNamed(dlg, "editor.patune.review").disabled);
	c.value = "";
	c.dispatch("input");
	assert.ok(!dlg.textContent.includes("editor.patune.why_unused"));
});

async function levelChoices(dlg) {
	buttonNamed(dlg, "editor.patune.level_choose_frequency").click();
	buttonNamed(dlg, "editor.patune.level_verify_frequency").click();
	await tick();
}

test("exact-frequency calibration uses manual PTT by default and stores only the reviewed level", async () => {
	const { pt, link, dlg } = await open(undefined, { fake: { levelGuide: true } });
	const btn = (label) => buttonNamed(dlg, `editor.patune.level_${label}`);
	const input = (id) => find(dlg, (e) => e.id === `pa-level-${id}`);
	accept(dlg, false);
	await tick();
	assert.match(dlg.textContent, /editor.patune.level_tuned_only/);
	assert.equal(find(dlg, (e) => e.attrs.name === "pa-slot"), null);
	await levelChoices(dlg);
	input("scope").value = "0";
	btn("start").click();
	assert.match(dlg.textContent, /"level":"−L","mhz":"446.000"/);
	assert.ok(btn("transmit_now").disabled);
	assert.ok(input("watts").disabled);
	input("drive").value = "650";
	input("drive").dispatch("input");
	assert.match(dlg.textContent, /"current":608,"step":"650"/);
	btn("arm_manual").click();
	await tick();
	assert.deepEqual(pt.levelRequests, [{ level: 0, step: 650, pulse: false }]);
	pt.levelTrial.end = Date.now() - 1;
	await new Promise((resolve) => setTimeout(resolve, 250));
	input("watts").value = "1,5";
	btn("record").click();
	btn("review").click();
	assert.match(dlg.textContent, /"current":608,"step":650,"watts":1.5/);
	assert.equal(pt.levelProfiles.size, 0);
	btn("save").click();
	await tick();
	assert.deepEqual((await link.patuneLevelInfo()).levels.map((l) => l.saved), [650, 0, 0, 0, 0]);
	await levelChoices(dlg);
	btn("undo").click();
	assert.deepEqual(pt.levelProfiles.get(446000000), [650, 0, 0, 0, 0]);
	btn("save").click();
	await tick();
	assert.equal(pt.levelProfiles.has(446000000), false);
	pt.levelTuneHz = 146000000;
	assert.deepEqual((await link.patuneLevelInfo()).levels.map((l) => l.current), [965, 1088, 1380, 1692, 2066]);
	dlg.close();
});

test("a change to an untouched level invalidates the review and the radio rejects an outdated save", async () => {
	const { pt, link, dlg } = await open(undefined, { fake: { levelGuide: true } });
	const btn = (label) => buttonNamed(dlg, `editor.patune.level_${label}`);
	accept(dlg, false);
	await tick();
	pt.levelProfiles.set(446000000, [650, 0, 0, 0, 0]);
	btn("read_again").click();
	await tick();
	await levelChoices(dlg);
	find(dlg, (e) => e.id === "pa-level-scope").value = "0";
	btn("restore").click();
	pt.levelProfiles.set(446000000, [650, 1150, 0, 0, 0]);
	btn("save").click();
	await tick();
	assert.match(dlg.textContent, /editor.patune.level_profile_changed/);
	assert.deepEqual(pt.levelProfiles.get(446000000), [650, 1150, 0, 0, 0]);
	await assert.rejects(link.patuneLevelStore(446000000, [0, 0, 0, 0, 0], [650, 0, 0, 0, 0]), { status: 7 });
	dlg.close();
});

test("timed calibration requires separate confirmation and Stop cancels a single test", async () => {
	const { pt, dlg } = await open(undefined, { fake: { levelGuide: true } });
	const btn = (label) => buttonNamed(dlg, `editor.patune.level_${label}`);
	accept(dlg, false);
	await tick();
	await levelChoices(dlg);
	find(dlg, (e) => e.id === "pa-level-scope").value = "0";
	btn("start").click();
	btn("transmit_now").click();
	assert.equal(pt.levelRequests.length, 0);
	const load = find(dlg, (e) => e.id === "pa-level-load");
	load.checked = true;
	load.dispatch("change");
	assert.equal(pt.levelRequests.length, 0);
	const go = btn("transmit_now");
	go.click();
	go.click();
	await tick();
	assert.deepEqual(pt.levelRequests, [{ level: 0, step: 608, pulse: true }]);
	btn("stop_test").click();
	await tick();
	assert.deepEqual(pt.levelRequests[1], { level: 0, step: 0, pulse: false });
	assert.equal(pt.levelTrial.state, 4);
	assert.equal(pt.levelProfiles.size, 0);
	dlg.close();
});

test("slot firmware verifies frequency, confirms an atomic replacement and can restore the previous slot", async () => {
	const { pt, link, dlg } = await open(undefined, { fake: { levelGuide: true, levelSlots: "full" } });
	const btn = (label) => buttonNamed(dlg, `editor.patune.level_${label}`);
	const input = (id) => find(dlg, (e) => e.id === `pa-level-${id}`);
	const initial = await link.patuneLevelSlots();
	accept(dlg, false);
	await tick();
	assert.match(dlg.textContent, /436.000/);
	assert.ok(btn("choose_frequency").disabled);
	const slot = find(dlg, (e) => e.attrs.name === "pa-slot" && String(e.value) === "2");
	slot.dispatch("change");
	assert.match(dlg.textContent, /editor.patune.level_saved_adjustments/);
	assert.match(dlg.textContent, /editor.patune.level_saved_drive .*1120/);
	btn("choose_frequency").click();
	input("frequency").value = "custom";
	input("frequency").dispatch("change");
	input("custom").value = "445.500";
	btn("verify_frequency").click();
	await tick();
	assert.match(dlg.textContent, /editor.patune.level_frequency_mismatch/);
	assert.equal(pt.levelRequests.length, 0);
	pt.levelTuneHz = 445500000;
	btn("verify_frequency").click();
	await tick();
	input("scope").value = "0";
	btn("start").click();
	input("goal").value = "2";
	input("goal").dispatch("input");
	btn("arm_manual").click();
	await tick();
	pt.levelTrial.end = Date.now() - 1;
	await new Promise((resolve) => setTimeout(resolve, 250));
	input("watts").value = "1.5";
	btn("record").click();
	assert.ok(btn("try_different"));
	btn("review").click();
	assert.match(dlg.textContent, /editor.patune.level_remove_values/);
	assert.match(dlg.textContent, /editor.patune.level_removed_drive .*1120/);
	assert.ok(btn("save").disabled);
	assert.equal(pt.levelSlotWrites, 0);
	const confirm = find(dlg, (e) => e.id === "pa-confirm-replacement");
	confirm.checked = true;
	confirm.dispatch("change");
	btn("save").click();
	await tick();
	assert.equal(pt.levelSlotWrites, 1);
	const stored = await link.patuneLevelSlots();
	assert.equal(stored[2].hz, 445500000);
	assert.deepEqual(stored.slice(0, 2), initial.slice(0, 2));
	btn("undo").click();
	pt.levelTuneHz = 446000000;
	btn("verify_frequency").click();
	await tick();
	const undoConfirm = find(dlg, (e) => e.id === "pa-confirm-replacement");
	undoConfirm.checked = true;
	undoConfirm.dispatch("change");
	btn("save").click();
	await tick();
	assert.equal(pt.levelSlotWrites, 2);
	assert.deepEqual(await link.patuneLevelSlots(), initial);
	dlg.close();
});

test("saved adjustments use names only when they apply to that frequency and are unique", async () => {
	const { link, dlg } = await open(undefined, { fake: { levelGuide: true, levelSlots: "full" } });
	const read = link.patuneLevelInfo.bind(link);
	link.patuneLevelInfo = async () => {
		const info = await read();
		info.levels[0].name = "45W";
		info.levels[2].name = "45W";
		return info;
	};
	accept(dlg, false);
	await tick();
	const pick = (i) => find(dlg, (e) => e.attrs.name === "pa-slot" && String(e.value) === String(i)).dispatch("change");
	const names = () => dlg.all((e) => e.tagName === "DT").map((e) => e.textContent);
	pick(0);
	assert.deepEqual(names(), ['editor.patune.level_level_number {"level":1}']);
	pick(2);
	assert.deepEqual(names(), ['editor.patune.level_level_number {"level":1}', "L"]);
	dlg.close();
});

test("an empty slot proposes a free frequency and stops offering Save when verification is lost", async () => {
	const { pt, link, dlg } = await open(undefined, { fake: { levelGuide: true, levelSlots: "1" } });
	const btn = (label) => buttonNamed(dlg, `editor.patune.level_${label}`);
	const input = (id) => find(dlg, (e) => e.id === `pa-level-${id}`);
	accept(dlg, false);
	await tick();
	find(dlg, (e) => e.attrs.name === "pa-slot" && String(e.value) === "1").dispatch("change");
	btn("choose_frequency").click();
	assert.equal(input("frequency").value, "436000000");
	input("frequency").value = "446000000";
	input("frequency").dispatch("change");
	assert.ok(btn("verify_frequency").disabled);
	input("frequency").value = "436000000";
	input("frequency").dispatch("change");
	pt.levelTuneHz = 436000000;
	btn("verify_frequency").click();
	await tick();
	btn("start").click();
	input("goal").value = "0";
	input("goal").dispatch("input");
	btn("arm_manual").click();
	await tick();
	assert.equal(pt.levelRequests.length, 0);
	input("goal").value = "2.5";
	input("goal").dispatch("input");
	btn("arm_manual").click();
	await tick();
	pt.levelTrial.end = Date.now() - 1;
	await new Promise((resolve) => setTimeout(resolve, 250));
	input("watts").value = "2";
	btn("record").click();
	btn("try_different").click();
	input("drive").value = "660";
	input("drive").dispatch("input");
	assert.ok(btn("review").disabled);
	btn("arm_manual").click();
	await tick();
	btn("stop_test").click();
	await tick();
	assert.equal(String(input("drive").value), "660");
	assert.ok(btn("review").disabled, "stopping a different drive leaves the previous reading ineligible");
	input("drive").value = "608";
	input("drive").dispatch("input");
	btn("review").click();
	assert.match(dlg.textContent, /editor.patune.level_desired_readback .*2.5/);
	const readSlots = link.patuneLevelSlots.bind(link);
	link.patuneLevelSlots = () => pt.levelSlotWrites ? Promise.reject(new Error("readback lost")) : readSlots();
	btn("save").click();
	await tick();
	assert.equal(pt.levelSlotWrites, 1);
	assert.match(dlg.textContent, /editor.patune.level_save_unknown/);
	assert.ok(btn("read_again"));
	assert.equal(btn("save"), null);
	link.patuneLevelSlots = readSlots;
	btn("read_again").click();
	await tick();
	assert.equal((await readSlots())[1].hz, 436000000);
	assert.equal(pt.levelSlotWrites, 1);
	dlg.close();
});

test("undo reviews and confirms that the last adjustment empties its slot", async () => {
	const { pt, link, dlg } = await open(undefined, { fake: { levelGuide: true, levelSlots: "1" } });
	const btn = (label) => buttonNamed(dlg, `editor.patune.level_${label}`);
	const before = await link.patuneLevelSlots();
	accept(dlg, false);
	await tick();
	find(dlg, (e) => e.attrs.name === "pa-slot" && String(e.value) === "1").dispatch("change");
	btn("choose_frequency").click();
	pt.levelTuneHz = 436000000;
	btn("verify_frequency").click();
	await tick();
	btn("start").click();
	btn("arm_manual").click();
	await tick();
	pt.levelTrial.end = Date.now() - 1;
	await new Promise((resolve) => setTimeout(resolve, 250));
	find(dlg, (e) => e.id === "pa-level-watts").value = "2";
	btn("record").click();
	btn("review").click();
	btn("save").click();
	await tick();
	assert.equal((await link.patuneLevelSlots())[1].hz, 436000000);
	btn("undo").click();
	btn("verify_frequency").click();
	await tick();
	assert.match(dlg.textContent, /editor.patune.level_slot_will_empty/);
	assert.equal(pt.levelSlotWrites, 1);
	btn("save").click();
	await tick();
	assert.match(dlg.textContent, /editor.patune.level_slot_emptied/);
	assert.doesNotMatch(dlg.textContent, /editor.patune.level_saved /);
	assert.equal(pt.levelSlotWrites, 2);
	assert.deepEqual(await link.patuneLevelSlots(), before);
	dlg.close();
});

test("a missed reading can be repeated without a transmission request or losing earlier levels", async () => {
	const { pt, dlg } = await open(undefined, { fake: { levelGuide: true, levelSlots: "1" } });
	const btn = (label) => buttonNamed(dlg, `editor.patune.level_${label}`);
	const input = (id) => find(dlg, (e) => e.id === `pa-level-${id}`);
	const completeTrial = async () => {
		btn("arm_manual").click();
		await tick();
		pt.levelTrial.end = Date.now() - 1;
		await new Promise((resolve) => setTimeout(resolve, 250));
	};
	accept(dlg, false);
	await tick();
	find(dlg, (e) => e.attrs.name === "pa-slot" && String(e.value) === "2").dispatch("change");
	btn("choose_frequency").click();
	btn("verify_frequency").click();
	await tick();
	const [, count] = dlg.all((e) => e.attrs.name === "pa-level-count");
	count.checked = true;
	count.dispatch("change");
	assert.ok(btn("restore_all"));
	btn("start").click();
	await completeTrial();
	input("watts").value = "1.5";
	btn("record").click();
	btn("next").click();
	input("goal").value = "5";
	input("goal").dispatch("input");
	await completeTrial();
	const drive = input("drive").value;
	const requests = pt.levelRequests.length;
	btn("repeat_reading").click();
	assert.equal(pt.levelRequests.length, requests);
	assert.equal(input("drive").value, drive);
	assert.equal(input("goal").value, "5");
	assert.ok(input("watts").disabled);
	await completeTrial();
	input("watts").value = "4";
	btn("record").click();
	btn("next").click();
	for (let i = 2; i < 5; i++) {
		await completeTrial();
		input("watts").value = String(i + 5);
		btn("record").click();
		btn(i === 4 ? "review" : "next").click();
	}
	assert.match(dlg.textContent, /editor.patune.level_change .*1.5/);
	assert.match(dlg.textContent, /editor.patune.level_desired_readback .*5/);
	assert.equal(pt.levelSlotWrites, 0);
	dlg.close();
});
