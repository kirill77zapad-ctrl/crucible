// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
#ifndef RFOUNDRY_RUMBLE_FILTER_H
#define RFOUNDRY_RUMBLE_FILTER_H

#include <stdint.h>
#include "dsp/fxp.h"

typedef struct {
	int16_t x1, x2, y1, y2;
	uint16_t blend;
	uint8_t low_blocks, hold;
} rumble_filter_t;

static inline void rumble_filter_reset(rumble_filter_t *s)
{
	*s = (rumble_filter_t){ 0 };
}

// Run on a block of 160 samples at 8 kHz after DC removal. Mix based on the preceding blocks so the crossover
// stays continuous without a second PCM buffer. Keep the high-pass history even while the mix is dry.
static inline void rumble_filter_process(rumble_filter_t *s, int16_t *pcm, unsigned n)
{
	unsigned next = s->hold ? (s->blend < 128 ? s->blend + 128u : 256u)
				: (s->blend > 64 ? s->blend - 64u : 0u);
	int32_t mix = (int32_t)s->blend * 256;
	int32_t step = ((int32_t)next - s->blend) * 256 / (int32_t)n;
	uint32_t raw_energy = 0, high_energy = 0;

	for (unsigned i = 0; i < n; i++) {
		int32_t x = pcm[i];
		// Two-pole 180 Hz Butterworth high-pass, Q13 coefficients. The sum fits in int32_t for 16-bit history.
		int32_t acc = 7413 * (x - 2 * s->x1 + s->x2) + 14751 * s->y1 - 6708 * s->y2;
		int32_t y = fxp_sat16(acc / 8192);
		s->x2 = s->x1;
		s->x1 = (int16_t)x;
		s->y2 = s->y1;
		s->y1 = (int16_t)y;
		raw_energy += (uint32_t)(x * x) >> 8;
		high_energy += (uint32_t)(y * y) >> 8;
		mix += step;
		pcm[i] = (int16_t)(x + (y - x) * (mix / 256) / 256);
	}
	s->blend = (uint16_t)next;

	// Leave clean speech alone. Require 120 ms dominated by low frequencies above roughly -42 dBFS,
	// and hold for up to 240 ms so speech syllables over steady rumble don't switch the filter off.
	if (s->hold) s->hold--;
	if (raw_energy > n * 256u && high_energy * 2u < raw_energy) {
		if (s->low_blocks < 6) s->low_blocks++;
		if (s->low_blocks == 6) s->hold = 12;
	} else {
		s->low_blocks = 0;
	}
}
#endif
