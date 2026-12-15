// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// The AnyRoad (TYT / Baofeng STM32) DFU bootloader over WebUSB. Protocol: docs/spec/hardware-dm1701.md 15.1-15.3, as
// tools/rfoundry/rfoundry/dfu.py drives it: only the plan's sectors are erased and written, each 1024-byte block
// XORed with the model key (every sector starts a multiple of 1024 bytes after the application base, so each block
// starts at key index 0). The bootloader can't read flash back (the radios are at read protection level 1).

import { BLOCK, FIRST_BLOCK } from "./plan.js";
import * as protect from "./protect.js";
import { hex, le32, sha256, sleep } from "./bytes.js";

export const KEY_LEN = 1024;
export const EXIT_ADDR = 0x08000000;
const DNLOAD = 1, GETSTATUS = 3, CLRSTATUS = 4, ABORT = 6;
const ST_IDLE = 2, ST_DNBUSY = 4, ST_DNIDLE = 5, ST_ERROR = 10;
const STATE_NAMES = ["appIDLE", "appDETACH", "dfuIDLE", "dfuDNLOAD-SYNC", "dfuDNBUSY", "dfuDNLOAD-IDLE",
	"dfuMANIFEST-SYNC", "dfuMANIFEST", "dfuMANIFEST-WAIT-RESET", "dfuUPLOAD-IDLE", "dfuERROR"];

export class DfuError extends Error {}

export async function checkKey(key, board) {
	if (key.length !== KEY_LEN) throw new DfuError(`the key is ${key.length} bytes, expected ${KEY_LEN}`);
	if (await sha256(key) !== board.key_sha256) throw new DfuError(`this is not the ${board.name} bootloader key`);
	return key;
}

export function xorBlock(block, key) {
	const out = new Uint8Array(block.length);
	for (let i = 0; i < block.length; i++) out[i] = block[i] ^ key[i];
	return out;
}

// A transport has: out(request, value, data?) and in(request, length, value = 0) -> Uint8Array, both class requests on
// the DFU interface. WebUsbTransport is the real one; fake.js has a simulated bootloader.
export class Dfu {
	constructor(transport, { log = () => {}, wait = sleep } = {}) {
		this.t = transport;
		this.log = log;
		this.wait = wait;
	}

	async getStatus() {
		const r = await this.t.in(GETSTATUS, 6);
		if (r.length !== 6) throw new DfuError(`short GETSTATUS reply (${r.length} bytes)`);
		return { status: r[0], pollMs: r[1] | (r[2] << 8) | (r[3] << 16), state: r[4] };
	}

	async waitIdle() {
		let st;
		for (let attempt = 0; attempt < 20; attempt++) {
			st = await this.getStatus();
			if (st.state === ST_IDLE) return;
			await this.t.out(attempt < 10 ? CLRSTATUS : ABORT, 0);
		}
		throw new DfuError(`the bootloader stays in state ${STATE_NAMES[st.state] || st.state}, not dfuIDLE: power-cycle the radio into the bootloader and try again`);
	}

	async waitDone(what) {
		for (let i = 0; i < 4000; i++) {
			const st = await this.getStatus();
			if (st.state === ST_ERROR || st.status !== 0) throw new DfuError(`${what} failed: status ${st.status}, state ${STATE_NAMES[st.state] || st.state}`);
			if (st.state === ST_DNIDLE) return;
			if (st.state !== ST_DNBUSY) throw new DfuError(`${what}: unexpected state ${STATE_NAMES[st.state] || st.state}`);
			await this.wait(Math.max(st.pollMs, 1));
		}
		throw new DfuError(`${what}: the bootloader stayed busy`);
	}

	async vendor(b0, b1) {
		await this.t.out(DNLOAD, 0, new Uint8Array([b0, b1]));
		await this.getStatus();
		await this.wait(100);
		await this.getStatus();
		await this.waitIdle();
	}

	async command(cmd, addr, what) {
		const data = new Uint8Array(5);
		data[0] = cmd;
		data.set(le32(addr), 1);
		await this.t.out(DNLOAD, 0, data);
		await this.waitDone(what);
	}

	// Erase the plan's sectors (in the bootloader's order), write each, exit (the radio restarts). A codec move erases the
	// application's first sector first and writes it last (plan.js writeOrder): a move cut short leaves no application
	// to start. programMode: this
	// bootloader session already took 91 01 (a backup read its SPI flash, origbackup.js); the bootloader takes 91 01 only
	// once, so the write starts at 91 31
	async run(plan, key, progress = () => {}, { programMode = false } = {}) {
		const base = plan.board.app_base;
		// checked before the erase: every block is XORed with it, so a missing key would stop at the first block with
		// the application area already erased
		if (!key || key.length !== KEY_LEN) throw new DfuError(`no bootloader key for ${plan.board.name || "this radio"}`);
		// makePlan refuses or carves these; a plan built another way is checked again before anything is sent
		for (const s of plan.erase) protect.check(plan.board.protect, "progmem", s.addr - plan.board.rom_base, s.addr + s.size - plan.board.rom_base, "erase");
		for (const st of plan.writes) if ((st.sector.addr - base) % KEY_LEN) throw new DfuError(`sector ${hex(st.sector.addr)} is not key-aligned`);
		await this.waitIdle();
		if (!programMode) await this.vendor(0x91, 0x01);
		await this.vendor(0x91, 0x31);
		for (const s of plan.eraseOrder) {
			this.log(`erase sector ${s.index} at ${hex(s.addr)}`);
			await this.command(0x41, s.addr, `erase ${hex(s.addr)}`);
		}
		const total = plan.totalBlocks;
		let done = 0;
		for (const st of plan.writeOrder) {
			const addr = st.sector.addr;
			this.log(`write sector ${st.sector.index}: ${st.blocks.length} blocks`);
			await this.command(0x21, addr, `set address ${hex(addr)}`);
			for (const [num, blk] of st.blocks) {
				if (blk.length !== BLOCK) throw new DfuError(`block of ${blk.length} bytes`);
				await this.t.out(DNLOAD, num, xorBlock(blk, key));
				await this.waitDone(`block ${num} at ${hex(addr + (num - FIRST_BLOCK) * BLOCK)}`);
				progress(++done, total);
			}
		}
		await this.command(0x21, EXIT_ADDR, `set address ${hex(EXIT_ADDR)}`);
		await this.t.out(DNLOAD, 0);
		try { await this.getStatus(); } catch (e) { /* the radio restarts; it may not answer */ }
	}
}

// ---------------------------------------------------------------------------------------------------------------
// WebUSB

// The original firmware and loader share USB IDs. Only alt 0 on the claimed DFU interface can establish the
// mode. A secondary SPI layout (or an interface of another class) tells us nothing about what a class write will do.
const BOOT_AREA = 0xC000;
const UNIT = { K: 1024, M: 1024 * 1024 };
const normalSpace = (name) => (name || "").trim().replace(/\s+/g, " ");

export function dfuRegion(name) {
	const m = /^@[^/]+\/0x([0-9a-f]{8})\/([^/]+)$/i.exec(normalSpace(name));
	if (!m) return null;
	let bytes = 0;
	for (const sector of m[2].split(",")) {
		const size = /^([0-9]{1,2})\*([0-9]{1,3})\s*([BKM]?)[a-g]$/i.exec(sector.trim());
		if (!size || !Number(size[1]) || !Number(size[2])) return null;
		bytes += Number(size[1]) * Number(size[2]) * (UNIT[size[3].toUpperCase()] || 1);
	}
	return [parseInt(m[1], 16), bytes];
}

export function dfuMode(primary, board) {
	const name = normalSpace(primary);
	if (!name) return null;
	if (name === normalSpace(board.original_version?.interface)) return "original";
	const region = /^@Internal Flash \//i.test(name) ? dfuRegion(name) : null;
	if (region && region[0] === board.rom_base && region[1] <= BOOT_AREA) return "original";
	if (board.dfu_layout) return name === normalSpace(board.dfu_layout) ? "bootloader" : null;
	// AnyRoad boards without a recorded exact layout still need internal flash spanning the application. A geometry
	// match establishes mode only. It cannot tell models using the same bootloader apart.
	if (region && [board.rom_base, board.app_base].includes(region[0]) && region[0] + region[1] === board.flash_end) return "bootloader";
	return null;
}

export class NormalModeError extends DfuError {
	constructor(layout) {
		super(`the radio is switched on normally, not in its bootloader (layout ${layout})`);
		this.name = "NormalModeError";
		this.layout = layout;
	}
}

export const usbSupported = () => typeof navigator !== "undefined" && "usb" in navigator;

// A WebUSB call the radio never answers waits forever, and the page with it (#446). rfoundry gives each control transfer
// 5 s (dfu.py), a sector erase included; twice that with no reply is a lost connection. errorText reads the "USB
// transfer" prefix as one
export const USB_TIMEOUT_MS = 10000;
function timed(promise, what, ms) {
	let timer;
	const late = new Promise((_, reject) => {
		timer = setTimeout(() => reject(new DfuError(`USB transfer timeout: no reply to ${what} in ${ms / 1000} s`)), ms);
	});
	return Promise.race([promise, late]).finally(() => clearTimeout(timer));
}

async function descriptor(device, value, index, len, timeoutMs) {
	const r = await timed(device.controlTransferIn({ requestType: "standard", recipient: "device", request: 6, value, index }, len),
		value >> 8 === 2 ? "configuration descriptor" : "string descriptor", timeoutMs);
	if (r.status !== "ok" || !r.data) throw new DfuError(`USB transfer ${r.status}`);
	return new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength);
}

async function readString(device, index, timeoutMs) {
	try {
		const b = await descriptor(device, 0x0300 | index, 0x0409, 255, timeoutMs);
		if (b[0] < 4 || b[0] > b.length || b[0] % 2 || b[1] !== 3) return null;
		return new TextDecoder("utf-16le", { fatal: true }).decode(b.subarray(2, b[0]));
	} catch (e) {
		return null;
	}
}

// Some hosts omit interfaceName until claim, or leave it blank entirely. Use the selected configuration's
// iInterface for the DFU interface and alternate only. Classification uses standard requests exclusively.
async function primaryName(device, intf, timeoutMs) {
	const configuration = device.configuration;
	const i = configuration.interfaces.find((entry) => entry.interfaceNumber === intf);
	const primary = i.alternates.find((alt) => (alt.alternateSetting ?? 0) === 0 && isDfu(alt));
	if (primary?.interfaceName) return primary.interfaceName;
	const n = device.configurations?.findIndex((c) => c.configurationValue === configuration.configurationValue) ?? 0;
	if (n < 0) return null;
	try {
		const value = 0x0200 | n;
		const head = await descriptor(device, value, 0, 9, timeoutMs);
		const valid = (d) => d.length >= 9 && d[0] === 9 && d[1] === 2 && d[5] === (configuration.configurationValue ?? 1);
		if (!valid(head)) return null;
		const len = head[2] | (head[3] << 8);
		if (len < 9 || len > 4096) return null;
		const d = await descriptor(device, value, 0, len, timeoutMs);
		if (!valid(d) || d.length !== len || d[2] !== head[2] || d[3] !== head[3]) return null;
		let index = 0, seen = false;
		for (let o = 9; o < len; o += d[o]) {
			if (d[o] < 2 || o + d[o] > len) return null;
			if (d[o + 1] !== 4) continue;
			if (d[o] < 9) return null;
			if (d[o + 2] !== intf || d[o + 3] !== 0) continue;
			if (seen || d[o + 5] !== 0xFE || d[o + 6] !== 0x01) return null;
			seen = true;
			index = d[o + 8];
		}
		return index ? await readString(device, index, timeoutMs) : null;
	} catch (e) {
		return null;
	}
}

const isDfu = (alt) => alt.interfaceClass === 0xFE && alt.interfaceSubclass === 0x01;

export class UnknownDfuModeError extends DfuError {}

export class WebUsbTransport {
	constructor(device, intf, timeoutMs, primary, mode) {
		this.device = device;
		this.intf = intf;
		this.timeoutMs = timeoutMs;
		this.primary = primary;
		this.mode = mode;
	}

	static async request(board, opts) {
		const [vendorId, productId] = board.dfu_ids;
		const device = await navigator.usb.requestDevice({ filters: [{ vendorId, productId }] });
		return WebUsbTransport.open(device, board, opts);
	}

	// Original version and backup may open stock firmware. Callers still check the fingerprint before sending
	// any class request. Every ordinary install, update and restore needs positive loader evidence.
	static async open(device, board = null, { originalRead = false, timeoutMs = USB_TIMEOUT_MS } = {}) {
		if (board && (device.vendorId !== board.dfu_ids[0] || device.productId !== board.dfu_ids[1]))
			throw new UnknownDfuModeError("USB identifiers do not match the selected radio");
		await timed(device.open(), "open", timeoutMs);
		try {
			if (device.configuration === null) await timed(device.selectConfiguration(1), "select configuration", timeoutMs);
			const dfu = device.configuration.interfaces.filter((i) => i.alternates.some((alt) => isDfu(alt) && (alt.alternateSetting ?? 0) === 0));
			if (dfu.length !== 1) throw new DfuError("the device has no single DFU interface with alternate 0");
			const intf = dfu[0].interfaceNumber;
			let primary = await primaryName(device, intf, timeoutMs);
			let mode = board ? dfuMode(primary, board) : null;
			if (mode === "original" && !originalRead) throw new NormalModeError(primary);
			try {
				await timed(device.claimInterface(intf), "claim interface", timeoutMs);
			} catch (e) {
				if (e instanceof DfuError) throw e;
				throw new DfuError(`cannot open the bootloader (${e.message}). Close other programs that use the radio.`);
			}
			if (!primary) {
				primary = await primaryName(device, intf, timeoutMs);
				mode = board ? dfuMode(primary, board) : null;
			}
			if (board && !originalRead) {
				if (mode === "original") throw new NormalModeError(primary);
				if (mode !== "bootloader") throw new UnknownDfuModeError("USB descriptors did not identify update mode");
			}
			// The evidence above describes alternate 0. Ensure class requests will reach that same alternate.
			if (device.configuration.interfaces.find((i) => i.interfaceNumber === intf).alternate?.alternateSetting)
				await timed(device.selectAlternateInterface(intf, 0), "select DFU alternate", timeoutMs);
			return new WebUsbTransport(device, intf, timeoutMs, primary, mode);
		} catch (e) {
			try { await timed(device.close(), "close", timeoutMs); } catch (closeError) { /* gone */ }
			throw e;
		}
	}

	async out(request, value, data) {
		const r = await timed(this.device.controlTransferOut({ requestType: "class", recipient: "interface", request, value, index: this.intf },
			data || new Uint8Array(0)), `request ${request}`, this.timeoutMs);
		if (r.status !== "ok") throw new DfuError(`USB transfer ${r.status}`);
		return r.bytesWritten;
	}

	async in(request, length, value = 0) {
		const r = await timed(this.device.controlTransferIn({ requestType: "class", recipient: "interface", request, value, index: this.intf }, length),
			`request ${request}`, this.timeoutMs);
		if (r.status !== "ok") throw new DfuError(`USB transfer ${r.status}`);
		return new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength);
	}

	stringDescriptor(index) {
		return readString(this.device, index, this.timeoutMs);
	}

	async fingerprint() {
		const d = this.device;
		return { string1: await this.stringDescriptor(1), manufacturer: d.manufacturerName, product: d.productName,
			serial: d.serialNumber, version: `${d.deviceVersionMajor}.${d.deviceVersionMinor}.${d.deviceVersionSubminor}`, primary: this.primary };
	}

	async close() {
		try { await timed(this.device.close(), "close", this.timeoutMs); } catch (e) { /* already gone: the radio restarted */ }
	}
}
