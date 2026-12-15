// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Random keys and calls into each radio of a built emulator: node site/crucible/emulator/fuzz.mjs [DIR] [SEEDS] [KEYS].
// A hang is caught by the worker's deadline, a trap by the exception.
import { readFileSync } from 'node:fs';
import { Worker, isMainThread, parentPort, workerData } from 'node:worker_threads';
import { Radio } from './core.mjs';

const DEADLINE_MS = 60000;

async function run({ dir, radio, seed, count, shared }) {
	const r = await Radio.load(readFileSync(`${dir}/${radio.wasm}`));
	r.x.emu_keys(1);
	let s = seed * 2654435761 >>> 0 || 1;
	const rnd = (n) => { s ^= s << 13; s >>>= 0; s ^= s >>> 17; s ^= s << 5; s >>>= 0; return s % n; };
	const calls = ['rx:9991234,91,g', 'rxend', 'call:9991234,91,g', 'msg:9991234,Hello_there', 'fmrx', 'fmrxend',
		'alert:9991234', 'privcall:9991234', 'worst'];
	const tokens = radio.keys.flatMap((k) => k.hold ? k.hold : [k.token, k.token, k.token, `long:${k.token}`]);
	const log = new Int32Array(shared);
	const names = [...tokens, ...calls, 'wait:100', 'wait:2000'];
	for (let i = 0; i < count; i++) {
		const t = rnd(20) === 0 ? tokens.length + rnd(calls.length + 2) : rnd(tokens.length);
		log[0] = i + 1;
		log[1 + i % (log.length - 1)] = t;
		try {
			r.run(names[t]);
		} catch (e) {	// where (a --debug build names the functions) and the last keys
			const n = log.length - 1, trail = [];
			for (let j = Math.max(0, i - n + 1); j <= i; j++) trail.push(names[log[1 + j % n]]);
			e.trail = `\n${e.stack}\nkeys: ${trail.join(' ')}`;
			throw e;
		}
		if (i % 16 === 0) r.screen();
	}
}

if (!isMainThread) {
	run(workerData).then(() => parentPort.postMessage('ok'), (e) => parentPort.postMessage(`${e.message}${e.trail ?? ''}`));
} else {
	const [dir = 'build/emulator', seeds = '8', count = '3000'] = process.argv.slice(2);
	let bad = 0;
	for (const radio of JSON.parse(readFileSync(`${dir}/radios.json`))) {
		let failed = 0;
		for (let seed = 1; seed <= +seeds; seed++) {
			const shared = new SharedArrayBuffer(4 * 33);
			const w = new Worker(new URL(import.meta.url), { workerData: { dir, radio, seed, count: +count, shared } });
			const got = await new Promise((res) => {
				const t = setTimeout(() => res('hung'), DEADLINE_MS);
				w.once('message', (m) => { clearTimeout(t); res(m); });
				w.once('error', (e) => { clearTimeout(t); res(e.message); });
			});
			await w.terminate();
			if (got !== 'ok') {
				failed++;
				const log = new Int32Array(shared);
				console.log(`${radio.id} seed ${seed}: ${got} at key ${log[0]}`);
			}
		}
		console.log(`${radio.id}: ${+seeds - failed} of ${seeds} runs of ${count} keys clean`);
		bad += failed;
	}
	process.exit(bad ? 1 : 0);
}
