// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The codeplug regression check (docs/dev/cps-and-codeplug.md "Regression check"). Each golden codeplug
// (cpgoldens.mjs) is built by the Codeplug Editor, read by the radio's own codeplug code (cpsSim --detail, under the
// sanitizers) and by the editor's decoder (cpdump.mjs), and:
//   - its image's SHA-256 and the radio's dump match tests/vectors/codeplug/<name>.txt (RFOUNDRY_CP_GOLDEN=update
//     rewrites them: review the diff);
//   - the editor reads it as the radio does, and writes it back to the same bytes;
//   - each build with a channel kind's switch off reads it without a fault, every channel's record as the full build
//     reads it, a channel of the missing kind as that kind, unsupported, never as a plain DMR or FM channel;
//   - each radio Crucible ships (crucible.toml [radios]; every radio with a codeplug upstream) reads it at its own
//     codeplug base with its own power levels, as the editor's Made For says, and its band edges and modes are the
//     editor's.
// Fixtures from site/tests/fixtures.py; run with site/tests/run.sh.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, writeFileSync, mkdtempSync, rmSync, existsSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { join, dirname } from "node:path";
import { tmpdir } from "node:os";
import { fileURLToPath } from "node:url";

import { decode, encode, newChannel } from "../static/js/codeplug/model.js";
import { radioTargets, powerOn, channelOn } from "../static/js/codeplug/targets.js";
import { kindRow } from "../static/js/codeplug/modes.js";
import { detail } from "./cpdump.mjs";
import { GOLDENS } from "./cpgoldens.mjs";

const DIR = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const fx = JSON.parse(readFileSync(join(DIR, "codeplug.json"), "utf8"));
const VECTORS = join(dirname(fileURLToPath(import.meta.url)), "..", "..", "tests", "vectors", "codeplug");
const UPDATE = process.env.RFOUNDRY_CP_GOLDEN === "update";
const full = fx.cpdump.find((d) => d.off === null);
const offs = fx.cpdump.filter((d) => d.off !== null);

const HEADER = (name) => [
	// REUSE-IgnoreStart: the golden file's header, not this file's
	"# SPDX-License-Identifier: GPL-3.0-or-later",
	// REUSE-IgnoreEnd
	"# Copyright (c) 2026 David Behnke",
	`# The codeplug regression check's golden "${name}" (site/tests/cpgoldens.mjs): what the radio reads of it`,
	"# (tests/host/cpsSim --detail). Written by RFOUNDRY_CP_GOLDEN=update site/tests/run.sh; review every change.",
];

const sha = (b) => createHash("sha256").update(b).digest("hex");

// The radio's dump of an image by one of the cpsSim builds; a sanitizer report fails the run
function dump(prog, bytes) {
	const d = mkdtempSync(join(tmpdir(), "rfoundry-cpcheck-"));
	try {
		const f = join(d, "image.bin");
		writeFileSync(f, bytes);
		const r = spawnSync(prog, ["--image", f, "--detail"], { encoding: "utf8" });
		assert.equal(r.status, 0, `${prog}: ${r.stderr}`);
		assert.equal(r.stderr, "", `${prog} reported: ${r.stderr}`);
		return r.stdout;
	} finally {
		rmSync(d, { recursive: true, force: true });
	}
}

const lines = (text, word) => text.split("\n").filter((l) => l.startsWith(word + " "));
const field = (line, name) => line.match(new RegExp(` ${name} (\\S+)`))?.[1];

const images = Object.fromEntries(Object.entries(GOLDENS).map(([name, build]) => [name, build()]));

test("the dump builds: every mode, and each kind switch Crucible may turn off", () => {
	assert.ok(full, "fixtures: no full dump");
	assert.ok(full.kinds.length > 0);
	for (const d of offs) assert.ok(d.kinds.length < full.kinds.length, `${d.off} off still runs every kind`);
});

for (const [name, img] of Object.entries(images)) {
	test(`golden ${name}: the radio's dump and the image match tests/vectors/codeplug`, () => {
		const text = dump(full.program, img.bytes);
		const want = [...HEADER(name), `# image sha256 ${sha(img.bytes)}`, ...text.replace(/\n$/, "").split("\n")].join("\n") + "\n";
		const path = join(VECTORS, `${name}.txt`);
		if (UPDATE) writeFileSync(path, want);
		assert.ok(existsSync(path), `no golden ${path}: run with RFOUNDRY_CP_GOLDEN=update`);
		const got = readFileSync(path, "utf8");
		assert.equal(got.match(/^# image sha256 (\w+)$/m)?.[1], sha(img.bytes), "the editor wrote other bytes: review, then update");
		assert.equal(want, got);
	});

	test(`golden ${name}: the editor reads it as the radio does, and writes it back unchanged`, () => {
		const m = decode(img);
		assert.equal(detail(m, [], [], { built: new Set(full.kinds) }), dump(full.program, img.bytes));
		assert.deepEqual(encode(m).bytes, img.bytes);
	});

	for (const d of offs) {
		test(`golden ${name}: with ${d.off} off it reads safely, the missing kind unsupported`, () => {
			const all = dump(full.program, img.bytes), part = dump(d.program, img.bytes);
			assert.equal(detail(decode(img), [], [], { built: new Set(d.kinds) }), part, "the editor's twin");
			// every record as the full build reads it: a tagged channel never becomes a plain one
			assert.deepEqual(lines(part, "channel"), lines(all, "channel"));
			const modes = lines(part, "mode"), want = lines(all, "mode");
			assert.equal(modes.length, want.length, "every tagged channel keeps its kind");
			for (const [i, l] of modes.entries()) {
				const kind = Number(field(l, "kind"));
				assert.equal(kind, Number(field(want[i], "kind")));
				if (!d.kinds.includes(kind)) assert.equal(field(l, "runs"), "0", l);
			}
		});
	}
}

test("trunking: a Crucible build reads both trunked kinds as unsupported, and the editor agrees", () => {
	const off = new Set(offs.map((d) => d.off));
	assert.ok(off.has("DMR_TRUNK") && off.has("P25_TRUNK"), "Crucible builds trunking off (config/crucible.mk)");
	for (const sw of ["DMR_TRUNK", "P25_TRUNK"]) {
		const d = offs.find((x) => x.off === sw);
		const modes = lines(dump(d.program, images.trunk.bytes), "mode");
		const kind = sw === "DMR_TRUNK" ? "1" : "3";
		const l = modes.find((x) => field(x, "kind") === kind);
		assert.ok(l, `no kind ${kind} line`);
		assert.equal(field(l, "runs"), "0");
	}
});

test("another editor's layout: its channels unsupported, the signs counted, our no-key AES still ours", () => {
	const text = dump(full.program, images.other.bytes);
	const m = lines(text, "modes")[0];
	assert.equal(field(m, "other"), "1");
	assert.equal(field(m, "tags"), "3", "AM, YSF (6), its kind 8");
	const byName = new Map(lines(text, "channel").map((l) => [l.match(/"([^"]*)"/)[1], Number(l.split(" ")[1])]));
	const mode = (n) => lines(text, "mode").find((l) => Number(l.split(" ")[1]) === byName.get(n));
	for (const n of ["AM", "YSF6", "Kind8", "NXDN AES"]) assert.equal(field(mode(n), "kind"), "254", n);
	assert.equal(field(mode("Our NoKey"), "kind"), "5");
	assert.equal(field(mode("Our NoKey"), "ref"), "0");
	// the residual risk (channel-modes.md 2.5): with the signs found, our scrambled NXDN reads as theirs
	assert.equal(field(mode("Our Scr"), "kind"), "254");
});

test("P25: a block marked encrypted by another editor reads as encrypted, its octets kept", () => {
	const text = dump(full.program, images.p25.bytes);
	const enc = lines(text, "mode").filter((l) => field(l, "encrypted") === "1");
	assert.equal(enc.length, 1);
	assert.match(field(enc[0], "block"), /030201$/);
});

// --- Each radio: crucible.toml [radios], else every radio with a simulated image ---

const ROOT = join(dirname(fileURLToPath(import.meta.url)), "..", "..");
const { sims } = JSON.parse(readFileSync(join(DIR, "sims.json"), "utf8"));
const { radios } = JSON.parse(readFileSync(join(DIR, "radios.json"), "utf8"));
const targets = radioTargets(radios);
const shipped = (() => {
	const f = join(ROOT, "crucible.toml");
	if (!existsSync(f)) return null;
	const list = readFileSync(f, "utf8").match(/^\[radios\][^[]*?^boards\s*=\s*\[([^\]]*)\]/ms);
	return list ? [...list[1].matchAll(/"([^"]+)"/g)].map((x) => x[1]) : null;
})();
const ours = sims.filter((x) => !shipped || shipped.includes(x.radio));

// A board that only runs as a variant of another radio (radios.json variants[].runs.board) is covered by that radio
const variantBoards = new Set(radios.flatMap((r) => (r.variants || []).map((v) => v.runs?.board).filter((b) => b && b !== r.id)));

test("every radio Crucible ships has a simulated image and a Made For target", () => {
	for (const id of (shipped ?? []).filter((b) => !variantBoards.has(b))) {
		assert.ok(sims.some((x) => x.radio === id), `${id}: no simulated image (radios.json codeplug.profiles)`);
		assert.ok(targets.some((x) => x.radio === id), `${id}: no Made For target`);
	}
});

// A golden at a radio's codeplug base, the rest of its flash erased
function onRadio(sim, img) {
	const flash = new Uint8Array(Math.max(sim.end, sim.base + img.bytes.length)).fill(0xFF);
	flash.set(img.bytes, sim.base);
	return flash;
}

for (const sim of ours) {
	const t = targets.find((x) => x.key === sim.key);
	test(`${sim.key}: every golden reads as on the generic radio, at its own power levels`, () => {
		assert.ok(t, "no target");
		for (const [name, img] of Object.entries(images)) {
			const here = dump(sim.program, onRadio(sim, img)), generic = dump(full.program, img.bytes);
			assert.deepEqual(lines(here, "mode"), lines(generic, "mode"), `${name}: the modes`);
			const m = decode(img);
			for (const l of lines(here, "channel")) {
				const n = Number(l.split(" ")[1]), c = m.channels.find((x) => x.number === n);
				const p = powerOn(t, c.power, c.txHz);
				assert.equal(Number(field(l, "power")), p.isDefault ? 255 : p.level, `${name} ${c.name}: power`);
				// every other field as the generic radio reads it
				const strip = (x) => x.replace(/ power \d+/, "");
				assert.equal(strip(l), strip(lines(generic, "channel").find((x) => x.split(" ")[1] === String(n))), `${name} ${c.name}`);
			}
		}
	});

	test(`${sim.key}: band edges and modes as Made For checks them`, () => {
		for (const [lo, hi, canTx, extra] of t.ranges) {
			if (extra) continue;
			const at = (rx, tx = rx) => channelOn(t, newChannel({ rxHz: rx, txHz: tx })).map((x) => x.code);
			// an edge one range shares with another transmits when either does
			const tx = (hz) => canTx || t.ranges.some(([l, h, c, x]) => c && !x && hz >= l && hz <= h);
			assert.deepEqual(at(lo), tx(lo) ? [] : ["target_tx"], `${lo}`);
			assert.deepEqual(at(hi), tx(hi) ? [] : ["target_tx"], `${hi}`);
			const outside = (hz) => !t.ranges.some(([l, h]) => hz >= l && hz <= h);
			if (outside(lo - 1)) assert.ok(at(lo - 1, lo).some((x) => x.startsWith("target_rx")), `below ${lo}`);
			if (outside(hi + 1)) assert.ok(at(hi + 1, hi).some((x) => x.startsWith("target_rx")), `above ${hi}`);
		}
		// a golden channel's mode is flagged on this radio exactly when its firmware lacks the mode
		for (const [name, img] of Object.entries(images)) {
			for (const c of decode(img).channels) {
				if (!c.kind || c.opaque || !t.features) continue;
				const flagged = channelOn(t, c).some((x) => x.code === "target_mode");
				assert.equal(flagged, !t.features.includes(kindRow(c.kind).feature), `${name} ${c.name} on ${sim.key}`);
			}
		}
		if (shipped && t.features) {
			for (const f of ["DMR_TRUNK", "P25_TRUNK"]) assert.ok(!t.features.includes(f), `${sim.key} ships ${f}`);
		}
	});
}
