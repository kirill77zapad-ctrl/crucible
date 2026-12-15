// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

import { h, button } from "../flasher/dom.js";
import { suggestDrive } from "./pa_calibration.js";

const measured = 3;
const refused = 4;
const mhz = (hz) => (hz / 1e6).toFixed(6).replace(/(\.\d{3})0+$/, "$1");
const presets = [146000000, 436000000, 446000000];
const sameSlot = (a, b) => Boolean(a && b && a.id === b.id && a.hz === b.hz &&
	a.drives.every((drive, i) => drive === b.drives[i]));

export function calibrationFrequency(text) {
	const value = text.trim().replace(",", ".");
	if (!/^\d{1,4}(?:\.\d{1,6})?$/.test(value)) return 0;
	const hz = Math.round(Number(value) * 1e6);
	return hz > 0 && hz <= 0xffffffff ? hz : 0;
}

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
	let slots;
	let selected;
	let wanted;
	let undoSlot;
	let editing = false;
	let operation;

	const later = () => token = (token % 255) + 1;
	const note = (text) => h("p", { class: "small muted" }, text);
	const back = (fn) => button(t("editor.cancel"), fn);
	const frequency = () => mhz(live.hz);
	const formatted = (hz) => tr("mhz", { mhz: mhz(hz) });
	const slotName = (slot) => tr("slot_name", { n: slot.id + 1 });
	const close = () => dialog.close();
	const display = (title, content, actions) => {
		heading.textContent = tr(title);
		body.replaceChildren(...content, ...(liveRegion ? [liveRegion] : []));
		acts.replaceChildren(...actions);
		return heading;
	};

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
		operation = undefined;
		undoSlot = undefined;
		selected = undefined;
		const choice = h("fieldset", { class: "pa-level-slots" }, h("legend", {}, tr("choose_slot")));
		const savedList = h("dl", { class: "pa-level-review" });
		const savedInfo = h("details", { class: "pa-level-options", hidden: true },
			h("summary", {}, tr("saved_adjustments")), savedList);
		const next = button(tr("choose_frequency"), () => {
			wanted = selected?.hz || [live.hz, ...presets].find((hz) => hz &&
				!slots?.some((slot) => slot.hz === hz)) || live.hz;
			selectFrequency().focus();
		}, { primary: true, disabled: Boolean(slots) });
		if (slots) {
			for (const slot of slots) {
				const input = h("input", { type: "radio", name: "pa-slot", value: slot.id,
					onchange: () => {
						selected = slot;
						next.disabled = false;
						savedInfo.hidden = !slot.hz;
						savedList.replaceChildren(...slot.drives.flatMap((drive, i) => {
							if (!drive) return [];
							const name = live.levels[i]?.name;
							const unique = name && live.levels.filter((level) => level.name === name).length === 1;
							const label = slot.hz === live.hz && unique ? name : tr("level_number", { level: i + 1 });
							return [h("div", {}, h("dt", {}, label), h("dd", {}, tr("saved_drive", { step: drive })))];
						}));
					} });
				choice.append(h("label", { class: "pa-level-slot" }, input,
					h("span", {}, slotName(slot)), h("strong", {}, slot.hz ? formatted(slot.hz) : tr("empty_slot"))));
			}
		}
		const controls = [
			advanced ? button(t("editor.patune.advanced"), () => { leave(); advanced(); }, { quiet: true }) : null,
			button(tr("read_again"), () => run(readSetup), { quiet: true }),
			undo?.slot && sameSlot(undo.saved, slots?.[undo.slot.id]) ? button(tr("undo"), () => {
				selected = undo.saved;
				undoSlot = undo.slot;
				wanted = undoSlot.hz || selected.hz;
				selectFrequency().focus();
			}, { quiet: true }) : null,
			back(close), next,
		].filter(Boolean);
		return display("title", [
			h("p", {}, tr("welcome")),
			h("p", { class: "pa-level-frequency" }, tr("radio_now", { frequency: live.hz ? formatted(live.hz) : tr("unknown") })),
			...(slots ? [choice, savedInfo] : [note(tr("tuned_only"))]),
		], controls);
	}

	function selectFrequency() {
		say("");
		const options = [...new Set([wanted || live.hz || 146000000, ...presets])];
		const pick = h("select", { id: "pa-level-frequency" },
			...options.map((hz) => h("option", { value: hz }, formatted(hz))),
			h("option", { value: "custom" }, tr("custom_frequency")));
		pick.value = String(options[0]);
		const custom = h("input", { id: "pa-level-custom", type: "text", inputmode: "decimal" });
		const field = h("div", { hidden: true }, h("label", { for: custom.id }, tr("custom_label")), custom);
		const chosenHz = () => pick.value === "custom" ? calibrationFrequency(custom.value) : Number(pick.value);
		const occupied = (hz) => slots?.some((slot) => slot.id !== selected.id && slot.hz === hz && hz !== 0);
		function showChoice() {
			field.hidden = pick.value !== "custom";
			verify.disabled = Boolean(occupied(chosenHz()));
			status.textContent = tr(verify.disabled ? "frequency_taken" : "tune_radio");
			say("");
		}
		pick.addEventListener("change", showChoice);
		custom.addEventListener("input", showChoice);
		if (undoSlot) pick.disabled = true;
		const status = note(tr("tune_radio"));
		const verify = button(tr("verify_frequency"), () => run(async () => {
			const hz = chosenHz();
			if (!hz) {
				say(tr("invalid_frequency"), "bad");
				return custom;
			}
			const fresh = await radio.read();
			if (closed) return;
			status.textContent = tr("radio_now", { frequency: fresh.hz ? formatted(fresh.hz) : tr("unknown") });
			if (fresh.hz !== hz || !fresh.ready) {
				say(tr("frequency_mismatch", { frequency: formatted(hz) }), "bad");
				return verify;
			}
			if (selected) {
				const profiles = await radio.readSlots();
				if (!sameSlot(selected, profiles[selected.id])) {
					slots = profiles;
					live = fresh;
					const focus = setup();
					say(tr("slot_changed"), "bad");
					return focus;
				}
				if (profiles.some((slot) => slot.id !== selected.id && slot.hz === hz)) {
					say(tr("frequency_taken"), "bad");
					return pick;
				}
			}
			live = fresh;
			token = live.token || 0;
			wanted = hz;
			if (undoSlot) {
				operation = undoSlot;
				results = new Map();
				return review();
			}
			return chooseLevels();
		}), { primary: true });
		showChoice();
		return display("frequency_title", [
			...(selected ? [note(slotName(selected))] : []),
			h("div", { class: "pa-level-setup" }, h("div", {}, h("label", { for: pick.id }, tr("frequency_label")), pick), field),
			status,
			...(radio.simTune ? [button(tr("simulate_tune"), () => {
				const hz = chosenHz();
				if (hz && !occupied(hz)) radio.simTune(hz);
			}, { quiet: true })] : []),
		], [button(t("editor.patune.back"), () => setup().focus()), back(close), verify]);
	}

	function chooseLevels() {
		say("");
		const available = live.levels.filter((level) => level.base > 0 && (level.alias ?? level.id) === level.id);
		const choices = available.map((level) => (
			available.some((other) => other.id !== level.id && other.name === level.name)
				? { ...level, name: tr("duplicate", { name: level.name, level: level.id + 1 }) }
				: level));
		const scope = h("select", { id: "pa-level-scope" },
			...choices.map((level) => h("option", { value: level.id }, level.name)));
		scope.value = String(choices[0]?.id ?? "");
		const one = h("input", { type: "radio", name: "pa-level-count", checked: true });
		const all = h("input", { type: "radio", name: "pa-level-count" });
		const picker = h("div", {}, h("label", { for: scope.id }, tr("scope")), scope);
		const start = button(tr("start"), () => {
			flow = all.checked ? choices : choices.filter((level) => level.id === Number(scope.value));
			index = 0;
			target = "";
			results = new Map();
			samples = [];
			editing = false;
			frame().focus();
		}, { primary: true, disabled: !live.ready || choices.length === 0 });
		const revert = undo && !undo.slot && sameProfile(undo.saved, live) ? button(tr("undo"), () => {
			results = new Map(live.levels.filter((level, i) => level.saved !== undo.before[i])
				.map((level) => [level.id, { step: undo.before[level.id], undo: true }]));
			review().focus();
		}, { quiet: true }) : null;
		const clear = button(tr("restore"), () => {
			if (!all.checked && !choices.find((l) => l.id === Number(scope.value))?.saved) {
				say(tr("nothing_to_restore"), "warn");
				return;
			}
			results = new Map(choices.filter((l) => l.saved && (all.checked || l.id === Number(scope.value)))
				.map((l) => [l.id, { step: 0 }]));
			review().focus();
		}, { quiet: true, disabled: !live.ready || !choices.some((level) => level.saved) });
		function scopeChanged() {
			picker.hidden = all.checked;
			clear.textContent = tr(all.checked ? "restore_all" : "restore");
		}
		one.addEventListener("change", scopeChanged);
		all.addEventListener("change", scopeChanged);
		return display("levels_title", [
			h("p", { class: "pa-level-frequency" }, selected ?
				tr("slot_review", { slot: slotName(selected), frequency: formatted(live.hz) }) : formatted(live.hz)),
			h("fieldset", { class: "pa-level-slots" }, h("legend", {}, tr("scope_choice")),
				h("div", { class: "pa-level-actions" },
					h("label", { class: "pa-level-scope-choice" }, one, tr("one_level")),
					h("label", { class: "pa-level-scope-choice" }, all, tr("all"))),
				h("div", { class: "pa-level-setup" }, picker)),
			note(tr(choices.length ? "exact" : "missing")),
		], [
			button(t("editor.patune.back"), () => selectFrequency().focus()), revert,
			selected && selected.hz !== live.hz ? null : clear, back(close), start,
		].filter(Boolean));
	}

	async function readSetup() {
		say(tr("reading_radio"));
		try {
			live = await radio.read();
			slots = radio.readSlots ? await radio.readSlots() : undefined;
			token = live.token || 0;
			say("");
			return closed ? null : setup();
		} catch {
			return showRecovery("link_error");
		}
	}

	function showRecovery(key) {
		if (closed) return null;
		const focus = display("title", [], [back(close), button(tr("read_again"), () => run(readSetup), { primary: true })]);
		say(tr(key), "bad");
		return focus;
	}

	function frame(candidate, reading, armSuggested = false, showDrive = false) {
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
		drive.addEventListener("input", () => {
			updateDrive(drive.value || "—");
			updateUse();
		});
		const goal = h("input", { id: "pa-level-goal", type: "text", inputmode: "decimal", value: target,
			oninput: () => {
				target = goal.value;
				goal.setAttribute("aria-invalid", String(!validTarget()));
				say(validTarget() ? "" : tr("bad_target"), validTarget() ? "" : "bad");
				updateUse();
			} });
		const validTarget = () => !target.trim() || wattReading(target) > 0;
		const watts = h("input", { id: "pa-level-watts", type: "text", inputmode: "decimal", disabled: true });
		const record = button(tr("record"), () => {
			const value = wattReading(watts.value);
			if (value === null) {
				say(tr("bad_watts"), "bad");
				watts.focus();
				return;
			}
			if (confirmedStep === undefined) return;
			const reading = { step: confirmedStep, watts: value, target };
			samples = samples.filter((sample) => sample.step !== reading.step);
			samples.push(reading);
			frame(reading.step, reading).focus();
		}, { disabled: true, primary: true });
		const arm = button(tr("arm_manual"), () => run(() => startTrial(false)), { primary: !reading });
		const repeat = button(tr("repeat_reading"), () => frame(confirmedStep, reading, false, true).focus());
		repeat.hidden = true;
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
			if (editing) {
				editing = false;
				return review();
			}
			results.clear();
			return chooseLevels();
		}));
		const use = button(tr(editing || index + 1 === flow.length ? "review" : "next"), () => {
			updateUse();
			if (use.disabled) return;
			results.set(level.id, { ...reading, target });
			if (!editing) index++;
			target = "";
			samples = [];
			const reviewing = editing || index === flow.length;
			editing = false;
			(reviewing ? review() : frame()).focus();
		}, { primary: Boolean(reading?.watts) && !armSuggested });
		function updateUse() {
			use.disabled = !reading?.watts || Number(drive.value) !== reading.step || !validTarget() || Boolean(active);
		}
		updateUse();
		const suggestion = h("div");
		const desired = h("p", { class: "small muted" });
		const different = button(tr("try_different"), () => frame(Number(drive.value), reading, false, true).focus());
		function updateSuggestion() {
			const goalWatts = validTarget() ? wattReading(target) : null;
			desired.hidden = !goalWatts;
			desired.textContent = goalWatts ? tr("desired_readback", { target }) : "";
			const proposed = validTarget() ? nextDrive(samples, goalWatts, level.min, level.max) : null;
			suggestion.replaceChildren(...(proposed == null ? [] : [
				button(tr("try", { step: proposed }), () => frame(proposed, reading, true).focus()),
			]));
		}
		updateSuggestion();
		goal.addEventListener("input", updateSuggestion);
		const feedback = reading && h("div", { class: "pa-level-feedback" },
			h("strong", {}, tr("result", reading)), desired,
			reading.watts === 0 ? note(tr("zero")) : null, suggestion, different);

		async function startTrial(timed) {
			if (!validTarget()) {
				say(tr("bad_target"), "bad");
				return goal;
			}
			const step = Number(drive.value);
			if (!drive.value || !Number.isInteger(step) || step < level.min || step > level.max) {
				say(tr("limit", level), "bad");
				return drive;
			}
			const fresh = await radio.read();
			if (!sameProfile(live, fresh) || selected && !sameSlot(selected, (await radio.readSlots())[selected.id])) {
				return showRecovery("profile_changed");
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
			drive.disabled = goal.disabled = arm.disabled = pulse.disabled = use.disabled = loadCheck.disabled = different.disabled = true;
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
					if (!active) frame(trial.step, reading).focus();
					say(tr("trial_failed"), "bad");
				} else if (state.token === trial.token && state.trial === measured) {
					active = undefined;
					confirmedStep = trial.step;
					stopTest.hidden = true;
					repeat.hidden = false;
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
				if (!active) frame(trial.step, reading).focus();
				say(tr("link_error"), "bad");
			}
		}

		const controls = h("details", { class: "pa-level-options", open: showDrive || step !== level.current && !reading },
			h("summary", {}, tr("trial_settings")),
			h("div", { class: "pa-level-setup" }, h("div", {}, h("label", { for: drive.id }, tr("drive")), drive, note(tr("limit", level)))));
		body.replaceChildren(
			...(selected ? [note(slotName(selected))] : []),
			...(flow.length > 1 ? [note(tr("progress", { step: index + 1, count: flow.length }))] : []),
			h("div", { class: "pa-level-setup" }, h("div", {}, h("label", { for: goal.id }, tr("target")), goal)),
			driveSummary,
			...(feedback ? [feedback] : []),
			controls,
			h("div", { class: "pa-level-actions" }, arm, stopTest),
			...(liveRegion ? [liveRegion] : []),
			...(live.pulseMs ? [h("details", { class: "pa-level-options" },
				h("summary", {}, tr("timed")),
				note(tr("confirm_pulse", { seconds: live.pulseMs / 1000 })),
				h("label", { for: loadCheck.id, class: "patune-ack pa-level-load" }, loadCheck, tr("load_check")),
				pulse)] : []),
			h("div", { class: "pa-level-entry" },
				h("div", {}, h("label", { for: watts.id }, tr("watts")), watts), record, repeat));
		acts.replaceChildren(cancel, use);
		if (armSuggested) run(() => startTrial(false));
		return showDrive ? drive : reading?.watts ? use : reading ? arm : goal;
	}

	function review() {
		say("");
		const before = live.levels.map((level) => level.saved);
		const values = live.levels.map((level) => operation ? operation.drives[level.id] : results.get(level.id)?.step ?? level.saved);
		const replacing = selected?.hz && selected.hz !== live.hz;
		const emptySlot = selected?.hz && !values.some(Boolean) ? slotName(selected) : "";
		const rows = live.levels.filter((l) => l.base > 0 && (l.alias ?? l.id) === l.id).map((level) => {
			const { id } = level;
			const reading = results.get(id);
			const name = live.levels.some((other) => other.id !== id && other.base > 0 && other.name === level.name)
				? tr("duplicate", { name: level.name, level: id + 1 }) : level.name;
			let change = tr(values[id] ? "retained" : "normal", { step: level.current });
			if (reading) {
				change = reading.step ? tr(reading.undo ? "undo_value" : "change", {
					current: level.current, step: reading.step, watts: reading.watts,
				}) : tr("restore_level");
			} else if (operation && values[id] !== before[id]) {
				change = values[id] ? tr("undo_value", { current: level.current, step: values[id] }) : tr("restore_level");
			}
			const edit = reading?.watts > 0 ? button(tr("edit_result", { level: name }), () => {
				index = flow.findIndex((item) => item.id === id);
				editing = true;
				target = reading.target;
				samples = [reading];
				frame(reading.step, reading, false, true).focus();
			}, { quiet: true }) : null;
			return h("div", {}, h("dt", {}, name), h("dd", {}, change,
				reading?.watts > 0 && wattReading(reading.target) > 0 ?
					note(tr("desired_readback", { target: reading.target })) : null, edit));
		});
		const save = button(tr("save"), () => run(async () => {
			const savedFrequency = frequency();
			const fresh = await radio.read();
			if (!sameProfile(live, fresh)) return showRecovery("profile_changed");
			if (selected) {
				const previous = await radio.readSlots();
				if (!sameSlot(selected, previous[selected.id])) return showRecovery("slot_changed");
				if (previous.some((slot) => slot.id !== selected.id && slot.hz === live.hz)) return showRecovery("frequency_taken");
			}
			try {
				if (selected) await radio.storeSlot(selected.id, live.hz, values, selected);
				else await radio.store(live.hz, values, before);
			} catch (error) {
				return showRecovery(error?.status === 7 ? "save_refused" : error?.status === 2 ? "bad_values" : "save_unknown");
			}
			try {
				const updated = await radio.read();
				if (selected) {
					const readback = await radio.readSlots();
					const saved = readback[selected.id];
					const expected = { id: selected.id, hz: values.some(Boolean) ? live.hz : 0,
						drives: Array.from({ length: 8 }, (_, i) => values[i] ?? 0) };
					if (!sameSlot(expected, saved)) return showRecovery("save_unknown");
					undo = sameSlot(selected, saved) ? undefined : { slot: selected, saved };
					slots = readback;
				} else {
					if (updated.hz !== live.hz || updated.levels.length !== values.length ||
					    updated.levels.some((level) => level.saved !== values[level.id])) return showRecovery("save_unknown");
					undo = values.some((value, i) => value !== before[i]) ? { saved: updated, before } : undefined;
				}
				live = updated;
			} catch {
				return showRecovery("save_unknown");
			}
			const focus = setup();
			say(emptySlot ? tr("slot_emptied", { slot: emptySlot }) :
				tr("saved", { mhz: savedFrequency }), "ok");
			return focus;
		}), { primary: true });
		const confirmation = h("input", { id: "pa-confirm-replacement", type: "checkbox",
			onchange: () => { save.disabled = !confirmation.checked; } });
		save.disabled = Boolean(replacing);
		return display("review_title", [
			h("p", {}, selected ? tr("slot_review", { slot: slotName(selected), frequency: formatted(live.hz) }) :
				tr("scope_review", { mhz: frequency() })),
			...(emptySlot ? [h("p", {}, tr("slot_will_empty", { slot: emptySlot }))] : []),
			h("dl", { class: "pa-level-review" }, ...rows),
			...(replacing ? [
				h("p", {}, tr("remove_values", { frequency: formatted(selected.hz) })),
				h("ul", {}, ...selected.drives.flatMap((drive, i) => drive ?
					[h("li", {}, tr("removed_drive", { level: i + 1, step: drive }))] : [])),
				h("label", { class: "patune-ack pa-level-load", for: confirmation.id }, confirmation,
					tr("confirm_replace", { from: formatted(selected.hz), to: formatted(live.hz) })),
			] : []),
		], [back(() => setup().focus()), save]);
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
