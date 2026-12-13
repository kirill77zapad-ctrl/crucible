// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The capture log panel: the lines Go keeps for the window (internal/recording/livelog.go), built from the values the
// recording keeps after the privacy allowlist. Each page holds the lines after the last id the panel has, so a page
// that arrives twice or late adds nothing. The panel follows the newest line at the bottom until the reader scrolls
// up; then it keeps their place, even while old lines leave the top, and Jump to latest follows again.

// Lines the panel holds; the oldest leave first
export const LOG_ROWS = 500;
// How close to the bottom, in px, still counts as reading the newest line
const BOTTOM_SLACK = 8;

const KIND = { start: "Started", stop: "Stopped", facts: "Radio", sample: "Sample", marker: "Marker", status: "Status" };

export function clock(ms) {
	if (!Number.isFinite(ms) || ms < 0) return "–";
	const s = Math.floor(ms / 1000);
	const p = (n) => String(n).padStart(2, "0");
	return `${p(Math.floor(s / 3600))}:${p(Math.floor(s / 60) % 60)}:${p(s % 60)}`;
}

// The host's local time of day of a UTC timestamp
export function timeOfDay(iso) {
	const d = new Date(iso);
	if (Number.isNaN(d.getTime())) return "";
	const p = (n) => String(n).padStart(2, "0");
	return `${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`;
}

// Which lines of a page are new, without the DOM: the panel's bookkeeping
export class LogModel {
	constructor(max = LOG_ROWS) {
		this.max = max;
		this.capture = 0;	// the capture the panel shows; pages of an earlier one are ignored
		this.lastId = 0;
		this.count = 0;
		this.dropped = 0;	// lines of this capture no longer shown
	}

	// A new recording starts: forget everything, and take pages of a later capture only
	clear() {
		this.capture++;
		this.count = 0;
		this.dropped = 0;
	}

	// Applies one page: { capture, entries, skipped }. Returns { reset, added, removed }.
	apply(page) {
		const out = { reset: false, added: [], removed: 0 };
		if (!page || !Array.isArray(page.entries) || page.capture < this.capture) return out;
		if (page.capture > this.capture) {
			this.capture = page.capture;
			this.count = 0;
			this.dropped = 0;
			out.reset = true;
		}
		const fresh = page.entries.filter((e) => e.id > this.lastId).sort((a, b) => a.id - b.id);
		if (!fresh.length) return out;
		// skipped counts from the cursor the page was asked with: only a page that starts past what the panel has
		if (page.entries[0].id > this.lastId) this.dropped += Math.max(0, page.skipped || 0);
		this.lastId = fresh[fresh.length - 1].id;
		out.added = fresh;
		this.count += fresh.length;
		if (this.count > this.max) {
			out.removed = this.count - this.max;
			this.count = this.max;
			this.dropped += out.removed;
		}
		return out;
	}
}

// The panel. els: { list (the scrolling <ol>), jump (button), note (shows lines no longer shown) }
export class LiveLog {
	constructor(els, { max = LOG_ROWS, doc = globalThis.document } = {}) {
		this.els = els;
		this.doc = doc;
		this.model = new LogModel(max);
		this.following = true;
		this.unseen = 0;
		els.list.addEventListener("scroll", () => this.onScroll());
		els.jump.addEventListener("click", () => this.jump());
		// the status line above can grow or shrink the log: a reader following the newest line stays on it
		if (typeof ResizeObserver === "function") new ResizeObserver(() => { if (this.following) this.toBottom(); }).observe(els.list);
		this.update();
	}

	get cursor() { return this.model.lastId; }

	atBottom() {
		const l = this.els.list;
		return l.scrollTop + l.clientHeight >= l.scrollHeight - BOTTOM_SLACK;
	}

	onScroll() {
		const was = this.following;
		this.following = this.atBottom();
		if (this.following) this.unseen = 0;
		if (was !== this.following || this.following) this.update();
	}

	jump() {
		this.following = true;
		this.unseen = 0;
		this.update();
		this.toBottom();
	}

	toBottom() {
		const l = this.els.list;
		l.scrollTop = l.scrollHeight;
	}

	clear() {
		this.model.clear();
		this.els.list.replaceChildren();
		this.following = true;
		this.unseen = 0;
		this.update();
	}

	row(e) {
		const li = this.doc.createElement("li");
		li.dataset.kind = e.kind;
		const t = this.doc.createElement("time");
		t.dateTime = e.host_utc;
		t.textContent = timeOfDay(e.host_utc);
		const el = this.doc.createElement("span");
		el.className = "el";
		el.textContent = `+${clock(e.elapsed_ms)}`;
		const k = this.doc.createElement("span");
		k.className = "kind";
		k.textContent = KIND[e.kind] || e.kind;
		const x = this.doc.createElement("span");
		x.className = "text";
		x.textContent = e.text;
		li.append(t, el, k, x);
		return li;
	}

	apply(page) {
		const { reset, added, removed } = this.model.apply(page);
		const l = this.els.list;
		if (reset) {
			l.replaceChildren();
			this.following = true;
			this.unseen = 0;
		}
		if (!added.length) {
			if (reset) this.update();
			return;
		}
		for (const e of added) l.append(this.row(e));
		if (removed) {
			// old lines leave the top: move the view up by their height, so the line the reader is on stays put
			const before = l.scrollHeight;
			for (let i = 0; i < removed && l.firstElementChild; i++) l.firstElementChild.remove();
			if (!this.following) l.scrollTop = Math.max(0, l.scrollTop - (before - l.scrollHeight));
		}
		if (!this.following) this.unseen += added.length;
		// the note above the log can appear now and shorten it: lay that out before going to the bottom, or the
		// newest line ends up under the fold and the panel reads as scrolled up
		this.update();
		if (this.following) this.toBottom();
	}

	update() {
		const j = this.els.jump;
		j.disabled = this.following;
		j.textContent = this.following ? "Following the latest" : this.unseen ? `Jump to latest (${this.unseen} new)` : "Jump to latest";
		const n = this.model.dropped;
		this.els.note.hidden = n === 0;
		this.els.note.textContent = n ? `Showing the latest ${this.model.count} lines. The ${n === 1 ? "earlier line is" : `${n} earlier lines are`} still in the recording.` : "";
	}
}
