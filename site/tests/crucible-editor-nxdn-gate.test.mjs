// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The ID Database tab's NXDN caller ID section (editor/nxdnpart.js) against the connected firmware (nxdn-iddb.md 5.4):
// a new nxdn.csv is taken only with a radio whose firmware reports Crucible v0.15.0 or later and NXDN_ID_LOOKUP; a
// preview chosen on one connection is never added on another or after the radio is gone; the codeplug's own
// directory can still be removed without a radio. Synthetic callsigns only. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";

// ---- just enough DOM for dom.js h() and the section
class El {
	constructor(tag) {
		this.tag = tag;
		this.children = [];
		this.attrs = {};
		this.listeners = {};
		this.textContent = "";
		this.hidden = false;
		this.disabled = false;
	}
	append(...cs) { this.children.push(...cs); }
	replaceChildren(...cs) { this.children = cs; }
	setAttribute(k, v) {
		this.attrs[k] = v;
		if (k === "disabled") this.disabled = true;
		if (k === "hidden") this.hidden = true;
	}
	addEventListener(ev, f) { this.listeners[ev] = f; }
	click() { this.listeners.click?.(); }
	get text() { return [this.textContent, ...this.children.map((c) => (typeof c === "string" ? c : c.text))].join(" "); }
}
globalThis.Node = El;
globalThis.document = { createElement: (t) => new El(t), body: { dataset: {} }, getElementById: () => null };

const { nxdnSection } = await import("../static/js/editor/nxdnpart.js");
const { decode, empty, encode } = await import("../static/js/codeplug/model.js");
const nxdn = await import("../static/js/codeplug/nxdnid.js");

const CSV = "RADIO_ID,CALLSIGN,FIRST_NAME,LAST_NAME,CITY,STATE,COUNTRY\r\n7,N0AAA,A,B,C,D,E\r\n300,K9ZZ,A,B,C,D,E\r\n";
const RADIO = { name: "Radio" };
const fwOf = (release, features = "FM,DMR,NXDN_ID_LOOKUP") => nxdn.firmware({ features, version: { release } });

// The section with an editor around it. conn: what api.nxdnFirmware reports ({...firmware, conn}) or null
function section() {
	const e = { conn: null, said: null, confirm: null, model: decode(encode(empty())) };
	const api = {
		t: (k, p) => (p ? `${k} ${JSON.stringify(p)}` : k),
		get model() { return e.model; },
		get radio() { return e.conn ? RADIO : null; },
		get room() { return e.conn ? 0xE00000 : null; },
		get nxdnFirmware() { return e.conn; },
		iddbSkipped: null,
		change(label, fn) { if (fn() !== false) e.changed = label; },
		markIddb(kind) { e.marked = kind; },
		say(text, kind) { e.said = { text, kind }; },
		confirmDialog(text, _label, go) { e.confirm = { text, go }; },
		// app.js runPlan: a reduction kept to answer (e.reduce.go), and the answer taken only when replan() makes the
		// same plan again on the same codeplug
		runPlan(p, { label, kind, commit, replan, after = () => {} }) {
			const go = (choice) => {
				const now = choice ? replan() : p;
				if (!now || now.base !== e.model.base || now.proj.kept.length !== p.proj.kept.length) {
					e.stale = true;
					return;
				}
				let r = null;
				api.change(label, () => {
					r = commit(e.model, now, choice);
				});
				api.markIddb(kind);
				after(r, choice);
			};
			if (p.proj.reduced) e.reduce = { proj: p.proj, go };
			else go(null);
		},
		measure: null,
		download(name, bytes, type) { e.downloaded = { name, text: new TextDecoder().decode(bytes), type }; },
	};
	const s = nxdnSection(api, { radio: () => null });
	const walk = (el, out = []) => {
		if (el && typeof el === "object") {
			out.push(el);
			for (const c of el.children) walk(c, out);
		}
		return out;
	};
	const all = () => walk(s.el);
	e.s = s;
	e.picker = () => all().find((x) => x.tag === "input");
	e.choose = () => all().find((x) => x.tag === "button" && x.text.includes("editor.nxdn.choose"));
	e.add = () => all().find((x) => x.tag === "button" && x.text.includes("editor.nxdn.add"));
	e.remove = () => all().find((x) => x.tag === "button" && x.text.includes("editor.nxdn.remove"));
	e.gate = () => all().find((x) => x.className === "notice nxdn-gate");
	e.text = () => s.el.text;
	e.plug = (release, features) => { e.conn = { ...fwOf(release, features), conn: {} }; s.update(); };
	e.unplug = () => { e.conn = null; s.update(); };
	// a file picked in the browser's chooser
	e.pick = async (text = CSV) => {
		const p = e.picker();
		p.files = [{ name: "nxdn.csv", size: text.length, text: async () => text }];
		await p.listeners.change();
	};
	s.update();
	return e;
}

test("without a radio the section says what to connect and offers no file to choose", () => {
	const e = section();
	assert.equal(e.choose().hidden, true);
	assert.equal(e.gate().hidden, false);
	assert.match(e.gate().textContent, /editor\.nxdn\.gate\.none.*v0\.15\.0/);
	assert.equal(e.add().hidden, true);
});

test("each kind of unverified firmware is named and keeps the file chooser hidden", () => {
	for (const [release, features, key] of [["v0.14.0", undefined, "old"], [undefined, undefined, "unknown"], ["v26.11", undefined, "unknown"],
		["v0.15.0", "FM,DMR,NXDN", "no_feature"]]) {
		const e = section();
		e.plug(release, features);
		assert.equal(e.choose().hidden, true, key);
		assert.match(e.gate().textContent, new RegExp(`editor\\.nxdn\\.gate\\.${key}`), key);
	}
});

test("a verified radio takes the file, and Add puts the directory in the codeplug", async () => {
	const e = section();
	e.plug("v0.15.0");
	assert.equal(e.choose().hidden, false);
	assert.equal(e.gate().hidden, true);
	await e.pick();
	assert.equal(e.add().hidden, false);
	assert.equal(e.add().disabled, false);
	e.add().click();
	assert.equal(e.said?.kind, "ok");
	assert.equal(e.marked, "nxdn");
	assert.deepEqual(nxdn.read(e.model.base.bytes).units, [{ id: 7, call: "N0AAA" }, { id: 300, call: "K9ZZ" }]);
});

test("a preview is never added after the radio is unplugged, swapped for older firmware or connected again", async () => {
	for (const [name, after] of [
		["unplugged", (e) => e.unplug()],
		["older firmware", (e) => e.plug("v0.14.0")],
		["connected again", (e) => e.plug("v0.15.0")],
	]) {
		const e = section();
		e.plug("v0.15.0");
		await e.pick();
		after(e);
		assert.equal(e.add().disabled, true, name);
		assert.match(e.text(), /editor\.nxdn\.stale/, name);
		e.add().click();
		assert.equal(nxdn.readHeaderAt(e.model.base.bytes), null, `${name}: nothing added`);
		assert.equal(e.marked, undefined, name);
	}
});

test("a replacement confirmed after the radio went away adds nothing", async () => {
	const e = section();
	e.plug("v0.15.0");
	await e.pick();
	e.add().click();
	const first = nxdn.read(e.model.base.bytes).units;
	await e.pick("RADIO_ID,CALLSIGN\r\n9,N9NEW\r\n");
	e.add().click();
	assert.ok(e.confirm, "asked to replace");
	e.unplug();
	e.said = null;
	e.confirm.go();
	assert.deepEqual(nxdn.read(e.model.base.bytes).units, first);
	assert.equal(e.said, null);
});

test("a file picked while the radio goes away is not taken", async () => {
	const e = section();
	e.plug("v0.15.0");
	const p = e.picker();
	p.files = [{ name: "nxdn.csv", size: CSV.length, text: async () => CSV }];
	e.conn = null;
	await p.listeners.change();
	assert.equal(e.add().hidden, true);
});

test("the codeplug's own directory can still be removed without a radio", () => {
	const e = section();
	nxdn.place(e.model.base, [{ id: 7, call: "N0AAA" }]);
	e.s.update();
	assert.ok(e.remove(), "Remove offered");
	e.remove().click();
	e.confirm.go();
	assert.equal(nxdn.readHeaderAt(e.model.base.bytes), null);
	assert.equal(e.marked, "nxdn");
});
