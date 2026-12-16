// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The Codeplug Editor's key assignment (static/js/codeplug/keys.js) against the firmware: the shared vectors
// (tests/vectors/key-assign.txt, which tests/host/keyassignVectorTest.c reads too), the function ids
// (core/input/keyassign.h) and Settings > Keys' own lists (core/ui/ui_menus.c), so a function the firmware gains
// fails here until the editor's table has it. Run with node --test site/tests/ (site/tests/run.sh).

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";

import { FUNCTIONS, SLOTS_AT, SLOTS, MARKER, ROLES, KEYS_BEFORE_REPORT, allowed, homeAllowed, rawGet, get, set,
	readSlots, writeSlots, ours, offered, keyRows, changes, switchTest, knownCount, fnById } from "../static/js/codeplug/keys.js";
import { CodeplugImage } from "../static/js/codeplug/image.js";
import { decode, encode } from "../static/js/codeplug/model.js";

const read = (path) => readFileSync(new URL(`../../${path}`, import.meta.url), "utf8");
const slotsOf = (s) => s.split(",").map((x) => parseInt(x, 16));

// keyassign.h's keyfn_t: name -> value, in order
function keyfns() {
	const h = read("core/input/keyassign.h");
	const body = h.slice(h.indexOf("typedef enum {"), h.indexOf("} keyfn_t;"));
	const names = [...body.matchAll(/^\s*KEYFN_(\w+)\s*(?:,|$)/gm)].map((m) => m[1]);
	return new Map(names.map((n, i) => [n, i]));
}

// One of ui_menus.c's v_keyfn_press / v_keyfn_hold arrays: [{name, needs}] in order, needs the CONFIG_ switches of
// the #if around it (an || of them), [] outside one
function menuList(array) {
	const c = read("core/ui/ui_menus.c");
	const at = c.indexOf(`static const int16_t ${array}[] = {`);
	assert.ok(at >= 0, array);
	const body = c.slice(at, c.indexOf("};", at));
	const out = [];
	let needs = [];
	for (const line of body.split("\n")) {
		const cond = line.match(/^#if\s+(.*)$/);
		if (cond) {
			needs = [...cond[1].matchAll(/CONFIG_(\w+)/g)].map((m) => m[1]);
			assert.ok(/^CONFIG_\w+(\s*\|\|\s*CONFIG_\w+)*\s*$/.test(cond[1].trim()), `${array}: a condition this test reads: ${cond[1]}`);
			continue;
		}
		if (/^#endif/.test(line)) {
			needs = [];
			continue;
		}
		for (const m of line.matchAll(/KEYFN_(\w+)/g)) out.push({ name: m[1], needs });
	}
	return out;
}

test("keys: every function has its keyassign.h id", () => {
	const ids = keyfns();
	for (const f of FUNCTIONS) assert.equal(ids.get(f.name), f.id, f.name);
	// the editor knows every function but the retired ones and the count
	const known = new Set(FUNCTIONS.map((f) => f.name));
	const missing = [...ids.keys()].filter((n) => !known.has(n) && n !== "COUNT" && n !== "HEAR_ALL" && n !== "MONITOR_LATCH");
	assert.deepEqual(missing, [], "keyassign.h functions keys.js FUNCTIONS lacks");
});

test("keys: press and long press lists are Settings > Keys', in its order and under its switches", () => {
	for (const [array, hold] of [["v_keyfn_press", false], ["v_keyfn_hold", true]]) {
		const menu = menuList(array);
		const ours_ = FUNCTIONS.filter((f) => (hold ? f.hold : f.press));
		assert.deepEqual(ours_.map((f) => f.name), menu.map((m) => m.name), array);
		for (const m of menu) assert.deepEqual(fnById(keyfns().get(m.name)).needs || [], m.needs, `${array} ${m.name}`);
	}
});

test("keys: the shared vectors (tests/vectors/key-assign.txt)", () => {
	let allows = 0, gets = 0, sets = 0;
	for (const [n, line] of read("tests/vectors/key-assign.txt").split("\n").entries()) {
		if (!line || line.startsWith("#")) continue;
		const f = line.split(" ");
		const at = `line ${n + 1}`;
		if (f[0] === "allow") {
			const fn = Number(f[1]);
			assert.equal(allowed(fn, false), f[2] === "1", at);
			assert.equal(allowed(fn, true), f[3] === "1", at);
			assert.equal(homeAllowed(fn, false), f[4] === "1", at);
			assert.equal(homeAllowed(fn, true), f[5] === "1", at);
			allows++;
		} else if (f[0] === "get") {
			assert.equal(get(slotsOf(f[1]), Number(f[2]), f[3] === "h"), Number(f[4]), at);
			gets++;
		} else if (f[0] === "set") {
			const before = slotsOf(f[1]);
			assert.deepEqual(set(before, Number(f[2]), f[3] === "h", Number(f[4])), slotsOf(f[5]), at);
			assert.deepEqual(before, slotsOf(f[1]), `${at}: set leaves its input alone`);
			sets++;
		} else assert.fail(`${at}: ${line}`);
	}
	assert.equal(allows, keyfns().get("COUNT") + 2);
	assert.ok(gets > 0 && sets > 0);
});

test("keys: the slots in the image, read and written little-endian at 0x7524", () => {
	assert.equal(SLOTS_AT, 0x7524);
	const img = CodeplugImage.blank();
	assert.deepEqual(readSlots(img.bytes), new Array(SLOTS).fill(0xFFFF));
	const s = set(readSlots(img.bytes), 2, true, 7);
	writeSlots(img.bytes, s);
	assert.deepEqual([...img.bytes.subarray(0x7524, 0x7524 + 4)], [0x02, 0x4B, 0, 0]);
	assert.deepEqual([...img.bytes.subarray(0x7524 + 6, 0x7524 + 8)], [0, 7]);
	assert.deepEqual(readSlots(img.bytes), s);
});

test("keys: the model keeps the slots, and writes them only when they changed", () => {
	const img = CodeplugImage.blank();
	const m = decode(img);
	assert.deepEqual(m.general.keySlots, new Array(SLOTS).fill(0xFFFF));
	assert.equal(ours(m.general.keySlots), false);
	// unchanged: another firmware's slots stay as they were
	assert.deepEqual(readSlots(encode(m).bytes), new Array(SLOTS).fill(0xFFFF));
	m.general = { ...m.general, keySlots: set(m.general.keySlots, 0, false, 7) };
	const out = encode(m).bytes;
	assert.equal(rawGet(readSlots(out), 0, false), 7);
	assert.equal(readSlots(out)[0], MARKER);
	assert.deepEqual(decode(CodeplugImage.from(out)).general.keySlots, m.general.keySlots);
});

test("keys: released LCD IDs keep their stored values through editor changes", () => {
	const img = CodeplugImage.blank();
	const slots = [MARKER, 0x2827, ...new Array(SLOTS - 2).fill(0)];
	writeSlots(img.bytes, slots);
	const model = decode(img);
	assert.equal(rawGet(model.general.keySlots, 0, false), 39);
	assert.equal(rawGet(model.general.keySlots, 0, true), 40);
	assert.equal(get(model.general.keySlots, 0, false), 0);
	assert.equal(get(model.general.keySlots, 0, true), 40);
	assert.equal(fnById(39).name, "LCD_REDRAW");
	assert.ok(!offered({}).some((f) => f.id === 39));
	assert.ok(offered({}).some((f) => f.id === 40));
	assert.deepEqual(readSlots(encode(model).bytes), slots);
	model.general = { ...model.general, keySlots: set(model.general.keySlots, 1, false, 40) };
	const after = readSlots(encode(model).bytes);
	assert.equal(after[1], 0x2827);
	assert.equal(rawGet(after, 1, false), 40);
	assert.equal(rawGet(set(after, 2, false, 39), 2, false), 0);
});

test("keys: what a slot offers follows the firmware's rules and the radio's switches", () => {
	const names = (o) => o.map((f) => f.name);
	const press = names(offered({}));
	assert.ok(press.includes("MONITOR") && press.includes("TONE_BURST") && press.includes("QUICK") && !press.includes("EMERGENCY"));
	const hold = names(offered({ hold: true }));
	assert.ok(hold.includes("EMERGENCY") && !hold.includes("MONITOR") && !hold.includes("QUICK"));
	const homeHold = names(offered({ home: true, hold: true }));
	assert.ok(!homeHold.includes("EMERGENCY") && !homeHold.includes("TONE_BURST"));
	// a radio without DMR: no talkgroup keys; without either VFO: no VFO keys
	const noDmr = names(offered({ has: (s) => s !== "DMR" }));
	assert.ok(!noDmr.includes("TG_NEXT") && !noDmr.includes("CALL_BACK") && noDmr.includes("SCAN"));
	assert.ok(names(offered({ has: (s) => s !== "VFO_FM" })).includes("COPY_VFO"));
	assert.ok(!names(offered({ has: (s) => s !== "VFO_FM" && s !== "VFO_DMR" })).includes("COPY_VFO"));
	// a firmware that knows 29 functions (0.8.0): nothing from 29 up
	assert.ok(offered({ count: KEYS_BEFORE_REPORT }).every((f) => f.id < KEYS_BEFORE_REPORT));
	assert.ok(names(offered({})).includes("TG_NEXT"));
});

test("keys: the radio's switches and its function count", () => {
	const board = { unsupported: { VFO_FM: "" }, not_written: {}, default_off: { DUAL_WATCH: "" } };
	// on the line: its off= list and the board's unsupported; off-by-default doesn't count, the build says
	const live = switchTest({ version: { off: "SATELLITE_TLE,YSF" }, board });
	assert.equal(live("SATELLITE_TLE"), false);
	assert.equal(live("VFO_FM"), false);
	assert.equal(live("DUAL_WATCH"), true);
	assert.equal(live("DMR"), true);
	const offline = switchTest({ features: ["DMR", "VFO_DMR"] });
	assert.equal(offline("DMR"), true);
	assert.equal(offline("YSF"), false);
	assert.equal(switchTest({})("YSF"), true);
	assert.equal(knownCount({ keys: "31" }), 31);
	assert.equal(knownCount({}), KEYS_BEFORE_REPORT);
	assert.equal(knownCount(null), Infinity);
});

test("keys: a radio's rows and the changes the review lists", () => {
	const rows = keyRows({ side: ["P3", "TONE"], home: ["P2", "P1"] });
	assert.deepEqual(rows.map((r) => [r.role, r.name, r.home]), [[0, "P3", false], [1, "TONE", false], [2, "P2", true], [3, "P1", true]]);
	assert.equal(keyRows({ side: new Array(12).fill("K") }).length, ROLES);
	const before = new Array(SLOTS).fill(0xFFFF);
	let after = set(before, 0, false, 7);
	after = set(after, 3, true, 28);
	assert.deepEqual(changes(before, after, rows), [
		{ name: "P3", home: false, hold: false, from: 0, to: 7 },
		{ name: "P1", home: true, hold: true, from: 0, to: 28 },
	]);
	assert.deepEqual(changes(after, after, rows), []);
});

test("keys: every Crucible radio's key rows fit the slots (radios.json profiles)", () => {
	// tools/boards.py radio_profile reads them from each board's board_t; a board past KEYASSIGN_ROLES fails there
	const h = read("core/input/keyassign.h");
	assert.equal(ROLES, Number(h.match(/#define KEYASSIGN_ROLES\s+(\d+)/)[1]));
	assert.equal(SLOTS, Number(h.match(/#define KEYASSIGN_SLOTS\s+(\d+)/)[1]));
	assert.equal(MARKER, parseInt(h.match(/#define KEYASSIGN_MARKER\s+(0x[0-9A-Fa-f]+)/)[1], 16));
});
