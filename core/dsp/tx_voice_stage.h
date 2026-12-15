// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// One adaptive encoder input stage for a 20 ms digital voice block. The caller owns the state and uses this only
// instead of the shared target leveler, never after it. Manual and receive paths do not call it.
#ifndef RFOUNDRY_TX_VOICE_STAGE_H
#define RFOUNDRY_TX_VOICE_STAGE_H

#include "config.h"
#if CONFIG_TX_AGC2
#include <stddef.h>
#include <stdint.h>
#include "dsp/tx_agc2.h"
#if CONFIG_TX_DEESS
#include "dsp/tx_deess.h"
#endif

typedef struct {
	tx_agc2_t level;
#if CONFIG_TX_DEESS
	tx_deess_t deess;
#endif
	uint16_t target;	// zero after Off, so a target restored during the same transmission starts afresh
} tx_voice_stage_t;

// A new transmission, or a changed nonzero target. manual_q8 is the gain the board's mic path requests now.
void tx_voice_stage_reset(tx_voice_stage_t *s, uint16_t target, uint16_t manual_q8);
// The next nonzero target must reset even if it has the same value as before Off.
static inline void tx_voice_stage_off(tx_voice_stage_t *s) { s->target = 0; }
// One DC-blocked 160-sample block. target must be nonzero and match the last reset. Input and output may alias.
// The result is the actual Q16 gain, for continuity if the target is turned Off.
uint32_t tx_voice_stage_process(tx_voice_stage_t *s, const int16_t *input, int16_t *output,
				uint16_t manual_q8, uint16_t *peak);
#endif

#endif
