// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Mic input Auto (core/audio/mic_auto.h) against a model of a board's analog input stage: a talker at some level
// at step 0, each step moving it by the board's dB a step, the ADC's rail at full scale. A clip steps down at once
// and is held, quiet speech climbs at most a step a second to the target, pauses move nothing, a board with 3 dB
// steps settles inside its dead band, the range holds, and Off leaves the step alone. The level entry (FM transmit)
// follows the same path as the PCM.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "audio/mic_auto.h"
#include "hal_radio.h"

#define N	160	// 20 ms at 8 kHz

static unsigned checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

// The board: the step the radio task applied, and the dB a step
static int8_t applied;
static unsigned applies;
static double board_db = 1;
static void apply(int8_t s)
{
	applied = s;
	applies++;
}

// Speech-like: a 300 Hz tone at an RMS level in dBFS at step 0, moved by the applied step, clipped at the rail
static unsigned phase;
static void block(int16_t *pcm, double talker_db)
{
	double db = talker_db + applied * board_db;
	double a = 32768.0 * pow(10.0, db / 20.0) * sqrt(2.0);
	for (unsigned i = 0; i < N; i++, phase++) {
		double v = a * sin(2 * M_PI * 300.0 * phase / 8000.0);
		pcm[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : lrint(v));
	}
}

// Model words as runs of voiced blocks with dips between syllables. Maintain the envelope across test calls.
static double syllable(double db)
{
	static const int offsets[] = { 0, 0, 0, -8, 0, 0, 0, -2, -2, -20 };
	return db + offsets[(phase / N) % (sizeof offsets / sizeof offsets[0])];
}

// ms of a talker at talker_db (or silence, talker_db <= -90); returns the step at the end
static int8_t talk(double talker_db, unsigned ms)
{
	int16_t pcm[N];
	for (unsigned t = 0; t < ms; t += 20) {
		if (talker_db <= -90) {
			for (unsigned i = 0; i < N; i++)
				pcm[i] = (int16_t)((rand() % 9) - 4);	// the mic's own hiss, about -78 dBFS
		} else {
			block(pcm, talker_db);
		}
		mic_auto_block(pcm, N);
	}
	return mic_auto_step();
}

static void speak_over_rumble(double talker_db, double rumble_db, unsigned ms)
{
	int16_t pcm[N];
	for (unsigned t = 0; t < ms; t += 20) {
		unsigned first = phase;
		double amp = 32768.0 * sqrt(2.0) * pow(10.0, (rumble_db + applied * board_db) / 20.0);
		block(pcm, syllable(talker_db));
		for (unsigned i = 0; i < N; i++)
			pcm[i] += (int16_t)(amp * sin(2 * M_PI * (first + i) / 100.0));
		mic_auto_block(pcm, N);
	}
}

static void speak(double talker_db, unsigned ms)
{
	speak_over_rumble(talker_db, -100.0, ms);
}

static void start(bool on, int8_t step, uint8_t db)
{
	board_db = db;
	phase = 0;
	applied = step;
	applies = 0;
	mic_auto_config(on, step, db);
	mic_auto_begin();
}

int main(void)
{
	mic_auto_set_apply(apply);

	// A loud talker clipping at step 0: one step down at once, then one per 60 ms while it still clips
	start(true, 0, 1);
	talk(0.0, 20);
	CHECK(mic_auto_step() == -1 && applied == -1 && applies == 1);
	talk(0.0, 40);
	CHECK(mic_auto_step() == -1);			// 40 ms: inside the gap
	talk(0.0, 20);
	CHECK(mic_auto_step() == -2);			// 60 ms after the first
	// A sustained peak near the rail drops one step before clipping; a single block may be a mic bump.
	mic_auto_view_t v;
	mic_auto_view(&v);
	uint16_t clips_before = v.clips;
	start(true, 0, 1);
	talk(-5.0, 20);
	CHECK(mic_auto_step() == 0);
	talk(-30.0, 20);
	talk(-5.0, 20);
	CHECK(mic_auto_step() == 0);
	talk(-5.0, 20);
	CHECK(mic_auto_step() == -1);
	mic_auto_view(&v);
	CHECK(v.clips == clips_before);
	talk(-40.0, 1400);
	CHECK(mic_auto_step() == -1);
	// A single 3 dB step gives enough headroom on a coarser input stage.
	start(true, 0, 3);
	talk(-5.0, 40);
	CHECK(mic_auto_step() == -1 && applied == -1);
	talk(-5.0, 400);
	mic_auto_view(&v);
	CHECK(applies == 1 && v.clips == clips_before);

	// A talker growing louder over a quarter second. The analog steps leave enough headroom for the next block.
	start(true, 0, 1);
	for (int db = -7; db <= -1; db++)
		talk(db, 40);
	mic_auto_view(&v);
	CHECK(v.clips == clips_before);
	CHECK(mic_auto_step() <= -4);

	// Hot enough to clip at peaks: it walks down to leave headroom after the initial clips.
	start(true, 0, 1);
	talk(-1.0, 1000);
	CHECK(mic_auto_step() <= -5 && mic_auto_step() >= -6);
	mic_auto_view(&v);
	CHECK(v.on && v.clips >= 2);
	// ... and no step up for 1.5 s after the last clip, however quiet the speech
	int8_t s = mic_auto_step();
	start(true, s, 1);
	talk(-3.0 - s, 20);				// one more clip at this step
	int8_t after = mic_auto_step();
	talk(-95.0, 20);				// establish the background after the clip
	speak(-40.0 - after, 1420);			// quiet speech inside the hold
	CHECK(mic_auto_step() == after);
	speak(-40.0 - after, 100);
	CHECK(mic_auto_step() == after + 1);

	// Steady noise above the speech floor must not teach the radio a higher gain.
	start(true, 0, 1);
	talk(-38.0, 10000);
	CHECK(mic_auto_step() == 0 && applies == 0);
	talk(-30.0, 4000);			// a sudden, steady increase in noise
	CHECK(mic_auto_step() == 0 && applies == 0);
	start(true, 0, 1);
	speak_over_rumble(-95.0, -38.0, 4000);
	CHECK(mic_auto_step() == 0 && applies == 0);
	speak_over_rumble(-32.0, -38.0, 12000);
	CHECK(mic_auto_step() >= 3);

	// A quiet talker: up one step per second of speech, toward the dead band around -25 dBFS
	start(true, 0, 1);
	talk(-95.0, 600);
	speak(-31.0, 980);
	CHECK(mic_auto_step() == 0);			// under a second of speech
	speak(-31.0, 1800);
	CHECK(mic_auto_step() == 2);
	speak(-31.0, 20000);
	CHECK(mic_auto_step() >= 4 && mic_auto_step() <= 6);	// -31 + step within 2.5 dB of -25
	mic_auto_view(&v);
	CHECK(v.have_avg && v.avg_db >= -28 && v.avg_db <= -22);

	// Pauses move nothing: silence for 10 s at a quiet step
	start(true, 0, 1);
	talk(-95.0, 10000);
	CHECK(mic_auto_step() == 0 && applies == 0);
	// Pauses between words don't pull the average down: half speech at -25, half silence
	for (int i = 0; i < 20; i++) {
		speak(-25.0, 500);
		talk(-95.0, 500);
	}
	CHECK(mic_auto_step() >= 0 && mic_auto_step() <= 1 && applies <= 1);

	// A loud but unclipped talker (-15 dBFS): down a step a second to the band
	start(true, 0, 1);
	talk(-95.0, 600);
	speak(-15.0, 15000);
	CHECK(mic_auto_step() <= -6 && mic_auto_step() >= -7);

	// A board with 3 dB steps: the dead band is 3.5 dB, so it settles without hunting
	start(true, 0, 3);
	talk(-95.0, 600);
	speak(-37.0, 20000);
	CHECK(mic_auto_step() == 3 || mic_auto_step() == 4);	// -28 or -25
	unsigned before = applies;
	speak(-37.0, 20000);
	CHECK(applies == before);			// no hunting once in the band

	// The range holds: a whisper stops at HAL_MIC_INPUT_MAX, a shout at HAL_MIC_INPUT_MIN
	start(true, 0, 1);
	talk(-95.0, 600);
	speak(-45.0, 30000);
	CHECK(mic_auto_step() == HAL_MIC_INPUT_MAX);
	start(true, 0, 1);
	talk(20.0, 3000);
	CHECK(mic_auto_step() == HAL_MIC_INPUT_MIN);

	// Off: the loop watches nothing and the step stays where it was set
	start(false, 2, 1);
	talk(0.0, 2000);
	talk(-45.0, 5000);
	CHECK(mic_auto_step() == 2 && applies == 0);
	mic_auto_view(&v);
	CHECK(!v.on && v.step == 2);

	// A start step out of range is held in range
	start(true, 100, 1);
	CHECK(mic_auto_step() == HAL_MIC_INPUT_MAX);

	// The level entry (FM transmit, mic_auto_level): the same measurement through the board's meter takes the same path
	// as the PCM, for a clipping talker, a quiet one, a loud one and pauses; 0 samples feed nothing
	static const double talkers[] = { 0.0, -31.0, -15.0, -95.0 };
	for (unsigned t = 0; t < sizeof talkers / sizeof talkers[0]; t++) {
		int8_t steps[2];
		uint16_t moved[2];
		for (int via_level = 0; via_level < 2; via_level++) {
			srand(1);
			phase = 0;
			start(true, 0, 1);
			mic_auto_view(&v);
			uint16_t c0 = v.changes, f0 = v.fm_reads;
			int16_t pcm[N];
			for (unsigned ms = 0; ms < 8000; ms += 20) {
				if (talkers[t] <= -90) {
					for (unsigned i = 0; i < N; i++)
						pcm[i] = (int16_t)((rand() % 9) - 4);
				} else {
					block(pcm, syllable(talkers[t]));
				}
				if (!via_level) {
					mic_auto_block(pcm, N);
					continue;
				}
				hal_mic_level_t level = mic_auto_measure(pcm, N);
				mic_auto_level(&level, N);
				mic_auto_level(&level, 0);	// a poll that found no block
			}
			mic_auto_view(&v);
			steps[via_level] = mic_auto_step();
			moved[via_level] = (uint16_t)(v.changes - c0);
			if (via_level)
				CHECK(v.fm_reads - f0 == 400);	// 8 s of 20 ms readings; the empty polls don't count
		}
		CHECK(steps[0] == steps[1] && moved[0] == moved[1]);
	}
	// A clipped reading steps down at once; Off ignores readings
	start(true, 0, 1);
	hal_mic_level_t clip = { .peak = 32767 };
	mic_auto_level(&clip, N);
	CHECK(mic_auto_step() == -1);
	start(false, 0, 1);
	mic_auto_view(&v);
	uint16_t f1 = v.fm_reads;
	mic_auto_level(&clip, N);
	mic_auto_view(&v);
	CHECK(mic_auto_step() == 0 && v.fm_reads == f1);

	printf("micAutoTest: %u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
