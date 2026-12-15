// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

import { h, button } from "../flasher/dom.js";

const LEVELS = ["-L", "L", "M", "H", "H+"];
const ORDER = [1, 3, 2, 0, 4];
const MHz = (hz) => (hz / 1e6).toFixed(5).replace(/0{1,2}$/, "");
const clamp = (n, lo, hi) => Math.min(hi, Math.max(lo, n));

export function calibrationHz(text, { low, high }) {
	const value = text.trim().replace(",", ".");
	if (!/^\d{3}(?:\.\d{1,5})?$/.test(value)) return null;
	const hz = Math.round(Number(value) * 1e6);
	return hz >= low && hz <= high ? hz : null;
}

export function midpointWatts(low, high) {
	return (low + high) / 2;
}

// Use measurements to narrow the next trial. A plateau never yields a watts-per-step estimate.
export function suggestDrive(samples, target, min, max) {
	const below = samples.filter((r) => r.watts < target);
	const above = samples.filter((r) => r.watts > target);
	const lo = Math.max(min, ...below.map((r) => r.step + 1));
	const hi = Math.min(max, ...above.map((r) => r.step - 1));
	if (lo > hi || samples.some((r) => r.watts === target)) return null;
	return Math.floor((lo + hi) / 2);
}

export function showCalibration({ dialog, body, acts, heading, points, initial, guide, t, say, advanced, reload, benchMax = 0 }) {
	const tr = (key, params) => t(`editor.patune.guide_${key}`, params);
	let point = initial;
	let hz = 0;
	let settings;
	let index = 0;
	let results = Array(LEVELS.length).fill(null);
	let samples = [];
	let busy = false;
	let ended = false;
	let armed = false;
	let dmrChecked = false;

	function cleanup() {
		if (ended) return;
		ended = true;
		body.classList.remove("patune-guide");
		dialog.removeEventListener("close", cleanup);
		dialog.removeEventListener("cancel", preventBusyClose);
		if (armed) guide.test(point, hz, 0).catch(() => {}); // Each trial also expires on the radio.
	}

	function preventBusyClose(event) {
		if (busy) event.preventDefault();
	}

	dialog.addEventListener("close", cleanup);
	dialog.addEventListener("cancel", preventBusyClose);
	const backButton = () => button(tr("back"), () => run(async () => {
		if (armed) {
			await guide.test(point, hz, 0);
			armed = false;
		}
		const active = await guide.read(point, 0);
		if (!ended) return choose(active.saved ? active.hz : hz, active.saved);
	}));

	async function run(fn, onError = () => tr("link_error")) {
		if (busy || ended) return;
		busy = true;
		body.inert = true;
		acts.inert = true;
		say(tr("working"));
		let focus;
		try {
			focus = await fn();
		} catch (e) {
			if (!ended) say(onError(e), "bad");
		} finally {
			busy = false;
			body.inert = false;
			acts.inert = false;
			focus?.focus();
		}
	}

	function choose(frequency, saved = false) {
		const slot = points[point];
		heading.textContent = tr("title");
		const select = h("select", { id: "guide-slot", onchange: () => {
			point = Number(select.value);
			openPoint();
		} }, ...points.map((p, i) => h("option", { value: i, selected: i === point }, tr("slot", {
			band: p.hz < 280e6 ? "VHF" : "UHF", mhz: MHz(p.hz),
		}))));
		const field = h("input", { id: "guide-frequency", type: "text", inputmode: "decimal",
			value: MHz(frequency), "aria-describedby": "guide-range" });
		body.replaceChildren(...[
			h("p", {}, tr("setup")),
			h("label", { for: "guide-slot" }, tr("range")), select,
			h("label", { for: "guide-frequency" }, tr("frequency")), field,
			h("p", { id: "guide-range", class: "small muted" }, tr("frequency_range", {
				low: MHz(slot.low), high: MHz(slot.high),
			})),
			h("p", {}, tr("setup_radio")),
			saved ? h("p", { class: "small muted" }, tr("current", { mhz: MHz(frequency) })) : null,
		].filter(Boolean));
		const startWith = (show) => run(async () => {
			const requested = calibrationHz(field.value, slot);
			if (requested === null) { say(tr("bad_frequency"), "bad"); return; }
			const live = await guide.read(point, requested);
			if (ended) return;
			if (live.max < 1) { say(tr("missing_factory"), "bad"); return; }
			hz = live.hz;
			settings = live;
			samples = [];
			results = Array(LEVELS.length).fill(null);
			index = 0;
			dmrChecked = false;
			return show();
		});
		const start = button(tr("start"), () => startWith(measure), { primary: true });
		const remove = button(tr("remove"), () => confirmRemove(frequency));
		const advancedButton = button(t("editor.patune.advanced"), () => {
			cleanup();
			advanced(point);
		}, { quiet: true });
		acts.replaceChildren(advancedButton, ...(benchMax ? [button(tr("bench_title"), () => startWith(bench), { quiet: true })] : []),
			h("span", { class: "patune-gap" }),
			button(t("editor.close"), () => dialog.close()), ...(saved ? [remove, start] : [start]));
		say("");
		return select;
	}

	function confirmRemove(frequency) {
		heading.textContent = tr("remove");
		body.replaceChildren(h("p", {}, tr("remove_confirm", { mhz: MHz(frequency) })));
		const cancel = button(t("editor.cancel"), () => choose(frequency, true));
		const remove = button(tr("remove"), () => run(async () => {
			await guide.store(point, 0, Array(LEVELS.length).fill(0));
			return finish(tr("removed"), points[point].hz, false);
		}, () => tr("save_error")), { danger: true });
		acts.replaceChildren(cancel, remove);
		cancel.focus();
		say("");
	}

	function openPoint() {
		const select = choose(points[point].hz);
		select.focus();
		run(async () => {
			const active = await guide.read(point, 0);
			if (!ended) return choose(active.hz, active.saved);
		});
	}

	function bench() {
		heading.textContent = tr("bench_title");
		const drive = h("input", { id: "guide-bench-drive", type: "number", min: 0, max: benchMax, step: 1, value: settings.max });
		const check = button(tr("bench_check"), () => run(async () => {
			if (!(await guide.read(point, hz)).tested) { say(tr("missed_trial"), "bad"); return; }
			armed = false;
			check.disabled = true;
			say(tr("bench_used"), "ok");
			return drive;
		}), { disabled: true });
		const arm = button(tr("arm"), () => run(async () => {
			const n = Number(drive.value);
			if (drive.value === "" || !Number.isInteger(n) || n < 0 || n > benchMax) {
				say(tr("bad_step", { min: 0, max: benchMax }), "bad");
				return drive;
			}
			check.disabled = true;
			if (n !== 0) armed = true;
			await guide.test(point, hz, n);
			if (ended) return;
			armed = n !== 0;
			check.disabled = !armed;
			say(tr(armed ? "armed" : "bench_cleared"));
			return armed ? check : drive;
		}, (e) => e?.status === 7 ? tr("match_fm", { mhz: MHz(hz) }) : tr("link_error")), { primary: true });
		body.replaceChildren(
			h("p", {}, tr("bench_setup", { mhz: MHz(hz), max: settings.max })),
			h("label", { for: "guide-bench-drive" }, tr("drive")), drive, arm,
			h("p", { class: "small" }, tr("one_transmission")),
			h("ol", { class: "patune-guide-steps" },
				h("li", {}, tr("test_press")),
				h("li", {}, tr("test_measure")),
				h("li", {}, tr("bench_record"))),
			check);
		acts.replaceChildren(backButton());
		say("");
		return drive;
	}

	function measure(step = null, reading = null) {
		const level = ORDER[index];
		const min = level === 4 ? results[3].step : level === 2 || level === 3 ? results[1].step : 1;
		const max = level === 0 ? results[1].step : level === 2 ? results[3].step : settings.max;
		const target = level === 0 ? 0.5 : level === 1 ? 1 :
			level === 2 ? midpointWatts(results[1].watts, results[3].watts) : level === 3 ? 5 : null;
		const first = level >= 3 ? max : level === 0 ? Math.round(max * 0.75) : settings.steps[level];
		const candidate = clamp(step ?? first, min, max);
		heading.textContent = tr("heading", { level: LEVELS[level], mhz: MHz(hz) });
		const drive = h("input", { id: "guide-drive", type: "number", min, max, step: 1, value: candidate });
		const watts = h("input", { id: "guide-watts", type: "number", inputmode: "decimal", min: 0, step: "any", disabled: true });
		const record = button(tr("read"), () => run(async () => {
			const n = Number(watts.value);
			if (watts.value.trim() === "" || !Number.isFinite(n) || n < 0) { say(tr("bad_watts"), "bad"); return; }
			const live = await guide.read(point, hz);
			if (ended) return;
			if (!live.tested) { say(tr("missed_trial"), "bad"); return; }
			armed = false;
			const measured = { step: Number(drive.value), watts: n };
			samples = samples.filter((r) => r.step !== measured.step);
			samples.push(measured);
			return measure(measured.step, measured);
		}), { disabled: true });
		const arm = button(tr("arm"), () => run(async () => {
			const n = Number(drive.value);
			if (!Number.isInteger(n) || n < min || n > max) { say(tr("bad_step", { min, max }), "bad"); return; }
			armed = true;
			await guide.test(point, hz, n);
			if (ended) return;
			drive.disabled = true;
			watts.disabled = false;
			watts.value = "";
			record.disabled = false;
			arm.classList.remove("btn-primary");
			record.classList.add("btn-primary");
			use.disabled = true;
			if (feedback) feedback.hidden = true;
			say(tr("armed"));
			return watts;
		}, (e) => e?.status === 7 ? tr("match_fm", { mhz: MHz(hz) }) : tr("link_error")), { primary: true });
		const use = button(tr("use"), () => {
			results[level] = reading;
			if (level === 0 && results[3].step === settings.max) {
				results[4] = results[3];
				review().focus();
				return;
			}
			index += 1;
			samples = [];
			(index === ORDER.length ? review() : measure()).focus();
		}, { disabled: !reading?.watts });
		const suggested = reading && target != null ? suggestDrive(samples, target, min, max) : null;
		// A fresh arm invalidates any previous reading shown on the page for this level.
		const feedback = reading ? h("p", {}, tr("reading", reading),
			suggested == null ? null : [" ", button(tr("try", { step: suggested }), () => measure(suggested), { quiet: true })]) : null;
		body.replaceChildren(...[
			h("p", {}, target === null ? tr("max_help", { max }) : tr("target", { watts: Math.round(target * 100) / 100 })),
			level === 0 ? h("p", { class: "small muted" }, tr("low_help")) : null,
			h("label", { for: "guide-drive" }, tr("drive")), drive, arm,
			h("p", { class: "small" }, tr("one_transmission")),
			h("ol", { class: "patune-guide-steps" },
				h("li", {}, tr("test_press")),
				h("li", {}, tr("test_measure")),
				h("li", {}, tr("test_enter"))),
			h("label", { for: "guide-watts" }, tr("watts")), watts, record, feedback,
		].filter(Boolean));
		acts.replaceChildren(backButton(), use);
		say("");
		return reading?.watts ? use : drive;
	}

	function review() {
		heading.textContent = tr("review", { mhz: MHz(hz) });
		const verify = button(tr("dmr_check"), () => run(async () => {
			if (!(await guide.read(point, hz)).tested) { say(tr("missed_trial"), "bad"); return; }
			armed = false;
			dmrChecked = true;
			return review();
		}), { disabled: true });
		const dmr = button(tr("dmr_arm"), () => run(async () => {
			armed = true;
			await guide.test(point, hz, results[0].step, true);
			if (ended) return;
			verify.disabled = false;
			say(tr("dmr_armed"));
		}, (e) => e?.status === 7 ? tr("match_dmr", { mhz: MHz(hz) }) : tr("link_error")));
		const save = button(tr("save"), () => run(async () => {
			await guide.store(point, hz, results.map((r) => r.step));
			armed = false;
			return finish(tr("saved", { mhz: MHz(hz) }), hz, true);
		}, (e) => e?.status === 2 ? tr("order") : tr("save_error")), { primary: true });
		const summary = h("dl", { class: "patune-guide-readings" }, ...results.flatMap((r, i) => [
			h("dt", {}, LEVELS[i]), h("dd", {}, tr("reading", r)),
		]));
		body.replaceChildren(summary, h("p", {}, tr("range_help")),
			h("p", {}, tr(dmrChecked ? "dmr_done" : "dmr_help")), dmr, verify);
		acts.replaceChildren(backButton(), save);
		say("");
		return save;
	}

	async function finish(message, frequency, saved) {
		let stale = false;
		try {
			await reload();
		} catch {
			stale = true;
		}
		if (ended) return;
		const select = choose(frequency, saved);
		say(stale ? `${message} ${tr("link_error")}` : message, stale ? "warn" : "ok");
		return select;
	}

	body.classList.add("patune-guide");
	openPoint();
}
