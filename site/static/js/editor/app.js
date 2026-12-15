// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// The Codeplug Editor page: a codeplug from a file or a radio, edited in tables and forms, saved to a file or
// written back to the radio. Everything runs in the page; the codeplug never leaves it unless the user puts it in a
// bug report (report.js). The working codeplug is kept in this browser (IndexedDB) so a reload doesn't lose edits.

import { h, t, tOr, ROOT, HOME, button, notice, download, progressBar, num as fmtNum, date as fmtDate } from "../flasher/dom.js";
import { equal } from "../flasher/bytes.js";
import { SerialStream, serialSupported, serialApi, RFOUNDRY_USB, CABLES, browserErrorKey, noDeviceChosen, knownRadioPort, LinkError } from "../flasher/link.js";
import { CodeplugImage, IDDB_HEADER, EDITOR_REGIONS } from "../codeplug/image.js";
import { decode, encode, empty, remove, validate, newChannel, newContact, numberAll, assignNumbers, followListen } from "../codeplug/model.js";
import { LIMITS, decodeGeneral } from "../codeplug/records.js";
import { CpsSerial, TransportError, estimate, dbRanges, iddbRanges, dbEnd, idDbEnd, NXDN_ONLY, callerIdKey } from "../codeplug/transport.js";
import { FastError } from "../codeplug/fastlink.js";
import { usableUid } from "./identity.js";
import { PARTS, copyRegions, mergeParts, areaAfter, partsState, partText, partTexts, iddbState, areaOf,
	ownIdentity, identityKinds, personOf, withPerson, partDiffers, iddbScope } from "./writeparts.js";
import { writeForm, partNames, identityText } from "./writedialog.js";
import { areaForWrite, decodeArea, KEYS, RECORD_KEYS, SIG_HZ_MAX, SIG_HZ_UNIT, SIG_MS_MAX, SIG_STEPS, sigStandard } from "../codeplug/kv.js";
import { toSerial, CLICK_WAIT_MS } from "../flasher/netmode.js";
import { convert as convertDb, readHeader as dbHeader } from "../codeplug/iddb.js";
import { planIddb, commitIddb, planNxdn, commitNxdn, convertOp, fitOp, eraseOp, iddbEnd } from "../codeplug/sources/output.js";
import { readHeaderAt as nxdnHeader, ranges as nxdnRanges, erase as nxdnErase, place as nxdnPlace, MIN_NAME as NXDN_MIN } from "../codeplug/nxdnid.js";
import { sourceOf, cleanSource, project, apply as applyNxdn, against, idList } from "../codeplug/callerid.js";
import { reductionDialog } from "./nxdnpart.js";
import { FakeCpsRadio } from "../codeplug/fakecps.js";
import { FakePaTune, REFUSED_FIRST, UNUSED_ROWS } from "../codeplug/fakepatune.js";
import { patuneDialog } from "./patune.js";
import { duplicateRecords } from "../codeplug/duplicate.js";
import { Grid } from "./grid.js";
import { moveRecords, dropIndex, positionIndex } from "../codeplug/order.js";
import { modeChoices, modeWhere, zoneWhere } from "./filters.js";
import { aprsForm } from "./aprsform.js";
import { History } from "./undo.js";
import { zonePick } from "./zonesfield.js";
import { joinZone, leaveZone } from "../codeplug/zones.js";
import { bulkColumns, columns, channelForm, formDialog, membersDialog, refLabel, parseAreaKey, powerOptions } from "./views.js";
import { openModal } from "./modal.js";
import { formBulkGroups, columnBulkGroups, runBulk, zoneApply } from "./bulk.js";
import { bulkDialog } from "./bulkdialog.js";
import { systemsTab, systemsShown, modeSettingsPart } from "./modesview.js";
import { syncModes, countSecrets, withoutSecrets } from "../codeplug/channelmodes.js";
import { openFile, saveBytes, tftpBytes, datedName, FileError, imageFrom, saveDraft, loadDraft, clearDraft, saveRadioImage, loadRadioImage } from "./files.js";
import { extensions } from "./extensions.js";
import "./parts.js";
import * as diag from "../diag.js";
import { initReporting, reportedLine } from "../report.js";
import { updateFor } from "../flasher/version.js";
import { radioTargets, targetFor, targetProblems } from "../codeplug/targets.js";
import { readSlots, switchTest, knownCount } from "../codeplug/keys.js";
import { keysPart, keysReview } from "./keyspart.js";

const TABS = ["radio", "channels", "zones", "contacts", "rxLists", "dtmfContacts", "aprs", "systems", "iddb", "problems"];
const TABLE_MAX = { channels: LIMITS.channels, zones: LIMITS.zones, contacts: LIMITS.contacts, rxLists: LIMITS.rxLists, dtmfContacts: LIMITS.dtmfContacts, aprs: LIMITS.aprs };

const S = {
	model: null,
	history: new History(),
	fileName: "codeplug",
	dirty: false,
	tab: "channels",
	grid: null,
	radios: [],
	targets: [],		// one per radio image the codeplug may be made for (targets.js), from radios.json
	keysRadio: null,	// the radio whose keys the Radio tab shows when the codeplug is made for none or all (keysTarget)
	targetKey: "",		// the one picked: "" none, "all", or a target's key (madeFor)
	conn: null,		// {transport, radio, image: the radio's bytes as last read or written, cable}
	lastRadioImage: null,	// the last connection's image, for a bug report after it closed
	areaSource: null,	// only a read/write on this connection establishes a settings merge baseline
	areaBase: null,		// that baseline: the settings area as read or last written (kv.js areaForWrite)
	texts: null,		// the Radio tab's settings and the keys as loaded or last written (writeparts.js partTexts)
	iddbChanged: false,
	dbEdits: { dmr: false, nxdn: false },	// what of the ID database was changed here (writeparts.js iddbScope)
	sim: location.hash.startsWith("#sim"),		// #sim-foreign: a radio still holding stock data in its settings area
	filter: {},		// per table: {text, column, mode, zone}; kept while the page is open, so a tab switch keeps it
};

const root = document.getElementById("editor");
const toolbar = h("div", { class: "ed-toolbar" });
const status = h("div", { class: "ed-status small muted", "aria-live": "polite" });
const tabs = h("nav", { class: "ed-tabs", role: "tablist", "aria-label": t("editor.tabs") });
const view = h("div", { class: "ed-view" });
const messages = h("div", { class: "ed-messages", "aria-live": "polite" });

// --- Model changes ---

// A DMR ID database or an NXDN ID directory in the image
const hasDb = (b) => !!dbHeader(b) || !!nxdnHeader(b);

// texts, iddbChanged, dbEdits: a restored draft's, from before the edits it holds. A removed database isn't kept as a
// change. A draft from before dbEdits was kept counts its change as a DMR one (written whole, as it was then)
function load(model, name, { fromRadio = false, texts = partTexts(model.base.bytes), iddbChanged = false, dbEdits = null } = {}) {
	S.model = model;
	S.areaSource = fromRadio ? S.conn : null;
	S.areaBase = model.base;
	S.texts = texts;
	S.fileName = name;
	S.history.reset();
	S.dirty = false;
	S.iddbChanged = iddbChanged && hasDb(model.base.bytes);
	S.dbEdits = S.iddbChanged ? { dmr: !!(dbEdits?.dmr ?? true), nxdn: !!dbEdits?.nxdn } : { dmr: false, nxdn: false };
	S.iddbSkipped = null;
	if (!fromRadio && S.conn) S.conn.dbKnown = false;
	otherLayoutNote(model);
	refresh();
	draftSoon();
}

// The ID database changed here: kind "dmr" (the DMR database: a write replaces it whole) or "nxdn" (the NXDN ID
// directory alone)
function iddbEdited(kind) {
	S.iddbChanged = true;
	S.dbEdits = { ...S.dbEdits, [kind]: true };
}

// A codeplug made by another editor whose tag ids clash with ours (codeplug/foreign.js): one warning, kept above the
// messages that follow the open until it is dismissed or another codeplug is loaded
let otherNote = null;
function otherLayoutNote(model) {
	otherNote = null;
	const o = model.otherLayout;
	if (!o) return;
	const n = h("div", { class: "notice warn" }, h("p", {}, t("editor.other_layout", { n: o.channels })));
	const close = button("×", () => {
		n.remove();
		otherNote = null;
	}, { quiet: true });
	close.setAttribute("aria-label", t("editor.dismiss"));
	close.classList.add("ed-dismiss");
	n.prepend(close);
	otherNote = n;
	messages.replaceChildren(n);
}

// Run fn as one undoable change. A channel it left in a listen band (an import, a pasted RX) gets TX on RX in the same
// step, as decode gives a loaded one
function change(label, fn) {
	S.history.record(S.model, label);
	const r = fn();
	if (r === false) {
		S.history.cancel();
		return false;
	}
	for (const c of S.model.channels) followListen(c);
	S.dirty = true;
	refresh();
	draftSoon();
	return true;
}

let draftTimer = null;
function draftSoon() {
	clearTimeout(draftTimer);
	draftTimer = setTimeout(() => {
		try {
			saveDraft({ bytes: saveBytes(encode(S.model)), name: S.fileName, dirty: S.dirty, texts: S.texts, iddbChanged: S.iddbChanged, dbEdits: S.dbEdits,
				nxdnSource: S.model.nxdnSource ?? null, at: new Date().toISOString() });
		} catch {
			// an invalid model can't be encoded yet; the next change saves it
		}
	}, 800);
}

// report: a failure worth a bug report gets the way to make one
// report: the record of the error shown (diag.error's return): under the message, that it was sent automatically, or
// how to report it
function say(text, kind = "info", { report = null } = {}) {
	if (kind === "bad") diag.note(`shown: ${text}`);
	const n = h("div", { class: `notice ${kind}` }, h("p", {}, text));
	const line = report ? reportedLine(report) : null;
	if (line) n.append(line);
	const close = button("×", () => n.remove(), { quiet: true });
	close.setAttribute("aria-label", t("editor.dismiss"));
	n.prepend(close);
	close.classList.add("ed-dismiss");
	messages.replaceChildren(...(otherNote ? [otherNote] : []), n);
}

// --- Rendering ---

function problems() {
	const on = madeFor();
	// with a radio on the line its own features check the modes (validate); its target adds the frequencies
	return [...validate(S.model, { features: S.conn ? features() : null }),
		...targetProblems(S.model, S.conn ? on.map((x) => ({ ...x, features: null })) : on, t("editor.target.all", { n: radioCount() }))];
}

// The radios the codeplug is made for (targets.js): the radio on the line, else the one picked, else every radio the
// site offers ("all"), else none. Every radio stores the same codeplug; these say what a channel does on each
const TARGET_PREF = "rfoundry-editor-target";
function madeFor() {
	if (S.conn) {
		const x = targetFor(S.targets, S.conn.transport?.probe?.board, S.conn.radio?.id);
		return x ? [x] : [];
	}
	if (S.targetKey === "all") return S.targets;
	const x = S.targets.find((y) => y.key === S.targetKey);
	return x ? [x] : [];
}

// The power levels the choices name: the radio on the line reports its own (transport.js); a single radio picked has
// its profile; with all of them or none, the portable scale's generic names
function powerProfile() {
	if (S.conn) return S.conn.transport?.power ?? madeFor()[0]?.power ?? null;
	const on = madeFor();
	return on.length === 1 ? on[0].power : null;
}

// radios, not images: a radio with a build option (two power ratings) is one radio
const radioCount = () => new Set(S.targets.map((x) => x.radio)).size;

function pickTarget(key) {
	S.targetKey = key;
	try {
		localStorage.setItem(TARGET_PREF, key);
	} catch { /* a private window: the choice lasts this page */ }
	S.grid = null;
	refresh();
}

// One option per radio; a radio with several images (two power ratings) is a group of its images, so "All 5 radios"
// lists five radios
function targetOptions() {
	const by = new Map();
	for (const x of S.targets) by.set(x.radio, [...(by.get(x.radio) || []), x]);
	const named = (x, name) => (pausedRadio(x) ? t("editor.target.paused_name", { name }) : name);
	return [...by.values()].map((xs) => xs.length === 1 ? h("option", { value: xs[0].key }, named(xs[0], xs[0].name))
		: h("optgroup", { label: named(xs[0], S.radios.find((r) => r.id === xs[0].radio)?.name || xs[0].radio) },
			...xs.map((x) => h("option", { value: x.key }, x.name))));
}

// A radio whose development is paused (radios.json paused: a fork's crucible.toml [[paused]]) or that is experimental
// (radios.json experimental: [[experimental]]): the editor still makes codeplugs for it, and says what is known to be
// wrong. Its radios.json entry, or null
const pausedRadio = (x) => S.radios.find((r) => r.id === x?.radio && (r.paused || r.experimental)) || null;

// The note under the toolbar when the one radio the codeplug is made for (picked, or on the line) is paused or
// experimental; none for "all", where it would stand on every codeplug
function pausedNote() {
	const on = madeFor();
	const r = on.length === 1 || S.conn ? pausedRadio(on[0]) : null;
	return r ? h("p", { class: "ed-target-note", role: "note" }, h("b", { class: "ed-flag" }, t("editor.target.flag")), " ",
		r.experimental ? t("editor.target.experimental_note", { radio: r.name, note: tOr(`flash.experimental.note.${r.id}`, r.experimental.note) })
			: t("editor.target.paused", { radio: r.name })) : null;
}

// The Made For picker: none, all of them, or one radio. With a radio on the line it shows that radio, fixed
function targetPicker() {
	if (!S.targets.length) return null;
	const sel = h("select", { id: "ed-target", onchange: () => pickTarget(sel.value) },
		h("option", { value: "" }, t("editor.target.any")),
		S.targets.length > 1 ? h("option", { value: "all" }, t("editor.target.all", { n: radioCount() })) : null,
		...targetOptions());
	if (S.conn) {
		const x = madeFor()[0];
		sel.replaceChildren(h("option", { value: "" }, x ? x.name : S.conn.radio.name));
		sel.disabled = true;
	} else sel.value = S.targets.some((x) => x.key === S.targetKey) || S.targetKey === "all" ? S.targetKey : "";
	return h("div", { class: "ed-group ed-target" }, h("label", { for: "ed-target" }, t("editor.target.label")), sel);
}

// The connected radio's firmware features (its probe), which say the channel modes it runs; null without a radio
// The features the editor offers modes and systems for: the radio on the line's, else those of any radio the codeplug is
// made for (a channel mode one of them has), else null (no radio: everything). A page whose radios are the only ones
// it serves (data-targets="all") reads none picked as any of them, so it never offers a mode none of its radios runs
function features() {
	if (S.conn) return S.conn.probe?.features ?? "";
	const on = madeFor().length || root.dataset.targets !== "all" ? madeFor() : S.targets;
	return on.length && on.every((x) => x.features) ? [...new Set(on.flatMap((x) => x.features))] : null;
}

function refresh() {
	const p = problems();
	const errors = p.filter((x) => x.level === "error").length;
	renderToolbar(errors);
	const counts = {
		channels: S.model.channels.length, zones: S.model.zones.length, contacts: S.model.contacts.length,
		rxLists: S.model.rxLists.length, dtmfContacts: S.model.dtmfContacts.length, aprs: S.model.aprs.length,
		systems: S.model.systems?.length || 0, iddb: S.model.iddb?.count || 0, problems: p.length,
	};
	// the Systems tab only where a mode that has systems is offered, or the codeplug has systems
	tabs.replaceChildren(...TABS.filter((k) => k !== "systems" || systemsShown(S.model, features())).map((k) => {
		const b = h("button", { type: "button", role: "tab", "aria-selected": String(S.tab === k), class: k === "problems" && errors ? "has-errors" : "",
			onclick: () => show(k) }, t(`editor.tab.${k}`), k in counts && k !== "radio" ? h("span", { class: "ed-count" }, String(counts[k])) : null);
		return b;
	}));
	const conn = S.conn ? t("editor.status.connected", { radio: S.conn.radio.name }) : "";
	status.textContent = [S.fileName, S.dirty ? t("editor.status.unsaved") : t("editor.status.saved"), conn].filter(Boolean).join(" · ");
	renderView(p);
}

function show(tab) {
	S.tab = tab;
	S.grid = null;
	refresh();
}

function renderToolbar(errors) {
	const save = h("details", { class: "ed-menu" }, h("summary", { class: "btn" }, t("editor.save")),
		h("div", { class: "ed-menu-list" },
			button(t("editor.save.bin"), () => saveFile("bin")),
			button(t("editor.save.tftp"), () => saveFile("tftp")),
			...extensions.saveItems(api()).map(([label, fn]) => button(label, fn))));
	save.addEventListener("click", (e) => {
		if (e.target.closest(".ed-menu-list button")) save.open = false;
	});
	const input = h("input", { type: "file", accept: ".bin,.zip,.yaml,.yml,.csv,.txt", hidden: true, onchange: async () => {
		const f = input.files?.[0];
		input.value = "";
		if (f) await openPicked(f.name, new Uint8Array(await f.arrayBuffer()));
	} });
	toolbar.replaceChildren(
		h("div", { class: "ed-group" },
			button(t("editor.new"), newCodeplug),
			button(t("editor.open"), () => input.click()), input,
			save),
		h("div", { class: "ed-group" },
			button(t("editor.read"), readRadio),
			writeButton()),
		h("div", { class: "ed-group" },
			button(t("editor.undo"), undo, { disabled: !S.history.canUndo, quiet: true }),
			button(t("editor.redo"), redo, { disabled: !S.history.canRedo, quiet: true })),
		// replaceChildren, unlike h(), writes a null child as the text "null"
		targetPicker() ?? "",
		pausedNote() ?? "",
	);
}

function renderView(p) {
	const tab = S.tab;
	if (tab === "radio") return view.replaceChildren(radioTab());
	if (tab === "iddb") return view.replaceChildren(extensions.iddbTab(api()));
	if (tab === "systems") return view.replaceChildren(systemsTab(api(), features()));
	if (tab === "problems") return view.replaceChildren(problemsTab(p));
	// a table: keep the grid (focus, sort, selection) when only its rows changed
	if (S.grid && S.grid.table === tab) {
		S.grid.g.setRows(S.model[tab]);
		S.grid.refresh();
		return;
	}
	const g = new Grid({
		columns: columns(tab, S.model, t, { features: features(), power: powerProfile() }), rows: S.model[tab], t, empty: t(`editor.empty.${tab}`),
		onChange: (row, col, value) => {
			let err = null;
			change(t("editor.undo.edit"), () => {
				err = col.set(row, value);
				return err ? false : undefined;
			});
			return err;
		},
		onSelect: () => S.grid?.update(),
		onOpen: tab === "channels" || tab === "zones" || tab === "rxLists" || tab === "aprs" ? (r) => openRecord(tab, r) : null,
		onDrop: (items, target, after) => dropRows(tab, g, items, target, after),
		onStep: (d) => {
			const items = g.targets(), col = g.focus.col;
			move(tab, g, d);
			const i = g.view.indexOf(items[0]);
			if (i >= 0) g.moveTo(i, col);
		},
		onView: () => S.grid?.update(),
	});
	const actions = h("div", { class: "ed-actions" });
	// under the bar, so the filter bar keeps its place when it shows
	const note = h("div", { class: "ed-reorder-slot", "aria-live": "polite" });
	const update = () => {
		actions.replaceChildren(...tableActions(tab, g));
		note.replaceChildren(...reorderNote(g));
	};
	const { el: filters, apply, refresh, clearView } = filterBar(tab, g, update);
	S.grid = { table: tab, g, update, refresh, clearView };
	apply();
	view.replaceChildren(h("div", { class: "ed-bar" }, actions, filters), note, g.el);
}

// The table's filters: the text, the column it looks in ("All columns" by default), and on Channels the Mode and
// Zone. A count of the rows shown and a Clear button while any is on. apply() hands the filters to the grid;
// refresh() redraws the count and the actions (after an edit, which redraws the grid with the same filters)
function filterBar(tab, g, update) {
	const f = (S.filter[tab] ??= { text: "", column: "", mode: "", zone: "" });
	const modeCol = tab === "channels" ? g.columns.find((c) => c.key === "mode") : null;
	if (f.zone && f.zone !== "none" && !S.model.zones.includes(f.zone)) f.zone = "";	// the zone was deleted
	const pick = (label, opts, value, onchange) => {
		// data-on marks a list set to anything but its first choice, so a chosen filter doesn't look like the default
		const mark = (v) => { if (v) sel.dataset.on = "1"; else delete sel.dataset.on; };
		const sel = h("select", { class: "ed-filter-pick", "aria-label": label, title: label, onchange: () => { const v = opts[sel.selectedIndex][0]; mark(v); onchange(v); } },
			...opts.map(([, text]) => h("option", {}, text)));
		sel.selectedIndex = Math.max(0, opts.findIndex(([v]) => v === value));
		mark(opts[sel.selectedIndex]?.[0]);
		return sel;
	};
	const apply = () => {
		g.filter = f.text;
		g.column = g.columns.some((c) => c.key === f.column) ? f.column : "";
		g.where.clear();
		if (modeCol && f.mode) g.where.set("mode", modeWhere(modeCol, f.mode));
		if (modeCol && f.zone) g.where.set("zone", zoneWhere(() => S.model.zones, f.zone));
		g.render();
		refresh();
	};
	const count = h("span", { class: "ed-filter-count small", "aria-live": "polite" });
	let unchecked = 0;	// selected rows the filters hid since they were last cleared
	const reset = () => {
		Object.assign(f, { text: "", column: "", mode: "", zone: "" });
		unchecked = 0;
		build();
	};
	const clear = button(t("editor.filter.clear"), () => { reset(); apply(); }, { quiet: true });
	// the sort too: for actions that need the table in its stored order
	const clearView = () => { reset(); g.sort = null; apply(); };
	const refresh = () => {
		const on = g.filtering();
		unchecked = on ? unchecked + g.takeDropped() : (g.takeDropped(), 0);
		count.textContent = !on ? "" : t("editor.filter.count", { n: g.view.length, total: g.rows.length })
			+ (unchecked ? ` · ${t("editor.filter.unchecked", { n: unchecked })}` : "");
		count.hidden = clear.hidden = !on;
		update();
	};
	const el = h("div", { class: "ed-filters" });
	const build = () => {
		const parts = [];
		if (modeCol) {
			const modes = [["", t("editor.filter.mode_any")], ...modeChoices(modeCol, g.rows, (c, r) => g.text(c, r))];
			const zones = [["", t("editor.filter.zone_any")], ["none", t("editor.filter.zone_none")], ...S.model.zones.map((z) => [z, z.name])];
			parts.push(pick(t("editor.col.mode"), modes, f.mode, (v) => { f.mode = v; apply(); }),
				pick(t("editor.filter.zone"), zones, f.zone, (v) => { f.zone = v; apply(); }));
		}
		const cols = [["", t("editor.filter.column_all")], ...g.columns.map((c) => [c.key, c.label])];
		const text = h("input", { type: "search", class: "ed-filter", placeholder: t("editor.filter"), "aria-label": t("editor.filter"), value: f.text,
			oninput: (e) => { f.text = e.target.value; apply(); } });
		parts.push(h("div", { class: "ed-filter-text" }, pick(t("editor.filter.column"), cols, f.column, (v) => { f.column = v; apply(); }), text), count, clear);
		el.replaceChildren(...parts);
	};
	build();
	return { el, apply, refresh, clearView };
}

function tableActions(tab, g) {
	const sel = g.selection();
	const full = S.model[tab].length >= TABLE_MAX[tab];
	const numbered = tab !== "zones";
	const out = [
		// first, so it sits above the row checkboxes it acts on; not on a table with nothing it can set (zones, RX lists)
		bulkColumns(tab, S.model, t, { features: features(), power: powerProfile() }).length ? button(sel.length ? t("editor.bulk_edit_n", { n: sel.length }) : t("editor.bulk_edit"), () => bulkSet(tab, g), { disabled: !sel.length }) : null,
		button(t("editor.add"), () => addRecord(tab, g), { disabled: full }),
		button(t("editor.duplicate"), () => duplicate(tab, g), { disabled: full || !g.targets().length }),
		button(t("editor.delete"), () => del(tab, g), { disabled: !g.targets().length, danger: true }),
		// not while a filter is on: the row would swap with a neighbor the filter hides
		button(t("editor.move_up"), () => move(tab, g, -1), { disabled: !g.targets().length || g.filtering(), quiet: true }),
		button(t("editor.move_down"), () => move(tab, g, 1), { disabled: !g.targets().length || g.filtering(), quiet: true }),
		button(t("editor.move_to"), () => moveTo(tab, g), { disabled: !g.targets().length || g.reordered(), quiet: true }),
	].filter(Boolean);
	if (numbered) out.push(button(t("editor.renumber"), () => renumber(tab), { quiet: true }));
	out.push(...extensions.tableActions(tab, api()));
	return out;
}

// The rows shown in another order than the table's: drag and Move to are off, and one click shows the table's order
function reorderNote(g) {
	if (!g.reordered()) return [];
	return [h("p", { class: "ed-reorder-off" }, t("editor.drag.off_note"), button(t("editor.drag.clear"), () => S.grid.clearView(), { quiet: true }))];
}

// --- Table actions ---

function blank(tab) {
	const n = (base) => {
		const names = new Set(S.model[tab].map((x) => x.name));
		let i = S.model[tab].length + 1;
		while (names.has(`${base} ${i}`)) i++;
		return `${base} ${i}`;
	};
	switch (tab) {
	case "channels": return newChannel({ name: n(t("editor.new.channel")) });
	case "contacts": return newContact({ name: n(t("editor.new.contact")), id: 9 });
	case "zones": return { name: n(t("editor.new.zone")), channels: [] };
	case "rxLists": return { number: null, name: n(t("editor.new.rx_list")), contacts: [] };
	case "dtmfContacts": return { number: null, name: n(t("editor.new.dtmf")), code: "0" };
	case "aprs": return { number: null, name: "APRS", ssid: 7, lat: 0, lon: 0, path1: "WIDE1-1", path2: "", symTable: "/", symCode: ">", comment: "", txHz: 0, baud300: false, useFixed: false, qsy: false, silent: false, ambiguity: 0 };
	}
}

function addRecord(tab, g) {
	const r = blank(tab);
	change(t("editor.undo.add"), () => {
		S.model[tab].push(r);
		if (tab !== "zones") assignNumbers(S.model[tab], TABLE_MAX[tab]);
	});
	g.focusRow(r);
	if (tab === "zones" || tab === "rxLists") openRecord(tab, r);
}

// each copy right after its original, and a channel's copy in the original's zones (codeplug/duplicate.js)
function duplicate(tab, g) {
	const src = g.targets();
	const checked = g.selection().length > 0;
	let done = null;
	change(t("editor.undo.duplicate"), () => {
		done = duplicateRecords(S.model, tab, src);
		if (tab !== "zones") assignNumbers(S.model[tab], TABLE_MAX[tab]);
	});
	if (!done) return;
	// the copies become the rows an action applies to, so a second Duplicate or a Delete acts on what was just made
	if (checked) {
		g.selected = new Set(done.copies);
		g.onSelect?.(g.selection());
	}
	g.sort = null;
	g.render();
	S.grid?.refresh();	// a filter may hide a copy: the count and the actions follow
	if (done.copies.length) g.focusRow(done.copies[0]);
	const notes = [];
	if (done.copies.length < src.length) notes.push(t("editor.duplicate_table_full", { n: src.length, made: done.copies.length }));
	if (done.full.length) notes.push(t("editor.duplicate_zones_full", { n: done.full.length, zones: done.full.map((z) => `“${z}”`).join(", ") }));
	if (notes.length) {
		say(notes.join(" "), "warn");
		// on a narrow screen the focused copy scrolls the message out of view
		messages.scrollIntoView({ block: "nearest" });
	}
}

function del(tab, g) {
	const items = g.targets();
	if (!items.length) return;
	const go = () => change(t("editor.undo.delete"), () => remove(S.model, tab, items));
	if (items.length === 1) return go();
	confirmDialog(t("editor.delete_confirm", { n: items.length }), t("editor.delete"), go);
}

function move(tab, g, d) {
	const items = g.targets();
	change(t("editor.undo.move"), () => {
		if (tab === "zones") {
			const list = S.model.zones;
			const idx = items.map((x) => list.indexOf(x)).sort((a, b) => (d < 0 ? a - b : b - a));
			for (const i of idx) {
				const j = i + d;
				if (j < 0 || j >= list.length || items.includes(list[j])) continue;
				[list[i], list[j]] = [list[j], list[i]];
			}
			return;
		}
		// numbered records swap numbers with their neighbor in number order
		const list = [...S.model[tab]].sort((a, b) => a.number - b.number);
		const idx = items.map((x) => list.indexOf(x)).sort((a, b) => (d < 0 ? a - b : b - a));
		for (const i of idx) {
			const j = i + d;
			if (j < 0 || j >= list.length || items.includes(list[j])) continue;
			[list[i].number, list[j].number] = [list[j].number, list[i].number];
			[list[i], list[j]] = [list[j], list[i]];
		}
		S.model[tab].sort((a, b) => a.number - b.number);
	});
	g.sort = null;
	g.render();
}

// A drop from the grid: the rows go before or after the target row as one block, one Undo step
function dropRows(tab, g, items, target, after) {
	const numbered = tab !== "zones";
	const at = dropIndex(S.model[tab], items, target, after, { numbered });
	if (at == null) return;
	change(t("editor.undo.move"), () => (moveRecords(S.model[tab], items, at, { numbered }) ? undefined : false));
	g.focusRow(items[0]);
}

// Move to: the targets go to a number (numbered tables) or a position (zones), as one block
function moveTo(tab, g) {
	const items = g.targets();
	if (!items.length || g.reordered()) return;
	const numbered = tab !== "zones";
	const max = numbered ? TABLE_MAX[tab] : S.model.zones.length;
	const first = numbered ? Math.min(...items.map((x) => x.number ?? max)) : S.model.zones.indexOf(items[0]) + 1;
	const input = h("input", { type: "number", min: 1, max, step: 1, value: first, class: "ed-filter", required: true });
	const err = h("p", { class: "small ed-err", role: "alert" });
	const go = (close) => {
		const n = Number(input.value);
		if (!Number.isInteger(n) || n < 1 || n > max) {
			err.textContent = t("editor.move_to.range", { max });
			return input.focus();
		}
		close();
		change(t("editor.undo.move"), () => (moveRecords(S.model[tab], items, positionIndex(S.model[tab], items, n, { numbered }), { numbered }) ? undefined : false));
		g.focusRow(items[0]);
	};
	input.addEventListener("keydown", (e) => {
		if (e.key === "Enter") {
			e.preventDefault();
			go(() => input.closest("dialog")?.close());
		}
	});
	const d = dialog(t("editor.move_to_title", { n: items.length }), [
		h("label", { class: "ed-move-to" }, h("span", {}, t(numbered ? "editor.move_to.number" : "editor.move_to.position")), input),
		h("p", { class: "small muted" }, t(numbered ? "editor.move_to.number_hint" : "editor.move_to.position_hint")), err,
	], t("editor.move_to_ok"), go);
	input.select();
	return d;
}

function renumber(tab) {
	change(t("editor.undo.renumber"), () => {
		const list = [...S.model[tab]].sort((a, b) => a.number - b.number);
		list.forEach((r, i) => (r.number = i + 1));
		S.model[tab] = list;
	});
}

// Bulk Edit: on channels every field of the channel form, elsewhere the table's editable columns, as one Undo
function bulkSet(tab, g) {
	const rows = g.selection();
	if (!rows.length) return;
	const opts = { features: features(), power: powerProfile() };
	const groups = tab === "channels"
		? formBulkGroups(channelForm(S.model, t, { ...opts, targets: madeFor() }), rows,
			{ t, options: (key, list) => (key === "power" ? powerOptions(t, opts.power, {}, list) : null) })
		: columnBulkGroups(bulkColumns(tab, S.model, t, opts), rows);
	groups.push(...extensions.bulkGroups(tab, rows, api()));
	if (!groups.some((x) => x.fields.length)) return;
	bulkDialog(t("editor.bulk_edit_n", { n: rows.length }), groups, rows, t, {
		zones: tab === "channels" ? S.model.zones : null,
		onApply: (picks, zones) => {
			// a dry run first: a value one record refuses stops the change before any record is touched
			const { error } = runBulk(rows, picks, { dry: true });
			if (error) return error;
			change(t("editor.undo.bulk"), () => {
				runBulk(rows, picks);
				zoneApply(rows, zones);
				if (tab === "channels") syncModes(S.model);
			});
			return null;
		},
	});
}

function openRecord(tab, r) {
	if (tab === "channels") {
		// a channel of a kind keeps its stand-in record (channelmodes.js syncModes), whatever the form's hidden fields hold
		// the Zones field: the zones ticked join or leave in the same undo step as the channel's other fields
		const zones = zonePick(S.model.zones, r);
		formDialog(t("editor.channel_title", { name: r.name }), channelForm(S.model, t, { features: features(), power: powerProfile(), targets: madeFor(), zones }), r, t, (work) => change(t("editor.undo.edit"), () => {
			Object.assign(r, work);
			syncModes(S.model);
			for (const z of S.model.zones) zones.chosen.has(z) ? joinZone(z, r) : leaveZone(z, r);
		}));
	} else if (tab === "zones") {
		membersDialog(t("editor.zone_title", { name: r.name }), r.channels, [...S.model.channels].sort((a, b) => a.number - b.number), LIMITS.zoneChannels, t,
			(c) => `${c.number} · ${c.name}`, (list, prio) => change(t("editor.undo.edit"), () => {
				r.channels = list;
				r.priority = prio && list.includes(prio) ? prio : null;
			}), { name: r.name, pick: { label: t("editor.zone_priority"), none: t("editor.none"), value: r.priority ?? null } });
	} else if (tab === "rxLists") {
		membersDialog(t("editor.rx_list_title", { name: r.name }), r.contacts, S.model.contacts.filter((c) => c.type === "group"), LIMITS.rxListContacts, t,
			(c) => `${c.name} (${c.id})`, (list) => change(t("editor.undo.edit"), () => (r.contacts = list)), { name: r.name });
	} else if (tab === "aprs") {
		formDialog(t("editor.aprs.title", { name: r.name }), aprsForm(t), r, t, (work) => change(t("editor.undo.edit"), () => Object.assign(r, work)));
	}
}

// --- Radio tab: the radio-wide settings ---

function radioTab() {
	const g = S.model.general;
	const field = (key, label, max, help, parse) => {
		const input = h("input", { type: "text", value: g[key] ?? "", maxlength: max, id: "g-" + key, spellcheck: "false" });
		const err = h("span", { class: "small ed-err" });
		input.addEventListener("change", () => {
			const res = parse(input.value);
			if (res.error) {
				err.textContent = res.error;
				return;
			}
			err.textContent = "";
			change(t("editor.undo.edit"), () => (S.model.general = { ...S.model.general, [key]: res.value }));
		});
		return h("div", { class: "form-row" }, h("label", { for: "g-" + key }, label), input, help ? h("span", { class: "small muted" }, help) : null, err);
	};
	const text = (max) => (v) => (v.length > max ? { error: t("editor.err.too_long", { max }) } : { value: v });
	const num = (lo, hi) => (v) => {
		const n = Number(v.trim() || 0);
		return Number.isInteger(n) && n >= lo && n <= hi ? { value: n } : { error: t("editor.err.range", { min: lo, max: hi }) };
	};
	// a number kept as a key of the settings area (kv.js KEYS): the row gives its range, empty is an absent key
	const areaKey = (name) => (v) => parseAreaKey(KEYS.find((row) => row.name === name), v, t);
	// a bool kept as a key of the settings area: Not set (an absent key, the radio keeps its own), On or Off
	const onOff = (key, label) => {
		const sel = h("select", { id: "g-" + key },
			h("option", { value: "" }, t("editor.general.not_set")),
			h("option", { value: "1" }, t("editor.general.on")),
			h("option", { value: "0" }, t("editor.general.off")));
		sel.value = g[key] == null ? "" : g[key] ? "1" : "0";
		sel.addEventListener("change", () => change(t("editor.undo.edit"),
			() => (S.model.general = { ...S.model.general, [key]: sel.value === "" ? null : sel.value === "1" })));
		return h("div", { class: "form-row" }, h("label", { for: "g-" + key }, label), sel,
			h("span", { class: "small muted" }, t("editor.general.tone_help")));
	};
	// a signaling tone record of the settings area (kv.js RECORD_KEYS, codeplug-settings.md 3.3): Not set, or Set with the
	// outputs and the ten steps. A value out of range is the Problems tab's to say
	const sigBlock = (row) => {
		const rec = g[row.name];
		const id = `g-${row.name}`;
		const put = (next) => change(t("editor.undo.edit"), () => (S.model.general = { ...S.model.general, [row.name]: next }));
		const title = h("h4", { class: "sig-title" }, t(`editor.sig.${row.name.slice(3).toLowerCase()}`));
		if (rec == null) {
			// Not set: the radio's own sound, which Play previews and Customize starts from (kv.js sigStandard)
			const std = sigStandard(row);
			const play = button(t("editor.sig.play"), () => sigPlay(std, play, t), { quiet: true });
			play.setAttribute("aria-label", t("editor.sig.play_standard"));
			return h("section", { class: "sig-card sig-off" }, h("div", { class: "sig-head" }, title,
				h("span", { class: "small muted sig-state" }, t("editor.sig.unset")), play,
				button(t("editor.sig.customize"), () => put(std), { quiet: true })));
		}
		const outputs = (key, air) => {
			const o = h("select", { id: `${id}-${key}` },
				...[0, 1, 2, 3, 4].filter((v) => air || (v !== 3 && v !== 4)).map((v) => h("option", { value: String(v) }, t(`editor.sig.out.${v}`))));
			o.value = String(rec[key]);
			o.addEventListener("change", () => put({ ...rec, [key]: Number(o.value) }));
			return h("div", { class: "form-row" }, h("label", { for: o.id }, t(key === "dmr" ? "editor.sig.digital" : "editor.sig.fm")), o);
		};
		// a step's cell: a number that stays as typed until it is valid; an out of range one is marked, never clamped
		const cell = (key, i, max, step) => {
			const bad = rec[key][i] > max || rec[key][i] % step !== 0;
			const inp = h("input", { type: "number", min: "0", max: String(max), step: String(step), value: String(rec[key][i]), inputmode: "numeric",
				class: bad ? "sig-bad" : "", "aria-invalid": bad ? "true" : "false",
				"aria-label": `${t("editor.sig.step", { n: i + 1 })} ${t(`editor.sig.${key === "hz" ? "hz" : "ms"}`)}` });
			inp.addEventListener("change", () => {
				const n = Math.trunc(Number(inp.value));
				put({ ...rec, [key]: rec[key].map((x, j) => (j === i ? (Number.isFinite(n) && n >= 0 ? n : 0) : x)) });
			});
			return h("td", {}, inp);
		};
		// the chain ends at the first step of 0 ms (kv.js, sigtone.h), so the steps after it are shown dimmed
		let ended = false;
		const rows = Array.from({ length: SIG_STEPS }, (_, i) => {
			const dim = ended;
			if (rec.ms[i] === 0) ended = true;
			return h("tr", { class: dim ? "sig-dim" : "" }, h("th", { scope: "row" }, String(i + 1)),
				cell("hz", i, SIG_HZ_MAX, SIG_HZ_UNIT), cell("ms", i, SIG_MS_MAX, 10));
		});
		let total = 0;
		for (const m of rec.ms) {
			if (m === 0) break;
			total += m;
		}
		const sum = h("p", { class: "small sig-total" + (total > SIG_MS_MAX ? " ed-err" : " muted") },
			total === 0 ? t("editor.sig.empty") : t(total > SIG_MS_MAX ? "editor.sig.over" : "editor.sig.total", { ms: total, max: SIG_MS_MAX }));
		const roll = h("div", { class: "sig-roll", role: "img", "aria-label": t("editor.sig.roll", { ms: total }) });
		roll.innerHTML = sigRollSvg(rec);
		const play = button(t("editor.sig.play"), () => sigPlay(rec, play, t), { quiet: true });
		return h("section", { class: "sig-card" },
			h("div", { class: "sig-head" }, title, play, button(t("editor.sig.reset"), () => put(null), { quiet: true })),
			h("div", { class: "sig-body" },
				h("div", { class: "sig-side" }, h("div", { class: "sig-outs" }, outputs("dmr", row.air), outputs("fm", row.fmAir)),
					h("p", { class: "small muted sig-note" }, t("editor.sig.digital_note")), roll, sum),
				h("div", { class: "sig-tables" }, ...[rows.slice(0, SIG_STEPS / 2), rows.slice(SIG_STEPS / 2)].map((half) =>
					h("table", { class: "sig-steps" },
						h("thead", {}, h("tr", {}, h("th", {}, t("editor.sig.step_col")), h("th", {}, t("editor.sig.hz")), h("th", {}, t("editor.sig.ms")))),
						h("tbody", {}, ...half))))));
	};
	const parts = [
		h("div", { class: "form-grid ed-radio-form" },
			field("dmrId", t("editor.general.dmr_id"), 8, t("editor.general.dmr_id_help"), num(0, 0xFFFFFF)),
			field("radioName", t("editor.general.radio_name"), LIMITS.radioName, t("editor.general.radio_name_help"), text(LIMITS.radioName)),
			field("bootLine1", t("editor.general.boot1"), LIMITS.bootText, null, text(LIMITS.bootText)),
			field("bootLine2", t("editor.general.boot2"), LIMITS.bootText, null, text(LIMITS.bootText)),
			field("groupHang", t("editor.general.group_hang"), 3, t("editor.general.hang_help"), num(0, 255)),
			field("privateHang", t("editor.general.private_hang"), 3, t("editor.general.hang_help"), num(0, 255)),
			field("arsServer", t("editor.general.ars_server"), 8, t("editor.general.ars_server_help"), areaKey("arsServer")),
			field("ipGateway", t("editor.general.ip_gateway"), 8, t("editor.general.ip_gateway_help"), areaKey("ipGateway")),
			onOff("callEndTone", t("editor.general.call_end_tone")),
			onOff("totWarnTone", t("editor.general.tot_warn_tone")),
			onOff("batteryTone", t("editor.general.battery_tone")),
			onOff("txDenyTone", t("editor.general.tx_deny_tone")),
			...modeSettingsPart(api(), features())),
		h("h3", {}, t("editor.sig.title")),
		h("p", { class: "small muted" }, t("editor.sig.help")),
		h("div", { class: "sig-grid" }, ...RECORD_KEYS.map(sigBlock)),
		keysSection(),
	];
	if (S.conn) {
		const p = S.conn.probe;
		parts.push(h("h3", {}, t("editor.connected_radio")), h("dl", { class: "specs" },
			h("dt", {}, t("editor.radio_model")), h("dd", {}, S.conn.radio.name),
			h("dt", {}, t("editor.firmware")), h("dd", {}, p?.git || "?")));
		// transmit power tuning, only where the radio reports it has it
		if (String(p?.features || "").split(",").includes("PA_TUNE")) {
			parts.push(h("h3", {}, t("editor.patune.title")), h("p", { class: "small muted" }, t("editor.patune.offer")),
				h("p", {}, button(t("editor.patune.open"), openPowerTuning)));
		}
	}
	return h("div", {}, ...parts);
}

// --- Keys (keyspart.js): Settings > Keys of one radio ---

// The radio whose keys the Radio tab shows: the one on the line, else the one the codeplug is made for, else the one
// picked in the section (every radio stores the same slots, but each has its own keys). A radio, not an image: the
// images of one radio have the same keys
const KEYS_PREF = "rfoundry-editor-keys-radio";
function keysTarget() {
	const on = madeFor();
	if (S.conn || on.length === 1) return on[0] ?? null;
	const radios = keysRadios();
	let want = S.keysRadio;
	if (want == null) {
		try {
			want = localStorage.getItem(KEYS_PREF);
		} catch { /* a private window */ }
	}
	return radios.find((x) => x.radio === want) || radios[0] || null;
}
const keysRadios = () => S.targets.filter((x, i, all) => x.keys && all.findIndex((y) => y.radio === x.radio) === i);

function keysSection() {
	const x = keysTarget();
	let picker = null;
	if (!S.conn && madeFor().length !== 1 && keysRadios().length > 1) {
		picker = h("select", { id: "ed-keys-radio", onchange: () => {
			S.keysRadio = picker.value;
			try {
				localStorage.setItem(KEYS_PREF, picker.value);
			} catch { /* a private window: the choice lasts this page */ }
			refresh();
		} }, ...keysRadios().map((y) => h("option", { value: y.radio }, S.radios.find((r) => r.id === y.radio)?.name || y.name)));
		picker.value = x?.radio ?? "";
	}
	const version = S.conn ? S.conn.probe?.version ?? null : null;
	const has = S.conn ? switchTest({ version, board: S.radios.find((r) => r.id === x?.radio) }) : switchTest({ features: x?.features });
	const radio = x ? { name: S.conn ? S.conn.radio.name : S.radios.find((r) => r.id === x.radio)?.name || x.name, keys: x.keys } : null;
	return keysPart({ slots: S.model.general.keySlots, radio, has, count: knownCount(version), picker, t,
		put: (next) => {
			// the tab is drawn again: focus goes back to the select that changed, so a keyboard keeps its place
			const at = document.activeElement?.id;
			change(t("editor.undo.edit"), () => (S.model.general = { ...S.model.general, keySlots: next }));
			if (at) document.getElementById(at)?.focus();
		} });
}

// --- Transmit power tuning (patune.js) ---

function openPowerTuning() {
	return exclusive(async () => {
		let c;
		try {
			c = await connect();
			if (!c) return;
			const link = c.transport.link;
			const info = await link.patuneInfo();
			if (!info) return say(t("editor.patune.none", { radio: c.radio.name }), "warn");
			const read = async () => {
				const out = [];
				for (let b = 0; b < info.bands.length; b++) out.push(await link.patuneGet(b, info.rows.length, info.bands[b].hz.length, info.levels));
				return out;
			};
			const data = await read();
			diag.note("power tuning read", { bands: info.bands.map((b) => b.name) });
			const probe = c.probe || S.conn?.probe;
			patuneDialog({ info, data, t, reload: read,
				levelGuide: info.levelGuide ? {
					read: (token) => link.patuneLevelInfo(token),
					trial: (...args) => link.patuneLevelTrial(...args),
					store: (...args) => link.patuneLevelStore(...args),
					readSlots: info.levelSlots ? () => link.patuneLevelSlots() : null,
					storeSlot: info.levelSlots ? (...args) => link.patuneLevelStoreSlot(...args) : null,
					simTune: S.sim ? (hz) => S.fake.patune.levelTuneHz = hz : null,
				} : null,
				guide: {
					read: (point, hz) => link.patuneGuideRead(point, hz, info.levels),
					test: (point, hz, step, dmr) => link.patuneGuideTest(point, hz, step, dmr),
					store: (point, hz, steps) => link.patuneGuideSet(point, hz, steps),
				},
				radio: { board: probe?.board || c.radio.id, name: c.radio.name, firmware: probe?.version?.release || probe?.git || "" },
				store: (b, own) => link.patuneSet(b, own).then(() => diag.note("power tuning stored", { band: info.bands[b].name })),
				clear: () => link.patuneClear().then(() => diag.note("power tuning cleared")),
				error: (e) => {
					diag.note("power tuning refused", { status: e?.status, error: e?.message });
					if (e instanceof LinkError && e.status === 2) return t("editor.patune.err_values");
					if (e instanceof LinkError && e.status === 7) return t("editor.patune.err_refused");
					return radioError(e) || String(e?.message || e);
				} });
		} catch (e) {
			await fail("power tuning", e);
		}
	});
}

// --- Signaling tone roll and preview ---

// The chain as a pitch against time: a bar a step, as wide as it lasts on a fixed axis of SIG_MS_MAX and as high as its
// frequency (0 to SIG_HZ_MAX). A pause is a tick on the baseline. Steps after the first of 0 ms are not drawn; what is
// past the limit is marked. Numbers only, so it is safe to set as markup
function sigRollSvg(rec) {
	const W = 900, H = 72, pad = 2;
	let x = 0, out = "";
	for (let i = 0; i < SIG_STEPS && rec.ms[i] > 0; i++) {
		const w = rec.ms[i], hz = Math.min(rec.hz[i], SIG_HZ_MAX);
		const over = x + w > SIG_MS_MAX;
		const cls = over ? "sig-r-over" : "sig-r-bar";
		if (hz === 0) out += `<rect class="sig-r-pause" x="${x}" y="${H - 3}" width="${Math.max(w - 2, 1)}" height="3"/>`;
		else {
			const bh = Math.max(4, Math.round((hz / SIG_HZ_MAX) * (H - pad * 2)));
			out += `<rect class="${cls}" x="${x}" y="${H - bh}" width="${Math.max(w - 2, 1)}" height="${bh}" rx="2"/>`;
		}
		x += w;
	}
	const grid = [300, 600].map((g) => `<line class="sig-r-grid" x1="${g}" x2="${g}" y1="0" y2="${H}"/>`).join("");
	return `<svg viewBox="0 0 ${W} ${H}" preserveAspectRatio="none" focusable="false"><rect class="sig-r-bg" width="${W}" height="${H}" rx="4"/>${grid}${out}</svg>`;
}

let sigAudio = null;
// Plays the chain on the browser's speaker: a sine a step with 2 ms fades, as the radio makes it (sigtone.c)
function sigPlay(rec, btn, t) {
	try {
		sigAudio = sigAudio || new (window.AudioContext || window.webkitAudioContext)();
		const ctx = sigAudio;
		const now = ctx.currentTime + 0.05;
		let at = now;
		for (let i = 0; i < SIG_STEPS && rec.ms[i] > 0; i++) {
			const d = Math.min(rec.ms[i], SIG_MS_MAX) / 1000;
			if (rec.hz[i] > 0) {
				const o = ctx.createOscillator(), g = ctx.createGain();
				o.frequency.value = Math.min(rec.hz[i], SIG_HZ_MAX);
				g.gain.setValueAtTime(0, at);
				g.gain.linearRampToValueAtTime(0.25, at + 0.002);
				g.gain.setValueAtTime(0.25, Math.max(at + 0.002, at + d - 0.002));
				g.gain.linearRampToValueAtTime(0, at + d);
				o.connect(g).connect(ctx.destination);
				o.start(at);
				o.stop(at + d + 0.01);
			}
			at += d;
		}
		btn.disabled = true;
		setTimeout(() => { btn.disabled = false; }, Math.max(100, (at - now) * 1000 + 100));
	} catch {
		btn.textContent = t("editor.sig.no_audio");
	}
}

// --- Problems tab ---

function problemsTab(p) {
	if (!p.length) return notice(t("editor.problems.none"), "ok");
	const rows = p.map((x) => {
		const what = x.item ? (x.item.number ? `${t(`editor.tab.${x.table}`)} ${x.item.number} · ${x.item.name}` : `${t(`editor.tab.${x.table}`)} · ${x.item.name}`) : t(`editor.tab.${x.table === "general" ? "radio" : x.table}`);
		const go = x.item ? button(t("editor.problems.show"), () => {
			show(x.table);
			S.grid?.g.focusRow(x.item);
		}, { quiet: true }) : button(t("editor.problems.show"), () => show(x.table === "general" ? "radio" : x.table), { quiet: true });
		return h("tr", {}, h("td", {}, h("span", { class: `badge ${x.level === "error" ? "badge-bad" : "badge-testing"}` }, t(`editor.level.${x.level}`))),
			h("td", {}, what), h("td", {}, t(`editor.problem.${x.code}`, { ...x.params, field: x.field ? t(`editor.field.${x.field}`) : "" })), h("td", {}, go));
	});
	return h("div", { class: "table-wrap" }, h("table", { class: "data" }, h("tbody", {}, ...rows)));
}

// --- Files ---

async function openPicked(name, bytes) {
	try {
		const f = await openFile(name, bytes);
		if (f.kind === "image") {
			load(decode(f.image), name.replace(/\.[^.]+$/, ""));
			say(t("editor.opened", { name }), "ok");
		} else if (f.kind === "converted") {
			// another firmware's codeplug (a stock radio's backup, say): converted, never shown as raw bytes
			load(decode(f.image), name.replace(/\.[^.]+$/, ""));
			const c = f.counts;
			diag.note("codeplug converted", { from: f.from, ...c, notes: f.notes });
			say(t("editor.converted", { name, format: t(`editor.format.${f.from}`), channels: c.channels, zones: c.zones, contacts: c.contacts, rxLists: c.rxLists }),
				f.notes.length ? "warn" : "ok");
			if (f.notes.length) {
				dialog(t("editor.converted_left_out"), [h("ul", {}, ...f.notes.map((x) => h("li", {}, t(`editor.qdmr.note.${x.code}`, { n: x.n }))))],
					null, null, () => {}, { cancel: t("editor.close") });
			}
		} else if (f.kind === "foreign") {
			diag.note("codeplug not readable", { format: f.format, size: bytes.length });
			say(f.format === "tyt-uv380-rdt" ? t("editor.err.foreign_rdt") : t("editor.err.foreign", { format: t(`editor.format.${f.format}`) }), "bad");
		} else {
			const handled = await extensions.openText(f, name, api());
			if (!handled) say(t("editor.err.unknown_file", { name }), "bad");
		}
	} catch (e) {
		const rec = diag.error("open file", e, { name, size: bytes?.length });
		say(e instanceof FileError ? t(`editor.err.${e.code}`, { name }) : t("editor.err.open_failed", { error: e.message }), "bad", { report: rec });
	}
}

function saveFile(kind) {
	const errors = problems().filter((p) => p.level === "error");
	if (errors.length) return say(t("editor.err.fix_first", { n: errors.length }), "bad");
	const img = encode(S.model);
	// keys (channel-modes.md 8) go into a file only when the user turns them on for this export
	const n = countSecrets(img.bytes);
	if (!n) return saveImage(kind, img);
	const box = h("input", { type: "checkbox", id: "keep-secrets" });
	dialog(t("editor.secrets.title"), [h("p", {}, t("editor.secrets.text", { n })),
		h("div", { class: "form-row form-check" }, h("label", { for: "keep-secrets" }, t("editor.secrets.include")), box)],
	t("editor.save"), (close) => {
		close();
		if (!box.checked) withoutSecrets(img.bytes);
		saveImage(kind, img);
	});
}

function saveImage(kind, img) {
	if (kind === "tftp") {
		download("codeplug.bin", tftpBytes(img, iddbEnd(S.conn?.radio)));
		say(t("editor.saved_tftp"), "info");
		return;
	}
	download(`${datedName(S.fileName)}.bin`, saveBytes(img));
	S.dirty = false;
	refresh();
	draftSoon();
}

function newCodeplug() {
	const go = () => {
		load(empty(), "codeplug");
		clearDraft();
	};
	if (S.dirty) confirmDialog(t("editor.new_confirm"), t("editor.new"), go);
	else go();
}

// --- Radio ---

async function connect() {
	// a connection whose port went away (a radio unplugged, or restarted after a write) is made again: kept, every
	// later read or write went to nothing and failed with no answer
	if (S.conn?.transport.lost) {
		diag.note("radio connection lost: connecting again");
		await dropConnection();
	}
	if (S.conn) return S.conn;
	let stream, cable = false;
	if (S.sim) {
		// #sim-compact: firmware that reads a format C ID database; &release=vYY.M: a radio that runs that release;
		// &git_time=N: a build of a commit from that time (Unix seconds)
		const hash = location.hash;
		// #sim-patune: a radio with transmit power tuning (fakepatune.js); &factory=refused: factory values it refuses;
		// &rows=unused: a band whose levels come from its top row only; &guide=1: guided calibration
		const patune = hash.startsWith("#sim-patune");
		// &board=NAME: another radio (its debug link board name); &keys=N, &off=A,B: VERSION keys= and off=
		const arg = (k) => hash.match(new RegExp(`[#&]${k}=([^&]*)`))?.[1];
		S.fake = S.fake || new FakeCpsRadio({ board: arg("board") ? decodeURIComponent(arg("board")) :
			patune ? (arg("guide") === "1" ? "Baofeng DM-36" : "MD-9600") : "DM-1701",
			image: CodeplugImage.blank().bytes, foreign: hash === "#sim-foreign", keys: arg("keys") ?? null, off: arg("off") ?? null,
			patune: patune ? new FakePaTune({ factory: arg("factory") === "refused" ? [REFUSED_FIRST] : [],
				unused: arg("rows") === "unused" ? UNUSED_ROWS : [], guided: arg("guide") === "1",
				levelGuide: arg("levels") === "1", levelSlots: arg("slots"),
				levelTuneHz: arg("band") === "vhf" ? 146000000 : 446000000 }) : null,
			// #sim-modes: firmware that runs every channel mode the editor knows (modes.js). #sim-nxdn: firmware with NXDN
			// caller ID (with &release=v0.15.0, a release the editor adds NXDN callsigns for: nxdn-iddb.md 5.4)
			features: patune ? "FM,DMR,PA_TUNE" : hash.startsWith("#sim-compact") ? "FM,DMR,IDDB_COMPACT" :
				hash.startsWith("#sim-nxdn") ? "FM,DMR,IDDB_COMPACT,NXDN,NXDN_ID_LOOKUP" : hash.startsWith("#sim-modes") ? "FM,DMR,DMR_TRUNK,P25,P25_TRUNK,NXDN,YSF,M17" : "FM,DMR", release: hash.match(/[#&]release=([\w.]+)/)?.[1],
			gitTime: Number(hash.match(/[#&]git_time=(\d+)/)?.[1]) || 0 });
		stream = S.fake.stream();
	} else {
		if (!serialSupported()) throw new TransportError("no_serial");
		// one chooser for both links: the radio's own USB port, or a programming cable, told apart by the port's USB ID.
		// A port granted before where RadioFoundry answers needs no chooser. A radio in USB network mode is asked for
		// its serial port first, where WebUSB reaches it (netmode.js); it goes back when it restarts. The wait is short:
		// the chooser below must still open in this click
		await toSerial({ http: false, ms: CLICK_WAIT_MS });
		const known = await knownRadioPort([RFOUNDRY_USB, ...CABLES]);
		let port = known?.port;
		if (!port) {
			try {
				port = await serialApi().requestPort({ filters: [RFOUNDRY_USB, ...CABLES] });
			} catch (e) {
				if (e?.name !== "NotFoundError") throw e;
				say(t("editor.connect.none"), "warn");
				// the message says a radio in network mode isn't listed: the radio's own page switches it where
				// WebUSB couldn't (netmode.js). A tab, so from a click
				const go = button(t("flash.net.switch"), async () => {
					go.disabled = true;
					const r = await toSerial();
					say(t(r.back ? "flash.net.switched" : "flash.net.switch_unseen"), r.back ? "info" : "warn");
				});
				messages.lastChild?.append(h("p", {}, go), h("p", { class: "small" }, t("flash.net.not_secure")));
				return null;
			}
		}
		const info = port.getInfo?.() || {};
		cable = !(info.usbVendorId === RFOUNDRY_USB.usbVendorId && info.usbProductId === RFOUNDRY_USB.usbProductId);
		diag.note(known ? "port known" : "port chosen", { cable, ...info });
		stream = known?.stream || await SerialStream.open(port);
	}
	const tr = new CpsSerial(stream, { cable });
	try {
		const { radio, probe } = await tr.identify(S.radios);
		diag.note("radio found", { radio: radio.id, board: probe.board, git: probe.git, features: probe.features });
		// dbKnown: the radio's ID database is the model's (read or written since the model was loaded)
		S.conn = { transport: tr, radio: sizedRadio(tr), probe, image: null, uid: null, cable, dbKnown: false };
		return S.conn;
	} catch (e) {
		await tr.close();
		throw e;
	}
}

// The radio as radios.json has it, its codeplug's room cut to what this one says it has (transport.js end), so the ID
// database is sized for it
function sizedRadio(tr) {
	const r = tr.radio, cp = r.codeplug;
	return tr.end < cp.end - cp.base ? { ...r, codeplug: { ...cp, end: cp.base + tr.end } } : r;
}

function radioError(e) {
	if (e instanceof TransportError) {
		const p = { ...e.params };
		if (typeof p.addr === "number") p.addr = `0x${p.addr.toString(16).toUpperCase()}`;
		return t(`editor.radio_err.${e.code}`, p);
	}
	if (e instanceof FastError && e.status === "no answer") return t("editor.radio_err.no_answer");
	if (noDeviceChosen(e)) return null;	// the user closed the port chooser
	// the browser's own serial errors (a port another program holds, a radio unplugged): what to do, then its words
	const key = browserErrorKey(e);
	if (key) return `${t(key)} (${e.message})`;
	return t("editor.radio_err.other", { error: e?.message || String(e) });
}

// A failure with a radio: into the log and the console with what was being done, then shown with the way to report it
async function fail(stage, e) {
	const rec = diag.error(stage, e);
	await dropConnection();
	const msg = radioError(e);
	if (msg) say(msg, "bad", { report: rec });
}

// A radio fresh from its original firmware may still hold that firmware's data where RadioFoundry keeps its settings: it then
// refuses every write (settings-store.md 5). Offer to prepare it; true when the radio can take the write
async function ensureStorage(c) {
	if (c.storage?.region === "ours") return true;
	c.storage = await c.transport.storage();
	diag.note("storage region", c.storage);
	if (c.storage?.region !== "foreign") return true;
	const go = await new Promise((resolve) => {
		let ok = false;
		dialog(t("editor.storage.title"), [h("p", {}, t("editor.storage.text", { radio: c.radio.name })), h("p", {}, t("editor.storage.text2"))],
			t("editor.storage.prepare"), (close) => { ok = true; close(); }, () => resolve(ok));
	});
	if (!go) return false;
	const done = await withProgress(t("editor.storage.preparing", { radio: c.radio.name }), async (bar) => {
		bar.set(0, 1);
		return c.transport.claimStorage();
	});
	diag.note("storage claim", { done });
	if (!done) throw new TransportError("storage_claim_failed");
	c.storage = { region: "ours" };
	say(t("editor.storage.done", { radio: c.radio.name }), "ok");
	c.prepared = true;	// said again with the write's outcome, which replaces this message
	return true;
}

async function withProgress(title, fn) {
	const bar = progressBar();
	const ctrl = new AbortController();
	const d = dialog(title, [bar.el], null, null, () => ctrl.abort(), { cancel: t("editor.stop") });
	try {
		return await fn(bar, ctrl.signal);
	} finally {
		d.close();
	}
}

// One radio operation at a time. Connecting shows no dialog while it probes (up to 2 s), so a second click on Read
// started a second connection to the same port: it failed with "The port is already open", and its failure dropped
// the first connection too
let radioBusy = false;
async function exclusive(fn) {
	if (radioBusy) return diag.note("radio busy: click ignored");
	radioBusy = true;
	try {
		return await fn();
	} finally {
		radioBusy = false;
	}
}

// The radio on the line now. A write sends only the bytes that differ from c.image, so c.image must be this radio's:
// a programming cable stays open while one radio is swapped for the next, and the bytes the last one had are not the
// new one's. A different chip UID, or none (firmware that doesn't say), drops c.image and the write reads first
async function onLine(c) {
	const uid = usableUid(await c.transport.who(S.radios));
	c.radio = sizedRadio(c.transport);
	if (c.image && (!uid || uid !== c.uid)) {
		diag.note("radio changed: read before write", { was: c.uid, now: uid });
		c.image = null;
		c.dbKnown = false;
		S.areaSource = null;
	}
	// this radio's bytes from an earlier session (files.js): only with the fast protocol, which trusts a block of it
	// only where the radio's CRC matches; the CPS would trust it whole
	if (uid !== c.cacheUid) {
		const bytes = uid && c.transport.fast ? await loadRadioImage(uid) : null;
		c.cache = bytes ? new CodeplugImage(bytes) : null;
		c.cacheUid = uid;
		if (c.cache) diag.note("radio image from an earlier session", { bytes: bytes.length });
	}
	c.uid = uid;
}

// The radio's bytes as now known kept for the next session; the ID database's from the cache when this session
// didn't read it (the fast protocol checks each block anyway)
function keepRadioImage(c) {
	if (!c.uid || !c.transport.fast || !c.image) return;
	let img = c.image;
	if (!c.dbKnown && c.cache) {
		img = c.image.clone();
		for (const [a, b] of dbRanges(c.cache)) {
			img.ensure(b);
			img.bytes.set(c.cache.bytes.subarray(a, b), a);
		}
	}
	c.cache = img.clone();
	saveRadioImage(c.uid, c.cache.bytes);
}

// The offer to convert a format N database to C, after a read: at most once in 12 hours for each radio model,
// whatever the answer (a converted database isn't offered again anyway)
const CONVERT_QUIET = 12 * 3600 * 1000;

function convertDue(radio) {
	const key = `rfoundry-editor-iddb-convert:${radio}`;
	try {
		if (Date.now() - Number(localStorage.getItem(key) || 0) < CONVERT_QUIET) return false;
		localStorage.setItem(key, String(Date.now()));
	} catch { /* without storage the offer comes after every read */ }
	return true;
}

// A read of the ID database expected to take this long or longer (seconds) is offered, not made
const IDDB_ASK = 20;

// db: the DMR database's header; bytes and seconds: what reading it takes. Only the DMR database is offered: the NXDN
// callsigns are read whatever the answer (readRadio)
function askIddb(c, db, bytes, seconds) {
	return new Promise((done) => {
		let yes = false;
		dialog(t("editor.iddb_read.title"), [h("p", {}, t("editor.iddb_read.text", { radio: c.radio.name, n: db.count,
			size: kb(bytes), time: duration(seconds) })), h("p", {}, t("editor.iddb_read.skip_help"))],
		t("editor.iddb_read.read"), (close) => {
			yes = true;
			close();
		}, () => done(yes), { cancel: t("editor.iddb_read.skip") });
	});
}

const kb = (n) => n >= 1e6 ? `${(n / 1048576).toFixed(1)} MB` : `${Math.ceil(n / 1024)} KB`;

function duration(s) {
	return s < 90 ? t("editor.about_seconds", { n: Math.ceil(s / 5) * 5 }) : t("editor.about_minutes", { n: Math.round(s / 60) });
}

// The ID database a read skipped, read now into the codeplug (the Caller ID tab's button)
// The radio on the line holds the codeplug last read from it (img): its regions read again and compared
async function sameCodeplug(c, img) {
	const now = await withProgress(t("editor.reading", { radio: c.radio.name }), (bar, signal) =>
		c.transport.read({ iddb: false, signal, cache: img, progress: (n, total) => bar.set(n, total) }));
	const at = (x, a, b) => x.bytes.subarray(a, Math.min(b, x.bytes.length));
	return EDITOR_REGIONS.every(([a, b]) => equal(at(now, a, b), at(img, a, b)));
}

function readSkippedIddb() {
	return exclusive(async () => {
		const c = S.conn;
		try {
			if (!c?.image || !S.iddbSkipped || S.iddbChanged) return;
			const [was, known] = [c.image, c.dbKnown];
			await onLine(c);
			// firmware that doesn't give its chip UID: the codeplug read again (with the fast protocol only the blocks that
			// changed move) and unchanged is the same radio
			if (!c.image && !c.uid && await sameCodeplug(c, was)) {
				c.image = was;
				c.dbKnown = known;
			}
			if (!c.image) return say(t("editor.iddb_read.swapped"), "warn");
			// the header from the radio, not from c.image: a write since the read left the model's erased header there
			const img = await withProgress(t("editor.reading_iddb", { radio: c.radio.name }), async (bar, signal) =>
				c.transport.readIddb(await c.transport.readIddbHeader({ signal }), { signal, cache: c.image,
					progress: (n, total) => bar.set(n, total) }));
			// the database's bytes into the codeplug being edited (its other edits kept) and into the radio's as last read
			if (hasDb(img.bytes)) {
				for (const [a, b] of dbRanges(img)) {
					for (const dst of [S.model.base, c.image]) {
						dst.ensure(b);
						dst.bytes.set(img.bytes.subarray(a, b), a);
					}
				}
			}
			S.model.iddb = dbHeader(S.model.base.bytes);
			c.dbKnown = true;
			keepRadioImage(c);
			S.iddbSkipped = null;
			diag.note("iddb read", { bytes: img.bytes.length });
			refresh();
			draftSoon();
		} catch (e) {
			await fail("read ID database", e);
		}
	});
}

async function readRadio() {
	const go = () => exclusive(async () => {
		try {
			const c = await connect();
			if (!c) return;
			await onLine(c);
			// the ID database can be megabytes: its header first, and a long read of it offered, not made. Then one read
			// (one progress bar) of the codeplug and, when wanted, the database
			// a database known from this session, or from an earlier one's image with the same header: only changed blocks move
			const head = await c.transport.readIddbHeader();
			const cached = (!!c.image && c.dbKnown) || (!!c.cache && equal(c.cache.bytes.subarray(IDDB_HEADER[0], IDDB_HEADER[1]),
				head.bytes.subarray(IDDB_HEADER[0], IDDB_HEADER[1])));
			const db = dbHeader(head.bytes), nx = nxdnHeader(head.bytes);
			const dbBytes = c.transport.iddbBytes(head);
			// the slow part is the DMR database: only it is offered, and the NXDN callsigns are always read
			const dmrBytes = dbBytes - c.transport.nxdnRest(head).reduce((n, [a, b]) => n + b - a, 0);
			const rate = c.rate || (c.cable ? 9000 : 30000);
			const seconds = cached ? 0 : Math.ceil(dmrBytes / rate);
			const readDb = dbBytes > 0 && (!db || seconds < IDDB_ASK || await askIddb(c, db, dmrBytes, seconds));
			// the read leaves the radio's DMR database unread: its NXDN callsigns are read alone, checked as the radio checks
			// them, so every later plan knows them unit by unit (nxdn-iddb.md 6.3)
			const skipped = !!db && !readDb;
			const t0 = performance.now(), moved = c.transport.moved;
			// the header just read serves as the cache for its own block on a first read
			let live = null;
			const img = await withProgress(t("editor.reading", { radio: c.radio.name }), async (bar, signal) => {
				const r = await c.transport.read({ iddb: readDb, signal, cache: c.image || c.cache || head, progress: (n, total) => bar.set(n, total) });
				if (skipped && nx) live = await c.transport.readNxdnLive({ signal, cache: c.image || c.cache });
				return r;
			});
			// how fast this radio and cable read, for the next estimate (a read from the cache says nothing): by the bytes
			// that crossed the link, not the progress, which also counts blank blocks the fast protocol skips. A read of a
			// few blocks is mostly round trips: too few to tell
			const took = c.transport.moved - moved;
			if (!c.image && took >= 65536) c.rate = took / Math.max(0.25, (performance.now() - t0) / 1000);
			diag.note("read done", { bytes: img.bytes.length, iddb: readDb, dbBytes, seconds });
			// the NXDN directory read alone, into the radio's bytes as known
			if (live?.state === "ok") {
				for (const [a, b] of nxdnRanges(live.head.bytes)) {
					img.ensure(b);
					img.bytes.set(live.head.bytes.subarray(a, b), a);
				}
			}
			c.image = img.clone();
			c.dbKnown = !skipped;
			c.liveHead = head.bytes.slice(IDDB_HEADER[0], IDDB_HEADER[1]);
			keepRadioImage(c);
			if (skipped) {
				// the model without the DMR database (its header erased): a write leaves the radio's as it is. The radio's
				// NXDN callsigns are the codeplug's, placed after its own (none) as a saved file holds them
				img.bytes.fill(0xFF, IDDB_HEADER[0], IDDB_HEADER[1]);
				if (live?.state === "ok") nxdnPlace(img, live.dir.units);
			}
			load(decode(img), `${c.radio.id}-codeplug`, { fromRadio: true });
			// nxdn: callsigns the radio holds that this page couldn't read whole (a directory it can't trust)
			S.iddbSkipped = skipped ? { count: db.count, nxdn: live?.state === "bad" ? nx.count : 0, bytes: dmrBytes, seconds } : null;
			if (S.iddbSkipped) refresh();
			say(t("editor.read_done", { radio: c.radio.name, channels: S.model.channels.length, contacts: S.model.contacts.length }), "ok");
			// the database's format against what this radio's firmware reads (iddb-compact.md 6)
			const fmt = S.model.iddb?.format;
			if (fmt === "C" && !c.transport.compact) {
				iddbEdited("dmr");
				say(t("editor.iddb.old_radio_reads_none"), "warn");
			} else if (fmt === "N" && c.transport.compact && convertDue(c.radio.id)) {
				confirmDialog(t("editor.iddb.upgrade", { radio: c.radio.name }), t("editor.iddb.convert"), upgradeIddb,
					{ onClose: () => offerUpdate(c) });
				return;
			}
			offerUpdate(c);
		} catch (e) {
			await fail("read codeplug", e);
		}
	});
	if (S.dirty) confirmDialog(t("editor.read_confirm"), t("editor.read"), go);
	else go();
}

// Features a newer release may add that change what the editor can do with the radio, with what each gains
const UPDATE_GAINS = ["CPS_FAST", "IDDB_COMPACT", "DMR_TRUNK", "P25", "P25_TRUNK", "NXDN"];
let releaseList = null;

// After a read: a newer release for this radio (releases.json, updateFor), offered once per tab for each radio, running
// build and release
// <div id="editor" data-update="off">: a page for builds other than the project's releases offers none of them
async function offerUpdate(c) {
	if (root.dataset.update === "off") return;
	const v = c.transport.probe?.version || {};
	const gitTime = Number(v.git_time) || 0;
	if (!v.release && !gitTime) return;
	if (!releaseList) {
		try {
			releaseList = (await (await fetch(`${ROOT}data/releases.json`)).json()).releases || [];
		} catch {
			return;
		}
	}
	const rel = updateFor(releaseList, c.radio.id, v.release, gitTime);
	if (!rel) return;
	// a release by its name, any other build by its commit and that commit's date
	const running = v.release || t("editor.update.build", { git: v.git, date: fmtDate(new Date(gitTime * 1000), { dateStyle: "medium" }) });
	const key = `rfoundry-editor-update:${c.radio.id}:${v.release || v.git}:${rel.version}`;
	try {
		if (sessionStorage.getItem(key)) return;
		sessionStorage.setItem(key, "1");
	} catch { /* without storage the offer comes after every read */ }
	const has = String(c.transport.probe.features || "").split(",");
	const gains = UPDATE_GAINS.filter((f) => String(rel.features || "").split(",").includes(f) && !has.includes(f));
	diag.note("update offered", { running: v.release || v.git, release: rel.version, gains });
	const body = [h("p", {}, t("editor.update.text", { radio: c.radio.name, version: rel.version, running }))];
	if (gains.length) body.push(h("p", {}, t("editor.update.gains")), h("ul", {}, ...gains.map((f) => h("li", {}, t(`editor.update.gain.${f}`)))));
	dialog(t("editor.update.title"), body, t("editor.update.go"), async (close) => {
		// the flasher's tab needs the port: this one lets go of it (opened first, in the click, so no popup blocker stops it)
		window.open(`${HOME}flash/index.html#update`, "_blank", "noopener");
		close();
		if (S.conn === c) await dropConnection();
	}, () => {}, { cancel: t("editor.update.later") });
}

function writeButton() {
	const b = button(t("editor.write"), () => writeRadio(), { primary: true });
	b.dataset.write = "";
	return b;
}

// After a write: the keyboard on the new button, and the message in view (a small screen has it below the fold)
function focusWrite() {
	document.querySelector("[data-write]")?.focus({ preventScroll: true });
	messages.scrollIntoView({ block: "nearest" });
}

// ticks: the Write dialog's boxes as they were before the ID database was cut to fit (offerFit)
function writeRadio(ticks = null) {
	return exclusive(() => planWrite(ticks));
}

async function planWrite(ticks = null) {
	const errors = problems().filter((p) => p.level === "error");
	if (errors.length) {
		say(t("editor.err.fix_first", { n: errors.length }), "bad");
		return show("problems");
	}
	let stage = "connect";
	try {
		const c = await connect();
		if (!c) return;
		stage = "prepare radio";
		if (!await ensureStorage(c)) return;
		stage = "encode codeplug";
		const own = encode(S.model);
		stage = "check radio";
		await onLine(c);
		// read every time: what isn't chosen goes out as the radio's own bytes, and its keys or settings may have been
		// changed on the radio since the last read (with the fast protocol only the blocks that changed move)
		stage = "read before write";
		const now = await withProgress(t("editor.comparing", { radio: c.radio.name }), (bar, signal) =>
			c.transport.read({ iddb: false, signal, cache: c.image || c.cache, progress: (n, total) => bar.set(n, total) }));
		if (c.image) copyRegions(c.image, now);
		else c.image = now;
		// the caller ID data the radio holds now, checked every time: the DMR database's header (an NXDN ID directory goes
		// after it, iddbScope) and the NXDN callsigns' header where that puts them, with or without a DMR database
		const live = await c.transport.readIddbHeader();
		const liveHead = live.bytes.length >= IDDB_HEADER[1] ? live.bytes.slice(IDDB_HEADER[0], IDDB_HEADER[1]) : null;
		const liveNx = nxdnHeader(live.bytes);
		stage = "plan write";
		// An opened file (including a restored draft) is a replacement, not an edit of this radio's keys.
		// Using its bytes as a merge baseline silently drops unchanged channel tags and trunking systems.
		const file = own.clone();
		try {
			areaForWrite(file.bytes, c.image.bytes, S.areaSource === c ? S.areaBase?.bytes : null);
			ownIdentity(file, own);
		} catch (e) {
			if (!(e instanceof RangeError)) throw e;
			return say(t("editor.write.area_full_file"), "bad");
		}
		const parts = partsState(file, own, c.image, S.texts);
		const header = dbHeader(own.bytes), nxdn = nxdnHeader(own.bytes);
		const db = iddbState({ header, nxdn, known: c.dbKnown, changed: S.iddbChanged, skipped: !!S.iddbSkipped, edits: S.dbEdits });
		// a write that may carry caller ID data: the radio's NXDN callsigns read now, unit by unit, and checked as the radio
		// checks them. Never taken from an earlier read: the radio may have been written since, with the same count
		let nxLive = { head: live, state: liveNx ? "bad" : "none", dir: null };
		if (liveNx && (db.offered || S.iddbChanged)) {
			stage = "read NXDN callsigns";
			nxLive = await withProgress(t("editor.comparing", { radio: c.radio.name }), (bar, signal) =>
				c.transport.readNxdnLive({ signal, cache: c.image }));
			stage = "plan write";
		}
		const installed = nxLive.state === "ok" ? nxLive.dir.units : null;
		// what the write is planned on, checked again just before anything is sent (transport.js write: expect)
		const expect = callerIdKey(nxLive.head);
		// the NXDN callsigns the write places: the codeplug's own, or, when nothing here asked to change the radio's (no
		// NXDN import or removal, none in the codeplug), the radio's own, placed again after the DMR database the write
		// leaves (nxdn-iddb.md 6.3). A DMR change never drops them unasked
		const mine = sourceOf(S.model);
		const keepLive = !S.dbEdits.nxdn && !mine.units.length && !!installed?.length;
		const source = keepLive ? { units: installed, name: null, cap: null } : mine;
		const prepared = c.prepared ? `${t("editor.storage.done", { radio: c.radio.name })} ` : "";
		c.prepared = false;
		// with nothing to write the dialog still opens: the radio may need another person's identity
		const same = !PARTS.some((p) => parts[p].differs) && !db.offered;
		if (same && prepared) return say(prepared + t("editor.write_nothing", { radio: c.radio.name }), "ok");
		const ticked = ticks ?? { ...Object.fromEntries(PARTS.map((p) => [p, parts[p].start])), iddb: db.start, person: null };
		// a compact database to a radio that reads only format N goes as format N (iddb-compact.md 6)
		let converted = null;
		const database = () => {
			if (header?.format !== "C" || c.transport.compact) return { own, older: null };
			if (!converted) {
				const copy = own.clone();
				converted = { own: copy, older: convertDb(copy, "N", { end: c.transport.end }) };
			}
			return converted;
		};
		// what the boxes send: want (null: the settings don't fit together) and what it takes, from the bytes just read
		const choose = () => {
			const iddb = ticked.iddb;
			const d = iddb ? database() : { own, older: null };
			// firmware not verified for the NXDN ID directory (nxdn-iddb.md 5.4) gets the ID database without it: the
			// directory stays in the codeplug, for a radio that can use it, and never counts against this radio's room
			const nxdnOk = c.transport.nxdn;
			// a DMR database past this radio's room (a file or draft made for a bigger radio, or built with no radio chosen)
			// is never sent: it is offered cut to fit, or removed. DMR comes first: the NXDN callsigns are planned in what
			// room it leaves (callerid.js), never the reverse
			let tooBig = iddb && !d.older && idDbEnd(own.bytes) > c.transport.end;
			// an identity for this write only is none of the codeplug's
			const { person } = ticked;
			const sent = Object.fromEntries(PARTS.map((p) => [p, ticked[p] || (!parts[p].differs && !(person && p === "identity"))]));
			// an edit left out keeps the codeplug unsaved; the radio's own settings or keys kept over a file's are no edit
			const unsent = PARTS.some((p) => !sent[p] && parts[p].changed);
			const out = { sent, unsent, iddb, own, person, same, older: d.older, tooBig, want: null, bytes: 0, seconds: 0, scope: { scope: false }, nxdnHeld: false, iddbHeld: false,
				proj: null, source, installed, liveNx };
			const boxes = iddb || PARTS.some((p) => ticked[p]);
			if (!boxes && !person) return { ...out, nothing: true };
			let whole = d.own.clone();
			areaOf(whole.bytes).set(areaOf(file.bytes));
			try {
				if (person) whole = withPerson(whole, c.image, person);
				// by the boxes: a part not ticked that counts as the same may still differ in what the radio changes itself
				out.want = mergeParts(whole, c.image, { ...ticked, identity: ticked.identity || !!person });
			} catch (e) {
				if (!(e instanceof RangeError)) throw e;
				return out;
			}
			if (!boxes && !partDiffers(out.want.bytes, c.image.bytes, "identity")) return { ...out, nothing: true };
			let edits = S.dbEdits;
			if (iddb && !nxdnOk) {
				out.nxdnHeld = !!nxdnHeader(out.want.bytes);
				if (out.nxdnHeld) nxdnErase(out.want);
				// only the directory changed here: the box sends nothing, so the radio's DMR database stays as it is
				if (edits.nxdn && !edits.dmr) out.iddbHeld = true;
				edits = { dmr: edits.dmr, nxdn: false };
			}
			out.scope = out.iddbHeld ? { scope: false, ask: null, refuse: null }
				: iddbScope({ iddb, edits, live: liveHead, want: out.want.bytes.slice(IDDB_HEADER[0], IDDB_HEADER[1]),
					known: c.dbKnown, dmr: !!dbHeader(out.want.bytes), skipped: !!S.iddbSkipped?.count });
			// the directory alone sends no DMR byte: the codeplug's DMR database is not this write's
			if (out.scope.scope === NXDN_ONLY) out.tooBig = tooBig = false;
			// the NXDN callsigns as this radio takes them: the codeplug's source projected after the DMR database this write
			// leaves on the radio (for the directory alone the radio's own, read just now), in this radio's room
			if (out.scope.scope && nxdnOk && !out.scope.refuse && !tooBig) {
				// callsigns on the radio this page can't read whole: what the write does to them can't be told, so only an
				// NXDN change made here (an import or a removal) replaces them
				if (nxLive.state === "bad" && !S.dbEdits.nxdn) return { ...out, scope: { ...out.scope, refuse: "nxdn_unread" } };
				if (out.scope.scope === NXDN_ONLY) {
					if (!liveHead) return { ...out, scope: { ...out.scope, refuse: "nxdn_dmr_changed" } };
					out.want.ensure(IDDB_HEADER[1]);
					out.want.bytes.set(liveHead, IDDB_HEADER[0]);
				}
				out.proj = project(out.want.bytes, source, c.transport.end);
				if (out.proj.reduced) return out;
				applyNxdn(out.want, out.proj, c.transport.end);
				// NXDN callsigns on the radio that this write leaves out, by unit ID as read just now; all of them, by count,
				// when the radio's can't be read (an NXDN change made here replaces them)
				if (liveNx) {
					const lost = installed ? against(installed, out.proj.kept).lost : null;
					out.nxLoss = !installed ? { ids: null, count: liveNx.count } : lost.length ? { ids: lost, count: lost.length } : null;
				}
			}
			// firmware not verified for the directory gets none of it (nxdn-iddb.md 5.4), so a DMR write there removes the
			// callsigns the radio holds (left by earlier firmware): said first, by unit ID, also after the codeplug's own
			// were said to be held back (nxdnHeld says only that)
			if (out.scope.scope === true && !nxdnOk && liveNx && !tooBig) {
				out.nxLoss = installed ? { ids: installed.map((u) => u.id), count: installed.length } : { ids: null, count: liveNx.count };
			}
			if (!tooBig) {
				const { plan, bytes } = c.transport.cpsPlan(out.want, c.image, { iddb: out.scope.scope });
				out.bytes = bytes;
				out.seconds = estimate(bytes, c.cable, c.transport.fast ? plan.length : 0);
			}
			return out;
		};
		const general = { radio: decodeGeneral(c.image.bytes), file: decodeGeneral(file.bytes) };
		// the keys this write changes on this radio, by name, before they reach it (keyspart.js)
		const keyLines = keysReview({ before: readSlots(c.image.bytes), after: readSlots(file.bytes), radio: madeFor()[0] ?? null, t });
		const channels = { radio: 0, file: S.model.channels.length };
		try {
			channels.radio = decode(c.image).channels.length;
		} catch {
			// a codeplug the editor can't read: no count
		}
		const kinds = decodeArea(c.image.bytes).state === "newer" ? [] : identityKinds(c.transport.probe?.features);
		const person = { kinds, start: personOf(c.image.bytes, kinds) };
		// the channels and systems that go out with an ID of their own, whoever's radio it is
		const ownIds = [...S.model.channels.filter((x) => x.dmrId), ...(S.model.systems ?? []).filter((x) => x.ownId)].map((x) => x.name);
		const form = writeForm({ radio: c.radio.name, parts, db, header, nxdn, general, channels, keyLines, person, ownIds, ticked, choose, fast: !!c.transport.fast });
		const d = dialog(t("editor.write"), form.body, t("editor.write"), (close) => {
			if (!form.check()) return;
			const x = choose();
			if (x.nothing || !x.want) return;
			close();
			if (x.tooBig) return offerFit(c, ticked);
			// an NXDN ID directory the radio's DMR database leaves no safe place for: nothing is written
			if (x.scope.refuse) {
				return say(x.scope.refuse === "nxdn_unread" ? t("editor.callerid.radio_bad_write", { radio: c.radio.name, n: liveNx.count })
					: t("editor.nxdn.dmr_changed", { radio: c.radio.name }), "bad");
			}
			// fewer NXDN callsigns fit in this radio than the codeplug places: asked first, then planned again
			if (x.proj?.reduced) return offerNxdnFit(c, x, ticked);
			const names = partNames({ parts, db, ticked });
			const go = () => {
				diag.note("write plan", { sent: x.sent, iddb: x.scope.scope, bytes: x.bytes, nxdnHeld: x.nxdnHeld });
				writeChosen(c, { ...x, iddb: x.scope.scope, expect: x.scope.scope ? expect : null }, names, prepared);
			};
			// a codeplug from a file with a DMR database of its own: the directory goes after it, so it replaces the radio's
			const ask = x.scope.ask === "replace" ? () => confirmDialog(t("editor.nxdn.replace_dmr", { radio: c.radio.name }), t("editor.nxdn.replace_dmr_go"), go) : go;
			// NXDN callsigns on the radio that the write removes: said first, with their units when known
			const lose = x.nxLoss ? () => confirmDialog(t(x.nxLoss.ids ? "editor.callerid.loss_ids" : "editor.callerid.loss_count",
				{ radio: c.radio.name, n: x.nxLoss.count, ids: idList(x.nxLoss.ids) }), t("editor.callerid.loss_go"), ask) : ask;
			// NXDN callsigns this radio's firmware isn't verified for: said first, and left out of the write
			if (x.nxdnHeld) return confirmDialog(nxdnHeldText(c), t("editor.nxdn.held_go"), lose);
			lose();
		});
		form.bind(d);
	} catch (e) {
		await fail(stage, e);
	}
}

// Why Write to Radio leaves this codeplug's NXDN callsigns out (nxdn-iddb.md 5.4), by what the radio's firmware is
function nxdnHeldText(c) {
	const fw = c.transport.nxdnFw, radio = c.radio.name;
	return t(`editor.nxdn.held.${fw.why || "unknown"}`, { radio, release: fw.release || "", min: NXDN_MIN });
}

// A caller ID plan (output.js planIddb or planNxdn) made through one path. A reduction of the NXDN callsigns placed is
// asked first (nxdnpart.js reductionDialog), and its answer is taken only for the codeplug, connection and room the plan
// was made on: replan() makes the same plan again when the answer comes, and one that differs (or null: the change can
// no longer be made) changes nothing. Then commit(model, plan, choice) as one undoable change of kind ("dmr" or
// "nxdn"), and after(commit's answer, choice)
function runPlan(p, { label, kind, commit, replan, radio = S.conn?.radio?.name ?? "", after = () => {} }) {
	const conn = S.conn;
	const go = (choice) => {
		const now = choice ? replan() : p;
		if (S.conn !== conn || !now || now.base !== p.base || now.base !== S.model.base || !sameProjection(now.proj, p.proj)) {
			say(t("editor.callerid.plan_stale"), "warn");
			return refresh();
		}
		let r = null;
		change(label, () => {
			r = commit(S.model, now, choice);
		});
		markIddb(kind);
		after(r, choice);
	};
	if (p.proj.reduced) return reductionDialog(api(), p.proj, go, { radio });
	go(null);
}

const sameProjection = (a, b) => a.place === b.place && a.start === b.start && a.room === b.room && a.want === b.want &&
	a.kept.length === b.kept.length;

// kind: "dmr" (the DMR database) or "nxdn" (the NXDN ID directory alone)
function markIddb(kind = "dmr") {
	iddbEdited(kind);
	// an NXDN change replaces the radio's callsigns, never its DMR database: one a read left unread stays unread
	const sk = S.iddbSkipped;
	S.iddbSkipped = kind === "nxdn" && sk?.count ? { ...sk, nxdn: 0 } : null;
}

// The bytes the NXDN callsigns' room is measured after (planNxdn's measure): the connected radio's DMR header, as read,
// when the read skipped its DMR database and the codeplug holds none of its own; else null (the codeplug's own)
function nxdnMeasure() {
	const c = S.conn;
	if (!c?.liveHead || !S.iddbSkipped?.count || dbHeader(S.model.base.bytes)) return null;
	const b = new Uint8Array(IDDB_HEADER[1]).fill(0xFF);
	b.set(c.liveHead, IDDB_HEADER[0]);
	return b;
}

// A DMR change (an output.js op) planned with the NXDN callsigns after it, asked when it leaves fewer of them room,
// then made as one undoable change. after(r): what follows it, with op's answer
function dmrChange(op, end, label, after) {
	const p = planIddb(S.model, op, end);
	if (!p) return after(null);
	runPlan(p, { label, kind: "dmr", commit: commitIddb, replan: () => planIddb(S.model, op, end), after });
}

// The ID database rewritten in format C for a radio that reads it, as one undoable change; Write to Radio sends it
function upgradeIddb() {
	dmrChange(convertOp("C", iddbEnd(S.conn?.radio)), iddbEnd(S.conn?.radio), t("editor.iddb.convert"), (r) => {
		if (r) say(t("editor.iddb.converted", { n: r.count }), "ok");
	});
}

// The ID database cut to the names this radio has room for, or removed when the editor can't read its records, as
// one undoable change; then the write starts again. Only the DMR database is ever offered for this: the NXDN
// callsigns are planned in the room it leaves (offerNxdnFit)
function offerFit(c, ticks) {
	const db = S.model.iddb;
	const cut = db?.format === "N" || db?.format === "C";
	const label = t(cut ? "editor.iddb.fit" : "editor.rid.remove_db");
	confirmDialog(t("editor.iddb.too_big", { n: fmtNum(db?.count ?? 0), radio: c.radio.name }), label, () => {
		dmrChange(cut ? fitOp(c.transport.end) : eraseOp(), c.transport.end, label, (r) => {
			if (r?.dropped) say(t("editor.iddb.fitted", { n: fmtNum(r.count), dropped: fmtNum(r.dropped) }), "warn");
			writeRadio(ticks);
		});
	});
}

// Fewer NXDN callsigns fit in this radio after its DMR database than the codeplug asks for: the user picks the ones
// that fit (lowest unit IDs first) or DMR only, as one undoable change that keeps the full list; then the write
// starts again. Cancel changes nothing
function offerNxdnFit(c, x, ticks) {
	const base = S.model.base;
	reductionDialog(api(), x.proj, (choice) => {
		// the answer belongs to the codeplug and the connection the write was planned on: another change or another
		// connection while it waited changes nothing (Write to Radio plans it all again)
		if (S.conn !== c || S.model.base !== base) {
			say(t("editor.callerid.plan_stale"), "warn");
			return refresh();
		}
		// the source planned: the codeplug's, or the radio's own callsigns kept (they become the codeplug's, whole)
		const next = { ...x.source, cap: choice === "dmr_only" ? 0 : x.proj.kept.length };
		change(t("editor.callerid.undo_fit"), () => {
			// the codeplug's own directory too, where it fits as asked after the codeplug's DMR database
			const p = planNxdn(S.model, next, c.transport.end, nxdnMeasure());
			if (p.proj.reduced) S.model.nxdnSource = next;
			else commitNxdn(S.model, p);
		});
		markIddb("nxdn");
		writeRadio(ticks);
	}, { radio: c.radio.name, installed: x.installed, liveNx: x.liveNx });
}

// own: the codeplug as the editor holds it; want: what goes to the radio, with the radio's own bytes in the parts not
// sent; names: the parts as the result names them (writedialog.js partNames)
function writeChosen(c, { want, own, sent, iddb, unsent, person, nxdnHeld, expect = null }, names, prepared) {
	return exclusive(async () => {
		let step = "write codeplug";
		try {
			// caller ID data planned on this connection goes to no other: a radio plugged in again while the questions
			// waited is planned again from the start
			if (iddb && S.conn !== c) return say(t("editor.callerid.plan_stale"), "warn");
			const res = await withProgress(t("editor.writing", { radio: c.radio.name }), async (bar, signal) => {
				// the CPS rewrites the whole codeplug with a database; the fast protocol checks every block's CRC itself. An
				// NXDN ID directory alone (iddb "nxdn") never writes the DMR database: the transport checks the radio's DMR
				// header again first
				const r = await c.transport.write(want, iddb && !c.transport.fast ? null : c.image, { iddb, signal, cache: c.cache, expect,
					progress: (n, total) => bar.set(n, total, t("editor.progress.write")) });
				step = "verify codeplug";
				await c.transport.verify(want, r.plan, { progress: (n, total) => bar.set(n, total, t("editor.progress.verify")) });
				step = "finish write";
				await c.transport.finish();
				return r;
			});
			diag.note("write done", { bytes: res.bytes, sectors: res.sectors });
			if (iddb === NXDN_ONLY) {
				// the directory is the codeplug's now; the radio's DMR database is as it was, known or not
				copyRegions(c.image, want);
				for (const [a, b] of [IDDB_HEADER, ...nxdnRanges(want.bytes)]) {
					c.image.ensure(b);
					c.image.bytes.set(want.bytes.subarray(a, b), a);
				}
				S.iddbChanged = false;
				S.dbEdits = { dmr: false, nxdn: false };
			} else if (iddb) {
				c.image = want.clone();
				c.dbKnown = true;
				c.liveHead = want.bytes.slice(IDDB_HEADER[0], IDDB_HEADER[1]);
				S.iddbChanged = false;
				S.dbEdits = { dmr: false, nxdn: false };
				S.iddbSkipped = null;
			} else copyRegions(c.image, want);	// not its database, which isn't this radio's
			// NXDN callsigns left out (nxdn-iddb.md 5.4) are still the codeplug's own change, not yet on any radio
			if (nxdnHeld) {
				S.iddbChanged = true;
				S.dbEdits = { dmr: S.dbEdits.dmr, nxdn: true };
			}
			keepRadioImage(c);
			// the codeplug's own bytes stay the editor's, so a part not sent is still there to send or save
			S.model.base = own;
			S.model.iddb = dbHeader(own.bytes);
			if (PARTS.every((p) => sent[p])) {
				S.areaSource = c;
				S.areaBase = own;
			} else if (S.areaSource === c) S.areaBase = areaAfter(own, S.areaBase, sent);
			for (const p of PARTS) if (p !== "other" && sent[p]) S.texts = { ...S.texts, [p]: partText(own.bytes, p) };
			if (!unsent && !S.iddbChanged) S.dirty = false;
			refresh();
			draftSoon();
			const done = names.kept.length ? t("editor.write.done_parts", { radio: c.radio.name, bytes: fmtNum(res.bytes), parts: list(names.sent), kept: list(names.kept) })
				: person ? t("editor.write.done_some", { radio: c.radio.name, bytes: fmtNum(res.bytes), parts: list(names.sent) })
				: t("editor.write_done", { radio: c.radio.name, bytes: fmtNum(res.bytes) });
			const whose = person ? ` ${t("editor.write.done_person", { id: identityText(person.general) })}` : "";
			say(prepared + done + whose, "ok");
			// the dialog and the button that opened it are gone
			focusWrite();
		} catch (e) {
			await fail(step, e);
		}
	});
}

const list = (keys) => new Intl.ListFormat(document.documentElement.lang || "en", { type: "conjunction" }).format(keys.map((k) => t(k)));

async function dropConnection() {
	if (!S.conn) return;
	S.lastRadioImage = S.conn.image || S.lastRadioImage;	// a bug report can still offer it
	await S.conn.transport.close();
	S.conn = null;
	refresh();
}

// --- Undo ---

function undo() {
	step(() => S.history.undo(S.model));
}

function redo() {
	step(() => S.history.redo(S.model));
}

function step(go) {
	const was = S.model.base, wasSource = S.model.nxdnSource ?? null;
	if (go() === null) return;
	// another ID database than the one just held, so the next write offers it. None is no removal: a snapshot from
	// before a database was read or built has none, and the radio's must not be erased for that
	const now = S.model.base;
	const same = (ranges) => ranges.every(([a, b]) => equal(was.bytes.subarray(a, b), now.bytes.subarray(a, b)));
	if (now !== was && !same([...dbRanges(was), ...dbRanges(now)])) {
		// the DMR database's bytes the same both ways: the step changed the NXDN ID directory alone
		const dmr = !same([...iddbRanges(was), ...iddbRanges(now)]);
		if (hasDb(now.bytes)) iddbEdited(dmr ? "dmr" : "nxdn");
		else S.iddbChanged = false;
	} else if ((S.model.nxdnSource ?? null) !== wasSource && hasDb(now.bytes)) iddbEdited("nxdn");	// the NXDN choice alone
	S.dirty = true;
	refresh();
	draftSoon();
}

document.addEventListener("keydown", (e) => {
	if (!(e.ctrlKey || e.metaKey) || e.target.closest("input, select, textarea, dialog")) return;
	const k = e.key.toLowerCase();
	if (k === "z" && !e.shiftKey) {
		e.preventDefault();
		undo();
	} else if ((k === "z" && e.shiftKey) || k === "y") {
		e.preventDefault();
		redo();
	}
});

// --- Dialogs ---

function dialog(title, body, okLabel, onOk, onClose = () => {}, { cancel = t("editor.cancel"), primary = true } = {}) {
	const d = h("dialog", { class: "confirm editor-dialog" });
	const close = () => d.close();
	const acts = h("div", { class: "confirm-actions" }, button(cancel, close));
	if (okLabel) acts.append(button(okLabel, () => onOk(close), { primary }));
	const heading = h("h2", {}, title);
	d.append(heading, ...body, acts);
	d.addEventListener("close", () => {
		d.remove();
		onClose();
	});
	return openModal(d, heading);
}

function confirmDialog(text, okLabel, onOk, { onClose = () => {}, ...opts } = {}) {
	return dialog(okLabel, [h("p", {}, text)], okLabel, (close) => {
		close();
		onOk();
	}, onClose, opts);
}

// --- What other modules (CSV, YAML, contacts) get from the page ---

function api() {
	return {
		get model() { return S.model; },
		t, h, button, notice, say, change, load, refresh, download, dialog, confirmDialog,
		get fileName() { return S.fileName; },
		get tab() { return S.tab; },
		show,
		get radio() { return S.conn?.radio || null; },
		// whether the connected radio reads a format C ID database; null without a radio
		get compact() { return S.conn ? S.conn.transport.compact : null; },
		// the connected radio: the end of its room as an image address (its own say); null without a radio
		get room() { return S.conn ? S.conn.transport.end : null; },
		// the connected firmware for the NXDN ID directory (nxdnid.js firmware(): {ok, why, release}) and the connection it
		// was checked on, so a preview made on one connection is never applied on another; null without a radio
		get nxdnFirmware() { return S.conn ? { ...S.conn.transport.nxdnFw, conn: S.conn } : null; },
		upgradeIddb,
		get radios() { return S.radios; },
		root: ROOT,
		markIddb,
		// a caller ID plan made, a reduction asked first and checked again when answered (runPlan)
		runPlan,
		// the bytes the NXDN callsigns' room is measured after when not the codeplug's (nxdnMeasure)
		get measure() { return nxdnMeasure(); },
		// the radio's ID database when a read skipped it ({count: DMR names, nxdn: NXDN callsigns, bytes, seconds}), and
		// reading it now
		get iddbSkipped() { return S.iddbSkipped; },
		readSkippedIddb,
		encode: () => encode(S.model),
		decode, numberAll,
	};
}

// --- Start ---

// What a bug report says about the editor: no names, callsigns or IDs (automatic error reports carry it too)
function reportContext() {
	const c = S.conn, m = S.model;
	return {
		sim: S.sim,
		radio: c ? { id: c.radio?.id, board: c.probe?.board, git: c.probe?.git, features: c.probe?.features, codec: c.probe?.codec, cable: c.cable, storage: c.storage?.region } : null,
		codeplug: m ? { channels: m.channels.length, zones: m.zones.length, contacts: m.contacts.length, iddb: m.iddb?.count || 0,
			dirty: S.dirty, iddbChanged: S.iddbChanged, errors: problems().filter((p) => p.level === "error").length } : null,
		tab: S.tab,
	};
}

// What the user may add to a report: the codeplug being edited and the one last read from the radio
function reportCodeplug(image) {
	const copy = image.clone();
	withoutSecrets(copy.bytes);
	return saveBytes(copy);
}

function reportFiles() {
	const out = [];
	if (S.model) out.push({ name: "codeplug-edited.bin", label: t("report.attach_codeplug"), data: () => reportCodeplug(encode(S.model)) });
	const radio = S.conn?.image || S.lastRadioImage;
	if (radio) out.push({ name: "codeplug-radio.bin", label: t("report.attach_radio"), data: () => reportCodeplug(radio) });
	return out;
}

async function start() {
	initReporting({ tool: "editor", context: reportContext, attachments: reportFiles });
	root.replaceChildren(h("div", { class: "ed-head" }, toolbar, status), messages, tabs, view);
	try {
		const r = await fetch(`${ROOT}data/radios.json`);
		// and the radios it serves without a flasher entry (radios.json editor: Crucible's codeplug-only radios)
		const j = await r.json();
		S.radios = [...(j.radios || []), ...(j.editor || [])];
	} catch {
		S.radios = [];
	}
	S.targets = radioTargets(S.radios);
	try {
		S.targetKey = localStorage.getItem(TARGET_PREF) ?? root.dataset.targets ?? "";
	} catch {
		S.targetKey = root.dataset.targets ?? "";
	}
	// a key from another site's radios, or "all" with only one: no choice
	if (!(S.targetKey === "all" ? S.targets.length > 1 : S.targets.some((x) => x.key === S.targetKey))) S.targetKey = "";
	const draft = await loadDraft();
	if (draft?.bytes) {
		// a draft from before the texts were kept: anything in it may be an edit
		// the NXDN callsigns' full list (callerid.js), kept apart from what the image places: a draft from before it was
		// kept, or one that doesn't check, has the image's own
		const model = decode(imageFrom(draft.bytes));
		model.nxdnSource = cleanSource(draft.nxdnSource);
		load(model, draft.name || "codeplug", { texts: draft.texts ?? (draft.dirty ? null : undefined), iddbChanged: !!draft.iddbChanged, dbEdits: draft.dbEdits ?? null });
		S.dirty = !!draft.dirty;
		refresh();
		say(t("editor.draft_restored", { time: fmtDate(new Date(draft.at), { dateStyle: "medium", timeStyle: "short" }) }), "info");
	} else load(empty(), "codeplug");
	if (!serialSupported() && !S.sim) say(t("editor.no_serial"), "info");
	if (S.sim) say(t("editor.sim"), "info");
}

start();

export { S, refLabel };
