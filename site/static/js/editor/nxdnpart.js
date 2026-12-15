// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The ID Database tab's NXDN caller ID section: the NXDN ID directory (docs/spec/nxdn-iddb.md) built from a RadioID
// nxdn.csv the user picks. The file is read in this browser and never sent anywhere. Before anything changes, the
// section shows what the file held, the rows it skipped and why, and the room the directory takes beside the DMR ID
// database; a directory that doesn't fit, or can't be placed safely after that database, is refused, never the DMR
// database cut to make room. A new file is taken only with a radio connected whose firmware is verified for the
// directory (nxdn-iddb.md 5.4: a Crucible release of at least v0.15.0 that lists NXDN_ID_LOOKUP); its preview belongs
// to that connection, and adding it checks again. Without one, the section says what the radio needs; the codeplug's
// own directory can still be removed, opened and saved.

import { h, button, num as fmtNum } from "../flasher/dom.js";
import * as nxdn from "../codeplug/nxdnid.js";
import { writeNxdn, eraseNxdn, iddbEnd } from "../codeplug/sources/output.js";

const SHOWN = 8;	// problem rows listed; the rest are counted
const kb = (n) => fmtNum(Math.ceil(n / 1024));

// {el, update()}: the section, and its refresh from the model (call on every tab update). radio(): the radio the room
// is checked against without a connection (the tab's own pick), or null
export function nxdnSection(api, { radio }) {
	const { t } = api;
	const S = { file: null };	// {name, size, parsed, conn: the connection it was chosen on}
	const current = h("div", { class: "rid-current" });
	const status = h("div", { class: "nxdn-status", "aria-live": "polite" });
	const picker = h("input", { type: "file", accept: ".csv,.txt", hidden: true, onchange: async () => {
		const f = picker.files?.[0];
		picker.value = "";
		if (!f) return;
		const fw = api.nxdnFirmware;
		if (!fw?.ok) return update();	// the radio went away while the file was picked
		const parsed = nxdn.parseCsv(await f.text());
		S.file = { name: f.name, size: f.size, parsed, conn: fw.conn };
		update();
	} });
	const add = button(t("editor.nxdn.add"), () => apply(), { primary: true });
	const choose = button(t("editor.nxdn.choose"), () => picker.click());
	const gate = h("p", { class: "notice nxdn-gate", "aria-live": "polite" });
	const el = h("section", { class: "rid-step nxdn" },
		h("h3", {}, t("editor.nxdn.title")),
		h("p", { class: "small muted" }, t("editor.nxdn.lead")),
		current,
		gate,
		h("div", { class: "rid-row" }, choose, picker,
			h("a", { href: nxdn.SOURCE, target: "_blank", rel: "noopener" }, t("editor.nxdn.download"))),
		status,
		h("div", { class: "rid-row" }, add));

	// Why a new file can't be taken now, as text, or null: the connected firmware must be verified for the directory
	function unverified() {
		const fw = api.nxdnFirmware;
		if (!fw) return t("editor.nxdn.gate.none", { min: nxdn.MIN_NAME });
		if (fw.ok) return null;
		return t(`editor.nxdn.gate.${fw.why}`, { radio: api.radio.name, release: fw.release || "", min: nxdn.MIN_NAME });
	}

	// A preview chosen on a connection that is no longer the verified one now (the radio was unplugged, swapped or
	// reconnected): it is never applied
	const stale = () => !!S.file && (!api.nxdnFirmware?.ok || api.nxdnFirmware.conn !== S.file.conn);

	// The room this directory is checked against: the connected radio's own, else the radio picked for the check
	const room = () => {
		if (api.room) return { end: api.room, name: api.radio.name };
		const r = radio();
		return r ? { end: iddbEnd(r), name: r.name } : { end: Infinity, name: "" };
	};

	// Why the directory can't be added now, as text, or null
	function blocked(units) {
		const b = api.model.base.bytes;
		const gated = unverified();
		if (gated) return gated;
		if (stale()) return t("editor.nxdn.stale");
		if (api.iddbSkipped) return t("editor.nxdn.skipped");
		if (nxdn.start(b) === null) return t("editor.nxdn.no_place");
		if (!units.length) return t("editor.nxdn.none_usable");
		const r = room(), p = nxdn.plan(b, units, r.end);
		if (!p.fits) return t("editor.nxdn.no_room", { total: kb(p.total), room: kb(p.room), radio: r.name });
		return null;
	}

	function problemText(p) {
		const v = p.params?.value ?? "";
		switch (p.code) {
		case "no_columns": return t("editor.nxdn.err.no_columns");
		case "short": return t("editor.nxdn.err.short", { row: p.row });
		case "id": return t("editor.nxdn.err.id", { row: p.row, value: v });
		case "id_range": return t("editor.nxdn.err.id_range", { row: p.row, value: v, max: fmtNum(nxdn.UNIT_MAX) });
		case "call_long": return t("editor.nxdn.err.call_long", { row: p.row, value: v, max: nxdn.CALL_MAX });
		case "call_missing": return t("editor.nxdn.err.call_missing", { row: p.row });
		case "call": return t("editor.nxdn.err.call", { row: p.row, value: v });
		case "conflict": return t("editor.nxdn.err.conflict", { row: p.row, id: p.params.id, kept: p.params.kept, value: v });
		default: return p.code;
		}
	}

	function update() {
		const b = api.model.base.bytes;
		const have = nxdn.readHeaderAt(b);
		current.replaceChildren(...[h("p", {}, have ? t("editor.nxdn.present", { n: have.count, kb: kb(have.bytes) }) : t("editor.nxdn.absent")),
			have ? button(t("editor.nxdn.remove"), () => api.confirmDialog(t("editor.nxdn.remove_confirm"), t("editor.nxdn.remove"), () => {
				api.change(t("editor.nxdn.remove"), () => eraseNxdn(api.model));
				api.markIddb("nxdn");
			}), { danger: true }) : null].filter(Boolean));
		const gated = unverified();
		gate.textContent = gated || "";
		gate.hidden = !gated;
		choose.hidden = !!gated;
		if (S.file && stale()) {
			status.replaceChildren(h("p", { class: "rid-summary bad" }, gated ? t("editor.nxdn.stale_gone") : t("editor.nxdn.stale")));
			add.hidden = false;
			add.disabled = true;
			return;
		}
		if (!S.file) {
			status.replaceChildren();
			add.hidden = true;
			return;
		}
		const { parsed } = S.file;
		const units = parsed.units, bad = parsed.problems.length;
		const lines = [t("editor.nxdn.loaded", { name: S.file.name, kb: kb(S.file.size), rows: fmtNum(parsed.rows), n: units.length })];
		if (parsed.duplicates) lines.push(t("editor.nxdn.duplicates", { n: parsed.duplicates }));
		if (bad) lines.push(t("editor.nxdn.skipped_rows", { n: bad }));
		const r = room(), p = nxdn.plan(b, units, r.end);
		if (units.length && p.start !== null) {
			lines.push(r.end === Infinity ? t("editor.nxdn.size", { kb: kb(p.bytes), dmr: kb(p.dmr) })
				: t("editor.nxdn.size_room", { kb: kb(p.bytes), dmr: kb(p.dmr), total: kb(p.total), room: kb(p.room), radio: r.name }));
		}
		const why = blocked(units);
		const list = parsed.problems.slice(0, SHOWN).map((x) => h("li", {}, problemText(x)));
		if (bad > SHOWN) list.push(h("li", {}, t("editor.nxdn.more_problems", { n: bad - SHOWN })));
		status.replaceChildren(...[h("p", { class: "rid-summary" }, lines.join(" ")),
			list.length ? h("ul", { class: "small nxdn-problems" }, ...list) : null,
			why ? h("p", { class: "rid-summary bad" }, why) : null].filter(Boolean));
		add.hidden = false;
		add.disabled = !!why;
	}

	function apply() {
		const units = S.file?.parsed.units ?? [];
		if (blocked(units)) return update();
		const go = () => {
			// checked again at the moment of the change: the confirmation may have waited while the radio went away
			if (blocked(units)) return update();
			let r = null, err = null;
			// a refusal leaves the model as it was and no undo step
			api.change(t("editor.nxdn.undo"), () => {
				try {
					r = writeNxdn(api.model, units, room().end);
				} catch (e) {
					err = e;
					return false;
				}
			});
			if (err) return api.say(t(err.message === "nxdn_no_place" ? "editor.nxdn.no_place" : "editor.nxdn.refused"), "bad");
			api.markIddb("nxdn");
			S.file = null;
			api.say(t("editor.nxdn.done", { n: r.count }), "ok");
		};
		const have = nxdn.readHeaderAt(api.model.base.bytes);
		if (have) api.confirmDialog(t("editor.nxdn.replace_confirm", { n: have.count }), t("editor.nxdn.add"), go);
		else go();
	}

	return { el, update };
}
