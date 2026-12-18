// SPDX-License-Identifier: MIT
// Copyright (c) 2026 David Behnke
// The front page's tagline. The page holds the whole sentence, "Experimental DMR YSF NXDN P25 M17 FM firmware for
// curious operators.", hidden from the eye only (.sr, where the mode names are), and the sentence people see, "Experimental
// Multimode firmware for curious operators." with Multimode underlined (.vis, aria-hidden). Here one slot takes the place of
// Multimode, plays each mode in turn (DMR, struck through; YSF, struck through; and so on) and rests on "Multimode",
// underlined. The run repeats every 30 s. Screen readers read .sr once and never hear a step; the slot is aria-hidden.
// With reduced motion or no script nothing plays and the static Multimode shows, the same as the run's last frame.

export const PERIOD = 30000;	// from the start of one run to the start of the next
const SHOW = 850;		// a mode is shown this long before it is struck
const STEP = 1700;		// from one mode to the next (shown, struck, held)

// The run as [ms, action, index]: show each mode and strike it, then show Multimode (index n) and rest
export function plan(n) {
	const steps = [];
	for (let i = 0; i < n; i++) steps.push([i * STEP, "show", i], [i * STEP + SHOW, "strike", i]);
	steps.push([n * STEP, "show", n]);
	return steps;
}

export function start(el, win = window) {
	const doc = win.document;
	const box = el.querySelector(".modes"), multi = el.querySelector(".multi");
	const names = box ? box.textContent.trim().split(/\s+/) : [];
	if (!names.length || !multi) return () => {};
	const reduce = win.matchMedia("(prefers-reduced-motion: reduce)");
	// every word sits in one grid cell, so the slot is as wide as the widest (Multimode) and nothing around it moves
	const slot = doc.createElement("span");
	slot.className = "slot";
	slot.setAttribute("aria-hidden", "true");
	const words = [...names, "Multimode"].map((w) => {
		const s = doc.createElement("span");
		s.className = "w";
		s.textContent = w;
		slot.appendChild(s);
		return s;
	});
	words[words.length - 1].classList.add("end");
	multi.after(slot);
	let timers = [], loop = null;
	const clear = () => { timers.forEach(clearTimeout); timers = []; clearTimeout(loop); loop = null; };
	const act = (what, i) => {
		if (what === "strike") { words[i].classList.add("x"); return; }
		if (i === 0) words.forEach((w) => w.classList.remove("x"));
		words.forEach((w, k) => w.classList.toggle("cur", k === i));
	};
	const run = () => {
		timers = plan(names.length).map(([t, what, i]) => setTimeout(act, t, what, i));
		loop = setTimeout(run, PERIOD);
	};
	const resume = () => {
		clear();
		if (reduce.matches) { el.classList.remove("anim"); return; }
		if (!el.classList.contains("anim")) { act("show", 0); el.classList.add("anim"); }
		if (!doc.hidden) run();
	};
	doc.addEventListener("visibilitychange", resume);
	reduce.addEventListener?.("change", resume);
	resume();
	return () => {
		clear();
		el.classList.remove("anim");
		slot.remove();
		doc.removeEventListener("visibilitychange", resume);
		reduce.removeEventListener?.("change", resume);
	};
}

if (typeof document !== "undefined") {
	const el = document.getElementById("hero-lead");
	if (el) start(el);
}
