// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
#include "dsp/tx_voice_stage.h"

#if CONFIG_TX_AGC2
void tx_voice_stage_reset(tx_voice_stage_t *s, uint16_t target, uint16_t manual_q8)
{
	s->target = target;
	tx_agc2_reset(&s->level, tx_agc2_target_db10(target), tx_agc2_q8_db10(manual_q8));
#if CONFIG_TX_DEESS
	tx_deess_reset(&s->deess);
#endif
}

uint32_t tx_voice_stage_process(tx_voice_stage_t *s, const int16_t *input, int16_t *output,
				uint16_t manual_q8, uint16_t *peak)
{
	int32_t target_db10 = tx_agc2_target_db10(s->target);
	uint32_t gain = tx_agc2_process(&s->level, input, output, target_db10,
					    tx_agc2_q8_db10(manual_q8), s->target, peak);
#if CONFIG_TX_DEESS
	tx_deess_process(&s->deess, output, target_db10, peak);
#endif
	return gain;
}
#endif
