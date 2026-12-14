#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
//
// The live layer as a child process of the Discord adapter: one JSON request a line on stdin, one JSON answer a line
// on stdout. No network, no files written. The first line out says which engine, FAQ and knowledge it loaded.
//   in:  {"op":"msg","id":"<message id>","user":"<pseudonymous ref>","text":"...","now_ms":0,"attachments":[]}
//        {"op":"help"}  {"op":"stats"}  {"op":"faq","entry":"<id>"} (the checked FAQ answer, for a re-check)
// With --monitor (the #general monitor, general_monitor.py) the engine's answer limits are lifted: the monitor sends
// nothing on its own, it only classifies, and every send waits for the owner's approval and its own send limits.
//   out: {"action":"reply|clarify|defer|isolate|ignore","reason":"...","text":"...","case":{...}|null, ...}
'use strict';

const path = require('path');
const readline = require('readline');
const { createLive } = require('./live.js');

const knowledge = require(path.join(__dirname, 'knowledge.json'));
let live;
try {
	const monitor = process.argv.includes('--monitor');
	live = createLive(knowledge, Object.assign({ startMs: Date.now() }, monitor ? {
		limits: { userWindowMs: 0, userPerWindow: 1e6, userPerDay: 1e6, channelPerHour: 1e6, globalPerHour: 1e6, globalPerDay: 1e6 },
		safety: { flood_count: 1e6, mute_ms: 0 } } : {}));
} catch (e) {
	process.stdout.write(JSON.stringify({ ready: false, error: String(e.message).slice(0, 300) }) + '\n');
	process.exit(3);
}
process.stdout.write(JSON.stringify({ ready: true, faq_version: live.faqVersion, knowledge_version: live.knowledgeVersion,
	engine_rev: knowledge.engine_pin.rev, answers_sha256: knowledge.answers_sha256 }) + '\n');

const rl = readline.createInterface({ input: process.stdin, crlfDelay: Infinity });
rl.on('line', (line) => {
	let req;
	try { req = JSON.parse(line); } catch (e) { process.stdout.write('{"error":"bad_json"}\n'); return; }
	let res;
	try {
		if (req.op === 'msg') res = live.handle(req);
		else if (req.op === 'help') res = { action: 'reply', reason: 'HELP', text: live.help };
		else if (req.op === 'stats') res = live.stats();
		else if (req.op === 'faq') res = { entry: req.entry, text: typeof req.entry === 'string' && live.faqAnswer(req.entry) || null };
		else res = { error: 'bad_op' };
	} catch (e) {
		// no message text in an error: only its kind
		res = { action: 'ignore', reason: 'BRIDGE_ERROR', error: e.name };
	}
	process.stdout.write(JSON.stringify(res) + '\n');
});
rl.on('close', () => process.exit(0));
