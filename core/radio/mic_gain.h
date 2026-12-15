// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// Microphone gain (Settings > Talk & listen > Mic gain; docs/spec/radio-features.md 3.6): a step 0..10, 2 dB a step,
// 5 = the board's own levels. The board can take the dB offset separately for DMR and FM. Without a DMR hook, the
// step scales the mic PCM before DMR's encoder. The FM hook always gets the manual step. A board
// whose AMBE PCM is quiet (hal_radio_t.mic_pcm_db) has that much more gain on the PCM at every step. The PCM gain
// goes through the shared peak limiter with CONFIG_TX_MIC_LIMITER enabled. P25 uses the saved step or its own AGC.
//
// Threading: any task. Both paths only store a value; the next transmission takes it. RAM only: the UI stores the
// setting (settings_t.mic_gain) and applies it at start-up.
#ifndef RADIO_MIC_GAIN_H
#define RADIO_MIC_GAIN_H

#include <stdint.h>
#include <stdbool.h>
#include "board.h"
#include "config.h"

#define MIC_GAIN_STEPS		10u	// steps 0..10
#define MIC_GAIN_UNITY		5u	// the board's levels
#define MIC_GAIN_STEP_DB	2

// The dB offset of a step (clamped to 0..10): -10..+10
static inline int8_t mic_gain_offset_db(uint8_t step)
{
	return (int8_t)(((int)(step > MIC_GAIN_STEPS ? MIC_GAIN_STEPS : step) - (int)MIC_GAIN_UNITY) * MIC_GAIN_STEP_DB);
}

// The board sets the DMR gain in its audio path
static inline bool mic_gain_on_board(void)
{
	return board.radio != NULL && board.radio->mic_gain != NULL;
}

static inline bool fm_mic_gain_on_board(void)
{
	return board.radio != NULL && board.radio->fm_mic_gain != NULL;
}

// The setting does something in this build on this radio
static inline bool mic_gain_available(void)
{
	return CONFIG_DMR || mic_gain_on_board() || fm_mic_gain_on_board();
}

void radio_set_mic_gain(uint8_t step);
// The debug link can adjust the FM path without changing the effective DMR or P25 step.
void radio_set_fm_mic_gain(uint8_t step);
// The saved gain and AGC settings. AMBE AGC uses the baseline for AMBE and leaves FM at the manual step.
void radio_set_mic_gain_with_agc(uint8_t step, bool agc);
#if CONFIG_P25 && CONFIG_IMBE
// Apply the P25 microphone offset on a board with adjustable ADC gain, after keying and before encoding.
void radio_p25_mic_gain_apply(void);
#endif

// The board's extra AMBE PCM gain, dB (hal_radio_t.mic_pcm_db; 0 without one)
static inline int8_t mic_gain_board_pcm_db(void)
{
	return board.radio != NULL ? board.radio->mic_pcm_db : 0;
}

// The gain on the mic PCM before the AMBE encoder, dB and Q8: the board's mic_pcm_db, plus the step's offset when
// the board doesn't take the step in its audio path. radio_set_mic_gain sets it through ambeVoiceSetMicGainQ8.
int radio_mic_pcm_db(void);
uint16_t radio_mic_pcm_q8(void);
// The same board calibration and exact step rounding for a local PCM route.
uint16_t radio_mic_pcm_gain_q8(uint8_t step, bool hardware_gain);
// The effective DMR step and the manual FM step (MIC_GAIN_UNITY until the first call).
uint8_t radio_mic_gain(void);
uint8_t radio_fm_mic_gain(void);

#endif
