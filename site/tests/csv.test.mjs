// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// The codeplug editor's CSV tables (static/js/codeplug/csv.js): parsing, export and import round trips on cpsSim's
// populated codeplug, matching rows to existing records, references by name, partial files and problems.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";

import { CodeplugImage, CODEPLUG_SPAN } from "../static/js/codeplug/image.js";
import { decode, encode, empty, newChannel, newContact } from "../static/js/codeplug/model.js";
import { channelAddr } from "../static/js/codeplug/records.js";
import { parse, stringify, detect, exportTable, importTable, exportAll, importAll, ORDER } from "../static/js/codeplug/csv.js";
import { setKind, newSystem } from "../static/js/codeplug/channelmodes.js";
import { extensions } from "../static/js/editor/extensions.js";
import "../static/js/editor/csvpart.js";
import { openFile } from "../static/js/editor/files.js";
import { zip } from "../static/js/flasher/zip.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const sim = () => decode(CodeplugImage.from(new Uint8Array(readFileSync(join(DIR, "codeplug_sim.bin"))).slice(0, CODEPLUG_SPAN)));

test("parse: quotes, doubled quotes, newlines in a field, CRLF, BOM, blank lines", () => {
	const rows = parse('﻿a,"b,c","say ""hi"""\r\n\r\n1,"two\nlines",\n');
	assert.deepEqual(rows, [["a", "b,c", 'say "hi"'], ["1", "two\nlines", ""]]);
});

test("parse: semicolon and tab files", () => {
	assert.deepEqual(parse("Name;RX\nA;438,25\n"), [["Name", "RX"], ["A", "438,25"]]);
	assert.deepEqual(parse("Name\tRX\nA\t438.25"), [["Name", "RX"], ["A", "438.25"]]);
});

test("stringify quotes what needs it and parses back", () => {
	const rows = [["a", "b,c", 'q"', " lead", "x\ny", ""]];
	assert.equal(stringify(rows), 'a,"b,c","q""",\" lead\","x\ny",\r\n');
	assert.deepEqual(parse(stringify(rows)), rows);
});

test("every table: export, import into the same codeplug, nothing changes", () => {
	const m = sim();
	const before = encode(m).bytes;
	for (const table of ORDER) {
		const text = exportTable(m, table);
		assert.equal(detect(text), table, table);
		const r = importTable(m, text);
		assert.deepEqual(r.problems, [], table);
		assert.equal(r.removed, 0, table);
		assert.equal(r.added, 0, table);
	}
	assert.deepEqual(encode(m).bytes, before);
});

test("all tables into a blank codeplug give the same records", () => {
	const m = sim();
	const files = exportAll(m).map((f) => ({ name: f.name, text: f.data }));
	const n = empty();
	const { results, skipped } = importAll(n, files);
	assert.deepEqual(skipped, []);
	for (const r of results) assert.deepEqual(r.problems, [], r.name);
	const strip = (x) => JSON.parse(JSON.stringify(x, (k, v) => (k === "base" || k === "slot" || k === "iddb" ? undefined : v)));
	// references compare by what they point at
	const view = (mm) => ({
		channels: mm.channels.map((c) => ({ ...c, contact: c.contact?.name ?? null, rxList: c.rxList?.name ?? null, aprs: c.aprs?.name ?? null })),
		zones: mm.zones.map((z) => ({ name: z.name, channels: z.channels.map((c) => c.number) })),
		contacts: mm.contacts, rxLists: mm.rxLists.map((l) => ({ ...l, contacts: l.contacts.map((c) => c.number) })),
		dtmfContacts: mm.dtmfContacts, aprs: mm.aprs,
	});
	assert.deepEqual(strip(view(n)), strip(view(m)));
	// and the blank codeplug's image decodes to the same again
	assert.deepEqual(strip(view(decode(encode(n)))), strip(view(m)));
});

test("CSV: the Squelch column carries always open (22); a CSV without the column leaves each channel's squelch", () => {
	const m = empty();
	let r = importTable(m, "Name,RX Frequency,TX Frequency,Squelch\nMonitor,146.52,146.52,22\nQuiet,146.55,146.55,8\n", "channels");
	assert.deepEqual(r.problems, []);
	assert.equal(m.channels[0].squelch, 22);
	const [head, row] = parse(exportTable(m, "channels"));
	assert.equal(row[head.indexOf("Squelch")], "22");
	r = importTable(m, "Name,RX Frequency,TX Frequency\nMonitor,146.52,146.52\nQuiet,146.55,146.55\nNew,146.58,146.58\n", "channels");
	assert.deepEqual(r.problems, []);
	assert.deepEqual(m.channels.map((c) => [c.name, c.squelch]), [["Monitor", 22], ["Quiet", 8], ["New", 0]]);
	r = importTable(m, "Name,RX Frequency,Squelch\nMonitor,146.52,23\n", "channels");
	assert.equal(r.problems.length, 1);
	assert.equal(m.channels[0].squelch, 22);
});

test("rows match records by number, then name; a renamed contact keeps its channels", () => {
	const m = empty();
	const tg = newContact({ number: 1, name: "TG 91", id: 91 });
	const local = newContact({ number: 2, name: "Local", id: 9 });
	m.contacts.push(tg, local);
	const ch = newChannel({ number: 1, name: "Hotspot", mode: "dmr", contact: tg });
	m.channels.push(ch);
	const r = importTable(m, "Number,Name,ID,Call Type\n1,Worldwide,91,Group\n,Local,9,Group\n,Parrot,9990,Private\n");
	assert.deepEqual([r.added, r.updated, r.removed], [1, 2, 0]);
	assert.equal(m.contacts[0], tg);
	assert.equal(tg.name, "Worldwide");
	assert.equal(ch.contact, tg);
	assert.equal(m.contacts[1], local);
	assert.equal(m.contacts[2].number, 3);
	assert.equal(m.contacts[2].type, "private");
});

test("records missing from the file are removed and their references cleared", () => {
	const m = empty();
	const a = newContact({ number: 1, name: "A", id: 1 }), b = newContact({ number: 2, name: "B", id: 2 });
	m.contacts.push(a, b);
	m.rxLists.push({ number: 1, name: "L", contacts: [a, b] });
	const ch = newChannel({ number: 1, name: "C", mode: "dmr", contact: b });
	m.channels.push(ch);
	const r = importTable(m, "Name,ID\nA,1\n");
	assert.equal(r.removed, 1);
	assert.equal(ch.contact, null);
	assert.deepEqual(m.rxLists[0].contacts, [a]);
});

test("a bad value in an existing record keeps the old one", () => {
	const m = empty();
	const ch = newChannel({ number: 1, name: "Rpt", rxHz: 444000000 });
	m.channels.push(ch);
	const r = importTable(m, "Number,Name,RX Frequency\n1,Rpt,abc\n");
	assert.equal(m.channels[0], ch);
	assert.equal(ch.rxHz, 444000000);
	assert.deepEqual(r.problems.map((p) => [p.code, !!p.skipped]), [["bad_freq", false]]);
});

test("a partial file changes only its columns", () => {
	const m = empty();
	const ch = newChannel({ number: 1, name: "Rpt", rxHz: 444000000, txHz: 449000000, rxTone: "100.0", power: 9 });
	m.channels.push(ch);
	importTable(m, "Name,RX Frequency\nRpt,444.1\n", "channels");
	assert.equal(ch.rxHz, 444100000);
	assert.equal(ch.txHz, 449000000);
	assert.equal(ch.rxTone, "100.0");
	assert.equal(ch.power, 9);
	const badTx = importTable(m, "Name,RX,TX\nRpt,444.2,garbage\n");
	assert.deepEqual(badTx.problems.map((p) => [p.code, p.txRxOnly]), [["bad_freq", undefined]]);
	assert.deepEqual([ch.rxHz, ch.txHz, ch.rxOnly], [444200000, 449000000, false]);
});

test("new CSV channels need a usable explicit TX frequency to transmit, including through ZIP and binary saves", async () => {
	const view = (m) => m.channels.map((c) => [c.name, c.rxHz, c.txHz, c.kind ? !c.tagTx : c.rxOnly]);
	const single = empty();
	const result = importTable(single, "Name,Mode,RX,RX Only\nMissing,FM,145.5,No\n");
	assert.deepEqual(result.problems.map(({ row, column, code }) => [row, column, code]), [[2, "TX Frequency (MHz)", "tx_rx_only"]]);
	assert.deepEqual(view(single), [["Missing", 145500000, 145500000, true]]);

	const text = "Name,Mode,RX,TX Freq,RX Only\nBlank,DMR,438.1,,No\nBad,YSF,145.6,garbage,No\n" +
		"Short,FM,146.4\nSplit,DMR,438.5,433.5,No\nSimplex,YSF,145.7,145.7,No\nListen,YSF,145.8,145.8,Yes\n";
	const file = await openFile("tables.zip", await zip([{ name: "channels.csv", data: text }]));
	assert.equal(file.kind, "csv-set");
	const model = empty();
	const { results: [channels] } = importAll(model, file.files);
	assert.deepEqual(channels.problems.map(({ row, column, code, txRxOnly }) => [row, column, code, txRxOnly]),
		[2, 3, 4].map((row) => [row, "TX Frequency (MHz)", "bad_freq", true]));
	const expected = [
		["Blank", 438100000, 438100000, true], ["Bad", 145600000, 145600000, true], ["Short", 146400000, 146400000, true],
		["Split", 438500000, 433500000, false], ["Simplex", 145700000, 145700000, false], ["Listen", 145800000, 145800000, true],
	];
	assert.deepEqual(view(model), expected);
	const copied = empty();
	assert.deepEqual(importTable(copied, exportTable(model, "channels")).problems, []);
	assert.deepEqual(view(copied), expected);
	assert.deepEqual(view(decode(encode(copied))), expected);
});

test("a second channel table in one import cannot enable TX on a new row without supplying a frequency", () => {
	const m = empty();
	const first = { name: "channels.csv", text: "Name,Mode,RX\nLocal,YSF,145.6\n" };
	const second = { name: "other.csv", text: "Name,Mode,RX,RX Only\nLocal,YSF,145.7,No\n" };
	importAll(m, [first, second]);
	assert.deepEqual(m.channels.map((c) => [c.rxHz, c.txHz, c.tagTx]), [[145700000, 145700000, false]]);
	second.text = "Name,Mode,RX,TX,RX Only\nLocal,YSF,145.7,145.1,No\n";
	const withTx = empty();
	importAll(withTx, [first, second]);
	assert.deepEqual(withTx.channels.map((c) => [c.rxHz, c.txHz, c.tagTx]), [[145700000, 145100000, true]]);
});

test("the CSV import report shows the invalid frequency and receive-only result on one row", async () => {
	const td = [];
	const api = {
		model: empty(), t: (key) => key, say: () => {}, dialog: () => {},
		change: (_label, update) => update(),
		h: (tag, _attrs, ...children) => { if (tag === "td") td.push(children.join("")); },
	};
	await extensions.openText({ kind: "csv", text: "Name,RX,TX\nCalling,145.5,garbage\n" }, "channels.csv", api);
	assert.deepEqual(td, ["2", "TX Frequency (MHz)", "editor.csv.err.bad_freq editor.csv.err.tx_rx_only"]);
});

test("a new channel without a TX frequency in the file transmits where it listens, or not at all", () => {
	// no TX column: the row's frequency, never the blank channel's default. Crucible fails closed (the test above, "new
	// CSV channels need a usable explicit TX frequency"): without a TX frequency the new channel is receive only
	let m = empty();
	let r = importTable(m, "Name,RX Frequency\nCalling,145.500\n");
	assert.equal(r.added, 1);
	assert.equal(m.channels[0].rxHz, 145500000);
	assert.equal(m.channels[0].txHz, 145500000);
	assert.equal(m.channels[0].rxOnly, true);
	// a TX cell that is empty or can't be read: listed, and the channel is receive only
	for (const cell of ["", "abc"]) {
		m = empty();
		r = importTable(m, `Name,RX Frequency,TX Frequency,RX Only\nCalling,145.500,${cell},No\n`);
		assert.deepEqual(r.problems.map((p) => [p.code, !!p.skipped]), [["bad_freq", false]]);
		assert.equal(m.channels[0].txHz, 145500000);
		assert.equal(m.channels[0].rxOnly, true);
	}
	// an existing channel keeps its TX frequency either way
	m = empty();
	const ch = newChannel({ number: 1, name: "Rpt", rxHz: 444000000, txHz: 449000000 });
	m.channels.push(ch);
	importTable(m, "Name,RX Frequency,TX Frequency\nRpt,444.1,\n");
	assert.equal(ch.txHz, 449000000);
	assert.equal(ch.rxOnly, false);
});

test("references by name, '#n' for duplicate names, and problems for unknown ones", () => {
	const m = empty();
	const c1 = newChannel({ number: 1, name: "Same" }), c2 = newChannel({ number: 2, name: "Same" }), c3 = newChannel({ number: 3, name: "Other" });
	m.channels.push(c1, c2, c3);
	m.zones.push({ name: "Z", channels: [c2, c3], slot: 0 });
	const text = exportTable(m, "zones");
	assert.match(text, /"?#2\|Other"?/);
	const r = importTable(m, 'Name,Channels\nZ,#2|other|Nope|Same\n');
	assert.deepEqual(m.zones[0].channels, [c2, c3]);
	assert.deepEqual(r.problems.map((p) => p.code), ["unknown_ref", "ambiguous_ref"]);
});

test("a name with the list separator is written as its number", () => {
	const m = empty();
	const a = newChannel({ number: 7, name: "A|B" });
	m.channels.push(a);
	m.zones.push({ name: "Z", channels: [a], slot: 0 });
	assert.match(exportTable(m, "zones"), /^Z,#7\r$/m);
	assert.deepEqual(importTable(m, exportTable(m, "zones")).problems, []);
	assert.deepEqual(m.zones[0].channels, [a]);
});

test("values: aliases, Yes/No, power names, tones, bad values reported with row and column", () => {
	const m = empty();
	const text = [
		"Channel Name;RX Freq;TX Freq;Mode;TX Power;Decode;Encode;CC;TS;RX Only;Bandwidth",
		"Simplex;446,00625;446,00625;fm;high;88,5;d23;;;yes;25",
		"Bad;abc;438.25;FM;Huge;12;D023N;;;maybe;20",
		";438.25;438.25;FM;;;;;;;",
	].join("\n");
	assert.equal(detect(text), "channels");
	const r = importTable(m, text);
	const [a] = m.channels;
	assert.equal(m.channels.length, 1);
	assert.deepEqual([a.rxHz, a.mode, a.power, a.rxTone, a.txTone, a.rxOnly, a.bw], [446006250, "fm", 9, "88.5", "D023N", true, 25]);
	// row 3 is new and its RX frequency is bad: reported and skipped; row 4 has no name
	assert.deepEqual(r.problems.map((p) => [p.row, p.column, p.code, !!p.skipped]), [
		[3, "RX Frequency (MHz)", "bad_freq", true], [3, "Power", "bad_value", false], [3, "RX Tone", "bad_tone", false],
		[3, "RX Only", "bad_bool", false], [3, "Bandwidth (kHz)", "bad_value", false], [4, "Name", "no_name", true],
	]);
	assert.deepEqual(r.unknown, []);
});

test("unknown headers are listed, and a file of no table is refused", () => {
	const m = empty();
	const r = importTable(m, "Name,ID,Favorite Color\nA,1,blue\n");
	assert.equal(r.table, "contacts");
	assert.deepEqual(r.unknown, ["Favorite Color"]);
	assert.equal(detect("Foo,Bar\n1,2\n"), null);
	assert.throws(() => importTable(m, "Foo,Bar\n1,2\n"), { code: "not_a_table" });
});

test("a CSV TX timeout rounds up to the 15 s steps the record stores (#924)", () => {
	const m = empty();
	const r = importTable(m, "Name,RX Frequency (MHz),TX Frequency (MHz),Timeout (s)\nA,446.0,446.0,100\nB,446.0,446.0,3825\nC,446.0,446.0,1\nD,446.0,446.0,\n", "channels");
	assert.deepEqual(r.problems, []);
	assert.deepEqual(m.channels.map((c) => c.tot), [105, 3825, 15, 0]);
	// 100 s is written as 7 units of 15 s, and reads back as the 105 s the editor shows
	const img = encode(m);
	assert.equal(img.bytes[channelAddr(1) + 0x1B], 7);
	assert.deepEqual(decode(img).channels.map((c) => c.tot), [105, 3825, 15, 0]);
});

// --- Channel modes (P25, NXDN, YSF and the trunked kinds) ---

// A codeplug with a channel of each kind a file can make, and a trunked one
function kinds() {
	const m = empty();
	const add = (name, kind, hz, params = null) => {
		const c = newChannel({ name, rxHz: hz, txHz: hz });
		m.channels.push(c);
		if (kind) setKind(m, c, kind);
		if (params) Object.assign(c.params, params);
		return c;
	};
	add("FM", 0, 146520000);
	add("YSF VW", 103, 145587500, { txDgid: 12, rxDgid: 0, voice: "vw", narrow: true });
	add("YSF VD1", 103, 438500000, { txDgid: 0, rxDgid: 40, voice: "vd1", narrow: false });
	add("P25", 2, 441000000);
	add("NXDN", 4, 441100000);
	m.systems.push(newSystem(m, 1, "Site"));
	add("T3", 1, 851012500);
	m.channels.forEach((c, i) => { c.number = i + 1; });
	m.channels[2].tagTx = false;	// receive only, as the channel form sets it
	return m;
}
const row = (text, name) => {
	const rows = parse(text);
	const r = rows.find((x) => x[rows[0].indexOf("Name")] === name);
	return Object.fromEntries(rows[0].map((h, i) => [h, r[i]]));
};

const p25View = (m) => m.channels.map((c) => [c.kind, c.params.rxNac, c.params.txNac, c.tagTx, c.txHz]);

test("conventional P25 NACs travel through a table, ZIP and native image even on receive-only channels", async () => {
	const m = empty();
	const { problems } = importTable(m, "Name,TX NAC,TX,RX NAC,RX,Mode,RX Only\n" +
		"Split,abc,433.5,0x001,438.5,P25,No\n" +
		"Zero,,438.6,000,438.6,P25,No\n" +
		"Any,,438.7,F7e,438.7,P25,Yes\n" +
		"Listen,000,,293,438.8,P25,Yes\n");
	assert.deepEqual(problems.map((p) => [p.row, p.code]), [[5, "bad_freq"]]);
	const expected = [
		[2, 0x001, 0xABC, true, 433500000], [2, 0x000, 0x000, true, 438600000],
		[2, 0xF7E, 0x293, false, 438700000], [2, 0x293, 0x000, false, 438800000],
	];
	assert.deepEqual(p25View(m), expected);
	const text = exportTable(m, "channels");
	assert.deepEqual(["Split", "Zero", "Any", "Listen"].map((name) => [row(text, name)["RX NAC"], row(text, name)["TX NAC"]]),
		[["001", "ABC"], ["000", "000"], ["F7E", "293"], ["293", "000"]]);
	const table = empty();
	assert.deepEqual(importTable(table, text).problems, []);
	assert.deepEqual(p25View(table), expected);
	const archive = await openFile("tables.zip", await zip(exportAll(m)));
	const merged = empty();
	assert.deepEqual(importAll(merged, archive.files).results.flatMap((r) => r.problems), []);
	assert.deepEqual(p25View(decode(encode(merged))), expected);
});

test("partial P25 rows update inherited NACs and keep distinct TX overrides on both blank and absent cells", () => {
	const m = empty();
	importTable(m, "Name,Mode,RX,TX,RX NAC,TX NAC\nInherited,P25,438.1,438.1,001,\nOverride,P25,438.2,438.2,001,000\n");
	const update = (columns, rows) => assert.deepEqual(importTable(m, `Name,${columns}\n${rows}`, "channels").problems, []);
	const nacs = () => m.channels.map((c) => [c.params.rxNac, c.params.txNac]);
	update("RX NAC", "Inherited,ABC\nOverride,ABC\n");
	assert.deepEqual(nacs(), [[0xABC, 0xABC], [0xABC, 0x000]]);
	update("TX NAC,RX NAC", "Inherited,,F7E\nOverride,,F7E\n");
	assert.deepEqual(nacs(), [[0xF7E, 0x293], [0xF7E, 0x000]]);
	update("TX NAC,RX NAC", "Inherited,001,\nOverride,293,\n");
	assert.deepEqual(nacs(), [[0xF7E, 0x001], [0xF7E, 0x293]]);
});

test("P25 CSV rejects reserved and malformed NACs and requires an explicit usable TX frequency to re-enable", () => {
	const m = empty();
	const { problems } = importTable(m, "Name,Mode,RX,TX,RX Only,RX NAC,TX NAC\n" +
		"WildTX,P25,438.1,434.1,No,F7F,F7E\nReserved,P25,438.2,434.2,No,,F7F\n" +
		"Malformed,P25,438.3,434.3,No,0x,garbage\nWidth,P25,438.4,434.4,No,0001,0x1000\n");
	assert.deepEqual(problems.map((p) => [p.row, p.column, p.code, !!p.txNacRxOnly]), [
		[2, "RX NAC", "bad_value", false], [2, "TX NAC", "bad_value", true], [3, "TX NAC", "bad_value", true],
		[4, "RX NAC", "bad_value", false], [4, "TX NAC", "bad_value", true],
		[5, "RX NAC", "bad_value", false], [5, "TX NAC", "bad_value", true],
	]);
	assert.deepEqual(p25View(m).map((c) => c.slice(1, 4)), Array.from({ length: 4 }, () => [0x293, 0x293, false]));
	const reopened = decode(encode(m));
	const update = importTable(reopened, "Name,RX Only,TX NAC\nWildTX,No,ABC\n", "channels");
	assert.deepEqual(update.problems.map((p) => [p.column, p.code]), [["TX Frequency (MHz)", "tx_rx_only"]]);
	assert.deepEqual(p25View(reopened), [[2, 0x293, 0xABC, false, 434100000]]);
	assert.deepEqual(importTable(reopened, "Name,RX Only,TX,RX NAC\nWildTX,No,438.1,001\n", "channels").problems, []);
	assert.deepEqual(p25View(reopened), [[2, 0x001, 0xABC, true, 438100000]]);
	assert.deepEqual(importTable(reopened, "Name,RX NAC,TX NAC\nWildTX,ABC,F7F\n", "channels").problems.map((p) => p.code), ["bad_value"]);
	assert.deepEqual(p25View(reopened), [[2, 0xABC, 0xABC, true, 438100000]]);
	assert.deepEqual(importTable(reopened, "Name,RX NAC,TX NAC\nWildTX,000,F7F\n", "channels").problems.map((p) => p.code), ["bad_value"]);
	assert.deepEqual(p25View(reopened), [[2, 0x000, 0xABC, true, 438100000]]);
});

test("blank or omitted permission keeps matched plain and tagged receive-only channels protected", () => {
	for (const permission of [",RX Only", ""]) {
		const m = empty();
		importTable(m, "Name,Mode,RX,TX,RX Only\nPlain,FM,146.5,146.5,Yes\nTagged,YSF,145.7,145.7,Yes\nP25,P25,438.5,433.5,Yes\n");
		const blank = permission ? "," : "";
		assert.deepEqual(importTable(m, `Name,RX,TX${permission}\nPlain,146.6,146.6${blank}\n` +
			`Tagged,145.8,145.8${blank}\nP25,438.6,433.6${blank}\n`).problems, []);
		assert.deepEqual(m.channels.map((c) => c.kind ? !c.tagTx : c.rxOnly), [true, true, true]);
	}
});

test("converting a matched receive-only P25 channel requires a valid TX frequency to enable transmission", () => {
	const original = empty();
	importTable(original, "Name,Mode,RX,TX,RX Only\nPlaceholder,P25,438.1,,No\nSplit,P25,438.2,433.2,Yes\n");
	const native = encode(original);
	const view = (m) => m.channels.map((c) => [c.kind, c.txHz, c.kind ? !c.tagTx : c.rxOnly]);
	const m = decode(native);
	const { problems } = importTable(m, "Name,Mode,TX,RX Only\nPlaceholder,FM,,No\nSplit,YSF,bad,No\n", "channels");
	assert.deepEqual(problems.map((p) => [p.column, p.code, p.txRxOnly]), [
		["TX Frequency (MHz)", "bad_freq", true], ["TX Frequency (MHz)", "bad_freq", true],
	]);
	assert.deepEqual(view(decode(encode(m))), [[0, 438100000, true], [103, 433200000, true]]);
	const supplyingTx = decode(native);
	assert.deepEqual(importTable(supplyingTx, "Name,Mode,TX,RX Only\nPlaceholder,FM,438.1,No\nSplit,YSF,433.2,No\n", "channels").problems, []);
	assert.deepEqual(view(decode(encode(supplyingTx))), [[0, 438100000, false], [103, 433200000, false]]);
});

test("a later ZIP channel table still needs explicit TX after converting a protected P25 channel", async () => {
	for (const encrypted of [false, true]) {
		for (const tx of ["", "433.3"]) {
			const m = empty();
			const c = newChannel({ name: "Local", rxHz: 438500000, txHz: 433500000 });
			setKind(m, c, 2);
			if (encrypted) c.params.encrypted = true;
			else c.tagTx = false;
			m.channels = [c];
			const last = tx ? `Name,Mode,RX,TX,RX Only\nLocal,FM,438.5,${tx},No\n` : "Name,Mode,RX,RX Only\nLocal,FM,438.5,No\n";
			const archive = await openFile("tables.zip", await zip([
				{ name: "channels.csv", data: "Name,Mode,RX\nLocal,FM,438.5\n" }, { name: "other.csv", data: last },
			]));
			const { results } = importAll(m, archive.files);
			assert.deepEqual(results[1].problems.map((p) => p.code), tx ? [] : ["tx_rx_only"]);
			assert.deepEqual([c.kind, c.rxOnly, c.txHz], [0, !tx, tx ? 433300000 : 433500000]);
		}
	}
});

test("a second ZIP channel table cannot undo an invalid TX NAC without correcting it", async () => {
	for (const nac of ["", "ABC"]) {
		const archive = await openFile("tables.zip", await zip([
			{ name: "channels.csv", data: "Name,Mode,RX,TX,TX NAC\nLocal,P25,438.5,433.5,F7F\n" },
			{ name: "other.csv", data: `Name,Mode,RX,TX,TX NAC,RX Only\nLocal,P25,438.5,433.5,${nac},No\n` },
		]));
		const m = empty();
		const { results } = importAll(m, archive.files);
		assert.deepEqual(results[1].problems.map((p) => p.code), nac ? [] : ["tx_nac_rx_only"]);
		assert.deepEqual(p25View(m), [[2, 0x293, nac ? 0xABC : 0x293, !!nac, 433500000]]);
	}
});

test("other kinds and opaque conventional tags leave NAC columns blank and reject supplied values", () => {
	const m = kinds();
	m.systems.push(newSystem(m, 3, "P25 Site"));
	m.systems[1].fields.ccNac = 0x123;
	const trunk = newChannel({ name: "Trunk" });
	setKind(m, trunk, 3);
	const opaque = m.channels.find((c) => c.kind === 2);
	opaque.opaque = true;
	m.channels.push(trunk);
	const original = m.channels.map((c) => [c.name, c.kind, c.params, c.opaque]);
	const text = exportTable(m, "channels");
	for (const c of m.channels) assert.deepEqual([row(text, c.name)["RX NAC"], row(text, c.name)["TX NAC"]], ["", ""]);
	const { problems } = importTable(m, "Name,TX NAC,RX NAC\n" + m.channels.map((c) => `${c.name},000,001`).join("\n"), "channels");
	assert.equal(problems.length, 2 * original.length);
	assert.ok(problems.every((p) => p.code === "not_mode"));
	assert.deepEqual(m.channels.map((c) => [c.name, c.kind, c.params, c.opaque]), original);
	assert.equal(trunk.system.fields.ccNac, 0x123);
});

test("the editor warns on CSV downloads that can only carry encryption-required P25 as receive-only", async () => {
	const model = kinds(), downloads = [], notices = [];
	const encrypted = model.channels.find((c) => c.kind === 2);
	encrypted.params.encrypted = true;
	const api = { model, tab: "channels", fileName: "native.bin", t: (key) => key,
		download: (name, bytes) => downloads.push({ name, bytes }), say: (message, kind) => notices.push([message, kind]) };
	const [[, saveChannels], [, saveZip]] = extensions.saveItems(api);
	await saveChannels();
	await saveZip();
	api.tab = "contacts";
	const [[, saveContacts]] = extensions.saveItems(api);
	await saveContacts();
	assert.deepEqual(notices, Array.from({ length: 2 }, () => ["editor.csv.encrypted_p25_export", "warn"]));
	const archive = await openFile(downloads[1].name, downloads[1].bytes);
	assert.equal(row(new TextDecoder().decode(downloads[0].bytes), encrypted.name)["RX Only"], "Yes");
	assert.equal(row(archive.files.find((f) => f.name === "channels.csv").text, encrypted.name)["RX Only"], "Yes");
	assert.equal(encrypted.tagTx, true);
});

test("a channel's mode is its kind in a file, with its YSF fields, and RX Only as the channel form shows it", () => {
	const text = exportTable(kinds(), "channels");
	assert.deepEqual(["FM", "YSF VW", "YSF VD1", "P25", "NXDN", "T3"].map((n) => row(text, n).Mode), ["FM", "YSF", "YSF", "P25", "NXDN", "T3"]);
	const vw = row(text, "YSF VW");
	assert.deepEqual([vw["YSF TX DG-ID"], vw["YSF RX DG-ID"], vw["YSF Voice Mode"], vw["YSF Deviation"], vw["RX Only"]], ["12", "0", "VW", "Narrow", "No"]);
	const vd1 = row(text, "YSF VD1");
	assert.deepEqual([vd1["YSF Voice Mode"], vd1["YSF Deviation"], vd1["RX Only"]], ["V/D 1", "Wide", "Yes"]);
	assert.equal(row(text, "FM")["YSF Voice Mode"], "", "other channels leave the YSF columns blank");
});

test("channels of every kind read back from their file unchanged, into the same codeplug and into a blank one", () => {
	const m = kinds();
	const text = exportTable(m, "channels");
	const view = (x) => x.channels.map((c) => [c.name, c.kind || 0, c.mode, c.kind ? !c.tagTx : c.rxOnly, c.kind === 103 ? { ...c.params } : null]);
	const before = view(m);
	const same = importTable(m, text);
	assert.deepEqual(same.problems, []);
	assert.deepEqual(view(m), before);
	// a blank codeplug has no system for the trunked channel: it is left out, with its reason; the rest arrive whole
	const blank = empty();
	const r = importTable(blank, text);
	assert.deepEqual(r.problems.map((p) => [p.row, p.column, p.code]), [[7, "Mode", "mode_system"]]);
	assert.deepEqual(view(blank), before.filter(([n]) => n !== "T3"));
	// and the image holds them: encoded and decoded, the YSF block is the editor's
	const back = decode(encode(blank));
	assert.deepEqual(back.channels.filter((c) => c.kind === 103).map((c) => c.params),
		[{ txDgid: 12, rxDgid: 0, voice: "vw", narrow: true }, { txDgid: 0, rxDgid: 40, voice: "vd1", narrow: false }]);
});

test("a YSF file from another tool: its column names, C4FM, the YSF fields before Mode", () => {
	const m = empty();
	const r = importTable(m, "Channel Name,YSF DT,Deviation,DG-ID,RX DG-ID,Channel Mode,RX Frequency,TX Frequency\n" +
		"Room,VW,Narrow,22,22,C4FM,439.5,439.5\nLocal,2,Wide,0,0,C4FM,145.6,145.6\nOld,V/D mode 1,W,,,YSF,438.1,438.1\n");
	assert.deepEqual(r.problems, []);
	assert.deepEqual(m.channels.map((c) => [c.name, c.kind, c.params]), [
		["Room", 103, { txDgid: 22, rxDgid: 22, voice: "vw", narrow: true }],
		["Local", 103, { txDgid: 0, rxDgid: 0, voice: "dn", narrow: false }],
		["Old", 103, { txDgid: 0, rxDgid: 0, voice: "vd1", narrow: false }],
	]);
	assert.ok(m.channels.every((c) => c.tagTx), "a channel from a file transmits unless RX Only says otherwise");
});

test("M17 channels in a file: their columns, BROADCAST as ALL, other tools' names, problems naming row and column", () => {
	const m = empty();
	const c = newChannel({ name: "Ref", rxHz: 433475000, txHz: 433475000 });
	m.channels.push(c, newChannel({ name: "FM", rxHz: 146520000, txHz: 146520000 }));
	setKind(m, c, 7);
	Object.assign(c.params, { can: 4, hearAny: true, dest: "M17-M17 A" });
	m.channels.forEach((x, i) => { x.number = i + 1; });
	const text = exportTable(m, "channels");
	const ref = row(text, "Ref");
	assert.deepEqual([ref.Mode, ref["M17 CAN"], ref["M17 Destination"], ref["M17 Hear Every CAN"]], ["M17", "4", "M17-M17 A", "Yes"]);
	assert.equal(row(text, "FM")["M17 CAN"], "", "other channels leave the M17 columns blank");
	const blank = empty();
	assert.deepEqual(importTable(blank, text).problems, []);
	assert.deepEqual(blank.channels.filter((x) => x.kind === 7).map((x) => x.params), [{ can: 4, hearAny: true, dest: "M17-M17 A" }]);
	const f = empty();
	const r = importTable(f, "Name,Mode,RX Frequency,TX Frequency,CAN,Destination,Hear Every CAN\n" +
		"A,M17,433.475,433.475,2,all,No\nB,M17,433.475,433.475,16,W1AW&,\nC,FM,146.52,146.52,3,,\n");
	assert.deepEqual(r.problems.map((p) => [p.row, p.column, p.code]), [
		[3, "M17 CAN", "range"], [3, "M17 Destination", "m17_dest"], [4, "M17 CAN", "not_m17"],
	]);
	assert.deepEqual(f.channels.map((x) => [x.name, x.kind || 0, x.params ?? null]), [
		["A", 7, { can: 2, hearAny: false, dest: "" }], ["B", 7, { can: 0, hearAny: false, dest: "" }], ["C", 0, null],
	]);
});

test("YSF values a channel can't take are problems naming row and column; the row is kept", () => {
	const m = empty();
	const r = importTable(m, "Name,Mode,RX Frequency,TX Frequency,YSF Voice Mode,YSF Deviation,YSF TX DG-ID\n" +
		"A,FM,146.52,146.52,VW,,\nB,YSF,145.6,145.6,Turbo,Medium,100\n");
	assert.deepEqual(r.problems.map((p) => [p.row, p.column, p.code, !!p.skipped]), [
		[2, "YSF Voice Mode", "not_ysf", false],
		[3, "YSF Voice Mode", "bad_value", false],
		[3, "YSF Deviation", "bad_value", false],
		[3, "YSF TX DG-ID", "range", false],
	]);
	assert.deepEqual(m.channels.map((c) => [c.name, c.kind || 0]), [["A", 0], ["B", 103]]);
	assert.deepEqual(m.channels[1].params, { txDgid: 0, rxDgid: 0, voice: "dn", narrow: false }, "bad cells leave the defaults");
	// a channel made plain by its file drops its kind; a bad Mode word lists what a file can make
	const k = kinds();
	const plain = importTable(k, "Number,Name,Mode\n2,YSF VW,FM\n", "channels");
	assert.deepEqual(plain.problems, []);
	assert.equal(k.channels.find((c) => c.name === "YSF VW").kind, 0);
	const bad = importTable(empty(), "Name,Mode,RX Frequency\nX,TETRA,145.6\n").problems[0];
	assert.equal(bad.code, "bad_value");
	assert.match(bad.params.allowed, /^FM, DMR, P25, NXDN, M17, D-STAR, YSF/);
});

test("a new channel whose Mode can't be used is skipped, not saved as FM; an existing one keeps its mode", () => {
	const m = empty();
	const r = importTable(m, "Name,Mode,RX Frequency,TX Frequency\nX,TETRA,145.6,145.6\nY,,145.7,145.7\nZ,DMR,438.5,438.5\n");
	assert.deepEqual(r.problems.map((p) => [p.row, p.column, p.code, !!p.skipped]), [[2, "Mode", "bad_value", true]]);
	assert.deepEqual(m.channels.map((c) => [c.name, c.kind || 0, c.mode]), [["Y", 0, "fm"], ["Z", 0, "dmr"]]);
	// the same word on a channel the codeplug has: reported, the channel stays as it was
	const again = importTable(m, "Name,Mode,RX Frequency\nY,,145.7\nZ,TETRA,438.6\n");
	assert.deepEqual(again.problems.map((p) => [p.row, p.column, p.code, !!p.skipped]), [[3, "Mode", "bad_value", false]]);
	assert.deepEqual(m.channels.map((c) => [c.name, c.mode, c.rxHz]), [["Y", "fm", 145700000], ["Z", "dmr", 438600000]]);
});

// An FM channel's signaling ID (open-firmware-cps.md 7.3.3.2; the multi-mode derivative)
test("FM signaling ID: record layout, CSV round trip, the other modes keep their own ID", async () => {
	const { encodeChannel, decodeChannel, blankChannel } = await import("../static/js/codeplug/records.js");
	// none: the bytes a channel without its own ID has
	const plain = encodeChannel(newChannel({ name: "FM" }), blankChannel());
	assert.deepEqual([plain[0x26] & 0x80, plain[0x27], plain[0x28], plain[0x29]], [0, 0x00, 0x16, 0x00]);
	assert.deepEqual([decodeChannel(plain).aniType, decodeChannel(plain).aniId], [0, 0]);
	// MDC-1200, ID 1A2B, sent at the start and the end
	const mdc = newChannel({ name: "Dispatch", rxHz: 155475000, txHz: 155475000, aniType: 1, aniSend: 3, aniId: 0x1A2B });
	const r = encodeChannel(mdc, blankChannel());
	assert.deepEqual([r[0x26] & 0x80, r[0x27], r[0x28], r[0x29]], [0x80, 0xB1, 0x1A, 0x2B]);
	const back = decodeChannel(r);
	assert.deepEqual([back.aniType, back.aniSend, back.aniDecode, back.aniId, back.dmrId], [1, 3, false, 0x1A2B, 0]);
	// the decode option is kept as it is
	r[0x27] = 0xD1;
	const dec = decodeChannel(r);
	assert.deepEqual([dec.aniSend, dec.aniDecode], [1, true]);
	assert.equal(encodeChannel(dec, r)[0x27], 0xD1);
	// a type this version doesn't know reads as none, and its bytes stay as they are (saved again, they are written back);
	// a DMR ID left on an FM channel is not a signaling ID and stays
	r[0x27] = 0x97;
	assert.deepEqual([decodeChannel(r).aniType, decodeChannel(r).dmrId], [0, 0x971A2B]);
	assert.deepEqual([...encodeChannel(decodeChannel(r), r).slice(0x27, 0x2A)], [0x97, 0x1A, 0x2B]);
	r.set([0x2F, 0x7D, 0x99], 0x27);
	const left = decodeChannel(r);
	assert.deepEqual([left.aniType, left.dmrId], [0, 0x2F7D99]);
	assert.deepEqual([...encodeChannel(left, r).slice(0x27, 0x2A)], [0x2F, 0x7D, 0x99]);
	// a kind's unit ID of 0x800000 or more reads as a signaling ID; channelmodes.js gives the bytes back as the number
	// they were (a P25 or NXDN channel keeps its unit ID there)
	const { aniByte } = await import("../static/js/codeplug/records.js");
	r.set([0x91, 0x1A, 0x2B], 0x27);
	const unit = decodeChannel(r);
	assert.deepEqual([unit.aniType, unit.aniSend, unit.dmrId], [1, 1, 0]);
	assert.equal(((aniByte(unit) << 16) | unit.aniId) >>> 0, 0x911A2B);
	// a DMR channel's ID is its own: the FM fields are not written there
	const dmr = encodeChannel({ ...mdc, mode: "dmr", dmrId: 3112345 }, blankChannel());
	assert.deepEqual([...dmr.slice(0x27, 0x2A)], [0x2F, 0x7D, 0x99]);
	assert.equal(decodeChannel(dmr).aniType, 0);

	const m = empty();
	m.channels.push({ ...mdc, number: 1 }, newChannel({ name: "FM", number: 2 }));
	const text = exportTable(m, "channels");
	const rows = parse(text);
	const col = (row, name) => row[rows[0].indexOf(name)];
	assert.deepEqual([col(rows[1], "ID Type"), col(rows[1], "Send ID"), col(rows[1], "MDC ID")], ["MDC-1200", "Both", "1A2B"]);
	assert.deepEqual([col(rows[1], "Decode ID"), col(rows[2], "Decode ID")], ["No", ""]);
	assert.deepEqual([col(rows[2], "ID Type"), col(rows[2], "Send ID"), col(rows[2], "MDC ID")], ["", "", ""]);
	const n = empty();
	assert.deepEqual(importTable(n, text).problems, []);
	assert.deepEqual([n.channels[0].aniType, n.channels[0].aniSend, n.channels[0].aniId], [1, 3, 0x1A2B]);
	assert.equal(n.channels[1].aniType, 0);
	// typed by hand: the words in any case, the ID in hex; a blank cell keeps the value
	const typed = empty();
	const ok = importTable(typed, "Name,RX Frequency,TX Frequency,ID Type,Send ID,MDC ID\nA,155.475,155.475,mdc-1200,start,beef\nB,155.475,155.475,,,\n");
	assert.deepEqual(ok.problems, []);
	// decode alone: a channel that only listens for IDs needs none of its own
	const listen = empty();
	assert.deepEqual(importTable(listen, "Name,RX Frequency,TX Frequency,ID Type,Decode ID\nL,155.475,155.475,MDC-1200,yes\n").problems, []);
	assert.deepEqual([listen.channels[0].aniType, listen.channels[0].aniDecode, listen.channels[0].aniSend, listen.channels[0].aniId], [1, true, 0, 0]);
	const { encodeChannel: enc, blankChannel: blank } = await import("../static/js/codeplug/records.js");
	assert.equal(enc(listen.channels[0], blank())[0x27], 0xC1);
	assert.deepEqual([typed.channels[0].aniType, typed.channels[0].aniSend, typed.channels[0].aniId], [1, 1, 0xBEEF]);
	assert.equal(typed.channels[1].aniType, 0);
	const bad = importTable(empty(), "Name,RX Frequency,TX Frequency,ID Type,MDC ID\nX,155.475,155.475,five-tone,12345\n");
	assert.deepEqual(bad.problems.map((p) => p.code).sort(), ["bad_value", "range"]);
});

// model.encode writes a channel record only when a field it compares (CHANNEL_KEYS) differs from the image, so every
// signaling ID field has to be compared: a change to only one of them must still reach the image
test("FM signaling ID: changing any one field alone is written to the image", () => {
	const first = sim();
	const fm = first.channels.find((c) => c.mode === "fm");
	assert.ok(fm, "the simulated codeplug has an FM channel");
	Object.assign(fm, { aniType: 1, aniSend: 1, aniId: 0x1A2B });
	let img = encode(first);
	for (const change of [{ aniSend: 3 }, { aniDecode: true }, { aniId: 0xBEEF }, { aniType: 0 }]) {
		const m = decode(img);
		Object.assign(m.channels.find((c) => c.number === fm.number), change);
		const next = encode(m);
		assert.notDeepEqual(next.bytes, img.bytes, JSON.stringify(change));
		img = next;
	}
});
