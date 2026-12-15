// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// A simulated radio's transmit power tuning (DL_CMD_PATUNE, docs/spec/debuglink.md 3.31), for the tests and the
// editor's #sim-patune mode. It keeps the radio's rules: a request over 64 bytes is refused (status 6), ROW holds one
// band's rows until COMMIT, COMMIT stores a whole band or nothing (range, rising rows, the first row at first_min or
// more so the lowest tuned level transmits: factory values count), CLEAR removes every own value. A level that can't
// transmit reads back as none. The values are made up, shaped like a two-band radio's: four rows, five and nine
// points; a test can give its own factory rows ({ factory: [band 0 rows, ...] }). { unused: [band 0 rows, ...] } makes
// rows no level uses, as a radio whose levels on a band come from some rows only: INFO lists them, COMMIT refuses an
// own value there and leaves them out of the rising check. #sim-patune&rows=unused

export const REQ_MAX = 64;
const NONE = 0xFFFF;

const BANDS = [
	{ name: "VHF", hz: [136000000, 145500000, 155000000, 164500000, 174000000], min: 55, max: 218, first_min: 56,
		factory: [[60, 66, 71, 78, 84], [64, 70, 75, 84, 90], [74, 80, 83, 94, 100], [90, 112, 118, 108, 120]] },
	{ name: "UHF", hz: [400000000, 410000000, 420000000, 430000000, 440000000, 450000000, 460000000, 470000000, 480000000],
		min: 28, max: 218, first_min: 29, factory: [[42, 43, 44, 50, 58, 65, 72, 79, 87], [54, 55, 56, 62, 70, 78, 86, 94, 102],
			[72, 73, 74, 83, 93, 101, 109, 114, 119], [92, 95, 98, 103, 109, 116, 123, 128, 133]] },
];
const ROWS = ["5 W", "10 W", "25 W", "40 W"];

// A first band's factory rows from a real radio whose first row is under first_min at 136 and 155 MHz (53, 54 under
// 56): the radio refuses every store of that band until both are raised (u120). #sim-patune&factory=refused
export const REFUSED_FIRST = [[53, 57, 54, 59, 63], [61, 62, 58, 63, 71], [74, 72, 68, 69, 82], [93, 127, 129, 93, 91]];
// The second band's levels from its top row only: its first three rows feed none (#sim-patune&rows=unused)
export const UNUSED_ROWS = [[], [0, 1, 2]];
const LEVELS = 6;
const GUIDE_POINTS = [
	{ hz: 146000000, low: 144000000, high: 148000000 },
	{ hz: 446000000, low: 440000000, high: 450000000 },
	{ hz: 436000000, low: 430000000, high: 439999990 },
];
const GUIDE_BASE = [59, 59, 98, 154, 154];

export class FakePaTune {
	constructor({ ignored = [], fixed = [], factory = [], unused = [], rows = ROWS, unordered = [], guided = false,
		benchMax = 0, levelGuide = false, levelTuneHz = 446000000, levelSlots = null } = {}) {
		if (guided) {
			rows = ["Low", "Mid", "High", "-L", "L", "M", "H", "H+"];
			unordered = [3, 4, 5, 6, 7];
			factory = BANDS.map((b) => [59, 98, 154, ...GUIDE_BASE].map((v) => b.hz.map(() => v)));
		}
		this.fixed = fixed;	// the levels whose drive the rows don't make
		this.rows = rows;
		this.unordered = unordered;
		this.levels = unordered.length || LEVELS;
		this.points = guided ? GUIDE_POINTS : [];
		this.benchMax = guided ? benchMax : 0;
		this.profiles = new Map();
		this.levelGuide = levelGuide;
		this.levelTuneHz = levelTuneHz;
		this.levelProfiles = new Map();
		this.levelSlots = levelSlots ? [
			{ hz: 146000000, drives: [985, 0, 0, 0, 0] },
			levelSlots === "full" ? { hz: 436000000, drives: [640, 0, 0, 0, 0] } : null,
			{ hz: 446000000, drives: [660, 1120, 0, 0, 0] },
		] : null;
		this.levelSlotWrites = 0;
		this.levelTrial = { token: 0, state: 0, end: 0 };
		this.levelRequests = [];
		this.trial = null;
		this.tested = 0;
		this.bands = BANDS.map((b, i) => {
			const f = factory[i] ? factory[i].map((r) => [...r]) : b.factory;
			return { ...b, factory: f, own: f.map((r) => r.map(() => NONE)), ignored: ignored.includes(i), unused: unused[i] || null };
		});
		this.held = null;	// {band, rows: [row values or undefined]}
		this.transmitting = false;
		this.requests = [];	// every request's length, so a test can check none went over REQ_MAX
		this.commits = 0;
		this.clears = 0;
	}

	// A request's payload -> the reply's payload (status byte first)
	answer(p) {
		this.requests.push(p.length);
		if (p.length > REQ_MAX) return [6];
		const op = p[0];
		if (op === 0 && p.length === 1) return [0, ...new TextEncoder().encode(this.info())];
		if (op === 1 && p.length === 2) return p[1] < this.bands.length ? [0, ...this.get(this.bands[p[1]])] : [2];
		if (op === 2 && p.length >= 3) return this.row(p);
		if (op === 3 && p.length === 1) {
			this.held = null;
			if (this.transmitting) return [7];
			for (const b of this.bands) b.own = b.factory.map((r) => r.map(() => NONE));
			this.profiles.clear();
			this.trial = null;
			this.tested = 0;
			this.clears++;
			return [0];
		}
		if (op === 4 && p.length === 2) return this.commit(p[1]);
		if (op >= 5 && op <= 7) return this.guide(p);
		if (this.levelGuide && op >= 8 && op <= 12) return this.levelPractice(p);
		return [2];
	}

	info() {
		let s = this.levelGuide ? "patune.level_guide=1\n" : "";
		if (this.levelGuide && this.levelSlots) s += "patune.level_slots=1\n";
		s += `patune.unit=drive step\npatune.rows=${this.rows.length}\npatune.levels=${this.levels}\npatune.bands=${this.bands.length}\n` +
			`patune.fixed=${this.fixed.join("|")}\n`;
		if (this.unordered.length) s += `patune.unordered=${this.unordered.join("|")}\n`;
		if (this.points.length) s += `patune.guided=${this.points.map((p) => p.hz).join("|")}\n`;
		this.points.forEach((p, i) => { s += `patune.guide.${i}.range=${p.low}|${p.high}\n`; });
		if (this.benchMax) s += `patune.guide.bench_max=${this.benchMax}\n`;
		this.rows.forEach((n, r) => { s += `patune.row.${r}.name=${n}\n`; });
		this.bands.forEach((b, i) => {
			s += `patune.${i}.name=${b.name}\npatune.${i}.points=${b.hz.length}\npatune.${i}.hz=${b.hz.join("|")}\n` +
				`patune.${i}.min=${b.min}\npatune.${i}.max=${b.max}\npatune.${i}.ignored=${b.ignored ? 1 : 0}\n` +
				`patune.${i}.first_min=${b.first_min}\n` + (b.unused ? `patune.${i}.unused=${b.unused.join("|")}\n` : "");
		});
		return s;
	}

	// Simulated keying stays inside this fake peer. With a real radio the firmware waits for physical PTT.
	levelPractice(p) {
		const op = p[0], tunedHz = this.levelTuneHz;
		const trial = this.levelTrial;
		const base = tunedHz < 280e6 ? [965, 1088, 1380, 1692, 2066] : [608, 1088, 1380, 1692, 2066];
		const levels = ["−L", "L", "M", "H", "H+"];
		const previous = this.levelSlots?.find((slot) => slot?.hz === tunedHz)?.drives ||
			this.levelProfiles.get(tunedHz) || base.map(() => 0);
		if (op === 8 && (p.length === 1 || (p.length === 2 && p[1]))) {
			if (trial.end && Date.now() >= trial.end) {
				trial.state = 3;
				trial.end = 0;
			}
			let s = `hz=${tunedHz}\nready=1\nlevels=5\ntrial=${trial.state}\ntoken=${trial.token}\npulse_ms=2000\n`;
			base.forEach((step, i) => {
				s += `level.${i}=${step}|${base[i - 1] || 1}|${base[i + 1] ? base[i + 1] - 1 : step}|${previous[i]}|${levels[i]}\n`;
			});
			return [0, ...new TextEncoder().encode(s)];
		}
		const valid = (step, i) => step === 0 || (step >= (base[i - 1] || 1) && step <= (base[i + 1] ? base[i + 1] - 1 : base[i]));
		if (op === 11 && p.length === 1 && this.levelSlots) {
			const bytes = new Uint8Array(61);
			const v = new DataView(bytes.buffer);
			this.levelSlots.forEach((slot, id) => {
				if (!slot) return;
				v.setUint32(1 + 20 * id, slot.hz, true);
				slot.drives.forEach((drive, i) => v.setUint16(5 + 20 * id + 2 * i, drive, true));
			});
			return bytes;
		}
		if (p.length < 5) return [2];
		const v = new DataView(Uint8Array.from(p).buffer);
		if (op === 12 && p.length === 42 && this.levelSlots && p[1] < this.levelSlots.length) {
			const id = p[1], old = this.levelSlots[id], hz = v.getUint32(2, true);
			const drives = Array.from({ length: 8 }, (_, i) => v.getUint16(10 + 2 * i, true));
			const clear = drives.every((drive) => drive === 0);
			if (hz !== tunedHz || this.transmitting || trial.end || (old?.hz || 0) !== v.getUint32(6, true) ||
			    drives.some((_, i) => (old?.drives[i] || 0) !== v.getUint16(26 + 2 * i, true)) ||
			    this.levelSlots.some((slot, i) => i !== id && slot?.hz === hz) || (clear && old?.hz !== hz)) return [7];
			if (drives.some((value, i) => i < base.length ? !valid(value, i) : value !== 0)) return [2];
			this.levelSlots[id] = clear ? null : { hz, drives: drives.slice(0, base.length) };
			this.levelSlotWrites++;
			return [0];
		}
		if (v.getUint32(1, true) !== tunedHz) return [7];
		if (op === 9 && p.length === 10 && p[5] < levels.length && p[8] && p[9] <= 1) {
			const step = v.getUint16(6, true);
			if (!valid(step, p[5])) return [2];
			this.levelRequests.push({ step, level: p[5], pulse: Boolean(p[9]) });
			if (!step && trial.token === p[8]) this.levelTrial = { token: p[8], state: 4, end: 0 };
			if (step && !trial.end) this.levelTrial = { token: p[8], state: p[9] ? 2 : 1, end: Date.now() + (p[9] ? 2000 : 900) };
			return [0];
		}
		if (op === 10 && p.length === 5 + 4 * base.length) {
			if (trial.end || previous.some((value, i) => value !== v.getUint16(5 + 2 * (i + base.length), true))) return [7];
			const values = base.map((_, i) => v.getUint16(5 + 2 * i, true));
			if (values.some((value, i) => !valid(value, i))) return [2];
			if (values.every((value) => !value)) this.levelProfiles.delete(tunedHz);
			else if (this.levelProfiles.size >= 3 && !this.levelProfiles.has(tunedHz)) return [7];
			else this.levelProfiles.set(tunedHz, values);
			return [0];
		}
		return [2];
	}

	// A test calls this in place of the operator pressing PTT.
	consumeTrial(hz, dmr = false) {
		const trial = this.trial;
		this.trial = null;
		if (trial?.hz !== hz || trial.dmr !== dmr) return 0;
		this.tested = hz;
		return trial.step;
	}

	guide(p) {
		if (!this.points.length) return [4];
		const [op, i] = p, slot = this.points[i];
		if (p.length < 6 || !slot) return [2];
		const v = new DataView(Uint8Array.from(p).buffer);
		const profile = this.profiles.get(i);
		const hz = v.getUint32(2, true) || (op === 5 ? profile?.hz ?? slot.hz : 0);
		const max = hz >= slot.low && hz <= slot.high ? GUIDE_BASE.at(-1) : 0;
		if (op === 5 && p.length === 6) {
			const out = new Uint8Array(8 + 2 * this.levels);
			const w = new DataView(out.buffer);
			w.setUint32(1, hz, true);
			w.setUint16(5, max, true);
			out[7] = (this.tested === hz ? 1 : 0) | (profile?.hz === hz ? 2 : 0);
			(profile?.steps ?? GUIDE_BASE).forEach((step, j) => w.setUint16(8 + 2 * j, max ? step : 0, true));
			return [...out];
		}
		if (op === 6 && p.length === 9 && p[8] <= 1) {
			const step = v.getUint16(6, true);
			this.trial = null;
			this.tested = 0;
			if (!step) return [0];
			if (this.transmitting) return [7];
			const limit = max && !p[8] && this.benchMax ? this.benchMax : max;
			if (step > limit || hz % 10) return [2];
			this.trial = { hz, step, dmr: Boolean(p[8]) };
			return [0];
		}
		if (op === 7 && p.length === 6 + 2 * this.levels) {
			if (this.transmitting) return [7];
			const steps = GUIDE_BASE.map((_, j) => v.getUint16(6 + 2 * j, true));
			if (steps.every((step) => step === 0)) this.profiles.delete(i);
			else {
				if (hz % 10 || steps.some((step, j) => !step || step > max || step < steps[j - 1])) return [2];
				this.profiles.set(i, { hz, steps });
			}
			this.trial = null;
			this.tested = 0;
			return [0];
		}
		return [2];
	}

	// The values in force at a point: own where set (and the band not ignored), else factory
	force(b, r, i) {
		return b.own[r][i] !== NONE && !b.ignored ? b.own[r][i] : b.factory[r][i];
	}

	get(b) {
		const out = [];
		const put = (v) => out.push(v & 0xFF, v >> 8);
		for (const r of b.factory) r.forEach(put);
		for (const r of b.own) r.forEach(put);
		// each level between two rows, as DAC counts (x16): a made-up spread, rising with the rows; the levels on the
		// first row don't transmit where it is under first_min, as a radio's lowest tuned level can't
		const at = [[0, 0], [0, 0.5], [1, 0], [2, 0], [2, 0.6], [3, 0]];
		for (let l = 0; l < this.levels; l++) b.hz.forEach((_, i) => {
			if (this.unordered.length) return put(this.force(b, this.unordered[l], i) * 16);
			// a band with unused rows: each level a part of the top row, the only one in use
			if (b.unused) return put(Math.round(this.force(b, ROWS.length - 1, i) * 16 * (l + 1) / LEVELS));
			const [r, f] = at[l];
			if (r === 0 && this.force(b, 0, i) < b.first_min) return put(NONE);
			const lo = this.force(b, r, i), hi = r + 1 < ROWS.length ? this.force(b, r + 1, i) : lo;
			put(Math.round((lo + (hi - lo) * f) * 16));
		});
		return out;
	}

	row(p) {
		const bi = p[1], r = p[2], b = this.bands[bi];
		if (!b || r >= this.rows.length || p.length !== 3 + 2 * b.hz.length) return [2];
		if (this.held?.band !== bi) this.held = { band: bi, rows: [] };
		this.held.rows[r] = b.hz.map((_, i) => p[3 + 2 * i] | (p[4 + 2 * i] << 8));
		return [0];
	}

	commit(bi) {
		const held = this.held;
		this.held = null;
		const b = this.bands[bi];
		if (!b) return [2];
		if (this.transmitting) return [7];
		if (held?.band !== bi || this.rows.some((_, r) => !held.rows[r])) return [2];
		const v = held.rows;
		const used = (r) => !(b.unused || []).includes(r);
		for (const [r, row] of v.entries()) for (const x of row) if (x !== NONE && (!used(r) || x < b.min || x > b.max)) return [2];
		for (let i = 0; i < b.hz.length; i++) {
			const eff = v.map((row, r) => (row[i] !== NONE ? row[i] : b.factory[r][i]));
			if (used(0) && eff[0] < b.first_min) return [2];
			const inUse = eff.filter((_, r) => used(r) && !this.unordered.includes(r));
			for (let r = 1; r < inUse.length; r++) if (inUse[r] <= inUse[r - 1]) return [2];
		}
		b.own = v.map((row) => [...row]);
		b.ignored = false;
		this.commits++;
		return [0];
	}
}
