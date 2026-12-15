// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// What a contacts source's users become in a codeplug: the DMR ID database, or private-call contacts. Both work on the
// editing model (model.js); the database is written into a new image that replaces the model's base, so undo can put
// the old one back.

import * as iddb from "../iddb.js";
import * as nxdn from "../nxdnid.js";
import { sourceOf, project, apply } from "../callerid.js";
import { LIMITS } from "../records.js";
import { newContact } from "../model.js";
import { format } from "./radioid.js";
import { foldLetters } from "../fields.js";

// The room for the ID database: a radio's codeplug end as an image address (radios.json codeplug {base, end})
export function iddbEnd(radio) {
	const cp = radio?.codeplug;
	return cp && cp.end > cp.base ? cp.end - cp.base : Infinity;
}

// The ID database's size for these records ([{id, text}]) and how many fit before end. Format N: textLen characters
// each; format C (iddb-compact.md): measured by laying the records out, so its size depends on the names
export function iddbSize(records, textLen, end, fmt = "N") {
	if (fmt === "C") return iddb.estimateCompact(records, end);
	const rec = iddb.recordSize(textLen);
	const fit = iddb.capacity(rec, end);
	return { rec, bytes: iddb.HEADER + Math.min(records.length, fit) * rec, fit };
}

// The records a database of these users holds
export function iddbRecords(users, { template, upper = false, textLen = 32 }) {
	return users.map((u) => ({ id: u.id, text: format(u, template, { upper, max: textLen }) }));
}

// The DMR changes as plans (planIddb's op): each on a copy of the image. The NXDN projection after them is planned
// with them, so a change that leaves fewer NXDN callsigns room is shown and approved first (commitIddb)

// The ID database replaced with these users, in format fmt ("C" for a radio that reads it, iddb-compact.md 6)
export const importOp = (users, { template, upper = false, textLen = 32, end = Infinity, fmt = "N" }) => (img) =>
	iddb.write(img, iddbRecords(users, { template, upper, textLen }), { format: fmt, textLen, end });

// The ID database written again in format fmt: null when there is none or it is in that format already
export const convertOp = (fmt, end = Infinity) => (img) => iddb.convert(img, fmt, { end });

// The ID database cut to the records that fit before end, in its own format, each text as long as the longest needs
// (as convert() does): null when there is none, it fits already, or read() can't give its records back (format n,
// other programs' formats): those can only be removed
export const fitOp = (end) => (img) => {
	const h = iddb.readHeader(img.bytes);
	if (!h || (h.format !== "N" && h.format !== "C") || iddb.extent(img.bytes) <= end) return null;
	const records = iddb.read(img.bytes);
	const longest = records.reduce((n, r) => Math.max(n, r.text.length), 0);
	const textLen = iddb.TEXT_LENGTHS.find((n) => n >= longest) || iddb.TEXT_MAX;
	return iddb.write(img, records, { format: h.format, textLen, end, fresh: true });
};

// No DMR ID database: its header erased. The NXDN callsigns move to page 1
export const eraseOp = () => (img) => {
	iddb.erase(img);
	return {};
};

// The same changes made at once, for callers with no NXDN callsigns to weigh (choice: the answer to a reduction, as
// commitIddb takes it). Each returns commitIddb's answer, or null for nothing to do
const run = (m, op, end, choice) => {
	const p = planIddb(m, op, end);
	return p ? commitIddb(m, p, choice) : null;
};
export const writeIddb = (m, users, opts) => run(m, importOp(users, opts), opts.end ?? Infinity, opts.choice ?? null);
export const convertIddb = (m, fmt, end = Infinity, choice = null) => run(m, convertOp(fmt, end), end, choice);
export const fitIddb = (m, end, choice = null) => run(m, fitOp(end), end, choice);

// The model's NXDN ID directory replaced with these units (nxdnid.js parseCsv's), after its DMR ID database: place()'s
// answer. Throws (nxdn_no_room, nxdn_no_place) with the model unchanged when it doesn't fit before end. The directory
// is then the model's source too
export function writeNxdn(m, units, end = Infinity) {
	const img = m.base.clone();
	const res = nxdn.place(img, units, end);
	m.base = img;
	m.nxdnSource = null;
	return res;
}

// No NXDN callsigns: the directory and its source gone. The DMR ID database stays
export function eraseNxdn(m) {
	const img = m.base.clone();
	nxdn.erase(img);
	m.base = img;
	m.nxdnSource = null;
}

// --- Caller ID plans (callerid.js, nxdn-iddb.md 6): planned on a copy, shown, then committed exactly ---

// The source with the user's answer to a reduction: "subset" keeps the units the plan kept (its cap), "dmr_only"
// places none; the full list stays either way
const chosen = (source, proj, choice) => (choice === "dmr_only" ? { ...source, cap: 0 }
	: choice === "subset" ? { ...source, cap: proj.kept.length } : source);

function commit(m, p, img, choice) {
	if (m.base !== p.base) throw new Error("plan_stale");
	if (p.proj.reduced && !choice) throw new Error("nxdn_reduce_unapproved");
	const source = chosen(p.source, p.proj, choice);
	const proj = choice ? project(p.measure ?? img.bytes, source, p.end) : p.proj;
	const r = apply(img, proj, p.end);
	m.base = img;
	m.iddb = iddb.readHeader(img.bytes);
	m.nxdnSource = source.units.length ? source : null;
	return { nxdn: r.count, excluded: proj.excluded.length };
}

// A change of the DMR ID database (op(image) makes it on a copy and returns its answer, or null for nothing to do)
// planned with the NXDN projection after it: {base, img, res, source, proj, end}, or null. Nothing changes yet
export function planIddb(m, op, end = Infinity) {
	const img = m.base.clone();
	const res = op(img);
	if (res === null || res === undefined) return null;
	return { base: m.base, img, res, source: sourceOf(m), proj: project(img.bytes, sourceOf(m), end), end };
}

// The planned DMR change made: the DMR database as planned, the NXDN projection after it. choice: the user's answer
// when the plan reduces the NXDN callsigns placed ("subset" or "dmr_only"); without one a reduction throws, and a plan
// made on another image than the model's now throws (plan_stale). Returns op's answer with nxdn (units placed) and
// excluded (the source's units left out)
export function commitIddb(m, p, choice = null) {
	const { nxdnDropped, ...res } = p.res;
	return { ...res, ...commit(m, p, p.img.clone(), choice) };
}

// NXDN callsigns from a source ({units, name, cap}) planned after the model's DMR ID database, in the room before end:
// {base, source, proj, end, measure}. measure: the bytes whose DMR header the room is measured after, when it isn't the
// model's (a read that skipped the radio's DMR database: its header as the radio holds it, nxdn-iddb.md 6.1); the
// callsigns kept are still placed in the model after its own. Nothing changes yet
export function planNxdn(m, source, end = Infinity, measure = null) {
	const s = { units: source.units, name: source.name ?? null, cap: source.cap ?? null };
	return { base: m.base, source: s, proj: project(measure ?? m.base.bytes, s, end), end, measure };
}

// The planned NXDN callsigns placed (commitIddb's rules): {nxdn, excluded}
export function commitNxdn(m, p, choice = null) {
	return commit(m, p, m.base.clone(), choice);
}

export function eraseIddb(m, end = Infinity) {
	run(m, eraseOp(), end, null);
}

// Names are stored in Latin-1: other characters lose their accents (Ł -> L) or are dropped
function latin1(s) {
	return [...s].map((c) => (c.charCodeAt(0) < 0x100 ? c : foldLetters(c))).map((c) => (c.charCodeAt(0) < 0x100 ? c : c.normalize("NFD").replace(/[^\u0000-\u00FF]/g, ""))).join("").replace(/\s+/g, " ").trim();
}

// Add users as private-call contacts. A user whose ID is already a private contact is skipped; when the contact list
// fills, the rest are left out. Returns {added, existing, full}
export function addContacts(m, users, { template, upper = false }) {
	const have = new Set(m.contacts.filter((c) => c.type === "private").map((c) => c.id));
	let added = 0, existing = 0, full = 0;
	for (const u of users) {
		if (have.has(u.id)) {
			existing++;
			continue;
		}
		if (m.contacts.length >= LIMITS.contacts) {
			full++;
			continue;
		}
		const name = latin1(format(u, template, { upper })).slice(0, LIMITS.name).trim() || u.call;
		m.contacts.push(newContact({ name, id: u.id, type: "private" }));
		have.add(u.id);
		added++;
	}
	return { added, existing, full };
}
