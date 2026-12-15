// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

import { h, button } from "../flasher/dom.js";
import { suggestDrive } from "./pa_calibration.js";

const measured = 3;
const refused = 4;
const mhz = (hz) => (hz / 1e6).toFixed(6).replace(/0+$/, "").replace(/\.$/, ".0");

export function wattReading(text) {
	const value = text.trim().replace(",", ".");
	return /^\d+(?:\.\d+)?$|^\.\d+$/.test(value) && Number.isFinite(Number(value)) ? Number(value) : null;
}

export function nextDrive(samples, target, min, max) {
	const last = samples.at(-1);
	if (!last || target == null && last.watts !== 0) return null;
	const goal = target || Number.MIN_VALUE;
	const next = suggestDrive(samples, goal, min, max);
	if (next == null) return null;
	const stride = Math.max(1, Math.round((max - min) / 12));
	return Math.max(last.step - stride, Math.min(last.step + stride, next));
}

export function showLevelWizard({ dialog, heading, body, acts, liveRegion, radio, t, say, advanced }) {
	const tr = (key, params) => t(`editor.patune.level_${key}`, params);
	let live;
	let flow = [];
	let index = 0;
	let results = new Map();
	let samples = [];
	let active;
	let timer;
	let busy = false;
	let closed = false;
	let token = 0;
	let target = "";
	let undo;

	const later = () => token = (token % 255) + 1;
	const note = (text) => h("p", { class: "small muted" }, text);
	const back = (fn) => button(t("editor.cancel"), fn);
	const frequency = () => mhz(live.hz);

	async function run(work) {
		if (busy || closed) return;
		busy = true;
		body.inert = true;
		acts.inert = true;
		let focus;
		try {
			focus = await work();
		} catch (error) {
			if (!closed) say(tr(error?.status === 2 ? "bad_values" : "link_error"), "bad");
		} finally {
			busy = false;
			body.inert = false;
			acts.inert = false;
			if (!closed) focus?.focus();
		}
	}

	async function stop() {
		clearTimeout(timer);
		const trial = active;
		if (!trial) return;
		trial.stopping = true;
		await radio.trial(trial.hz, trial.level, 0, trial.token, false);
		if (active === trial) active = undefined;
	}

	function sameProfile(a, b) {
		const keys = ["id", "alias", "name", "base", "min", "max", "saved"];
		return b.ready && a.hz === b.hz && a.levels.length === b.levels.length &&
			a.levels.every((level, i) => keys.every((key) => level[key] === b.levels[i][key]));
	}

	function leave() {
		closed = true;
		body.classList.remove("patune-guide", "pa-level-wizard");
		if (liveRegion) dialog.insertBefore(liveRegion, acts);
		stop()?.catch(() => {});
		dialog.removeEventListener("close", leave);
		dialog.removeEventListener("cancel", cancelWindow);
		dialog.removeEventListener("keydown", preventRepeat, true);
	}

	function preventRepeat(event) {
		// A held key must not activate a second action after the first one moved focus.
		if (event.repeat && (event.key === "Enter" || event.key === " ")) {
			event.preventDefault();
		}
	}

	function cancelWindow(event) {
		if (busy) event.preventDefault();
	}

	function setup() {
		heading.textContent = tr("title");
		const available = live.levels.filter((level) => level.base > 0 && (level.alias ?? level.id) === level.id);
		const choices = available.map((level) => (
			available.some((other) => other.id !== level.id && other.name === level.name)
				? { ...level, name: tr("duplicate", { name: level.name, level: level.id + 1 }) }
				: level));
		const scope = h("select", { id: "pa-level-scope" },
			...choices.map((level) => h("option", { value: level.id }, level.name)),
			h("option", { value: "all" }, tr("all")));
		const refresh = button(tr("read_radio"), () => run(readSetup), { quiet: true });
		const start = button(tr("start"), () => {
			flow = scope.value === "all" ? choices : choices.filter((level) => level.id === Number(scope.value));
			index = 0;
			target = "";
			results = new Map();
			samples = [];
			frame().focus();
		}, { primary: true, disabled: !live.ready || choices.length === 0 });
		const revert = undo && sameProfile(undo.saved, live) ? button(tr("undo"), () => {
			results = new Map(live.levels.filter((level, i) => level.saved !== undo.before[i])
				.map((level) => [level.id, { step: undo.before[level.id], undo: true }]));
			review().focus();
		}, { quiet: true }) : null;
		const clear = button(tr("restore"), () => {
			if (scope.value !== "all" && !choices.find((l) => l.id === Number(scope.value))?.saved) {
				say(tr("nothing_to_restore"), "warn");
				return;
			}
			results = new Map(choices.filter((l) => l.saved && (scope.value === "all" || l.id === Number(scope.value)))
				.map((l) => [l.id, { step: 0 }]));
			review().focus();
		}, { quiet: true, disabled: !live.ready || !choices.some((level) => level.saved) });
		body.replaceChildren(
			h("p", {}, tr("setup")),
			...(liveRegion ? [liveRegion] : []),
			h("div", { class: "pa-level-setup" },
				h("div", {}, h("span", { class: "small muted" }, tr("radio_frequency")),
					h("p", { class: "pa-level-frequency" }, live.hz ? tr("mhz", { mhz: frequency() }) : tr("unknown"))),
				h("div", {}, h("label", { for: scope.id }, tr("scope")), scope)),
			note(tr(live.ready ? (choices.length ? "exact" : "missing") : "simplex")));
		acts.replaceChildren(...[
			advanced ? button(t("editor.patune.advanced"), () => { leave(); advanced(); }, { quiet: true }) : null,
			refresh, revert, clear, h("span", { class: "patune-gap" }), back(() => dialog.close()), start,
		].filter(Boolean));
		return live.ready && choices.length ? scope : refresh;
	}

	async function readSetup() {
		say(tr("reading_radio"));
		live = await radio.read();
		token = live.token || 0;
		say("");
		return closed ? null : setup();
	}

	function frame(candidate, reading, armSuggested = false) {
		say("");
		const level = flow[index];
		const step = candidate ?? level.current;
		heading.textContent = tr("measure", { level: level.name, mhz: frequency() });
		const drive = h("input", { id: "pa-level-drive", type: "number", step: 1, min: level.min, max: level.max, value: step });
		const driveSummary = h("p");
		let confirmedStep;
		function updateDrive(value) {
			driveSummary.textContent = tr("current", { current: level.current, step: value });
		}
		updateDrive(step);
		drive.addEventListener("input", () => updateDrive(drive.value || "—"));
		const goal = h("input", { id: "pa-level-goal", type: "text", inputmode: "decimal", value: target,
			oninput: () => { target = goal.value; } });
		const watts = h("input", { id: "pa-level-watts", type: "text", inputmode: "decimal", disabled: true });
		const record = button(tr("record"), () => {
			const value = wattReading(watts.value);
			if (value === null) {
				say(tr("bad_watts"), "bad");
				watts.focus();
				return;
			}
			if (confirmedStep === undefined) return;
			const reading = { step: confirmedStep, watts: value };
			samples = samples.filter((sample) => sample.step !== reading.step);
			samples.push(reading);
			frame(reading.step, reading).focus();
		}, { disabled: true, primary: true });
		const arm = button(tr("arm_manual"), () => run(() => startTrial(false)), { primary: !reading });
		const loadCheck = h("input", { id: "pa-level-load", type: "checkbox" });
		const pulse = button(tr("transmit_now"), () => {
			if (loadCheck.checked && !active) run(() => startTrial(true));
		}, { danger: true, disabled: true });
		loadCheck.addEventListener("change", () => { pulse.disabled = !loadCheck.checked || Boolean(active); });
		const stopTest = button(tr("stop_test"), () => run(async () => {
			await stop();
			return frame(Number(drive.value), reading);
		}));
		stopTest.hidden = true;
		const cancel = back(() => run(async () => {
			await stop();
			return setup();
		}));
		const use = button(tr(index + 1 === flow.length ? "review" : "next"), () => {
			results.set(level.id, reading);
			index++;
			target = "";
			samples = [];
			(index === flow.length ? review() : frame()).focus();
		}, { primary: Boolean(reading?.watts) && !armSuggested, disabled: !reading?.watts || armSuggested });
		const suggestion = h("div");
		function updateSuggestion() {
			const proposed = nextDrive(samples, wattReading(target), level.min, level.max);
			suggestion.replaceChildren(...(proposed == null ? [] : [
				button(tr("try", { step: proposed }), () => frame(proposed, reading, true).focus(), { quiet: true }),
			]));
		}
		updateSuggestion();
		goal.addEventListener("input", updateSuggestion);
		const feedback = reading && h("div", { class: "pa-level-feedback" },
			h("strong", {}, tr("result", reading)),
			reading.watts === 0 ? note(tr("zero")) : null, suggestion);

		async function startTrial(timed) {
			const step = Number(drive.value);
			if (!drive.value || !Number.isInteger(step) || step < level.min || step > level.max) {
				say(tr("limit", level), "bad");
				return drive;
			}
			const trial = { hz: live.hz, level: level.id, step, token: later(), until: Date.now() + (timed ? 7000 : 33000) };
			active = trial;
			try {
				await radio.trial(trial.hz, trial.level, step, trial.token, timed);
			} catch (error) {
				await stop()?.catch(() => {});
				throw error;
			}
			updateDrive(trial.step);
			drive.disabled = arm.disabled = pulse.disabled = use.disabled = loadCheck.disabled = true;
			if (feedback) suggestion.hidden = true;
			stopTest.hidden = false;
			trial.measureBefore = Date.now() + (timed ? live.pulseMs : 30000);
			trial.timed = timed;
			const key = timed ? "pulse_running" : "press_ptt";
			say(tr(key, { seconds: Math.ceil((trial.measureBefore - Date.now()) / 1000) }));
			timer = setTimeout(() => check(trial), 200);
			return stopTest;
		}

		async function check(trial) {
			if (active !== trial || trial.stopping || closed) return;
			try {
				const state = await radio.read(trial.token);
				if (active !== trial || trial.stopping || closed) return;
				if (trial.hz !== state.hz || (state.token === trial.token && state.trial === refused) || Date.now() >= trial.until) {
					await stop()?.catch(() => {});
					if (!active) frame(trial.step).focus();
					say(tr("trial_failed"), "bad");
				} else if (state.token === trial.token && state.trial === measured) {
					active = undefined;
					confirmedStep = trial.step;
					stopTest.hidden = true;
					watts.disabled = record.disabled = false;
					watts.focus();
					say(tr("enter_watts"));
				} else {
					const seconds = Math.max(0, Math.ceil((trial.measureBefore - Date.now()) / 1000));
					const key = trial.timed ? "pulse_running" : "press_ptt";
					if (seconds !== trial.seconds) say(tr(key, { seconds }));
					trial.seconds = seconds;
					timer = setTimeout(() => check(trial), 250);
				}
			} catch {
				if (active !== trial || trial.stopping || closed) return;
				await stop().catch(() => {});
				if (!active) frame(trial.step).focus();
				say(tr("link_error"), "bad");
			}
		}

		const controls = h("details", { class: "pa-level-options", open: step !== level.current && !reading },
			h("summary", {}, tr("trial_settings")),
			h("div", { class: "pa-level-setup" },
				h("div", {}, h("label", { for: drive.id }, tr("drive")), drive, note(tr("limit", level))),
				h("div", {}, h("label", { for: goal.id }, tr("target")), goal)));
		body.replaceChildren(
			...(flow.length > 1 ? [note(tr("progress", { step: index + 1, count: flow.length }))] : []),
			driveSummary,
			controls,
			h("div", { class: "pa-level-actions" }, arm, stopTest),
			...(liveRegion ? [liveRegion] : []),
			...(live.pulseMs ? [h("details", { class: "pa-level-options" },
				h("summary", {}, tr("timed")),
				note(tr("confirm_pulse", { seconds: live.pulseMs / 1000 })),
				h("label", { for: loadCheck.id, class: "patune-ack pa-level-load" }, loadCheck, tr("load_check")),
				pulse)] : []),
			h("div", { class: "pa-level-entry" },
				h("div", {}, h("label", { for: watts.id }, tr("watts")), watts), record),
			...(feedback ? [feedback] : []));
		acts.replaceChildren(cancel, use);
		if (armSuggested) run(() => startTrial(false));
		return reading?.watts ? use : arm;
	}

	function review() {
		say("");
		heading.textContent = tr("review_title");
		const rows = [...results].map(([id, reading]) => {
			const level = live.levels[id];
			const name = live.levels.some((other) => other.id !== id && other.base > 0 && other.name === level.name)
				? tr("duplicate", { name: level.name, level: id + 1 }) : level.name;
			return h("div", {}, h("dt", {}, name), h("dd", {}, reading.step ? tr(reading.undo ? "undo_value" : "change", {
				current: level.current, step: reading.step, watts: reading.watts,
			}) : tr("restore_level")));
		});
		const save = button(tr("save"), () => run(async () => {
			const fresh = await radio.read();
			if (!sameProfile(live, fresh)) {
				live = fresh;
				const focus = setup();
				say(tr("profile_changed"), "bad");
				return focus;
			}
			const before = live.levels.map((level) => level.saved);
			const values = live.levels.map((level) => results.get(level.id)?.step ?? level.saved);
			await radio.store(live.hz, values, before);
			const updated = await radio.read();
			if (updated.hz !== live.hz || updated.levels.length !== values.length ||
			    updated.levels.some((level) => level.saved !== values[level.id])) {
				say(tr("readback_failed"), "bad");
				return save;
			}
			undo = values.some((value, i) => value !== before[i]) ? { saved: updated, before } : undefined;
			live = updated;
			const focus = setup();
			say(tr("saved", { mhz: frequency() }), "ok");
			return focus;
		}), { primary: true });
		body.replaceChildren(h("p", {}, tr("scope_review", { mhz: frequency() })),
			h("dl", { class: "pa-level-review" }, ...rows),
			...(liveRegion ? [liveRegion] : []));
		acts.replaceChildren(back(() => setup().focus()), save);
		return heading;
	}

	body.classList.add("patune-guide", "pa-level-wizard");
	dialog.addEventListener("close", leave);
	dialog.addEventListener("cancel", cancelWindow);
	dialog.addEventListener("keydown", preventRepeat, true);
	heading.setAttribute("tabindex", "-1");
	heading.textContent = tr("title");
	body.replaceChildren(h("p", {}, tr("reading_radio")));
	acts.replaceChildren(back(() => dialog.close()));
	run(readSetup);
}
