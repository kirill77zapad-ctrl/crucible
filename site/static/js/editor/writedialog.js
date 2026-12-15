// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// What the Write to Radio dialog holds: the radio about to be written, a box for each part of the codeplug
// (writeparts.js) with what it changes there, and how long the choice takes.

import { h, t, num as fmtNum } from "../flasher/dom.js";
import { PARTS } from "./writeparts.js";
import { personForm } from "./personform.js";

const label = (part) => `editor.write.part.${part}`;

// The parts as the message after a write names them, as i18n keys: {sent, kept}. A part the radio already had the
// same is in neither
export function partNames({ parts, db, ticked }) {
	ticked = { ...ticked, identity: ticked.identity || !!ticked.person };
	const open = PARTS.filter((p) => parts[p].differs || (p === "identity" && ticked.person));
	if (db.offered) open.push("iddb");
	const name = (part) => `editor.write.name.${part}`;
	return { sent: open.filter((p) => ticked[p]).map(name), kept: open.filter((p) => !ticked[p]).map(name) };
}

// A radio's name and DMR ID as text
export const identityText = (g) => g.radioName && g.dmrId ? t("editor.write.id_both", { name: g.radioName, id: g.dmrId })
	: g.radioName || (g.dmrId ? t("editor.write.id_only", { id: g.dmrId }) : t("editor.write.id_none"));

const duration = (s) => s < 90 ? t("editor.write.seconds", { n: s }) : t("editor.write.minutes", { n: Math.ceil(s / 60) });

// A part's line for its box as it stands: {text, warn}
function detail(part, on, { db, header, nxdn, parts, channels, keyLines }) {
	if (part === "iddb") {
		if (db.state === "same") return { text: t("editor.write.same") };
		if (db.state === "none") return { text: t("editor.write.iddb_none") };
		if (db.state === "unread") return { text: t("editor.write.iddb_unread") };
		if (db.state === "erase" && db.nxdnOnly) return on ? { text: t("editor.callerid.write_nxdn_erase"), warn: true } : { text: t("editor.write.iddb_keep") };
		if (db.state === "erase") return on ? { text: t("editor.write.iddb_erase"), warn: true } : { text: t("editor.write.iddb_keep") };
		const counts = [header && !db.nxdnOnly ? t("editor.write.iddb_count", { n: header.count }) : null,
			nxdn ? t(header && !db.nxdnOnly ? "editor.write.nxdn_count" : "editor.write.nxdn_only", { n: nxdn.count }) : null].filter(Boolean);
		const what = counts.join(" ");
		// the write's scope said plainly: the NXDN callsigns alone never touch the radio's DMR ID database
		if (db.nxdnOnly) return { text: `${what} ${t(on ? "editor.callerid.write_nxdn_sent" : "editor.write.iddb_keep")}` };
		return { text: `${what} ${t(on ? "editor.write.iddb_sent" : "editor.write.iddb_keep")}` };
	}
	if (!parts[part].differs) return { text: t("editor.write.same") };
	if (part === "other") {
		if (!on) return { text: t("editor.write.keeps") };
		const n = (k) => t("editor.write.channels", { n: k });
		if (channels.radio && !channels.file) return { text: t("editor.write.other_erase", { channels: n(channels.radio) }), warn: true };
		const count = channels.radio && channels.radio !== channels.file ? ` ${t("editor.write.other_count", { radio: n(channels.radio), file: n(channels.file) })}` : "";
		return { text: t("editor.write.other_help") + count };
	}
	if (part === "keys" && on && keyLines) return { text: "" };	// the list says it
	if (part === "keys") return { text: t(on ? "editor.write.keys_sent" : "editor.write.keeps_keys") };
	return { text: t(on ? "editor.write.radio_sent" : "editor.write.keeps_settings") };
}

// The channels that carry an ID of their own, as a warning: up to three names, and how many more
function ownIdText(names) {
	const some = names.slice(0, 3);
	if (names.length > 3) some.push(t("editor.write.own_ids_more", { n: names.length - 3 }));
	return t("editor.write.own_ids", { list: new Intl.ListFormat(document.documentElement?.lang || "en", { type: "conjunction" }).format(some) });
}

// Whose radio it is: one line while the radio's identity and the codeplug's are the same, else a choice of the radio's,
// the codeplug's and one typed for this write (personform.js). It sets ticked.identity (the codeplug's) and
// ticked.person (the one typed); changed() follows a change. warn(): the row's warnings as the dialog stands
function identityRow({ parts, general, person, ownIds, ticked }, changed) {
	const { radio, file } = general;
	const differs = parts.identity.differs;
	if (!differs) ticked.identity = false;
	let who = ticked.person ? "person" : ticked.identity ? "file" : "keep";
	const form = personForm({ ...person, value: ticked.person, onChange: () => {
		ticked.person = form.value();
		changed();
	} });
	const line = h("p", { class: "small muted", id: "ed-write-identity-d", "aria-live": "polite" });
	const sameName = radio.radioName === file.radioName && radio.dmrId === file.dmrId;
	const texts = {
		keep: t("editor.write.who_keep", { id: identityText(radio) }),
		file: sameName ? t("editor.write.who_file_same") : t("editor.write.who_file", { id: identityText(file) }),
		person: t("editor.write.who_person"),
	};
	const boxes = {};
	const choices = Object.entries(texts).filter(([k]) => k !== "file" || differs).map(([k, text]) => {
		const id = `ed-write-who-${k}`;
		boxes[k] = h("input", { type: "radio", name: "ed-write-who", id, checked: who === k, "aria-describedby": line.id, onchange: () => {
			who = k;
			ticked.identity = k === "file";
			ticked.person = k === "person" ? form.value() : null;
			form.el.hidden = k !== "person";
			changed();
			if (k === "person") form.el.scrollIntoView?.({ block: "nearest" });
		} });
		return h("div", { class: "ed-who-choice" }, boxes[k], h("label", { for: id }, text));
	});
	form.el.hidden = who !== "person";
	const set = h("fieldset", { class: "ed-who" }, h("legend", { class: "small" }, t("editor.write.who")), ...choices);
	const stays = h("p", { class: "small muted" }, t("editor.write.who_stays", { id: identityText(radio) }), " ");
	const open = () => {
		stays.hidden = true;
		set.hidden = false;
	};
	stays.append(h("button", { type: "button", class: "btn btn-quiet ed-who-change", "aria-expanded": "false", onclick: () => {
		open();
		boxes[who].focus();
	} }, t("editor.write.who_change")));
	if (differs || !radio.dmrId || who === "person") open();
	else set.hidden = true;
	const el = h("div", { class: "ed-write-row ed-write-who" }, h("div", {}, h("p", { class: "ed-write-part" }, t(label("identity"))), stays, set, line, form.el));
	return { el, line, boxes, form,
		// the first bad field of the form shown, else true
		check: () => who !== "person" || form.check(),
		warn() {
			const out = [];
			if (who === "file" && radio.dmrId && !file.dmrId) out.push(t("editor.write.id_lost"));
			if (who === "keep" && !radio.dmrId) out.push(t("editor.write.no_id"));
			const id = who === "file" ? file.dmrId : who === "person" ? ticked.person.general.dmrId : radio.dmrId;
			if ((ticked.other || !parts.other.differs) && id !== file.dmrId && ownIds.length) out.push(ownIdText(ownIds));
			return out.join(" ");
		} };
}

// What a write does to the NXDN callsigns (app.js planWrite: x.proj, the codeplug's source projected into this radio;
// x.liveNx, the radio's header now; x.nxLoss, the radio's callsigns it leaves out), as sentences
function callerIdLines(x, radio) {
	if (!x.iddb || !x.proj) return [];
	const p = x.proj, out = [];
	if (p.reduced) out.push(t("editor.callerid.write_reduce", { n: p.kept.length, of: fmtNum(p.want), radio }));
	else if (p.kept.length) out.push(t("editor.callerid.write_placed", { n: p.kept.length, kb: fmtNum(Math.ceil(p.bytes / 1024)) }));
	if (!p.reduced && p.capped) out.push(t("editor.callerid.write_capped", { n: p.capped }));
	if (x.nxLoss) out.push(t("editor.callerid.write_loss", { n: x.nxLoss.count }));
	return out;
}

// ticked: {other, identity, radio, keys, iddb, person}, changed here as the boxes are; choose(): what they send (app.js planWrite)
export function writeForm({ radio, parts, db, header, nxdn = null, general, channels, keyLines, person, ownIds, ticked, choose, fast }) {
	const facts = { db, header, nxdn, parts, channels, keyLines };
	const known = general.radio.radioName || general.radio.dmrId;
	const intro = h("p", { id: "ed-write-intro" }, t(known ? "editor.write.intro_id" : "editor.write.intro", { radio, id: identityText(general.radio) }));
	// the list is announced as it appears: it stands in a live region of its own, named in the keys box's description
	const keyList = keyLines && h("div", { id: "ed-write-keys-l", "aria-live": "polite" }, keyLines);
	const sum = h("p", { class: "ed-write-sum", "aria-live": "polite" });
	let go = null;
	const who = identityRow({ parts, general, person, ownIds, ticked }, () => show());
	const rows = [...PARTS, "iddb"].filter((part) => part !== "identity").map((part) => {
		const offered = part === "iddb" ? db.offered : parts[part].differs;
		if (!offered) ticked[part] = false;
		const id = `ed-write-${part}`;
		const line = h("p", { class: "small muted", id: `${id}-d`, "aria-live": "polite" });
		const box = h("input", { type: "checkbox", id, checked: !!ticked[part], disabled: !offered, "aria-describedby": part === "keys" && keyList ? `${line.id} ${keyList.id}` : line.id, onchange: () => {
			ticked[part] = box.checked;
			show();
		} });
		const body = h("div", {}, h("label", { for: id }, t(label(part))), line, part === "keys" && offered ? keyList : null);
		return { part, line, box, el: h("div", { class: offered ? "ed-write-row" : "ed-write-row ed-write-off" }, box, body) };
	});
	function show() {
		for (const { part, line } of rows) {
			const d = detail(part, ticked[part], facts);
			if (line.textContent !== d.text) line.textContent = d.text;
			line.classList.toggle("ed-write-warn", !!d.warn);
		}
		const warn = who.warn();
		if (who.line.textContent !== warn) who.line.textContent = warn;
		who.line.hidden = !warn;
		who.line.classList.toggle("ed-write-warn", !!warn);
		if (keyLines) keyLines.hidden = !ticked.keys;
		const x = choose();
		const bad = !x.nothing && !x.want;
		const text = [];
		if (x.nothing) text.push(ticked.person ? t("editor.write.person_enter") : x.same ? t("editor.write_nothing", { radio }) : t("editor.write.nothing"));
		else if (bad) text.push(t("editor.write.area_full"));
		else if (x.tooBig) text.push(t("editor.write.too_big"));
		else {
			text.push(t(x.iddb && fast ? "editor.write.time_most" : "editor.write.time", { time: duration(x.seconds) }));
			if (x.older) text.push(t("editor.write_iddb_older"));
			if (x.older?.dropped) text.push(t("editor.write_iddb_cut", { dropped: fmtNum(x.older.dropped) }));
			text.push(...callerIdLines(x, radio));
		}
		if (sum.textContent !== text.join(" ")) sum.textContent = text.join(" ");
		sum.classList.toggle("ed-write-bad", bad);
		if (go) {
			go.disabled = x.nothing || bad;
			go.textContent = t(x.tooBig ? "editor.write.continue" : "editor.write");
		}
	}
	const body = [intro,
		h("fieldset", { class: "ed-write" }, h("legend", {}, t("editor.write.choose")), rows[0].el, who.el, ...rows.slice(1).map((r) => r.el)), sum];
	// d: the dialog holding body, whose last button writes
	return { body, rows, who, show, check: who.check, bind(d) {
		d.setAttribute("aria-describedby", intro.id);
		go = d.querySelector(".confirm-actions .btn-primary");
		show();
	} };
}
