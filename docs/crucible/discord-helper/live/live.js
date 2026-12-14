// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
//
// Crucci's live layer: runs the simulator's engine (../src/engine.js) on one real, already gated Discord message and
// turns its result into one action: reply, clarify, defer, isolate or ignore. It adds what the simulator does not
// have: the radio compatibility answers from knowledge.json (built from crucible.toml and boards/*/board.toml), a
// request for missing facts and a deferral to a private triage case. Pure: no network, storage, timers or randomness;
// the caller passes the time. Raw text lives only inside one handle() call, as in the engine.
'use strict';

const path = require('path');
const crypto = require('crypto');
const fs = require('fs');

const SRC = path.join(__dirname, '..', 'src');

function sha256File(p) { return crypto.createHash('sha256').update(fs.readFileSync(p)).digest('hex'); }

// The engine and FAQ of the pinned simulator revision. A different file is refused, not merged blindly.
function loadPinned(knowledge, opts) {
	opts = opts || {};
	const pin = knowledge.engine_pin;
	const ep = path.join(SRC, 'engine.js'), dp = path.join(SRC, 'data.js'), cp = path.join(SRC, 'catalog.js');
	// data.js loads catalog.js (the radios, generated from crucible.toml and board.toml): pinned too, since a board
	// change alters the radios without changing data.js
	const got = { engine: sha256File(ep), data: sha256File(dp), catalog: sha256File(cp) };
	if (!opts.allowUnpinned && (got.engine !== pin.engine_sha256 || got.data !== pin.data_sha256 ||
		got.catalog !== pin.catalog_sha256))
		throw new Error('simulator engine or data differs from the pinned revision ' + pin.rev.slice(0, 9) +
			' (knowledge.toml [engine_pin]); review the simulator change and update the pin');
	return { Engine: require(ep), Data: require(dp), pin, got };
}

// ---- radio compatibility (never a guess: only what crucible.toml and board.toml say) ----
const RE_URL = /\bhttps?:\/\/[^\s<>()]+|\bwww\.[^\s<>()]+/gi;
const STOP_PREFIX = new Set(['dmr', 'ysf', 'nxdn', 'zone', 'channel', 'ch', 'tg', 'ts', 'cc', 'slot', 'step', 'page',
	'item', 'win', 'windows', 'macos', 'ios', 'android', 'chrome', 'edge', 'firefox', 'usb', 'com', 'port', 'rev', 'version',
	'release', 'build', 'mode', 'menu', 'key', 'mic', 'rx', 'tx', 'v', 'r', 'p', 'f', 'x', 'by', 'to', 'at', 'in', 'on', 'of',
	'or', 'and', 'the', 'a', 'is', 'my', 'for', 'with', 'about', 'after', 'since', 'than', 'ver', 'fw', 'issue', 'pr',
	'band', 'id', 'cps', 'ham', 'qrz', 'sdr', 'node', 'talkgroup', 'group', 'line', 'test', 'tests', 'step', 'day', 'days',
	'hour', 'hours', 'min', 'minutes', 'sec', 'seconds', 'times', 'top', 'ctcss', 'dcs', 'tone', 'aes', 'level']);
const NOT_MODEL_RE = /^(v|r|rev|ver|tg|ts|cc|ch|slot|zone|step|win|ipv|usb|com|ft|js|mp|h|aes|sha|utf|x|arm|g|rc|page|day|week|pr|issue|cpu|gpu|db|dbm|dbfs|q|ctcss|dcs)\d/;
const VERSION_RE = /(?:^|[^\w.])v?\d{1,2}\.\d{1,2}(?:\.\d+)?(?![\w.])|\bcrucible-[0-9a-f]{8}-[0-9a-f]{8}-\d{6}-\d+\b/i;

function compactTokens(raw) {
	return raw.normalize('NFKC').replace(/[​-‏‪-‮⁠-⁤﻿]/g, '').toLowerCase()
		.replace(RE_URL, ' ').replace(/<a?:\w+:\d+>|<[@#][!&]?\d+>/g, ' ').split(/[^a-z0-9]+/).filter(Boolean);
}

function createCompat(knowledge, simRadios) {
	const shipped = new Map(knowledge.radios.map((r) => [r.board, r]));
	const rfOnly = new Map(knowledge.rf_only.map((r) => [r.board, r]));
	const alias = new Map();	// compact alias -> board
	const add = (a, b) => { if (a && !alias.has(a)) alias.set(a, b); };
	for (const r of knowledge.radios) for (const a of r.aliases) add(a, r.board);
	for (const r of knowledge.rf_only) for (const a of r.aliases) add(a, r.board);
	// the simulator's aliases (board.toml names and its short forms: dm32, db25, d578 ...), only for boards the
	// knowledge knows; a second build of a radio (variant_of) counts as its radio
	for (const r of simRadios || []) {
		const b = r.variant_of || r.board;
		if (shipped.has(b) || rfOnly.has(b)) for (const a of r.aliases) add(a, b);
	}
	const makers = knowledge.compat.makers.map((m) => m.replace(/\s+/g, ''));
	const intent = new Set(knowledge.compat.intent);
	const weak = new Set(knowledge.compat.weak), weakWith = new Set(knowledge.compat.weak_with);
	const notModels = new Set(knowledge.compat.not_models);
	const mismatchWords = new Set(['image', 'firmware', 'file', 'bin', 'flash', 'flashed', 'install', 'installed', 'write',
		'wrote', 'written', 'load', 'loaded', 'put']);

	function variantOf(board, tokens) {
		const v = knowledge.variants[board];
		if (!v) return { needed: false };
		const joined = new Set(tokens);
		for (let i = 0; i + 1 < tokens.length; i++) joined.add(tokens[i] + tokens[i + 1]);
		const hits = v.variants.filter((x) => x.match.some((m) => joined.has(m)));
		if (hits.length === 1) return { needed: true, variant: hits[0], check: v.check };
		return { needed: true, variant: null, ambiguous: hits.length > 1, check: v.check };
	}

	function resolve(raw) {
		const t = compactTokens(raw);
		const used = new Array(t.length).fill(false);
		const boards = [];
		for (let n = 4; n >= 1; n--) {
			for (let i = 0; i + n <= t.length; i++) {
				if (used.slice(i, i + n).some(Boolean)) continue;
				const b = alias.get(t.slice(i, i + n).join(''));
				if (b) { boards.push(b); for (let j = i; j < i + n; j++) used[j] = true; }
			}
		}
		const distinct = [...new Set(boards)];
		const maker = t.some((x, i) => makers.includes(x) || (i + 1 < t.length && makers.includes(x + t[i + 1])));
		let unknownModel = false;
		for (let i = 0; i < t.length && !unknownModel; i++) {
			if (used[i]) continue;
			const one = t[i];
			if (/^[a-z]{1,5}\d{1,4}[a-z0-9]{0,6}$/.test(one) && !notModels.has(one) && !NOT_MODEL_RE.test(one) &&
				!/^\d/.test(one) && !STOP_PREFIX.has(one.replace(/\d.*$/, ''))) unknownModel = true;
			else if (i + 1 < t.length && !used[i + 1] && /^[a-z]{2,4}$/.test(one) && !STOP_PREFIX.has(one) &&
				/^\d{1,4}[a-z0-9]{0,4}$/.test(t[i + 1]) && !notModels.has(one + t[i + 1]) && !NOT_MODEL_RE.test(one + t[i + 1]) &&
				!/^\d+(cm|m|mhz|khz|w|s|ms|db|h|min|k|v|a|mah|x)$/.test(t[i + 1])) unknownModel = true;
		}
		const wantsCompat = t.some((x) => intent.has(x)) || (t.some((x) => weak.has(x)) && t.some((x) => weakWith.has(x)));
		const version = VERSION_RE.test(raw.normalize('NFKC'));
		const base = { intent: wantsCompat, version, boards: distinct };
		if (distinct.length >= 2)
			return Object.assign(base, { kind: t.some((x) => mismatchWords.has(x)) ? 'mismatch' : 'clarify_one' });
		if (distinct.length === 1) {
			const b = distinct[0];
			if (rfOnly.has(b)) return Object.assign(base, { kind: 'rf_only', board: b });
			const v = variantOf(b, t);
			return Object.assign(base, { kind: 'listed', board: b }, v);
		}
		if (maker || unknownModel) return Object.assign(base, { kind: 'not_listed' });
		return null;
	}
	return { resolve, shipped, rfOnly };
}

// ---- the live layer around the engine ----
const COMPAT_ENTRIES = new Set(['first-install', 'radio-list', 'install-vs-update']);
const PROBLEM = /\b(freez\w*|crash\w*|reboot\w*|restart\w*|stuck|hang\w*|dead|deaf|broken|bricked|brick|error\w*|fail\w*|won'?t|doesn'?t|does not|can'?t|cannot|no (?:audio|sound|voice|tx|rx|signal|display|power)|not (?:work\w*|start\w*|connect\w*|turn\w*)|bug|drop\w*|hiss|noise|quiet|stops?)\b/i;

function createLive(knowledge, opts) {
	opts = opts || {};
	const { Engine, Data } = loadPinned(knowledge, opts);
	const T = knowledge.templates;
	const fill = (s, v) => s.replace(/\{\{(\w+)\}\}/g, (_, k) => (v && v[k] !== undefined ? String(v[k]) : ''));
	const footer = T.footer;

	// The simulator's data, with the live FAQ entries added and the live channel and member slots in place of the
	// simulated people. Gates that the Python adapter already enforced on the real ids pass here by construction.
	const SLOTS = opts.slots || 256;
	const authors = [];
	for (let i = 0; i < SLOTS; i++) authors.push({ id: 'member-' + i, label: 'Member', roles: ['verified'] });
	const faq = Object.assign({}, Data.faq, {
		version: Data.faq.version + '.' + knowledge.version,
		entries: Data.faq.entries.concat(knowledge.faq.map((e) => ({ id: e.id, source: e.source, all: e.all, any: e.any,
			need: e.need, none: e.none, answer: e.answer })))
	});
	const ids = new Set();
	for (const e of faq.entries) { if (ids.has(e.id)) throw new Error('duplicate FAQ id ' + e.id); ids.add(e.id); }
	const data = Object.assign({}, Data, {
		faq, guild: 'live', authors,
		channels: [{ id: 'test', label: '#test', forum: false, reply: true }],
		// flood: the gate already allows one message a person in 20 s (30 in 10 min); 24 triggers in 10 min mutes
		// for 10 min, so a tester's prompt list (one every 25 s) never trips it while a flood past the gate still does
		safety: Object.assign({}, Data.safety, opts.safety || { flood_count: 24, mute_ms: 10 * 60e3 })
	});
	const limits = Object.assign({ userWindowMs: 20e3, userPerWindow: 1, userPerDay: 60, channelPerHour: 40,
		globalPerHour: 60, globalPerDay: 200 }, opts.limits || {});
	const startMs = opts.startMs !== undefined ? opts.startMs : 0;
	const sim = Engine.createSimulator(data, { start: new Date(startMs).toISOString(), limits, config: { mode: 'live', phase: 'A' } });
	const compat = createCompat(knowledge, Data.radios);
	const slotOf = new Map();	// pseudonymous user ref (from the adapter) -> member slot, in memory only
	let msgs = 0;

	// Which keyed user reference opened each engine case. Past SLOTS people a member slot is shared, so the engine can
	// hand one person's case to another; such a case is never reported under the second person.
	const caseOwner = new Map();
	const CASE_OWNERS = 4096;

	function slot(userRef) {
		if (!slotOf.has(userRef)) slotOf.set(userRef, 'member-' + (slotOf.size % SLOTS));
		return slotOf.get(userRef);
	}
	// The triage record. user_ref is the adapter's keyed reference (HMAC of the Discord id under the local user.key),
	// stable across runs and distinct per person. The engine's own user_ref is keyed with the simulator's constant
	// over a per-run member slot: it would merge different people across runs, so it never leaves this file.
	function caseRecord(c, userRef) {
		if (!c) return null;
		if (!caseOwner.has(c.case_id)) {
			caseOwner.set(c.case_id, userRef);
			if (caseOwner.size > CASE_OWNERS) caseOwner.delete(caseOwner.keys().next().value);
		}
		if (caseOwner.get(c.case_id) !== userRef) return null;
		return { case_id: c.case_id, kind: c.kind, reasons: c.reasons.slice(), radio: c.radio, firmware: c.firmware,
			hw_rev: c.hw_rev, symptom: c.symptom, mode: c.mode, excerpt: c.excerpt, sig: c.sig, user_ref: userRef,
			synthetic: true, source: 'live-test' };
	}
	// A case for an answer the engine did not queue (a mismatch the FAQ matched, a compatibility deferral)
	function ownCase(res, raw, reason, userRef) {
		const f = res.fields || sim._internal.fields(raw);
		const suspicious = res.outcome === 'suspicious';
		return { case_id: 'c-' + Engine.sha256('live|' + res.id).slice(0, 12), kind: suspicious ? 'suspicious' : 'question', reasons: [reason],
			radio: f.radio, firmware: f.firmware, hw_rev: f.hw_rev, symptom: f.symptom, mode: f.mode,
			// a suspicious message keeps only the engine's defanged excerpt, never a fresh redaction of the raw text
			excerpt: suspicious ? res.excerpt : sim._internal.redact(raw, []), sig: Engine.sha256(raw.toLowerCase().replace(/\s+/g, ' ').trim()).slice(0, 16),
			user_ref: userRef, synthetic: true, source: 'live-test' };
	}
	function out(action, reason, extra) {
		return Object.assign({ action, reason, text: null, entry: null, case: null, reasons: [] }, extra || {});
	}
	function say(text) { return text + '\n\n' + footer; }

	function compatReply(c, res, raw, userRef) {
		const shippedR = c.board && compat.shipped.get(c.board);
		const exp = shippedR && shippedR.experimental ? ' Experimental: ' + shippedR.experimental : '';
		switch (c.kind) {
		case 'not_listed': return { action: 'reply', reason: 'COMPAT_NOT_LISTED', text: T.not_listed };
		case 'rf_only': {
			const r = compat.rfOnly.get(c.board);
			return { action: 'reply', reason: 'COMPAT_RF_ONLY', text: fill(T.rf_only, { name: r.name, level: r.level }) };
		}
		case 'clarify_one': return { action: 'clarify', reason: 'COMPAT_TWO_RADIOS', text: T.clarify_one };
		case 'mismatch': {
			const k = ownCase(res, raw, 'COMPAT_MISMATCH', userRef);
			return { action: 'defer', reason: 'COMPAT_MISMATCH', text: fill(T.mismatch, { case: k.case_id }), case: k };
		}
		case 'listed': {
			let text;
			let reason = 'COMPAT_LISTED';
			if (c.needed && !c.variant) {
				text = fill(T.variant_needed, { name: shippedR.name, check: c.check });
				reason = 'COMPAT_VARIANT_NEEDED';
				return { action: 'clarify', reason, text: c.version ? text + '\n\n' + T.version_unknown : text };
			}
			if (c.variant && c.variant.level !== 'supported') {
				text = fill(T.variant_testing, { name: shippedR.name, variant: c.variant.name, level: c.variant.level,
					notice: c.variant.notice, experimental: exp });
				reason = 'COMPAT_VARIANT_TESTING';
			} else if (c.variant) {
				text = fill(T.variant_ok, { name: shippedR.name, variant: c.variant.name, experimental: exp });
				reason = 'COMPAT_VARIANT_OK';
			} else text = fill(T.listed, { name: shippedR.name, experimental: exp });
			if (c.version) text += '\n\n' + T.version_unknown;
			return { action: 'reply', reason, text };
		}
		}
		return null;
	}

	// msg: { id, user (keyed ref), text (the bot's own mention removed), now_ms, attachments: [{ext,size}], sticker }
	// user is the adapter's keyed reference, never a raw Discord id: a bare snowflake is refused, as is no reference.
	const USER_RE = /^[A-Za-z0-9_-]{1,64}$/;
	function handle(msg) {
		msgs++;
		const user = msg && msg.user;
		if (typeof user !== 'string' || !USER_RE.test(user) || /^\d{15,22}$/.test(user))
			return out('ignore', 'BAD_USER_REF');
		if (typeof msg.now_ms === 'number' && msg.now_ms > sim.now) sim.advance(msg.now_ms - sim.now);
		const raw = typeof msg.text === 'string' ? msg.text : '';
		const res = sim.process({ kind: 'message', guild: 'live', channel: 'test', id: 'live-' + msg.id, author: slot(user),
			text: raw, mention: true, attachments: msg.attachments || [], sticker: !!msg.sticker });
		let engineCase = res.case_id ? caseRecord(sim.cases.find((x) => x.case_id === res.case_id), user) : null;
		// a shared slot gave this person someone else's case: report this message as a case of its own
		if (res.case_id && !engineCase) engineCase = ownCase(res, raw, res.outcome === 'suspicious' ? 'SUSPICIOUS' : 'DEFER', user);
		const base = { reasons: res.reasons.slice(), engine: { outcome: res.outcome, reason: res.reason, entry: res.entry,
			score: res.score, margin: res.margin, fields: res.fields } };
		if (res.outcome === 'suspicious') return out('isolate', res.reason, Object.assign(base, { case: engineCase }));
		if (['ignored', 'silent', 'blocked', 'shadow', 'held'].includes(res.outcome)) return out('ignore', res.reason, base);

		const c = compat.resolve(raw);
		const problem = PROBLEM.test(raw) || !!(res.fields && res.fields.symptom);
		if (c) {
			// a radio Crucible does not ship turns any answer into the compatibility answer: a FAQ answer would imply
			// that Crucible runs on it
			const always = ['not_listed', 'rf_only', 'mismatch'].includes(c.kind);
			const overrides = always || (res.outcome === 'reply' && COMPAT_ENTRIES.has(res.entry)) ||
				(res.outcome === 'queued' && (c.intent || c.kind === 'clarify_one') && !problem);
			if (overrides) {
				const r = compatReply(c, res, raw, user);
				if (r) return out(r.action, r.reason, Object.assign(base, { text: say(r.text), case: r.case || null, compat: c.kind }));
			}
		}
		if (res.outcome === 'reply') {
			// the engine's text is the FAQ answer and the simulator's footer; the live test keeps the answer and puts its
			// own footer, which promises no reader and says how to reach a person
			const body = res.request.body;
			const footed = sim.answerText(res.entry);
			if (body.content !== footed) return out('ignore', 'FAQ_TEXT_MISMATCH', base);
			const answer = footed.slice(0, footed.lastIndexOf('\n\n'));
			return out('reply', 'MATCH', Object.assign(base, { text: answer + '\n\n' + fill(T.faq_footer, { entry: res.entry, faq: faq.version }),
				entry: res.entry }));
		}
		if (res.outcome === 'queued' || res.outcome === 'updated') {
			const f = res.fields || {};
			if (res.reason === 'ABSTAIN_MULTI') return out('clarify', 'CLARIFY_ONE', Object.assign(base, { text: say(T.clarify_one), case: engineCase }));
			if (problem && (f.radio === 'unknown' || f.firmware === 'unknown'))
				return out('clarify', 'CLARIFY_REPORT', Object.assign(base, { text: say(T.clarify_report), case: engineCase }));
			const id = engineCase ? engineCase.case_id : ownCase(res, raw, 'DEFER', user).case_id;
			return out('defer', 'DEFER', Object.assign(base, { text: say(fill(T.defer, { case: id })), case: engineCase }));
		}
		return out('ignore', 'OUTCOME_' + String(res.outcome).toUpperCase(), base);
	}

	const faqAnswer = (id) => { const f = sim.answerText(id); return f && f.slice(0, f.lastIndexOf('\n\n')) + '\n\n' + fill(T.faq_footer, { entry: id, faq: faq.version }); };
	return { handle, sim, compat, faqAnswer, faqVersion: faq.version, knowledgeVersion: knowledge.version, help: say(T.help),
		stats: () => ({ messages: msgs, cases: sim.cases.length, slots: slotOf.size }) };
}

module.exports = { createLive, createCompat, loadPinned, compactTokens };
