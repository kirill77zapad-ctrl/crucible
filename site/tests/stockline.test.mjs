// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import { runInNewContext } from "node:vm";

import { unescaping } from "../static/js/flasher/f4stub.js";
import * as rel from "../static/js/flasher/releases.js";
import { powerCheck, stockPower } from "../static/js/flasher/stockline.js";

const src = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
const dir = process.env.RFOUNDRY_SITE_FIXTURES || "build/site-tests";
const radios = JSON.parse(readFileSync(join(dir, "radios.json"), "utf8")).radios;
const radio = radios.find((r) => r.flash.build_options?.some((o) => o.name === "POWER"));
const option = radio.flash.build_options.find((o) => o.name === "POWER");
const versions = radio.flash.stock_versions;
const manifest = (power) => ({ build_options: { POWER: power }, image: { sha256: "image" } });
const power = (chosen, stockVersion, more) => powerCheck(option, { chosen, stockVersion, versions, manifest: manifest(chosen), ...more });

test("POWER: known stock versions advise both ways and Plus covers both power ratings", () => {
	assert.equal(power("5w", "10W V19.74 CSV").mismatch, true);
	assert.equal(power("10w", "V19.74 CSV").mismatch, true);
	assert.equal(power("5w", "V119.33 CSV AES 256").mismatch, false);
	assert.equal(power("10w", "10W V219.74 CSV AES 255").mismatch, false);
	assert.equal(power("5w", "unlisted").hint, null);
	assert.equal(power("5w", null).hint, null);
	assert.equal(stockPower(versions, "10W V119.33 CSV AES 256"), null, "an unlisted 10 W version cannot match the 5 W suffix");
});

test("POWER: verify the final manifest for packaged images and keep recovery evidence advisory", () => {
	assert.equal(power("5w", "V19.74 CSV", { manifest: manifest("10w") }).wrongImage, true);
	assert.equal(power("5w", null, { manifest: {} }).wrongImage, true);
	assert.equal(power("5w", null, { manifest: { dev_build: true } }).wrongImage, false);
	assert.equal(power("5w", null, { manifest: { dev_build: true } }).verified, false);
	assert.equal(power(null, null, { manifest: manifest("10w") }).wrongImage, true);
	const restore = power(null, null, { restore: true, restoreVersion: "Test radio 10 W V19.74 CSV" });
	assert.equal(restore.power, "10 W");
	assert.equal(restore.verified, false);
	assert.equal(restore.wrongImage, false);
	assert.equal(power(null, null, { restore: true }).power, null);
	assert.equal(powerCheck(null, {}), null);
});

test("POWER: final confirmation can honor the physical label and is scoped to unchanged write inputs", () => {
	const keys = [];
	const S = { radio, board: {}, now: { kind: "stock", version: "10W V19.74 CSV" }, buildOptions: { POWER: "5w" },
		firmware: { manifest: manifest("5w") } };
	let answer = true;
	const app = runInNewContext([src.slice(src.indexOf("const powerOption"), src.indexOf("// connections (real or simulated)")),
		"({ powerProof, samePowerProof, confirmPower })"].join("\n"), {
		S, buildOptions: () => S.radio.flash.build_options || [], powerCheck,
		t: (key, args) => { keys.push([key, args]); return key; },
		window: { confirm: () => answer },
	});
	const install = { task: "install" };
	const proof = app.powerProof(install);
	assert.ok(app.confirmPower(proof));
	assert.deepEqual(keys.map(([key]) => key), ["flash.power.confirm", "flash.power.stock_hint"]);
	answer = false;
	assert.equal(app.confirmPower(proof), false);
	assert.ok(app.samePowerProof(proof, install));

	for (const [key, newValue] of [["radio", { ...radio }], ["firmware", { manifest: manifest("5w") }],
		["now", { kind: "stock", version: "V19.74 CSV" }], ["buildOptions", { POWER: "10w" }],
		["stock", { info: { known: "V19.74 CSV" } }]]) {
		const previous = S[key];
		S[key] = newValue;
		assert.equal(app.samePowerProof(proof, install), false, key);
		S[key] = previous;
	}
	S.firmware.manifest.build_options.POWER = "10w";
	assert.equal(app.samePowerProof(proof, install), false, "in-place change of the final manifest invalidates confirmation");
	assert.throws(() => app.confirmPower(app.powerProof(install)), /flash.power.wrong_image/);
	const restore = { task: "restore", source: "stock" };
	S.stock = { info: { known: "Test radio 10 W V19.74 CSV" } };
	assert.equal(app.powerProof(restore).check.power, "10 W");
	const re = app.powerProof(restore);
	S.stock.info.known = "Test radio V19.74 CSV";
	assert.ok(!app.samePowerProof(re, restore));
});

function node(tag, attrs = {}, ...children) {
	const out = { ...attrs, tagName: tag.toUpperCase(), isConnected: true, childNodes: [] };
	out.append = (...items) => { out.childNodes.push(...items.flat(Infinity).filter((item) => item != null)); };
	out.replaceChildren = (...items) => { out.childNodes.length = 0; out.append(...items); };
	out.querySelector = (selector) => within(out).find((e) => selector === "h2" ? e.tagName === "H2" : e.class === "kv-list");
	out.after = (...items) => out.append(...items);
	out.append(...children);
	return out;
}

function within(el) {
	return [el, ...(el.childNodes || []).flatMap(within)];
}

const label = (el) => within(el).filter((e) => typeof e === "string").join("");

function ui(S, env = {}) {
	return {
		S, h: node, panel: (title, ...children) => node("section", {}, node("h2", {}, title), ...children),
		button: (title, onclick, { disabled = false } = {}) => node("button", { onclick, disabled }, title),
		t: (key) => key, notice: (key) => node("p", {}, key), errorNotice: (e) => node("p", {}, String(e)),
		buildOptions: () => S.radio.flash.build_options,
		optionsChosen: () => !!S.buildOptions.POWER, powerCheck, stockPower,
		...env,
	};
}

function evaluate(context, name, ...pieces) {
	return runInNewContext(pieces.map(([start, end]) => src.slice(src.indexOf(start), src.indexOf(end))).join("\n")
		+ `\n(${name})`, context);
}

const proofCode = ["const powerOption", "// connections (real or simulated)"];
const updateCode = ["function updateView()", "// when the new image has it (releasePick)"];
const releaseCode = ["function releasePick(", "// The picked release's image and manifest"];
const stockCode = ["function stockVersionChoice(", "function nowView()"];
const writeCode = ["function bootloaderSteps(", "function writeView()"];
const stubCode = ["function stubPanel(", "// install or update: after the write"];

test("POWER: release Update can replace the running wattage and discard the old image", () => {
	let forward;
	const git = "abcd1234";
	const S = { task: "update", radio, board: { id: radio.flash.board },
		buildOptions: { POWER: "10w" }, now: { probe: { board: option.values.find((v) => v.id === "10w").board_name, git } },
		firmware: { manifest: manifest("10w"), tag: "v1" }, downOk: true,
		data: { index: rel.parseIndex({ format: rel.FORMAT, releases: [{ tag: "v1", images: option.values.map((v) => ({
			board: radio.flash.board, options: { POWER: v.id }, image: `${v.id}.bin`, manifest: `${v.id}.json`, git,
		})) }] }) }, forward: (btn) => { forward = btn; } };
	const view = evaluate(ui(S, { RELEASES: true, rel, imagePicked: () => "full", imageNeedsOk: () => false,
		imageChoice: () => [], firmwareName: () => "v1", vtitle: (s) => s, shortRegister: () => false }), "updateView", proofCode, updateCode, releaseCode);
	const out = view();
	assert.equal(S.pick.image.options.POWER, "10w");
	within(out).find((el) => el.role === "radio" && label(el.childNodes[0]) === "5 W").onclick();
	assert.equal(S.pick.image.options.POWER, "5w");
	assert.equal(S.firmware, null);
	assert.equal(S.downOk, false);
	assert.equal(forward.disabled, false);
	assert.equal(label(forward), "flash.release.go");
});

test("POWER: Crucible Install Version step shows the selected original version advisory in either direction", () => {
	const S = { task: "install", radio, board: { id: radio.flash.board }, buildOptions: {}, now: { kind: "stock" },
		data: { index: { releases: [] } }, forward: () => {} };
	const view = evaluate(ui(S, { rel, imagePicked: () => "full", imageNeedsOk: () => false, imageChoice: () => [] }),
		"releaseBuildView", proofCode, releaseCode, stockCode);
	const out = view();
	const select = () => within(out).find((el) => el.tagName === "SELECT");
	const choose = (wattage) => within(out).find((el) => el.role === "radio" && label(el.childNodes[0]) === wattage).onclick();
	assert.match(label(select()), /flash.now.version_unknown/);
	choose("5 W");
	select().onchange({ target: { value: "10W V19.74 CSV" } });
	assert.match(label(out), /flash.power.stock_hint/);
	choose("10 W");
	assert.doesNotMatch(label(out), /flash.power.stock_hint/);
	select().onchange({ target: { value: "V19.74 CSV" } });
	assert.match(label(out), /flash.power.stock_hint/);
	assert.equal(S.stock, undefined, "a version report never becomes the codec file");
});

const latch = () => {
	let resolve;
	const promise = new Promise((done) => { resolve = done; });
	return { promise, resolve };
};

for (const interruption of ["USB disconnect", "Back navigation", "power change", null]) test(
	`POWER: DFU ${interruption ? `rejects ${interruption} before writing` : "writes only the model and power confirmed by the user"}`, async () => {
	let forward, connects = 0, done = 0;
	const confirms = [];
	const S = { task: "install", radio, board: {}, buildOptions: { POWER: "5w" },
		firmware: { manifest: manifest("5w") }, forward: (btn) => { forward = btn; } };
	const usb = { mode: "bootloader", device: { opened: true }, close: async () => { usb.device.opened = false; } };
	const planning = latch(), connecting = latch(), dropping = latch(), writes = [];
	const panel = evaluate(ui(S, {
		window: { confirm: (key) => { confirms.push(key); return true; } },
		logBox: () => ({ add: () => {} }), progressBar: () => ({}),
		getKey: async () => ({}), connectDfu: () => { connects++; return connecting.promise; },
		pendingWriteDfu: null, deviceKind: () => "bootloader", dfuSessionState: () => null, confirmDfuRestart: () => true,
		dfuSessions: new WeakMap(), dfuRestartNeeded: new WeakSet(),
		stillOriginal: () => false, onWindows: () => false, withPicture: (x) => x,
		tOr: (key) => key, planTable: () => null, dropSerial: () => dropping.promise,
		flashStarted: () => null, flashFinished: () => {}, flashMark: () => {},
		errorText: (e) => e.message, helpLink: () => null, manualKitLine: () => null,
		Dfu: class { constructor(transport) { this.transport = transport; } async run() { writes.push(this.transport); } },
		variantVerdict: () => null, acceptVariant: async () => true,	// no AT/GD variant: nothing to accept
	}), "bootloaderPanel", proofCode, ["function confirmDfuModel", "const KEY_STORE"], writeCode);
	const noPlanYet = panel("install", () => planning.promise, () => {}, { task: "install" });
	noPlanYet.isConnected = false;
	const newStep = node("button");
	forward = newStep;
	planning.resolve({ erase: [], describe: () => [] });
	await new Promise(setImmediate);
	assert.equal(forward, newStep, "a late plan cannot publish Connect on a new step");
	const out = panel("install", async () => ({ erase: [], describe: () => [] }), () => { done++; }, { task: "install" });
	await new Promise(setImmediate);
	const connect = forward;
	const selected = connect.onclick();
	await connect.onclick();
	assert.equal(connects, 1);
	connecting.resolve(usb);
	await selected;
	const write = forward;
	const writing = write.onclick();
	await write.onclick();
	assert.deepEqual(confirms, ["flash.dfu.confirm_model", "flash.power.confirm"]);
	if (interruption === "Back navigation") {
		out.isConnected = false;
		forward = newStep;
	} else if (interruption === "USB disconnect") usb.device.opened = false;
	else if (interruption === "power change") S.buildOptions.POWER = "10w";
	dropping.resolve();
	await writing;
	assert.deepEqual(writes, interruption ? [] : [usb]);
	assert.equal(done, interruption ? 0 : 1);
	if (interruption === "Back navigation") assert.equal(forward, newStep, "a stale write cannot replace the new step’s action");
	else if (interruption) assert.match(label(out), /flash.write.failed/);
});

for (const back of [false, true]) test(
	`POWER: F4 repick keeps one stream and ${back ? "Back preserves the new step’s action" : "an interrupted retry opens recovery"}`, async () => {
	let forward, picks = 0, confirms = 0, resets = 0, completed = 0;
	const S = { task: "update", radio, board: {}, buildOptions: { POWER: "5w" },
		now: { kind: "rfoundry", flash1M: false },
		firmware: { manifest: manifest("5w") }, forward: (btn) => { forward = btn; } };
	const fallback = { open: false };
	const chooser = latch(), configuring = latch(), config = latch(), wrote = [];
	let closed = false;
	const stream = { close: async () => { closed = true; } };
	const panel = evaluate(ui(S, {
		window: { confirm: () => ++confirms === 1 },
		logBox: () => ({ add: () => {} }), progressBar: () => ({ set: () => {} }),
		codecMoves: () => false, stubSegments: async () => [], dropSerial: async () => {},
		connectSerial: async () => ({ s: {} }),
		f4StubJson: async () => ({}), f4Board: () => ({}), f4Image: () => null, reopenRFoundryPort: () => {},
		flashStarted: () => null, flashFinished: () => {}, errorText: (e) => e.message,
		helpLink: () => null, SerialStream: { request: () => { picks++; return chooser.promise; } },
		f4StubEntry: () => ({}),	// the stub target's entry (upstream's targets): the fake loader takes any
		practiceStop: () => {},	// upstream's practice radio: none runs here
		F4Stub: class {
			t = { key: "STM32F4" };
			async enterFromRFoundry() { this.jumped = true; throw new Error("repick"); }
			async helloWithin() { this.s = unescaping(this.s); }
			attached() {}
			async configure() { configuring.resolve(); await config.promise; this.s = unescaping(this.s.plain); }
			async writeImage() { wrote.push(this.s.plain); this.erased = true; throw new Error("write interrupted"); }
			async resetChip() { if (++resets === 1) throw new Error("no reply"); }
			async attach() { return true; }
		},
		variantVerdict: () => null, acceptVariant: async () => true,	// no AT/GD variant: nothing to accept
	}), "stubPanel", proofCode, stubCode);
	const out = panel(fallback, () => { completed++; }, { task: "install" });
	await forward.onclick();
	const repick = forward;
	const choosing = repick.onclick();
	await repick.onclick();
	assert.equal(picks, 1);
	chooser.resolve(stream);
	await configuring.promise;
	if (back) {
		out.isConnected = false;
		forward = node("button", {}, "new step");
	}
	config.resolve();
	await choosing;
	if (back) {
		assert.deepEqual(wrote, []);
		assert.equal(resets, 1);
		assert.equal(closed, true);
		assert.equal(label(forward), "new step");
		return;
	}
	assert.deepEqual(wrote, [stream]);
	assert.equal(label(forward), "flash.f4.again");
	await forward.onclick();
	assert.equal(completed, 0);
	assert.equal(forward, null);
	assert.equal(fallback.open, true);
	assert.deepEqual(wrote, [stream]);
	assert.match(label(out), /flash.f4.failed_bootloader/);
	assert.doesNotMatch(label(out), /flash.f4.guard_restarted/);
});

for (const mode of ["open", "collapsed", "detached"]) test(
	`DFU: replacing stock handles the confirmed connection for a ${mode} fallback`, async () => {
	const S = { task: "update", radio, board: {}, firmware: { manifest: manifest("5w") } };
	const fallback = node("details");
	Object.defineProperties(fallback, {
		children: { get: () => fallback.childNodes },
		firstChild: { get: () => fallback.childNodes[0] },
	});
	let stockPicked, closed = 0, newConnectionClosed = 0;
	const connection = { close: async () => { closed++; } };
	fallback.addEventListener = (event, fn) => { assert.equal(event, "toggle"); fallback.toggle = fn; };
	const app = evaluate(ui(S, {
		h: (tag, attrs, ...children) => {
			if (tag !== "details") return node(tag, attrs, ...children);
			fallback.append(...children);
			return fallback;
		},
		stubRoute: () => true,
		next: () => {},
		stubPanel: (_fallback, _next, _what, onStockPicked) => {
			stockPicked = onStockPicked;
			return node("section");
		},
		bootloaderPanel: () => node("section", {}, node("button", { onclick: () => app.setConnection(connection) }, "Connect")),
	}), "({ writeView, releaseDfuWrite, setConnection: (tr) => { pendingWriteDfu = tr; }, closing: () => closingWriteDfu })",
		["let pendingWriteDfu", "async function connectDfu"], ["function writeView()", "// The segments the loader writes"]);
	app.writeView();
	fallback.open = true;
	fallback.toggle();
	within(fallback).find((e) => e.tagName === "BUTTON").onclick();
	fallback.open = mode !== "collapsed";
	if (mode === "detached") {
		fallback.isConnected = false;
		app.releaseDfuWrite();
		await app.closing();
		app.setConnection({ close: async () => { newConnectionClosed++; } });
	}
	S.stock = { name: "second stock file" };
	stockPicked();
	await app.closing();
	assert.equal(closed, 1);
	assert.equal(newConnectionClosed, 0);
	assert.equal(fallback.children.length, mode === "collapsed" ? 1 : 2);
});

test("F4: a stock file that finishes loading after Back leaves the new view’s stock and metadata alone", async () => {
	const old = { name: "current stock file", info: {} }, vendorPick = { picked: old };
	const key = new Uint8Array([1, 2, 3]), data = new Uint8Array(32);
	const S = { task: "install", radio, board: { id: radio.flash.board }, stock: old, key, vendorPick, picked: old,
		forward: () => {} };
	const hash = latch();
	const boards = [], diagnostics = [];
	let pick, changed = 0;
	const panel = evaluate(ui(S, {
		logBox: () => ({}), progressBar: () => ({}),
		codecMoves: () => true, savedKept: () => false, stockGivesCodec: () => true, stockFiles: () => [],
		filePicker: (_label, _pattern, onPick) => { pick = onPick; return node("input"); },
		fb: () => ({}), sha256: () => hash.promise,
		openVendorFile: async (_name, bytes, _profiles, board) => {
			boards.push(board);
			return { best: { path: "old-pending.bin", data: bytes } };
		},
		describeVendorFile: () => [], analysisCandidate: () => null, pickProblem: () => null,
		stockfw: { identify: async (_data, _profiles, board) => { boards.push(board); return {}; } },
		diag: { note: (...args) => diagnostics.push(args), error: (...args) => diagnostics.push(args) },
		crumbs: { filePicked: () => ["stock selection"] },
	}), "stubPanel", ["async function pickedStock", "// A stock file for this radio"], stubCode);
	const out = panel({ open: false }, () => {}, { task: "install" }, () => { changed++; });
	const picking = pick({ name: "old pending file", data });
	out.isConnected = false;
	S.board = { id: "new-radio" };
	hash.resolve("sha");
	await picking;
	assert.deepEqual(boards, [radio.flash.board, radio.flash.board]);
	assert.deepEqual(diagnostics, []);
	assert.equal(S.stock, old);
	assert.equal(S.vendorPick, vendorPick);
	assert.equal(S.picked, old);
	assert.equal(S.key, key);
	assert.equal(changed, 0);
});
