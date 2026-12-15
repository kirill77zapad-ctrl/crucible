// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The Voice prompts page (templates/voice_pack.html, docs/spec/voice-prompts.md 7.1): a pack from the site's list
// (data-packs, a JSON file a fork's site build writes) or from a file, checked in the page, then loaded into the
// radio's voice area over USB. The pack is read in the page only; nothing is sent anywhere else.

import { checkPack, loadPack, MAX_FILE } from "./voice-pack.js";
import { FastLink } from "./codeplug/fastlink.js";
import {
	Link, SerialStream, RFOUNDRY_USB, CABLES, browserErrorKey, probe, serialApi, serialSupported,
} from "./flasher/link.js";
import { toHex } from "./flasher/bytes.js";
import { page } from "./i18n.js";

const { t } = page;
const form = document.getElementById("voice-pack");
const fileInput = document.getElementById("voice-pack-file");
const releases = document.getElementById("voice-pack-releases");
const releaseList = document.getElementById("voice-pack-release-list");
const summary = document.getElementById("voice-pack-summary");
const loadButton = document.getElementById("voice-pack-load");
const progress = document.getElementById("voice-pack-progress");
const status = document.getElementById("voice-pack-status");
const RADIO_PORT_FILTERS = [RFOUNDRY_USB, ...CABLES];
let pack = null;	// {bytes, info}

const kib = (n) => t("tools.voice.kib", { n: Math.round(n / 1024).toLocaleString() });
const say = (key, params) => { status.textContent = t(key, params); };
const errorText = (e) => e.translationKey ? t(e.translationKey, e.translationParams) :
	browserErrorKey(e) ? t(browserErrorKey(e)) : e.message;

function show(bytes, info) {
	pack = { bytes, info };
	document.getElementById("voice-pack-lang").textContent = info.name ? `${info.lang} · ${info.name}` : info.lang;
	document.getElementById("voice-pack-version").textContent = String(info.version);
	document.getElementById("voice-pack-clips").textContent = info.clips.toLocaleString();
	document.getElementById("voice-pack-size").textContent = kib(info.size);
	summary.hidden = false;
	progress.hidden = true;
	loadButton.disabled = false;
	say("tools.voice.status.ready");
}

function clear(key, params) {
	pack = null;
	summary.hidden = true;
	loadButton.disabled = true;
	say(key, params);
}

function take(bytes) {
	try {
		show(bytes, checkPack(bytes));
	} catch (e) {
		clear("tools.voice.status.bad", { error: errorText(e) });
	}
}

function setBusy(busy) {
	for (const c of [fileInput, loadButton, ...releaseList.querySelectorAll("input")]) c.disabled = busy;
}

fileInput.addEventListener("change", async () => {
	const f = fileInput.files?.[0];
	if (!f) return;
	for (const r of releaseList.querySelectorAll("input")) r.checked = false;
	if (f.size > MAX_FILE) return clear("tools.voice.status.bad", { error: t("tools.voice.err.not_pack") });
	take(new Uint8Array(await f.arrayBuffer()));
});

// The site's packs: {packs: [{file, lang, name, version, size, sha256}]}, files relative to the list
async function listReleases(url) {
	let list;
	try {
		const r = await fetch(url, { cache: "no-cache" });
		if (!r.ok) return;
		list = await r.json();
	} catch {
		return;	// no list on this site: the file picker alone
	}
	const packs = Array.isArray(list?.packs) ? list.packs : [];
	if (!packs.length) return;
	for (const p of packs) {
		const label = document.createElement("label");
		label.className = "voice-release";
		const input = Object.assign(document.createElement("input"), { type: "radio", name: "voice-pack-release" });
		const name = Object.assign(document.createElement("span"), { className: "voice-release-name",
			textContent: p.name ? `${p.lang} · ${p.name}` : p.lang });
		const detail = Object.assign(document.createElement("span"), { className: "voice-release-detail",
			textContent: t("tools.voice.release_detail", { version: p.version, size: kib(p.size) }) });
		label.append(input, name, detail);
		input.addEventListener("change", () => fetchPack(new URL(p.file, new URL(url, location.href)), p.sha256));
		releaseList.append(label);
	}
	releases.hidden = false;
}

async function fetchPack(url, sha256) {
	setBusy(true);
	fileInput.value = "";
	say("tools.voice.status.fetching");
	try {
		const r = await fetch(url);
		if (!r.ok) throw new Error(`HTTP ${r.status}`);
		const bytes = new Uint8Array(await r.arrayBuffer());
		if (sha256 && toHex(new Uint8Array(await crypto.subtle.digest("SHA-256", bytes))) !== sha256.toLowerCase())
			throw new Error(t("tools.voice.err.checksum"));
		take(bytes);
	} catch (e) {
		clear("tools.voice.status.fetch_failed", { error: errorText(e) });
	} finally {
		setBusy(false);
		loadButton.disabled = !pack;
	}
}

loadButton.addEventListener("click", async () => {
	if (!pack) return;
	let stream, ok = false;
	setBusy(true);
	try {
		say("tools.voice.status.connecting");
		if (!serialSupported()) throw new Error(t("flash.err.no_serial"));
		const port = await serialApi().requestPort({ filters: RADIO_PORT_FILTERS });
		stream = await SerialStream.open(port);
		const link = new Link(stream);
		say("tools.voice.status.checking");
		const p = await probe(link);
		if (!p) throw new Error(t("tools.voice.err.no_radio"));
		if (!p.features.split(",").includes("VOICE_PACK")) throw new Error(t("tools.voice.err.firmware"));
		const fast = new FastLink(link);
		if (!await fast.info()) throw new Error(t("tools.voice.err.firmware"));
		progress.value = 0;
		progress.hidden = false;
		say("tools.voice.status.comparing");
		const r = await loadPack(fast, pack.bytes, (n, total) => {
			progress.value = n / total;
			say("tools.voice.status.writing", { n, total });
		});
		progress.value = 1;
		say(r.blocks ? "tools.voice.status.done" : "tools.voice.status.same", { lang: pack.info.lang, version: pack.info.version });
		ok = true;
	} catch (e) {
		progress.hidden = true;
		say("tools.voice.status.failed", { error: errorText(e) });
	} finally {
		if (stream) await stream.close();
		setBusy(false);
		loadButton.disabled = !pack;
		if (!ok && !pack) loadButton.disabled = true;
	}
});

if (form?.dataset.packs) listReleases(form.dataset.packs);
