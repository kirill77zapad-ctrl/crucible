// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The Caller ID tab's NXDN section, a peer of the DMR one: the NXDN ID directory (docs/spec/nxdn-iddb.md) built from a
// RadioID nxdn.csv the user picks. The file is read in this browser and never sent anywhere. Every change is planned
// first (callerid.js): the section shows what the file held, the rows it skipped and why, the room the callsigns take
// after the DMR ID database, which unit IDs are left out and which of the codeplug's are lost. DMR takes full
// priority: the DMR ID database is never cut for NXDN callsigns. When fewer fit than the file holds, the user picks the
// ones that fit (the lowest unit IDs) or DMR only, and the full list stays in the codeplug's draft, to export or to
// place again when room returns. A new file is taken only with a radio connected whose firmware is verified for the
// directory (nxdn-iddb.md 5.4: a Crucible release of at least v0.15.0 that lists NXDN_ID_LOOKUP); its preview belongs
// to that connection and that codeplug, and adding it checks both again. Without one, the section says what the radio
// needs; the codeplug's own callsigns can still be removed, exported, opened and saved.

import { h, button, num as fmtNum } from "../flasher/dom.js";
import * as nxdn from "../codeplug/nxdnid.js";
import { sourceOf, toCsv, idList, against } from "../codeplug/callerid.js";
import { planNxdn, commitNxdn, eraseNxdn, iddbEnd } from "../codeplug/sources/output.js";

const SHOWN = 8;	// problem rows listed; the rest are counted
const kb = (n) => fmtNum(Math.ceil(n / 1024));

// A plan that places fewer NXDN callsigns than asked for (callerid.js project: reduced), put to the user before
// anything changes: keep the ones that fit (go("subset")) or DMR only (go("dmr_only")). Cancel changes nothing. The
// full list is kept either way. opts: {radio: the radio's name, installed: the radio's callsigns when known, liveNx:
// its header}
export function reductionDialog(api, proj, go, { radio = "", installed = null, liveNx = null } = {}) {
	const { t } = api;
	const n = proj.kept.length;
	const body = [h("p", {}, t(proj.place ? "editor.callerid.reduce_text" : "editor.callerid.reduce_no_place",
		{ n: n, of: fmtNum(proj.want), radio: radio || t("editor.callerid.this_radio") }))];
	const out = proj.excluded.slice(0, proj.want - n).map((u) => u.id);
	if (out.length) body.push(h("p", { class: "small" }, t("editor.callerid.excluded", { n: out.length, ids: idList(out) })));
	const lost = against(installed, proj.kept).lost;
	if (lost?.length) body.push(h("p", { class: "small" }, t("editor.callerid.lost", { n: lost.length, ids: idList(lost) })));
	// the radio's own callsigns it can't read correctly: all of them are replaced
	else if (!installed && liveNx) body.push(h("p", { class: "small" }, t("editor.callerid.lost_count", { n: liveNx.count })));
	body.push(h("p", { class: "small muted" }, t("editor.callerid.reduce_keep")));
	let d = null;
	const only = button(t("editor.callerid.dmr_only"), () => {
		d?.close();
		go("dmr_only");
	});
	body.push(h("div", { class: "rid-row" }, only));
	d = api.dialog(t("editor.callerid.reduce_title"), body, n ? t("editor.callerid.keep_fit", { n: n }) : null, (close) => {
		close();
		go("subset");
	});
	return d;
}

// {el, update()}: the section, and its refresh from the model (call on every tab update). radio(): the radio the room
// is checked against without a connection (the tab's own pick), or null
export function nxdnSection(api, { radio }) {
	const { t } = api;
	const S = { file: null };	// {name, size, parsed, conn: the connection it was chosen on}
	const current = h("div", { class: "rid-current" });
	const installed = h("div", { class: "nxdn-installed" });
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
	const el = h("section", { class: "rid-step nxdn callerid-peer" },
		h("h2", { class: "rid-title" }, t("editor.callerid.nxdn_title")),
		h("p", { class: "small muted" }, t("editor.nxdn.lead")),
		current,
		installed,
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

	// The room the codeplug's callsigns are planned in: the connected radio's own, else the radio picked for the check
	const room = () => {
		if (api.room) return { end: api.room, name: api.radio.name };
		const r = radio();
		return r ? { end: iddbEnd(r), name: r.name } : { end: Infinity, name: "" };
	};

	// The plan of a file's units after the codeplug's DMR database, or the radio's when a read skipped it (api.measure)
	const planOf = (units) => planNxdn(api.model, { units, name: S.file?.name ?? null }, room().end, api.measure);

	// Why the callsigns can't be added now, as text, or null. A plan that keeps fewer than the file holds is no
	// refusal: Add asks which to keep
	function blocked(p) {
		const gated = unverified();
		if (gated) return gated;
		if (stale()) return t("editor.nxdn.stale");
		if (!p.proj.place) return t("editor.nxdn.no_place");
		if (!p.source.units.length) return t("editor.nxdn.none_usable");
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

	// The codeplug's callsigns: what it places, its full list, and the ways to remove, export or place more of it
	function showCurrent() {
		const b = api.model.base.bytes;
		const have = nxdn.readHeaderAt(b), src = sourceOf(api.model);
		const lines = [h("p", {}, have ? t("editor.nxdn.present", { n: have.count, kb: kb(have.bytes) }) : t("editor.nxdn.absent"))];
		const total = src.units.length, placed = have?.count ?? 0;
		if (total > placed) {
			lines.push(h("p", { class: "small" }, t(src.cap === 0 ? "editor.callerid.dmr_only_kept" : "editor.callerid.source_kept",
				{ n: total, placed: fmtNum(placed) })));
			// a saved file is the radio's format: it holds what is placed, never the rest of the list (nxdn-iddb.md 6.1)
			lines.push(h("p", { class: "notice" }, t("editor.callerid.file_note", { export: t("editor.callerid.export") })));
		}
		// room returned (a smaller DMR database, a bigger radio): place again from the full list, asked as an import is
		const r = room();
		const replan = () => planNxdn(api.model, { ...src, cap: null }, room().end, api.measure);
		const again = total > placed ? replan() : null;
		const more = again && again.proj.place && again.proj.kept.length > placed;
		if (more) lines.push(h("p", { class: "small" }, t("editor.callerid.room_returned", { n: again.proj.kept.length, of: fmtNum(total) })));
		const acts = [
			more ? button(t("editor.callerid.place_more"), () => commit(again, t("editor.callerid.place_more"), replan)) : null,
			total ? button(t("editor.callerid.export"), () => api.download("nxdn-callsigns.csv", new TextEncoder().encode(toCsv(src.units)), "text/csv")) : null,
			have || total ? button(t("editor.nxdn.remove"), () => api.confirmDialog(t("editor.nxdn.remove_confirm"), t("editor.nxdn.remove"), () => {
				api.change(t("editor.nxdn.remove"), () => eraseNxdn(api.model));
				api.markIddb("nxdn");
			}), { danger: true }) : null,
		].filter(Boolean);
		current.replaceChildren(...lines, ...(acts.length ? [h("div", { class: "rid-row" }, ...acts)] : []));
		// the radio's own callsigns a read left there: Write to Radio replaces them only with a change made here
		const sk = api.iddbSkipped;
		const parts = [];
		if (sk?.nxdn) parts.push(h("p", { class: "notice" }, t("editor.callerid.radio_bad", { n: sk.nxdn })));
		if (sk?.count) parts.push(h("p", { class: "small muted" }, t("editor.callerid.dmr_unread")));
		installed.replaceChildren(...parts);
	}

	function update() {
		showCurrent();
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
		const conflicts = parsed.problems.filter((x) => x.code === "conflict").length;
		const lines = [t("editor.nxdn.loaded", { name: S.file.name, kb: kb(S.file.size), rows: fmtNum(parsed.rows), n: units.length })];
		if (parsed.duplicates) lines.push(t("editor.nxdn.duplicates", { n: parsed.duplicates }));
		if (conflicts) lines.push(t("editor.callerid.conflicts", { n: conflicts }));
		if (bad) lines.push(t("editor.nxdn.skipped_rows", { n: bad }));
		const r = room(), p = planOf(units), proj = p.proj;
		const more = [];
		if (units.length && proj.place) {
			const used = proj.kept.length ? proj.bytes : nxdn.sizeOf(units);
			more.push(r.end === Infinity ? t("editor.nxdn.size", { kb: kb(used), dmr: kb(proj.dmr) })
				: t("editor.nxdn.size_room", { kb: kb(used), dmr: kb(proj.dmr), total: kb(proj.start + used), room: kb(proj.room), radio: r.name }));
			if (proj.reduced) {
				more.push(t("editor.callerid.preview_reduce", { n: proj.kept.length, of: fmtNum(units.length), radio: r.name || t("editor.callerid.this_radio") }));
				more.push(t("editor.callerid.excluded", { n: proj.excluded.length, ids: idList(proj.excluded.map((u) => u.id)) }));
			}
			// the codeplug's own callsigns this file doesn't keep
			const lost = against(nxdn.read(api.model.base.bytes)?.units ?? null, proj.kept).lost;
			if (lost?.length) more.push(t("editor.callerid.replaced_lost", { n: lost.length, ids: idList(lost) }));
		}
		// the radio's DMR database was not read: the room is checked again at the write, after it
		if (api.iddbSkipped?.count) more.push(t("editor.callerid.dmr_unread_room"));
		const why = blocked(p);
		const list = parsed.problems.slice(0, SHOWN).map((x) => h("li", {}, problemText(x)));
		if (bad > SHOWN) list.push(h("li", {}, t("editor.nxdn.more_problems", { n: bad - SHOWN })));
		status.replaceChildren(...[h("p", { class: "rid-summary" }, lines.join(" ")),
			list.length ? h("ul", { class: "small nxdn-problems" }, ...list) : null,
			...more.map((x) => h("p", { class: "rid-summary" }, x)),
			why ? h("p", { class: "rid-summary bad" }, why) : null].filter(Boolean));
		add.hidden = false;
		add.disabled = !!why;
	}

	// A plan made (api.runPlan): asked first when it keeps fewer than it asks for, then one undoable change. The answer
	// is taken only when replan() makes the same plan again: the codeplug, the connection, its firmware and its room
	// unchanged while the question waited
	function commit(p, label, replan, after = () => {}) {
		api.runPlan(p, { label, kind: "nxdn", commit: commitNxdn, replan, radio: room().name, after });
	}

	function apply() {
		const units = S.file?.parsed.units ?? [];
		const p = planOf(units);
		if (blocked(p)) return update();
		const go = () => {
			// checked again at the moment of the change: the confirmation may have waited while the radio went away or
			// the codeplug changed
			const now = planOf(units);
			if (blocked(now)) return update();
			const replan = () => {
				const q = planOf(units);
				return blocked(q) ? null : q;
			};
			commit(now, t("editor.nxdn.undo"), replan, (r) => {
				S.file = null;
				update();
				api.say(t(r.excluded ? "editor.callerid.done_some" : "editor.nxdn.done", { n: r.nxdn, of: fmtNum(units.length) }), r.excluded ? "warn" : "ok");
			});
		};
		const have = sourceOf(api.model).units.length;
		if (have) api.confirmDialog(t("editor.nxdn.replace_confirm", { n: have }), t("editor.nxdn.add"), go);
		else go();
	}

	return { el, update };
}
