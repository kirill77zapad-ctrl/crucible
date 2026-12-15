// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The form for another person's identity in the Write to Radio dialog: a name, a DMR ID, boot text and the callsign or
// ID of each mode the radio has, for one write. It starts as the radio's own and never reaches the codeplug.

import { h, t } from "../flasher/dom.js";
import { LIMITS } from "../codeplug/records.js";
import { parseSpec, formatSpec } from "./modefields.js";

const ID_MAX = 0xFFFFFF;
const clean = (s) => String(s ?? "").trim();
const firstWord = (s) => clean(s).split(/\s+/)[0].toUpperCase();

const text = (max) => (v) => v.length > max ? { error: t("editor.err.too_long", { max }) } : { value: v };
const dmrId = (v) => {
	const n = v === "" ? 0 : /^\d+$/.test(v) ? Number(v) : NaN;
	return n >= 0 && n <= ID_MAX ? { value: n } : { error: t("editor.err.id_range") };
};
// A field of a mode's record: what its kind accepts (settings.validate)
const ofKind = (st, spec, fields) => (v) => {
	const res = parseSpec(spec, v, t, fields);
	if (res.error) return res;
	let error = null;
	st.validate({ ...fields, [spec.key]: res.value }, { warn() {}, err: (f, code, p = {}) => {
		if (f === spec.key) error = t(`editor.problem.${code}`, p);
	} });
	return error ? { error } : res;
};

// kinds: the modes shown; start: the radio's identity (writeparts.js personOf); value: one typed before, if any
export function personForm({ kinds, start, value, onChange }) {
	const now = value ? { general: value.general, modes: { ...start.modes, ...value.modes } } : start;
	const fields = [];
	// of: where the value is kept: general, or a kind's id. like: what a field takes the same of, as long as it isn't
	// edited: a callsign or ID that was the same as the radio's old name or ID follows the new one
	const add = (of, key, name, parse, { shown = (v) => String(v || ""), like = null, help = null, caps = false, max = null, numeric = false } = {}) => {
		const get = (p) => of === "general" ? p.general[key] : p.modes[of][key];
		const id = `ed-person-${of}-${key}`;
		const was = shown(get(start));
		const f = { of, key, name, parse, like, was, good: get(now), edited: false, caps };
		const err = h("span", { class: "small ed-err", id: `${id}-e` });
		f.input = h("input", { type: "text", id, value: shown(get(now)), maxlength: max, autocomplete: "off", spellcheck: "false",
			autocapitalize: caps ? "characters" : null, inputmode: numeric ? "numeric" : null, "aria-describedby": help ? `${id}-e ${id}-h` : err.id,
			oninput: () => {
				f.edited = true;
				follow();
				take(f);
				warn();
				onChange();
			}, onchange: () => complain(f) });
		f.input.value = shown(get(now));
		f.err = err;
		f.el = h("div", { class: "form-row" }, h("label", { for: id }, name), f.input, help ? h("span", { class: "small muted", id: `${id}-h` }, help) : null, err);
		fields.push(f);
		return f;
	};
	const name = add("general", "radioName", t("editor.write.person_name"), text(LIMITS.radioName), { help: t("editor.write.person_name_help"), caps: true, max: LIMITS.radioName });
	const id = add("general", "dmrId", t("editor.general.dmr_id"), dmrId, { numeric: true, max: 8 });
	add("general", "bootLine1", t("editor.general.boot1"), text(LIMITS.bootText), { like: name, max: LIMITS.bootText });
	add("general", "bootLine2", t("editor.general.boot2"), text(LIMITS.bootText), { like: name, max: LIMITS.bootText });
	for (const k of kinds) {
		const st = k.module.settings;
		for (const spec of st.fields.filter((x) => x.type !== "bool")) {
			const int = spec.type === "int", label = t(spec.label);
			add(k.id, spec.key, label.includes(k.short) ? label : `${k.short}: ${label}`, ofKind(st, spec, now.modes[k.id]), { shown: (v) => formatSpec(spec, v || null, t), like: int ? id : name, caps: !int, numeric: int, max: spec.maxLength });
		}
	}
	const alike = (f, v) => f.of !== "general" && f.like === name ? firstWord(v) : clean(v);
	const follows = (f) => f.was && f.was.toUpperCase() === alike(f, f.like.was).toUpperCase();
	// in a form shown again, what doesn't follow the name or ID as it stands was edited
	for (const f of fields.filter((x) => x.like)) f.edited = f.input.value !== f.was && !(follows(f) && f.input.value === alike(f, f.like.input.value));

	function take(f) {
		const res = f.parse(clean(f.input.value));
		f.error = res.error ?? null;
		if (!res.error) f.good = res.value;
		if (f.error === null) complain(f);
	}
	function complain(f) {
		f.err.textContent = f.error ?? "";
		if (f.error) f.input.setAttribute("aria-invalid", "true");
		else f.input.removeAttribute("aria-invalid");
	}
	function follow() {
		for (const f of fields) {
			if (!f.like || f.edited || !follows(f)) continue;
			f.input.value = alike(f, f.like.input.value);
			take(f);
			complain(f);
		}
	}
	const notes = h("p", { class: "small", "aria-live": "polite" });
	const more = h("details", { class: "ed-person-more" }, h("summary", {}, t("editor.write.person_more")), ...fields.slice(2).map((f) => f.el));
	const changed = (f) => clean(f.input.value) !== f.was;
	function warn() {
		const out = [];
		if (!id.error && !id.good) out.push(t("editor.write.person_no_id"));
		else if (!id.error && changed(name) && !changed(id)) out.push(t("editor.write.person_same_id", { id: id.was }));
		if (!clean(name.input.value)) out.push(t("editor.write.person_no_name"));
		// a field still the old owner's beside a new name or ID
		const left = changed(name) || changed(id) ? fields.filter((f) => f.like && f.was && !f.edited && !changed(f) && changed(f.like)) : [];
		if (left.length) {
			out.push(t("editor.write.person_left", { list: left.map((f) => `${f.name} ${f.was}`).join(", ") }));
			if (!more.open) more.open = true;
		}
		if (notes.textContent !== out.join(" ")) notes.textContent = out.join(" ");
		notes.hidden = !out.length;
		notes.classList.toggle("ed-write-warn", out.length > 0);
	}
	const el = h("fieldset", { class: "ed-person" }, h("legend", { class: "small" }, t("editor.write.person")),
		h("p", { class: "small muted" }, t("editor.write.person_help")), name.el, id.el, more, notes);
	warn();
	return { el, fields, notes, more,
		// the identity typed; a field in error counts as it last was
		value() {
			const out = { general: { ...start.general }, modes: Object.fromEntries(Object.entries(start.modes).map(([k, v]) => [k, { ...v }])) };
			for (const f of fields) (f.of === "general" ? out.general : out.modes[f.of])[f.key] = f.good;
			return out;
		},
		// true, or false with the first field in error shown and focused
		check() {
			const bad = fields.find((f) => f.error);
			if (!bad) return true;
			complain(bad);
			if (fields.indexOf(bad) > 1) more.open = true;
			bad.input.focus();
			return false;
		} };
}
