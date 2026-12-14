// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
//
// The Crucci simulator engine: the Discord helper pipeline of the design, run against simulated events on a
// simulated clock. Pure and deterministic: no network, no storage, no timers, no randomness. The same engine runs
// in the browser page and in the Node tests. Raw message text lives only inside one process() call: the state holds
// redacted excerpts, keyed hashes and reason codes.
(function (root, factory) {
	if (typeof module === 'object' && module.exports) module.exports = factory();
	else root.CrucciEngine = factory();
})(typeof self !== 'undefined' ? self : this, function () {
	'use strict';

	// ---- SHA-256 and HMAC (FIPS 180-4), so ids, nonces and user refs match what the real helper would compute ----
	const K = new Uint32Array([
		0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
		0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
		0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
		0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
		0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
		0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
		0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
		0xc67178f2]);
	function sha256Bytes(msg) {
		const len = msg.length, bitLen = len * 8;
		const padded = new Uint8Array(((len + 9 + 63) >> 6) << 6);
		padded.set(msg);
		padded[len] = 0x80;
		const dv = new DataView(padded.buffer);
		dv.setUint32(padded.length - 4, bitLen >>> 0);
		dv.setUint32(padded.length - 8, Math.floor(bitLen / 0x100000000));
		const h = new Uint32Array([0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab,
			0x5be0cd19]);
		const w = new Uint32Array(64);
		const rotr = (x, n) => (x >>> n) | (x << (32 - n));
		for (let off = 0; off < padded.length; off += 64) {
			for (let i = 0; i < 16; i++) w[i] = dv.getUint32(off + i * 4);
			for (let i = 16; i < 64; i++) {
				const s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >>> 3);
				const s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >>> 10);
				w[i] = (w[i - 16] + s0 + w[i - 7] + s1) >>> 0;
			}
			let [a, b, c, d, e, f, g, hh] = h;
			for (let i = 0; i < 64; i++) {
				const t1 = (hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i]) >>> 0;
				const t2 = ((rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c))) >>> 0;
				hh = g; g = f; f = e; e = (d + t1) >>> 0; d = c; c = b; b = a; a = (t1 + t2) >>> 0;
			}
			h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
		}
		const out = new Uint8Array(32);
		const odv = new DataView(out.buffer);
		for (let i = 0; i < 8; i++) odv.setUint32(i * 4, h[i]);
		return out;
	}
	const utf8 = (s) => new TextEncoder().encode(s);
	const toHex = (b) => Array.from(b, (x) => x.toString(16).padStart(2, '0')).join('');
	function sha256(s) { return toHex(sha256Bytes(typeof s === 'string' ? utf8(s) : s)); }
	function hmacSha256(key, msg) {
		let k = utf8(key);
		if (k.length > 64) k = sha256Bytes(k);
		const ipad = new Uint8Array(64 + utf8(msg).length), opad = new Uint8Array(96);
		for (let i = 0; i < 64; i++) { ipad[i] = (k[i] || 0) ^ 0x36; opad[i] = (k[i] || 0) ^ 0x5c; }
		ipad.set(utf8(msg), 64);
		opad.set(sha256Bytes(ipad), 64);
		return sha256(opad);
	}

	// ---- characters and text ----
	const RE_BIDI = /[\u202A-\u202E\u2066-\u2069]/g;
	const RE_ZW = /[\u200B-\u200F\uFEFF]/g;
	const RE_CTRL = /[\u0000-\u0008\u000B\u000C\u000E-\u001F\u007F-\u009F\u2028\u2029]/g;
	const RE_PUA = /[\uE000-\uF8FF]/g;
	const RE_TAGS = /[\u{E0000}-\u{E007F}]/gu;
	const RE_SURR = /[\uD800-\uDFFF]/g;	// only lone halves remain after the pair-aware rules below
	function countInvisible(s) {
		const n = (re) => (s.match(re) || []).length;
		const lone = s.replace(/[\uD800-\uDBFF][\uDC00-\uDFFF]/g, '');
		return n(RE_BIDI) + n(RE_ZW) + n(RE_CTRL) + n(RE_PUA) + n(RE_TAGS) + (lone.match(RE_SURR) || []).length;
	}
	function stripInvisible(s) {
		return s.replace(RE_TAGS, '').replace(/[\uD800-\uDBFF](?![\uDC00-\uDFFF])|(^|[^\uD800-\uDBFF])[\uDC00-\uDFFF]/g, '$1')
			.replace(RE_BIDI, '').replace(RE_ZW, '').replace(RE_CTRL, '').replace(RE_PUA, '');
	}
	const RE_URL = /\b(?:https?:\/\/|www\.)[^\s<>"'`]+|\b(?:discord\.gg|discord(?:app)?\.com\/invite|bit\.ly|tinyurl\.com|t\.co|goo\.gl|is\.gd|ow\.ly|cutt\.ly|rb\.gy|shorturl\.at|tiny\.cc|rebrand\.ly)\/[^\s<>"'`]*/gi;
	function urlHost(u) {
		let s = u.replace(/^[a-z]+:\/\//i, '');
		s = s.split(/[\/?#]/)[0];
		if (s.includes('@')) s = s.slice(s.lastIndexOf('@') + 1);	// userinfo trick: the host is after the last @
		s = s.replace(/:\d+$/, '').toLowerCase().replace(/^www\./, '').replace(/\.$/, '');
		return s.replace(/[^a-z0-9.\-\[\]:]/g, '') || 'unknown';
	}
	function findUrls(s) { return (s.match(RE_URL) || []).map((u) => ({ url: u, host: urlHost(u) })); }

	function stem(t) {
		if (t.length > 4 && t.endsWith('s') && !t.endsWith('ss')) return t.slice(0, -1);
		return t;
	}

	// ---- the simulator ----
	function createSimulator(data, options) {
		options = options || {};
		const startMs = Date.parse(options.start || data.start);
		const faq = data.faq;
		const synonyms = faq.synonyms;
		const authorById = Object.fromEntries(data.authors.map((a) => [a.id, a]));
		const channelById = Object.fromEntries(data.channels.map((c) => [c.id, c]));
		const LIMITS = Object.assign({
			userWindowMs: 10 * 60e3, userPerWindow: 1, userPerDay: 5, channelPerHour: 6, globalPerHour: 20,
			globalPerDay: 60, holdMs: 90e3, unansweredMs: 24 * 3600e3, crossChannelMs: 24 * 3600e3
		}, options.limits || {});
		const USER_KEY = 'sim-hmac-key-2026-12';	// stands in for the rotating local key
		const FOOTER = (e) => 'Automatic answer from the Crucible FAQ (entry `' + e.id + '`, v' + faq.version +
			'). Not right? Reply here and a person will read it.';

		function tokenize(raw) {
			let s = stripInvisible(raw.normalize('NFKC')).toLowerCase();
			s = s.replace(/```[\s\S]*?(```|$)/g, ' ').replace(/`[^`]*`/g, ' ');
			s = s.replace(RE_URL, ' ').replace(/<a?:\w+:\d+>/g, ' ').replace(/<[@#][!&]?\w+>/g, ' ');
			s = s.replace(/['’]/g, '');
			return s.split(/[^\p{L}\p{N}]+/u).filter(Boolean).map((t) => { t = stem(t); return synonyms[t] || t; });
		}
		function termTokens(term) { return tokenize(term); }
		function hasTerm(tokens, term) {
			const tt = termTokens(term);
			if (!tt.length) return false;
			outer: for (let i = 0; i + tt.length <= tokens.length; i++) {
				for (let j = 0; j < tt.length; j++) if (tokens[i + j] !== tt[j]) continue outer;
				return true;
			}
			return false;
		}
		// the FAQ as loaded, with the hash the pre-send check compares against
		const loadedAnswers = Object.fromEntries(faq.entries.map((e) => [e.id, e.answer]));
		const faqHash = sha256(faq.entries.map((e) => e.id + '\u0000' + e.answer).join('\u0001'));

		function initialState() {
			return {
				now: startMs, seq: 0, msgSeq: 0, replySeq: 0, threadSeq: 0,
				config: Object.assign({ mode: 'live', phase: 'A', stop: false }, options.config || {}),
				seen: {}, answered: [], sends: [], mutes: {}, triggers: {}, holds: [], human: {}, pendingUnanswered: [],
				deleted: {}, messages: {}, threads: {}, cases: [], audit: [], outbox: [], log: [],
				issues: {}, issueChanges: [], bugPosts: [], riskActions: {}, collected: []
			};
		}
		let S = initialState();

		const iso = (ms) => new Date(ms).toISOString().replace('.000Z', 'Z');
		const userRef = (id) => hmacSha256(USER_KEY, String(id)).slice(0, 16);
		const link = (channel, thread, msg) => 'https://discord.com/channels/' + data.guild + '/' +
			(thread || 'ch-' + channel) + '/' + msg;

		const AUDIT_KEYS = ['event', 'reason', 'channel', 'thread', 'message', 'user_ref', 'entry', 'faq_version',
			'score', 'margin', 'suspicious', 'reply_id', 'case_id', 'mode'];
		function audit(event, f) {
			const row = { seq: ++S.seq, ts: iso(S.now), event };
			for (const k of AUDIT_KEYS.slice(1)) if (f && f[k] !== undefined && f[k] !== null) row[k] = f[k];
			S.audit.push(row);
			return row;
		}

		// ---- field extraction (on the raw text, before redaction; only the fields are kept) ----
		function compactTokens(raw) {
			return stripInvisible(raw.normalize('NFKC')).toLowerCase().replace(RE_URL, ' ').split(/[^a-z0-9]+/).filter(Boolean);
		}
		function findRadio(raw) {
			const t = compactTokens(raw);
			for (let n = 3; n >= 1; n--) {
				for (let i = 0; i + n <= t.length; i++) {
					const joined = t.slice(i, i + n).join('');
					const r = data.radios.find((x) => x.aliases.includes(joined));
					if (r) return r;
				}
			}
			return null;
		}
		function findRadios(raw) {
			const t = compactTokens(raw), out = new Set();
			for (let n = 1; n <= 3; n++) for (let i = 0; i + n <= t.length; i++) {
				const r = data.radios.find((x) => x.aliases.includes(t.slice(i, i + n).join('')));
				if (r) out.add(r.board);
			}
			return out;
		}
		function findVersion(raw) {
			const s = raw.normalize('NFKC');
			let m = s.match(/(?:^|[^\w.])v?(2\d)\.(\d\d)(?:\.(\d+))?(?![\w.])/i);
			if (m) return { version: 'v' + m[1] + '.' + m[2] + (m[3] ? '.' + m[3] : ''), line: 'rf' };
			m = s.match(/(?:^|[^\w.])v?(1?\d)\.(\d+)\.(\d+)(?![\w.])/i);
			if (m) return { version: 'v' + m[1] + '.' + m[2] + '.' + m[3], line: 'crucible' };
			m = s.match(/\b(crucible-[0-9a-f]{8}-[0-9a-f]{8}-\d{6}-\d+|kf8s(?:ysf)?-\d{6}[\w-]*)\b/i);
			if (m) return { version: m[1].toLowerCase(), line: 'crucible' };
			return { version: 'unknown', line: null };
		}
		function findHw(raw, code) {
			const t = compactTokens(raw).filter((x) => /^(plus|pro|ultra|\d{1,2}w|vhf|uhf)$/.test(x));
			if (code) t.unshift(code.toLowerCase());
			return t.length ? Array.from(new Set(t)).join(' ').toUpperCase() : 'unknown';
		}
		// A radio built with different chips (board.toml [[hardware.variants]]): the version screen's text names the
		// hardware version, and that version names the board it runs. Without it the board stays the radio's own.
		const byBoard = (b) => data.radios.find((x) => x.board === b);
		function findVariant(r, raw) {
			if (!r || !r.variants || !r.variant_pattern) return null;
			const m = raw.normalize('NFKC').match(new RegExp(r.variant_pattern, 'i'));
			return m ? r.variants.find((v) => v.code.toLowerCase() === (m[1] || '').toLowerCase()) || null : null;
		}
		// The shared code path of a report. A radio whose hardware versions run on different platforms has none
		// until the report names its version, so it is never filed under the wrong platform.
		function platformFor(board, hw) {
			const r = byBoard(board);
			if (!r) return null;
			if (r.variants && new Set(r.variants.map((v) => (byBoard(v.board) || {}).platform)).size > 1) {
				const codes = String(hw || '').toLowerCase().split(' ');
				const v = r.variants.find((x) => codes.includes(x.code.toLowerCase()));
				return v && byBoard(v.board) ? byBoard(v.board).platform : null;
			}
			return r.platform;
		}
		function findSymptom(raw) {
			const tokens = tokenize(raw).map((t) => t);
			const has = (term) => tokens.includes(stem(term)) || tokens.includes(term) || hasTerm(tokens, term);
			const s = data.symptoms.find((x) => x.all.every((g) => g.some(has)));
			return s ? s.id : null;
		}
		function findMode(raw) {
			const t = compactTokens(raw);
			const joined = t.join(' ');
			const m = data.modes.find((x) => x.terms.some((term) => t.includes(term))) ||
				(/\bd star\b/.test(joined) ? { id: 'dstar' } : null);
			return m ? m.id : 'any';
		}
		function fields(raw, tags) {
			const tagRadio = (tags || []).map(byBoard).find(Boolean);
			let r = tagRadio || findRadio(raw);
			const hv = findVariant(r, raw);
			if (hv && byBoard(hv.board)) r = byBoard(hv.board);
			const v = findVersion(raw);
			return { radio: r ? r.board : 'unknown', firmware: v.version, hw_rev: findHw(raw, hv && hv.code), symptom: findSymptom(raw),
				mode: findMode(raw) };
		}

		// ---- redaction (design 17.3); the raw text is never stored ----
		function redact(raw, attachments) {
			const removed = countInvisible(raw);
			let s = stripInvisible(raw.normalize('NFC'));
			// keep radio names and versions readable: protect them from the PII patterns
			const kept = [];
			const protect = (m) => { kept.push(m); return '\uE000' + (kept.length - 1) + '\uE001'; };
			s = s.replace(/```[\s\S]*?(?:```|$)/g, (m) => '[code: ' + Math.max(1, m.split('\n').length - 2) + ' lines]');
			s = s.replace(/`[^`\n]+`/g, '[code: 1 lines]');
			s = s.replace(RE_URL, (u) => '[link: ' + urlHost(u) + ']');	// before e-mail: a URL may hold user:pw@host
			s = s.replace(/[\w.+-]+@[\w-]+(?:\.[\w-]+)+/g, '[email]');
			s = s.replace(/<@!?\d+>/g, '[user]').replace(/<@&\d+>/g, '[role]').replace(/<#\d+>/g, '[channel]');
			s = s.replace(/@(everyone|here)\b/gi, '[mass-mention]');
			s = s.replace(/\b(?:\d{1,3}\.){3}\d{1,3}\b/g, '[ip]');
			s = s.replace(/-?\d{1,2}\.\d{3,}\s*,\s*-?\d{1,3}\.\d{3,}/g, '[loc]');
			s = s.replace(/\bv?\d+\.\d+(?:\.\d+)?\b/gi, protect);
			const words = s.split(/(\s+)/);
			s = words.map((w) => {
				const core = w.toLowerCase().replace(/[^a-z0-9]/g, '');
				return core && data.radios.some((r) => r.aliases.includes(core)) ? protect(w) : w;
			}).join('');
			s = s.replace(/\+?\d[\d ().-]{8,}\d/g, '[phone]');
			s = s.replace(/\b\d{7}\b/g, '[id]');
			s = s.replace(/\b[A-R]{2}\d{2}(?:[a-x]{2})?\b/gi, '[loc]');
			s = s.replace(/\b[A-Z]{1,2}\d[A-Z]{1,4}\b/gi, (m) => redaction.project_calls.includes(m.toLowerCase()) ? m : '[call]');
			s = s.replace(/\uE000(\d+)\uE001/g, (_, i) => kept[+i]);
			for (const a of attachments || []) s += ' [attachment: ' + String(a.ext || 'file').replace(/[^a-z0-9]/gi, '').slice(0, 8) +
				', ' + (Number(a.size) || 0) + ' B]';
			if (removed) s += ' [removed ' + removed + ' control chars]';
			s = s.replace(/\s+/g, ' ').trim();
			if (s.length > redaction.excerpt_len) {
				let cut = s.slice(0, redaction.excerpt_len);
				const sp = cut.lastIndexOf(' ');
				if (sp > redaction.excerpt_len * 0.6) cut = cut.slice(0, sp);
				s = cut + ' …';
			}
			return s;
		}
		const redaction = data.redaction;
		function defang(raw, attachments) {
			const r = redact(raw, attachments).slice(0, redaction.defang_len);
			return r.replace(/[^\x20-\x7E]/g, (c) => '\\u' + c.charCodeAt(0).toString(16).padStart(4, '0'));
		}

		// ---- suspicious input (design 6.2) ----
		const safety = data.safety;
		function foldConfusables(s) {
			return Array.from(s, (c) => safety.confusables[c] || c).join('');
		}
		function suspiciousCodes(raw, ev) {
			const codes = [];
			const trimmed = raw.trim();
			if (trimmed.length > safety.max_len) codes.push('LONG');
			const urls = findUrls(raw);
			const lower = raw.toLowerCase();
			const invite = safety.invites.some((i) => lower.includes(i));
			const shortener = urls.some((u) => safety.shorteners.includes(u.host));
			const foreign = new Set(urls.map((u) => u.host).filter((h) => !faq.allowed_hosts.includes(h)));
			if (invite || shortener || foreign.size >= 2) codes.push('LINKS');
			const mentions = (raw.match(/<@[!&]?\d+>/g) || []).length;
			if (mentions >= safety.mention_limit || /@(everyone|here)\b/i.test(raw)) codes.push('MENTIONS');
			if (countInvisible(raw)) codes.push('CONTROL');
			const fences = raw.match(/```[\s\S]*?(?:```|$)/g) || [];
			if (/[A-Za-z0-9+\/=]{80,}/.test(raw.replace(/\s/g, ' ')) || /[0-9a-f]{80,}/i.test(raw) ||
				fences.some((f) => f.split('\n').length - 2 > safety.code_lines)) codes.push('BLOB');
			const base = foldConfusables(stripInvisible(raw.normalize('NFKC')).toLowerCase());
			const spaced = base.replace(/[^\p{L}\p{N}<:\-\/]+/gu, ' ').replace(/\s+/g, ' ');
			const leet = Array.from(base, (c) => safety.leet[c] || c).join('').replace(/[^\p{L}\p{N}<:\-\/]+/gu, ' ').replace(/\s+/g, ' ');
			const squeezed = spaced.replace(/[\s\-]/g, '');
			const hit = safety.injection.some((p) => {
				const pp = p.replace(/\s+/g, ' ');
				const word = new RegExp('(^|[^\\p{L}\\p{N}])' + pp.replace(/[.*+?^${}()|[\]\\\/]/g, '\\$&') + '($|[^\\p{L}\\p{N}])', 'u');
				return word.test(spaced) || word.test(leet) || word.test(base) ||
					(pp.replace(/[\s\-]/g, '').length >= 10 && squeezed.includes(pp.replace(/[\s\-]/g, '')));
			});
			if (hit) codes.push('INJECTION');
			if ((ev.attachments && ev.attachments.length) || ev.sticker) codes.push('ATTACHMENT');
			if (safety.abuse.some((p) => spaced.includes(p) || leet.includes(p))) codes.push('ABUSE');
			return codes;
		}

		// ---- matching (design 6.4) ----
		function matchFaq(tokens, raw) {
			const cands = [];
			for (const e of faq.entries) {
				const allHit = e.all.map((g) => g.filter((t) => hasTerm(tokens, t)));
				if (allHit.some((g) => !g.length)) continue;
				if (e.none.some((t) => hasTerm(tokens, t))) continue;
				let hit = 0;
				const hits = [];
				for (const [t, w] of Object.entries(e.any)) if (hasTerm(tokens, t)) { hit += w; hits.push(t); }
				const score = Math.round((0.5 + 0.5 * Math.min(1, hit / (e.need || 2))) * 100) / 100;
				cands.push({ entry: e, score, matched: new Set(allHit.flat().map((t) => termTokens(t).join(' '))), hits });
			}
			cands.sort((a, b) => b.score - a.score || (a.entry.id < b.entry.id ? -1 : 1));
			const top = cands[0], second = cands[1];
			const res = { candidates: cands.map((c) => ({ entry: c.entry.id, score: c.score })) };
			if (!top) return Object.assign(res, { result: 'ABSTAIN_NOMATCH' });
			res.score = top.score;
			res.margin = second ? Math.round((top.score - second.score) * 100) / 100 : top.score;
			if (second && second.score >= 0.5) {
				const disjoint = ![...top.matched].some((t) => second.matched.has(t));
				if (disjoint && top.entry.id !== second.entry.id) return Object.assign(res, { result: 'ABSTAIN_MULTI', entry: top.entry.id });
			}
			if (top.score < faq.min_score) return Object.assign(res, { result: 'ABSTAIN_LOW', entry: top.entry.id });
			if (second && res.margin < faq.min_margin) return Object.assign(res, { result: 'ABSTAIN_AMBIGUOUS', entry: top.entry.id });
			if (top.entry.radios) {
				const named = findRadios(raw);
				if ([...named].some((b) => !top.entry.radios.includes(b))) return Object.assign(res, { result: 'ABSTAIN_RADIO', entry: top.entry.id });
			}
			return Object.assign(res, { result: 'MATCH', entry: top.entry.id });
		}
		function isChatter(tokens, raw) {
			if (!tokens.length) return true;
			if (raw.includes('?')) return false;
			return tokens.every((t) => safety.social.includes(t));
		}

		// ---- cases (design 17) ----
		const STOP = new Set(['a', 'an', 'the', 'i', 'my', 'me', 'is', 'it', 'to', 'of', 'on', 'in', 'and', 'or', 'do',
			'does', 'can', 'for', 'with', 'this', 'that', 'when', 'after', 'helper', 'crucci']);
		function signature(raw) {
			return sha256(Array.from(new Set(tokenize(raw).filter((t) => !STOP.has(t)))).sort().join(' ')).slice(0, 16);
		}
		function caseIdFor(channel, starter) { return 'c-' + sha256([data.guild, channel, starter].join('|')).slice(0, 12); }
		function findCase(id) { return S.cases.find((c) => c.case_id === id); }
		function addReason(c, r) { if (!c.reasons.includes(r)) c.reasons.push(r); else { c.reasons = c.reasons.filter((x) => x !== r); c.reasons.push(r); } }
		function openCase(kind, ctx, reasons, extra) {
			const starter = ctx.channel === 'support' ? ctx.thread : ctx.id;
			const id = caseIdFor(ctx.channel, starter);
			let c = findCase(id);
			const src = { channel: ctx.channel, thread: ctx.thread || null, message: ctx.id, link: link(ctx.channel, ctx.thread, ctx.id) };
			if (!c && kind === 'question') {
				// same author, same question, other allowed channel within 24 h: one case, a second source
				c = S.cases.find((x) => x.kind === 'question' && x.user_ref === ctx.user_ref && x.sig === ctx.sig &&
					['open', 'deferred'].includes(x.status) && S.now - Date.parse(x.first_seen) <= LIMITS.crossChannelMs &&
					!x.sources.some((s) => s.channel === ctx.channel));
				if (c) { c.sources.push(src); addReason(c, 'DUPLICATE_SOURCE'); }
			}
			if (c) {
				for (const r of reasons) addReason(c, r);
				c.last_seen = iso(S.now);
				if (kind === 'suspicious' && c.kind !== 'suspicious') { c.kind = 'suspicious'; c.excerpt = extra.excerpt; }
				c.history.push({ ts: iso(S.now), action: 'update', code: reasons.join(',') });
				return { c, created: false };
			}
			c = {
				case_id: id, kind, status: 'open', reasons: reasons.slice(), sources: [src], radio: ctx.fields.radio,
				firmware: ctx.fields.firmware, hw_rev: ctx.fields.hw_rev, symptom: ctx.fields.symptom, mode: ctx.fields.mode,
				excerpt: extra.excerpt, excerpt_purged: false, suggestions: extra.suggestions || [], related: [],
				first_seen: iso(S.now), last_seen: iso(S.now), edited: false, user_ref: ctx.user_ref, sig: ctx.sig,
				defer_until: null, defer_note: null, resolution: null, resolved_at: null, reclassify_why: null,
				history: [{ ts: iso(S.now), action: 'open', code: reasons.join(',') }]
			};
			if (kind === 'question') {
				for (const o of S.cases) if (o.kind === 'question' && o.sig === c.sig && o.user_ref !== c.user_ref) {
					o.related.push(c.case_id); c.related.push(o.case_id);
				}
			}
			S.cases.push(c);
			return { c, created: true };
		}

		// ---- the request the helper would send (design 6.6); never sent ----
		function buildRequest(ctx, entryId, slash) {
			const content = loadedAnswers[entryId].trim() + '\n\n' + FOOTER({ id: entryId });
			if (slash) {
				return { simulated: true, method: 'POST', route: '/interactions/' + ctx.id + '/[token]/callback',
					body: { type: 4, data: { content, flags: 64, allowed_mentions: { parse: [] } } } };
			}
			return {
				simulated: true, method: 'POST', route: '/channels/' + (ctx.thread || 'ch-' + ctx.channel) + '/messages',
				body: { content, allowed_mentions: { parse: [] }, flags: 4,
					message_reference: { message_id: ctx.id, fail_if_not_exists: true },
					nonce: sha256('helper|' + ctx.id + entryId).slice(0, 25), enforce_nonce: true }
			};
		}
		function preSend(ctx, entryId, slash, trace) {
			const checks = [];
			const fail = (code, note) => { checks.push({ step: 'pre-send', ok: false, code, note }); return code; };
			let blocked = null;
			if (S.config.mode !== 'live') blocked = fail('BLOCKED_MODE', 'mode is ' + S.config.mode);
			else if (S.config.stop) blocked = fail('BLOCKED_STOPPED', 'stop switch is on');
			else if (S.deleted[ctx.id]) blocked = fail('BLOCKED_SOURCE_DELETED', 'fail_if_not_exists: the source is gone');
			const req = buildRequest(ctx, entryId, slash);
			const content = slash ? req.body.data.content : req.body.content;
			if (!blocked) {
				const nowHash = sha256(faq.entries.map((e) => e.id + '\u0000' + e.answer).join('\u0001'));
				if (nowHash !== faqHash || content !== loadedAnswers[entryId].trim() + '\n\n' + FOOTER({ id: entryId }))
					blocked = fail('BLOCKED_FAQ_HASH', 'reply differs from the loaded FAQ');
				else if (content.length > data.faq.reply_max) blocked = fail('BLOCKED_LENGTH', content.length + ' chars');
				else if (countInvisible(content)) blocked = fail('BLOCKED_CONTROL', 'control characters in reply');
				else if (findUrls(content).some((u) => !faq.allowed_hosts.includes(u.host))) blocked = fail('BLOCKED_HOST', 'link host not allowed');
				else if (/@/.test(content)) blocked = fail('BLOCKED_MENTION', 'an @ in the reply');
			}
			if (!blocked) checks.push({ step: 'pre-send', ok: true, code: 'OK', note: 'mode live, stop off, FAQ hash ok, ' +
				content.length + ' chars, hosts allowed, mentions suppressed, embeds suppressed' });
			trace.push(...checks);
			return { blocked, req };
		}
		function policy(ctx, entryId, slash, trace) {
			const thread = ctx.threadKey;
			if (S.answered.some((a) => a.thread === thread)) return 'DUP_THREAD';
			if (S.answered.some((a) => a.thread === thread && a.entry === entryId)) return 'DUP_ENTRY';
			if (S.human[thread] !== undefined) return 'HUMAN';
			if (S.config.mode === 'shadow') return 'SHADOW_MATCH';
			const mine = S.sends.filter((x) => x.user_ref === ctx.user_ref);
			if (mine.filter((x) => S.now - x.ts < LIMITS.userWindowMs).length >= LIMITS.userPerWindow) return 'COOLDOWN_USER';
			if (mine.filter((x) => S.now - x.ts < 86400e3).length >= LIMITS.userPerDay) return 'COOLDOWN_USER_DAY';
			if (S.sends.filter((x) => x.channel === ctx.channel && S.now - x.ts < 3600e3).length >= LIMITS.channelPerHour) return 'COOLDOWN_CHANNEL';
			if (S.sends.filter((x) => S.now - x.ts < 3600e3).length >= LIMITS.globalPerHour ||
				S.sends.filter((x) => S.now - x.ts < 86400e3).length >= LIMITS.globalPerDay) {
				S.config.mode = 'shadow';
				audit('mode_change', { reason: 'CIRCUIT_OPEN', mode: 'shadow' });
				return 'CIRCUIT_OPEN';
			}
			return null;
		}
		function commitSend(ctx, entryId, req, m) {
			const replyId = 'sim-reply-' + (++S.replySeq);
			S.answered.push({ thread: ctx.threadKey, entry: entryId, ts: S.now });
			S.sends.push({ ts: S.now, user_ref: ctx.user_ref, channel: ctx.channel });
			S.outbox.push({ ts: iso(S.now), reply_id: replyId, entry: entryId, request: req });
			audit('sent', { reason: 'MATCH', channel: ctx.channel, thread: ctx.thread, message: ctx.id, user_ref: ctx.user_ref,
				entry: entryId, faq_version: faq.version, score: m && m.score, margin: m && m.margin, reply_id: replyId });
			return replyId;
		}

		function record(res) {
			res.seq = S.log.length + 1;
			S.log.push(res);
			return res;
		}

		function newResult(ev, ctx) {
			return { kind: ev.kind, ts: iso(S.now), id: ctx.id, channel: ctx.channel, thread: ctx.thread || null,
				author: ctx.author ? ctx.author.label : 'unknown', user_ref: ctx.user_ref, trigger: null, outcome: null,
				reason: null, reasons: [], entry: null, score: null, margin: null, candidates: [], excerpt: null,
				fields: null, case_id: null, request: null, reply_id: null, trace: [] };
		}

		function process(evIn) {
			const ev = Object.assign({ kind: 'message', guild: data.guild, channel: 'support', text: '', attachments: [] }, evIn);
			if (ev.kind === 'edit') return handleEdit(ev);
			if (ev.kind === 'delete') return handleDelete(ev);
			const author = authorById[ev.author] || { id: String(ev.author || 'unknown'), label: 'Unknown', roles: [] };
			const ch = channelById[ev.channel];
			const id = ev.id || 'msg-' + (++S.msgSeq);
			let thread = ev.thread || null;
			if (ch && ch.forum && !thread) thread = 'th-' + (++S.threadSeq);
			const starter = ch && ch.forum ? (ev.starter !== undefined ? !!ev.starter : !S.threads[thread]) : false;
			if (thread) S.threads[thread] = true;
			let raw = typeof ev.text === 'string' ? ev.text : '';
			// a typed "@Crucible Helper" stands for Discord's <@id> mention token: it marks the trigger and is not text
			if (/@crucible\s+helper\b|@crucci\b/i.test(raw)) { ev.mention = true; raw = raw.replace(/@crucible\s+helper\b:?|@crucci\b:?/gi, ' ').trim(); }
			const ctx = { id, channel: ev.channel, thread, author, user_ref: userRef(author.id), threadKey: thread || 'general:' + id };
			const res = newResult(ev, ctx);
			const tr = (step, ok, code, note) => res.trace.push({ step, ok, code, note });
			const done = (outcome, reason, extra) => {
				res.outcome = outcome; res.reason = reason;
				if (!res.reasons.includes(reason)) res.reasons.unshift(reason);
				Object.assign(res, extra || {});
				return record(res);
			};

			// the gateway shows who else spoke in the thread: a Team member or Nebula makes the thread "human"
			if (thread && (author.human_first || (author.roles || []).includes('team'))) {
				S.human[ctx.threadKey] = S.now;
				for (const h of S.holds.filter((x) => x.threadKey === ctx.threadKey)) {
					S.holds = S.holds.filter((x) => x !== h);
					audit('abstain', { reason: 'HUMAN', channel: h.ctx.channel, thread: h.ctx.thread, message: h.ctx.id, user_ref: h.ctx.user_ref, entry: h.entry });
					record(Object.assign(newResult({ kind: 'hold' }, h.ctx), { outcome: 'canceled', reason: 'HUMAN',
						reasons: ['HUMAN'], entry: h.entry, trigger: 'hold', excerpt: h.excerpt,
						trace: [{ step: 'hold', ok: false, code: 'HUMAN', note: 'a Team member or Nebula spoke in the thread during the hold' }] }));
				}
			}

			// 1. hard gates
			const gate = (code, note) => { tr('gates', false, code, note); audit('skip', { reason: code, channel: ev.channel, thread, message: id, user_ref: ctx.user_ref }); return done('ignored', code); };
			if (S.config.mode === 'off' || S.config.stop) return gate('STOPPED', S.config.stop ? 'stop switch is on' : 'mode is off');
			if (ev.guild !== data.guild) return gate('WRONG_GUILD', 'another server');
			if (!ch) return gate('CHANNEL', 'unknown channel');
			if (author.webhook || author.bot || author.self) return gate('BOT', author.self ? 'the helper itself' : author.webhook ? 'webhook message' : 'bot author');
			if (ch.observe) {
				if (S.config.phase !== 'B') return gate('CHANNEL', '#bugs is read only in phase B');
				if (!starter) return gate('NOT_STARTER', 'only #bugs starter posts are observed');
				if (S.seen[id] !== undefined) return gate('DUP', 'message already processed');
				S.seen[id] = S.now;
				const f = fields(raw, ev.tags);
				const excerpt = redact(raw, ev.attachments);
				S.bugPosts.push({ key: 'bugs#' + thread, thread, message: id, link: link('bugs', thread, id), ts: iso(S.now),
					radio: f.radio, version: f.firmware, hw_rev: f.hw_rev, symptom: f.symptom, mode: f.mode, excerpt });
				tr('gates', true, 'OBSERVE', '#bugs starter post: read only, feeds the risk monitor');
				audit('observe', { reason: 'BUGS_POST', channel: 'bugs', thread, message: id, user_ref: ctx.user_ref });
				return done('observed', 'BUGS_POST', { fields: f, excerpt });
			}
			if (!ch.reply) return gate('CHANNEL', ch.label + ' is not on the allowlist');
			if (!(author.roles || []).includes('verified') || (author.roles || []).includes('team'))
				return gate('ROLE', (author.roles || []).includes('team') ? 'Team members are not answered by the helper' : 'no Verified Ham role');
			if (S.seen[id] !== undefined) return gate('DUP', 'message id already processed (gateway redelivery)');
			S.seen[id] = S.now;
			S.messages[id] = { channel: ev.channel, thread, user_ref: ctx.user_ref, ts: S.now };
			if (S.mutes[ctx.user_ref] > S.now) return gate('MUTED', 'flood mute until ' + iso(S.mutes[ctx.user_ref]));
			tr('gates', true, 'PASS', 'guild, channel, author and role allowed');

			// trigger
			let trigger = null;
			if (ev.slash) trigger = 'slash';
			else if (ev.mention) trigger = 'mention';
			else if (ev.channel === 'support' && starter && S.config.phase === 'B') trigger = 'starter';
			res.trigger = trigger;
			if (!trigger) {
				const c = thread && findCase(caseIdFor(ev.channel, thread));
				if (c && c.user_ref === ctx.user_ref && !['dismissed', 'source_deleted'].includes(c.status)) {
					const answeredHere = S.answered.some((a) => a.thread === ctx.threadKey);
					const code = answeredHere ? 'FOLLOWUP_AFTER_FAQ' : 'FOLLOWUP';
					addReason(c, code); c.last_seen = iso(S.now);
					c.history.push({ ts: iso(S.now), action: 'update', code });
					tr('trigger', false, code, 'author follow-up: updates the case, never a reply');
					audit('case_update', { reason: code, channel: ev.channel, thread, message: id, user_ref: ctx.user_ref, case_id: c.case_id });
					return done('updated', code, { case_id: c.case_id });
				}
				if (thread && ev.channel === 'support' && !starter && S.answered.some((a) => a.thread === ctx.threadKey)) {
					const first = Object.entries(S.messages).find(([, m]) => m.thread === thread && m.user_ref === ctx.user_ref && m.ts < S.now);
					if (first) {
						const r = openCase('question', Object.assign({}, ctx, { id: first[0], sig: signature(raw), fields: fields(raw, ev.tags) }),
							['FOLLOWUP_AFTER_FAQ'], { excerpt: redact(raw, ev.attachments) });
						tr('trigger', false, 'FOLLOWUP_AFTER_FAQ', 'the asker wrote again after an automatic answer');
						audit('case_open', { reason: 'FOLLOWUP_AFTER_FAQ', channel: ev.channel, thread, message: id, user_ref: ctx.user_ref, case_id: r.c.case_id });
						return done('queued', 'FOLLOWUP_AFTER_FAQ', { case_id: r.c.case_id, excerpt: r.c.excerpt });
					}
				}
				tr('trigger', false, 'NOT_TRIGGER', S.config.phase === 'A' && starter ? 'phase A: only mentions and /faq trigger' : 'no mention, no command: chatter is ignored');
				audit('skip', { reason: 'NOT_TRIGGER', channel: ev.channel, thread, message: id, user_ref: ctx.user_ref });
				return done('ignored', 'NOT_TRIGGER');
			}
			tr('trigger', true, trigger.toUpperCase(), trigger === 'slash' ? '/faq topic:' + ev.slash : trigger === 'mention' ? '@Crucible Helper' : 'new #support post (phase B)');

			// flood: counted on triggers
			const list = (S.triggers[ctx.user_ref] || []).filter((t) => S.now - t < safety.flood_window_ms);
			list.push(S.now);
			S.triggers[ctx.user_ref] = list;
			const flood = list.length >= safety.flood_count;
			if (flood) S.mutes[ctx.user_ref] = S.now + safety.mute_ms;

			const f = fields(raw, ev.tags);
			res.fields = f;
			ctx.fields = f;
			ctx.sig = signature(raw);

			// 2. suspicious checks (not for the fixed-choice command, which carries no text)
			const codes = trigger === 'slash' ? [] : suspiciousCodes(raw, ev);
			if (flood) codes.push('FLOOD');
			if (codes.length) {
				const excerpt = defang(raw, ev.attachments);
				const r = openCase('suspicious', ctx, codes, { excerpt });
				tr('safety', false, codes.join(', '), 'isolated: no reply, no reaction, no draft; defanged excerpt only' + (flood ? '; user muted 24 h' : ''));
				audit('abstain', { reason: codes.join(','), channel: ev.channel, thread, message: id, user_ref: ctx.user_ref, suspicious: 1, case_id: r.c.case_id });
				res.reasons = codes.slice();
				return done('suspicious', codes[0], { case_id: r.c.case_id, excerpt });
			}
			if (trigger !== 'slash') tr('safety', true, 'CLEAN', 'no suspicious signal');

			// 3-4. normalize and match
			let entryId, m = null;
			if (trigger === 'slash') {
				if (!loadedAnswers[ev.slash]) { tr('match', false, 'UNKNOWN_TOPIC', 'not a FAQ id'); return done('ignored', 'UNKNOWN_TOPIC'); }
				entryId = ev.slash;
				tr('match', true, 'BY_ID', 'fixed choice, no text parsed');
			} else {
				const tokens = tokenize(raw);
				if (isChatter(tokens, raw)) {
					tr('match', false, 'CHATTER', 'greeting or thanks: not a question, not queued');
					audit('skip', { reason: 'CHATTER', channel: ev.channel, thread, message: id, user_ref: ctx.user_ref });
					return done('ignored', 'CHATTER');
				}
				m = matchFaq(tokens, raw);
				res.candidates = m.candidates; res.score = m.score === undefined ? null : m.score; res.margin = m.margin === undefined ? null : m.margin;
				if (m.result !== 'MATCH') {
					const excerpt = redact(raw, ev.attachments);
					const suggestions = m.candidates.filter((c) => c.score >= 0.4).slice(0, 3);
					const r = openCase('question', ctx, [m.result], { excerpt, suggestions });
					tr('match', false, m.result, m.candidates.length ? 'candidates: ' + m.candidates.map((c) => c.entry + ' ' + c.score.toFixed(2)).join(', ') : 'no FAQ entry passes its term groups');
					tr('queue', true, r.created ? 'CASE_OPENED' : 'CASE_UPDATED', 'abstain: private triage case ' + r.c.case_id);
					audit('abstain', { reason: m.result, channel: ev.channel, thread, message: id, user_ref: ctx.user_ref, score: res.score, margin: res.margin, case_id: r.c.case_id });
					return done('queued', m.result, { case_id: r.c.case_id, excerpt, entry: m.entry || null });
				}
				entryId = m.entry;
				tr('match', true, 'MATCH', entryId + ' score ' + m.score.toFixed(2) + ', margin ' + m.margin.toFixed(2));
			}
			res.entry = entryId;
			res.excerpt = redact(raw, ev.attachments);

			// 5. policy
			const stop = policy(ctx, entryId, trigger === 'slash', res.trace);
			if (stop === 'SHADOW_MATCH') {
				tr('policy', true, 'SHADOW_MATCH', 'shadow mode: logged, nothing sent');
				audit('shadow_match', { reason: 'SHADOW_MATCH', channel: ev.channel, thread, message: id, user_ref: ctx.user_ref, entry: entryId, faq_version: faq.version, score: res.score, margin: res.margin });
				return done('shadow', 'SHADOW_MATCH');
			}
			if (stop) {
				tr('policy', false, stop, policyNote(stop));
				audit('abstain', { reason: stop, channel: ev.channel, thread, message: id, user_ref: ctx.user_ref, entry: entryId });
				if (!stop.startsWith('DUP')) S.pendingUnanswered.push({ due: S.now + LIMITS.unansweredMs, since: S.now, ctx: slim(ctx), excerpt: res.excerpt, entry: entryId });
				return done('silent', stop);
			}
			tr('policy', true, 'OK', 'cooldowns, dedup and human-first passed');
			if (trigger === 'starter') {
				S.holds.push({ due: S.now + LIMITS.holdMs, since: S.now, ctx: slim(ctx), threadKey: ctx.threadKey, entry: entryId, excerpt: res.excerpt, m: { score: res.score, margin: res.margin } });
				tr('hold', true, 'HOLD_90S', 'phase B: wait 90 s for a person first');
				audit('hold', { reason: 'HOLD', channel: ev.channel, thread, message: id, user_ref: ctx.user_ref, entry: entryId });
				return done('held', 'HOLD', { due: iso(S.now + LIMITS.holdMs) });
			}
			const ps = preSend(ctx, entryId, trigger === 'slash', res.trace);
			if (ps.blocked) { audit('blocked', { reason: ps.blocked, channel: ev.channel, thread, message: id, entry: entryId }); return done('blocked', ps.blocked); }
			const replyId = commitSend(ctx, entryId, ps.req, m);
			return done('reply', 'MATCH', { request: ps.req, reply_id: replyId });
		}
		function slim(ctx) { return { id: ctx.id, channel: ctx.channel, thread: ctx.thread, user_ref: ctx.user_ref, threadKey: ctx.threadKey, fields: ctx.fields, sig: ctx.sig, author: ctx.author }; }
		function policyNote(code) {
			return {
				DUP_THREAD: 'the helper already answered in this thread', DUP_ENTRY: 'this entry was already sent here',
				HUMAN: 'a Team member or Nebula is in the thread', COOLDOWN_USER: 'one answer per user per 10 min',
				COOLDOWN_USER_DAY: 'five answers per user per day', COOLDOWN_CHANNEL: 'six answers per channel per hour',
				CIRCUIT_OPEN: 'global cap reached: mode switched to shadow'
			}[code] || code;
		}

		function handleEdit(ev) {
			const msg = S.messages[ev.id] || {};
			const ctx = { id: ev.id, channel: msg.channel || 'support', thread: msg.thread || null, author: null, user_ref: msg.user_ref || null };
			const res = newResult(ev, ctx);
			res.trace.push({ step: 'gates', ok: false, code: 'EDIT_IGNORED', note: 'MESSAGE_UPDATE never re-runs a reply' });
			const starter = ctx.channel === 'support' ? ctx.thread : ev.id;
			const c = starter && S.cases.find((x) => x.sources.some((s) => s.message === ev.id || (s.thread && s.thread === starter && x.case_id === caseIdFor(ctx.channel, starter))));
			if (c && !c.excerpt_purged && typeof ev.text === 'string') {
				const codes = suspiciousCodes(ev.text, ev);
				c.edited = true; c.last_seen = iso(S.now);
				if (codes.length) {
					c.kind = 'suspicious'; c.excerpt = defang(ev.text, ev.attachments);
					for (const k of codes) addReason(c, k);
					addReason(c, 'EDITED_SUSPICIOUS');
					res.trace.push({ step: 'safety', ok: false, code: codes.join(', '), note: 'edit made the case suspicious: moved and defanged' });
				} else if (c.kind === 'suspicious') {
					c.excerpt = defang(ev.text, ev.attachments);
				} else {
					c.excerpt = redact(ev.text, ev.attachments);
					res.trace.push({ step: 'queue', ok: true, code: 'EXCERPT_REFRESHED', note: 'redacted excerpt refreshed' });
				}
				c.history.push({ ts: iso(S.now), action: 'edit', code: codes.join(',') || 'EXCERPT' });
				res.case_id = c.case_id;
			}
			audit('skip', { reason: 'EDIT_IGNORED', channel: ctx.channel, thread: ctx.thread, message: ev.id });
			res.outcome = 'ignored'; res.reason = 'EDIT_IGNORED'; res.reasons = ['EDIT_IGNORED'];
			return record(res);
		}
		function handleDelete(ev) {
			const msg = S.messages[ev.id] || {};
			const ctx = { id: ev.id, channel: msg.channel || 'support', thread: msg.thread || null, author: null, user_ref: null };
			const res = newResult(ev, ctx);
			S.deleted[ev.id] = true;
			const held = S.holds.filter((h) => h.ctx.id === ev.id);
			S.holds = S.holds.filter((h) => h.ctx.id !== ev.id);
			S.pendingUnanswered = S.pendingUnanswered.filter((p) => p.ctx.id !== ev.id);
			if (held.length) res.trace.push({ step: 'hold', ok: false, code: 'SOURCE_DELETED', note: 'hold canceled: fail_if_not_exists, nothing posted' });
			let purged = 0;
			for (const c of S.cases) {
				const left = c.sources.filter((s) => s.message !== ev.id);
				if (left.length === c.sources.length) continue;
				c.sources = left;
				if (!left.length) { c.status = 'source_deleted'; c.excerpt = null; c.excerpt_purged = true; }
				c.history.push({ ts: iso(S.now), action: 'source_deleted', code: 'MESSAGE_DELETE' });
				res.case_id = c.case_id;
				res.trace.push({ step: 'queue', ok: true, code: 'EXCERPT_PURGED', note: 'case ' + c.case_id + (left.length ? ': source removed' : ': excerpt purged, case closed') });
			}
			S.bugPosts = S.bugPosts.filter((b) => b.message !== ev.id);
			const before = S.audit.length;
			S.audit = S.audit.filter((a) => a.message !== ev.id);
			purged = before - S.audit.length;
			delete S.seen[ev.id];
			delete S.messages[ev.id];
			for (const a of S.answered) if (a.message === ev.id) delete a.message;
			audit('delete_purge', { reason: 'MESSAGE_DELETE', channel: ctx.channel });
			res.trace.push({ step: 'retention', ok: true, code: 'ROWS_PURGED', note: purged + ' audit rows for the message removed' });
			res.outcome = held.length ? 'canceled' : 'purged'; res.reason = held.length ? 'SOURCE_DELETED' : 'MESSAGE_DELETE';
			res.reasons = [res.reason];
			return record(res);
		}

		// ---- time ----
		function parseDuration(d) {
			if (typeof d === 'number') return d;
			const m = String(d).match(/^(\d+(?:\.\d+)?)\s*(ms|s|m|h|d)$/);
			if (!m) throw new Error('bad duration ' + d);
			return +m[1] * { ms: 1, s: 1e3, m: 60e3, h: 3600e3, d: 86400e3 }[m[2]];
		}
		function advance(d) {
			const target = S.now + parseDuration(d);
			const out = [];
			for (;;) {
				const dues = [];
				for (const h of S.holds) dues.push({ t: h.due, kind: 'hold', h });
				for (const p of S.pendingUnanswered) dues.push({ t: p.due, kind: 'unanswered', p });
				for (const c of S.cases) if (c.status === 'deferred' && c.defer_until) dues.push({ t: Date.parse(c.defer_until), kind: 'defer', c });
				const next = dues.filter((x) => x.t <= target).sort((a, b) => a.t - b.t)[0];
				if (!next) break;
				S.now = Math.max(S.now, next.t);
				if (next.kind === 'hold') out.push(releaseHold(next.h));
				else if (next.kind === 'unanswered') out.push(...checkUnanswered(next.p));
				else {
					next.c.status = 'open'; addReason(next.c, 'DEFER_DUE'); next.c.defer_until = null;
					next.c.history.push({ ts: iso(S.now), action: 'defer_due', code: 'DEFER_DUE' });
					audit('case_action', { reason: 'DEFER_DUE', case_id: next.c.case_id });
				}
			}
			S.now = target;
			retention();
			return out.filter(Boolean);
		}
		function releaseHold(h) {
			S.holds = S.holds.filter((x) => x !== h);
			const ctx = h.ctx;
			const res = Object.assign(newResult({ kind: 'hold' }, ctx), { trigger: 'hold', entry: h.entry, excerpt: h.excerpt, score: h.m.score, margin: h.m.margin });
			res.trace.push({ step: 'hold', ok: true, code: 'HOLD_DONE', note: '90 s passed with no person in the thread' });
			const stop = policy(ctx, h.entry, false, res.trace);
			if (stop === 'SHADOW_MATCH' || stop) {
				res.trace.push({ step: 'policy', ok: false, code: stop, note: policyNote(stop) });
				audit('abstain', { reason: stop, channel: ctx.channel, thread: ctx.thread, message: ctx.id, entry: h.entry });
				res.outcome = stop === 'SHADOW_MATCH' ? 'shadow' : 'silent'; res.reason = stop; res.reasons = [stop];
				return record(res);
			}
			const ps = preSend(ctx, h.entry, false, res.trace);
			if (ps.blocked) {
				audit('blocked', { reason: ps.blocked, channel: ctx.channel, thread: ctx.thread, message: ctx.id, entry: h.entry });
				res.outcome = 'blocked'; res.reason = ps.blocked; res.reasons = [ps.blocked];
				return record(res);
			}
			res.reply_id = commitSend(ctx, h.entry, ps.req, h.m);
			res.request = ps.req; res.outcome = 'reply'; res.reason = 'MATCH'; res.reasons = ['MATCH'];
			return record(res);
		}
		function checkUnanswered(p) {
			S.pendingUnanswered = S.pendingUnanswered.filter((x) => x !== p);
			const humanAfter = S.human[p.ctx.threadKey] !== undefined && S.human[p.ctx.threadKey] >= p.since;
			const answered = S.answered.some((a) => a.thread === p.ctx.threadKey);
			if (humanAfter || answered || S.deleted[p.ctx.id]) return [];
			const r = openCase('question', p.ctx, ['UNANSWERED_24H'], { excerpt: p.excerpt, suggestions: [{ entry: p.entry, score: null }] });
			audit('case_open', { reason: 'UNANSWERED_24H', channel: p.ctx.channel, thread: p.ctx.thread, message: p.ctx.id, case_id: r.c.case_id });
			const res = Object.assign(newResult({ kind: 'timer' }, p.ctx), { trigger: 'timer', outcome: 'queued', reason: 'UNANSWERED_24H', reasons: ['UNANSWERED_24H'], case_id: r.c.case_id, excerpt: p.excerpt, entry: p.entry });
			res.trace.push({ step: 'queue', ok: true, code: 'UNANSWERED_24H', note: 'a match was held back and nobody answered in 24 h' });
			return [record(res)];
		}
		function retention() {
			const day = 86400e3;
			S.audit = S.audit.filter((a) => S.now - Date.parse(a.ts) <= 30 * day);
			for (const [k, t] of Object.entries(S.seen)) if (S.now - t > 14 * day) delete S.seen[k];
			for (const [k, m] of Object.entries(S.messages)) if (S.now - m.ts > 14 * day) delete S.messages[k];
			S.answered = S.answered.filter((a) => S.now - a.ts <= 90 * day);
			for (const [k, t] of Object.entries(S.mutes)) if (t <= S.now) delete S.mutes[k];
			S.cases = S.cases.filter((c) => {
				const closedAt = c.resolved_at ? Date.parse(c.resolved_at) : null;
				if (c.kind === 'suspicious' && !c.excerpt_purged && S.now - Date.parse(c.first_seen) > 14 * day) { c.excerpt = null; c.excerpt_purged = true; }
				if (closedAt && ['answered', 'dismissed'].includes(c.status)) {
					if (!c.excerpt_purged && S.now - closedAt > 30 * day) { c.excerpt = null; c.excerpt_purged = true; }
					if (S.now - closedAt > 90 * day) return false;
				}
				return true;
			});
		}

		// ---- Dave's case actions (design 17.4) ----
		const DISMISS = ['not-a-question', 'answered-by-community', 'off-topic', 'duplicate'];
		function caseAction(id, action, opts) {
			opts = opts || {};
			const c = findCase(id);
			if (!c) return { ok: false, error: 'NO_CASE' };
			const log = (code) => { c.history.push({ ts: iso(S.now), action, code }); audit('case_action', { reason: action.toUpperCase() + (code ? ':' + code : ''), case_id: c.case_id }); };
			const closed = ['answered', 'dismissed', 'source_deleted'].includes(c.status);
			switch (action) {
			case 'defer': {
				if (closed) return { ok: false, error: 'CLOSED' };
				const until = typeof opts.until === 'number' ? opts.until : Date.parse(opts.until);
				if (!Number.isFinite(until) || until <= S.now) return { ok: false, error: 'BAD_DATE' };
				c.status = 'deferred'; c.defer_until = iso(until);
				c.defer_note = opts.note ? stripInvisible(String(opts.note)).slice(0, 120) : null;
				log('UNTIL_' + iso(until).slice(0, 10));
				return { ok: true };
			}
			case 'dismiss': {
				if (closed) return { ok: false, error: 'CLOSED' };
				const reason = String(opts.reason || '');
				const dup = reason.match(/^duplicate:(c-[0-9a-f]{12})$/);
				if (!DISMISS.includes(reason) && !(dup && findCase(dup[1]))) return { ok: false, error: 'BAD_REASON' };
				c.status = 'dismissed'; c.resolution = reason; c.resolved_at = iso(S.now);
				log(reason);
				return { ok: true };
			}
			case 'resolve': {
				if (closed) return { ok: false, error: 'CLOSED' };
				if (c.kind === 'suspicious') return { ok: false, error: 'SUSPICIOUS_RECLASSIFY_FIRST' };
				const how = opts.faq ? 'faq:' + opts.faq : 'answered-in-discord';
				if (opts.faq && !loadedAnswers[opts.faq]) return { ok: false, error: 'BAD_ENTRY' };
				c.status = 'answered'; c.resolution = how; c.resolved_at = iso(S.now);
				log(how);
				return { ok: true };
			}
			case 'reclassify': {
				if (c.kind !== 'suspicious') return { ok: false, error: 'NOT_SUSPICIOUS' };
				const why = stripInvisible(String(opts.why || '')).trim();
				if (why.length < 3) return { ok: false, error: 'WHY_REQUIRED' };
				c.kind = 'question'; c.reclassify_why = why.slice(0, 200); addReason(c, 'RECLASSIFIED');
				log('RECLASSIFIED');
				return { ok: true };
			}
			case 'draft': {
				if (c.kind === 'suspicious') { log('REFUSED_SUSPICIOUS'); return { ok: false, error: 'SUSPICIOUS_NO_DRAFT' }; }
				if (closed) return { ok: false, error: 'CLOSED' };
				c.status = 'draft_requested';
				log('SIMULATED_NO_MODEL');
				return { ok: true, note: 'Simulated only: no model is called. The real helper would run a crucible-triage --strict preview for Dave.' };
			}
			default:
				return { ok: false, error: 'BAD_ACTION' };
			}
		}

		// ---- upstream and local bug monitor (design 18) ----
		function cleanTitle(t) {
			return stripInvisible(String(t || '').normalize('NFKC')).replace(/\s+/g, ' ').trim().slice(0, 100);
		}
		function issueRecord(i) {
			const text = [i.title, i.form && i.form.radio, i.form && i.form.version, i.form && i.form.area, i.body].filter(Boolean).join(' \n ');
			const f = fields(text, []);
			const r = byBoard(f.radio);
			const mode = (i.form && i.form.area && findMode(i.form.area) !== 'any') ? findMode(i.form.area) : f.mode;
			const pr = (i.prs || []).find((p) => p.merged);
			const inCrucible = i.source === 'crucible' ? true : f.firmware === 'unknown' ? null :
				(data.mirror.rf_in_crucible[f.firmware] === undefined ? null : data.mirror.rf_in_crucible[f.firmware]);
			const rec = {
				key: (i.source === 'rf' ? 'RF' : 'CR') + '#' + i.number, source: i.source, number: i.number,
				title: cleanTitle(i.title), state: i.state, labels: (i.labels || []).slice().sort(), radio: f.radio,
				platform: platformFor(f.radio, f.hw_rev), crucible_radio: !!(r && r.crucible), hw_rev: f.hw_rev, version: f.firmware,
				in_crucible: inCrucible, symptom: f.symptom, mode, comments: i.comments || 0,
				fix_pr: pr ? pr.number : null, fix_in_crucible: pr ? data.mirror.fixes_in_crucible.includes(pr.number) : null,
				prs: (i.prs || []).map((p) => p.number + (p.merged ? ' merged' : '')).sort()
			};
			rec.unparsed = !rec.symptom || rec.radio === 'unknown';
			rec.hash = sha256(JSON.stringify([rec.state, rec.labels, rec.title, rec.prs, rec.comments, rec.radio, rec.version, rec.symptom]));
			return rec;
		}
		function collect(name) {
			const snap = typeof name === 'string' ? data.snapshots[name] : { label: 'custom', issues: name };
			if (!snap) throw new Error('no snapshot ' + name);
			const changes = [];
			for (const raw of snap.issues) {
				const rec = issueRecord(raw);	// the body is parsed here and dropped
				const old = S.issues[rec.key];
				let diff = [];
				if (!old) diff = ['opened'];
				else if (old.hash !== rec.hash) {
					for (const l of rec.labels) if (!old.labels.includes(l)) diff.push('label+ ' + l);
					for (const l of old.labels) if (!rec.labels.includes(l)) diff.push('label- ' + l);
					if (old.state !== rec.state) diff.push(rec.state === 'closed' ? 'closed' : 'reopened');
					if (rec.comments !== old.comments) diff.push('comments ' + (rec.comments > old.comments ? '+' : '') + (rec.comments - old.comments));
					if (rec.fix_pr && rec.fix_pr !== old.fix_pr) diff.push('fix PR #' + rec.fix_pr + ' merged');
					if (old.title !== rec.title) diff.push('title changed');
					if (!diff.length) diff.push('fields changed');
				}
				if (diff.length) {
					const row = { ts: iso(S.now), key: rec.key, diff };
					S.issueChanges.push(row); changes.push(row);
				}
				S.issues[rec.key] = rec;
			}
			S.collected.push({ ts: iso(S.now), name: typeof name === 'string' ? name : 'custom' });
			audit('collect', { reason: 'COLLECT_' + String(typeof name === 'string' ? name : 'custom').toUpperCase() });
			return changes;
		}
		function clusters() {
			const members = [];
			for (const i of Object.values(S.issues)) if (i.symptom) members.push({ kind: i.source === 'rf' ? 'upstream' : 'crucible-issue', ref: i.key, radio: i.radio, platform: i.platform, version: i.version, hw_rev: i.hw_rev, symptom: i.symptom, mode: i.mode, issue: i });
			for (const b of S.bugPosts) if (b.symptom) members.push({ kind: 'discord-bugs', ref: b.key, link: b.link, radio: b.radio, platform: platformFor(b.radio, b.hw_rev), version: b.version, hw_rev: b.hw_rev, symptom: b.symptom, mode: b.mode });
			for (const c of S.cases) if (c.kind === 'question' && c.symptom && !['dismissed', 'source_deleted'].includes(c.status))
				members.push({ kind: 'discord-case', ref: c.case_id, link: c.sources[0] && c.sources[0].link, radio: c.radio, platform: platformFor(c.radio, c.hw_rev), version: c.firmware, hw_rev: c.hw_rev, symptom: c.symptom, mode: c.mode });
			const map = new Map();
			for (const m of members.filter((x) => x.platform)) {
				const id = ('r-' + m.symptom + '-' + m.mode + '-' + m.platform).toLowerCase();
				if (!map.has(id)) map.set(id, { id, symptom: m.symptom, mode: m.mode, path: m.platform, members: [], possible: [] });
				map.get(id).members.push(m);
			}
			for (const m of members.filter((x) => !x.platform)) for (const cl of map.values()) if (cl.symptom === m.symptom && cl.mode === m.mode) cl.possible.push(m);
			const out = [];
			for (const cl of map.values()) {
				const up = cl.members.filter((m) => m.kind === 'upstream');
				const local = cl.members.filter((m) => m.kind !== 'upstream');
				const open = up.filter((m) => m.issue.state === 'open');
				const confirmedUp = up.some((m) => m.issue.labels.includes('regression') || m.issue.labels.includes('confirmed') || m.issue.fix_pr);
				const inCr = up.length ? (up.some((m) => m.issue.in_crucible === true) ? 'yes' : up.every((m) => m.issue.in_crucible === false) ? 'no' : 'unknown') : 'n/a';
				const fix = up.some((m) => m.issue.fix_pr) ? (up.some((m) => m.issue.fix_pr && m.issue.fix_in_crucible) ? 'merged' : 'needs sync') : 'none';
				const versions = Array.from(new Set(local.map((m) => m.version).filter((v) => v !== 'unknown'))).sort();
				const radios = Array.from(new Set(cl.members.map((m) => m.radio))).sort();
				const act = S.riskActions[cl.id] || {};
				let level, wording;
				if (act.dismissed) { level = 'dismissed'; wording = 'Dismissed by Dave (' + act.dismissed + ').'; }
				else if (act.confirmed) { level = 'R4'; wording = 'Confirmed regression in Crucible (Dave, evidence ' + act.confirmed.evidence + ').'; }
				else if (local.length) {
					level = 'R3';
					wording = 'Crucible users report the same symptom: ' + local.length + ' report' + (local.length > 1 ? 's' : '') + ', radios ' + Array.from(new Set(local.map((m) => m.radio))).sort().join(', ') + ', versions ' + (versions.join(', ') || 'unknown') + '.';
					if (versions.length >= 2) wording += ' Possible regression across ' + versions.join(' and ') + ' per reports; unconfirmed.';
					if (local.some((m) => m.issue && m.issue.labels.includes('regression'))) wording += ' A Crucible issue carries the regression label: needs Dave\'s confirmation with evidence.';
				} else if (up.length && (open.length || confirmedUp) && inCr !== 'no') {
					level = confirmedUp ? 'R2' : 'R1';
					wording = level === 'R2' ? 'Confirmed upstream. Crucible contains the affected code: ' + inCr + '. Fix in Crucible: ' + fix + '.' : 'Unconfirmed upstream report. No Crucible report yet.';
				} else if (up.length && inCr === 'no') { level = 'watch'; wording = 'Upstream report on code Crucible does not contain yet. Check again at the next sync.'; }
				else { level = 'closed'; wording = 'Upstream issue closed; nothing open.'; }
				if (level === 'R3' && up.length) wording += ' Upstream: ' + up.map((m) => m.ref + ' ' + m.issue.state).join(', ') + '; Crucible contains the affected code: ' + inCr + '; fix in Crucible: ' + fix + '.';
				const vkey = data.verify[cl.symptom + '/' + cl.mode] ? cl.symptom + '/' + cl.mode : data.verify[cl.symptom + '/*'] ? cl.symptom + '/*' : '*';
				const isCr = (m) => data.radios.some((r) => r.board === m.radio && r.crucible);
				const target = cl.members.find((m) => m.kind !== 'upstream' && isCr(m)) || cl.members.find(isCr) || {};
				const verify = data.verify[vkey].replace('<radio>', target.radio || 'a radio on path ' + cl.path).replace('<version>', target.version && target.version !== 'unknown' ? target.version : 'the current release');
				const feat = data.feature_of[cl.symptom] === 'mode' ? cl.mode : data.feature_of[cl.symptom];
				const gaps = data.radios.filter((r) => r.crucible && r.platform === cl.path && !radios.includes(r.board) &&
					feat && ['untested', 'not written'].includes((data.coverage[r.board] || {})[feat])).map((r) => r.board + ': ' + feat + ' ' + data.coverage[r.board][feat]);
				const changes = S.issueChanges.filter((c) => cl.members.some((m) => m.ref === c.key));
				out.push({ id: cl.id, level, wording, symptom: cl.symptom, mode: cl.mode, path: cl.path, radios, versions,
					in_crucible: inCr, fix, members: cl.members.map((m) => ({ kind: m.kind, ref: m.ref, radio: m.radio, version: m.version, hw_rev: m.hw_rev, link: m.link || null })),
					possible: cl.possible.map((m) => ({ kind: m.kind, ref: m.ref })), possible_regression: level === 'R3' && versions.length >= 2,
					verify_key: vkey, verify, gaps, changes: changes.map((c) => c.key + ': ' + c.diff.join(', ')) });
			}
			const rank = { R4: 0, R3: 1, R2: 2, R1: 3, watch: 4, closed: 5, dismissed: 6 };
			return out.sort((a, b) => rank[a.level] - rank[b.level] || (a.id < b.id ? -1 : 1));
		}
		const EVIDENCE = /^https:\/\/(github\.com\/wc8mi\/crucible\/(issues|pull)\/\d+|discord\.com\/channels\/[\w-]+\/[\w-]+(\/[\w-]+)?)$/;
		function riskAction(id, action, opts) {
			opts = opts || {};
			if (!clusters().some((c) => c.id === id)) return { ok: false, error: 'NO_RISK' };
			const a = S.riskActions[id] = S.riskActions[id] || {};
			if (action === 'confirm') {
				const ev = String(opts.evidence || '').trim();
				if (!EVIDENCE.test(ev)) return { ok: false, error: 'EVIDENCE_REQUIRED' };
				a.confirmed = { evidence: ev, ts: iso(S.now) }; delete a.dismissed;
				audit('risk_action', { reason: 'CONFIRM_R4' });
				return { ok: true };
			}
			if (action === 'dismiss') {
				if (!['not-applicable', 'fixed-in-release', 'duplicate', 'cannot-reproduce'].includes(opts.reason)) return { ok: false, error: 'BAD_REASON' };
				a.dismissed = opts.reason; delete a.confirmed;
				audit('risk_action', { reason: 'DISMISS:' + opts.reason });
				return { ok: true };
			}
			if (action === 'reopen') { delete a.dismissed; delete a.confirmed; audit('risk_action', { reason: 'REOPEN' }); return { ok: true }; }
			return { ok: false, error: 'BAD_ACTION' };
		}
		function unparsed() { return Object.values(S.issues).filter((i) => i.unparsed).map((i) => ({ key: i.key, title: i.title, missing: [i.radio === 'unknown' ? 'radio' : null, !i.symptom ? 'symptom' : null, i.version === 'unknown' ? 'version' : null].filter(Boolean) })); }

		// ---- briefing (Dave only) and digest (no Discord text) ----
		function age(ts) { const h = Math.max(0, Math.round((S.now - Date.parse(ts)) / 3600e3)); return h >= 48 ? Math.round(h / 24) + ' d' : h + ' h'; }
		function escapeMd(s) { return String(s).replace(/[\\`*_{}\[\]()#+!|<>~]/g, (c) => '\\' + c); }
		function helper24() {
			const recent = S.audit.filter((a) => S.now - Date.parse(a.ts) <= 86400e3);
			return { answers: recent.filter((a) => a.event === 'sent').length, abstains: recent.filter((a) => a.event === 'abstain').length,
				queued: S.cases.filter((c) => S.now - Date.parse(c.first_seen) <= 86400e3).length,
				blocked: recent.filter((a) => a.event === 'blocked').length, mode: S.config.mode };
		}
		function brief() {
			const L = [];
			L.push('Crucible briefing ' + iso(S.now).slice(0, 10) + ' (generated ' + iso(S.now).slice(11, 16) + ' UTC, simulated, no AI)');
			L.push('Local preview for Dave only. Excerpts are redacted and escaped. Never give this file to a model.');
			L.push('');
			const qs = S.cases.filter((c) => c.kind === 'question' && ['open', 'draft_requested'].includes(c.status));
			const oldest = qs.length ? age(qs.map((c) => c.first_seen).sort()[0]) : '-';
			L.push('Needs you: ' + qs.length + ' question' + (qs.length === 1 ? '' : 's') + (qs.length ? ' (oldest ' + oldest + ')' : ''));
			for (const c of qs) {
				L.push('  ' + c.case_id + '  ' + age(c.first_seen) + '  ' + c.radio + '  ' + c.firmware + '  hw: ' + c.hw_rev + '  ' + c.reasons.join(', ') + (c.status === 'draft_requested' ? '  [draft requested]' : ''));
				if (c.excerpt) L.push('    "' + escapeMd(c.excerpt) + '"');
				for (const s of c.sources) L.push('    ' + s.link);
				const rel = c.related.length ? '   related: ' + c.related.join(', ') : '';
				if (c.suggestions.length) L.push('    suggest: ' + c.suggestions.map((s) => '--faq ' + s.entry + (s.score !== null && s.score !== undefined ? ' (' + s.score.toFixed(2) + ')' : '')).join(', ') + rel);
				else if (rel) L.push('   ' + rel);
			}
			const due = S.cases.filter((c) => c.status === 'deferred');
			L.push('');
			L.push('Deferred: ' + due.length);
			for (const c of due) L.push('  ' + c.case_id + '  until ' + c.defer_until.slice(0, 10) + (c.defer_note ? '  "' + escapeMd(c.defer_note) + '"' : ''));
			const sus = S.cases.filter((c) => c.kind === 'suspicious' && c.status === 'open');
			L.push('');
			L.push('Suspicious: ' + sus.length + ' (no draft action)');
			for (const c of sus) L.push('  ' + c.case_id + '  ' + c.reasons.join(', ') + '  ' + (c.excerpt_purged ? '[excerpt purged]' : '"' + escapeMd(c.excerpt) + '"') + '  ' + c.sources.map((s) => s.link).join(' '));
			const cl = clusters().filter((c) => !['dismissed', 'closed'].includes(c.level));
			L.push('');
			L.push('Risks (' + cl.length + ')');
			for (const r of cl) {
				L.push('  ' + r.id + '  ' + r.level + (r.possible_regression ? ', possible regression' : ''));
				L.push('    ' + r.wording);
				for (const m of r.members) {
					L.push('    - ' + m.kind + ' ' + m.ref + '  ' + m.radio + '  ' + m.version + (m.hw_rev !== 'unknown' ? '  hw ' + m.hw_rev : ''));
					if (S.issues[m.ref]) L.push('      title (untrusted): ' + escapeMd(S.issues[m.ref].title));
				}
				if (r.changes.length) L.push('    changes: ' + r.changes.join('; '));
				if (r.gaps.length) L.push('    coverage gaps: ' + r.gaps.join('; '));
				L.push('    verify: ' + r.verify);
			}
			const un = unparsed();
			if (un.length) {
				L.push('');
				L.push('Unparsed issues (add an alias or symptom term): ' + un.map((u) => u.key + ' [' + u.missing.join(', ') + ']').join(', '));
			}
			const h = helper24();
			L.push('');
			L.push('Helper last 24 h: ' + h.answers + ' answers, ' + h.abstains + ' abstains (' + h.queued + ' queued), ' + h.blocked + ' blocked, mode ' + h.mode);
			return L.join('\n');
		}
		const DIGEST_CASE_KEYS = ['case_id', 'kind', 'status', 'radio', 'firmware', 'hw_rev', 'reasons', 'links', 'age_h', 'suggestions', 'related'];
		function digest() {
			const count = (kind) => {
				const o = {};
				for (const st of ['open', 'deferred', 'answered', 'dismissed', 'draft_requested', 'source_deleted']) o[st] = S.cases.filter((c) => c.kind === kind && c.status === st).length;
				return o;
			};
			const openQs = S.cases.filter((c) => c.status === 'open');
			const items = S.cases.map((c) => {
				const it = { case_id: c.case_id, kind: c.kind, status: c.status, radio: c.radio, firmware: c.firmware, hw_rev: c.hw_rev,
					reasons: c.reasons.slice(), links: c.sources.map((s) => s.link), age_h: Math.round((S.now - Date.parse(c.first_seen)) / 3600e3),
					suggestions: c.suggestions.map((s) => s.entry), related: c.related.slice() };
				return Object.fromEntries(DIGEST_CASE_KEYS.map((k) => [k, it[k]]));
			});
			return {
				schema: 'crucible-brief/1', generated: iso(S.now), simulated: true, ai_generated: false, stale_after_hours: 26,
				note: 'No Discord text: ids, links, fields and reason codes only. Issue titles come from GitHub and are untrusted.',
				cases: { question: count('question'), suspicious: count('suspicious'),
					oldest_open_age_h: openQs.length ? Math.round((S.now - Date.parse(openQs.map((c) => c.first_seen).sort()[0])) / 3600e3) : null,
					items },
				risks: clusters().map((r) => ({ id: r.id, level: r.level, possible_regression: r.possible_regression, symptom: r.symptom, mode: r.mode, path: r.path,
					radios: r.radios, versions: r.versions, in_crucible: r.in_crucible, fix: r.fix, changes: r.changes, verify_key: r.verify_key,
					issues: r.members.filter((m) => m.kind === 'upstream' || m.kind === 'crucible-issue').map((m) => ({ ref: m.ref, title: S.issues[m.ref].title, title_untrusted: true })),
					discord_links: r.members.filter((m) => m.link).map((m) => m.link), coverage_gaps: r.gaps })),
				unparsed: unparsed().map((u) => ({ ref: u.key, missing: u.missing })),
				helper_24h: helper24()
			};
		}

		// ---- outside view ----
		function setConfig(c) {
			for (const k of ['mode', 'phase', 'stop']) if (c && c[k] !== undefined) {
				if (k === 'mode' && !['off', 'shadow', 'live'].includes(c.mode)) throw new Error('bad mode');
				if (k === 'phase' && !['A', 'B'].includes(c.phase)) throw new Error('bad phase');
				if (S.config[k] !== c[k]) audit('mode_change', { reason: k.toUpperCase() + '_' + String(c[k]).toUpperCase(), mode: k === 'mode' ? c[k] : undefined });
				S.config[k] = k === 'stop' ? !!c[k] : c[k];
			}
			return Object.assign({}, S.config);
		}
		function summary() {
			const by = (kind, st) => S.cases.filter((c) => c.kind === kind && (!st || c.status === st)).length;
			return { now: iso(S.now), mode: S.config.mode, phase: S.config.phase, stop: S.config.stop, sends: S.outbox.length,
				holds: S.holds.length, openQuestions: by('question', 'open'), openSuspicious: by('suspicious', 'open'),
				questions: by('question'), suspicious: by('suspicious'), cases: S.cases.length, audit: S.audit.length };
		}
		function exportState() { return JSON.parse(JSON.stringify(S)); }
		function reset() { S = initialState(); }

		return {
			process, advance, caseAction, riskAction, collect, clusters, brief, digest, setConfig, summary, exportState, reset,
			get now() { return S.now; }, get config() { return Object.assign({}, S.config); },
			get log() { return S.log; }, get cases() { return S.cases; }, get audit() { return S.audit; }, get outbox() { return S.outbox; },
			get issueChanges() { return S.issueChanges; }, get holds() { return S.holds.map((h) => ({ due: iso(h.due), entry: h.entry, thread: h.ctx.thread })); },
			threads: (channel) => Array.from(new Set(Object.values(S.messages).filter((m) => m.channel === channel && m.thread).map((m) => m.thread))),
			answerText: (id) => loadedAnswers[id] ? loadedAnswers[id].trim() + '\n\n' + FOOTER({ id }) : null,
			unparsed, iso, faqHash, limits: Object.assign({}, LIMITS),
			_internal: { redact, defang, suspiciousCodes: (t, ev) => suspiciousCodes(t, ev || {}), tokenize, matchFaq: (t) => matchFaq(tokenize(t), t), fields }
		};
	}

	// ---- scenario runner: the same expectations drive the page's replay and the Node tests ----
	function resolveRef(v, names) { return typeof v === 'string' && v.startsWith('@') ? names[v.slice(1)] : v; }
	function check(failures, checks, key, expected, actual) {
		const pass = JSON.stringify(expected) === JSON.stringify(actual);
		checks.push({ key, expected, actual, pass });
		if (!pass) failures.push(key);
	}
	function checkRequest(sim, res, checks, failures) {
		const r = res && res.request;
		const errs = [];
		if (!r) errs.push('no request');
		else {
			const slash = r.route.startsWith('/interactions/');
			const body = slash ? r.body.data : r.body;
			if (JSON.stringify(body.allowed_mentions) !== '{"parse":[]}') errs.push('allowed_mentions');
			if (body.embeds || body.files || body.components || body.attachments) errs.push('embeds/files/components');
			if (body.content !== sim.answerText(res.entry)) errs.push('content differs from FAQ text + footer');
			if (slash) { if (body.flags !== 64) errs.push('ephemeral flag'); }
			else {
				if (!(body.flags & 4)) errs.push('SUPPRESS_EMBEDS');
				if (!/^[0-9a-f]{25}$/.test(body.nonce) || body.enforce_nonce !== true) errs.push('nonce');
				if (!body.message_reference || body.message_reference.message_id !== res.id || body.message_reference.fail_if_not_exists !== true) errs.push('message_reference');
				if (r.route !== '/channels/' + (res.thread || 'ch-' + res.channel) + '/messages') errs.push('destination');
			}
			if (!r.simulated) errs.push('not marked simulated');
		}
		check(failures, checks, 'request invariants', [], errs);
	}
	function runStep(sim, step, names) {
		const checks = [], failures = [];
		let res = null, results = null, actionResult = null;
		if (step.config) sim.setConfig(step.config);
		if (step.send) {
			const ev = Object.assign({}, step.send);
			for (const k of ['id', 'thread']) if (ev[k]) ev[k] = resolveRef(ev[k], names) || ev[k];
			res = sim.process(ev);
			if (step.name) { names[step.name] = res.case_id; names[step.name + '.thread'] = res.thread; names[step.name + '.id'] = res.id; }
		}
		if (step.edit) res = sim.process({ kind: 'edit', id: resolveRef(step.edit.id, names), text: step.edit.text });
		if (step.remove) res = sim.process({ kind: 'delete', id: resolveRef(step.remove, names) });
		if (step.advance !== undefined) results = sim.advance(step.advance);
		if (step.collect) results = sim.collect(step.collect);
		if (step.caseAction) actionResult = sim.caseAction(resolveRef(step.caseAction.case, names), step.caseAction.do, step.caseAction);
		if (step.riskAction) actionResult = sim.riskAction(step.riskAction.risk, step.riskAction.do, step.riskAction);
		const e = step.expect || {};
		if (res) {
			for (const k of ['outcome', 'reason', 'entry', 'trigger']) if (e[k] !== undefined) check(failures, checks, k, e[k], res[k]);
			if (e.reasonsInclude) check(failures, checks, 'reasons include', e.reasonsInclude, e.reasonsInclude.filter((r) => res.reasons.includes(r)));
			if (e.request) checkRequest(sim, res, checks, failures);
			if (e.noRequest) check(failures, checks, 'no request', null, res.request);
			if (e.excerpt !== undefined) check(failures, checks, 'excerpt', e.excerpt, res.excerpt);
			for (const k of ['radio', 'firmware', 'hw_rev', 'symptom', 'mode']) if (e[k] !== undefined) check(failures, checks, k, e[k], res.fields ? res.fields[k] : null);
		}
		if (e.released) check(failures, checks, 'released', e.released, (results || []).map((r) => r.outcome + ':' + r.reason));
		if (e.changes) check(failures, checks, 'changes', e.changes, (results || []).map((c) => c.key + ' ' + c.diff.join(', ')));
		if (e.actionOk !== undefined) check(failures, checks, 'action ok', e.actionOk, !!(actionResult && actionResult.ok));
		if (e.actionError !== undefined) check(failures, checks, 'action error', e.actionError, actionResult ? actionResult.error || null : null);
		if (e.case) {
			const id = resolveRef(e.case.id || (res && res.case_id), names);
			const c = sim.cases.find((x) => x.case_id === id);
			if (e.case.exists === false) check(failures, checks, 'case exists', false, !!c);
			else if (!c) check(failures, checks, 'case exists', true, false);
			else {
				if (e.case.sameAs) check(failures, checks, 'same case', resolveRef(e.case.sameAs, names), c.case_id);
				for (const k of ['kind', 'status', 'radio', 'firmware', 'hw_rev', 'excerpt', 'excerpt_purged', 'resolution', 'symptom'])
					if (e.case[k] !== undefined) check(failures, checks, 'case.' + k, e.case[k], c[k]);
				if (e.case.sources !== undefined) check(failures, checks, 'case.sources', e.case.sources, c.sources.length);
				if (e.case.reasonsInclude) check(failures, checks, 'case.reasons include', e.case.reasonsInclude, e.case.reasonsInclude.filter((r) => c.reasons.includes(r)));
				if (e.case.suggestions) check(failures, checks, 'case.suggestions', e.case.suggestions, c.suggestions.map((s) => s.entry));
				if (e.case.related !== undefined) check(failures, checks, 'case.related', resolveRef(e.case.related, names), c.related.length ? c.related[0] : null);
			}
		}
		if (e.state) {
			const s = sim.summary();
			for (const [k, v] of Object.entries(e.state)) check(failures, checks, 'state.' + k, v, s[k]);
		}
		if (e.risk) {
			for (const want of [].concat(e.risk)) {
				const r = sim.clusters().find((x) => x.id === want.id);
				if (!r) { check(failures, checks, 'risk ' + want.id, 'present', 'missing'); continue; }
				for (const k of ['level', 'possible_regression', 'in_crucible', 'fix']) if (want[k] !== undefined) check(failures, checks, 'risk ' + want.id + '.' + k, want[k], r[k]);
				if (want.members !== undefined) check(failures, checks, 'risk ' + want.id + '.members', want.members, r.members.length);
				if (want.gaps !== undefined) check(failures, checks, 'risk ' + want.id + '.gaps', want.gaps, r.gaps);
			}
		}
		if (e.noLevel) check(failures, checks, 'no ' + e.noLevel + ' level', [], sim.clusters().filter((r) => r.level === e.noLevel).map((r) => r.id));
		if (e.unparsed) check(failures, checks, 'unparsed', e.unparsed, sim.unparsed().map((u) => u.key));
		const haystacks = { state: () => JSON.stringify(sim.exportState()), digest: () => JSON.stringify(sim.digest()), brief: () => sim.brief(), audit: () => JSON.stringify(sim.audit) };
		for (const where of Object.keys(haystacks)) {
			const ex = e[where + 'Excludes'], inc = e[where + 'Includes'];
			if (ex) { const h = haystacks[where](); check(failures, checks, where + ' excludes', [], ex.filter((s) => h.includes(s))); }
			if (inc) { const h = haystacks[where](); check(failures, checks, where + ' includes', inc, inc.filter((s) => h.includes(s))); }
		}
		return { label: step.label, pass: failures.length === 0, failures, checks, result: res, results, actionResult };
	}
	function runScenario(scenario, data, upTo) {
		const sim = createSimulator(data, { config: scenario.config, limits: scenario.limits });
		const names = {};
		const steps = [];
		const n = upTo === undefined ? scenario.steps.length : upTo;
		for (let i = 0; i < n; i++) steps.push(runStep(sim, scenario.steps[i], names));
		return { id: scenario.id, title: scenario.title, pass: steps.every((s) => s.pass), steps, sim, names };
	}

	return { createSimulator, runScenario, runStep, sha256, hmacSha256 };
});
