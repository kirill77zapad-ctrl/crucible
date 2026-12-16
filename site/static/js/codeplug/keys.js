// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Key assignment in the codeplug (docs/spec/ui.md 3.1, core/input/keyassign.h): what a radio's reassignable keys do on
// a press and a long press, kept in the open-firmware codeplug's ten quick-key slots (open-firmware-cps.md 7.2). The
// slot layout and its rules are the firmware's: tests/vectors/key-assign.txt holds the cases both sides check.

import { EE } from "./image.js";

export const SLOTS_AT = EE + 0x7524;
export const SLOTS = 10;
export const MARKER = 0x4B02;		// layout 2: slot 1 + k is role k, its press in the low byte, its long press in the high
export const MARKER_V1 = 0x4B01;	// layout 1: slot 1 + 2k role k's press, 2 + 2k its long press, three roles
export const ROLES = 9;
const V1_ROLES = 3;

// The functions, in the order Settings > Keys lists them (core/ui/ui_menus.c v_keyfn_press, v_keyfn_hold). id is the
// stored keyfn_t (append only, never renumbered); name its KEYFN_ name; press / hold: offered for a press or a long
// press; needs: the build switches (any one of them) the radio must have for the function to be offered. A function
// newer than the radio's firmware is never offered: the radio reports how many it knows (VERSION keys=).
// site/tests/keys.test.mjs checks this table against keyassign.h and ui_menus.c, so a new function must be added here
export const FUNCTIONS = [
	{ id: 0, name: "DEFAULT", press: true, hold: true },
	{ id: 39, name: "LCD_REDRAW", press: false, hold: false },
	{ id: 1, name: "NONE", press: true, hold: true },
	{ id: 2, name: "MONITOR", press: true, hold: false },
	{ id: 35, name: "MONITOR_HOLD", press: true, hold: false },
	{ id: 3, name: "TALK_TARGET", press: true, hold: true },
	{ id: 4, name: "POWER", press: true, hold: true },
	{ id: 5, name: "ZONE_UP", press: true, hold: true },
	{ id: 6, name: "ZONE_DOWN", press: true, hold: true },
	{ id: 7, name: "SCAN", press: true, hold: true },
	{ id: 20, name: "SCAN_SKIP", press: true, hold: true },
	{ id: 21, name: "MONITOR_TOGGLE", press: true, hold: true },
	{ id: 36, name: "SPLIT", press: true, hold: true },
	{ id: 8, name: "EMERGENCY", press: false, hold: true, needs: ["DMR_EMERGENCY"] },
	{ id: 11, name: "KEY_LOCK", press: true, hold: true },
	{ id: 13, name: "HOME_ZONE", press: true, hold: true },
	{ id: 18, name: "TONE_BURST", press: true, hold: false, needs: ["FM_TX_TONES"] },
	{ id: 14, name: "COPY_VFO", press: true, hold: true, needs: ["VFO_FM", "VFO_DMR"] },
	{ id: 17, name: "VFO_TOGGLE", press: true, hold: true, needs: ["VFO_FM", "VFO_DMR"] },
	{ id: 12, name: "CALL_BACK", press: true, hold: true, needs: ["DMR"] },
	{ id: 19, name: "TALK_LABEL", press: true, hold: true, needs: ["DMR"] },
	{ id: 29, name: "TG_NEXT", press: true, hold: true, needs: ["DMR"] },
	{ id: 30, name: "TG_PREV", press: true, hold: true, needs: ["DMR"] },
	{ id: 16, name: "AB", press: true, hold: true, needs: ["DUAL_WATCH"] },
	{ id: 15, name: "DUAL_WATCH", press: true, hold: true, needs: ["DUAL_WATCH"] },
	{ id: 22, name: "BACK", press: true, hold: true },
	{ id: 23, name: "YSF_ROOMS", press: true, hold: true, needs: ["YSF"] },
	{ id: 24, name: "KNOB_ZONE", press: true, hold: true },
	{ id: 25, name: "SELECTOR_TOGGLE", press: true, hold: true },
	{ id: 26, name: "SATELLITE", press: true, hold: true, needs: ["SATELLITE_TLE"] },
	{ id: 27, name: "QUICK", press: true, hold: false },
	{ id: 28, name: "OK", press: true, hold: true },
	{ id: 31, name: "TALKAROUND", press: true, hold: true, needs: ["REPEATER_OPERATION"] },
	{ id: 32, name: "REPEATER_REVERSE", press: true, hold: true, needs: ["REPEATER_OPERATION"] },
	{ id: 33, name: "SAY_AGAIN", press: true, hold: true, needs: ["VOICE_PROMPTS"] },
	{ id: 34, name: "SAY_STATUS", press: true, hold: true, needs: ["VOICE_PROMPTS"] },
	{ id: 37, name: "YSF_DGID_UP", press: true, hold: true, needs: ["YSF"] },
	{ id: 38, name: "YSF_DGID_DOWN", press: true, hold: true, needs: ["YSF"] },
	{ id: 40, name: "LCD_RESET", press: true, hold: true, needs: ["LCD_CLOCK"] },
];
// What a radio that doesn't say (VERSION without keys=, a firmware before the editor offered keys) knows: 0.8.0's
export const KEYS_BEFORE_REPORT = 29;
// Retired: read as Default (keyassign.h KEYFN_HEAR_ALL, KEYFN_MONITOR_LATCH)
const RETIRED = new Set([9, 10, 39]);
const BY_ID = new Map(FUNCTIONS.map((f) => [f.id, f]));

export const fnById = (id) => BY_ID.get(id) ?? null;
export const fnLabelKey = (f) => `editor.keys.fn.${f.name.toLowerCase()}`;

// keyassign_allowed with every switch on: whether fn may sit in a press (hold false) or long press slot
export function allowed(fn, hold) {
	if (!Number.isInteger(fn) || fn < 0 || !BY_ID.has(fn) || RETIRED.has(fn)) return false;
	return hold ? fn !== 2 && fn !== 18 && fn !== 27 && fn !== 35 : fn !== 8;
}

// keyassign_home_allowed: a home key's arrow sends a press and a long press, never raw edges (no Monitor, no Monitor
// (hold), no Tone burst), and its long press is not the 1.5 s hold Emergency needs
export const homeAllowed = (fn, hold) => allowed(fn, hold) && fn !== 2 && fn !== 35 && fn !== 18 && fn !== 8;

// The ten slots as stored, little-endian
export function readSlots(bytes) {
	return Array.from({ length: SLOTS }, (_, i) => bytes[SLOTS_AT + 2 * i] | (bytes[SLOTS_AT + 2 * i + 1] << 8));
}

export function writeSlots(bytes, slots) {
	for (let i = 0; i < SLOTS; i++) {
		bytes[SLOTS_AT + 2 * i] = slots[i] & 0xFF;
		bytes[SLOTS_AT + 2 * i + 1] = (slots[i] >> 8) & 0xFF;
	}
}

// keyassign_get: the raw value in role's press or long press slot, or 0 (Default) without a marker. raw keeps a value
// this editor doesn't know (a newer firmware's), so it is shown and kept, not read as Default
export function rawGet(slots, role, hold) {
	if (slots[0] === MARKER && role < ROLES) return hold ? slots[1 + role] >> 8 : slots[1 + role] & 0xFF;
	if (slots[0] === MARKER_V1 && role < V1_ROLES) return slots[1 + 2 * role + (hold ? 1 : 0)];
	return 0;
}

// keyassign_get as the firmware reads it: a value not allowed there is Default
export function get(slots, role, hold) {
	const v = rawGet(slots, role, hold);
	return allowed(v, hold) ? v : 0;
}

// keyassign_set, returning new slots: another firmware's slots are cleared and the marker written first; layout 1 is
// carried over as layout 2. A value not allowed there is stored as Default
export function set(slots, role, hold, fn) {
	if (role >= ROLES) return slots.slice();
	let out = slots.slice();
	if (out[0] !== MARKER) {
		const v2 = new Array(SLOTS).fill(0);
		v2[0] = MARKER;
		for (let r = 0; r < V1_ROLES; r++) v2[1 + r] = get(slots, r, false) | (get(slots, r, true) << 8);
		out = v2;
	}
	const v = allowed(fn, hold) ? fn : 0;
	out[1 + role] = hold ? (out[1 + role] & 0xFF) | (v << 8) : (out[1 + role] & 0xFF00) | v;
	return out;
}

// Whether the slots are Crucible's (either layout): otherwise every key does what the radio's own key map gives
export const ours = (slots) => slots[0] === MARKER || slots[0] === MARKER_V1;

// Which build switches a radio has, as a test: the radio on the line's, from its VERSION off= list (the switches its
// build turned off) and its board's unsupported and not written ones (radios.json); else a target's build (targets.js
// features, radios.json config.full); else every switch
export function switchTest({ version = null, board = null, features = null } = {}) {
	if (version && typeof version.off === "string") {
		const off = new Set(version.off.split(",").filter(Boolean));
		for (const k of ["unsupported", "not_written"]) for (const sw of Object.keys(board?.[k] || {})) off.add(sw);
		return (sw) => !off.has(sw);
	}
	if (Array.isArray(features)) {
		const on = new Set(features);
		return (sw) => on.has(sw);
	}
	return () => true;
}

// How many functions the radio's firmware knows: VERSION keys=, or 0.8.0's for a firmware that doesn't say. No
// connected radio: every function of this editor
export function knownCount(version) {
	if (!version) return Infinity;
	const n = Number(version.keys);
	return Number.isInteger(n) && n > 0 ? n : KEYS_BEFORE_REPORT;
}

// The functions offered for one slot: side or home key, press or long press, on a radio with the switches has says
// (switchTest) whose firmware knows count functions
export function offered({ home = false, hold = false, has = () => true, count = Infinity } = {}) {
	return FUNCTIONS.filter((f) => (hold ? f.hold : f.press) && f.id < count &&
		(home ? homeAllowed(f.id, hold) : allowed(f.id, hold)) && (!f.needs || f.needs.some(has)));
}

// A radio's keys (radios.json codeplug.profiles[].keys): side keys first, then the keys programmable on Home only; role
// k is the k-th. [{role, name, home}]
export function keyRows(keys) {
	const side = keys?.side || [], home = keys?.home || [];
	return [...side.map((name, i) => ({ role: i, name, home: false })),
		...home.map((name, i) => ({ role: side.length + i, name, home: true }))].filter((r) => r.role < ROLES);
}

// What changes from before to after on a radio's keys, for the review before a write: [{name, hold, from, to}] with
// raw function ids
export function changes(before, after, rows) {
	const out = [];
	for (const r of rows) {
		for (const hold of [false, true]) {
			const a = rawGet(before, r.role, hold), b = rawGet(after, r.role, hold);
			if (a !== b) out.push({ name: r.name, home: r.home, hold, from: a, to: b });
		}
	}
	return out;
}
