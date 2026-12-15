// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// IMA ADPCM, 4 bits a sample (the IMA/DVI step table, IMA Digital Audio Focus and Technical Working Groups, 1992):
// the voice prompt codec (docs/spec/voice-prompts.md 3). Decode only; tools/voice_pack.py encodes, with the same
// arithmetic, so a clip the tool hears is the clip the radio plays.
#ifndef VOICE_IMA_ADPCM_H
#define VOICE_IMA_ADPCM_H
#include <stdint.h>

typedef struct {
	int16_t predictor;	// the last sample
	uint8_t index;		// into the step table, 0..88
} ima_state_t;

#define IMA_INDEX_MAX	88u

// The state a clip starts from (its 4-byte header: predictor, little-endian; index). An index past 88 is held at 88
void ima_begin(ima_state_t *s, int16_t predictor, uint8_t index);
// One 4-bit code to the next sample
int16_t ima_decode(ima_state_t *s, uint8_t code);
// n bytes to 2n samples: each byte's low nibble first, then its high nibble (the WAV IMA order)
void ima_decode_bytes(ima_state_t *s, const uint8_t *in, uint32_t n, int16_t *out);

#endif
