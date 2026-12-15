// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
#include "ima_adpcm.h"

static const uint16_t step_table[IMA_INDEX_MAX + 1u] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
	118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
	1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
	6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
	32767,
};

static const int8_t index_table[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

void ima_begin(ima_state_t *s, int16_t predictor, uint8_t index)
{
	s->predictor = predictor;
	s->index = index > IMA_INDEX_MAX ? (uint8_t)IMA_INDEX_MAX : index;
}

int16_t ima_decode(ima_state_t *s, uint8_t code)
{
	int32_t step = step_table[s->index];
	// The shift-and-add form every IMA decoder uses: (code + 0.5) * step / 4, without a multiply
	int32_t diff = step >> 3;
	if (code & 4u) {
		diff += step;
	}
	if (code & 2u) {
		diff += step >> 1;
	}
	if (code & 1u) {
		diff += step >> 2;
	}
	int32_t p = s->predictor + ((code & 8u) ? -diff : diff);
	s->predictor = (int16_t)(p > 32767 ? 32767 : p < -32768 ? -32768 : p);
	int32_t i = (int32_t)s->index + index_table[code & 7u];
	s->index = (uint8_t)(i < 0 ? 0 : i > (int32_t)IMA_INDEX_MAX ? (int32_t)IMA_INDEX_MAX : i);
	return s->predictor;
}

void ima_decode_bytes(ima_state_t *s, const uint8_t *in, uint32_t n, int16_t *out)
{
	for (uint32_t i = 0; i < n; i++) {
		*out++ = ima_decode(s, in[i] & 0x0Fu);
		*out++ = ima_decode(s, (uint8_t)(in[i] >> 4));
	}
}
