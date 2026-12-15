// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Adaptive encoder input level for digital voice, revision 3 (CONFIG_TX_AGC2): a persistent speech gain kept apart
// from a fast peak limiter, so a soft talker is brought up within the first second and a pop, click or breath doesn't
// hold the gain down afterwards. It replaces tx_level_process's adaptive branch (a TX level target set) and nothing
// else: the manual gain (target Off) still goes through tx_level_process. One call per 160-sample block after
// dc_block. Integer only, no int64. Levels are dB x10 relative to 32768 (tx_level_db10).
//
// Tuned and verified in simulation on one radio's DMR encoder input (codec ADC at 5 dB, +18 dB PCM gain, the mic's DC
// removed; the feature matrix names the radio), revision 2 of the 2026-12-14 study: the parameters and the order
// below are that study's, bit for bit (its replay checked this file against its own model on every stimulus).
// Revision 3 is revision 2 plus HF hold (the de-esser study of the same day, its HF2): a sibilant never lowers S, so
// the gain doesn't climb during an S at the start of an over. The DMR path has positive listening feedback without
// a confirmed build identifier; the expanded mode paths have simulation evidence only.
//
//   speech level S   what the talker's loud blocks measure. Gain = target - S, within MIN..MAX.
//   jump             a block more than JUMP over S cuts the gain at once (S = L). If jumps stay rare (fewer than
//                    HOLD net blocks) the old S comes back when the episode ends: a pop, click or breath is undone.
//                    A committed cut must be confirmed by a speech block within CONF_DB of S within CONF blocks,
//                    or it is undone: a cut never sticks without speech to back it.
//   low frequency    a block whose first-difference power is LF under its power (thump, handling, blast) never
//                    moves S: the limiter alone handles it.
//   HF hold          a block whose first-difference power is over its power (more than HF: a sibilant, /s/ or /sh/)
//                    never releases S and uses no acquisition block. It still counts as speech for the peak, the
//                    confirmation and a rise of S.
//   release          S falls RELEASE a speech block; ACQ for the first ACQ_BLOCKS speech blocks of an over; FAST when
//                    even the recent speech peak (decays PK_DECAY a speech block) is FAST_GAP under S.
//   noise            minimum of block levels over 8 x 10 blocks (1.6 s) + 1.5 dB. A block is speech only over
//                    FLOOR and over noise + SNR. Lift above the manual gain stops where noise would pass NOISE_OUT.
//   limiter          its own factor: cut at once so the block peak stays under TX_LEVEL_CEILING, back LIM_RISE a block.
//   RMS cap          every block's RMS out is at most target + RMS_CAP (no state: the next block ramps back from it),
//                    so a pop or click left to the limiter never comes out louder than speech.
//   over start       always from the manual gain and an empty noise window: nothing is kept across overs.
#ifndef RFOUNDRY_TX_AGC2_H
#define RFOUNDRY_TX_AGC2_H
#include <stdint.h>
#include <stdbool.h>
#include "dsp/tx_level.h"

#define TX_AGC2_N		160	// samples a block (20 ms at 8 kHz)
#define TX_AGC2_FLOOR		(-640)	// -64 dBFS: blocks under this are never speech
#define TX_AGC2_SNR		45	// 4.5 dB over the noise estimate
#define TX_AGC2_NOISE_OUT	(-350)	// lift above manual stops where noise would reach -35 dBFS
#define TX_AGC2_MAX		330	// +33 dB
#define TX_AGC2_MIN		(-240)	// -24 dB
#define TX_AGC2_ATT		30	// 3 dB a block toward a louder (non-jump) block
#define TX_AGC2_RELEASE		3	// 0.3 dB a speech block
#define TX_AGC2_ACQ		30	// 3 dB a speech block ...
#define TX_AGC2_ACQ_BLOCKS	30	// ... for the first 30 speech blocks of an over
#define TX_AGC2_JUMP		40	// 4 dB over S is a jump
#define TX_AGC2_JUMP_CUT	400	// a jump moves S up to 40 dB in one block
#define TX_AGC2_HOLD		3	// net jump blocks (Q2 counter, decays 1/4 a block) before a jump commits
#define TX_AGC2_LIM_RISE_Q8	512u	// limiter back +6 dB a block
#define TX_AGC2_GS_RISE		70	// applied speech gain rises at most 7 dB a block (ramped through the block)
#define TX_AGC2_PK_DECAY	18	// recent speech peak decays 1.8 dB a speech block
#define TX_AGC2_FAST_GAP	120	// peak 12 dB under S: fast release
#define TX_AGC2_FAST		24	// 2.4 dB a speech block
#define TX_AGC2_LF		(-190)	// first difference 19 dB under the block: low frequency
#define TX_AGC2_HF		0	// first difference over the block: high frequency (a sibilant)
#define TX_AGC2_CONF		10	// a committed cut must be confirmed within 10 blocks (200 ms) ...
#define TX_AGC2_CONF_DB		40	// ... by a speech block within 4 dB of S
#define TX_AGC2_RMS_CAP		20	// block RMS out at most target + 2 dB

typedef struct {
	int32_t s, s_before, s_ref, pk;	// dB x10
	int gdb, hot, ep_len, conf_left, acq_left;
	uint32_t gl_q16, g_q16;
	int16_t sub_min[8], cur_min, last_x;
	uint8_t sub_n, sub_i, sub_fill;
	// telemetry of the current over (the debug link): never read by the algorithm
	uint32_t limited;	// blocks the peak limiter cut
	uint32_t capped;	// blocks the RMS cap cut
	uint32_t held;		// speech blocks HF hold kept from releasing S
} tx_agc2_t;

// 2^(e/65536), e in Q16; 17-entry table with linear interpolation (max error about 0.003 dB)
static inline uint32_t tx_agc2_exp2(int32_t e)
{
	static const uint32_t t[17] = { 65536, 68438, 71468, 74632, 77936, 81386, 84990, 88752, 92682, 96785, 101070,
		105545, 110218, 115098, 120194, 125515, 131072 };
	int32_t ip = e >> 16;
	uint32_t fr = (uint32_t)e & 0xFFFFu, i = fr >> 12, f = fr & 0xFFFu;
	uint32_t v = t[i] + (((t[i + 1] - t[i]) * f) >> 12);
	if (ip >= 0) return ip > 14 ? 0xFFFFFFFFu : v << ip;
	return -ip > 31 ? 0u : v >> -ip;
}

// A gain of db10 tenths of a dB, Q16 (2177/2 is 65536 log2(10) / 200, rounded)
static inline uint32_t tx_agc2_q16(int32_t db10) { return tx_agc2_exp2((db10 * 2177) / 2); }

// The level of an RMS target (relative to 32768), dB x10: 1036 (-30 dBFS) is -300
static inline int32_t tx_agc2_target_db10(uint16_t target_rms)
{
	return tx_level_db10((uint32_t)target_rms * target_rms);
}

// A Q8 manual gain in dB x10 (256 is 0): its square as a power relative to 32768, plus 20 log10(128) = 42.1 dB.
// 2033 (+18 dB) is 180
static inline int32_t tx_agc2_q8_db10(uint16_t gain_q8)
{
	return gain_q8 == 0 ? TX_AGC2_MIN : tx_level_db10((uint32_t)gain_q8 * gain_q8) + 421;
}

static inline int16_t tx_agc2_noise(const tx_agc2_t *a)
{
	int16_t m = a->cur_min;
	for (unsigned i = 0; i < a->sub_fill; i++) if (a->sub_min[i] < m) m = a->sub_min[i];
	return m;
}

// Start of a transmission. manual_db10: the manual gain, the starting gain of every over.
static inline void tx_agc2_reset(tx_agc2_t *a, int32_t target_db10, int32_t manual_db10)
{
	a->s = target_db10 - manual_db10;
	a->gdb = target_db10 - a->s;
	a->g_q16 = tx_agc2_q16(a->gdb);
	a->gl_q16 = TX_LEVEL_UNITY;
	a->hot = a->ep_len = a->conf_left = 0;
	a->last_x = 0;
	a->pk = -960;	// no recent speech: a soft start releases fast from its first block
	a->acq_left = TX_AGC2_ACQ_BLOCKS;
	a->sub_n = a->sub_i = a->sub_fill = 0;
	a->cur_min = 32767;
	a->limited = a->capped = a->held = 0;
}

// in: dc-blocked PCM, TX_AGC2_N samples; out may alias in. target_rms (nonzero) and target_db10 name the same level
// (tx_agc2_target_db10). Returns the gain applied at the block end (Q16); the output peak goes to *peak if given.
static inline uint32_t tx_agc2_process(tx_agc2_t *a, const int16_t *in, int16_t *out, int32_t target_db10,
				       int32_t manual_db10, uint16_t target_rms, uint16_t *peak)
{
	const unsigned n = TX_AGC2_N;
	tx_level_meter_t m = tx_level_measure(in, n, true);
	int L = tx_level_db10(m.power);
	// low-frequency test: first-difference power against the block power
	uint32_t dh = 0, dl = 0;
	int32_t p = a->last_x;
	for (unsigned i = 0; i < n; i++) {
		int32_t d = in[i] - p;
		p = in[i];
		if (d > 32767) d = 32767;
		if (d < -32767) d = -32767;
		uint32_t sq = (uint32_t)(d * d);
		dh += sq >> 8;
		dl += sq & 255u;
	}
	uint32_t dpow = (dh / n) * 256u + ((dh % n) * 256u + dl) / n;
	int dd = tx_level_db10(dpow) - L;	// both within -960..+60: no overflow
	bool lf = m.power != 0 && dd < TX_AGC2_LF;
	bool hf = m.power != 0 && dd > TX_AGC2_HF;
	a->last_x = in[n - 1];
	// noise: minimum statistics
	if (L < a->cur_min) a->cur_min = (int16_t)L;
	if (++a->sub_n == 10) {
		a->sub_min[a->sub_i] = a->cur_min;
		a->sub_i = (uint8_t)((a->sub_i + 1u) & 7u);
		if (a->sub_fill < 8) a->sub_fill++;
		a->sub_n = 0;
		a->cur_min = 32767;
	}
	int nz = tx_agc2_noise(a) + 15;
	bool speech = L >= TX_AGC2_FLOOR && L >= nz + TX_AGC2_SNR;
	bool jump = speech && L > a->s + TX_AGC2_JUMP;
	if (jump) {
		if (a->ep_len == 0) a->s_before = a->s;
		a->ep_len++;
		if (!lf) {
			if (a->hot < 8 * TX_AGC2_HOLD + 8) a->hot += 4;
			int d = L - a->s;	// provisional cut, at once (bounded to 40 dB a block)
			a->s += d < TX_AGC2_JUMP_CUT ? d : TX_AGC2_JUMP_CUT;
		}
	} else {
		if (a->ep_len > 0) {
			if (a->hot <= 4 * TX_AGC2_HOLD) a->s = a->s_before;	// rare jumps: a transient, undone
			else {
				if (a->conf_left == 0) a->s_ref = a->s_before;
				a->conf_left = TX_AGC2_CONF;
			}
			a->ep_len = 0;
		}
		if (a->hot > 0) a->hot--;
		if (speech && !(lf && L > a->s)) {
			a->pk -= TX_AGC2_PK_DECAY;
			if (L > a->pk) a->pk = L;
			if (a->conf_left && L >= a->s - TX_AGC2_CONF_DB) a->conf_left = 0;
			if (L > a->s) {
				int d = L - a->s;
				a->s += d < TX_AGC2_ATT ? d : TX_AGC2_ATT;
			} else if (!hf) {
				int r = a->acq_left > 0 ? TX_AGC2_ACQ : TX_AGC2_RELEASE;
				if (a->pk < a->s - TX_AGC2_FAST_GAP && TX_AGC2_FAST > r) r = TX_AGC2_FAST;
				int d = a->s - L;
				a->s -= d < r ? d : r;
			} else {
				a->held++;	// a sibilant: S stays, the gain is not raised for an S
			}
			if (a->acq_left > 0 && !hf) a->acq_left--;
		}
	}
	if (a->conf_left && !jump && --a->conf_left == 0 && a->s_ref < a->s) a->s = a->s_ref;	// unconfirmed: undone
	int gdb = target_db10 - a->s;
	if (gdb > TX_AGC2_MAX) { gdb = TX_AGC2_MAX; a->s = target_db10 - gdb; }
	if (gdb < TX_AGC2_MIN) { gdb = TX_AGC2_MIN; a->s = target_db10 - gdb; }
	int cap = TX_AGC2_NOISE_OUT - nz;
	if (cap < manual_db10) cap = manual_db10;
	if (gdb > cap) gdb = cap;
	if (gdb > a->gdb + TX_AGC2_GS_RISE) gdb = a->gdb + TX_AGC2_GS_RISE;
	a->gdb = gdb;
	uint32_t gs = tx_agc2_q16(gdb);
	uint32_t gl = (a->gl_q16 * TX_AGC2_LIM_RISE_Q8) >> 8;
	if (gl > TX_LEVEL_UNITY) gl = TX_LEVEL_UNITY;
	uint32_t gain = gl >= TX_LEVEL_UNITY ? gs : ((gs >> 4) * (gl >> 4)) >> 8;
	if (m.peak != 0) {
		uint32_t allowed = (TX_LEVEL_CEILING * TX_LEVEL_UNITY) / m.peak;
		if (gain > allowed) {
			gain = allowed;
			gl = (allowed << 8) / (gs >> 8 ? gs >> 8 : 1u);
			if (gl > TX_LEVEL_UNITY) gl = TX_LEVEL_UNITY;
			a->limited++;
		}
	}
	if (m.power != 0) {
		// target_rms is at most 32767 and the factor about 82,500 (+2 dB), so the product fits 32 bits
		uint32_t rcap = ((uint32_t)target_rms * tx_agc2_q16(TX_AGC2_RMS_CAP)) / tx_level_sqrt(m.power);
		if (gain > rcap) {
			gain = rcap;	// this block only: gl and S are not touched
			a->capped++;
		}
	}
	a->gl_q16 = gl;
	uint32_t prev = a->g_q16;
	a->g_q16 = gain;
	// as tx_level_process: a falling gain applies to the whole block, a rising one ramps; every ramp value is at most
	// the block's allowed gain, so no sample passes the ceiling and the signed product fits int32_t
	uint32_t start = prev < gain ? prev : gain, span = gain - start;
	uint16_t pk = 0;
	for (unsigned i = 0; i < n; i++) {
		uint32_t ramp = start + span * (i + 1u) / n;
		int32_t v = (int32_t)in[i] * (int32_t)ramp / (int32_t)TX_LEVEL_UNITY;
		uint32_t av = (uint32_t)(v < 0 ? -v : v);
		if (av > pk) pk = (uint16_t)av;
		out[i] = (int16_t)v;
	}
	if (peak != NULL) *peak = pk;
	return gain;
}
#endif
