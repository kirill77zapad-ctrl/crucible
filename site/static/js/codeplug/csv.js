// SPDX-License-Identifier: MIT AND GPL-3.0-or-later
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 lyra XE1POC
// Copyright (c) 2026 David Behnke
// Codeplug tables as CSV (RFC 4180): one file per table, a header row of fixed English names, references by name
// (a channel's contact, a zone's channels). Import matches rows to the records already there by number, then by
// name, so references from other tables follow an edited record; records missing from the file are removed and
// their references cleared. A file may hold only some columns: the others keep their values. Problems come back as
// {row, column, code, params}, and the page words them.

import { parseFreq, parseTone, mhz } from "./fields.js";
import { LIMITS, POWER_NAMES, CALL_TYPES, SQUELCH_OPEN, validDtmf } from "./records.js";
import { newChannel, newContact, remove, assignNumbers } from "./model.js";
import { KINDS, kindRow } from "./modes.js";
import { setKind } from "./channelmodes.js";
import { VOICES as YSF_VOICES } from "./mode_ysf.js";
import { RAN_MAX } from "./mode_nxdn.js";
import { CAN_MAX as M17_CAN_MAX, destOk as m17DestOk } from "./mode_m17.js";
import { packField as dstarPack } from "./mode_dstar.js";
import { p25Kind, nacAllowed, nacText, txNacDefault } from "./mode_p25.js";

// --- RFC 4180 ---

// Rows of fields. The delimiter is the first of , ; or tab found outside quotes in the first line (Excel writes ;
// in locales with a decimal comma). A leading byte order mark is dropped; blank lines are skipped.
export function parse(text) {
	text = String(text).replace(/^﻿/, "");
	const delim = sniff(text);
	const rows = [];
	let row = [], field = "", quoted = false, i = 0, any = false;
	const endField = () => {
		row.push(field);
		field = "";
	};
	const endRow = () => {
		endField();
		if (row.length > 1 || row[0] !== "" || any) rows.push(row);
		row = [];
		any = false;
	};
	while (i < text.length) {
		const c = text[i];
		if (quoted) {
			if (c === '"') {
				if (text[i + 1] === '"') {
					field += '"';
					i++;
				} else quoted = false;
			} else field += c;
		} else if (c === '"' && field === "") {
			quoted = true;
			any = true;
		} else if (c === delim) endField();
		else if (c === "\r" || c === "\n") {
			if (c === "\r" && text[i + 1] === "\n") i++;
			endRow();
		} else field += c;
		i++;
	}
	if (field !== "" || row.length || any) endRow();
	return rows;
}

function sniff(text) {
	let quoted = false;
	for (const c of text) {
		if (c === '"') quoted = !quoted;
		else if (!quoted && (c === "," || c === ";" || c === "\t")) return c;
		else if (!quoted && (c === "\n" || c === "\r")) break;
	}
	return ",";
}

export function stringify(rows) {
	const cell = (v) => {
		const s = v == null ? "" : String(v);
		return /[",\r\n]|^\s|\s$/.test(s) ? `"${s.replace(/"/g, '""')}"` : s;
	};
	return rows.map((r) => r.map(cell).join(",")).join("\r\n") + "\r\n";
}

// --- Values ---

const YES = new Set(["yes", "y", "true", "1", "on", "x"]);
const NO = new Set(["no", "n", "false", "0", "off", ""]);

class Bad extends Error {
	constructor(code, params = {}) {
		super(code);
		Object.assign(this, { code, params });
	}
}

const asBool = (s) => {
	const v = s.trim().toLowerCase();
	if (YES.has(v)) return true;
	if (NO.has(v)) return false;
	throw new Bad("bad_bool");
};
const yesNo = (v) => (v ? "Yes" : "No");
// An FM channel's signaling ID (open-firmware-cps.md 7.3.3.2): its type, when it is sent, and the MDC-1200 unit ID in hex
const hasAni = (r) => r.mode === "fm" && !r.kind && !!r.aniType;
const ANI_TYPE_WORDS = { none: 0, off: 0, "mdc-1200": 1, mdc1200: 1, mdc: 1 };
const ANI_SEND_WORDS = { off: 0, none: 0, start: 1, pre: 1, end: 2, post: 2, both: 3 };
const ANI_SEND_TEXT = ["Off", "Start", "End", "Both"];
const asWordOf = (words) => (s) => {
	if (s.trim() === "") return 0;	// a channel without the ID: its cells are blank
	const n = words[s.trim().toLowerCase()];
	if (n === undefined) throw new Bad("bad_value", { value: s.trim(), allowed: Object.keys(words).join(", ") });
	return n;
};
const asMdcId = (s) => {
	s = s.trim();
	if (s === "") return 0;
	if (!/^(0x)?[0-9a-f]+$/i.test(s)) throw new Bad("bad_value", { value: s, allowed: "0001-FFFF" });
	const n = parseInt(s.replace(/^0x/i, ""), 16);
	if (n > 0xFFFF) throw new Bad("range", { min: 0, max: "FFFF" });
	return n;
};

const asInt = (lo, hi, blank) => (s) => {
	s = s.trim();
	if (s === "" && blank !== undefined) return blank;
	const n = Number(s);
	if (!Number.isInteger(n) || n < lo || n > hi) throw new Bad("range", { min: lo, max: hi });
	return n;
};

const asNum = (lo, hi) => (s) => {
	s = s.trim().replace(",", ".");
	if (s === "") return 0;
	const n = Number(s);
	if (!Number.isFinite(n) || n < lo || n > hi) throw new Bad("range", { min: lo, max: hi });
	return n;
};

const asName = (max, required = true) => (s) => {
	s = s.trim();
	if (required && !s) throw new Bad("no_name");
	if (s.length > max) throw new Bad("too_long", { max });
	return s;
};

const asFreq = (blank) => (s) => {
	if (blank !== undefined && !s.trim()) return blank;
	const hz = parseFreq(s.trim().replace(",", "."));
	if (hz === null) throw new Bad("bad_freq");
	return hz;
};

const asTone = (s) => {
	const v = parseTone(s.trim().replace(",", "."));
	if (v === null) throw new Bad("bad_tone");
	return v;
};

const asId = (s) => {
	s = s.trim();
	if (s === "" || s === "0") return 0;
	const n = Number(s);
	if (!Number.isInteger(n) || n < 1 || n > 0xFFFFFF) throw new Bad("id_range");
	return n;
};

// One of a few words (case-insensitive), or a number in range; a blank cell is the default
const asWord = (words, dflt, lo, hi) => (s) => {
	const v = s.trim().toLowerCase();
	if (!v) return dflt;
	for (const [k, w] of Object.entries(words)) if (w.toLowerCase() === v) return isNaN(Number(k)) ? k : Number(k);
	if (lo !== undefined && /^\d+$/.test(v) && Number(v) >= lo && Number(v) <= hi) return Number(v);
	throw new Bad("bad_value", { value: s.trim(), allowed: Object.values(words).join(", ") });
};

const POWER = { ...POWER_NAMES };
const powerText = (n) => POWER_NAMES[n] || String(n);
const MODES = { fm: "FM", dmr: "DMR" };
const YSF = 103, M17 = 7, DSTAR = 9;
const P25 = p25Kind.id;
const isP25 = (r) => r.kind === P25 && r.params && !r.opaque;
export const encryptedP25 = (r) => isP25(r) && !!r.params.encrypted;
const rxOnly = (r) => r.kind ? !r.tagTx : r.rxOnly;
function setRxOnly(r, value) {
	if (r.kind) r.tagTx = !value;
	else r.rxOnly = value;
}
// A file's other words for a mode (the fork and other tools write C4FM for YSF)
const MODE_WORDS = { c4fm: YSF, fusion: YSF, analog: "fm", digital: "dmr" };

// The Mode column: FM, DMR, or the channel's kind by its short name (P25, NXDN, M17, YSF, T3, P25T, AES), so a file read back
// keeps each channel's mode. A file can make a channel YSF, P25 or NXDN (kinds that need no system: optionalSystem or
// none); a kind that needs a system (the trunked ones) only stays what it was
// A kind this editor doesn't know, or another editor's channel (opaque), is "?" and its number: read back, it stays
const modeText = (r) => (r.kind ? (r.opaque || !kindRow(r.kind) ? `? ${r.kind}` : kindRow(r.kind).short) : MODES[r.mode]);
function modeSet(r, s, m) {
	const v = s.trim().toLowerCase();
	if (!v || v === modeText(r).toLowerCase()) return;
	const plain = Object.keys(MODES).find((k) => MODES[k].toLowerCase() === v) ?? (typeof MODE_WORDS[v] === "string" ? MODE_WORDS[v] : null);
	if (plain) {
		if (encryptedP25(r)) r.tagTx = false;
		if (r.kind) setKind(m, r, 0, plain);
		r.mode = plain;
		return;
	}
	const row = KINDS.find((k) => k.short.toLowerCase() === v || k.token.toLowerCase() === v) ?? (MODE_WORDS[v] ? kindRow(MODE_WORDS[v]) : null);
	const allowed = [...Object.values(MODES), ...KINDS.filter((k) => !needsSystem(k)).map((k) => k.short)].join(", ");
	if (!row) throw new Bad("bad_value", { value: s.trim(), allowed });
	if (r.kind === row.id) return;
	if (needsSystem(row)) throw new Bad("mode_system", { mode: row.short });
	if (encryptedP25(r)) r.tagTx = false;
	setKind(m, r, row.id);
}
const needsSystem = (k) => !!k.module.systemType && !k.module.optionalSystem;

// A column of a kind's field: the channel's field, blank on other channels; a value on another channel is a problem
// (notCode), the row kept. A blank cell leaves the field as it was, or with blank(params) sets what blank means.
// late: set after the row's other cells (a field whose blank or meaning follows another's)
const kindCol = (kind, notCode) => (header, aliases, get, put, { blank = null, late = false } = {}) => ({
	header, aliases, key: `k${kind}.${header}`, late,
	get: (r) => (r.kind === kind && r.params && !r.opaque ? get(r.params) : ""),
	set: (r, s, m, bad) => {
		const mine = r.kind === kind && r.params && !r.opaque;
		if (!s.trim() && !(blank && mine)) return;
		if (!mine) {
			bad(new Bad(notCode, { mode: kindRow(kind).short }));
			return;
		}
		// a copy: the row's record is a shallow copy of the channel, and a skipped row must leave it as it was
		r.params = { ...r.params };
		if (s.trim()) put(r.params, s, bad);
		else blank(r.params);
	},
});
const NXDN = 4;
const ysfCol = kindCol(YSF, "not_ysf"), m17Col = kindCol(M17, "not_m17"), nxdnCol = kindCol(NXDN, "not_mode");
const dstarCol = kindCol(DSTAR, "not_dstar");
const p25Col = kindCol(P25, "not_mode");
const TX_NAC = "TX NAC";
const TX_NAC_KEY = `k${P25}.${TX_NAC}`;
const asNac = (s, tx) => {
	const v = s.trim().replace(/^0x/i, "");
	const n = parseInt(v, 16);
	if (!/^[0-9a-f]{1,3}$/i.test(v) || !nacAllowed(n, tx)) {
		throw new Bad("bad_value", { value: s.trim(), allowed: tx ? "000–F7D, F80–FFF" : "000–F7E, F80–FFF" });
	}
	return n;
};
// A D-STAR route field as typed (mode_dstar.js packField): UR up to 8 of A-Z 0-9 / and space (CQCQCQ, E, U, REF001CL);
// RPT a callsign and its module (N0ABC B). Stored as typed; the editor packs it as the radio does on save
const asDstar = (ur) => (s) => {
	const v = s.trim().toUpperCase();
	if (dstarPack(v, ur) === null) throw new Bad(ur ? "dstar_ur" : "dstar_rpt");
	return ur && v === "CQCQCQ" ? "" : v;
};
// The TX RAN an NXDN channel sends when it leaves it unset: the RX RAN, RAN 1 when that is every RAN (mode_nxdn.js)
const nxdnTxDefault = (rx) => (rx !== 0 ? rx : 1);
const asRan = asInt(0, RAN_MAX);
const YSF_VOICE = { dn: "DN", vw: "VW", vd1: "V/D 1" };
// the FICH DT codes and the names other tools give each voice mode
const YSF_VOICE_WORDS = { 0: "vd1", 2: "dn", 3: "vw", vd1: "vd1", "vdmode1": "vd1", "v/d1": "vd1", "v/dmode1": "vd1", dn: "dn",
	"vd2": "dn", "v/d2": "dn", "vdmode2": "dn", "v/dmode2": "dn", vw: "vw", voicewide: "vw", "voicefr": "vw", fr: "vw" };
const asYsfVoice = (s) => {
	const v = YSF_VOICE_WORDS[s.trim().toLowerCase().replace(/[\s_-]/g, "")];
	if (!v || !YSF_VOICES.includes(v)) throw new Bad("bad_value", { value: s.trim(), allowed: Object.values(YSF_VOICE).join(", ") });
	return v;
};
const asNarrow = (s) => {
	const v = s.trim().toLowerCase();
	if (["narrow", "n", "nfm", "12.5", "1"].includes(v)) return true;
	if (["wide", "w", "wfm", "25", "0"].includes(v)) return false;
	throw new Bad("bad_value", { value: s.trim(), allowed: "Wide, Narrow" });
};
const asDgid = (s) => {
	const n = Number(s.trim());
	if (!Number.isInteger(n) || n < 0 || n > 99) throw new Bad("range", { min: 0, max: 99 });
	return n;
};
const asCan = (s) => {
	const n = Number(s.trim());
	if (!Number.isInteger(n) || n < 0 || n > M17_CAN_MAX) throw new Bad("range", { min: 0, max: M17_CAN_MAX });
	return n;
};
// blank, ALL or @ALL: BROADCAST
const asM17Dest = (s) => {
	const v = s.trim().toUpperCase();
	if (!m17DestOk(v)) throw new Bad("m17_dest");
	return v === "ALL" || v === "@ALL" ? "" : v;
};
const TYPES = Object.fromEntries(CALL_TYPES.map((k) => [k, k[0].toUpperCase() + k.slice(1)]));

// --- References by name ---

// A record's name in a file: its name, or "#n" when the name can't stand for it (another record has it, or it holds
// the member list separator or looks like "#n" itself)
function refText(x, list) {
	if (x == null) return "";
	if (typeof x === "number") return `#${x}`;
	const plain = !x.name.includes(SEP) && !/^#\d+$/.test(x.name.trim()) && list.filter((y) => y.name === x.name).length === 1;
	return plain || !x.number ? x.name : `#${x.number}`;
}

function findRef(text, list) {
	const s = text.trim();
	if (!s) return null;
	const num = /^#(\d+)$/.exec(s);
	if (num) {
		const n = Number(num[1]);
		const hit = list.find((x) => x.number === n);
		if (!hit) throw new Bad("unknown_ref", { name: s });
		return hit;
	}
	const hits = list.filter((x) => x.name === s);
	if (hits.length === 1) return hits[0];
	const loose = hits.length ? hits : list.filter((x) => x.name.toLowerCase() === s.toLowerCase());
	if (loose.length === 1) return loose[0];
	throw new Bad(loose.length ? "ambiguous_ref" : "unknown_ref", { name: s });
}

const SEP = "|";
const PRIO = Symbol("priorityZones");	// a channel row's Priority Zones, until the zones are read

// Apply the Priority Zones read so far (pending: channel -> zone names) to the model's zones
function applyPriority(m, pending) {
	for (const [ch, names] of pending) {
		for (const z of m.zones) {
			const want = names.includes(z.name) && z.channels.includes(ch);
			if (want) z.priority = ch;
			else if (z.priority === ch) z.priority = null;
		}
	}
}

function refsText(list, pool) {
	return list.map((x) => refText(x, pool)).join(SEP);
}

// Member lists: problems for the names that don't resolve, the rest kept
function findRefs(text, pool, max, bad) {
	const out = [];
	for (const part of text.split(SEP)) {
		if (!part.trim()) continue;
		try {
			out.push(findRef(part, pool));
		} catch (e) {
			bad(e);
		}
	}
	if (out.length > max) {
		bad(new Bad("too_many", { max, count: out.length }));
		out.length = max;
	}
	return out;
}

// --- Tables ---

// A column: header, other names a file may use, get(record, model) -> text, set(record, text, model, bad)
const c = (header, key, put, get = (r) => r[key] ?? "", aliases = []) => ({
	header, aliases, key,
	get,
	set: (r, s) => {
		r[key] = put(s);
	},
});

const ref = (header, key, table, aliases = []) => ({
	header, aliases, key,
	get: (r, m) => refText(r[key], m[table]),
	set: (r, s, m) => {
		r[key] = findRef(s, m[table]);
	},
});

const NUMBER = (max) => ({ header: "Number", aliases: ["No", "#", "Index"], key: "number", get: (r) => r.number ?? "", set: (r, s) => {
	r.number = asInt(1, max, null)(s);
} });

export const TABLES = {
	contacts: {
		file: "contacts.csv",
		columns: [
			NUMBER(LIMITS.contacts),
			c("Name", "name", asName(LIMITS.name), undefined, ["Contact Name", "Contact"]),
			c("ID", "id", asInt(1, 0xFFFFFF), undefined, ["DMR ID", "Call ID", "Radio ID", "TG", "Talkgroup"]),
			c("Call Type", "type", asWord(TYPES, "group"), (r) => TYPES[r.type], ["Type"]),
			c("Timeslot", "timeslot", asInt(0, 2, 0), (r) => r.timeslot || "", ["TS", "Timeslot Override"]),
		],
		create: () => newContact(),
		required: ["name", "id"],
	},
	rxLists: {
		file: "rx-group-lists.csv",
		columns: [
			NUMBER(LIMITS.rxLists),
			c("Name", "name", asName(LIMITS.name), undefined, ["Group List", "RX Group List"]),
			{ header: "Contacts", aliases: ["Members", "Talkgroups"], key: "contacts", get: (r, m) => refsText(r.contacts, m.contacts),
				set: (r, s, m, bad) => {
					r.contacts = findRefs(s, m.contacts, LIMITS.rxListContacts, bad);
				} },
		],
		create: () => ({ number: null, name: "", contacts: [] }),
		required: ["name", "contacts"],
	},
	dtmfContacts: {
		file: "dtmf-contacts.csv",
		columns: [
			NUMBER(LIMITS.dtmfContacts),
			c("Name", "name", asName(LIMITS.name)),
			c("Code", "code", (s) => {
				s = s.trim().toUpperCase();
				if (!validDtmf(s)) throw new Bad("bad_dtmf");
				return s;
			}, undefined, ["DTMF", "DTMF Code", "Number String"]),
		],
		create: () => ({ number: null, name: "", code: "" }),
		required: ["name", "code"],
	},
	aprs: {
		file: "aprs.csv",
		columns: [
			NUMBER(LIMITS.aprs),
			c("Name", "name", asName(LIMITS.aprsName)),
			c("SSID", "ssid", asInt(0, 15, 0)),
			c("Path 1", "path1", path, undefined, ["Path1"]),
			c("Path 2", "path2", path, undefined, ["Path2"]),
			c("Symbol Table", "symTable", (s) => char(s, "/")),
			c("Symbol", "symCode", (s) => char(s, ">"), undefined, ["Symbol Code"]),
			c("Comment", "comment", asName(LIMITS.aprsComment, false)),
			c("TX Frequency (MHz)", "txHz", asFreq(0), (r) => (r.txHz ? mhz(r.txHz) : ""), ["TX Frequency", "Frequency"]),
			c("300 Baud", "baud300", asBool, (r) => yesNo(r.baud300)),
			c("Fixed Position", "useFixed", asBool, (r) => yesNo(r.useFixed), ["Use Fixed Position"]),
			c("Latitude", "lat", asNum(-90, 90), (r) => coordText(r.lat)),
			c("Longitude", "lon", asNum(-180, 180), (r) => coordText(r.lon)),
			c("QSY", "qsy", asBool, (r) => yesNo(r.qsy)),
			c("Silent", "silent", asBool, (r) => yesNo(r.silent)),
			c("Ambiguity", "ambiguity", asInt(0, 4, 0), undefined, ["Position Ambiguity"]),
		],
		create: () => ({
			number: null, name: "", ssid: 0, lat: 0, lon: 0, path1: "", path2: "", symTable: "/", symCode: ">", comment: "",
			txHz: 0, baud300: false, useFixed: false, qsy: false, silent: false, ambiguity: 0,
		}),
		required: ["name"],
	},
	channels: {
		file: "channels.csv",
		columns: [
			NUMBER(LIMITS.channels),
			c("Name", "name", asName(LIMITS.name), undefined, ["Channel Name", "Channel"]),
			{ header: "Mode", aliases: ["Channel Mode", "Channel Type", "Type"], key: "mode", get: modeText, set: modeSet },
			c("RX Frequency (MHz)", "rxHz", asFreq(), (r) => mhz(r.rxHz), ["RX Frequency", "RX Freq", "Receive Frequency", "RX"]),
			c("TX Frequency (MHz)", "txHz", asFreq(), (r) => mhz(r.txHz), ["TX Frequency", "TX Freq", "Transmit Frequency", "TX"]),
			c("Power", "power", asWord(POWER, 0, 0, 10), (r) => powerText(r.power), ["TX Power"]),
			// the timeout rounds up to the 15 s steps the record stores, as the editor shows it
			c("Timeout (s)", "tot", (s) => Math.ceil(asInt(0, 3825, 0)(s) / 15) * 15, undefined, ["Timeout", "TOT"]),
			c("Bandwidth (kHz)", "bw", (s) => {
				const v = s.trim().replace(",", ".").replace(/\s*khz$/i, "");
				if (v === "" || v === "12.5") return 12.5;
				if (v === "25") return 25;
				throw new Bad("bad_value", { value: s.trim(), allowed: "12.5, 25" });
			}, undefined, ["Bandwidth", "BW"]),
			c("RX Tone", "rxTone", asTone, undefined, ["RX CTCSS/DCS", "Decode", "RX CTCSS"]),
			c("TX Tone", "txTone", asTone, undefined, ["TX CTCSS/DCS", "Encode", "TX CTCSS"]),
			c("Squelch", "squelch", asInt(0, SQUELCH_OPEN, 0)),
			c("Color Code", "colorCode", asInt(0, 15, 1), undefined, ["CC", "Colour Code"]),
			c("Timeslot", "timeslot", asInt(1, 2, 1), undefined, ["TS", "Time Slot", "Slot"]),
			ref("TX Contact", "contact", "contacts", ["Contact"]),
			ref("RX Group List", "rxList", "rxLists", ["Group List", "RX List"]),
			ref("APRS", "aprs", "aprs", ["APRS Configuration"]),
			c("DMR ID", "dmrId", asId, (r) => r.dmrId || "", ["Channel DMR ID"]),
			// a channel of a kind transmits by its tag (the record's bit is the safe stand-in), as the channel form shows it
			{ header: "RX Only", aliases: [], key: "rxOnly", get: (r) => yesNo(rxOnly(r) || encryptedP25(r)), set: (r, s) => {
				if (s.trim()) setRxOnly(r, asBool(s));
			} },
			c("All Skip", "allSkip", asBool, (r) => yesNo(r.allSkip), ["Scan Skip"]),
			c("Zone Skip", "zoneSkip", asBool, (r) => yesNo(r.zoneSkip)),
			// the zones whose scan watches this channel (radio-features.md 2). Read once the zones are in: a name of a
			// zone the channel is not in is ignored; without the column, no zone's priority changes
			{ header: "Priority Zones", aliases: ["Priority Zone"], key: "priorityZones",
				get: (r, m) => (m.zones ?? []).filter((z) => z.priority === r).map((z) => z.name).join(SEP),
				set: (r, s) => {
					r[PRIO] = s.split(SEP).map((x) => x.trim()).filter(Boolean);
				} },
			c("VOX", "vox", asBool, (r) => yesNo(r.vox)),
			c("Tone Burst", "toneBurst", asBool, (r) => yesNo(r.toneBurst), ["1750 Hz"]),
			c("No Beep", "noBeep", asBool, (r) => yesNo(r.noBeep)),
			c("No Eco", "noEco", asBool, (r) => yesNo(r.noEco)),
			c("DMO", "dmo", asBool, (r) => yesNo(r.dmo)),
			c("Accept Invalid CRC", "acceptBadCrc", asBool, (r) => yesNo(r.acceptBadCrc)),
			c("Roaming", "roam", asBool, (r) => yesNo(r.roam)),
			c("Talker Alias TS1", "aliasTs1", asInt(0, 3, 0)),
			c("Talker Alias TS2", "aliasTs2", asInt(0, 3, 0)),
			c("Use Location", "useLocation", asBool, (r) => yesNo(r.useLocation)),
			c("Latitude", "lat", asNum(-90, 90), (r) => coordText(r.lat)),
			c("Longitude", "lon", asNum(-180, 180), (r) => coordText(r.lon)),
			c("SFR", "sfr", asBool, (r) => yesNo(r.sfr)),
			c("SFR A", "sfrA", asInt(0, 255, 0)),
			c("SFR B", "sfrB", asInt(0, 255, 0)),
			c("ID Type", "aniType", asWordOf(ANI_TYPE_WORDS), (r) => (hasAni(r) ? "MDC-1200" : ""), ["Signaling", "PTT ID Type"]),
			c("Send ID", "aniSend", asWordOf(ANI_SEND_WORDS), (r) => (hasAni(r) ? ANI_SEND_TEXT[r.aniSend & 3] : ""), ["PTT ID"]),
			c("MDC ID", "aniId", asMdcId, (r) => (hasAni(r) ? r.aniId.toString(16).toUpperCase().padStart(4, "0") : ""), ["MDC-1200 ID", "MDC1200 ID"]),
			c("Decode ID", "aniDecode", asBool, (r) => (hasAni(r) ? yesNo(r.aniDecode) : ""), ["Decode IDs", "MDC Decode"]),
			ysfCol("YSF TX DG-ID", ["TX DG-ID", "DG-ID", "DGID"], (p) => p.txDgid, (p, s) => { p.txDgid = asDgid(s); }),
			ysfCol("YSF RX DG-ID", ["RX DG-ID"], (p) => p.rxDgid, (p, s) => { p.rxDgid = asDgid(s); }),
			ysfCol("YSF Voice Mode", ["YSF DT", "Data Type", "YSF Data Type", "Voice Mode"], (p) => YSF_VOICE[p.voice] ?? "DN",
				(p, s) => { p.voice = asYsfVoice(s); }),
			ysfCol("YSF Deviation", ["Deviation"], (p) => (p.narrow ? "Narrow" : "Wide"), (p, s) => { p.narrow = asNarrow(s); }),
			p25Col("RX NAC", ["P25 RX NAC"], (p) => nacText(p.rxNac), (p, s) => {
				const rx = asNac(s, false);
				// The native encoding stores equal-to-default TX as inherited.
				if (p.txNac === txNacDefault(p.rxNac)) p.txNac = txNacDefault(rx);
				p.rxNac = rx;
			}),
			p25Col(TX_NAC, ["P25 TX NAC"], (p) => nacText(p.txNac), (p, s) => { p.txNac = asNac(s, true); }, { late: true }),
			// the TX RAN follows a changed RX RAN when it was the RX RAN's default; a blank TX RAN is that default
			nxdnCol("NXDN RX RAN", ["RX RAN", "RAN"], (p) => p.rxRan, (p, s) => {
				const rx = asRan(s);
				if (p.txRan === nxdnTxDefault(p.rxRan)) p.txRan = nxdnTxDefault(rx);
				p.rxRan = rx;
			}),
			nxdnCol("NXDN TX RAN", ["TX RAN"], (p) => p.txRan, (p, s) => { p.txRan = asRan(s); },
				{ late: true, blank: (p) => { p.txRan = nxdnTxDefault(p.rxRan); } }),
			// the scrambler key the channel transmits with (blank: as it was); Scrambler TX No sends in the clear
			nxdnCol("NXDN Scrambler Key ID", ["Scrambler Key ID", "NXDN TX Key", "TX Key ID"], (p) => p.txKeyId ?? "",
				(p, s) => { p.txKeyId = asRan(s); }),
			nxdnCol("NXDN Scrambler TX", ["Scrambler TX", "NXDN Scrambler"], (p) => yesNo(p.txKeyId != null), (p, s, bad) => {
				if (!asBool(s)) delete p.txKeyId;
				else if (p.txKeyId == null) bad(new Bad("nxdn_no_key"));
			}, { late: true }),
			m17Col("M17 CAN", ["CAN"], (p) => p.can, (p, s) => { p.can = asCan(s); }),
			m17Col("M17 Destination", ["Destination", "M17 Dest"], (p) => p.dest || "ALL", (p, s) => { p.dest = asM17Dest(s); }),
			m17Col("M17 Hear Every CAN", ["Hear Every CAN"], (p) => yesNo(p.hearAny), (p, s) => { p.hearAny = asBool(s); }),
			// blank UR is CQCQCQ, blank RPT1 and RPT2 simplex: a blank cell sets that (the source fork's editor names
			// them URCALL, RPT1, RPT2)
			dstarCol("D-STAR UR", ["D-STAR URCALL", "URCALL", "UR"], (p) => p.ur, (p, s) => { p.ur = asDstar(true)(s); }, { blank: (p) => { p.ur = ""; } }),
			dstarCol("D-STAR RPT1", ["RPT1"], (p) => p.rpt1, (p, s) => { p.rpt1 = asDstar(false)(s); }, { blank: (p) => { p.rpt1 = ""; } }),
			dstarCol("D-STAR RPT2", ["RPT2"], (p) => p.rpt2, (p, s) => { p.rpt2 = asDstar(false)(s); }, { blank: (p) => { p.rpt2 = ""; } }),
		],
		create: () => newChannel(),
		required: ["name", "rxHz"],
		// A new channel the file gave no TX frequency transmits where it listens, never on the blank channel's default.
		// With a TX cell that can't be read it is receive only, as a CHIRP row without a usable transmit frequency is
		fresh: (r, set, bad) => {
			if (set.has("txHz")) return;
			r.txHz = r.rxHz;
			if (bad.has("txHz")) r.rxOnly = true;
		},
	},
	zones: {
		file: "zones.csv",
		columns: [
			c("Name", "name", asName(LIMITS.name), undefined, ["Zone Name", "Zone"]),
			{ header: "Channels", aliases: ["Members", "Channel Members"], key: "channels", get: (r, m) => refsText(r.channels, m.channels),
				set: (r, s, m, bad) => {
					r.channels = findRefs(s, m.channels, LIMITS.zoneChannels, bad);
					if (r.priority && !r.channels.includes(r.priority)) r.priority = null;
				} },
		],
		create: () => ({ name: "", channels: [], slot: null, priority: null }),
		required: ["name", "channels"],
	},
};

// Import order for several tables at once: what a table refers to comes first
export const ORDER = ["contacts", "rxLists", "dtmfContacts", "aprs", "channels", "zones"];

function path(s) {
	s = s.trim().toUpperCase();
	if (s && !/^[A-Z0-9]{1,6}(-([0-9]|1[0-5]))?$/.test(s)) throw new Bad("bad_path");
	return s;
}

function char(s, dflt) {
	const v = s.trim();
	if (!v) return dflt;
	if (v.length !== 1 || v.charCodeAt(0) > 0x7E) throw new Bad("bad_value", { value: v, allowed: "one character" });
	return v;
}

function coordText(x) {
	return x ? Number(x).toFixed(4).replace(/\.?0+$/, "") : "";
}

// --- Export ---

export function exportTable(m, table) {
	const spec = TABLES[table];
	return stringify([spec.columns.map((x) => x.header), ...m[table].map((r) => spec.columns.map((x) => x.get(r, m)))]);
}

// --- Import ---

const norm = (s) => String(s).toLowerCase().replace(/\(.*?\)/g, "").replace(/[^a-z0-9#]/g, "");

// The columns a header row names: [{column, index}], plus the headers not recognized
function mapHeader(spec, head) {
	const found = [], unknown = [];
	const used = new Set();
	head.forEach((hname, index) => {
		const n = norm(hname);
		const col = spec.columns.find((x) => !used.has(x) && [x.header, ...x.aliases].some((a) => norm(a) === n));
		if (col) {
			used.add(col);
			found.push({ col, index });
		} else if (n) unknown.push(hname.trim());
	});
	return { found, unknown };
}

// Which table a header row is for: the one whose columns it names most, among those whose required columns it has
export function detect(text) {
	const head = parse(text)[0] || [];
	let best = null, score = 0;
	for (const [table, spec] of Object.entries(TABLES)) {
		const { found } = mapHeader(spec, head);
		const keys = new Set(found.map((f) => f.col.key));
		if (!spec.required.every((k) => keys.has(k))) continue;
		if (found.length > score) {
			best = table;
			score = found.length;
		}
	}
	return best;
}

// Import one table's CSV into m (changed in place). Returns {table, added, updated, removed, problems, unknown}
// or throws Bad("not_a_table") when no table's columns match.
export function importTable(m, text, table = detect(text)) {
	const pending = new Map();
	const out = importOne(m, text, table, pending);
	applyPriority(m, pending);
	return out;
}

function importOne(m, text, table, pending, protectedChannels = new Map(), blockedNacs = new Set()) {
	if (!table) throw new Bad("not_a_table");
	const spec = TABLES[table];
	const rows = parse(text);
	const { found, unknown } = mapHeader(spec, rows[0] || []);
	// Mode first (it sets a channel's kind, and so which kind's fields the row's other cells fill), the rest in the
	// file's order, as its problems are reported, the late ones (fields that follow another's) last
	const ordered = [...found.filter((f) => f.col.key === "mode"), ...found.filter((f) => f.col.key !== "mode" && !f.col.late),
		...found.filter((f) => f.col.late)];
	const problems = [];
	const keys = new Set(found.map((f) => f.col.key));
	const hasNumber = keys.has("number");
	const old = m[table];
	const taken = new Set();
	const out = [];
	let added = 0, updated = 0;
	for (let i = 1; i < rows.length; i++) {
		const row = rows[i];
		if (row.every((v) => !v.trim())) continue;
		const cell = (key) => {
			const f = found.find((x) => x.col.key === key);
			return f ? row[f.index] ?? "" : undefined;
		};
		// the record this row stands for: same number, else same name, else a new one
		let rec = null;
		const nText = hasNumber ? cell("number").trim() : "";
		if (nText) rec = old.find((x) => !taken.has(x) && String(x.number) === nText) || null;
		const nameText = (cell("name") ?? "").trim();
		if (!rec && nameText) rec = old.find((x) => !taken.has(x) && x.name === nameText) || null;
		const fresh = !rec;
		if (fresh) rec = spec.create();
		else taken.add(rec);
		const work = { ...rec };
		let skip = false;
		let validTx = false;
		let txProblem, txNacProblem;
		const set = new Set(), bad = new Set();	// the columns this row gave a value, and those it gave a bad one
		for (const { col, index } of ordered) {
			try {
				col.set(work, row[index] ?? "", m, (e) => problems.push({ row: i + 1, column: col.header, code: e.code, params: e.params }));
				if (col.key === "txHz") validTx = true;
				set.add(col.key);
			} catch (e) {
				if (!(e instanceof Bad)) throw e;
				bad.add(col.key);
				// a new record without a usable required value (name, frequency, ID) would only be a default; skip it. So
				// would a new channel whose Mode can't be used (an unknown word, a trunked kind without its system): it
				// would be saved as FM
				const lost = fresh && (spec.required.includes(col.key) || (table === "channels" && col.key === "mode"));
				const problem = { row: i + 1, column: col.header, code: e.code, params: e.params, skipped: lost };
				problems.push(problem);
				if (col.key === "txHz") txProblem = problem;
				if (col.header === TX_NAC) txNacProblem = problem;
				skip ||= lost;
			}
		}
		if (!skip && !work.name) {
			problems.push({ row: i + 1, column: "Name", code: "no_name", params: {}, skipped: true });
			skip = true;
		}
		if (skip) continue;
		if (table === "channels") {
			const wasP25 = isP25(rec), p25 = isP25(work);
			const wasRxOnly = rxOnly(rec);
			const convertedRxOnly = wasP25 && !p25 && (wasRxOnly || encryptedP25(rec));
			const placeholder = fresh || protectedChannels.get(rec) === "placeholder";
			if (validTx) protectedChannels.delete(rec);
			else if (placeholder) protectedChannels.set(rec, "placeholder");
			else if (convertedRxOnly) protectedChannels.set(rec, "converted");
			const reenable = !rxOnly(work) && (protectedChannels.has(rec) || ((p25 || wasP25) && wasRxOnly));
			if (!validTx && (placeholder || reenable)) {
				// Only channels without a supplied TX frequency use RX as a placeholder.
				if (placeholder) {
					work.txHz = work.rxHz;
					work.rxOnly = true;
				}
				setRxOnly(work, true);
				if (txProblem) txProblem.txRxOnly = true;
				else problems.push({ row: i + 1, column: "TX Frequency (MHz)", code: "tx_rx_only", params: {} });
			}
			if (p25) {
				const enablingNac = fresh || !wasP25 || wasRxOnly;
				if (txNacProblem && enablingNac) blockedNacs.add(rec);
				else if (!txNacProblem && cell(TX_NAC_KEY)?.trim()) blockedNacs.delete(rec);
				if (txNacProblem && !enablingNac) work.params.txNac = rec.params.txNac;
				if (blockedNacs.has(rec) && !rxOnly(work)) {
					setRxOnly(work, true);
					if (txNacProblem) txNacProblem.txNacRxOnly = true;
					else problems.push({ row: i + 1, column: TX_NAC, code: "tx_nac_rx_only", params: {} });
				}
			}
		}
		if (fresh && spec.fresh) spec.fresh(work, set, bad);
		Object.assign(rec, work);
		if (PRIO in rec) {
			pending.set(rec, rec[PRIO]);
			delete rec[PRIO];
		}
		if (fresh) added++;
		else updated++;
		out.push(rec);
	}
	const gone = old.filter((x) => !taken.has(x));
	remove(m, table, gone);
	m[table] = out;
	// rows the file numbered twice keep the first; the rest get free numbers
	if (table !== "zones") assignNumbers(out, LIMITS[table]);
	if (out.length > LIMITS[table]) problems.push({ row: 0, column: "", code: "too_many", params: { max: LIMITS[table], count: out.length } });
	return { table, added, updated, removed: gone.length, problems, unknown };
}

// Several tables (the .zip export): [{name, text}] in dependency order. Files that match no table are listed.
export function importAll(m, files) {
	const results = [], skipped = [];
	const tagged = files.map((f) => ({ ...f, table: detect(f.text) }));
	const pending = new Map();	// channels' Priority Zones, applied again once zones.csv made its zones
	const protectedChannels = new Map();	// a later table may match a channel created or converted without TX
	const blockedNacs = new Set();	// a later table must supply a valid TX NAC to clear an earlier rejection
	for (const table of ORDER) for (const f of tagged.filter((x) => x.table === table)) {
		results.push({ name: f.name, ...importOne(m, f.text, table, pending, protectedChannels, blockedNacs) });
		applyPriority(m, pending);
	}
	for (const f of tagged) if (!f.table) skipped.push(f.name);
	return { results, skipped };
}

export function exportAll(m) {
	return ORDER.map((table) => ({ name: TABLES[table].file, data: "﻿" + exportTable(m, table) }));
}

export { Bad as CsvError };
