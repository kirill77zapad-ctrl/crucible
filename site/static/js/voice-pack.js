// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Voice packs in the browser (docs/spec/voice-prompts.md 4 and 7.1): the checks tools/voice_pack.py check makes, and a
// load over the fast codeplug protocol's voice area (cps-fast.md 3.7), as tools/cps_fast.py voice does.

import { AREA_VOICE, BLOCK } from "./codeplug/fastlink.js";
import { crc32, equal } from "./flasher/bytes.js";

const MAGIC = [0x43, 0x56, 0x50, 0x31];	// "CVP1"
const HEADER = 64, NAME = 32, INDEX_AT = HEADER + NAME, ENTRY = 12;
const FORMAT = 1, CODEC_IMA4 = 1, RATE = 8000;
export const MAX_FILE = 1024 * 1024;	// the largest voice area any board gives; read no more

export class VoicePackError extends Error {
	constructor(translationKey, translationParams = {}, message = translationKey) {
		super(message);
		this.name = "VoicePackError";
		Object.assign(this, { translationKey, translationParams });
	}
}

const u16 = (b, o) => b[o] | (b[o + 1] << 8);
const u32 = (b, o) => (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0;
const text = (b) => new TextDecoder().decode(b.subarray(0, Math.max(0, b.indexOf(0) < 0 ? b.length : b.indexOf(0))));

// A pack's fields, or VoicePackError naming what is wrong. The index is checked as the radio checks it (place and
// size); its order and the clips inside the data are the build tool's to check
export function checkPack(pack) {
	if (pack.length < INDEX_AT || MAGIC.some((x, i) => pack[i] !== x)) throw new VoicePackError("tools.voice.err.not_pack");
	if (crc32(pack.subarray(0, 60)) !== u32(pack, 60)) throw new VoicePackError("tools.voice.err.damaged");
	if (pack[4] !== FORMAT || pack[5] !== CODEC_IMA4 || u16(pack, 6) !== RATE)
		throw new VoicePackError("tools.voice.err.format", { format: pack[4] });
	const [version, clips, idxAt, idxSize, dataAt, dataSize, total] = [16, 20, 24, 28, 32, 36, 40].map((o) => u32(pack, o));
	if (total !== pack.length) throw new VoicePackError("tools.voice.err.damaged");
	if (idxAt !== INDEX_AT || idxSize !== clips * ENTRY || dataAt !== idxAt + idxSize || dataAt + dataSize !== total)
		throw new VoicePackError("tools.voice.err.damaged");
	if (crc32(pack.subarray(HEADER)) !== u32(pack, 48)) throw new VoicePackError("tools.voice.err.damaged");
	return { lang: text(pack.subarray(8, 16)), version, clips, size: total, name: text(pack.subarray(HEADER, HEADER + NAME)) };
}

// The pack padded to whole blocks with 0xFF, as the radio's erased flash holds it
function blocks(pack) {
	const img = new Uint8Array(Math.ceil(pack.length / BLOCK) * BLOCK).fill(0xFF);
	img.set(pack);
	return img;
}

// The blocks of the voice area that differ from the pack's. The header block is compared by its bytes: the header
// ends with the CRC-32 of the bytes before it, and CRC-32 over a message and its CRC is the same constant for every
// message, so that block's CRC can't see a header change (cps-fast.md 3.7)
async function differing(fast, img) {
	const n = img.length / BLOCK;
	const sums = await fast.sums(0, n, AREA_VOICE);
	const jobs = sums.filter((x) => x.addr !== 0 && x.crc !== crc32(img.subarray(x.addr, x.addr + BLOCK))).map((x) => x.addr);
	const head = await fast.read(0, AREA_VOICE);
	return { jobs, head: !equal(head, img.subarray(0, BLOCK)) };
}

// Load a checked pack into the radio's voice area: the differing blocks, then the header block, which the radio
// erases before the first other block changes (a cut load leaves no pack). Then the same comparison again.
// fast: a FastLink whose info() was read. progress(done, total). Returns {blocks, bytes}; blocks 0: already there
export async function loadPack(fast, pack, progress = () => {}) {
	const size = fast.limits?.voice || 0;
	if (!size) throw new VoicePackError("tools.voice.err.no_area");
	if (pack.length > size) throw new VoicePackError("tools.voice.err.too_big", { size: pack.length, area: size });
	const img = blocks(pack);
	const { jobs, head } = await differing(fast, img);
	if (!jobs.length && !head) return { blocks: 0, bytes: 0 };
	jobs.push(0);
	await fast.begin(false, AREA_VOICE);
	let bytes = 0;
	try {
		for (const [i, a] of jobs.entries()) {
			bytes += await fast.write(a, img.subarray(a, a + BLOCK));
			progress(i + 1, jobs.length);
		}
		await fast.commit();
	} catch (e) {
		await fast.abort();
		throw e;
	}
	const after = await differing(fast, img);
	if (after.jobs.length || after.head) throw new VoicePackError("tools.voice.err.verify");
	return { blocks: jobs.length, bytes };
}
