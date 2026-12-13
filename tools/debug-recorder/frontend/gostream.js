// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The byte stream link.js's Link reads (site/static/js/flasher/link.js: buf, clear, take, write, close), over the
// native serial bridge instead of Web Serial. Go owns the port: it sends what it reads as numbered chunks and writes
// only frames its guard allows (internal/guard). Chunks can arrive out of order (a large event is fetched by
// reference), so they are put back in order by number.

import { concat, fromHex, toHex } from "./shared/flasher/bytes.js";

// The receive buffer never holds more than this: a radio that keeps sending what nobody asked for can't grow it
const BUF_MAX = 65536;
// Chunks held back waiting for a missing one; past this the missing one is given up
const PENDING_MAX = 64;

export class GoStream {
	// api: { send(hex) -> Promise, disconnect() -> Promise }
	constructor(api) {
		this.api = api;
		this.buf = new Uint8Array(0);
		this.lost = false;
		this.reason = "";
		this.closed = false;
		this.next = 0;
		this.pending = new Map();
		this.received = 0;
		this.overflow = 0;
	}

	// One chunk from Go: { n, hex }
	chunk({ n, hex }) {
		if (n < this.next) return;
		this.pending.set(n, fromHex(hex));
		if (this.pending.size > PENDING_MAX) this.next = Math.min(...this.pending.keys());
		while (this.pending.has(this.next)) {
			this.push(this.pending.get(this.next));
			this.pending.delete(this.next);
			this.next++;
		}
	}

	push(bytes) {
		this.received += bytes.length;
		this.buf = concat(this.buf, bytes);
		if (this.buf.length > BUF_MAX) {
			this.overflow += this.buf.length - BUF_MAX;
			this.buf = this.buf.slice(this.buf.length - BUF_MAX);
		}
	}

	// Go said the port closed
	end(reason) {
		this.lost = true;
		this.reason = reason || "the port closed";
	}

	clear() { this.buf = new Uint8Array(0); }

	take(n) {
		const out = this.buf.slice(0, n);
		this.buf = this.buf.slice(n);
		return out;
	}

	async write(data) {
		if (this.lost || this.closed) throw new Error(this.reason || "the port is closed");
		await this.api.send(toHex(data));
	}

	async close() {
		this.closed = true;
		await this.api.disconnect();
	}
}
