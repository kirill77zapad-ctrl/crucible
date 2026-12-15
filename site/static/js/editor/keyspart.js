// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The Radio tab's Keys section (codeplug/keys.js): Settings > Keys of one radio, a press and a long press for each key
// it lets you assign, offering only the functions that radio's firmware has. And the lines the Write dialog shows for
// the keys a write changes, so they are reviewed before they reach the radio.

import { h, button } from "../flasher/dom.js";
import { fnById, fnLabelKey, rawGet, set, ours, offered, keyRows, changes, MARKER, SLOTS } from "../codeplug/keys.js";

// A function's name; a value this editor doesn't know (a newer firmware's) by its number
const fnName = (t, id) => {
	const f = fnById(id);
	return f ? t(fnLabelKey(f)) : t("editor.keys.unknown", { id });
};

// slots: the codeplug's ten; radio: {name, keys} of the radio whose keys are shown, or null; has, count: what its
// firmware offers (keys.js switchTest, knownCount); picker: a select element to choose the radio, or null (a radio on
// the line, or the one the codeplug is made for); put(slots): one undoable change
export function keysPart({ slots, radio, has, count, picker, put, t }) {
	const head = [h("h3", { id: "ed-keys" }, t("editor.keys.title")), h("p", { class: "small muted" }, t("editor.keys.help"))];
	if (picker) {
		// one set of slots for the codeplug: the rows are the picked radio's keys, the same slots another radio's
		head.push(h("div", { class: "form-row ed-keys-pick" }, h("label", { for: picker.id }, t("editor.keys.radio")), picker),
			h("p", { class: "small muted" }, t("editor.keys.shared")));
	}
	if (!radio?.keys) return h("section", { class: "ed-keys" }, ...head, h("p", { class: "small" }, t("editor.keys.no_radio")));
	if (!has("KEY_ASSIGN")) return h("section", { class: "ed-keys" }, ...head, h("p", { class: "small" }, t("editor.keys.not_built", { radio: radio.name })));
	const rows = keyRows(radio.keys);
	const select = (row, hold) => {
		const list = offered({ home: row.home, hold, has, count });
		const now = rawGet(slots, row.role, hold);
		const id = `ed-key-${row.role}-${hold ? "h" : "p"}`;
		const sel = h("select", { id, "aria-label": t(hold ? "editor.keys.aria_hold" : "editor.keys.aria_press", { key: row.name }) },
			...list.map((f) => h("option", { value: String(f.id) }, t(fnLabelKey(f)))));
		// a stored value this radio doesn't offer stays chosen and named, so it is seen and kept until changed
		const stray = !list.some((f) => f.id === now);
		if (stray) sel.append(h("option", { value: String(now) }, t("editor.keys.not_offered", { name: fnName(t, now) })));
		sel.value = String(now);
		if (stray) sel.classList.add("ed-key-stray");
		else if (now !== 0) sel.classList.add("ed-key-set");
		sel.addEventListener("change", () => put(set(slots, row.role, hold, Number(sel.value))));
		return h("td", { "data-label": t(hold ? "editor.keys.hold" : "editor.keys.press") }, sel);
	};
	const table = h("table", { class: "ed-keys-table" },
		h("thead", {}, h("tr", {}, h("th", { scope: "col" }, t("editor.keys.key")), h("th", { scope: "col" }, t("editor.keys.press")),
			h("th", { scope: "col" }, t("editor.keys.hold")))),
		h("tbody", {}, ...rows.map((row) => h("tr", {},
			h("th", { scope: "row" }, row.name, row.home ? h("span", { class: "small muted ed-key-home" }, " ", t("editor.keys.on_home")) : null),
			select(row, false), select(row, true)))));
	// before the table: what the slots hold now and where the home keys act matter before the first choice
	const parts = [...head];
	if (!ours(slots)) parts.push(h("p", { class: "small muted" }, t("editor.keys.none_yet")));
	if (rows.some((r) => r.home)) parts.push(h("p", { class: "small muted" }, t("editor.keys.home_note")));
	parts.push(table);
	if (ours(slots)) {
		// every key back to the radio's own map in one change: the marker stays, so another firmware's values don't return
		const blank = [MARKER, ...new Array(SLOTS - 1).fill(0)];
		if (slots.some((v, i) => v !== blank[i])) parts.push(h("p", { class: "ed-keys-reset" }, button(t("editor.keys.reset"), () => put(blank), { quiet: true })));
	}
	return h("section", { class: "ed-keys" }, ...parts);
}

// The Write dialog's review of the keys: a heading and one line a changed press or long press, or null when the write
// changes no key of this radio
export function keysReview({ before, after, radio, t }) {
	if (!radio?.keys) return null;
	const list = changes(before, after, keyRows(radio.keys));
	if (!list.length) return null;
	return h("div", { class: "ed-keys-review" }, h("p", {}, t("editor.keys.review", { n: list.length })),
		h("ul", { class: "small" }, ...list.map((c) => h("li", {},
			t(c.hold ? "editor.keys.review_hold" : "editor.keys.review_press", { key: c.name, from: fnName(t, c.from), to: fnName(t, c.to) })))));
}

