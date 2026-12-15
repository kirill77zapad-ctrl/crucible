// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Mic input Auto (mic_auto.h). One writer for the loop's state, the voice path's audio task; the step, the switch and
// the view's fields are each one word, so a reader on another task never sees half an update.
#include "audio/mic_auto.h"

#include <stddef.h>

#include "dsp/speech_meter.h"

#if CONFIG_MIC_AUTO
#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

static void (*apply_fn)(int8_t step);
static bool on;
static int8_t step;
static uint8_t step_db = 1;
// The loop (audio task)
static int16_t avg_q8;		// speech average, dBFS Q8 (log domain)
static bool seeded;
static int16_t floor_q8, last_q8;	// background and previous block in the speech band
static bool floor_seeded;
static uint32_t motion_ms, quiet_ms;
static uint32_t since_hot_ms = MIC_AUTO_PEAK_HOLD_MS;
static uint32_t since_down_ms = MIC_AUTO_PEAK_GAP_MS;
static uint32_t hot_ms;
static uint32_t low_ms, high_ms;	// speech time under / over the dead band since the latest change
// The view
static int8_t view_avg;
static bool view_have_avg;
static uint16_t clips, changes, fm_reads;

void mic_auto_set_apply(void (*apply)(int8_t step))
{
	apply_fn = apply;
}

static int8_t clamp_step(int v)
{
	return (int8_t)(v < HAL_MIC_INPUT_MIN ? HAL_MIC_INPUT_MIN : v > HAL_MIC_INPUT_MAX ? HAL_MIC_INPUT_MAX : v);
}

void mic_auto_config(bool auto_on, int8_t start, uint8_t db)
{
	STORE(step, clamp_step(start));
	STORE(step_db, (uint8_t)(db ? db : 1u));
	STORE(on, auto_on);
}

void mic_auto_begin(void)
{
	seeded = false;
	floor_seeded = false;
	motion_ms = quiet_ms = 0;
	since_hot_ms = MIC_AUTO_PEAK_HOLD_MS;
	since_down_ms = MIC_AUTO_PEAK_GAP_MS;
	hot_ms = 0;
	low_ms = high_ms = 0;
}

// One step by d (+1 or -1): applied through the radio task, the timers start again
static void move(int d)
{
	int8_t s = LOAD(step), n = clamp_step(s + d);
	low_ms = high_ms = 0;
	if (n == s)
		return;
	STORE(step, n);
	if (seeded)	// the speech average follows the new gain at once, so one second's speech moves one step
		avg_q8 = (int16_t)(avg_q8 + (n - s) * (int32_t)LOAD(step_db) * 256);
	if (floor_seeded) {
		int32_t delta = (n - s) * (int32_t)LOAD(step_db) * 256;
		floor_q8 = (int16_t)(floor_q8 + delta);
		last_q8 = (int16_t)(last_q8 + delta);
	}
	STORE(changes, (uint16_t)(LOAD(changes) + 1u));
	if (apply_fn != NULL)
		apply_fn(n);
}

static bool speech_activity(const hal_mic_level_t *level, uint32_t ms, int16_t rms_q8)
{
	int16_t detail_q8 = speech_level_q8(level->detail);
	if (!floor_seeded) {
		floor_q8 = last_q8 = detail_q8;
		floor_seeded = true;
	}
	// A syllable changes level in the speech band. Keep that evidence through the body of the syllable.
	int32_t change = detail_q8 - last_q8;
	if (change >= 3 * 256 || change <= -3 * 256)
		motion_ms = 200;
	last_q8 = detail_q8;
	// Follow the lower part of the envelope, falling about four times as fast as it rises.
	int32_t diff = detail_q8 - floor_q8;
	int32_t rise = (int32_t)ms, fall = -4 * rise;
	floor_q8 = (int16_t)(floor_q8 + (diff < fall ? fall : diff > rise ? rise : diff));
	bool voice = motion_ms != 0 && rms_q8 >= MIC_AUTO_SPEECH_DB * 256 &&
		detail_q8 - floor_q8 >= 5 * 256 && level->detail > level->power / 16u;
	motion_ms = motion_ms > ms ? motion_ms - ms : 0;
	return voice;
}

// The loop on one measurement of the raw input.
static void feed(uint32_t ms, const hal_mic_level_t *level)
{
	if (since_hot_ms < MIC_AUTO_PEAK_HOLD_MS)
		since_hot_ms += ms;
	if (since_down_ms < MIC_AUTO_PEAK_GAP_MS)
		since_down_ms += ms;
	bool clipped = level->peak >= MIC_AUTO_CLIP;
	if (clipped)
		STORE(clips, (uint16_t)(LOAD(clips) + 1u));
	if (level->peak < MIC_AUTO_PEAK)
		hot_ms = 0;
	else if (hot_ms < MIC_AUTO_PEAK_MS)
		hot_ms += ms;
	// React to actual clipping immediately. Leave headroom when quieter peaks persist across blocks.
	if (clipped || hot_ms >= MIC_AUTO_PEAK_MS) {
		if (since_down_ms >= MIC_AUTO_PEAK_GAP_MS) {
			move(-1);
			since_down_ms = 0;
		}
		since_hot_ms = 0;
		return;
	}
	int16_t lvl = speech_level_q8(level->power);
	if (!speech_activity(level, ms, lvl)) {
		// Short pauses carry the averaging and timing across words. Isolated sounds can't accrue a gain change.
		if (quiet_ms < 600) quiet_ms += ms;
		if (quiet_ms >= 600) low_ms = high_ms = 0;
		return;
	}
	quiet_ms = 0;
	if (!seeded) {
		avg_q8 = lvl;
		seeded = true;
	} else {
		avg_q8 = (int16_t)(avg_q8 + ((int32_t)lvl - avg_q8) / (1 << MIC_AUTO_AVG_SHIFT));
	}
	STORE(view_avg, (int8_t)(avg_q8 / 256));
	STORE(view_have_avg, true);
	// Track: a dead band half a step and 2 dB either side of the target, so one step can't cross it
	int32_t w = ((int32_t)LOAD(step_db) * 128) + 2 * 256, target = MIC_AUTO_TARGET_DB * 256;
	if (avg_q8 < target - w) {
		high_ms = 0;
		low_ms += ms;
		if (low_ms >= MIC_AUTO_TRACK_MS && since_hot_ms >= MIC_AUTO_PEAK_HOLD_MS)
			move(+1);
	} else if (avg_q8 > target + w) {
		low_ms = 0;
		high_ms += ms;
		if (high_ms >= MIC_AUTO_TRACK_MS)
			move(-1);
	} else {
		low_ms = high_ms = 0;
	}
}

hal_mic_level_t mic_auto_measure(const int16_t *mic, unsigned n)
{
	hal_mic_level_t level = { 0 };
	uint16_t peak = 0;
	for (unsigned i = 0; i < n; i++) {
		uint16_t a = (uint16_t)(mic[i] < 0 ? -(int32_t)mic[i] : mic[i]);
		if (a > peak)
			peak = a;
	}
	// Four samples at 8 kHz emphasize typical speech harmonics over slow rumble. Scale the difference to keep it
	// in signed 16-bit range. A within-block difference avoids discontinuities across separate meter reads.
	uint64_t detail = 0;
	for (unsigned i = 4; i < n; i++) {
		int32_t d = ((int32_t)mic[i] - mic[i - 4]) / 2;
		detail += (uint32_t)(d * d);
	}
	level.peak = peak;
	if (n != 0) level.power = speech_power(mic, n, NULL);
	if (n > 4) level.detail = (uint32_t)(detail / (n - 4));
	return level;
}

void mic_auto_block(const int16_t *mic, unsigned n)
{
	if (!LOAD(on) || mic == NULL || n == 0)
		return;
	hal_mic_level_t level = mic_auto_measure(mic, n);
	feed(n / 8u, &level);
}

void mic_auto_level(const hal_mic_level_t *level, unsigned samples)
{
	if (!LOAD(on) || samples == 0)
		return;
	STORE(fm_reads, (uint16_t)(LOAD(fm_reads) + 1u));
	feed(samples / 8u, level);
}

int8_t mic_auto_step(void)
{
	return LOAD(step);
}

bool mic_auto_on(void)
{
	return LOAD(on);
}

void mic_auto_view(mic_auto_view_t *out)
{
	out->on = LOAD(on);
	out->step = LOAD(step);
	out->avg_db = LOAD(view_avg);
	out->have_avg = LOAD(view_have_avg);
	out->clips = LOAD(clips);
	out->changes = LOAD(changes);
	out->fm_reads = LOAD(fm_reads);
}
#endif
