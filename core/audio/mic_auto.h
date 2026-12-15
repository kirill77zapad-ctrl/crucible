// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Mic input Auto (docs/spec/radio-features.md 3.6, Mic input): a loop on the board's analog microphone input step
// (hal_radio_t.mic_input) that runs while the radio transmits. A clip lowers gain at once; sustained peaks near
// the rail also lower it. Speech that stays quiet or loud for a second moves it a step toward MIC_AUTO_TARGET_DB. The
// step it learns is kept (settings_t.mic_auto) so the next transmission, FM too, starts at the user's level. Each
// voice path feeds it the raw mic, before any software gain, from its audio task; in FM, where no voice stream runs,
// the radio task feeds it a board's measurement instead (hal_radio_t.fm_mic_level). It calls no RTOS and touches no
// settings: a wanted step goes to the apply callback (the radio task applies it), and the UI saves the step after
// the transmission.
#ifndef RFOUNDRY_MIC_AUTO_H
#define RFOUNDRY_MIC_AUTO_H

#include <stdbool.h>
#include <stdint.h>

#include "config.h"
#include "hal_radio.h"

#define MIC_AUTO_TARGET_DB	(-25)	// speech RMS at the mic input, dBFS
#define MIC_AUTO_SPEECH_DB	(-48)	// minimum RMS for speech tracking
#define MIC_AUTO_CLIP		32000u	// a sample at or above this reached the ADC rail
#define MIC_AUTO_PEAK		23170u	// -3 dBFS peak, leaving room before clipping
#define MIC_AUTO_PEAK_MS	40u	// ignore an isolated block below the clip threshold
#define MIC_AUTO_PEAK_GAP_MS	60u	// give the radio task time to apply each reduction
#define MIC_AUTO_PEAK_HOLD_MS	1500u	// no step up this long after a hot peak
#define MIC_AUTO_TRACK_MS	1000u	// speech outside the dead band this long moves one step
#define MIC_AUTO_AVG_SHIFT	4	// the speech average's weight, 1/16 a speech block

typedef struct {
	bool on;		// Auto in force (and the board has the hook)
	int8_t step;		// the step in force (learned while on)
	int8_t avg_db;		// the speech average of the latest transmission, dBFS (valid with have_avg)
	bool have_avg;
	uint16_t clips;		// clipped blocks since start-up
	uint16_t changes;	// steps the loop moved since start-up
	uint16_t fm_reads;	// FM measurements fed since start-up (mic_auto_level with samples)
} mic_auto_view_t;

#if CONFIG_MIC_AUTO
// The step it wants applied (the radio task's request); called from the voice path's task. NULL: none
void mic_auto_set_apply(void (*apply)(int8_t step));
// Auto on or off, the step to start from, and the board's dB a step (0 reads as 1). Any task
void mic_auto_config(bool on, int8_t step, uint8_t step_db);
// A transmission starts: the average and the timers start again, the step stays
void mic_auto_begin(void);
// One raw mic block of n samples at 8 kHz (before any software gain)
void mic_auto_block(const int16_t *mic, unsigned n);
// The measurement shared by the digital PCM path and the FM meter, on one block at 8 kHz.
hal_mic_level_t mic_auto_measure(const int16_t *mic, unsigned n);
// One measurement of `samples` samples at 8 kHz, via a board's FM meter. Called from one task at a time with
// mic_auto_block. The loop counts samples / 8 ms.
void mic_auto_level(const hal_mic_level_t *level, unsigned samples);
// The step in force (any task)
int8_t mic_auto_step(void);
bool mic_auto_on(void);
void mic_auto_view(mic_auto_view_t *out);
#else
static inline void mic_auto_set_apply(void (*apply)(int8_t step)) { (void)apply; }
static inline void mic_auto_config(bool on, int8_t step, uint8_t step_db) { (void)on; (void)step; (void)step_db; }
static inline void mic_auto_begin(void) {}
static inline void mic_auto_block(const int16_t *mic, unsigned n) { (void)mic; (void)n; }
static inline void mic_auto_level(const hal_mic_level_t *level, unsigned samples) { (void)level; (void)samples; }
static inline int8_t mic_auto_step(void) { return 0; }
static inline bool mic_auto_on(void) { return false; }
static inline void mic_auto_view(mic_auto_view_t *out) { *out = (mic_auto_view_t){ false, 0, 0, false, 0, 0, 0 }; }
#endif

#endif
