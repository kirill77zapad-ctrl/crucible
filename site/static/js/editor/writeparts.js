// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The parts of a codeplug the Write to Radio dialog offers one by one (docs/dev/codeplug-editor.md): whose radio it is
// (name, IDs, callsigns, boot text), the Radio tab's other settings, the key assignment and the rest (the DMR ID database
// is separate: transport.js writes it on request). A part that isn't sent goes out as the radio's own bytes, so a plan, a
// write and a verify need to know nothing of parts.

import { CodeplugImage, EDITOR_REGIONS, SETTINGS_AREA } from "../codeplug/image.js";
import { GENERAL, GENERAL_SIZE, BOOT_TEXT, LUCZ, decodeGeneral, encodeGeneral } from "../codeplug/records.js";
import { SLOTS_AT, SLOTS } from "../codeplug/keys.js";
import { decodeArea, encodeArea, dedupe, getValue, setValue, deleteValue } from "../codeplug/kv.js";
import { KINDS } from "../codeplug/modes.js";
import { VFOS, writeRanges, NXDN_ONLY } from "../codeplug/transport.js";

export const PARTS = ["other", "identity", "radio", "keys"];

const ID_SIZE = 12;	// the general record's radio name and DMR ID

// Every byte of the regions that is in neither range list, outside the settings area, is the other data's
const RANGES = {
	identity: [[GENERAL, GENERAL + ID_SIZE], [BOOT_TEXT, BOOT_TEXT + 32]],
	radio: [[GENERAL + ID_SIZE, GENERAL + GENERAL_SIZE]],
	keys: [[SLOTS_AT, SLOTS_AT + 2 * SLOTS]],
};
// What the radio changes by itself as it is used: its VFOs and each zone's last channel. Sent with the other data,
// never a difference worth asking about
const LIVE = [VFOS, [LUCZ, LUCZ + 4 + 70]];
const SKIP = [...Object.values(RANGES).flat(), ...LIVE, SETTINGS_AREA];

// The settings area's keys (codeplug-settings.md 3): the number keys on Home, the Radio tab's settings and each mode's
// radio-wide record (its callsign or ID). A key this doesn't name is the other data's
const NUMBER_KEYS = 0x000A, MODE_RECORDS = 0x0A00;
export function partOfKey(key) {
	if (key === NUMBER_KEYS) return "keys";
	if (key >= 0x0001 && key <= 0x0009) return "radio";
	if (key >= MODE_RECORDS && key <= MODE_RECORDS + 0xFF) return "identity";
	return "other";
}

// The settings area's sector in an image's bytes
export const areaOf = (b) => b.subarray(SETTINGS_AREA[0], SETTINGS_AREA[1]);
const same = (a, b) => a.length === b.length && a.every((x, i) => x === b[i]);
const sameValue = (a, b) => a === b || (a != null && b != null && same(a, b));

function keysOf(bytes, part) {
	return dedupe(decodeArea(bytes).entries).filter((e) => partOfKey(e.key) === part).sort((x, y) => x.key - y.key);
}

// A part's contents as text, to tell whether it changed: any but the other data
export function partText(bytes, part) {
	return JSON.stringify([RANGES[part].map(([a, b]) => [...bytes.subarray(a, b)]), keysOf(bytes, part).map((e) => [e.key, [...e.value]])]);
}

// The changed-since texts of a codeplug's parts (partText), as it was loaded or last written
export const partTexts = (bytes) => Object.fromEntries(Object.keys(RANGES).map((part) => [part, partText(bytes, part)]));

// Whether a part differs between two images
export function partDiffers(a, b, part) {
	const x = keysOf(a, part), y = keysOf(b, part);
	if (x.length !== y.length || x.some((e, i) => e.key !== y[i].key || !same(e.value, y[i].value))) return true;
	if (part !== "other") return RANGES[part].some(([from, to]) => !same(a.subarray(from, to), b.subarray(from, to)));
	for (const [from, to] of writeRanges()) {
		for (let i = from; i < to; i++) {
			const skip = SKIP.find(([p, q]) => i >= p && i < q);
			if (skip) i = skip[1] - 1;
			else if (a[i] !== b[i]) return true;
		}
	}
	return false;
}

// The settings area with file's keys of the parts sent and have's of the others, as a sector. Throws RangeError when
// they don't fit together
function mergeArea(file, have, sent) {
	const f = decodeArea(file), h = decodeArea(have);
	if (h.state === "newer" || f.state !== "valid" || PARTS.every((p) => !sent[p])) return areaOf(have).slice();
	if (PARTS.every((p) => sent[p])) return areaOf(file).slice();
	const old = dedupe(h.entries), out = [];
	for (const e of old) {
		const value = sent[partOfKey(e.key)] ? getValue(f.entries, e.key) : e.value;
		if (value) out.push({ key: e.key, value });
	}
	for (const e of dedupe(f.entries)) {
		if (sent[partOfKey(e.key)] && !old.some((x) => x.key === e.key)) out.push(e);
	}
	if (out.length === old.length && out.every((e, i) => e.key === old[i].key && sameValue(e.value, old[i].value))) return areaOf(have).slice();
	return encodeArea(out, h.state === "valid" ? areaOf(have) : null);
}

// file with the parts not sent ({other, identity, radio, keys}: true to send) as have holds them. The ID database is file's
export function mergeParts(file, have, sent) {
	const area = mergeArea(file.bytes, have.bytes, sent);
	const out = file.clone();
	if (!sent.other) copyRegions(out, have);
	for (const part of Object.keys(RANGES)) {
		const src = sent[part] ? file : have;
		for (const [a, b] of RANGES[part]) out.bytes.set(src.bytes.subarray(a, b), a);
	}
	areaOf(out.bytes).set(area);
	return out;
}

// The settings-area baseline after a write (kv.js areaForWrite's base): the keys sent are the codeplug's, the others
// the old baseline's, so an edit not sent still counts as one
export function areaAfter(own, base, sent) {
	const out = CodeplugImage.blank();
	const keys = [...dedupe(decodeArea(own.bytes).entries).filter((e) => sent[partOfKey(e.key)]),
		...dedupe(decodeArea(base.bytes).entries).filter((e) => !sent[partOfKey(e.key)])];
	try {
		areaOf(out.bytes).set(encodeArea(keys));
	} catch {
		return base;	// too much for one area: the old one, against which what was sent only counts as an edit again
	}
	return out;
}

// --- Whose radio it is ---

// The area's entries with from's identity keys, written into file's area. Throws RangeError when they don't fit
function putIdentityKeys(file, entries) {
	const f = decodeArea(file.bytes);
	const out = dedupe(f.entries).filter((e) => partOfKey(e.key) !== "identity");
	areaOf(file.bytes).set(encodeArea([...out, ...entries], f.state === "valid" ? areaOf(file.bytes) : null));
}

// file's identity keys made own's: areaForWrite keeps the radio's where the codeplug's weren't edited, which would put
// one person's callsign beside another's name. A codeplug with no area of its own has no such keys: the radio's go
export function ownIdentity(file, own) {
	if (decodeArea(own.bytes).state !== "newer" && decodeArea(file.bytes).state === "valid" && partDiffers(file.bytes, own.bytes, "identity"))
		putIdentityKeys(file, keysOf(own.bytes, "identity"));
}

// The modes of a radio with these features that have a callsign or ID of their own
export function identityKinds(features) {
	const have = String(features ?? "").split(",");
	return KINDS.filter((k) => k.module.settings && have.includes(k.feature));
}

// A radio's identity as the form for one write holds it: {general, modes: {kind id: its record's fields}}
export function personOf(bytes, kinds) {
	const { radioName, dmrId, bootLine1, bootLine2 } = decodeGeneral(bytes), { entries } = decodeArea(bytes);
	return { general: { radioName, dmrId, bootLine1, bootLine2 },
		modes: Object.fromEntries(kinds.map((k) => [k.id, k.module.settings.decode(getValue(entries, MODE_RECORDS + k.id))])) };
}

// file with a person's identity, for one write: have's (the radio's) with what person changes. A mode the form doesn't
// show keeps what the radio has
export function withPerson(file, have, person) {
	const out = file.clone(), area = decodeArea(have.bytes);
	for (const [a, b] of RANGES.identity) out.bytes.set(have.bytes.subarray(a, b), a);
	encodeGeneral({ ...decodeGeneral(out.bytes), ...person.general }, out.bytes);
	if (area.state === "newer") return out;
	// what can't be read of file's area isn't sent (mergeArea): the radio's own is the rest then
	if (decodeArea(out.bytes).state !== "valid") areaOf(out.bytes).set(areaOf(have.bytes));
	let keys = keysOf(have.bytes, "identity");
	for (const [id, fields] of Object.entries(person.modes)) {
		const st = KINDS.find((k) => k.id === Number(id)).module.settings;
		const key = MODE_RECORDS + Number(id), prev = getValue(keys, key);
		if (JSON.stringify(st.decode(prev)) === JSON.stringify(fields)) continue;
		const v = st.encode(fields, prev);
		keys = v ? setValue(keys, key, v) : deleteValue(keys, key);
	}
	putIdentityKeys(out, keys);
	return out;
}

// The codeplug's regions of one image into another
export function copyRegions(to, from) {
	for (const [a, b] of EDITOR_REGIONS) to.bytes.set(from.bytes.subarray(a, b), a);
}

// How each part stands before a write: {other, identity, radio, keys: {differs, changed, start}}. changed: since it was loaded
// or last written (base: partTexts then, null when unknown). start: the box starts ticked. The identity also
// does when the radio has no DMR ID of its own, or no name and the codeplug's ID isn't another
export function partsState(file, own, have, base) {
	const out = {};
	for (const part of PARTS) {
		const differs = partDiffers(file.bytes, have.bytes, part);
		const changed = part === "other" || !base || partText(own.bytes, part) !== base[part];
		out[part] = { differs, changed, start: differs && changed };
	}
	const r = decodeGeneral(have.bytes), g = decodeGeneral(file.bytes);
	if (out.identity.differs && ((!r.dmrId && g.dmrId) || (!r.radioName && g.radioName && (!g.dmrId || g.dmrId === r.dmrId)))) out.identity.start = true;
	return out;
}

// The ID database's box: header: the codeplug's (null: it has none), nxdn: its NXDN ID directory's (nxdnid.js; it goes
// with the database), known: the radio's is known to be the one last read or written, changed: edited or removed here,
// skipped: a read left it on the radio.
// state: "same", "unknown", "changed", "erase", "unread" or "none". edits: what changed here ({dmr, nxdn}); nxdnOnly:
// the box would send the NXDN callsigns alone (iddbScope), so the radio's DMR database stays whatever it is
export function iddbState({ header, nxdn = null, known, changed, skipped, edits = null }) {
	const any = header || nxdn;
	// a read that skipped the DMR database: the NXDN callsigns it read alone are the radio's own, nothing to send
	const state = !changed && skipped && !header ? "unread"
		: any ? (changed ? "changed" : known ? "same" : "unknown") : changed ? "erase" : skipped ? "unread" : "none";
	const nxdnOnly = !!edits && !edits.dmr && (edits.nxdn || !header);
	return { state, offered: ["unknown", "changed", "erase"].includes(state), start: changed, nxdnOnly };
}

// What the ID database box sends (nxdn-iddb.md 5.3). iddb: the box is ticked; edits: {dmr, nxdn}, what was changed here
// since the radio was read or written (or the codeplug opened); live: the DMR database's header bytes the radio holds
// now (read just before), want: the codeplug's; known: the radio's database is the one last read or written; dmr: the
// codeplug holds a DMR database; skipped: the last read left the radio's DMR database unread. {scope: false, true
// (the database and the directory whole) or "nxdn" (the directory alone), ask, refuse}:
// - a DMR edit is a full replacement, as before; so is a ticked box with no edit when the codeplug has a DMR database
//   of its own (it sends that database as it is);
// - otherwise the radio's DMR database is never written. The directory alone goes after the radio's DMR header when it
//   is the codeplug's, when the codeplug has none of its own (a blank codeplug, a file with NXDN callsigns only, a read
//   that skipped it): the editor then places the callsigns after the radio's DMR database as read just now, whatever
//   it holds, and writes no byte of it;
// - a codeplug opened from a file with a DMR database of its own may replace the radio's whole (ask "replace"). One
//   whose DMR database is the radio's as read earlier (the radio changed since) is refused: the codeplug no longer
//   says what the radio holds
export function iddbScope({ iddb, edits, live, want, known, dmr, skipped = false }) {
	if (!iddb) return { scope: false, ask: null, refuse: null };
	if (edits.dmr || (!edits.nxdn && dmr)) return { scope: true, ask: null, refuse: null };
	const same = !!live && !!want && live.length === want.length && live.every((x, i) => x === want[i]);
	if (same) return { scope: NXDN_ONLY, ask: null, refuse: null };
	if (!dmr && (skipped || !known)) return { scope: NXDN_ONLY, ask: null, refuse: null };
	if (known) return { scope: NXDN_ONLY, ask: null, refuse: "nxdn_dmr_changed" };
	return { scope: true, ask: "replace", refuse: null };
}
