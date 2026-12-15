// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The Voice prompts page's pack check and load (static/js/voice-pack.js, docs/spec/voice-prompts.md 7.1): packs from
// tools/voice_pack.py (site/tests/fixtures.py), loaded into the voice area of tests/host/cpsSim, the radio's own
// CPS-fast code on the host, through codeplug/fastlink.js.

import { test } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";

import { checkPack, loadPack, VoicePackError } from "../static/js/voice-pack.js";
import { AREA_VOICE, BLOCK, FastLink } from "../static/js/codeplug/fastlink.js";
import { Link } from "../static/js/flasher/link.js";
import { concat, crc32 } from "../static/js/flasher/bytes.js";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const fx = JSON.parse(readFileSync(join(DIR, "codeplug.json"), "utf8"));
const [packA, packB] = fx.voice.map((p) => new Uint8Array(readFileSync(p)));

// cpsSim on its stdin and stdout as a serial stream; the flash it leaves is returned by close()
function simRadio(flash = null) {
	const d = mkdtempSync(join(tmpdir(), "rfoundry-voice-"));
	const dump = join(d, "flash.bin");
	const args = flash ? ["--image", flash, "--dump", dump] : ["--populate", "--dump", dump];
	const p = spawn(fx.cpssim, args, { stdio: ["pipe", "pipe", "inherit"] });
	const s = {
		buf: new Uint8Array(0),
		writes: [],
		clear() { s.buf = new Uint8Array(0); },
		take(n) {
			const o = s.buf.slice(0, n);
			s.buf = s.buf.slice(n);
			return o;
		},
		async write(data) {
			s.writes.push(data);
			p.stdin.write(data);
		},
		async close() {
			const done = new Promise((r) => p.on("close", r));
			p.stdin.end();
			await done;
			const out = new Uint8Array(readFileSync(dump));
			rmSync(d, { recursive: true, force: true });
			return { flash: out, dump };
		},
	};
	p.stdout.on("data", (b) => { s.buf = concat(s.buf, new Uint8Array(b)); });
	return s;
}

async function fastOn(s) {
	const fast = new FastLink(new Link(s, { timeout: 2000 }));
	assert.ok(await fast.info(), "the sim speaks CPS-fast");
	return fast;
}

const VOICE_AT = 0xF40000;	// cpsSim's voice area (tests/host/cpsSim.c)

test("a pack the tool built passes the page's check; damage and other files don't", () => {
	const info = checkPack(packA);
	assert.deepEqual(info, { lang: "en", version: 202612031, clips: info.clips, size: packA.length, name: "fixture" });
	assert.ok(info.clips > 0);
	const fails = (bytes, key) => assert.throws(() => checkPack(bytes), (e) => e instanceof VoicePackError && e.translationKey === key);
	fails(new TextEncoder().encode("not a voice pack at all, just some text in a file"), "tools.voice.err.not_pack");
	const head = packA.slice();
	head[16] ^= 1;	// the version: the header CRC fails
	fails(head, "tools.voice.err.damaged");
	const body = packA.slice();
	body[body.length - 1] ^= 1;
	fails(body, "tools.voice.err.damaged");
	fails(packA.subarray(0, packA.length - 1), "tools.voice.err.damaged");
});

test("the page loads a pack into the voice area, header block last; the codeplug stays", async () => {
	const s = simRadio();
	const fast = await fastOn(s);
	assert.equal(fast.limits.voice, 0xC0000);
	const before = await fast.sums(0, 16);
	const steps = [];
	const r = await loadPack(fast, packA, (n, total) => steps.push([n, total]));
	const n = Math.ceil(packA.length / BLOCK);
	assert.equal(r.blocks, n);
	assert.deepEqual(steps.at(-1), [n, n]);
	assert.deepEqual(await fast.sums(0, 16), before, "the codeplug untouched");
	assert.deepEqual(await loadPack(fast, packA), { blocks: 0, bytes: 0 }, "the same pack again moves nothing");
	const { flash } = await s.close();
	assert.deepEqual(flash.subarray(VOICE_AT, VOICE_AT + packA.length), packA);
});

test("a new version of the same pack moves the header block only, which its CRC-32 can't show", async () => {
	assert.equal(crc32(packA.subarray(0, BLOCK)), crc32(packB.subarray(0, BLOCK)), "the fixture shows the case");
	const s = simRadio();
	const fast = await fastOn(s);
	await loadPack(fast, packA);
	const written = [];
	const write = fast.write.bind(fast);
	fast.write = async (a, bytes) => { written.push(a); return write(a, bytes); };
	const r = await loadPack(fast, packB);
	assert.equal(r.blocks, 1);
	assert.deepEqual(written, [0]);
	const { flash } = await s.close();
	assert.deepEqual(flash.subarray(VOICE_AT, VOICE_AT + packB.length), packB);
});

test("every other changed block goes before the header block", async () => {
	const s = simRadio();
	const fast = await fastOn(s);
	const order = [];
	const write = fast.write.bind(fast);
	fast.write = async (a, bytes) => { order.push(a); return write(a, bytes); };
	await loadPack(fast, packA);
	assert.equal(order.at(-1), 0);
	assert.equal(order.indexOf(0), order.length - 1);
	await s.close();
});

test("a radio without a voice area, and a pack larger than the area, are refused before anything is sent", async () => {
	const fake = { limits: { voice: 0 } };
	await assert.rejects(loadPack(fake, packA), (e) => e.translationKey === "tools.voice.err.no_area");
	fake.limits.voice = BLOCK;
	await assert.rejects(loadPack(fake, packA), (e) => e.translationKey === "tools.voice.err.too_big" &&
		e.translationParams.area === BLOCK);
});

test("a write that fails mid-load aborts the session, and the radio is left with no pack", async () => {
	const s = simRadio();
	const fast = await fastOn(s);
	await loadPack(fast, packA);
	let aborted = 0, n = 0;
	const write = fast.write.bind(fast), abort = fast.abort.bind(fast);
	fast.write = async (a, bytes) => {
		if (n++ === 1) throw new Error("cable pulled");
		return write(a, bytes);
	};
	fast.abort = async () => { aborted++; return abort(); };
	// a pack whose every block differs from A's: a header and body of another language
	const other = packA.slice();
	other.set(new TextEncoder().encode("xx\0\0\0\0\0\0"), 8);
	other.set(new Uint8Array(4).fill(0), 60);
	const crc = crc32(other.subarray(0, 60));
	new DataView(other.buffer).setUint32(60, crc, true);
	for (let a = BLOCK; a < other.length; a += 7) other[a] ^= 0x55;
	await assert.rejects(loadPack(fast, other), /cable pulled/);
	assert.equal(aborted, 1);
	const head = await fast.read(0, AREA_VOICE);
	assert.ok(head.every((x) => x === 0xFF), "the old header is erased: no pack");
	await s.close();
});
