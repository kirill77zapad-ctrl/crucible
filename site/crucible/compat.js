// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The radio compatibility page (compatibility/index.html): a search over every name a radio is sold under, and a
// choice of the table's columns, with a switch to show only the features that differ between them. The page reads in
// full without this file; the controls stay hidden until it runs. It sends nothing and stores nothing.

const $ = (s, el = document) => el.querySelector(s);
const $$ = (s, el = document) => [...el.querySelectorAll(s)];

function search() {
	const box = $(".mx-search");
	const input = $("#mx-q");
	const items = $$(".mx-radios > li");
	const count = $("#mx-q-count");
	const none = $(".mx-nomatch");
	if (!box || !input) return;
	box.hidden = false;
	const run = () => {
		const words = input.value.toLowerCase().replace(/[^a-z0-9 ]+/g, " ").split(/\s+/).filter(Boolean);
		let shown = 0;
		for (const li of items) {
			const terms = (li.dataset.terms || "").replace(/[^a-z0-9 ]+/g, " ");
			const squash = terms.replace(/ /g, "");
			const hit = words.every((w) => terms.includes(w) || squash.includes(w));
			li.hidden = !hit;
			if (hit) shown++;
		}
		none.hidden = shown > 0;
		count.textContent = words.length ? `${shown} of ${items.length} radios` : "";
	};
	input.addEventListener("input", run);
}

function columns() {
	const set = $(".mx-cols");
	const table = $(".mx-table");
	if (!set || !table) return;
	set.hidden = false;
	const boxes = $$('input[type="checkbox"][value]', set);
	const diff = $("#mx-diff");
	const rows = $$("tbody tr[data-row]", table);
	const groups = $$("tbody", table);
	const run = () => {
		const on = new Set(boxes.filter((b) => b.checked).map((b) => b.value));
		for (const el of $$("[data-col]", table)) el.hidden = !on.has(el.dataset.col);
		const span = on.size + 1;
		for (const th of $$(".mx-group th", table)) th.colSpan = span;
		for (const tr of rows) {
			const seen = new Set($$("td[data-col]", tr).filter((td) => on.has(td.dataset.col)).map((td) => td.dataset.v));
			tr.hidden = diff.checked && seen.size < 2;
		}
		for (const tb of groups) {
			const group = $(".mx-group", tb);
			if (group) group.hidden = $$("tr[data-row]", tb).every((tr) => tr.hidden);
		}
	};
	for (const b of [...boxes, diff]) b.addEventListener("change", run);
}

search();
columns();
