// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Selective de-esser for digital voice encoder input (CONFIG_TX_DEESS): one call per 160-sample block after tx_agc2, so the
// leveler can't undo it. Integer only, no int64, no sample buffer and no added delay: the block is filtered twice
// from the same saved filter state, first to measure, then to apply.
//
// Tuned on one split and checked on held-out voices in simulation on one radio's DMR encoder input (the feature matrix
// names the radio): DS1 of the 2026-12-14 de-esser study, its locked settings, bit for bit. The DMR path has positive
// listening feedback without a confirmed build identifier; the expanded mode paths have simulation evidence only.
//
//   split      x = (x - hp) + hp, hp a 2-pole high-pass (Butterworth, 2 kHz). With no cut the block is unchanged,
//              bit for bit
//   detector   a block is cut only when its high band is loud (over target - LVL), dominant (no more than -DOM under
//              the rest of the block), and the block stands NSR over the noise floor
//   cut        min(high band - (target - LVL), high band - rest - DOM, MAXCUT), on the high band only
//   noise      floor = minimum of the block levels, rising NFR a block, set by the first block of the over: a steady
//              fan or hiss, or noise at PTT, never stands over it
//   smoothing  a deeper cut ramps in over the first ATK samples of the block, a shallower one over the whole block,
//              lifting at most REL a block. The output is held inside +-TX_LEVEL_CEILING
//
// Overflow: input is int16. The high-pass accumulator is at most 4799 * 131072 + 2811 * 32768 < 2^30; squares are at
// most 2^30 and are summed as 8-bit halves (160 * 2^22 < 2^32); gains are Q15, so gain * sample is at most 2^30.
#ifndef RFOUNDRY_TX_DEESS_H
#define RFOUNDRY_TX_DEESS_H
#include <stddef.h>
#include <stdint.h>
#include "dsp/tx_level.h"

#define TX_DEESS_N	160	// samples a block (20 ms at 8 kHz)
#define TX_DEESS_B0	4799	// 2.0 kHz Butterworth high-pass, Q14: b = B0 (1, -2, 1), a = (1, -A1, -A2)
#define TX_DEESS_A1	0
#define TX_DEESS_A2	(-2811)
#define TX_DEESS_LVL	180	// high band over target - 18 dB
#define TX_DEESS_DOM	(-30)	// high band at most 3 dB under the rest
#define TX_DEESS_MAXCUT	90	// at most 9 dB
#define TX_DEESS_NSR	60	// block 6 dB over the noise floor
#define TX_DEESS_REL	40	// the cut lifts at most 4 dB a block
#define TX_DEESS_ATK	16	// a deeper cut ramps in over 2 ms
#define TX_DEESS_NFR	3	// the noise floor rises 0.3 dB a block

typedef struct {
	int16_t x1, x2, y1, y2;	// high-pass state
	int16_t nf;		// noise floor of the blocks, dB x10 (INT16_MAX: none yet)
	int16_t cut;		// the cut at the end of the last block, dB x10
	uint16_t g_q15;		// its gain on the high band, Q15
	uint32_t cut_blocks;	// telemetry: blocks with a cut this over (never read by the algorithm)
} tx_deess_t;

// Start of a transmission, and whenever the leveler in front of it starts again
static inline void tx_deess_reset(tx_deess_t *d)
{
	*d = (tx_deess_t){ 0 };
	d->nf = INT16_MAX;	// the first block sets the floor
	d->g_q15 = 32768u;
}

// 10^(-c/200) in Q15 for c = 0..150 dB x10 (a table of whole dB, linear within a dB)
static inline uint16_t tx_deess_gain(int c)
{
	static const uint16_t t[16] = { 32768, 29205, 26029, 23198, 20675, 18427, 16423, 14637, 13045, 11627, 10362,
		9235, 8231, 7336, 6538, 5827 };
	if (c <= 0) return 32768u;
	if (c >= 150) return t[15];
	int i = c / 10, f = c % 10;
	return (uint16_t)(t[i] - ((t[i] - t[i + 1]) * f) / 10);
}

static inline int32_t tx_deess_hp(tx_deess_t *s, int32_t x)
{
	int32_t acc = TX_DEESS_B0 * (x - 2 * s->x1 + s->x2) + TX_DEESS_A1 * s->y1 + TX_DEESS_A2 * s->y2;
	int32_t y = acc / 16384;
	if (y > 32767) y = 32767;
	if (y < -32768) y = -32768;
	s->x2 = s->x1;
	s->x1 = (int16_t)x;
	s->y2 = s->y1;
	s->y1 = (int16_t)y;
	return y;
}

// pcm: the leveler's output, TX_DEESS_N samples, changed in place. target_db10: the leveler's target (dB x10,
// tx_level_db10 of its RMS squared). When the block changes, its new peak goes to *peak if given; else *peak is left.
static inline void tx_deess_process(tx_deess_t *d, int16_t *pcm, int32_t target_db10, uint16_t *peak)
{
	const unsigned n = TX_DEESS_N;
	tx_deess_t f0 = *d;	// the filter state before the block: the apply pass starts from it again
	uint32_t xh = 0, xl = 0, hh = 0, hl = 0;
	for (unsigned i = 0; i < n; i++) {
		int32_t x = pcm[i], h = tx_deess_hp(d, x);
		uint32_t sx = (uint32_t)(x * x), sh = (uint32_t)(h * h);
		xh += sx >> 8;
		xl += sx & 255u;
		hh += sh >> 8;
		hl += sh & 255u;
	}
	uint32_t px = (xh / n) * 256u + ((xh % n) * 256u + xl) / n;
	uint32_t ph = (hh / n) * 256u + ((hh % n) * 256u + hl) / n;
	uint32_t pr = px > ph ? px - ph : 0;
	if (pr < px / 64u) pr = px / 64u;	// the rest, at least -18 dB of the block (the split isn't power-exact)
	int L = tx_level_db10(px), Lh = tx_level_db10(ph), Lr = tx_level_db10(pr);
	if (L < d->nf) d->nf = (int16_t)L;
	else if (d->nf < 0) d->nf = (int16_t)(d->nf + TX_DEESS_NFR);
	int cut = 0;
	if (px != 0 && L >= d->nf + TX_DEESS_NSR) {
		int a = Lh - (int)(target_db10 - TX_DEESS_LVL), b = Lh - Lr - TX_DEESS_DOM;
		cut = a < b ? a : b;
		if (cut > TX_DEESS_MAXCUT) cut = TX_DEESS_MAXCUT;
		if (cut < 0) cut = 0;
	}
	if (cut < d->cut - TX_DEESS_REL) cut = d->cut - TX_DEESS_REL;
	uint16_t g1 = tx_deess_gain(cut), g0 = d->g_q15;
	d->cut = (int16_t)cut;
	d->g_q15 = g1;
	if (cut > 0) d->cut_blocks++;
	if (g0 == 32768u && g1 == 32768u) return;	// nothing to cut: the block stays as it was, bit for bit
	tx_deess_t f1 = *d;
	d->x1 = f0.x1;
	d->x2 = f0.x2;
	d->y1 = f0.y1;
	d->y2 = f0.y2;
	unsigned ramp = g1 < g0 ? TX_DEESS_ATK : n;
	uint16_t pk = 0;
	for (unsigned i = 0; i < n; i++) {
		int32_t x = pcm[i], h = tx_deess_hp(d, x);
		int32_t g = i + 1u >= ramp ? g1 : g0 + ((int32_t)g1 - (int32_t)g0) * (int32_t)(i + 1u) / (int32_t)ramp;
		int32_t y = x + ((g - 32768) * h) / 32768;
		if (y > TX_LEVEL_CEILING) y = TX_LEVEL_CEILING;
		if (y < -TX_LEVEL_CEILING) y = -TX_LEVEL_CEILING;
		pcm[i] = (int16_t)y;
		uint16_t ay = (uint16_t)(y < 0 ? -y : y);
		if (ay > pk) pk = ay;
	}
	d->x1 = f1.x1;
	d->x2 = f1.x2;
	d->y1 = f1.y1;
	d->y2 = f1.y2;
	if (peak != NULL) *peak = pk;
}
#endif
