// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The radio status line: what the radio does now, from the sample the recorder just read (GET_VIEW core, dmr and
// features, docs/spec/debuglink.md 3.7). It reads the reply as the radio sent it, so it can show the frequency, which
// the recording never keeps: the line is built fresh from each sample, shown with textContent and kept nowhere else.
// Nothing here knows a radio model: a section or key a firmware lacks only leaves that part out.
//
// The view's words: core.state is idle, rx, tx or tx_denied; core.sql_close 0 means the squelch is open;
// dmr.state rx and rx_other are a received call, tx, tx_ending and tx_data a transmission; features.scan is off,
// zone, vfo or dual. rssi_dbm 0 means unknown.

const DMR_TX = new Set(["tx", "tx_ending", "tx_data"]);
const DMR_RX = new Set(["rx", "rx_other"]);

export const LABEL = {
	unknown: "No current status",
	idle: "Idle",
	scanning: "Scanning",
	listening: "Listening",
	receiving: "Receiving",
	transmitting: "Transmitting",
};

// A sample older than this many intervals (and at least FRESH_MIN_MS) no longer says what the radio does now
export const FRESH_INTERVALS = 3;
export const FRESH_MIN_MS = 5000;

// S units by the radio's own meter scale (docs/spec/ui.md, Receive signal display): S1 at -141 dBm, 6 dB a unit to
// S9 at -93 dBm, then dB over S9; below S1, S0
export function sUnits(dbm) {
	if (!Number.isFinite(dbm)) return "";
	if (dbm > -93) return `S9+${Math.round(dbm + 93)}`;
	if (dbm < -141) return "S0";
	return `S${Math.min(9, Math.floor((dbm + 141) / 6) + 1)}`;
}

// Hz as MHz: at least four decimals, up to six, so 12.5 and 6.25 kHz channels read in full
export function mhz(hz) {
	const n = Number(hz);
	if (!Number.isFinite(n) || n <= 0) return "";
	let s = (n / 1e6).toFixed(6);
	while (s.endsWith("0") && s.length - s.indexOf(".") > 5) s = s.slice(0, -1);
	return `${s} MHz`;
}

const scanning = (feat) => Boolean(feat.scan) && feat.scan !== "off" && feat.scan !== "-" && feat.scan !== "?";

// The status from one sample: { state, label, mode, freq, signal, caller, why }. at: when the sample arrived (ms);
// now: the time to judge it by; intervalMs: the sampling interval; caller: the label read for this same sample
// (sampler.js readCaller), shown only while it shows a call being received.
//
// Order: a transmission, then a signal heard, then the scan (between scan hops the core state is often idle), then
// the receiver on, then idle. The DMR view counts only on a DMR channel, and never makes a refused transmission
// (tx_denied) read as transmitting.
export function radioStatus(sample, { at, now, intervalMs = 2000, caller = "" } = {}) {
	const none = (why) => ({ state: "unknown", label: LABEL.unknown, mode: "", freq: "", signal: "", caller: "", why });
	if (!sample) return none("No sample yet.");
	if (Number.isFinite(at) && Number.isFinite(now) && now - at > Math.max(FRESH_MIN_MS, FRESH_INTERVALS * intervalMs)) {
		return none("The last sample is too old.");
	}
	const core = sample.sections?.core;
	if (!core || !core.state) return none("This firmware did not report the radio's state.");
	if (!["idle", "rx", "tx", "tx_denied"].includes(core.state)) return none("The radio reported a state this app does not know.");
	const feat = sample.sections?.features || {};
	const dmr = core.mode === "dmr" ? sample.sections?.dmr || {} : {};
	const mode = core.mode && core.mode !== "?" ? core.mode.toUpperCase() : "";
	const dmrState = dmr["dmr.state"];
	let state;
	if (core.state === "tx" || (core.state !== "tx_denied" && DMR_TX.has(dmrState))) state = "transmitting";
	else if (((core.state === "rx" || core.state === "tx_denied") && core.sql_close === "0") || DMR_RX.has(dmrState)) state = "receiving";
	else if (scanning(feat)) state = "scanning";
	else if (core.state === "rx" || core.state === "tx_denied") state = "listening";
	else state = "idle";
	const freq = state === "transmitting" ? mhz(core.tx_hz) : state === "idle" ? "" : mhz(core.rx_hz);
	let signal = "";
	const dbm = Number(core.rssi_dbm);
	// a signal only while something is heard, from this sample, and not the "unknown" 0
	if (state === "receiving" && core.rssi_dbm !== undefined && core.rssi_dbm !== "" && Number.isFinite(dbm) && dbm !== 0) {
		signal = `${sUnits(dbm)} · ${Math.round(dbm)} dBm`.replace("-", "−");
	}
	const who = state === "receiving" && dmrState === "rx" ? String(caller || "") : "";
	return { state, label: LABEL[state], mode, freq, signal, caller: who, why: "" };
}
