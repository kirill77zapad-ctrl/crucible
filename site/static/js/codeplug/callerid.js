// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Caller ID planning (docs/spec/nxdn-iddb.md 6): the DMR ID database and the NXDN ID directory share one room, and DMR
// takes full priority. The NXDN source (the callsigns the user imported, kept whole in the codeplug's draft) is kept
// apart from its projection: the directory as it is placed after one DMR database in one radio's room. Every change to
// either (an NXDN import, a DMR import, conversion, cut or removal, a write to a smaller radio) is planned here first,
// on the exact bytes that would result, so the editor can show what fits and what is left out before anything changes.
// Nothing in here touches a model or a radio.

import * as nxdn from "./nxdnid.js";

// The NXDN source of a model: the full list the user imported ({units, name, cap}), or, for a codeplug opened from a
// file, a draft from before sources were kept, or a read, the directory its image holds. cap: the most units the user
// approved placing (null: all of them; 0: DMR only)
export function sourceOf(m) {
	if (m?.nxdnSource?.units) return m.nxdnSource;
	const units = nxdn.read(m?.base?.bytes ?? new Uint8Array(0))?.units ?? [];
	return { units, name: null, cap: null };
}

// A source as a draft or an undo step stores it, checked: units sorted, unique, valid; null for anything else
export function cleanSource(s) {
	if (!s || !Array.isArray(s.units)) return null;
	const seen = new Set(), units = [];
	for (const u of s.units) {
		const id = Number(u?.id), call = String(u?.call ?? "");
		if (!Number.isInteger(id) || id < 1 || id > nxdn.UNIT_MAX || seen.has(id)) return null;
		if (!call || call.length > nxdn.CALL_MAX || !/^[A-Z0-9][A-Z0-9/-]*$/.test(call)) return null;
		seen.add(id);
		units.push({ id, call });
	}
	units.sort((a, b) => a.id - b.id);
	const cap = s.cap === null || s.cap === undefined ? null : Number.isInteger(s.cap) && s.cap >= 0 ? s.cap : null;
	return { units, name: typeof s.name === "string" ? s.name.slice(0, 200) : null, cap };
}

// How many units of a sorted list fit in avail bytes of records (after the header page): the longest prefix whose
// records, at the width of its own longest callsign, fit. The width only grows with the prefix, so the size does too
export function fitCount(units, avail) {
	let lo = 0, hi = units.length;
	const fits = (n) => !n || n * (2 + widthOf(units, n)) <= avail;
	if (avail < 0) return 0;
	while (lo < hi) {
		const mid = Math.ceil((lo + hi) / 2);
		if (fits(mid)) lo = mid;
		else hi = mid - 1;
	}
	return lo;
}

const widthOf = (units, n) => {
	let w = 1;
	for (let i = 0; i < n; i++) if (units[i].call.length > w) w = units[i].call.length;
	return w;
};

// The NXDN projection of a source after the DMR database in bytes (an image's: only its DMR header is read), before end
// (the radio's room as an image address). The kept units are the lowest IDs that fit, up to the source's cap, so the
// same source, DMR database and room always give the same directory. Returns
// {place, start, room, dmr, want, kept, excluded, capped, width, bytes, total, fits, reduced}:
// - place: false when the DMR database's end can't be told (format n, a header the editor can't read): nothing goes
// - want: the units the source asks for (its cap applied); kept: those that fit; excluded: the rest of the source
// - capped: the source's units the cap leaves out by the user's choice (not for room)
// - reduced: kept is fewer than want: a reduction the user must approve before it is planned into anything
export function project(bytes, source, end = Infinity) {
	const units = source?.units ?? [];
	const cap = source?.cap ?? null;
	const want = cap === null ? units.length : Math.min(cap, units.length);
	const room = nxdn.space(end);
	const start = nxdn.start(bytes);
	const dmr = nxdn.dmrEnd(bytes);
	if (start === null) {
		return { place: false, start, room, dmr, want, kept: [], excluded: units.slice(), capped: units.length - want, width: 0, bytes: 0,
			total: null, fits: false, reduced: want > 0 };
	}
	// the header page, then the records: none at all when not even the header page fits
	const avail = room - start - nxdn.PAGE;
	const n = avail < 0 ? 0 : fitCount(units.slice(0, want), avail);
	const kept = units.slice(0, n);
	const width = n ? widthOf(kept, n) : 0;
	const size = n ? nxdn.PAGE + n * (2 + width) : 0;
	return { place: true, start, room, dmr: dmr ?? 0, want, kept, excluded: units.slice(n), capped: units.length - want, width, bytes: size,
		total: n ? start + size : dmr ?? 0, fits: n === want, reduced: n < want };
}

// The projection written into image (whose DMR database is final): the kept units placed after it, or the header
// erased where the radio would look when none are kept. The erase is skipped when that place lies past the room: the
// radio doesn't look there. Returns the directory's {count, bytes}
export function apply(image, proj, end = Infinity) {
	if (!proj.place) return { count: 0, bytes: 0 };
	if (!proj.kept.length) {
		const at = nxdn.headAddr(image.bytes);
		if (at !== null && nxdn.space(end) >= proj.start + nxdn.HEADER) nxdn.erase(image);
		return { count: 0, bytes: 0 };
	}
	const r = nxdn.place(image, proj.kept, end);
	return { count: r.count, bytes: r.bytes };
}

// What a projection does to the directory the radio (or the codeplug) holds now: {lost, changed, added, same}.
// installed: its units, or null when only its count is known (then lost and changed can't be told)
export function against(installed, kept) {
	if (!installed) return { lost: null, changed: null, added: null, same: null };
	const now = new Map(installed.map((u) => [u.id, u.call]));
	const next = new Map(kept.map((u) => [u.id, u.call]));
	const lost = installed.filter((u) => !next.has(u.id)).map((u) => u.id);
	const changed = kept.filter((u) => now.has(u.id) && now.get(u.id) !== u.call).map((u) => u.id);
	const added = kept.filter((u) => !now.has(u.id)).map((u) => u.id);
	return { lost, changed, added, same: !lost.length && !changed.length && !added.length };
}

// The full source as RadioID's nxdn.csv columns, so it can be saved and imported again (parseCsv reads it back)
export function toCsv(units) {
	return "RADIO_ID,CALLSIGN\r\n" + units.map((u) => `${u.id},${u.call}`).join("\r\n") + (units.length ? "\r\n" : "");
}

// A short list of IDs for a preview: the first few, and how many more
export function idList(ids, shown = 12) {
	if (!ids?.length) return "";
	const head = ids.slice(0, shown).join(", ");
	return ids.length > shown ? `${head} (+${ids.length - shown})` : head;
}
