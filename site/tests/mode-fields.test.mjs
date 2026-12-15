// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Codeplug fields the firmware stores, in the Codeplug Editor and its CSV files: M17 (CAN, hear every CAN, destination,
// the source callsign record), NXDN (RX and TX RAN, the scrambler key), DMR Accept Invalid CRC, and an encrypted P25
// channel another editor wrote (bytes past our block kept, a warning).
import { test } from "node:test";
import assert from "node:assert/strict";

import { CodeplugImage } from "../static/js/codeplug/image.js";
import { decodeArea, getValue, setValue, putArea } from "../static/js/codeplug/kv.js";
import { decode, encode, empty, newChannel, validate, numberAll } from "../static/js/codeplug/model.js";
import { MODE_KEY, decodeTag, setKind, newSystem } from "../static/js/codeplug/channelmodes.js";
import { exportTable, importTable, parse } from "../static/js/codeplug/csv.js";
import * as m17 from "../static/js/codeplug/mode_m17.js";
import * as dstar from "../static/js/codeplug/mode_dstar.js";
import { decodeConv as p25Decode } from "../static/js/codeplug/mode_p25.js";
import { channelForm } from "../static/js/editor/views.js";
import { parseSpec } from "../static/js/editor/modefields.js";

const area = (img) => decodeArea(img.bytes).entries;
const t = (k, p) => (p ? `${k} ${JSON.stringify(p)}` : k);
const bytes = (s) => Uint8Array.from(s.match(/../g) ?? [], (x) => parseInt(x, 16));
const ascii = (s) => Uint8Array.from(s, (ch) => ch.charCodeAt(0));
const row = (text, name) => {
	const rows = parse(text);
	const r = rows.find((x) => x[rows[0].indexOf("Name")] === name);
	return Object.fromEntries(rows[0].map((h, i) => [h, r[i]]));
};

function chan(m, name, kind, params = null, hz = 438500000) {
	const c = newChannel({ name, rxHz: hz, txHz: hz });
	m.channels.push(c);
	if (kind) setKind(m, c, kind);
	if (params) c.params = { ...c.params, ...params };
	return c;
}

// --- M17 ---

test("M17 block: CAN, hear every CAN, destination; read as the radio reads it", () => {
	assert.deepEqual(m17.decodeChan(null), { can: 0, hearAny: false, dest: "" });
	assert.deepEqual(m17.decodeChan(Uint8Array.of(0x1C, ...ascii("W1AW-1   "))), { can: 12, hearAny: true, dest: "W1AW-1" });
	assert.deepEqual(m17.decodeChan(Uint8Array.of(0xE3, ...ascii("all      "))), { can: 3, hearAny: false, dest: "" }, "ALL, lower case: broadcast");
	assert.deepEqual(m17.decodeChan(Uint8Array.of(0, ...ascii("M17-M17 C"))).dest, "M17-M17 C", "space inside");
	assert.deepEqual(m17.decodeChan(Uint8Array.of(0, ...ascii("W1AW"), 0, 0x41)).dest, "W1AW", "up to the first NUL");
	assert.equal(m17.decodeChan(Uint8Array.of(0, ...ascii("W1AW#"))).dest, "", "a character outside the alphabet: broadcast");
	// the reserved bits and the bytes past the block stay
	const prev = Uint8Array.of(0xE0, ...ascii("OLD      "), 0xAB);
	const v = m17.encodeChan({ can: 5, hearAny: true, dest: "ref.c" }, prev);
	assert.deepEqual([...v], [0xF5, ...ascii("REF.C    "), 0xAB]);
});

test("M17 source callsign record: up to 9 of A-Z 0-9 - /, blank is no record", () => {
	assert.deepEqual(m17.decodeRadio(null), { callsign: "" });
	assert.deepEqual(m17.decodeRadio(ascii("w1aw/p")), { callsign: "W1AW/P" });
	assert.deepEqual(m17.decodeRadio(Uint8Array.of(...ascii("N0CALL"), 0, 0, 0)), { callsign: "N0CALL" });
	assert.deepEqual(m17.decodeRadio(ascii("W1 AW")), { callsign: "" }, "no space in a callsign");
	assert.deepEqual(m17.decodeRadio(ascii("W1.AW")), { callsign: "" });
	assert.equal(m17.encodeRadio({ callsign: "" }), null);
	assert.deepEqual([...m17.encodeRadio({ callsign: "kf8s" })], [...ascii("KF8S"), 0, 0, 0, 0, 0]);
	const problems = [];
	const pr = { err: (f, code) => problems.push([f, code]), warn: () => {} };
	m17.m17Kind.settings.validate({ callsign: "W1AW.X" }, pr);
	m17.m17Kind.settings.validate({ callsign: "TOOLONGCALL" }, pr);
	m17.m17Kind.settings.validate({ callsign: "W1AW-12" }, pr);
	assert.deepEqual(problems, [["callsign", "m17_callsign"], ["callsign", "m17_callsign"]]);
});

test("M17: a channel and the callsign record round-trip through the image", () => {
	const m = decode(CodeplugImage.blank());
	chan(m, "M17 Ref", 7, { can: 9, hearAny: true, dest: "M17-USA A" });
	chan(m, "M17 Any", 7);
	numberAll(m);
	m.modeSettings[7] = { callsign: "KF8S" };
	const img = encode(m);
	assert.deepEqual([...getValue(area(img), MODE_KEY.setting + 7)], [...ascii("KF8S"), 0, 0, 0, 0, 0]);
	const d = decode(img);
	assert.deepEqual(d.channels.map((c) => [c.name, c.kind, c.params]), [
		["M17 Ref", 7, { can: 9, hearAny: true, dest: "M17-USA A" }],
		["M17 Any", 7, { can: 0, hearAny: false, dest: "" }],
	]);
	assert.deepEqual(d.modeSettings[7], { callsign: "KF8S" });
	// unchanged, the same bytes
	assert.deepEqual(encode(d).bytes, img.bytes);
	// cleared, the record goes
	d.modeSettings[7] = { callsign: "" };
	assert.equal(getValue(area(encode(d)), MODE_KEY.setting + 7), null);
});

// --- NXDN ---

function nxdnModel() {
	const m = empty();
	const sys = newSystem(m, 4, "Scr");
	sys.trafficKeys = [{ id: 7, seed: 1234 }];
	m.systems.push(sys);
	chan(m, "Ops", 4, { rxRan: 9, txRan: 5 }, 451250000);
	const s = chan(m, "Secure", 4, { rxRan: 0, txRan: 1, txKeyId: 7 }, 451250000);
	s.system = sys;
	chan(m, "Same", 4, { rxRan: 12, txRan: 12 }, 451250000);
	numberAll(m);
	return m;
}

test("NXDN CSV columns: RX and TX RAN, the scrambler key and TX read back unchanged", () => {
	const m = nxdnModel();
	const text = exportTable(m, "channels");
	const cols = (n) => ["NXDN RX RAN", "NXDN TX RAN", "NXDN Scrambler Key ID", "NXDN Scrambler TX"].map((h) => row(text, n)[h]);
	assert.deepEqual(cols("Ops"), ["9", "5", "", "No"]);
	assert.deepEqual(cols("Secure"), ["0", "1", "7", "Yes"]);
	const view = (x) => x.channels.map((c) => [c.name, c.params]);
	const before = view(m);
	assert.deepEqual(importTable(m, text).problems, []);
	assert.deepEqual(view(m), before);
	// and through the image: byte 3 the scrambler, byte 4 the key ID
	const img = encode(m);
	const sec = decodeTag(getValue(area(img), MODE_KEY.tag + 1));
	assert.deepEqual([...sec.params], [0x04, 0, 0, 1, 7]);
	assert.deepEqual(view(decode(img)), before);
});

test("NXDN CSV: a blank TX RAN is the RX RAN's default, a changed RX RAN takes a default TX RAN along", () => {
	const m = empty();
	const r = importTable(m, "Name,Mode,RX Frequency,TX Frequency,RX RAN,TX RAN\n" +
		"A,NXDN,451.25,451.25,9,\nB,NXDN,451.25,451.25,0,\nC,NXDN,451.25,451.25,9,4\n");
	assert.deepEqual(r.problems, []);
	assert.deepEqual(m.channels.map((c) => [c.params.rxRan, c.params.txRan]), [[9, 9], [0, 1], [9, 4]]);
	// TX RAN before RX RAN in the file: the blank still follows the row's RX RAN
	const k = empty();
	importTable(k, "Name,Mode,RX Frequency,TX RAN,RX RAN\nA,NXDN,451.25,,22\n");
	assert.deepEqual([k.channels[0].params.rxRan, k.channels[0].params.txRan], [22, 22]);
	// a file without a TX RAN column: a TX RAN that was the default follows; a set one stays
	const n = nxdnModel();
	importTable(n, "Number,Name,RX Frequency,NXDN RX RAN\n1,Ops,451.25,20\n2,Secure,451.25,20\n3,Same,451.25,30\n", "channels");
	assert.deepEqual(n.channels.map((c) => [c.name, c.params.rxRan, c.params.txRan]), [["Ops", 20, 5], ["Secure", 20, 20], ["Same", 30, 30]],
		"Secure's TX RAN 1 was RX RAN 0's default");
});

test("NXDN CSV: Scrambler TX No sends in the clear, Yes needs a key ID; values out of range are problems", () => {
	const m = nxdnModel();
	const r = importTable(m, "Number,Name,RX Frequency,NXDN Scrambler TX,NXDN Scrambler Key ID,NXDN RX RAN\n" +
		"1,Ops,451.25,Yes,,64\n2,Secure,451.25,No,7,\n3,Same,451.25,yes,3,\n", "channels");
	assert.deepEqual(r.problems.map((p) => [p.row, p.column, p.code]), [[2, "NXDN RX RAN", "range"], [2, "NXDN Scrambler TX", "nxdn_no_key"]]);
	const p = (n) => m.channels.find((c) => c.name === n).params;
	assert.equal(p("Ops").txKeyId, undefined);
	assert.equal(p("Secure").txKeyId, undefined, "No wins over a key ID in the same row");
	assert.equal(p("Same").txKeyId, 3);
	// the key must be one of the channel's system: the editor says so
	assert.ok(validate(m).some((x) => x.code === "nxdn_missing_tx_key" && x.item === m.channels[2]));
	const bad = importTable(empty(), "Name,Mode,RX Frequency,TX Frequency,NXDN Scrambler Key ID\nA,FM,146.52,146.52,3\n");
	assert.deepEqual(bad.problems.map((x) => [x.code, x.params]), [["not_mode", { mode: "NXDN" }]]);
});

test("NXDN channel form: RX RAN, TX RAN and the transmit key are editable", () => {
	const m = nxdnModel();
	const form = channelForm(m, t, { features: "FM,DMR,NXDN" });
	const c = m.channels[1];
	for (const k of ["k4.rxRan", "k4.txRan", "k4.txKeyId", "k4.system"]) assert.ok(form.find((x) => x.key === k)?.show(c), k);
	const w = { ...c };
	form.find((x) => x.key === "k4.txKeyId").set(w, null);
	assert.equal("txKeyId" in w.params, false, "Clear drops the key");
	const tx = form.find((x) => x.key === "k4.txRan");
	w.params = { ...w.params, rxRan: 9 };
	tx.parse(w, "k4.txRan", "");
	assert.equal(w.params.txRan, 9, "blank TX RAN: the RX RAN");
});

// --- DMR Accept Invalid CRC ---

test("DMR Accept Invalid CRC: a CSV column and a channel form field, through the image", () => {
	const m = empty();
	const a = newChannel({ name: "Bad CRC", mode: "dmr", rxHz: 438500000, txHz: 438500000, acceptBadCrc: true });
	const b = newChannel({ name: "Good CRC", mode: "dmr", rxHz: 438500000, txHz: 438500000 });
	m.channels.push(a, b);
	numberAll(m);
	const text = exportTable(m, "channels");
	assert.deepEqual([row(text, "Bad CRC")["Accept Invalid CRC"], row(text, "Good CRC")["Accept Invalid CRC"]], ["Yes", "No"]);
	const blank = empty();
	assert.deepEqual(importTable(blank, text).problems, []);
	assert.deepEqual(blank.channels.map((c) => c.acceptBadCrc), [true, false]);
	assert.deepEqual(decode(encode(blank)).channels.map((c) => c.acceptBadCrc), [true, false]);
	const f = channelForm(m, t).find((x) => x.key === "acceptBadCrc");
	assert.ok(f.show(a));
	assert.equal(f.show(newChannel({ mode: "fm" })), false, "a DMR field");
});

// --- P25: another editor's encryption bits ---

test("P25: byte 5 bit 0 (encryption required) warns, never set by the editor, and bytes 5 on are kept", () => {
	assert.equal(p25Decode(bytes("0093820000")).encrypted, undefined);
	assert.equal(p25Decode(bytes("009382000001AB12")).encrypted, true);
	assert.equal(p25Decode(bytes("009382000002AB12")).encrypted, undefined, "DES alone is no flag of ours");
	const m = decode(CodeplugImage.blank());
	const c = chan(m, "Enc", 2);
	chan(m, "Clear", 2);
	numberAll(m);
	const img = encode(m);
	const key = MODE_KEY.tag + c.number - 1;
	const tag = getValue(area(img), key);
	const enc = Uint8Array.from([...tag, 0x03, 0x34, 0x12]);
	putArea(img.bytes, setValue(area(img), key, enc));
	const d = decode(img);
	const e = d.channels.find((x) => x.name === "Enc");
	assert.equal(e.params.encrypted, true);
	const p = validate(d);
	const w = p.filter((x) => x.code === "p25_encrypted");
	assert.deepEqual(w.map((x) => [x.level, x.item.name, x.field]), [["warning", "Enc", "mode"]]);
	// edited, the block's bytes past ours stay as found
	e.params = { ...e.params, rxNac: 0x34 };
	const out = getValue(area(encode(d)), key);
	assert.deepEqual([...out.subarray(-3)], [0x03, 0x34, 0x12]);
	assert.equal(p25Decode(decodeTag(out).params).rxNac, 0x34);
	// the form has no field for it
	assert.equal(channelForm(d, t).some((x) => String(x.key).includes("encrypted")), false);
});

test("P25 CSV preserves an existing encryption requirement and exports a fresh copy as receive-only", () => {
	const m = empty();
	const channel = chan(m, "Encrypted", 2, { squelch: 1, rxNac: 0x001, txNac: 0xABC });
	channel.txHz = 433500000;
	numberAll(m);
	const img = encode(m);
	const key = MODE_KEY.tag + channel.number - 1;
	const enc = Uint8Array.from([...getValue(area(img), key), 0x03, 0x34, 0x12, 0xA5]);
	putArea(img.bytes, setValue(area(img), key, enc));
	const native = decode(img);
	const [original] = native.channels;
	assert.equal(original.tagTx, true);
	assert.equal(original.params.encrypted, true);

	const csv = exportTable(native, "channels");
	const record = row(csv, "Encrypted");
	assert.equal(record["RX Only"], "Yes");
	assert.equal(record["TX Frequency (MHz)"], "433.500");
	assert.ok(Object.keys(record).every((h) => !/encrypt|key id/i.test(h) || h === "NXDN Scrambler Key ID"));
	const fresh = empty();
	assert.deepEqual(importTable(fresh, csv).problems, []);
	const [copied] = decode(encode(fresh)).channels;
	assert.equal(copied.tagTx, false);
	assert.equal(copied.params.encrypted, undefined);
	assert.equal(copied.txHz, original.txHz);

	const edit = "Name,TX NAC,RX Only,RX NAC,TX\nEncrypted,000,No,F7E,433.6\n";
	assert.deepEqual(importTable(native, edit, "channels").problems, []);
	const edited = encode(native);
	assert.deepEqual([...decodeTag(getValue(area(edited), key)).params.subarray(5)], [0x03, 0x34, 0x12, 0xA5]);
	const [reopened] = decode(edited).channels;
	assert.deepEqual([reopened.tagTx, reopened.txHz, reopened.params], [true, 433600000,
		{ squelch: 1, rxNac: 0xF7E, txNac: 0x000, encrypted: true }]);
	// A mode edit alone must also preserve the restriction, even if the new mode has no encryption flag.
	const converted = decode(img);
	assert.deepEqual(importTable(converted, "Name,Mode\nEncrypted,FM\n", "channels").problems, []);
	assert.deepEqual([converted.channels[0].kind, converted.channels[0].rxOnly], [0, true]);
});

// --- D-STAR: the radio-wide record (dstar.md 8.2), the UR pick list, the CSV columns ---

test("D-STAR record: MY, suffix, message and the D-PRS flag, read and written as the radio does", () => {
	const blank = { my: "", suffix: "", message: "", dprs: false };
	assert.deepEqual(dstar.decodeRadio(null), blank);
	assert.equal(dstar.encodeRadio(blank), null, "nothing set: no record");
	const v = dstar.encodeRadio({ my: "w1aw/p", suffix: "id52", message: "Hello from Crucible", dprs: true });
	assert.equal(v.length, 33);
	assert.equal(String.fromCharCode(...v.subarray(0, 32)), "W1AW/P  ID52Hello from Crucible ");
	assert.equal(v[32], 0x01);
	assert.deepEqual(dstar.decodeRadio(v), { my: "W1AW/P", suffix: "ID52", message: "Hello from Crucible", dprs: true });
	// D-PRS alone writes the record; the other flag bits stay as read
	const prev = Uint8Array.from({ length: 34 }, () => 0x20);
	prev[32] = 0x06;
	prev[33] = 0xAA;
	const d = dstar.encodeRadio({ ...blank, dprs: true }, prev);
	assert.deepEqual([d[32], d[33]], [0x07, 0xAA]);
	assert.equal(dstar.encodeRadio({ ...blank, dprs: false }, prev)[32], 0x06, "another flag read: the record stays");
	prev[32] = 0x01;
	assert.equal(dstar.encodeRadio({ ...blank, dprs: false }, prev), null, "cleared: no record");
	// the source fork's form: 20 bytes or fewer, the message alone
	assert.deepEqual(dstar.decodeRadio(ascii("CQ from the fork")), { ...blank, message: "CQ from the fork" });
	// a record without byte 32: D-PRS off; NUL ends a field; lower case reads upper
	assert.deepEqual(dstar.decodeRadio(Uint8Array.of(...ascii("n0abc"), 0, 0x41, 0x41, ...ascii("a   "), ...ascii("hi"), 0, ...ascii("AAAAAAAA"))),
		{ my: "N0ABC", suffix: "A", message: "hi", dprs: false });
	// a field the radio can't send reads blank
	assert.deepEqual(dstar.decodeRadio(ascii("W1 AW   ID52Hi                  \x01")).my, "");
});

test("D-STAR record: problems for what the radio refuses; the record round-trips through the image", () => {
	const problems = [];
	const pr = { err: (f, code) => problems.push([f, code]), warn: () => {} };
	const st = dstar.dstarKind.settings;
	st.validate({ my: "W1AW/P", suffix: "ID 5", message: "ok", dprs: false }, pr);
	st.validate({ my: "W1 AW", suffix: "TOOLONG", message: "naïve", dprs: false }, pr);
	st.validate({ my: "W1AW-12", suffix: "", message: "x".repeat(21), dprs: false }, pr);
	assert.deepEqual(problems, [["my", "dstar_my"], ["suffix", "dstar_suffix"], ["message", "dstar_message"],
		["my", "dstar_my"], ["message", "dstar_message"]]);
	const m = decode(CodeplugImage.blank());
	chan(m, "DV simplex", 9);
	numberAll(m);
	m.modeSettings[9] = { my: "KF8S", suffix: "", message: "Crucible D-STAR", dprs: true };
	const img = encode(m);
	assert.equal(getValue(area(img), MODE_KEY.setting + 9).length, 33);
	const d = decode(img);
	assert.deepEqual(d.modeSettings[9], { my: "KF8S", suffix: "", message: "Crucible D-STAR", dprs: true });
	assert.deepEqual(encode(d).bytes, img.bytes, "unchanged, the same bytes");
	d.modeSettings[9] = { my: "", suffix: "", message: "", dprs: false };
	assert.equal(getValue(area(encode(d)), MODE_KEY.setting + 9), null, "cleared, the record goes");
});

test("D-STAR channel form: UR has a pick list (CQCQCQ, E, I, U) and takes a typed link; RPT fields read upper case", () => {
	const m = empty();
	const c = chan(m, "DV node", 9);
	const form = channelForm(m, t, { features: "FM,DMR,DSTAR" });
	const ur = form.find((x) => x.key === "k9.ur");
	assert.ok(ur.show(c) && ur.combo);
	const spec = ur.combo();
	assert.deepEqual(spec.values, ["E", "I", "U"]);
	assert.deepEqual(spec.values.map(spec.label), ["editor.dstar.ur_e", "editor.dstar.ur_i", "editor.dstar.ur_u"]);
	assert.equal(spec.none, "editor.dstar.ur_cq");
	assert.deepEqual(["cqcqcq", "e", "ref001cl", "  u ", "CQ&", "TOOLONGUR"].map(spec.accept), ["", "E", "REF001CL", "U", null, null]);
	const w = { ...c, params: { ...c.params } };
	assert.equal(ur.parse(w, "k9.ur", "ref001cl"), undefined);
	assert.equal(w.params.ur, "REF001CL");
	assert.ok(ur.parse(w, "k9.ur", "CQ&"), "a character the radio can't send is an error");
	form.find((x) => x.key === "k9.rpt1").parse(w, "k9.rpt1", "n0abc b");
	assert.equal(w.params.rpt1, "N0ABC B");
	assert.equal(form.some((x) => x.key === "k9.ur" && x.show(newChannel({ mode: "fm" }))), false, "only on D-STAR channels");
});

test("D-STAR channels in a file: UR, RPT1, RPT2 columns, the source fork's names, problems naming row and column", () => {
	const m = empty();
	const c = chan(m, "Node", 9, { ur: "E", rpt1: "N0ABC B", rpt2: "N0ABC G" });
	chan(m, "FM", 0, null, 146520000);
	numberAll(m);
	const text = exportTable(m, "channels");
	const r = row(text, "Node");
	assert.deepEqual([r.Mode, r["D-STAR UR"], r["D-STAR RPT1"], r["D-STAR RPT2"]], ["D-STAR", "E", "N0ABC B", "N0ABC G"]);
	assert.equal(row(text, "FM")["D-STAR UR"], "", "other channels leave the D-STAR columns blank");
	const back = empty();
	assert.deepEqual(importTable(back, text).problems, []);
	assert.deepEqual(back.channels.filter((x) => x.kind === 9).map((x) => x.params), [c.params]);
	const f = empty();
	const res = importTable(f, "Name,Mode,RX Frequency,TX Frequency,D-STAR URCALL,RPT1,RPT2\n" +
		"A,D-STAR,145.67,145.67,CQCQCQ,,\nB,D-STAR,145.67,145.67,CQ&,N0ABC,N0ABC G\nC,FM,146.52,146.52,E,,\n");
	assert.deepEqual(res.problems.map((p) => [p.row, p.column, p.code]), [
		[3, "D-STAR UR", "dstar_ur"], [3, "D-STAR RPT1", "dstar_rpt"], [4, "D-STAR UR", "not_dstar"],
	]);
	assert.deepEqual(f.channels.map((x) => [x.name, x.kind || 0, x.params ?? null]), [
		["A", 9, { ur: "", rpt1: "", rpt2: "" }], ["B", 9, { ur: "", rpt1: "", rpt2: "N0ABC G" }], ["C", 0, null],
	]);
});
