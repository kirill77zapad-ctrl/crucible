// SPDX-License-Identifier: MIT
// Copyright (c) 2026 David Behnke
// The front page tagline (site/crucible/installer/hero-lead.js): the run lights and crosses off each mode in order,
// ends on Multimode, resets before the next 30 s run, and the page carries the whole sentence for no-JS readers.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { PERIOD, plan } from "../crucible/installer/hero-lead.js";

test("each mode is shown then struck in order, then Multimode rests", () => {
	const s = plan(6);
	assert.deepEqual(s.filter((x) => x[1] === "strike").map((x) => x[2]), [0, 1, 2, 3, 4, 5]);
	for (let i = 0; i < 6; i++) {
		const show = s.find((x) => x[1] === "show" && x[2] === i), strike = s.find((x) => x[1] === "strike" && x[2] === i);
		assert.ok(show[0] < strike[0]);
	}
	const last = s[s.length - 1];
	assert.deepEqual([last[1], last[2]], ["show", 6], "ends on Multimode, never struck");
	assert.ok(last[0] < PERIOD, "the run ends before the next one starts");
	assert.equal(PERIOD, 30000);
});

test("the page text reads as the whole sentence with no script", () => {
	const html = readFileSync(new URL("../crucible/installer/page.html", import.meta.url), "utf8");
	const m = html.match(/<p class="hero-lead"[^>]*>(.*?)<\/p>/s);
	assert.equal(m[1].replace(/<[^>]+>/g, ""), "Experimental DMR YSF NXDN P25 M17 FM firmware for curious operators.");
	assert.ok(!m[1].includes("Multimode"), "Multimode is added by the script, aria-hidden");
});

test("the front page carries a current-release line right under the tagline, filled by the build", () => {
	const html = readFileSync(new URL("../crucible/installer/page.html", import.meta.url), "utf8");
	const css = readFileSync(new URL("../crucible/installer/installer.css", import.meta.url), "utf8");
	assert.match(html, /<\/p>\s*(<!--.*?-->\s*)?\{\{release\}\}\s*<!--/s, "the placeholder follows the tagline");
	assert.ok(!/Current release: v\d/.test(html), "the number is never typed in the template");
	assert.match(css, /\.hero-release \{[^}]*font-size/);
});
