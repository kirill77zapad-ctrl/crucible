// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The NXDN ID directory (docs/spec/nxdn-iddb.md): a callsign for each NXDN unit ID, built from a RadioID nxdn.csv the
// user picks, so the radio names an NXDN caller by the source unit ID. It lives in the DMR ID database's space, on the
// first page after the DMR database (page 1 when there is none): a 4 KB header page, then fixed records sorted by ID.
// The file never leaves the browser. Image and database offsets as in iddb.js.

import { parse } from "./csv.js";
import { FL } from "./image.js";
import { crc32 } from "../flasher/bytes.js";
import { readHeader } from "./iddb.js";

export const PAGE = 4096;
export const HEADER = 16;
export const CALL_MAX = 16;		// NXDN_IDDB_CALL_MAX
export const UNIT_MAX = 65519;		// the last standard NXDN unit ID (NXDN_CP_UNIT_MAX)
export const SOURCE = "https://radioid.net/static/nxdn.csv";
const AREA1 = FL + 0x30000;
const AREA1_SIZE = 0x40000;
const AREA2 = FL + 0xB8000;
const CALL = /^[A-Z0-9][A-Z0-9/-]*$/;

// The firmware the editor adds or writes an NXDN ID directory for (nxdn-iddb.md 5.4): a Crucible release of at least
// MIN_RELEASE, as the connected radio reports it (VERSION's release=), that also lists NXDN_ID_LOOKUP. Neither alone
// is enough: a development build reports no release, and a release built without the switch has no lookup
export const MIN_RELEASE = [0, 15, 0];
export const MIN_NAME = `v${MIN_RELEASE.join(".")}`;
const RELEASE = /^v(0|[1-9][0-9]{0,3})\.(0|[1-9][0-9]{0,3})\.(0|[1-9][0-9]{0,3})$/;

// A Crucible release name (vMAJOR.MINOR.PATCH, nothing after it) as [major, minor, patch], or null for anything else
// (none, RadioFoundry's calendar names, a suffix)
export function releaseOf(name) {
	const m = RELEASE.exec(typeof name === "string" ? name : "");
	return m ? [+m[1], +m[2], +m[3]] : null;
}

const older = (a, b) => {
	const i = a.findIndex((x, k) => x !== b[k]);
	return i >= 0 && a[i] < b[i];
};

// What the connected firmware is for the directory, from its probe ({features, version: {release}}): {ok, why,
// release}. why: null when ok, "unknown" (no Crucible release reported), "old" (older than MIN_RELEASE) or
// "no_feature" (a release without NXDN_ID_LOOKUP)
export function firmware(probe) {
	const release = probe?.version?.release ?? null;
	const features = String(probe?.features || "").split(",");
	const r = releaseOf(release);
	let why = null;
	if (!r) why = "unknown";
	else if (older(r, MIN_RELEASE)) why = "old";
	else if (!features.includes("NXDN_ID_LOOKUP")) why = "no_feature";
	return { ok: !why, why, release };
}

// Database offset -> image address (iddb-compact.md 2)
export const dbAddr = (o) => (o < AREA1_SIZE ? AREA1 + o : AREA2 + (o - AREA1_SIZE));

// The database space before end (an image address), in bytes from area 1's start: the radio's room() (dmr_iddb.c)
export function space(end) {
	if (end === Infinity) return Infinity;
	if (end > AREA2) return AREA1_SIZE + (end - AREA2);
	if (end <= AREA1) return 0;
	return Math.min(end - AREA1, AREA1_SIZE);
}

// Image ranges covering database offsets [a, b), split at the seam between the areas
export function spanRanges(a, b) {
	if (b <= a) return [];
	if (b <= AREA1_SIZE || a >= AREA1_SIZE) return [[dbAddr(a), dbAddr(b - 1) + 1]];
	return [[dbAddr(a), AREA1 + AREA1_SIZE], [AREA2, dbAddr(b - 1) + 1]];
}

// --- The CSV ---

// RadioID's nxdn.csv (RADIO_ID, CALLSIGN, FIRST_NAME, ...): units [{id, call}] sorted by ID, and what was wrong with
// the rest. Rows: problems are {row (1 = the header), code, params}; code is one of no_columns, short, id, id_range,
// call_missing, call, call_long, conflict. A repeat of a row already taken (the same ID and callsign) is counted in duplicates, a
// different callsign for an ID already taken is a conflict: the first row of each ID wins, as the DMR database's does
export function parseCsv(text) {
	const rows = parse(text);
	const out = { units: [], rows: Math.max(0, rows.length - 1), problems: [], duplicates: 0 };
	if (!rows.length) {
		out.problems.push({ row: 1, code: "no_columns" });
		return out;
	}
	const head = rows[0].map((c) => String(c).trim().toUpperCase());
	const idCol = head.indexOf("RADIO_ID"), callCol = head.indexOf("CALLSIGN");
	if (idCol < 0 || callCol < 0) {
		out.problems.push({ row: 1, code: "no_columns" });
		return out;
	}
	const byId = new Map();
	for (let i = 1; i < rows.length; i++) {
		const r = rows[i], row = i + 1;
		if (r.length <= Math.max(idCol, callCol)) {
			out.problems.push({ row, code: "short" });
			continue;
		}
		const idText = String(r[idCol]).trim(), call = String(r[callCol]).trim().toUpperCase();
		if (!/^\d{1,7}$/.test(idText)) {
			out.problems.push({ row, code: "id", params: { value: idText.slice(0, 16) } });
			continue;
		}
		const id = Number(idText);
		if (id < 1 || id > UNIT_MAX) {
			out.problems.push({ row, code: "id_range", params: { value: id } });
			continue;
		}
		if (!call) {
			out.problems.push({ row, code: "call_missing" });
			continue;
		}
		if (call.length > CALL_MAX) {
			out.problems.push({ row, code: "call_long", params: { value: call.slice(0, 24) } });
			continue;
		}
		if (!CALL.test(call)) {
			out.problems.push({ row, code: "call", params: { value: call.slice(0, 24) } });
			continue;
		}
		const had = byId.get(id);
		if (had === undefined) byId.set(id, call);
		else if (had === call) out.duplicates++;
		else out.problems.push({ row, code: "conflict", params: { id, kept: had, value: call } });
	}
	out.units = [...byId.entries()].sort((a, b) => a[0] - b[0]).map(([id, call]) => ({ id, call }));
	return out;
}

// --- The directory's bytes ---

const put32 = (b, o, v) => {
	b[o] = v & 0xFF;
	b[o + 1] = (v >>> 8) & 0xFF;
	b[o + 2] = (v >>> 16) & 0xFF;
	b[o + 3] = (v >>> 24) & 0xFF;
};
const get32 = (b, o) => (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0;

// The callsign width a set of units takes
export const widthOf = (units) => Math.max(1, ...units.map((u) => u.call.length));

// The directory's size in bytes: its header page and records
export const sizeOf = (units) => (units.length ? PAGE + units.length * (2 + widthOf(units)) : 0);

// The directory as stored: the header page, then the records. units: sorted, unique, valid (parseCsv's)
export function encode(units) {
	const width = widthOf(units), rec = 2 + width;
	const out = new Uint8Array(PAGE + units.length * rec).fill(0xFF);
	const recs = out.subarray(PAGE);
	recs.fill(0);
	units.forEach((u, i) => {
		const o = i * rec;
		recs[o] = u.id & 0xFF;
		recs[o + 1] = u.id >> 8;
		for (let k = 0; k < u.call.length; k++) recs[o + 2 + k] = u.call.charCodeAt(k);
	});
	out.set([0x4E, 0x58, 1, width]);
	put32(out, 4, units.length);
	put32(out, 8, crc32(recs));
	put32(out, 12, crc32(out.subarray(0, 12)));
	return out;
}

// Where the DMR database ends, as a database offset: 0 with none, null when the editor can't tell (format n, a header
// it can't read): then no directory may be placed, since its page could be inside the DMR database
export function dmrEnd(b) {
	const h = readHeader(b);
	if (!h) return b[AREA1] === 0x49 && b[AREA1 + 1] === 0x64 ? null : 0;
	// format C's compact header; the letter C with a record size is a 4-byte BCD format, measured by its records
	if (h.format === "C" && h.rec === null) return h.size;
	if (h.format === "n") return null;
	const per1 = Math.floor((AREA1_SIZE - 12) / h.rec);
	return h.count <= per1 ? 12 + h.count * h.rec : AREA1_SIZE + (h.count - per1) * h.rec;
}

// Where the directory starts (a database offset), null when it can't be placed
export function start(b) {
	const end = dmrEnd(b);
	if (end === null) return null;
	return end ? Math.ceil(end / PAGE) * PAGE : PAGE;
}

const readAt = (b, o, n) => {
	const out = new Uint8Array(n);
	for (const [x, y] of spanRanges(o, o + n)) {
		const at = x < AREA2 ? x - AREA1 : x - AREA2 + AREA1_SIZE;
		if (y > b.length) return null;
		out.set(b.subarray(x, y), at - o);
	}
	return out;
};

// The directory's header as stored, or null without a whole one: {start, width, count, crc}
export function readHeaderAt(b) {
	const s = start(b);
	if (s === null) return null;
	const h = readAt(b, s, HEADER);
	if (!h || h[0] !== 0x4E || h[1] !== 0x58 || h[2] !== 1 || get32(h, 12) !== crc32(h.subarray(0, 12))) return null;
	const width = h[3], count = get32(h, 4);
	if (!width || width > CALL_MAX || !count || count > UNIT_MAX) return null;
	return { start: s, width, count, crc: get32(h, 8), bytes: PAGE + count * (2 + width) };
}

// The directory in an image, checked as the radio checks it: {start, width, count, bytes, units}, or null
export function read(b) {
	const h = readHeaderAt(b);
	if (!h) return null;
	const rec = 2 + h.width;
	const recs = readAt(b, h.start + PAGE, h.count * rec);
	if (!recs || crc32(recs) !== h.crc) return null;
	const units = [];
	for (let i = 0; i < h.count; i++) {
		const o = i * rec;
		let call = "";
		for (let k = 0; k < h.width && recs[o + 2 + k]; k++) call += String.fromCharCode(recs[o + 2 + k]);
		units.push({ id: recs[o] | (recs[o + 1] << 8), call });
	}
	return { ...h, units };
}

// The image address just past the directory, or 0 without one
export function extent(b) {
	const h = readHeaderAt(b);
	return h ? dbAddr(h.start + h.bytes - 1) + 1 : 0;
}

// The image ranges a write of the directory covers: the whole directory, or without one the header where it would
// be (so a removal reaches the radio); none when it can't be placed
export function ranges(b) {
	const s = start(b);
	if (s === null) return [];
	const h = readHeaderAt(b);
	return spanRanges(s, s + (h ? h.bytes : HEADER));
}

// The image address of the directory's header page, or null
export function headAddr(b) {
	const s = start(b);
	return s === null ? null : dbAddr(s);
}

// What placing units would take before end (an image address): {start, bytes, dmr (the DMR database's bytes), total,
// room, fits}. start is null when the DMR database's end can't be told
export function plan(b, units, end = Infinity) {
	const s = start(b), bytes = sizeOf(units), room = space(end);
	const dmr = dmrEnd(b) ?? 0;
	const total = s === null ? null : bytes ? s + bytes : dmr;
	return { start: s, bytes, dmr, total, room, fits: s !== null && total <= room };
}

// The directory written into the image after its DMR database: {count, bytes, top}. Throws "nxdn_no_room" when it
// doesn't fit before end and "nxdn_no_place" when the DMR database's end can't be told; the image is then unchanged
export function place(image, units, end = Infinity) {
	if (!units.length) {
		erase(image);
		return { count: 0, bytes: 0, top: 0 };
	}
	const p = plan(image.bytes, units, end);
	if (p.start === null) throw new Error("nxdn_no_place");
	if (!p.fits) throw new Error("nxdn_no_room");
	const data = encode(units);
	const top = dbAddr(p.start + data.length - 1) + 1;
	image.ensure(top);
	for (const [x, y] of spanRanges(p.start, p.start + data.length)) {
		const at = x < AREA2 ? x - AREA1 : x - AREA2 + AREA1_SIZE;
		image.bytes.set(data.subarray(at - p.start, at - p.start + (y - x)), x);
	}
	return { count: units.length, bytes: data.length, top };
}

// No directory: its header erased where the radio looks for it
export function erase(image) {
	const a = headAddr(image.bytes);
	if (a === null) return;
	image.ensure(a + HEADER);
	image.bytes.fill(0xFF, a, a + HEADER);
}

// Before the DMR database changes: the directory to put back after it (null for none)
export const keep = (b) => read(b)?.units ?? null;

// After the DMR database changed: the kept directory placed again after it. {count, dropped: true when it no longer
// fits and was removed}
export function restore(image, units, end = Infinity) {
	if (!units) return { count: 0, dropped: false };
	try {
		return { ...place(image, units, end), dropped: false };
	} catch (e) {
		if (e.message !== "nxdn_no_room" && e.message !== "nxdn_no_place") throw e;
		erase(image);
		return { count: 0, dropped: true };
	}
}
