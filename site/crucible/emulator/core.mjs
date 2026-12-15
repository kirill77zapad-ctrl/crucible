// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// One emulated radio: the WebAssembly module tools/crucible_emulator.py builds (emu.c), with the little of WASI its C
// library asks for. No page here, so fuzz.mjs runs the same code under Node.

export class Radio {
	static async load(bytes) {
		const r = new Radio();
		let mem;
		const view = () => new DataView(mem.buffer);
		const zero = (...ptrs) => { for (const p of ptrs) view().setUint32(p, 0, true); return 0; };
		const wasi = {
			proc_exit: (code) => { throw new Error(`the simulator exited (${code})`); },
			environ_sizes_get: zero, args_sizes_get: zero,
			environ_get: () => 0, args_get: () => 0,
			clock_time_get: (_id, _precision, out) => { view().setBigUint64(out, 0n, true); return 0; },
			fd_write: (_fd, iov, n, out) => {
				let len = 0;
				for (let i = 0; i < n; i++) len += view().getUint32(iov + 8 * i + 4, true);
				view().setUint32(out, len, true);
				return 0;
			},
			random_get: (p, n) => { new Uint8Array(mem.buffer, p, n).fill(0); return 0; },
		};
		// Anything else (files): not here. 8 is WASI's "bad file descriptor", which ends a search for directories too
		const module = await WebAssembly.compile(bytes);
		const imports = { wasi_snapshot_preview1: {} };
		for (const i of WebAssembly.Module.imports(module))
			imports[i.module][i.name] = wasi[i.name] ?? (() => 8);
		const inst = await WebAssembly.instantiate(module, imports);
		r.x = inst.exports;
		mem = r.x.memory;
		r.x._initialize();
		r.restart();
		return r;
	}

	restart() {
		if (!this.x.emu_start()) throw new Error(`power on: ${this.text()}`);
		this.width = this.x.emu_width();
		this.height = this.x.emu_height();
	}

	text() {
		const m = new Uint8Array(this.x.memory.buffer, this.x.emu_text(), this.x.emu_text_size());
		return new TextDecoder().decode(m.subarray(0, m.indexOf(0)));
	}

	// Runs simulator script tokens (tests/host/sim/ui_sim.c). Null, or why one of them did nothing
	run(script) {
		const b = new TextEncoder().encode(script + '\0');
		if (b.length > this.x.emu_text_size()) throw new Error('script too long');
		new Uint8Array(this.x.memory.buffer).set(b, this.x.emu_text());
		return this.x.emu_run() ? null : this.text();
	}

	wait(ms) { return this.run(`wait:${Math.round(ms)}`); }

	// The panel, RGBA
	screen() {
		const p = this.x.emu_screen();
		return new Uint8ClampedArray(this.x.memory.buffer, p, this.width * this.height * 4);
	}
}
