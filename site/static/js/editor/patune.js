// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The Power tuning dialog: a radio's own transmit power values in place of its factory calibration (PATUNE,
// docs/spec/debuglink.md 3.31). Offered only for a radio that reports PA_TUNE. The radio's factory values are only read:
// the dialog shows them beside the person's own, stores a whole band of own values, or removes them all (back to
// factory). It goes in four steps in one dialog: the warnings, which a person accepts first; the table of one band at a
// time; a review of every change before anything is stored; and its own confirmation for back to factory. The radio
// checks every value again (range, rows rising at each point, every power level still transmitting) and stores nothing
// it refuses. The dialog runs the same rules on the table as the radio will use it, own values over factory ones, so
// a cell the radio would refuse is named before Review, a factory one too (u120: a factory row under the lowest drive
// makes the radio refuse every table of that band, whatever the person types elsewhere).
//
// A file keeps a radio's own values as a backup (toFile, fromFile): a versioned JSON with the factory values beside
// them, for reference only. Loading one only fills the boxes; Store in radio is still the only write, and a file's
// factory values are never sent. A file from another kind of radio is refused; one whose factory values differ from
// this radio's (another radio of the same kind) needs a second yes, since its tuning can be wrong for this radio.

import { h, button, download as saveFile } from "../flasher/dom.js";
import { openModal } from "./modal.js";
import { showCalibration } from "./pa_calibration.js";
import { showLevelWizard } from "./pa_level_wizard.js";

// The lowest value a row may hold: the band's min, and for the first row the radio's first_min where it tells one
// (PATUNE INFO: the first row drives the lowest tuned level, which must drive over a fixed one under it)
export const rowMin = (band, r) => (r === 0 ? Math.max(band.min, band.first_min || 0) : band.min);

// Whether a power level is made from the row on the band (PATUNE INFO unused): the radio takes no own value on a row
// no level uses, and the rows need rise only through the ones in use
export const rowUsed = (band, r) => !(band.unused || []).includes(r);

// The cells the radio would refuse, by "row,point", with the table as the radio uses it (own over factory; own and
// factory are rows of point values, own null where the factory value applies). Each is {why, v, factory, prev, lo, hi}:
// why "unused" (an own value on a row no level uses), "range" (an own value outside min..max), "none" (no factory
// value: the radio transmits on no level here, so it refuses the band), "first" (the first row under rowMin: its power
// level doesn't transmit) or "order" (not higher than the row in use above it in the table, the one below it in drive);
// v the value, factory true when it is the factory's, prev the value of that row above, lo..hi the values that would
// pass in that box with the rest as it is (lo > hi: none, a neighbor must move first). Rows no level uses are skipped
// in the order: the radio doesn't compare them
export function checkBand(band, factory, own, unordered = []) {
	const bad = new Map();
	const at = (r, i) => own[r][i] ?? factory[r][i];
	const num = (v) => Number.isInteger(v);
	const ordered = (r) => rowUsed(band, r) && !unordered.includes(r);
	const above = (r) => { while (--r >= 0 && !ordered(r)); return r; };	// the row in use above r, -1: none
	const below = (r) => { while (++r < factory.length && !ordered(r)); return r; };
	const put = (r, i, why) => {
		if (bad.has(`${r},${i}`)) return;
		const a = ordered(r) ? above(r) : -1, z = ordered(r) ? below(r) : factory.length;
		let lo = rowMin(band, r), hi = band.max;
		if (a >= 0 && num(at(a, i))) lo = Math.max(lo, at(a, i) + 1);
		if (z < factory.length && num(at(z, i))) hi = Math.min(hi, at(z, i) - 1);
		bad.set(`${r},${i}`, { why, v: at(r, i), factory: own[r][i] == null, prev: a >= 0 ? at(a, i) : null, lo, hi });
	};
	own.forEach((row, r) => row.forEach((v, i) => {
		if (v != null && !rowUsed(band, r)) put(r, i, "unused");
		else if (v != null && (!num(v) || v < band.min || v > band.max)) put(r, i, "range");
	}));
	for (let i = 0; i < band.hz.length; i++) {
		for (let r = 0; r < factory.length; r++) {
			const v = at(r, i), a = above(r);
			if (factory[r][i] == null) put(r, i, "none");
			else if (!ordered(r)) continue;
			else if (r === 0 && num(v) && v < rowMin(band, 0)) put(r, i, "first");
			else if (a >= 0 && num(v) && num(at(a, i)) && v <= at(a, i)) put(r, i, "order");
		}
	}
	return bad;
}

// A row's own values at pct percent of the factory ones, rounded and kept in the row's range (rowMin for row r);
// null where the result is the factory value
export function scaleRow(band, factoryRow, pct, r = 1) {
	return factoryRow.map((f) => {
		if (f == null) return null;
		const v = Math.min(band.max, Math.max(rowMin(band, r), Math.round((f * pct) / 100)));
		return v === f ? null : v;
	});
}

// Every place the own values differ from those the radio has: [{band, row, point, from, to}] (from and to are null for
// the factory value)
export function changes(before, after) {
	const out = [];
	after.forEach((b, bi) => b.forEach((row, r) => row.forEach((v, i) => {
		const was = before[bi][r][i];
		if (v !== was) out.push({ band: bi, row: r, point: i, from: was, to: v });
	})));
	return out;
}

const mhz = (hz) => (hz / 1e6).toFixed(6).replace(/0+$/, "").replace(/\.$/, ".0");

export const FILE_FORMAT = "crucible-power-tuning";
export const FILE_VERSION = 1;

// The file a radio's values are saved in. radio: {board, name, firmware}; data as the radio has it now (not the
// dialog's unsaved edits), so the file is a backup of the radio
export function toFile({ info, data, radio, now = new Date() }) {
	return {
		format: FILE_FORMAT,
		version: FILE_VERSION,
		saved: now.toISOString().replace(/\.\d{3}Z$/, "Z"),
		board: radio.board,
		radio: radio.name,
		firmware: radio.firmware,
		unit: info.unit,
		rows: [...info.rows],
		bands: info.bands.map((b, bi) => ({ name: b.name, hz: [...b.hz], min: b.min, max: b.max,
			factory: data[bi].factory.map((r) => [...r]), own: data[bi].own.map((r) => [...r]) })),
	};
}

export function fileName(radio, now = new Date()) {
	const slug = String(radio.board || "radio").toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-|-$/g, "") || "radio";
	return `crucible-power-${slug}-${now.toISOString().slice(0, 10)}.json`;
}

const same = (a, b) => Array.isArray(a) && Array.isArray(b) && a.length === b.length && a.every((x, i) => x === b[i]);
const valueOk = (v) => v === null || Number.isInteger(v);
const tableOk = (tab, rows, points) => Array.isArray(tab) && tab.length === rows &&
	tab.every((r) => Array.isArray(r) && r.length === points && r.every(valueOk));

// A file's text read against the radio: {error, params} when it can't be used (the error is a text key under
// editor.patune.), else {own, differ}: own per band in the radio's band order (null where this radio's factory value
// applies, so a value equal to it is no change), differ [{band, n}] for each band whose factory values in the file are
// not this radio's
export function fromFile(text, { info, data, board }) {
	let f;
	try {
		f = JSON.parse(text);
	} catch {
		return { error: "file_bad" };
	}
	if (!f || typeof f !== "object" || f.format !== FILE_FORMAT) return { error: "file_bad" };
	if (f.version !== FILE_VERSION) return { error: "file_version", params: { v: String(f.version) } };
	if (f.board !== board) return { error: "file_board", params: { file: String(f.radio || f.board), board: String(board) } };
	const fileRows = Array.isArray(f.rows) ? f.rows.length : 0;
	const unordered = info.unordered || [];
	const missing = info.rows.slice(fileRows).some((_, i) => !unordered.includes(fileRows + i));
	// rows match by position, not by name: the firmware may rename a row ("25 W" became "H (25 W)") and a file from
	// either firmware must still load. The row names in the file are for a person.
	if (f.unit !== info.unit || !fileRows || fileRows > info.rows.length || missing ||
	    !Array.isArray(f.bands) || f.bands.length !== info.bands.length) {
		return { error: "file_shape" };
	}
	const own = [], differ = [];
	for (let bi = 0; bi < info.bands.length; bi++) {
		const b = info.bands[bi], fb = f.bands.find((x) => x && x.name === b.name);
		if (!fb || !same(fb.hz, b.hz) || !tableOk(fb.own, fileRows, b.hz.length) ||
		    !tableOk(fb.factory, fileRows, b.hz.length)) return { error: "file_shape" };
		const factory = data[bi].factory;
		let n = 0;
		fb.factory.forEach((r, ri) => r.forEach((v, i) => { if (v !== factory[ri][i]) n++; }));
		if (n) differ.push({ band: bi, n });
		own.push([...fb.own.map((r, ri) => r.map((v, i) => (!unordered.includes(ri) && v === factory[ri][i] ? null : v))),
			...data[bi].own.slice(fileRows).map((r) => [...r])]);
	}
	return { own, differ };
}

// info: PATUNE INFO (link.js patuneInfo). data: one {factory, own, levels} per band (link.js patuneGet).
// store(band, own) stores a band's own values; clear() removes them all; reload() reads every band again. Each returns
// a promise and throws on a refusal: error(e) turns it into the text shown. radio: {board, name, firmware} for a saved
// file; download(name, bytes) saves one
export function patuneDialog({ info, data, t, store, clear, reload, guide, levelGuide, error = (e) => String(e?.message || e),
	radio = { board: "", name: "", firmware: "" }, download = saveFile }) {
	const dlg = h("dialog", { class: "confirm editor-dialog patune-dialog" });
	const heading = h("h2", {}, t("editor.patune.title"));
	const body = h("div", { class: "patune-body" });
	const acts = h("div", { class: "confirm-actions patune-actions" });
	const live = h("p", { class: "patune-live", role: "status" });
	dlg.append(heading, body, live, acts);
	dlg.addEventListener("close", () => dlg.remove());

	let current = data;
	// the own values as edited: per band, rows of point values (null: factory)
	let edit = current.map((d) => d.own.map((r) => [...r]));
	let band = Math.max(0, info.bands.findIndex((_, bi) => current[bi].own.some((r) => r.some((v) => v != null))));
	let busy = false;
	const unordered = info.unordered || [];
	const points = info.levels === 5 && guide ? info.guided || [] : [];
	let point = 0;
	let factoryPoint = info.bands.length ? referencePoint(info.bands[band]) : 0;
	let factoryRow = 0;
	const legacyGuide = points.length ? guided : guidedRows;
	const guideView = levelGuide ? levelWizard : legacyGuide;

	function levelWizard() {
		showLevelWizard({
			dialog: dlg, heading, body, acts, liveRegion: live, radio: levelGuide, t, say,
			advanced: info.bands.length ? () => { legacyGuide(); acts.firstElementChild?.focus(); } : null,
		});
	}

	const say = (text, kind = "") => {
		live.textContent = text || "";
		live.className = `patune-live${kind ? ` notice ${kind}` : ""}`;
	};

	function guided() {
		showCalibration({
			dialog: dlg, body, acts, heading, points, guide, t, say, initial: point, benchMax: info.benchMax,
			advanced: (selected) => { point = selected; table(); acts.firstElementChild?.focus(); },
			reload: async () => { current = await reload(); },
		});
	}

	function referencePoint(b) {
		const reference = b.hz[0] < 280e6 ? 146e6 : 446e6;
		return b.hz.reduce((best, hz, i) =>
			Math.abs(hz - reference) < Math.abs(b.hz[best] - reference) ? i : best, 0);
	}

	function selectBand(next) {
		if (next === band) return;
		band = next;
		factoryPoint = referencePoint(info.bands[band]);
	}

	// Radios without temporary tests use the same stored overrides as the advanced table.
	// Guide the user through one factory frequency at a time and keep the existing review and write step.
	function guidedRows() {
		const b = info.bands[band], d = current[band], own = edit[band];
		const available = info.rows.flatMap((_, r) => rowUsed(b, r) && d.factory[r][factoryPoint] != null ? [r] : []);
		if (!available.includes(factoryRow)) factoryRow = available[0];
		const r = factoryRow, i = factoryPoint;
		const choices = (id, values, selected, change) => {
			const select = h("select", { id, onchange: () => {
				change(Number(select.value));
				guidedRows();
				document.getElementById(id)?.focus();
			} }, ...values.map(([value, label]) => h("option", { value, selected: value === selected }, label)));
			return select;
		};
		const bandInput = choices("guide-factory-band", info.bands.map((x, n) => [n, x.name]), band, selectBand);
		const frequency = choices("guide-factory-point", b.hz.map((hz, n) => [n, mhz(hz)]), i, (n) => { factoryPoint = n; });
		const row = choices("guide-factory-row", available.map((n) => [n, info.rows[n]]), r, (n) => { factoryRow = n; });
		const review = button(t("editor.patune.review", { n: 0 }),
			() => confirmStore(changes(current.map((x) => x.own), edit), guidedRows), { primary: true });
		const allFactory = button(t("editor.patune.all_factory"), () => confirmClear(guidedRows), { quiet: true,
			disabled: !current.some((x) => x.own.some((values) => values.some((v) => v != null))) });
		const problems = h("p", { class: "notice bad", role: "status" });
		const controls = [];
		if (r != null) {
			const factory = d.factory[r][i];
			const drive = h("input", { id: "guide-factory-drive", class: "patune-slider", type: "range",
				min: Math.min(rowMin(b, r), factory, own[r][i] ?? factory),
				max: Math.max(b.max, factory, own[r][i] ?? factory), value: own[r][i] ?? factory, step: 1 });
			const value = h("output", { for: drive.id });
			const reset = button(t("editor.patune.guide_factory_reset"), () => {
				own[r][i] = null;
				drive.value = String(factory);
				update();
			}, { quiet: true });
			drive.addEventListener("input", () => {
				const n = Number(drive.value);
				own[r][i] = n === factory ? null : n;
				update();
			});
			function update() {
				const n = own[r][i] ?? factory;
				const description = n === factory ? t("editor.patune.state_factory") :
					factory > 0 ? t("editor.patune.guide_factory_percent", { n: Math.round(100 * n / factory) }) : String(n);
				value.textContent = description;
				drive.setAttribute("aria-valuetext", description);
				reset.disabled = own[r][i] == null;
				updateReview();
			}
			controls.push(h("label", { for: row.id }, t("editor.patune.row")), row,
				h("label", { for: drive.id }, t("editor.patune.guide_drive")),
				h("div", { class: "patune-tools" }, drive, value, reset));
			update();
		} else {
			controls.push(h("p", { class: "notice warn" }, t("editor.patune.guide_missing_factory")));
			updateReview();
		}
		function updateReview() {
			const pending = pendingBands();
			const n = changes(current.map((x) => x.own), edit).length;
			const blockedBands = [...pending].filter(blocked);
			review.textContent = t("editor.patune.review", { n });
			review.disabled = !n || blockedBands.length > 0;
			problems.textContent = "";
			if (blockedBands.length) {
				const bi = blockedBands.includes(band) ? band : blockedBands[0];
				const invalidBand = info.bands[bi];
				const errors = checkBand(invalidBand, current[bi].factory, edit[bi], unordered);
				const selected = `${r},${i}`;
				const location = bi === band && errors.has(selected) ? selected : errors.keys().next().value;
				const [row, point] = location.split(",").map(Number);
				problems.textContent = why(invalidBand, row, point, errors.get(location));
			}
			problems.hidden = !problems.textContent;
		}
		say("");
		heading.textContent = t("editor.patune.guide_title");
		body.classList.add("patune-guide");
		body.replaceChildren(
			h("p", {}, t("editor.patune.guide_setup")),
			...(b.ignored ? [h("p", { class: "notice warn" }, t("editor.patune.ignored_help"))] : []),
			h("label", { for: bandInput.id }, t("editor.patune.band")), bandInput,
			h("label", { for: frequency.id }, t("editor.patune.guide_frequency")), frequency,
			h("p", {}, t("editor.patune.guide_setup_radio")),
			...controls, problems,
			h("p", { class: "small" }, t("editor.patune.guide_factory_level")),
			h("p", { class: "small" }, t("editor.patune.guide_factory_measure")));
		acts.replaceChildren(
			button(t("editor.patune.advanced"), () => { table(); acts.firstElementChild?.focus(); }, { quiet: true }),
			allFactory, h("span", { class: "patune-gap" }), button(t("editor.close"), () => dlg.close()), review);
	}

	// ---- 1. The warnings: nothing else until a person ticks that they understand them
	function warnings() {
		say("");
		heading.textContent = t("editor.patune.title");
		const ok = h("input", { type: "checkbox", id: "patune-ok" });
		const go = button(t("editor.patune.continue"), guideView, { primary: true, disabled: true });
		ok.addEventListener("change", () => { go.disabled = !ok.checked; });
		body.replaceChildren(
			h("p", {}, t("editor.patune.intro")),
			h("div", { class: "notice warn patune-warn" },
				h("p", { class: "patune-warn-head" }, t("editor.patune.warn_head")),
				h("ul", {},
					h("li", {}, t("editor.patune.warn_damage")),
					h("li", {}, t("editor.patune.warn_license")),
					h("li", {}, t("editor.patune.warn_warranty")),
					h("li", {}, t("editor.patune.warn_meter")))),
			h("p", { class: "small muted" }, t("editor.patune.factory_kept")),
			h("p", { class: "patune-ack" }, ok, h("label", { for: "patune-ok" }, t("editor.patune.understand"))));
		acts.replaceChildren(button(t("editor.cancel"), () => dlg.close()), go);
		return ok;
	}

	// ---- 2. One band's table: factory and own value at each point
	function bandState(bi) {
		if (info.bands[bi].ignored) return "ignored";
		return current[bi].own.some((r) => r.some((v) => v != null)) ? "own" : "factory";
	}

	// Built once for a band; typing updates the cells, the errors and Review in place, so focus and Tab stay where they
	// are. A box holds only the person's own value (empty: factory), the factory value is under it
	function table() {
		body.classList.remove("patune-guide");
		heading.textContent = t("editor.patune.advanced");
		const b = info.bands[band], d = current[band], own = edit[band];
		const rows = info.rows.map((_, r) => r);
		const usedRows = rows.filter((r) => rowUsed(b, r));
		const singleRow = usedRows.length === 1 ? usedRows[0] : null;
		const displayRows = singleRow == null ? rows : [singleRow, ...rows.filter((r) => r !== singleRow)];
		const tabs = h("div", { class: "ed-tabs patune-bands", role: "tablist", "aria-label": t("editor.patune.band") },
			...info.bands.map((x, bi) => h("button", { type: "button", role: "tab", "aria-selected": String(bi === band),
				onclick: () => { selectBand(bi); table(); } },
				x.name, " ", h("span", { class: `patune-state patune-${bandState(bi)}` }, t(`editor.patune.state_${bandState(bi)}`)))));
		const cells = [];
		const cell = (r, i) => {
			const f = d.factory[r][i];
			const v = own[r][i];
			const used = rowUsed(b, r);
			const id = `patune-${band}-${r}-${i}`;
			const label = t("editor.patune.cell", { row: info.rows[r], mhz: mhz(b.hz[i]) });
			// a row no level uses is off, unless it holds an own value (from a file) the person must clear
			const input = h("input", { type: "text", inputmode: "numeric", id, class: "patune-in", maxlength: "3", spellcheck: "false",
				value: v == null ? "" : String(v), "aria-label": label, "aria-describedby": `${id}-f`, disabled: f == null || (!used && v == null) });
			// the note that says why, read with the cell (an empty one is hidden: nothing to do there)
			const desc = used ? `${id}-f` : `${id}-f patune-unused-note`;
			input.addEventListener("input", () => {
				const s = input.value.trim();
				own[r][i] = s === "" ? null : /^\d+$/.test(s) ? Number(s) : NaN;
				if (!unordered.includes(r) && own[r][i] === f) own[r][i] = null;	// typing a raw factory value clears the override
				update();
			});
			input.setAttribute("aria-describedby", desc);
			const defaultKey = unordered.includes(r) ? "editor.patune.default_n" : "editor.patune.factory_n";
			const td = h("td", { class: "patune-cell" }, input,
				h("span", { class: "patune-f", id: `${id}-f` }, f == null ? t("editor.patune.no_factory") : t(defaultKey, { n: f })));
			cells.push({ r, i, td, input, used, desc });
			return td;
		};
		const row = (r) => h("tr", rowUsed(b, r) ? {} : { class: "patune-unused" }, h("th", { scope: "row" }, info.rows[r],
			rowUsed(b, r) ? null : h("span", { class: "patune-unused-tag" }, t("editor.patune.unused"))),
			...b.hz.map((_, i) => cell(r, i)));
		const group = (name, indices) => h("tbody", {},
			h("tr", { class: "patune-group" }, h("th", { scope: "rowgroup", colspan: b.hz.length + 1 }, t(name))), ...indices.map(row));
		const bodies = unordered.length ? [group("editor.patune.presets", unordered),
			group("editor.patune.calibration_rows", displayRows.filter((r) => !unordered.includes(r)))] :
			[h("tbody", {}, ...displayRows.map(row))];
		const grid = h("table", { class: "patune-table" },
			h("thead", {}, h("tr", {}, h("th", { scope: "col" }, t("editor.patune.row")),
				...b.hz.map((hz) => h("th", { scope: "col" }, t("editor.patune.mhz", { mhz: mhz(hz) }))))),
			...bodies);
		// the cells the radio would refuse, one line each: polite, it changes as the person types
		const errHead = h("p", { class: "patune-bad-head" });
		const errList = h("ul", { class: "patune-why" });
		const errOther = h("p", {});
		const errBox = h("div", { class: "notice bad patune-errors", "aria-live": "polite", hidden: true }, errHead, errList, errOther);
		const picker = h("input", { type: "file", accept: ".json,application/json", hidden: true, id: "patune-file" });
		picker.addEventListener("change", async () => {
			const file = picker.files?.[0];
			picker.value = "";
			if (file) loadText(await file.text());
		});	// polite: it changes as the person types
		// the scale helper: one row at a percentage of its factory values
		const rowPick = singleRow == null ? h("select", { id: "patune-scale-row" },
			...usedRows.map((r) => h("option", { value: String(r) }, info.rows[r]))) : null;
		const pct = h("input", { type: "text", inputmode: "numeric", id: "patune-scale-pct", class: "patune-pct", value: "100", maxlength: "3" });
		const minPct = 1, maxPct = 200;
		let scaleFields;
		if (rowPick) {
			scaleFields = [h("label", { for: rowPick.id }, t("editor.patune.scale")), rowPick,
				h("label", { for: pct.id }, t("editor.patune.scale_to")), pct, h("span", {}, "%")];
		} else {
			const label = t("editor.patune.drive_pct");
			const slider = h("input", { type: "range", id: "patune-scale-slider", class: "patune-slider",
				min: minPct, max: maxPct, value: "100", oninput: () => { pct.value = slider.value; } });
			pct.setAttribute("aria-label", label);
			pct.addEventListener("input", () => {
				const p = Number(pct.value);
				if (Number.isInteger(p) && p >= minPct && p <= maxPct) slider.value = String(p);
			});
			scaleFields = [h("label", { for: slider.id }, label), slider, pct];
		}
		const scale = button(t("editor.apply"), () => {
			const p = Number(pct.value);
			if (!Number.isInteger(p) || p < minPct || p > maxPct) return say(t("editor.patune.bad_pct"), "bad");
			say("");
			const r = singleRow ?? Number(rowPick.value);
			own[r] = scaleRow(b, d.factory[r], p, r);
			for (const c of cells) if (c.r === r) c.input.value = own[r][c.i] == null ? "" : String(own[r][c.i]);
			update();
		});
		const scaleTools = h("div", { class: "patune-tools" }, ...scaleFields, scale,
			button(t("editor.patune.band_factory"), () => {
				edit[band] = d.factory.map((r) => r.map(() => null));
				table();
			}, { quiet: true }));
		const fixed = new Set(info.fixed || []);
		const levels = h("details", { class: "patune-levels" }, h("summary", {}, t("editor.patune.levels")),
			h("p", { class: "small muted" }, t("editor.patune.levels_help")),
			h("div", { class: "patune-scroll" }, h("table", { class: "patune-table patune-ro" },
				h("thead", {}, h("tr", {}, h("th", { scope: "col" }, t("editor.patune.level")),
					...b.hz.map((hz) => h("th", { scope: "col" }, mhz(hz))))),
				h("tbody", {}, ...d.levels.map((row, l) => h("tr", fixed.has(l) ? { class: "patune-fixed" } : {},
					h("th", { scope: "row" }, unordered.length === info.levels ? info.rows[unordered[l]] : String(l + 1),
						fixed.has(l) ? h("span", { class: "patune-fixed-tag" }, t("editor.patune.fixed")) : null),
					...row.map((v) => (v == null ? h("td", { class: "patune-notx" }, t("editor.patune.no_tx")) :
						h("td", {}, String(v))))))))));
		// Keep “5 W” and similar row names together in the note.
		const unusedNote = b.unused?.length ? h("p", { class: "small muted patune-unused-note", id: "patune-unused-note" },
			t("editor.patune.unused_note", { band: b.name, rows: b.unused.map((r) => info.rows[r].replace(/ /g, "\u00a0")).join(", ") })) : null;
		body.replaceChildren(...[
			tabs,
			info.bands[band].ignored ? h("p", { class: "notice warn" }, t("editor.patune.ignored_help")) : null,
			h("p", { class: "small" }, unordered.length ? t("editor.patune.presets_help", { min: b.min, max: b.max, unit: info.unit }) : singleRow == null
				? t("editor.patune.how", { min: b.min, max: b.max, unit: info.unit })
				: t("editor.patune.how_single", { band: b.name, row: info.rows[singleRow], min: rowMin(b, singleRow), max: b.max, unit: info.unit }),
				singleRow == null && rowMin(b, 0) > b.min && rowUsed(b, 0)
					? [" ", t("editor.patune.how_first", { row: info.rows[0], n: rowMin(b, 0) })] : null),
			singleRow != null ? scaleTools : null,
			fixed.size ? h("p", { class: "small muted patune-fixed-note" }, t("editor.patune.fixed_note",
				{ levels: [...fixed].sort((x, y) => x - y).map((l) => String(l + 1)).join(", ") })) : null,
			singleRow == null ? unusedNote : null,
			unordered.length ? null : h("p", { class: "small muted" }, t("editor.patune.caption", { band: b.name })),
			h("div", { class: "patune-scroll" }, grid),
			singleRow != null ? unusedNote : null,
			errBox,
			singleRow == null ? scaleTools : null,
			h("div", { class: "patune-tools patune-file" },
				h("span", { class: "patune-tools-head" }, t("editor.patune.file")),
				button(t("editor.patune.save"), () => saveToFile(), { quiet: true }),
				button(t("editor.patune.load"), () => picker.click(), { quiet: true }), picker),
			levels,
		].filter(Boolean));
		const review = button(t("editor.patune.review", { n: 0 }), () => confirmStore(changes(current.map((x) => x.own), edit)), { primary: true });
		const anyOwn = points.length > 0 || current.some((x) => x.own.some((r) => r.some((v) => v != null)));
		acts.replaceChildren(
			button(t("editor.patune.guide_title"), guideView, { quiet: true }),
			button(t("editor.patune.all_factory"), () => confirmClear(), { quiet: true, disabled: !anyOwn }),
			h("span", { class: "patune-gap" }),
			button(t("editor.close"), () => dlg.close()), review);

		function update() {
			const bad = checkBand(b, d.factory, own, unordered);
			const lines = [];
			for (const c of cells) {
				const w = bad.get(`${c.r},${c.i}`);
				c.td.className = `patune-cell${own[c.r][c.i] != null ? " patune-mine" : ""}${w ? " patune-bad" : ""}${c.used ? "" : " patune-off"}`;
				const ids = [c.desc];
				if (w) {
					const id = `${c.input.id}-why`;
					ids.push(id);
					c.input.setAttribute("aria-invalid", "true");
					lines.push({ r: c.r, i: c.i, li: h("li", { id }, why(b, c.r, c.i, w)) });
				} else c.input.removeAttribute?.("aria-invalid");
				c.input.setAttribute("aria-describedby", ids.join(" "));
			}
			lines.sort((x, y) => x.i - y.i || x.r - y.r);	// by frequency, as the radio is used
			const pending = pendingBands();
			errList.replaceChildren(...lines.map((x) => x.li));
			// with changes on this band the problems block Review; without, they are the radio's values as it uses them
			errHead.textContent = !lines.length ? "" : t(pending.has(band) ? "editor.patune.bad_head" : "editor.patune.bad_head_now", { band: b.name });
			errBox.className = `notice ${pending.has(band) ? "bad" : "warn"} patune-errors`;
			// a problem on another band with changes blocks Review too: say where
			const others = info.bands.filter((x, bi) => bi !== band && pending.has(bi) && blocked(bi));
			errOther.textContent = others.length ? t("editor.patune.bad_other", { bands: others.map((x) => x.name).join(", ") }) : "";
			errOther.hidden = !others.length;
			errBox.hidden = !lines.length && !others.length;
			const n = changes(current.map((x) => x.own), edit).length;
			review.textContent = t("editor.patune.review", { n });
			review.disabled = !n || [...pending].some(blocked);
		}
		update();
		return cells.map((c) => c.input);
	}

	// The bands with changes, and whether one has a cell the radio would refuse: only those block Review (a band left as
	// it is stores nothing, whatever its factory values)
	function pendingBands() {
		return new Set(changes(current.map((x) => x.own), edit).map((c) => c.band));
	}
	function blocked(bi) {
		return checkBand(info.bands[bi], current[bi].factory, edit[bi], unordered).size > 0;
	}

	// One refused cell in words: where, what is wrong, and what would pass there
	function why(b, r, i, w) {
		const cellName = t("editor.patune.cell", { row: info.rows[r], mhz: mhz(b.hz[i]) });
		const value = !Number.isInteger(w.v) ? t("editor.patune.v_entry") :
			t(w.factory ? "editor.patune.v_factory" : "editor.patune.v_own", { n: w.v });
		const say = {
			unused: () => t("editor.patune.why_unused", { cell: cellName, value }),
			range: () => t("editor.patune.why_range", { cell: cellName, value, min: b.min, max: b.max }),
			none: () => t("editor.patune.why_none", { cell: cellName, band: b.name }),
			first: () => t("editor.patune.why_first", { cell: cellName, value, n: rowMin(b, 0), row: info.rows[r] }),
			order: () => t("editor.patune.why_order", { cell: cellName, value, prev: w.prev, row: info.rows[info.rows.findLastIndex((_, x) => x < r && rowUsed(b, x) && !unordered.includes(x))] }),
		}[w.why]();
		if (w.why === "none") return say;
		if (w.why === "unused") return `${say} ${t("editor.patune.fix_clear")}`;
		const fix = w.lo > w.hi ? t("editor.patune.fix_none") :
			w.lo === w.hi ? t("editor.patune.fix_one", { n: w.lo }) : t("editor.patune.fix_range", { lo: w.lo, hi: w.hi });
		return `${say} ${fix}`;
	}

	// ---- File: save what the radio has now; a loaded file only fills the boxes
	function saveToFile() {
		const now = new Date();
		const name = fileName(radio, now);
		const text = JSON.stringify(toFile({ info, data: current, radio, now }), null, 2) + "\n";
		download(name, new TextEncoder().encode(text), "application/json");
		const pending = changes(current.map((x) => x.own), edit).length;
		say(t(pending ? "editor.patune.saved_pending" : "editor.patune.saved", { name }), "ok");
	}

	function loadText(text) {
		const got = fromFile(text, { info, data: current, board: radio.board });
		if (got.error) return say(t(`editor.patune.${got.error}`, got.params || {}), "bad");
		if (got.differ.length) return confirmFactoryDiffer(got);
		fill(got.own);
	}

	function fill(own) {
		edit = own.map((b) => b.map((r) => [...r]));
		// show the band that needs a look: the first with a problem, else the first the file changed
		const pending = pendingBands();
		const bad = edit.findIndex((_, bi) => pending.has(bi) && blocked(bi));
		const changed = changes(current.map((x) => x.own), edit)[0]?.band ?? -1;
		if (bad >= 0) selectBand(bad);
		else if (changed >= 0) selectBand(changed);
		table();
		const n = changes(current.map((x) => x.own), edit).length;
		say(t(n ? "editor.patune.loaded" : "editor.patune.loaded_same", { n }), "ok");
	}

	// The file's factory values are not this radio's: say how many differ and ask again, Cancel first
	function confirmFactoryDiffer(got) {
		say("");
		heading.textContent = t("editor.patune.differ_title");
		body.replaceChildren(
			h("div", { class: "notice bad patune-warn" },
				h("p", { class: "patune-warn-head" }, t("editor.patune.differ_head")),
				h("ul", {}, ...got.differ.map((d) => h("li", {}, t("editor.patune.differ_band", { band: info.bands[d.band].name, n: d.n }))))),
			h("p", {}, t("editor.patune.differ_text")));
		const cancel = button(t("editor.cancel"), () => table());
		acts.replaceChildren(cancel, button(t("editor.patune.differ_load"), () => fill(got.own), { danger: true }));
		cancel.focus?.();
	}

	// ---- 3. Every change listed before anything is stored
	function confirmStore(ch, back = table) {
		say("");
		heading.textContent = t("editor.patune.review_title");
		const val = (v, f, r) => (v == null ? t(unordered.includes(r) ? "editor.patune.default_n" : "editor.patune.factory_v", { n: f }) : String(v));
		const items = ch.map((c) => {
			const b = info.bands[c.band], f = current[c.band].factory[c.row][c.point];
			return h("li", {}, t("editor.patune.change", { band: b.name, mhz: mhz(b.hz[c.point]), row: info.rows[c.row],
				from: val(c.from, f, c.row), to: val(c.to, f, c.row) }));
		});
		body.replaceChildren(
			h("p", {}, t("editor.patune.review_intro", { n: ch.length })),
			h("ul", { class: "patune-changes" }, ...items),
			h("p", { class: "notice warn" }, t("editor.patune.review_warn")));
		const go = button(t("editor.patune.store"), () => run(async () => {
			for (const bi of [...new Set(ch.map((c) => c.band))]) await store(bi, edit[bi]);
		}, "editor.patune.stored", back), { primary: true });
		acts.replaceChildren(button(t("editor.patune.back"), back), go);
		go.focus?.();
	}

	// ---- 4. Back to factory, with its own confirmation
	function confirmClear(back = table) {
		say("");
		heading.textContent = t("editor.patune.clear_title");
		body.replaceChildren(h("p", {}, t("editor.patune.clear_text")));
		const go = button(t("editor.patune.all_factory"), () => run(() => clear(), "editor.patune.cleared", back), { primary: true });
		acts.replaceChildren(button(t("editor.patune.back"), back), go);
		go.focus?.();
	}

	// Store or clear, then read every band again: the table shows what the radio has now
	async function run(fn, done, back) {
		if (busy) return;
		busy = true;
		for (const b of acts.children || []) if (b.tagName === "BUTTON") b.disabled = true;
		say(t("editor.patune.working"));
		try {
			await fn();
			current = await reload();
			edit = current.map((d) => d.own.map((r) => [...r]));
			back();
			say(t(done), "ok");
		} catch (e) {
			// the radio stored nothing it refused: what it has is read again, the person's edits stay
			try {
				current = await reload();
			} catch { /* the error below says what went wrong */ }
			back();
			say(error(e), "bad");
		} finally {
			busy = false;
		}
	}

	const first = warnings();
	return openModal(dlg, heading, first);
}
