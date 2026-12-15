// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// M17 voice (m17_voice.h)
#include <string.h>

#include "m17_voice.h"
#include "dsp/tx_level.h"
#if CONFIG_TX_AGC2
#include "dsp/tx_voice_stage.h"
#endif
#include "dsp/dc_block.h"
#include "audio/mic_auto.h"
#include "audio/rx_agc.h"

const uint8_t m17_voice_silence[M17_VOICE_BYTES] = { 0x01, 0x00, 0x09, 0x43, 0x9C, 0xE4, 0x21, 0x08 };

_Static_assert((M17_VOICE_QUEUE & (M17_VOICE_QUEUE - 1)) == 0, "the receive queue is a power of two");
_Static_assert((M17_VOICE_TX_QUEUE & (M17_VOICE_TX_QUEUE - 1)) == 0, "the transmit queue is a power of two");

// Each counter has one writer; the other side reads it with acquire, after the writer's release
#define LOAD(x)		__atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v)	__atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

enum { CODEC_NONE, CODEC_DEC, CODEC_ENC };

static m17_voice_mem_t *mem;
static m17_voice_stats_t stats;
// Provider's side
static uint32_t q_in, tq_out;
static uint8_t tx_seen;			// the transmission whose frames tq_out takes
static uint8_t rx_call, rx_ended;	// the call frames come in for; the call that ended (rx_call + 1 while none)
static uint32_t call_src[4];		// each recent call's caller and network for the receive AGC, by call & 3
static uint16_t call_scope[4];
// Callback's side
static uint32_t q_out, tq_in;
static uint8_t codec, play_call;
static bool playing, repeat_ok;
#if CONFIG_RX_AGC
static rx_agc_t agc;
static bool agc_on;
#endif
static tx_level_t level;
#if CONFIG_TX_AGC2
static tx_voice_stage_t level_stage;
_Static_assert(M17_VOICE_SAMPLES == TX_AGC2_N, "tx_agc2 takes one M17 voice block");
#if CONFIG_TX_DEESS
_Static_assert(M17_VOICE_SAMPLES == TX_DEESS_N, "tx_deess takes one M17 voice block");
#endif
#endif
// The mic's DC offset, taken out ahead of the leveler: a mic with a large offset (over 1,000 counts on some radios)
// otherwise met the level target with DC alone, leaving the voice 6-10 dB under it, and Codec 2 warbled
static dc_block_t mic_dc;
static uint16_t level_target;		// the target and manual gain of the transmission in hand
static uint32_t level_manual;
static uint8_t enc_gen;			// the transmission the encoder was set up for
static uint32_t tx_mark;		// where enc_gen's frames start in the queue, stored before mark_gen
static uint8_t mark_gen;
// Radio task's
static bool tx_on;
static uint8_t tx_gen;			// bumped at each transmission's start
// Any task's
static uint16_t tx_target, tx_manual_q8 = 256;
static uint32_t (*clock_us)(void);
#if CONFIG_M17_TX_CAPTURE
static m17_capture_t cap;
static uint32_t cap_frame, cap_sent;
static uint8_t cap_sent_gen;	// the transmission's frames so far: encoded; handed to the engine

const m17_capture_t *m17_voice_capture(void)
{
	return &cap;
}

static void capture(const int16_t *pcm, const uint8_t *bits)
{
	uint32_t f = cap_frame++;
	if (f < M17_CAPTURE_SKIP || cap.frames >= M17_CAPTURE_FRAMES)
		return;
	uint32_t i = cap.frames;
	memcpy(cap.pcm[i], pcm, sizeof cap.pcm[i]);
	memcpy(cap.bits[i], bits, sizeof cap.bits[i]);
	if (i == 0)
		cap.first = f;
	STORE(cap.frames, i + 1u);
}
#endif
static uint32_t mic_last_us;		// callback's: when the transmission's last mic block came

void m17_voice_clock(uint32_t (*now_us)(void))
{
	clock_us = now_us;
}

void m17_voice_begin(m17_voice_mem_t *m)
{
	q_in = q_out = tq_in = tq_out = 0;
	rx_call = 0;
	rx_ended = 1;
	codec = CODEC_NONE;
	playing = repeat_ok = tx_on = false;
	tx_seen = mark_gen = tx_gen;
	tx_mark = 0;
	STORE(mem, m);
}

void m17_voice_end(void)
{
	STORE(mem, NULL);
}

void m17_voice_stats(m17_voice_stats_t *out)
{
	*out = stats;
}

// ── Receive ──
void m17_voice_rx(const uint8_t payload[M17_STREAM_BYTES], bool new_call)
{
	m17_voice_mem_t *m = LOAD(mem);

	if (m == NULL)
		return;
	if (new_call) {
		rx_call++;
		STORE(rx_ended, (uint8_t)(rx_call + 1u));
	}
	for (int i = 0; i < 2; i++) {
		uint32_t in = q_in;
		stats.rx_in++;
		if (in - LOAD(q_out) >= M17_VOICE_QUEUE) {
			stats.rx_overflows++;
			continue;
		}
		m17_voice_entry_t *e = &m->q[in & (M17_VOICE_QUEUE - 1)];
		e->call = rx_call;
		memcpy(e->bits, &payload[i * M17_VOICE_BYTES], M17_VOICE_BYTES);
		STORE(q_in, in + 1u);
	}
}

void m17_voice_rx_caller(uint32_t source, uint16_t scope)
{
	uint8_t next = (uint8_t)(rx_call + 1u) & 3u;

	call_src[next] = source;	// published by the first frame's q_in store
	call_scope[next] = scope;
}

void m17_voice_rx_end(void)
{
	STORE(rx_ended, rx_call);
}

static void decode(m17_voice_mem_t *m, const uint8_t *bits, int16_t *spk)
{
	if (codec != CODEC_DEC) {
		c2fxp_decoder_init(&m->c.dec);
		codec = CODEC_DEC;
	}
	c2fxp_decode(&m->c.dec, spk, bits);
}

// The receive AGC (audio/rx_agc.h): from a call's first block played to its end
static void agc_stop(void)
{
#if CONFIG_RX_AGC
	if (agc_on)
		rx_agc_end(&agc);
	agc_on = false;
#endif
}

static void agc_block(int16_t *spk, bool learn)
{
#if CONFIG_RX_AGC
	if (!agc_on) {
		rx_agc_begin(&agc, RX_AGC_M17, call_src[play_call & 3u], call_scope[play_call & 3u]);
		agc_on = true;
	}
	rx_agc_process(&agc, spk, learn);
#else
	(void)spk;
	(void)learn;
#endif
}

static void rx_block(m17_voice_mem_t *m, int16_t *spk)
{
	uint32_t in = LOAD(q_in);
	uint8_t ended = LOAD(rx_ended);

	if (q_out != in) {
		// Another call's frames came in: what is left of the call before is dropped, and the new one plays once
		// primed, or at once if it already ended
		uint8_t newest = m->q[(in - 1u) & (M17_VOICE_QUEUE - 1)].call;
		if (playing && newest != play_call) {
			playing = false;
			agc_stop();
		}
		if (!playing) {
			while (m->q[q_out & (M17_VOICE_QUEUE - 1)].call != newest)
				STORE(q_out, q_out + 1u);
			if (in - q_out >= M17_VOICE_PRIME || ended == newest) {
				playing = true;
				repeat_ok = false;
				play_call = newest;
				codec = CODEC_NONE;	// a fresh decoder for each call
				stats.rx_calls++;
			}
		}
	}
	if (playing) {
		if (q_out != in) {
			memcpy(m->last, m->q[q_out & (M17_VOICE_QUEUE - 1)].bits, M17_VOICE_BYTES);
			STORE(q_out, q_out + 1u);
			decode(m, m->last, spk);
			agc_block(spk, true);
			repeat_ok = true;
			stats.rx_frames++;
			return;
		}
		if (ended == play_call) {
			playing = false;	// played out
			agc_stop();
		} else {
			stats.rx_underruns++;
			stats.rx_concealed++;
			if (repeat_ok) {
				repeat_ok = false;
				decode(m, m->last, spk);
				agc_block(spk, false);
				return;
			}
		}
	}
	memset(spk, 0, M17_VOICE_SAMPLES * sizeof spk[0]);
}

// ── Transmit ──
void m17_voice_tx(bool on)
{
	if (on && !tx_on)
		STORE(tx_gen, (uint8_t)(tx_gen + 1u));
	STORE(tx_on, on);
}

void m17_voice_set_tx_level(uint16_t rms, uint16_t manual_q8)
{
	STORE(tx_manual_q8, manual_q8);
	STORE(tx_target, rms);
}

bool m17_voice_tx_next(uint8_t v[M17_VOICE_BYTES])
{
	m17_voice_mem_t *m = LOAD(mem);
	uint8_t gen = LOAD(tx_gen);
	uint32_t out = tq_out;

	if (m == NULL || LOAD(mark_gen) != gen)
		return false;		// the encoder has not started on this transmission yet
	if (gen != tx_seen) {
		// A new transmission: what an earlier one left is not its voice; its own frames start at the mark
		tx_seen = gen;
		out = LOAD(tx_mark);
		STORE(tq_out, out);
	}
	if (LOAD(tq_in) == out)
		return false;
	memcpy(v, m->tq[out & (M17_VOICE_TX_QUEUE - 1)], M17_VOICE_BYTES);
	STORE(tq_out, out + 1u);
#if CONFIG_M17_TX_CAPTURE
	// The engine's side of the probe: frame n of the transmission is the encoder's frame n (both start at the mark)
	if (tx_seen != cap_sent_gen) {
		cap_sent_gen = tx_seen;
		cap_sent = 0;
		STORE(cap.sent, 0u);
	}
	uint32_t f = cap_sent++;
	if (f >= M17_CAPTURE_SKIP && f - M17_CAPTURE_SKIP < M17_CAPTURE_FRAMES) {
		memcpy(cap.out[f - M17_CAPTURE_SKIP], v, M17_VOICE_BYTES);
		STORE(cap.sent, f - M17_CAPTURE_SKIP + 1u);
	}
#endif
	stats.tx_frames++;
	return true;
}

static void tx_block(m17_voice_mem_t *m, const int16_t *mic)
{
	static const int16_t silence[M17_VOICE_SAMPLES];
	int16_t pcm[M17_VOICE_SAMPLES];
	uint8_t bits[M17_VOICE_BYTES];
	uint8_t gen = LOAD(tx_gen);

	if (codec != CODEC_ENC || enc_gen != gen) {
		// Each transmission starts the encoder and the leveler afresh, its frames from here in the queue
		enc_gen = gen;
		STORE(tx_mark, tq_in);
		STORE(mark_gen, gen);
		c2fxp_encoder_init(&m->c.enc);
		codec = CODEC_ENC;
		playing = false;
		agc_stop();
		level_target = LOAD(tx_target);
		level_manual = (uint32_t)LOAD(tx_manual_q8) << 8;
		tx_level_reset(&level, level_target != 0 ? TX_LEVEL_UNITY : level_manual);
#if CONFIG_TX_AGC2
		if (level_target != 0)
			tx_voice_stage_reset(&level_stage, level_target, (uint16_t)(level_manual >> 8));
		else
			tx_voice_stage_off(&level_stage);
#endif
		dc_block_reset(&mic_dc);
#if CONFIG_M17_TX_CAPTURE
		stats.tx_mic_peak = 0;
#endif
		stats.tx_mic_muted = 0;
		stats.tx_mic_blocks = 0;
		stats.tx_mic_span_us = 0;
		stats.tx_mic_gap_min_us = UINT32_MAX;
		stats.tx_mic_gap_max_us = 0;
		mic_auto_begin();
#if CONFIG_M17_TX_CAPTURE
		cap.magic = M17_CAPTURE_MAGIC;
		STORE(cap.frames, 0u);
		cap.tx++;
		cap_frame = 0;
#endif
	}
	if (clock_us != NULL) {
		uint32_t t = clock_us();
		if (stats.tx_mic_blocks != 0) {
			uint32_t gap = t - mic_last_us;
			stats.tx_mic_span_us += gap;
			if (gap < stats.tx_mic_gap_min_us)
				stats.tx_mic_gap_min_us = gap;
			if (gap > stats.tx_mic_gap_max_us)
				stats.tx_mic_gap_max_us = gap;
		}
		mic_last_us = t;
		stats.tx_mic_blocks++;
	}
	if (mic) {
		mic_auto_block(mic, M17_VOICE_SAMPLES);
		uint32_t was = level.limited_blocks;
#if CONFIG_M17_TX_CAPTURE
		// The clip and the peak are the mic's own, before the DC is taken out: a clip happened in the analog stage
		tx_level_meter_t in = tx_level_measure(mic, M17_VOICE_SAMPLES, false);
#endif
		dc_block_process(&mic_dc, mic, pcm, M17_VOICE_SAMPLES);
#if CONFIG_TX_AGC2
		if (level_target != 0) {
			uint32_t before = level_stage.level.limited;
			uint16_t peak;
			level.gain_q16 = tx_voice_stage_process(&level_stage, pcm, pcm,
							   (uint16_t)(level_manual >> 8), &peak);
			level.limited_blocks += level_stage.level.limited - before;
		} else
#endif
			tx_level_process(&level, pcm, pcm, M17_VOICE_SAMPLES, level_manual, level_target, NULL);
		if (level.limited_blocks != was)
			stats.tx_limited++;
#if CONFIG_M17_TX_CAPTURE
		if (in.peak >= M17_VOICE_CLIP)
			stats.tx_clipped++;
		if (in.peak > stats.tx_mic_peak)
			stats.tx_mic_peak = in.peak;
#endif
		stats.tx_gain_q16 = level.gain_q16;
	} else {
		stats.tx_mic_muted++;	// the mic gate (radio_m17_set_mic_gate): encoded as silence
	}
	c2fxp_encode(&m->c.enc, bits, mic ? pcm : silence);
	stats.tx_encoded++;
#if CONFIG_M17_TX_CAPTURE
	capture(mic ? pcm : silence, bits);
#endif
	uint32_t in = tq_in;
	if (in - LOAD(tq_out) >= M17_VOICE_TX_QUEUE) {
		stats.tx_dropped++;
		return;
	}
	memcpy(m->tq[in & (M17_VOICE_TX_QUEUE - 1)], bits, M17_VOICE_BYTES);
	STORE(tq_in, in + 1u);
}

bool m17_voice_block(const int16_t *mic, int16_t *spk)
{
	m17_voice_mem_t *m = LOAD(mem);

	if (m == NULL) {
		if (spk)
			memset(spk, 0, M17_VOICE_SAMPLES * sizeof spk[0]);
		return false;
	}
	if (LOAD(tx_on)) {
		tx_block(m, mic);
		if (spk)
			memset(spk, 0, M17_VOICE_SAMPLES * sizeof spk[0]);
		return false;
	}
	if (spk)
		rx_block(m, spk);
	return playing;
}
