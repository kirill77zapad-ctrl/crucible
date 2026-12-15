// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// What the recorder asks the radio, and when. Every request goes through link.js's Link (the site's debug link client,
// docs/spec/debuglink.md), one at a time: VERSION, SUPPORT INFO and the image hash once at the start (and again after
// the radio restarts), then a sample every interval: the GET_VIEW sections of the plan Go gives, each every n-th
// sample. A section the firmware lacks is recorded as missing, with why. No catch-up bursts: a late sample moves the
// schedule on.

import { CMD, LinkError, parseKv } from "./shared/flasher/link.js";
import { u32le } from "./shared/flasher/bytes.js";

const STATUS = { 1: "unknown command", 2: "bad argument", 3: "busy", 4: "not in this firmware", 5: "bad CRC", 6: "request too long", 7: "refused" };

// Why a request failed, as the recording says it
export function why(e) {
	if (e instanceof LinkError && e.status !== undefined) return `status ${e.status} (${STATUS[e.status] || "unknown status"})`;
	if (e instanceof LinkError) return "no answer";
	return String(e?.message || e);
}

const noAnswer = (e) => e instanceof LinkError && e.status === undefined;

// The longest caller label the status line shows
const CALLER_MAX = 40;

// Whether a sample shows the radio receiving a DMR call: the channel is DMR, the radio receives, and the DMR layer
// has a call for us (dmr.state rx; rx_other is another slot or color code, so it names nobody we hear)
export function hearingDmrCall(sections) {
	const core = sections?.core, dmr = sections?.dmr;
	return core?.mode === "dmr" && core?.state === "rx" && dmr?.["dmr.state"] === "rx";
}

// The caller's label from a dmr_call reply: the name the radio found for the caller, else the talker alias once it
// is complete. Never the number, the destination, the last call or the position.
export function callerLabel(kv) {
	const clean = (v) => String(v || "").replace(/[\u0000-\u001f\u007f]/g, "").trim().slice(0, CALLER_MAX);
	const name = clean(kv?.["call.src_name"]);
	if (name) return name;
	if (kv?.["call.alias_complete"] === "1") return clean(kv?.["call.alias"]);
	return "";
}

export class Sampler {
	// link: a Link on the stream; plan: { sections: [{id, name, every}] }; sink: { facts(f), sample(s), status(state,
	// detail) }, each may return a promise; intervalMs: time between sample starts. onSample(record, { caller }) gets
	// each sample as recorded, and the caller label read for the status line only: it never goes to the sink.
	constructor({ link, stream, plan, sink, intervalMs = 2000, now = () => Date.now(), onSample = () => {} }) {
		Object.assign(this, { link, stream, plan, sink, intervalMs, now, onSample });
		this.callerSection = (plan.display || []).find((s) => s.name === "dmr_call") || null;
		this.callerOk = true;	// false once the firmware said it has no such section: it is not asked again
		this.stopped = false;
		this.wakeUp = null;
		this.seq = 0;
		this.answering = true;
		this.lastUptime = null;
	}

	async readFacts() {
		const errors = {};
		let version = {}, support = {}, sha = "";
		try {
			version = await this.link.version();
		} catch (e) {
			errors.version = why(e);
		}
		try {
			support = await this.link.support();
			if (support === null) {
				support = {};
				errors.support = "not in this firmware";
			}
		} catch (e) {
			errors.support = why(e);
			support = {};
		}
		if (Object.keys(support).length) {
			try {
				sha = (await this.link.imageHash()) || "";
				if (!sha) errors.image_sha256 = "not reported";
			} catch (e) {
				errors.image_sha256 = why(e);
			}
		}
		const facts = { version, support, image_sha256: sha, errors };
		await this.sink.facts(facts);
		return facts;
	}

	async readSample(n) {
		const t0 = this.now();
		const sections = {}, radio_ms = {}, errors = {};
		let asked = 0, silent = 0;
		for (const s of this.plan.sections) {
			if (n % (s.every || 1) !== 0) continue;
			if (this.stopped || this.stream.lost) break;
			asked++;
			try {
				const r = await this.link.request(CMD.GET_VIEW, Uint8Array.of(s.id));
				if (r.length < 5) {
					errors[s.name] = "short reply";
					continue;
				}
				const kv = parseKv(new TextDecoder().decode(r.subarray(5)));
				if (kv.section !== s.name) {
					errors[s.name] = `the radio answered with section ${kv.section || "(none)"}`;
					continue;
				}
				sections[s.name] = kv;
				radio_ms[s.name] = u32le(r, 0);
			} catch (e) {
				errors[s.name] = why(e);
				if (noAnswer(e)) silent++;
			}
		}
		return { seq: n, sections, radio_ms, errors, duration_ms: this.now() - t0, asked, silent };
	}

	// The caller of the DMR call this sample shows being received, for the status line. One GET_VIEW dmr_call, only
	// then; a firmware that refuses it is not asked again. "" when there is no label.
	async readCaller(sections) {
		if (!this.callerSection || !this.callerOk || !hearingDmrCall(sections) || this.stopped || this.stream.lost) return "";
		try {
			const r = await this.link.request(CMD.GET_VIEW, Uint8Array.of(this.callerSection.id));
			if (r.length < 5) return "";
			const kv = parseKv(new TextDecoder().decode(r.subarray(5)));
			if (kv.section !== this.callerSection.name) {
				this.callerOk = false;
				return "";
			}
			return callerLabel(kv);
		} catch (e) {
			if (e instanceof LinkError && e.status !== undefined) this.callerOk = false;
			return "";
		}
	}

	// Waits ms, or less when stopped
	wait(ms) {
		return new Promise((ok) => {
			const t = setTimeout(() => { this.wakeUp = null; ok(); }, Math.max(0, ms));
			this.wakeUp = () => { clearTimeout(t); this.wakeUp = null; ok(); };
		});
	}

	stop() {
		this.stopped = true;
		this.wakeUp?.();
	}

	// Samples until stopped or the port is gone. Resolves with why it ended: "stopped" or "lost".
	async run({ facts = true } = {}) {
		if (facts && !this.stopped && !this.stream.lost) await this.readFacts();
		let due = this.now();
		while (!this.stopped) {
			if (this.stream.lost) return "lost";
			const s = await this.readSample(this.seq);
			if (this.stopped && !Object.keys(s.sections).length) break;
			if (this.stream.lost && !Object.keys(s.sections).length) return "lost";
			const allSilent = s.asked > 0 && s.silent === s.asked;
			if (allSilent && this.answering) {
				this.answering = false;
				await this.sink.status("no_answer", "the radio stopped answering");
			} else if (!allSilent && !this.answering) {
				this.answering = true;
				await this.sink.status("answering", "the radio answers again");
			}
			const { asked, silent, ...record } = s;
			await this.sink.sample(record);
			const caller = await this.readCaller(s.sections);
			this.onSample(record, { caller });
			this.seq++;
			const up = Number(s.sections.link?.uptime_ms);
			if (Number.isFinite(up) && s.sections.link) {
				// a restart: the radio's identity may have changed with it (another firmware), so read it again
				if (this.lastUptime !== null && up < this.lastUptime && !this.stopped) await this.readFacts();
				this.lastUptime = up;
			}
			due += this.intervalMs;
			const now = this.now();
			if (due < now) due = now;
			await this.wait(due - now);
		}
		return "stopped";
	}
}
