// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The radio status line and the capture log panel: status from each sample's fields (present, missing, stale), and
// the log's following, scrolling, bounds, order and capture resets, against a small fake DOM with row heights.
//   node --test tools/debug-recorder/frontend/test/

import { test } from "node:test";
import assert from "node:assert/strict";
import { radioStatus, sUnits, mhz } from "../radiostatus.js";
import { LiveLog, LogModel, clock } from "../livelog.js";

// ---- status line ----

const core = (o = {}) => ({ state: "rx", mode: "dmr", sql_close: "1", rx_hz: "442100000", tx_hz: "447100000", rssi_dbm: "-112", ...o });
const st = (sections, opts = {}) => radioStatus({ sections }, { at: 1000, now: 1500, intervalMs: 2000, ...opts });

test("status: each state from the protocol's fields", () => {
	assert.equal(st({ core: core({ state: "idle" }) }).state, "idle");
	assert.equal(st({ core: core() }).state, "listening");
	assert.equal(st({ core: core(), features: { scan: "zone" } }).state, "scanning");
	assert.equal(st({ core: core({ state: "idle" }), features: { scan: "vfo" } }).state, "scanning", "between scan hops the core is idle");
	assert.equal(st({ core: core(), features: { scan: "off" } }).state, "listening");
	assert.equal(st({ core: core({ sql_close: "0" }), features: { scan: "zone" } }).state, "receiving");
	assert.equal(st({ core: core(), dmr: { "dmr.state": "rx" } }).state, "receiving");
	assert.equal(st({ core: core(), dmr: { "dmr.state": "rx_other" } }).state, "receiving");
	assert.equal(st({ core: core({ state: "tx" }) }).state, "transmitting");
	assert.equal(st({ core: core(), dmr: { "dmr.state": "tx_ending" } }).state, "transmitting");
});

test("status: the DMR view counts only on a DMR channel, and never turns a refused transmission into one", () => {
	assert.equal(st({ core: core({ mode: "fm" }), dmr: { "dmr.state": "rx" } }).state, "listening");
	assert.equal(st({ core: core({ mode: "fm" }), dmr: { "dmr.state": "tx" } }).state, "listening");
	assert.equal(st({ core: core({ state: "tx_denied" }), dmr: { "dmr.state": "tx" } }).state, "listening");
	assert.equal(st({ core: core({ state: "tx_denied", sql_close: "0" }) }).state, "receiving");
});

test("status: frequency, mode and signal only where they mean something", () => {
	let s = st({ core: core({ sql_close: "0", rssi_dbm: "-85" }) });
	assert.deepEqual([s.label, s.mode, s.freq, s.signal], ["Receiving", "DMR", "442.1000 MHz", "S9+8 · −85 dBm"]);
	s = st({ core: core({ state: "tx" }) });
	assert.equal(s.freq, "447.1000 MHz");
	assert.equal(s.signal, "", "no signal while transmitting");
	assert.equal(st({ core: core() }).signal, "", "no signal while nothing is heard");
	assert.equal(st({ core: core({ sql_close: "0", rssi_dbm: "0" }) }).signal, "", "0 is unknown");
	assert.equal(st({ core: core({ sql_close: "0", rssi_dbm: undefined }) }).signal, "", "an older firmware without rssi");
	assert.equal(st({ core: core({ state: "idle" }) }).freq, "", "no frequency while idle");
	assert.equal(st({ core: core({ rx_hz: "0" }) }).freq, "");
	assert.equal(st({ core: core({ mode: undefined }) }).mode, "");
});

test("status: a caller only for this sample's received DMR call", () => {
	const rx = { core: core(), dmr: { "dmr.state": "rx" } };
	assert.equal(st(rx, { caller: "SIM CALLER" }).caller, "SIM CALLER");
	assert.equal(st(rx).caller, "", "no label: plain Receiving");
	assert.equal(st(rx).label, "Receiving");
	assert.equal(st({ core: core(), dmr: { "dmr.state": "rx_other" } }, { caller: "SIM CALLER" }).caller, "");
	assert.equal(st({ core: core({ state: "tx" }) }, { caller: "SIM CALLER" }).caller, "");
	assert.equal(st({ core: core({ mode: "fm", sql_close: "0" }) }, { caller: "SIM CALLER" }).caller, "");
});

test("status: missing, unknown and stale samples say nothing about the radio", () => {
	for (const [s, opts] of [[null, {}], [{ sections: {} }, {}], [{ sections: { core: { mode: "dmr" } } }, {}],
		[{ sections: { core: core({ state: "weird" }) } }, {}],
		[{ sections: { core: core({ sql_close: "0" }) } }, { at: 0, now: 6001, intervalMs: 2000 }],
		[{ sections: { core: core({ sql_close: "0" }) } }, { at: 0, now: 30001, intervalMs: 10000 }]]) {
		const r = radioStatus(s, { at: 0, now: 0, ...opts });
		assert.equal(r.state, "unknown", JSON.stringify(s));
		assert.deepEqual([r.freq, r.signal, r.caller, r.mode], ["", "", "", ""]);
		assert.ok(r.why);
	}
	assert.equal(radioStatus({ sections: { core: core() } }, { at: 0, now: 5000, intervalMs: 1000 }).state, "listening", "5 s is still fresh");
});

test("S units follow the radio's meter scale; MHz keeps 6.25 kHz steps", () => {
	assert.deepEqual([-150, -141, -136, -93, -92, -73, -33].map(sUnits), ["S0", "S1", "S1", "S9", "S9+1", "S9+20", "S9+60"]);
	assert.equal(mhz("146520000"), "146.5200 MHz");
	assert.equal(mhz("442106250"), "442.10625 MHz");
	assert.equal(mhz(""), "");
});

// ---- capture log ----

const ROW = 20;

class FakeEl {
	constructor(tag, view) {
		this.tag = tag;
		this.view = view;
		this.children = [];
		this.parent = null;
		this.dataset = {};
		this.listeners = {};
		this.textContent = "";
		this.hidden = false;
		this.disabled = false;
		this._top = 0;
	}
	append(...c) { for (const x of c) { x.parent = this; this.children.push(x); } }
	remove() { const p = this.parent; p.children.splice(p.children.indexOf(this), 1); this.parent = null; }
	replaceChildren() { this.children = []; this._top = 0; }
	get firstElementChild() { return this.children[0] || null; }
	addEventListener(n, f) { (this.listeners[n] ||= []).push(f); }
	// the scrolling list: rows of ROW px; the note above it takes 20 px of its height when shown
	get clientHeight() { return this.view.height - (this.view.note && !this.view.note.hidden ? 20 : 0); }
	get scrollHeight() { return Math.max(this.children.length * ROW, this.clientHeight); }
	get scrollTop() { return Math.min(this._top, this.scrollHeight - this.clientHeight); }
	set scrollTop(v) {
		this._top = Math.max(0, Math.min(v, this.scrollHeight - this.clientHeight));
		for (const f of this.listeners.scroll || []) f();
	}
	// the reader scrolls
	scrollBy(dy) { this.scrollTop = this.scrollTop + dy; }
	rowText(i) { return this.children[i].children[3].textContent; }
}

function panel({ max = 50, height = 200 } = {}) {
	const view = { height };
	const doc = { createElement: (t) => new FakeEl(t, view) };
	const els = { list: new FakeEl("ol", view), jump: new FakeEl("button", view), note: new FakeEl("p", view) };
	view.note = els.note;
	return { log: new LiveLog(els, { max, doc }), ...els };
}

let nextId = 0;
const entries = (n, kind = "sample") => Array.from({ length: n }, () => {
	nextId++;
	return { id: nextId, host_utc: "2026-12-13T14:00:00.000Z", elapsed_ms: nextId * 1000, kind, text: `line ${nextId}` };
});
const page = (capture, list, skipped = 0) => ({ capture, entries: list, skipped });
const atBottom = (l) => l.scrollTop + l.clientHeight >= l.scrollHeight - 1;

test("log: follows the newest line at the bottom", () => {
	const { log, list, jump } = panel();
	log.clear();
	log.apply(page(1, entries(30)));
	assert.equal(list.children.length, 30);
	assert.ok(atBottom(list));
	assert.equal(jump.disabled, true);
	assert.equal(jump.textContent, "Following the latest");
	log.apply(page(1, entries(5)));
	assert.ok(atBottom(list));
	assert.equal(list.rowText(34), `line ${nextId}`);
	const row = list.children[0];
	assert.equal(row.children[0].dateTime, "2026-12-13T14:00:00.000Z");
	assert.match(row.children[1].textContent, /^\+\d\d:\d\d:\d\d$/);
	assert.equal(row.children[2].textContent, "Sample");
});

test("log: scrolling up keeps the place, also while old lines leave; Jump to latest follows again", () => {
	const { log, list, jump } = panel({ max: 40 });
	log.clear();
	log.apply(page(1, entries(40)));
	list.scrollBy(-200);
	assert.equal(log.following, false);
	const top = list.scrollTop;
	const firstSeen = Math.floor(top / ROW);
	const seenText = list.rowText(firstSeen);
	log.apply(page(1, entries(6)));	// 6 new, 6 old leave the top
	assert.equal(list.children.length, 40);
	assert.equal(list.rowText(Math.floor(list.scrollTop / ROW)), seenText, "the same line stays at the top of the view");
	assert.equal(log.following, false);
	assert.equal(jump.disabled, false);
	assert.equal(jump.textContent, "Jump to latest (6 new)");
	log.jump();
	assert.ok(atBottom(list));
	assert.equal(log.following, true);
	assert.equal(jump.textContent, "Following the latest");
	log.apply(page(1, entries(2)));
	assert.ok(atBottom(list));
	// scrolling back to the bottom by hand follows again too
	list.scrollBy(-100);
	assert.equal(log.following, false);
	list.scrollBy(1e6);
	assert.equal(log.following, true);
});

test("log: bounded, with the retention note, and still at the bottom when the note appears", () => {
	const { log, list, note, jump } = panel({ max: 500, height: 200 });
	log.clear();
	log.apply(page(1, entries(500), 100));
	assert.equal(list.children.length, 500);
	assert.equal(note.hidden, false);
	assert.match(note.textContent, /latest 500 lines\. The 100 earlier lines are still in the recording/);
	assert.ok(atBottom(list), "the newest line is in view after the note shrank the list");
	assert.equal(log.following, true);
	assert.equal(jump.disabled, true);
	log.apply(page(1, entries(10)));
	assert.equal(list.children.length, 500);
	assert.match(note.textContent, /110 earlier lines/);
	assert.equal(list.rowText(499), `line ${nextId}`);
});

test("log: no duplicates and no reordering from repeated, overlapping or late pages", () => {
	const { log, list } = panel();
	log.clear();
	const a = entries(3), b = entries(3);
	log.apply(page(1, a));
	log.apply(page(1, a));
	log.apply(page(1, [...a, ...b]));
	log.apply(page(1, [...b].reverse()));
	assert.deepEqual(list.children.map((r) => r.children[3].textContent), [...a, ...b].map((e) => e.text));
	assert.equal(log.cursor, b[2].id);
});

test("log: a new recording clears it; pages of the old capture are ignored; stop and reconnect keep it", () => {
	const { log, list } = panel();
	log.clear();	// capture 1
	log.apply(page(1, entries(4)));
	log.apply(page(1, entries(2, "status")));	// a disconnect and a reconnect
	log.apply(page(1, entries(1, "stop")));
	assert.equal(list.children.length, 7, "kept after stop");
	const late = entries(1);
	log.clear();	// capture 2 starts
	assert.equal(list.children.length, 0);
	log.apply(page(1, late));	// a page fetched before the new start
	assert.equal(list.children.length, 0);
	log.apply(page(2, entries(1, "start")));
	assert.equal(list.children.length, 1);
	assert.equal(list.children[0].dataset.kind, "start");
	// a capture the window did not clear for (another start) replaces what it shows
	log.apply(page(4, entries(1, "start")));
	assert.equal(list.children.length, 1);
});

test("log model: skipped lines count once", () => {
	const m = new LogModel(10);
	const e = entries(3);
	m.apply(page(0, e, 7));
	m.apply(page(0, e, 7));
	assert.equal(m.dropped, 7);
	assert.equal(clock(3723000), "01:02:03");
});
