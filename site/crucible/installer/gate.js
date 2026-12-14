// SPDX-License-Identifier: MIT
// Copyright (c) 2026 David Behnke
// The front page's decisions, without the DOM, so the tests can run them.

// A computer with Web Serial and WebUSB: the update reads the radio over serial and writes it over USB. Phones are
// not offered at launch (ADR 001, answer 7), even where the browser has both.
export function canInstall(nav = navigator) {
	const mobile = nav.userAgentData ? nav.userAgentData.mobile : /Android|iPhone|iPad|Mobile/i.test(nav.userAgent || "");
	return Boolean(nav.serial && nav.usb) && !mobile;
}

// The screen to show for a requested one. Home is the public face, open to every browser; the gate and the terms
// show only when asked for (an install, update, backup or restore link, or a tool page that needs the terms), the
// gate before the terms, and neither once it is passed
export function route(want, { browserOk, termsOk }) {
	if (want === "gate") return browserOk ? "home" : "gate";
	if (want === "terms") return !browserOk ? "gate" : termsOk ? "home" : "terms";
	return "home";
}

// What a press on an install, update, backup or restore link opens first: the gate, the terms, or null to follow it
export function before({ browserOk, termsOk }) {
	if (!browserOk) return "gate";
	return termsOk ? null : "terms";
}

// Where the terms' Continue goes: the page the visitor was on its way to, if it is on this site, else home
export function next(want, here) {
	if (!want) return null;
	try {
		const u = new URL(want, here);
		return u.origin === new URL(here).origin ? u.href : null;
	} catch (e) {
		return null;
	}
}
