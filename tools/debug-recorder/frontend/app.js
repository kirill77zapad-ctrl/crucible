// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The recorder's window. The debug link client is the site's own link.js (frontend/shared, copied by cmd/vendorjs);
// Go owns the port (main.App: Connect, Send, the serial:data and serial:closed events) and the recording file (Facts,
// Sample, Mark, Status, Export).

import { Call, Events } from "/wails/runtime.js";
import { Link } from "./shared/flasher/link.js";
import { readMode } from "./shared/flasher/serialread.js";
import { GoStream } from "./gostream.js";
import { Sampler } from "./sampler.js";
import { LiveLog } from "./livelog.js";
import { radioStatus, LABEL } from "./radiostatus.js";

const call = (method, ...args) => Call.ByName(`main.App.${method}`, ...args);
const $ = (id) => document.getElementById(id);
const msg = (e) => String(e?.message || e).replace(/^.*?Error: /, "");

// [section, key, label, format]
const LIVE = [
	["link", "uptime_ms", "Radio uptime", (v) => clock(Number(v))],
	["link", "ui.backlight", "Backlight", (v) => (v === "0" ? "off" : "on")],
	["link", "ui.backlight_level", "Backlight level", String],
	["link", "input.idle_ms", "Since the last key", (v) => `${(Number(v) / 1000).toFixed(1)} s`],
	["link", "ui.screen", "Screen", String],
	["features", "scan", "Scan", String],
	["features", "scan_phase", "Scan phase", String],
	["features", "scan_probes", "Scan probes", String],
	["core", "state", "Radio state", String],
	["core", "sql_close", "Squelch closed", (v) => (v === "1" ? "yes" : "no")],
	["core", "rssi_dbm", "Signal", (v) => `${v} dBm`],
	["dmr", "dmr.state", "DMR state", String],
];

let plan = null;
let stream = null;
let link = null;
let sampler = null;
let samplerDone = null;
let recording = false;
let lastSample = null;
let ticker = null;
let lastSampleAt = 0;
let lastCaller = "";
let shownState = "";
let statusTimer = null;
let logBusy = false;
let logAgain = false;
const liveLog = new LiveLog({ list: $("log"), jump: $("log-jump"), note: $("log-note") });

function clock(ms) {
	if (!Number.isFinite(ms)) return "–";
	const s = Math.floor(ms / 1000);
	const p = (n) => String(n).padStart(2, "0");
	return `${p(Math.floor(s / 3600))}:${p(Math.floor(s / 60) % 60)}:${p(s % 60)}`;
}

function setConn(kind, text) {
	$("conn-dot").className = `dot ${kind}`;
	$("conn-text").textContent = text;
}

function setRec(text, cls = "muted") {
	$("rec-text").textContent = text;
	$("rec-text").className = cls;
}

function connected() {
	return stream !== null && !stream.lost;
}

function update() {
	const on = connected();
	$("connect").textContent = on ? "Disconnect" : "Connect";
	$("conn-card").classList.toggle("on", on);
	$("port").disabled = on;
	$("refresh").disabled = on;
	// one record action at a time: Start before, Stop while recording
	$("start").hidden = recording;
	$("start").disabled = !on || recording;
	$("stop").hidden = !recording;
	$("stop").disabled = !recording;
	$("interval").disabled = recording;
	for (const b of document.querySelectorAll(".mark")) b.disabled = !recording;
	$("mark-text").disabled = !recording;
	$("mark-add").disabled = !recording;
}

async function refreshPorts() {
	const sel = $("port");
	sel.replaceChildren();
	try {
		const ports = (await call("Ports")) || [];
		for (const p of ports) {
			const o = document.createElement("option");
			o.value = p.id;
			o.textContent = p.label;
			sel.append(o);
		}
		if (!ports.length) {
			const o = document.createElement("option");
			o.textContent = "No serial ports found. Connect the radio's USB cable, then select Refresh.";
			o.value = "";
			sel.append(o);
		}
		const radio = ports.find((p) => p.radio);
		if (radio) sel.value = radio.id;
		$("connect").disabled = !ports.length;
	} catch (e) {
		setConn("bad", `The ports could not be listed: ${msg(e)}`);
	}
}

async function identify() {
	try {
		const v = await link.version();
		const fw = [v.release, v.git && `git ${v.git}`].filter(Boolean).join(", ");
		$("radio-id").textContent = `${v.board || "Unknown radio"}${fw ? ` · ${fw}` : ""}`;
		setConn("ok", "Connected. The radio answers.");
	} catch (e) {
		$("radio-id").textContent = "";
		setConn("warn", "Connected, but the radio does not answer. Check that it runs Crucible or RadioFoundry and is not in hotspot or network mode.");
	}
}

async function connect() {
	const id = $("port").value;
	if (!id) return;
	$("connect").disabled = true;
	setConn("off", "Connecting…");
	try {
		await call("Connect", id);
	} catch (e) {
		setConn("bad", `The port did not open: ${msg(e)}`);
		$("connect").disabled = false;
		return;
	}
	stream = new GoStream({ send: (hex) => call("Send", hex), disconnect: () => call("Disconnect") });
	link = new Link(stream, { read: readMode() });
	update();
	$("connect").disabled = false;
	await identify();
	if (recording) startSampler(true);
}

async function disconnect() {
	sampler?.stop();
	await samplerDone;
	await call("Disconnect");
}

function startSampler(facts) {
	const intervalMs = Number($("interval").value);
	sampler = new Sampler({
		link, stream, plan, intervalMs,
		sink: {
			facts: (f) => call("Facts", f),
			sample: (s) => call("Sample", s),
			status: (state, detail) => call("Status", state, detail),
		},
		// the caller label is for the status line only: it lives in lastCaller until the next sample, nowhere else
		onSample: (s, extra) => { lastSample = s; lastCaller = extra?.caller || ""; lastSampleAt = Date.now(); renderLive(); renderStatus(); },
	});
	setRec("Recording. Leave this window open; you can keep using the radio.", "");
	samplerDone = sampler.run({ facts }).then(() => {}, (e) => {
		setRec(`Recording stopped by an error: ${msg(e)}`, "err");
	});
}

async function start() {
	try {
		await call("StartRecording", Number($("interval").value));
	} catch (e) {
		setRec(`The recording did not start: ${msg(e)}`, "err");
		return;
	}
	recording = true;
	lastSample = null;
	liveLog.clear();
	$("mark-list").replaceChildren();
	$("export-card").hidden = true;
	update();
	startSampler(true);
	ticker = setInterval(poll, 1000);
	clearInterval(statusTimer);
	statusTimer = setInterval(renderStatus, 1000);
	poll();
}

async function stop() {
	sampler?.stop();
	await samplerDone;
	recording = false;
	clearInterval(ticker);
	clearInterval(statusTimer);
	clearStatus("Not recording. Start a recording to see what the radio does.");
	try {
		await call("StopRecording");
	} catch (e) {
		setRec(`The recording did not close cleanly: ${msg(e)}`, "err");
	}
	await poll();
	update();
	setRec("Recording stopped. Review it below, then save it.");
	await showExport();
}

async function poll() {
	try {
		const l = await call("Live");
		$("elapsed").textContent = clock(l.elapsed_ms);
		$("samples").textContent = String(l.samples);
		$("markers").textContent = String(l.markers);
		$("restarts").textContent = String(l.restarts);
		if (l.full) setRec("The recording reached its size limit. Markers are still kept; select Stop to save it.", "err");
	} catch (e) { /* the window keeps the last values */ }
	await pullLog();
}

// Fetches the log lines after the last one shown. One fetch at a time; a call while one runs asks for one more after it.
async function pullLog() {
	if (logBusy) {
		logAgain = true;
		return;
	}
	logBusy = true;
	try {
		do {
			logAgain = false;
			liveLog.apply(await call("LogSince", liveLog.cursor));
		} while (logAgain);
	} catch (e) { /* the next poll tries again */ }
	logBusy = false;
}

function showStatus(st) {
	const box = $("radio-status");
	box.dataset.state = st.state;
	$("rs-state").textContent = st.label;
	$("rs-mode").textContent = st.mode;
	$("rs-freq").textContent = st.freq;
	$("rs-signal").textContent = st.signal;
	$("rs-caller").textContent = st.caller ? `from ${st.caller}` : "";
	$("rs-why").textContent = st.why;
	// announce a change of state only, not every new frequency or signal reading
	if (st.state !== shownState) {
		shownState = st.state;
		$("rs-announce").textContent = st.state === "unknown" ? "" : `Radio: ${st.label}`;
	}
}

function clearStatus(why) {
	lastCaller = "";
	showStatus({ state: "unknown", label: LABEL.unknown, mode: "", freq: "", signal: "", caller: "", why });
}

function renderStatus() {
	if (!connected()) return clearStatus("Not connected.");
	showStatus(radioStatus(lastSample, { at: lastSampleAt, now: Date.now(), intervalMs: Number($("interval").value), caller: lastCaller }));
}

function renderLive() {
	const body = $("live-body");
	body.replaceChildren();
	for (const [section, key, name, fmt] of LIVE) {
		const v = lastSample?.sections?.[section]?.[key];
		const tr = document.createElement("tr");
		const a = document.createElement("td");
		const b = document.createElement("td");
		a.textContent = name;
		if (v === undefined) {
			b.textContent = lastSample ? "not reported" : "–";
			b.className = "missing";
		} else b.textContent = fmt(v);
		tr.append(a, b);
		body.append(tr);
	}
	const errs = Object.entries(lastSample?.errors || {});
	$("live-errors").textContent = errs.length ? `Not read in the last sample: ${errs.map(([k, v]) => `${k} (${v})`).join(", ")}` : "";
}

async function mark(label) {
	try {
		const m = await call("Mark", label);
		const li = document.createElement("li");
		li.textContent = `${clock(m.elapsed_ms)}  ${m.label}`;
		$("mark-list").prepend(li);
		poll();
	} catch (e) {
		setRec(`The marker was not saved: ${msg(e)}`, "err");
	}
}

async function showExport() {
	let p;
	try {
		p = await call("Preview");
	} catch (e) {
		return;
	}
	$("summary").textContent = p.summary;
	const box = $("allowed");
	box.replaceChildren();
	for (const [src, keys] of Object.entries(p.allowed).sort()) {
		const d = document.createElement("p");
		const c = document.createElement("code");
		c.textContent = src;
		d.append(c, `: ${keys.join(", ")}`);
		box.append(d);
	}
	$("save-text").textContent = "";
	$("export-card").hidden = false;
	$("export-card").scrollIntoView({ behavior: "smooth" });
}

async function save() {
	try {
		const path = await call("Export");
		if (path) $("save-text").textContent = `Saved to ${path}. Attach this file to your support report.`;
	} catch (e) {
		$("save-text").textContent = `The file was not saved: ${msg(e)}`;
	}
}

async function discard() {
	if (!confirm("Discard this recording? It cannot be recovered.")) return;
	await call("Discard");
	$("export-card").hidden = true;
	liveLog.clear();
	setRec("Recording discarded.");
}

Events.On("serial:data", (ev) => stream?.chunk(ev.data));
Events.On("serial:closed", (ev) => {
	const reason = String(ev.data || "");
	stream?.end(reason);
	sampler?.stop();
	setConn(reason === "closed" ? "off" : "bad", reason === "closed" ? "Disconnected." : `Disconnected: ${reason}`);
	$("radio-id").textContent = "";
	lastSample = null;
	clearStatus("The radio is disconnected.");
	if (recording) setRec("The radio is disconnected. What was recorded is kept. Connect again to continue this recording, or select Stop.", "err");
	update();
});

$("refresh").addEventListener("click", refreshPorts);
$("connect").addEventListener("click", () => (connected() ? disconnect() : connect()));
$("start").addEventListener("click", start);
$("stop").addEventListener("click", stop);
for (const b of document.querySelectorAll(".mark")) b.addEventListener("click", () => mark(b.dataset.label));
$("mark-form").addEventListener("submit", (e) => {
	e.preventDefault();
	const t = $("mark-text").value.trim();
	if (!t) return;
	mark(t);
	$("mark-text").value = "";
});
$("save").addEventListener("click", save);
$("discard").addEventListener("click", discard);

(async () => {
	plan = await call("Plan");
	$("sim-note").hidden = !plan.simulated;
	renderLive();
	update();
	await refreshPorts();
})();
