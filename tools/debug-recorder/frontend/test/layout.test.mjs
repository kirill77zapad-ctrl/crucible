// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The window's layout: a sticky box stops at its parent's edge, not at its grid row's. In v0.1.0 the capture panel
// shared its parent with the review and the live values, so it stayed pinned over them when they scrolled into view.
// This checks that each sticky box's parent holds nothing that comes after it.
//   node --test tools/debug-recorder/frontend/test/

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";

const read = (name) => readFileSync(new URL(`../${name}`, import.meta.url), "utf8");
const VOID = new Set(["area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr"]);

// The element tree of index.html: tag, id, classes, children. Enough for this page's markup, not a general parser.
function parse(html) {
	const root = { tag: "#root", children: [], parent: null };
	let at = root;
	for (const m of html.replace(/<!--[\s\S]*?-->/g, "").matchAll(/<(\/?)([a-zA-Z][a-zA-Z0-9]*)\b([^>]*)>/g)) {
		const [, close, name, attrs] = m;
		const tag = name.toLowerCase();
		if (close) {
			assert.equal(at.tag, tag, `</${tag}> closes <${at.tag}>`);
			at = at.parent;
			continue;
		}
		const el = { tag, id: /\bid="([^"]*)"/.exec(attrs)?.[1] || "", classes: (/\bclass="([^"]*)"/.exec(attrs)?.[1] || "").split(/\s+/).filter(Boolean), children: [], parent: at };
		at.children.push(el);
		if (!VOID.has(tag) && !attrs.trim().endsWith("/")) at = el;
	}
	assert.equal(at, root, "every element is closed");
	return root;
}

function* walk(el) {
	for (const c of el.children) {
		yield c;
		yield* walk(c);
	}
}

// The simple selectors (".name" or "#name") of each rule that sets position: sticky
function stickySelectors(css) {
	const out = [];
	for (const m of css.replace(/\/\*[\s\S]*?\*\//g, "").matchAll(/([^{}]+)\{([^{}]*)\}/g)) {
		if (!/position\s*:\s*sticky/.test(m[2])) continue;
		for (const s of m[1].split(",")) out.push(s.trim());
	}
	return out;
}

const matches = (el, sel) => (sel.startsWith("#") ? el.id === sel.slice(1) : sel.startsWith(".") && el.classes.includes(sel.slice(1)));
const name = (el) => (el.id ? `#${el.id}` : el.classes.length ? `.${el.classes[0]}` : el.tag);

test("layout: a sticky box's parent holds nothing after it, so nothing scrolls under it", () => {
	const tree = parse(read("index.html"));
	const sticky = stickySelectors(read("style.css"));
	assert.ok(sticky.includes(".capture"), "the capture panel is sticky (else this test checks nothing)");
	for (const sel of sticky) {
		assert.match(sel, /^[.#][\w-]+$/, `${sel}: a simple selector this test can match`);
		const found = [...walk(tree)].filter((el) => matches(el, sel));
		assert.ok(found.length, `${sel} is in index.html`);
		for (const el of found) {
			const after = el.parent.children.slice(el.parent.children.indexOf(el) + 1).map(name);
			assert.deepEqual(after, [], `${sel} is sticky, so ${after.join(", ")} would scroll under it`);
		}
	}
});

test("layout: the review and the live values are outside the capture panel's row", () => {
	const tree = parse(read("index.html"));
	const capture = [...walk(tree)].find((el) => el.classes.includes("capture"));
	const row = [...walk(capture.parent)];
	for (const sel of ["#export-card", ".live-card", "#save", "#live-body"]) {
		assert.ok([...walk(tree)].some((el) => matches(el, sel)), `${sel} is in index.html`);
		assert.ok(!row.some((el) => matches(el, sel)), `${sel} must not share the sticky capture panel's parent`);
	}
});
