// SPDX-License-Identifier: MIT
// Copyright (c) 2026 David Behnke
// Crucible's front page (site/crucible/installer): the browser gate, the screen order and the way on after the terms
import { test } from "node:test";
import assert from "node:assert/strict";
import { before, canInstall, next, route } from "../crucible/installer/gate.js";

const desktop = { serial: {}, usb: {}, userAgentData: { mobile: false } };

test("the gate passes a computer with Web Serial and WebUSB only", () => {
	assert.equal(canInstall(desktop), true);
	assert.equal(canInstall({ ...desktop, serial: undefined }), false, "no Web Serial (Firefox, Safari)");
	assert.equal(canInstall({ ...desktop, usb: undefined }), false, "no WebUSB");
	assert.equal(canInstall({ ...desktop, userAgentData: { mobile: true } }), false, "Android Chrome: not at launch");
	assert.equal(canInstall({ serial: {}, usb: {}, userAgent: "Mozilla/5.0 (Linux; Android 14) Mobile" }), false);
	assert.equal(canInstall({ serial: {}, usb: {}, userAgent: "Mozilla/5.0 (Windows NT 10.0)" }), true);
});

test("home is open to every browser; the gate and the terms show only when asked for", () => {
	for (const browserOk of [true, false]) for (const termsOk of [true, false]) {
		assert.equal(route("", { browserOk, termsOk }), "home", "a phone or Safari sees home");
		assert.equal(route("workbench", { browserOk, termsOk }), "home", "a section anchor stays on home");
	}
	assert.equal(route("terms", { browserOk: false, termsOk: false }), "gate", "the gate comes before the terms");
	assert.equal(route("terms", { browserOk: true, termsOk: false }), "terms");
	assert.equal(route("terms", { browserOk: true, termsOk: true }), "home", "accepted terms are not shown again");
	assert.equal(route("gate", { browserOk: false, termsOk: true }), "gate");
	assert.equal(route("gate", { browserOk: true, termsOk: false }), "home");
});

test("an install, update, backup or restore link opens the gate, then the terms, then goes on", () => {
	assert.equal(before({ browserOk: false, termsOk: true }), "gate");
	assert.equal(before({ browserOk: false, termsOk: false }), "gate");
	assert.equal(before({ browserOk: true, termsOk: false }), "terms");
	assert.equal(before({ browserOk: true, termsOk: true }), null);
});

test("Continue goes on only to a page of this site", () => {
	const here = "https://tinker.example/crucible/#terms";
	assert.equal(next("update.html#install", here), "https://tinker.example/crucible/update.html#install");
	assert.equal(next("https://tinker.example/crucible/channels/index.html", here), "https://tinker.example/crucible/channels/index.html");
	assert.equal(next("https://elsewhere.example/x", here), null);
	assert.equal(next("javascript:alert(1)", here), null);
	assert.equal(next("", here), null);
	assert.equal(next(null, here), null);
});
