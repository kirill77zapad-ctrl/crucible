// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The recorder's frontend against a fake radio behind a fake Go bridge: link.js's framing through GoStream, replies in
// pieces and out of order, malformed and wrong-sequence replies, an older firmware, a radio that stops answering,
// restarts or goes away, and the sampler's schedule.
//   node --test tools/debug-recorder/frontend/test/   (after go run ./cmd/vendorjs)

import { test } from "node:test";
import assert from "node:assert/strict";
import { frame, parseFrames, CMD, Link } from "../shared/flasher/link.js";
import { concat, fromHex, toHex } from "../shared/flasher/bytes.js";
import { GoStream } from "../gostream.js";
import { Sampler, why, hearingDmrCall, callerLabel } from "../sampler.js";

const enc = (s) => new TextEncoder().encode(s);
const PLAN = { sections: [{ id: 0, name: "core", every: 1 }, { id: 6, name: "link", every: 1 }, { id: 44, name: "scan", every: 2 }] };

// A radio: answers by command; opts change what goes on the wire
class FakePeer {
	constructor(opts = {}) {
		this.opts = opts;
		this.uptime = 1000;
		this.asked = [];
		this.n = 0;
	}

	reply(cmd, seq, p) {
		const ok = (text) => frame(cmd | 0x80, seq, concat(Uint8Array.of(0), enc(text)));
		const status = (s) => frame(cmd | 0x80, seq, Uint8Array.of(s));
		if (cmd === CMD.VERSION) return ok(`proto=1\nview=8\ngit=5277f73a\nboard=SIM-RADIO\nuptime_ms=${this.uptime}\n`);
		if (cmd === CMD.SUPPORT) {
			if (this.opts.old) return status(1);
			return p[0] === 0 ? ok("source=official\nhw.mcu=STM32F4\n") : ok(`image.state=done\nimage.sha256=${"ab".repeat(32)}\n`);
		}
		if (cmd === CMD.GET_VIEW) {
			const up = this.uptime;
			const head = Uint8Array.of(0, up & 0xFF, (up >> 8) & 0xFF, (up >> 16) & 0xFF, up >>> 24, 0xFF);
			const o = this.opts;
			if (p[0] === 3 && (o.old || o.noCall)) return status(2);
			const text = { 0: `section=core\nstate=${o.state || "rx"}\nmode=${o.mode || "fm"}\nsql_close=${o.sql ?? 1}\nrx_hz=442100000\nrssi_dbm=-85\n`,
				2: `section=dmr\ndmr.state=${o.dmrState || "idle"}\n`,
				3: `section=dmr_call\ncall.src=3119999\ncall.src_name=${o.callName ?? "SIM CALLER"}\ncall.alias=SIM ALIAS\ncall.alias_complete=1\nlast.src_name=OLD CALLER\ncall.gps_valid=1\ncall.gps_lat=42.1234567\n`,
				6: `section=link\nuptime_ms=${up}\nui.backlight=1\n`,
				44: this.opts.wrongSection ? "section=power\n" : "section=scan\nscan.quiet=2\n" }[p[0]];
			if (p[0] === 44 && this.opts.old) return status(2);
			return frame(cmd | 0x80, seq, concat(head, enc(text)));
		}
		return status(1);
	}

	// What goes back for one request frame, as wire chunks
	answer(bytes) {
		const out = [];
		for (const f of parseFrames(bytes)) {
			this.asked.push(f.cmd);
			if (this.opts.silent) continue;
			let r = this.reply(f.cmd, f.seq, f.payload);
			if (this.opts.badCrc) r[r.length - 1] ^= 0xFF;
			if (this.opts.wrongSeq) r = this.reply(f.cmd, (f.seq + 1) & 0xFF, f.payload);
			if (this.opts.staleFirst) out.push(this.reply(f.cmd, (f.seq - 1) & 0xFF, f.payload));
			if (this.opts.garbage) out.push(Uint8Array.of(0xA5, 0x00, 0xE0, 0x41));
			if (this.opts.half) r = r.subarray(0, r.length >> 1);
			out.push(r);
		}
		const all = concat(...out, new Uint8Array(0));
		if (!this.opts.split) return [all];
		const pieces = [];
		for (let i = 0; i < all.length; i += this.opts.split) pieces.push(all.subarray(i, i + this.opts.split));
		return pieces;
	}
}

// A Go bridge standing in for the Wails calls and events: numbered chunks, optionally delivered in reverse
function bridge(peer, { reverse = false } = {}) {
	let stream;
	let n = 0;
	const api = {
		sent: [],
		async send(hex) {
			api.sent.push(hex);
			const chunks = peer.answer(fromHex(hex)).map((c) => ({ n: n++, hex: toHex(c) }));
			if (reverse) chunks.reverse();
			setTimeout(() => { for (const c of chunks) stream.chunk(c); }, 1);
		},
		async disconnect() { stream.end("closed"); },
	};
	stream = new GoStream(api);
	return { stream, api, link: new Link(stream, { timeout: 120 }) };
}

function memorySink() {
	const sink = { factsList: [], samples: [], states: [] };
	sink.facts = (f) => { sink.factsList.push(f); };
	sink.sample = (x) => { sink.samples.push(x); };
	sink.status = (state) => { sink.states.push(state); };
	return sink;
}

test("a framed exchange through the bridge, in pieces and out of order", async () => {
	const peer = new FakePeer({ split: 3 });
	const { link, stream } = bridge(peer, { reverse: true });
	const sink = memorySink();
	const sm = new Sampler({ link, stream, plan: PLAN, sink });
	const facts = await sm.readFacts();
	assert.equal(facts.version.board, "SIM-RADIO");
	assert.equal(facts.support["hw.mcu"], "STM32F4");
	assert.equal(facts.image_sha256, "ab".repeat(32));
	assert.deepEqual(facts.errors, {});
	const s = await sm.readSample(0);
	assert.equal(s.sections.link.uptime_ms, "1000");
	assert.equal(s.radio_ms.link, 1000);
	assert.equal(s.sections.scan["scan.quiet"], "2");
	assert.deepEqual(s.errors, {});
	const s1 = await sm.readSample(1);
	assert.equal(s1.sections.scan, undefined, "scan is read every second sample only");
	assert.deepEqual(peer.asked, [CMD.VERSION, CMD.SUPPORT, CMD.SUPPORT, CMD.GET_VIEW, CMD.GET_VIEW, CMD.GET_VIEW, CMD.GET_VIEW, CMD.GET_VIEW]);
});

test("stale and garbage bytes before the reply are skipped", async () => {
	const { link, stream } = bridge(new FakePeer({ staleFirst: true, garbage: true, split: 5 }));
	const v = await link.version();
	assert.equal(v.board, "SIM-RADIO");
	assert.equal(stream.buf.length, 0, "the reply was taken");
});

for (const [name, opts] of [["a wrong sequence number", { wrongSeq: true }], ["a bad CRC", { badCrc: true }],
	["half a frame", { half: true }], ["silence", { silent: true }]]) {
	test(`${name} is no answer`, async () => {
		const { link, stream } = bridge(new FakePeer(opts));
		const sm = new Sampler({ link, stream, plan: PLAN, sink: memorySink() });
		const s = await sm.readSample(0);
		assert.deepEqual(Object.keys(s.sections), []);
		assert.equal(s.errors.link, "no answer");
		assert.equal(s.silent, s.asked);
	});
}

test("an older firmware: missing parts are named, not invented", async () => {
	const { link, stream } = bridge(new FakePeer({ old: true }));
	const sm = new Sampler({ link, stream, plan: PLAN, sink: memorySink() });
	const f = await sm.readFacts();
	assert.equal(f.errors.support, "not in this firmware");
	assert.equal(f.image_sha256, "");
	const s = await sm.readSample(0);
	assert.equal(s.errors.scan, "status 2 (bad argument)");
	assert.ok(s.sections.link);
});

test("a section answered under another name is not recorded", async () => {
	const { link, stream } = bridge(new FakePeer({ wrongSection: true }));
	const s = await new Sampler({ link, stream, plan: PLAN, sink: memorySink() }).readSample(0);
	assert.equal(s.sections.scan, undefined);
	assert.match(s.errors.scan, /section power/);
});

test("the run notices silence, recovery, a restart and the end of the port", async () => {
	const peer = new FakePeer();
	const { link, stream } = bridge(peer);
	const sink = memorySink();
	const sm = new Sampler({ link, stream, plan: PLAN, sink, intervalMs: 5, onSample: (x) => {
		const n = sink.samples.length;
		if (n === 2) peer.opts.silent = true;
		if (n === 4) { peer.opts.silent = false; peer.uptime = 50; }	// back, after a restart
		if (n === 6) stream.end("the port closed (the radio was unplugged or turned off)");
		peer.uptime += 10;
	} });
	const end = await sm.run();
	assert.equal(end, "lost");
	assert.deepEqual(sink.states, ["no_answer", "answering"]);
	assert.equal(sink.factsList.length, 2, "facts read again after the restart");
	assert.ok(sink.samples.every((x) => x.asked === undefined), "bookkeeping stays out of the record");
	await assert.rejects(stream.write(Uint8Array.of(1)), /unplugged/);
});

test("stop ends the run between samples, with no catch-up burst", async () => {
	const { link, stream } = bridge(new FakePeer());
	const sink = memorySink();
	let clock = 0;
	const sm = new Sampler({ link, stream, plan: PLAN, sink, intervalMs: 60000, now: () => clock });
	const done = sm.run({ facts: false });
	await new Promise((r) => setTimeout(r, 50));
	clock += 10 * 60000;	// the machine slept for ten intervals
	sm.stop();
	assert.equal(await done, "stopped");
	assert.equal(sink.samples.length, 1);
});

test("the stream keeps its buffer bounded and drops nothing in order", () => {
	const s = new GoStream({ async send() {}, async disconnect() {} });
	s.chunk({ n: 1, hex: "02" });
	assert.equal(s.buf.length, 0, "waits for chunk 0");
	s.chunk({ n: 0, hex: "01" });
	assert.deepEqual([...s.buf], [1, 2]);
	s.chunk({ n: 0, hex: "ff" });
	assert.deepEqual([...s.buf], [1, 2], "a repeated chunk is ignored");
	s.chunk({ n: 2, hex: "00".repeat(70000) });
	assert.equal(s.buf.length, 65536);
	assert.ok(s.overflow > 0);
});

test("why names the status", () => {
	assert.equal(why(new Error("x")), "x");
});

const DMR_PLAN = { sections: [{ id: 0, name: "core", every: 1 }, { id: 2, name: "dmr", every: 1 }], display: [{ id: 3, name: "dmr_call", every: 0 }] };

// Runs n samples and returns what the sink and the window got
async function runSamples(peer, n, onEach = () => {}) {
	const { link, stream } = bridge(peer);
	const sink = memorySink();
	const shown = [];
	const sm = new Sampler({ link, stream, plan: DMR_PLAN, sink, intervalMs: 5, onSample: (rec, extra) => {
		shown.push(extra.caller);
		onEach(shown.length, peer);
		if (shown.length >= n) sm.stop();
	} });
	await sm.run({ facts: false });
	return { sink, shown, asked: peer.asked };
}

const views = (asked, n) => asked.filter((c) => c === CMD.GET_VIEW).length;

test("the caller is read only during a received DMR call, and only for the window", async () => {
	const { sink, shown, asked } = await runSamples(new FakePeer({ mode: "dmr", dmrState: "rx" }), 3);
	assert.deepEqual(shown, ["SIM CALLER", "SIM CALLER", "SIM CALLER"]);
	assert.equal(views(asked), 3 * 3, "core, dmr and dmr_call each sample");
	const recorded = JSON.stringify(sink.samples);
	for (const s of ["SIM CALLER", "SIM ALIAS", "OLD CALLER", "3119999", "dmr_call", "42.1234567"]) {
		assert.ok(!recorded.includes(s), `the recording got ${s}`);
	}
});

for (const [name, opts] of [["another slot's call (rx_other)", { mode: "dmr", dmrState: "rx_other" }],
	["a DMR transmission", { mode: "dmr", state: "tx", dmrState: "tx" }],
	["a refused transmission", { mode: "dmr", state: "tx_denied", dmrState: "rx" }],
	["DMR idle", { mode: "dmr", dmrState: "idle" }],
	["an FM channel whose DMR view says rx", { mode: "fm", dmrState: "rx", sql: 0 }]]) {
	test(`no caller read on ${name}`, async () => {
		const { shown, asked } = await runSamples(new FakePeer(opts), 3);
		assert.deepEqual(shown, ["", "", ""]);
		assert.equal(views(asked), 3 * 2, "no dmr_call request");
	});
}

test("a firmware without dmr_call is asked once, then not again", async () => {
	const { shown, asked } = await runSamples(new FakePeer({ mode: "dmr", dmrState: "rx", noCall: true }), 4);
	assert.deepEqual(shown, ["", "", "", ""]);
	assert.equal(views(asked), 4 * 2 + 1);
});

test("the caller label: a name, else a complete alias; never a number, the last call or a position", () => {
	assert.equal(callerLabel({ "call.src_name": " SIM CALLER ", "call.alias": "X", "call.alias_complete": "1" }), "SIM CALLER");
	assert.equal(callerLabel({ "call.src_name": "", "call.alias": "SIM ALIAS", "call.alias_complete": "1" }), "SIM ALIAS");
	assert.equal(callerLabel({ "call.src_name": "", "call.alias": "SIM AL", "call.alias_complete": "0" }), "");
	assert.equal(callerLabel({ "call.src": "3119999", "last.src_name": "OLD CALLER", "call.dst_name": "TG", "call.gps_lat": "1" }), "");
	assert.equal(callerLabel({ "call.src_name": "A\u0007B" + "x".repeat(80) }).length, 40);
	assert.ok(hearingDmrCall({ core: { mode: "dmr", state: "rx" }, dmr: { "dmr.state": "rx" } }));
	assert.ok(!hearingDmrCall({ core: { mode: "dmr", state: "rx" } }), "an older firmware without the dmr section");
});
