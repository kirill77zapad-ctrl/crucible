// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
//
// The Crucci simulator page: the built file matches src/, its policy forbids every network path, and no source
// file uses a network, storage, code-evaluation or HTML-parsing API.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync, readdirSync } from 'node:fs';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { fileURLToPath } from 'node:url';
import path from 'node:path';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const DIR = path.resolve(HERE, '..');
const PAGE = readFileSync(path.join(DIR, 'crucci-simulator.html'), 'utf8');
const SRC = Object.fromEntries(readdirSync(path.join(DIR, 'src')).map((f) => [f, readFileSync(path.join(DIR, 'src', f), 'utf8')]));

test('crucci-simulator.html is what build.py makes from src/', () => {
	execFileSync('python3', [path.join(DIR, 'build.py'), '--check'], { stdio: 'pipe' });
});

test('the Content Security Policy allows only the two inline blocks and no network', () => {
	const csp = PAGE.match(/<meta http-equiv="Content-Security-Policy" content="([^"]+)">/)[1];
	const dir = Object.fromEntries(csp.split(';').map((d) => d.trim().split(/\s+/)).map(([k, ...v]) => [k, v]));
	assert.deepEqual(dir['default-src'], ["'none'"]);
	for (const k of ['connect-src', 'img-src', 'font-src', 'media-src', 'object-src', 'frame-src', 'worker-src', 'form-action', 'base-uri', 'manifest-src'])
		assert.deepEqual(dir[k], ["'none'"], k);
	assert.ok(!csp.includes('unsafe'), 'no unsafe-inline or unsafe-eval');
	const style = PAGE.match(/<style>([\s\S]*?)<\/style>/)[1];
	const script = PAGE.match(/<script>([\s\S]*?)<\/script>/)[1];
	const h = (t) => "'sha256-" + createHash('sha256').update(t, 'utf8').digest('base64') + "'";
	assert.deepEqual(dir['script-src'], [h(script)]);
	assert.deepEqual(dir['style-src'], [h(style)]);
	assert.equal((PAGE.match(/<script[\s>]/g) || []).length, 1, 'one script block, no src');
	assert.equal((PAGE.match(/<style/g) || []).length, 1);
});

test('the page markup loads nothing and links nowhere', () => {
	const markup = SRC['shell.html'];
	for (const re of [/<link\b/i, /<img\b/i, /<iframe\b/i, /<object\b/i, /<embed\b/i, /<a\b[^>]*href=(?!"#)/i, /\bsrc=/i, /\baction=/i, /\bstyle=/i, /\bon[a-z]+=/i, /url\(/i, /@import/i])
		assert.ok(!re.test(markup), 'shell.html: ' + re);
	assert.ok(!/url\(|@import|@font-face/i.test(SRC['sim.css']), 'css loads nothing');
});

test('no source file uses network, storage, eval or HTML sinks', () => {
	const banned = [/\binnerHTML\b/, /\bouterHTML\b/, /insertAdjacentHTML/, /document\.write/, /\beval\s*\(/, /\bnew\s+Function\b/, /\bfetch\s*\(/,
		/XMLHttpRequest/, /WebSocket/, /EventSource/, /sendBeacon/, /localStorage/, /sessionStorage/, /indexedDB/, /document\.cookie/,
		/\bimport\s*\(/, /serviceWorker/, /\.postMessage\s*\(/, /window\.open/, /\blocation\s*=/, /setAttribute\(\s*['"]on/, /createContextualFragment/, /DOMParser/,
		/\bMath\.random\b/, /\bDate\.now\b/, /\bnew Date\(\)/, /setInterval/];
	for (const [name, text] of Object.entries(SRC)) {
		if (!name.endsWith('.js')) continue;
		for (const re of banned) assert.ok(!re.test(text), name + ' uses ' + re);
	}
	// the engine also has no timers and no DOM
	for (const re of [/setTimeout/, /\bdocument\b/, /\bwindow\b/]) assert.ok(!re.test(SRC['engine.js']), 'engine.js uses ' + re);
});

test('sources carry SPDX headers and no invisible characters', () => {
	for (const [name, text] of Object.entries(SRC)) {
		assert.ok(text.slice(0, 200).includes('SPDX-' + 'License-Identifier: GPL-3.0-or-later'), name);	// split so REUSE does not read it
		assert.ok(!/[\u200B-\u200F\u202A-\u202E\u2066-\u2069\uFEFF\u2028\u2029]/.test(text), name + ' holds a raw invisible character; write it as an escape');
	}
});
