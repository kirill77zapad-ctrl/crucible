// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// What the Write to Radio dialog shows (editor/writedialog.js): each box's line as it is ticked, which boxes can be
// ticked, when Write can be pressed, and what the message after it names. Run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";

// ---- just enough DOM for dom.js h() and the form
class El {
	constructor(tag) {
		this.tag = tag;
		this.children = [];
		this.attrs = {};
		this.listeners = {};
		this.classes = new Set();
		this.classList = { toggle: (c, on) => { if (on) this.classes.add(c); else this.classes.delete(c); } };
		this.textContent = "";
	}
	focus() { El.focused = this; }
	removeAttribute(k) { delete this.attrs[k]; }
	append(...cs) { this.children.push(...cs); }
	setAttribute(k, v) {
		this.attrs[k] = v;
		if (k === "checked") this.checked = true;
		if (k === "disabled") this.disabled = true;
		if (k === "id") this.id = v;
		if (k === "value") this.value = v;
	}
	addEventListener(ev, f) { this.listeners[ev] = f; }
}
globalThis.Node = El;
globalThis.document = { createElement: (t) => new El(t), body: { dataset: {} }, getElementById: () => null };

const { kindRow } = await import("../static/js/codeplug/modes.js");
const { writeForm, partNames } = await import("../static/js/editor/writedialog.js");
const DIFF = { differs: true }, SAME = { differs: false };
const IDS = { radio: { radioName: "BRAVO", dmrId: 2 }, file: { radioName: "ALPHA", dmrId: 1 } };
const ysf = kindRow(103);
const BRAVO = { general: { radioName: "BRAVO", dmrId: 2, bootLine1: "Bravo", bootLine2: "Bob's radio" }, modes: { 103: { callsign: "BRAVO" } } };
const DB = { state: "unknown", offered: true };

function form(o = {}) {
	const f = { radio: "Radio", parts: { other: DIFF, identity: DIFF, radio: DIFF, keys: DIFF }, db: DB, header: { count: 2 }, general: IDS,
		channels: { radio: 5, file: 1 }, keyLines: new El("div"), person: { kinds: [ysf], start: BRAVO }, ownIds: [], ticked: { other: true }, choose: () => ({ want: {}, seconds: 2 }), ...o };
	const w = writeForm(f), go = new El("button");
	const d = new El("dialog");
	d.querySelector = () => go;
	w.bind(d);
	const row = (p) => w.rows.find((r) => r.part === p);
	return { ...w, f, d, go, box: (p) => row(p).box, line: (p) => row(p).line, set(p, on) {
		row(p).box.checked = on;
		row(p).box.listeners.change();
	} };
}

test("a box's line says what it does, ticked or not", () => {
	const x = form({ keyLines: null });
	const want = { other: ["other_help", "keeps"], radio: ["radio_sent", "keeps_settings"], keys: ["keys_sent", "keeps_keys"], iddb: ["iddb_sent", "iddb_keep"] };
	for (const [p, texts] of Object.entries(want)) {
		for (const on of [true, false]) {
			x.set(p, on);
			assert.equal(x.f.ticked[p], on);
			assert.ok(x.line(p).textContent.includes(`editor.write.${texts[on ? 0 : 1]}`), `${p} ${on}: ${x.line(p).textContent}`);
		}
	}
});

test("the keys' list stands in for the keys' line while ticked", () => {
	const x = form();
	for (const on of [true, false]) {
		x.set("keys", on);
		assert.equal(x.f.keyLines.hidden, !on);
		assert.equal(x.line("keys").textContent, on ? "" : "editor.write.keeps_keys");
	}
});

const pick = (x, k) => x.who.boxes[k].listeners.change();
const field = (x, key) => x.who.form.fields.find((f) => f.key === key);
const type = (x, key, v) => {
	field(x, key).input.value = v;
	field(x, key).input.listeners.input();
};

test("a DMR ID the radio loses, or lacks, is a warning", () => {
	for (const [radio, file, on, key] of [[2, 0, true, "id_lost"], [0, 1, false, "no_id"]]) {
		const x = form({ general: { radio: { radioName: "B", dmrId: radio }, file: { radioName: "A", dmrId: file } }, ticked: { identity: on } });
		assert.equal(x.who.line.textContent, `editor.write.${key}`);
		assert.ok(x.who.line.classes.has("ed-write-warn"));
	}
});

test("whose radio it is: the radio's, the codeplug's or one typed for this write", () => {
	const x = form({ ticked: {} });
	pick(x, "file");
	assert.deepEqual([x.f.ticked.identity, x.f.ticked.person], [true, null]);
	pick(x, "person");
	assert.equal(x.f.ticked.identity, false);
	assert.deepEqual(x.f.ticked.person, BRAVO, "starts as the radio's own");
	pick(x, "keep");
	assert.deepEqual([x.f.ticked.identity, x.f.ticked.person], [false, null]);
});

test("the same identity is one line, and can still be another person's", () => {
	const x = form({ parts: { other: DIFF, identity: SAME, radio: DIFF, keys: DIFF }, ticked: { identity: true } });
	assert.equal(x.f.ticked.identity, false);
	assert.deepEqual(Object.keys(x.who.boxes), ["keep", "person"]);
});

test("what was the same as the radio's old name follows the new one, until it is edited", () => {
	const x = form({ ticked: {} });
	pick(x, "person");
	type(x, "radioName", "k3cha");
	assert.equal(x.f.ticked.person.modes[103].callsign, "K3CHA");
	assert.equal(x.f.ticked.person.general.bootLine1, "k3cha");
	assert.equal(x.f.ticked.person.general.bootLine2, "Bob's radio");
	// what is left of the old owner's is named, the ID too
	assert.match(x.who.form.notes.textContent, /person_same_id/);
	type(x, "dmrId", "9990003");
	assert.doesNotMatch(x.who.form.notes.textContent, /person_same_id/);
	assert.match(x.who.form.notes.textContent, /person_left/);
	assert.equal(x.who.form.more.open, true);
	type(x, "bootLine2", "Hi");
	assert.doesNotMatch(x.who.form.notes.textContent, /person_left/);
	type(x, "callsign", "W1AW");
	type(x, "radioName", "N0CALL");
	assert.equal(x.f.ticked.person.modes[103].callsign, "W1AW");
	assert.deepEqual(BRAVO.modes[103], { callsign: "BRAVO" }, "the radio's own isn't changed");
});

test("a field typed wrong is shown when Write is pressed, and a blank one is a warning", () => {
	const x = form({ ticked: {} });
	pick(x, "person");
	for (const [key, v] of [["dmrId", "abc"], ["dmrId", "99999999"], ["dmrId", "-1"], ["radioName", "TOOLONGNAME"], ["callsign", "A B"]]) {
		const old = field(x, key).input.value;
		type(x, key, v);
		assert.equal(x.check(), false, `${key} ${v}`);
		assert.equal(El.focused, field(x, key).input);
		assert.ok(field(x, key).err.textContent);
		assert.equal(field(x, key).input.attrs["aria-invalid"], "true");
		type(x, key, old);
		assert.equal(x.check(), true);
		assert.ok(!field(x, key).err.textContent);
	}
	type(x, "dmrId", "");
	type(x, "radioName", "");
	assert.match(x.who.form.notes.textContent, /person_no_id.*person_no_name/);
	assert.equal(x.f.ticked.person.general.dmrId, 0);
	// bad fields of a choice not taken are in no one's way
	type(x, "dmrId", "abc");
	pick(x, "keep");
	assert.equal(x.check(), true);
});

test("channels with an ID of their own are named when the radio isn't the codeplug's", () => {
	const x = form({ ownIds: ["One", "Two", "Three", "Four"], ticked: { other: true } });
	assert.match(x.who.line.textContent, /own_ids/);
	pick(x, "file");
	assert.equal(x.who.line.textContent, "");
	pick(x, "person");
	assert.match(x.who.line.textContent, /own_ids/);
	x.set("other", false);
	assert.equal(x.who.line.textContent, "");
	// the channels are on the radio already
	const y = form({ ownIds: ["One"], parts: { other: SAME, identity: DIFF, radio: SAME, keys: SAME }, ticked: {} });
	assert.match(y.who.line.textContent, /own_ids/);
});

test("the form shown again still follows the name, and takes a mode the first radio didn't have", () => {
	const x = form({ ticked: { person: { general: { ...BRAVO.general, radioName: "K3CHA", bootLine1: "K3CHA" }, modes: {} } } });
	type(x, "radioName", "W1AW");
	assert.deepEqual([x.f.ticked.person.general.bootLine1, x.f.ticked.person.modes[103].callsign], ["W1AW", "W1AW"]);
	const y = form({ ticked: { person: { general: { ...BRAVO.general, radioName: "K3CHA" }, modes: { 103: { callsign: "K3CHA" } } } } });
	type(y, "radioName", "W1AW");
	assert.equal(y.f.ticked.person.modes[103].callsign, "W1AW");
});

test("a codeplug with no channels over a radio with some is a warning", () => {
	const x = form({ channels: { radio: 5, file: 0 } });
	assert.equal(x.line("other").textContent, "editor.write.other_erase");
	assert.ok(x.line("other").classes.has("ed-write-warn"));
});

test("a part the radio has already can't be ticked", () => {
	const x = form({ parts: { other: SAME, identity: SAME, radio: DIFF, keys: SAME }, db: { state: "same", offered: false }, ticked: { other: true, iddb: true } });
	for (const p of ["other", "keys", "iddb"]) {
		assert.ok(x.box(p).disabled, p);
		assert.ok(!x.f.ticked[p], p);
		assert.equal(x.line(p).textContent, "editor.write.same");
	}
	assert.ok(!x.box("radio").disabled);
});

test("Write waits for something to write that fits, and goes on when the database doesn't", () => {
	for (const [choice, off, label] of [[{ nothing: true }, true, "editor.write"], [{ want: null }, true, "editor.write"],
		[{ want: {}, tooBig: true }, false, "editor.write.continue"], [{ want: {}, seconds: 2 }, false, "editor.write"]]) {
		const x = form({ choose: () => choice });
		assert.deepEqual([!!x.go.disabled, x.go.textContent], [off, label]);
	}
});

test("the dialog says what it is about to do to a screen reader, and the keys' box what it changes", () => {
	const x = form();
	assert.equal(x.d.attrs["aria-describedby"], x.body[0].id);
	assert.match(x.box("keys").attrs["aria-describedby"], /ed-write-keys-d ed-write-keys-l/);
});

test("the message names what was written and what wasn't, not what was the same", () => {
	const names = partNames({ parts: { other: DIFF, identity: DIFF, radio: DIFF, keys: SAME }, db: DB, ticked: { other: true, person: BRAVO } });
	assert.deepEqual(names, { sent: ["editor.write.name.other", "editor.write.name.identity"], kept: ["editor.write.name.radio", "editor.write.name.iddb"] });
});
