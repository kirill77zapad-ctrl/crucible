// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// DMR voice glue: call stack frames <-> FEC <-> vocoder <-> PCM blocks (ambeVoice.h)
#include "dmr/ambe/ambeVoice.h"
#include "dmr/ambe/ambeFec.h"
#include "config.h"
#include "dsp/dc_block.h"
#include "dsp/fxp.h"
#include "dsp/mic_gain.h"
#include "dsp/miclimit.h"	// the speaker voice gain's peak limiter (miclimit_play_block)
#include "dsp/tx_level.h"
#if CONFIG_TX_AGC2
#include "dsp/tx_agc2.h"
#endif
#if CONFIG_TX_DEESS
#include "dsp/tx_deess.h"
#endif
#include "audio/mic_auto.h"

#include <stddef.h>
#include <string.h>

#if (AMBE_VOICE_QUEUE & (AMBE_VOICE_QUEUE - 1)) != 0 || AMBE_VOICE_QUEUE > 128
#error "AMBE_VOICE_QUEUE must be a power of two up to 128"
#endif

#define LOAD(x)		__atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v)	__atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

typedef struct {
#if CONFIG_RX_AGC
	uint32_t source;
	uint16_t scope;
	uint8_t mode;
#endif
	uint8_t seq;		// call it belongs to
	uint8_t bad;		// 1 uncorrectable, 2 lost
	uint8_t bits[VOCODER_BITS];
} rx_entry_t;

typedef struct {
	uint8_t seq;
	uint8_t frame[AMBE_FRAME_BYTES];
} tx_entry_t;

static const hal_audio_t *aud;
static const hal_vocoder_t *voc;
static bool streaming;			// call task only

// RX queue: producer the call task (head), consumer the audio callback (tail)
static rx_entry_t rxq[AMBE_VOICE_QUEUE];
static uint8_t rx_head, rx_tail;
// TX queue: producer the audio callback (head), consumer the call task (tail)
static tx_entry_t txq[AMBE_VOICE_QUEUE];
static uint8_t tx_head, tx_tail;

// Call boundaries, written by the call task only: begin bumps the sequence, end copies it
static uint8_t rx_seq, rx_end_seq;
static uint8_t rx_place;	// the next frame's place in its burst (0-2); a call starts at a burst's first
static uint8_t rx_prev[VOCODER_BITS];	// the call's previous good frame (rx_repeats)
static bool rx_have_prev;
static uint8_t tx_seq, tx_end_seq;	// equal: no call (also at start-up)

// Audio callback state
static uint8_t cb_rx_seq, cb_tx_seq;
static bool cb_rx_playing, cb_rx_primed, cb_rx_live;
static bool cb_speaker;
// The stream just (re)started: the speaker route is what its last user left, which may be a beep's own stream that
// had it on. The first block sends cb_speaker whatever it was, or the route (and the board's amplifier) stays on
static bool cb_speaker_unsent;
static uint8_t cb_bad_run;
static uint32_t cb_call_frames;		// frames played in this call (rx_underrun_at)
static uint8_t last_bits[VOCODER_BITS];
static bool have_last;

#if CONFIG_RX_AGC
static rx_agc_t agc;
static rx_agc_mode_t rx_mode;
static uint32_t rx_source;
static uint16_t rx_scope;
static bool cb_rx_good;

void ambeVoiceRxIdentity(rx_agc_mode_t mode, uint32_t source, uint16_t scope)
{
	rx_mode = mode;
	rx_source = source;
	rx_scope = scope;
}
#endif

static ambe_voice_stats_t stats;
static ambe_voice_mixer_t mixer;
static ambe_voice_mic_gate_t mic_gate;
static bool cb_mixing;
// Simplex: nothing is decoded while a transmission runs. A platform may keep the encoder's and the decoder's state in
// one block (hal_vocoder_t), so a decode then would cost the transmission its encoder. A call heard meanwhile plays as
// silence, and the decoder starts fresh once the transmission is over (cb_dec_fresh)
static bool cb_tx_on, cb_dec_fresh;
static uint16_t mic_gain_q8 = 256;	// ambeVoiceSetMicGainQ8: the mic samples times this / 256 before encoding
#if CONFIG_TX_DC_BLOCK
static dc_block_t mic_dc;		// the mic's DC, taken out before the gain: audio callback only
#endif
#if CONFIG_TX_MIC_LIMITER
static tx_level_t mic_level;
static uint16_t mic_low_q8;		// lowest limiter gain in the current transmission, audio callback only
static uint16_t tx_target[AMBE_TX_PROFILES];	// ambeVoiceSetTxTarget: any task
static uint8_t tx_profile_next;		// ambeVoiceTxProfile: the call task's, taken by source_begin
static uint8_t tx_profile;		// the running transmission's: source_begin, before tx_seq moves
#endif
#if CONFIG_TX_AGC2
// DMR's adaptive level (tx_agc2.h) in place of tx_level_process's when its target is set: audio callback only. Reset at
// the start of every transmission, and again if the target changes during one or comes back from Off
static tx_agc2_t mic_agc2;
static uint16_t mic_agc2_target;	// the target mic_agc2 was reset for; 0 while the shared leveler runs
_Static_assert(AUDIO_BLOCK_SAMPLES == TX_AGC2_N, "tx_agc2 takes one audio block a call");
#endif
#if CONFIG_TX_DEESS
// The de-esser after mic_agc2 (tx_deess.h), on its blocks only: audio callback only, reset with it
static tx_deess_t mic_deess;
_Static_assert(AUDIO_BLOCK_SAMPLES == TX_DEESS_N, "tx_deess takes one audio block a call");
#endif
static miclimit_t cb_spk_limit;		// decoded voice's gain on the speaker (spk_gain_q8; audio callback)
static volatile uint16_t spk_gain_q8 = MICLIMIT_UNITY;	// ambeVoiceSetSpkGainQ8
static bool test_signal;		// ambeVoiceSetTestSignal

static uint16_t test_phase;		// the test signal's phase (a full cycle is 65536) and its pitch step
static uint8_t test_blocks;
static uint8_t tx_prev[VOCODER_BITS];	// the transmission's previous frame (tx_repeats)
static bool tx_have_prev;
static uint32_t enc_opts = VOCODER_OPT_DEFAULT;	// ambeVoiceSetEncodeOptions: any task
static uint32_t cb_enc_opts;		// what the vocoder was last given (audio callback)
static bool cb_enc_opts_set;		// cb_enc_opts is valid

static void ensure_streaming(void)
{
	if (!streaming && aud != NULL) {
		// Our callback isn't installed yet: its state is the call task's until the start
		cb_speaker = false;
		STORE(cb_speaker_unsent, true);
		streaming = aud->start(ambeVoiceAudioBlock, NULL);
	}
}

// --- sink (call task) ---

static void rx_push(const uint8_t bits[VOCODER_BITS], uint8_t bad)
{
	uint8_t h = rx_head;
	if ((uint8_t)(h - LOAD(rx_tail)) >= AMBE_VOICE_QUEUE) {
		stats.rx_overflows++;
		return;
	}
	if ((uint8_t)(h + 1 - LOAD(rx_tail)) > stats.rx_queue_max) {
		stats.rx_queue_max = (uint8_t)(h + 1 - LOAD(rx_tail));
	}
	rx_entry_t *e = &rxq[h & (AMBE_VOICE_QUEUE - 1)];
#if CONFIG_RX_AGC
	e->source = rx_source;
	e->scope = rx_scope;
	e->mode = (uint8_t)rx_mode;
#endif
	e->seq = rx_seq;
	e->bad = bad;
	if (bits != NULL) {
		memcpy(e->bits, bits, VOCODER_BITS);
	}
	STORE(rx_head, (uint8_t)(h + 1));
}

#if CONFIG_VOICE_CAPTURE
// Written in the call task; the debug link reads count first, then entries below it
static ambe_cap_entry_t cap[AMBE_VOICE_CAP];
static volatile uint8_t cap_count, cap_want;

static void cap_put(const uint8_t *frame)
{
	uint8_t n = cap_count;
	if (n >= cap_want) {
		return;
	}
	cap[n].lost = frame == NULL ? 1u : 0u;
	if (frame != NULL) {
		memcpy(cap[n].frame, frame, sizeof cap[n].frame);
	} else {
		memset(cap[n].frame, 0, sizeof cap[n].frame);
	}
	cap_count = (uint8_t)(n + 1u);
}

void ambeVoiceCaptureArm(uint8_t n)
{
	cap_want = 0;
	cap_count = 0;
	cap_want = n < AMBE_VOICE_CAP ? n : (uint8_t)AMBE_VOICE_CAP;
}

uint8_t ambeVoiceCapture(const ambe_cap_entry_t **entries, uint8_t *want)
{
	*entries = cap;
	*want = cap_want;
	return cap_count;
}
#else
#define cap_put(frame) ((void)0)
#endif

static void sink_begin(const dmr_caller_t *caller, void *ctx)
{
#if CONFIG_RX_AGC
	if (caller != NULL)
		ambeVoiceRxIdentity(RX_AGC_DMR, caller->src, 0);
#else
	(void)caller;
#endif
	(void)ctx;
	rx_place = 0;
	rx_have_prev = false;
	STORE(rx_seq, (uint8_t)(rx_seq + 1));
	ensure_streaming();
}

static void sink_frame(const uint8_t ambe72[DMR_AMBE_FRAME_BYTES], void *ctx)
{
	(void)ctx;
	uint8_t bits[VOCODER_BITS];
	ambe_fec_result_t r;
	if (rx_end_seq == rx_seq) {
		sink_begin(NULL, NULL);	// frames with no call open: a new call
	}
	stats.rx_in++;
	cap_put(ambe72);
	ambeFecDecode(ambe72, bits, &r);
	if (r.c0_failed) {
		stats.rx_bad++;
		stats.rx_bad_at[rx_place]++;
	} else {
		stats.rx_bit_errors += r.errors;
		if (rx_have_prev && memcmp(bits, rx_prev, VOCODER_BITS) == 0) {
			stats.rx_repeats++;
		}
		memcpy(rx_prev, bits, VOCODER_BITS);
		rx_have_prev = true;
	}
	rx_push(bits, r.c0_failed ? 1 : 0);
	rx_place = (uint8_t)((rx_place + 1u) % 3u);
}

static void sink_lost(void *ctx)
{
	(void)ctx;
	stats.rx_lost++;
	cap_put(NULL);
	rx_push(NULL, 2);
	rx_place = (uint8_t)((rx_place + 1u) % 3u);
}

static void sink_end(void *ctx)
{
	(void)ctx;
	STORE(rx_end_seq, rx_seq);
}

// --- source (call task) ---

static void source_begin(void *ctx)
{
	(void)ctx;
#if CONFIG_TX_MIC_LIMITER
	STORE(tx_profile, LOAD(tx_profile_next));	// before the sequence moves: the callback reads it at the change
	STORE(tx_profile_next, (uint8_t)AMBE_TX_DMR);
#endif
	STORE(tx_seq, (uint8_t)(tx_seq + 1));
	STORE(tx_tail, LOAD(tx_head));	// drop what an earlier transmission left (next() also skips by sequence)
	ensure_streaming();
}

static bool source_next(uint8_t ambe72[DMR_AMBE_FRAME_BYTES], void *ctx)
{
	(void)ctx;
	for (;;) {
		uint8_t t = tx_tail;
		if (t == LOAD(tx_head)) {
			return false;
		}
		const tx_entry_t *e = &txq[t & (AMBE_VOICE_QUEUE - 1)];
		bool current = e->seq == tx_seq;
		if (current) {
			memcpy(ambe72, e->frame, AMBE_FRAME_BYTES);
		}
		STORE(tx_tail, (uint8_t)(t + 1));
		if (current) {
			return true;
		}
		// a frame left over from an earlier transmission: drop it
	}
}

static void source_end(void *ctx)
{
	(void)ctx;
	STORE(tx_end_seq, tx_seq);
}


// --- audio callback (audio task) ---

static void speaker(bool on)
{
	if (cb_speaker != on || LOAD(cb_speaker_unsent)) {
		cb_speaker = on;
		STORE(cb_speaker_unsent, false);
		if (aud != NULL && aud->speaker_pcm != NULL) {
			aud->speaker_pcm(on);
		}
	}
}

static bool voc_ok(void)
{
	return voc != NULL && voc->present();
}

// The test signal: a triangle wave at about -12 dBFS whose pitch moves to the next of five values every block (one
// vocoder frame, 20 ms). Consecutive frames then differ, so a stuck encoder, or a modem that sends one frame again,
// shows as repeats
static void test_block(int16_t *out)
{
	// 300, 500, 700, 1100 and 1500 Hz at 8 kHz, a cycle being 65536
	static const uint16_t step[5] = { 2458, 4096, 5734, 9011, 12288 };
	uint16_t inc = step[test_blocks];
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		int32_t tri = test_phase < 32768u ? (int32_t)test_phase - 16384 : 49151 - (int32_t)test_phase;
		out[i] = (int16_t)(tri / 2);	// +-8192
		test_phase = (uint16_t)(test_phase + inc);
	}
	test_blocks = (uint8_t)((test_blocks + 1u) % 5u);
}

// A frame to the speaker: silence while transmitting
static void decode(const uint8_t bits[VOCODER_BITS], int16_t *spk)
{
	if (cb_tx_on) {
		cb_dec_fresh = true;
		memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
		return;
	}
	if (cb_dec_fresh) {
		cb_dec_fresh = false;
		voc->reset();
	}
	voc->decode(bits, spk);
}

static void conceal(int16_t *spk)
{
	if (have_last && cb_bad_run < AMBE_VOICE_REPEAT && voc_ok()) {
		stats.rx_concealed++;
		decode(last_bits, spk);
	} else {
		stats.rx_silence++;
		memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
	}
	if (cb_bad_run < 255) {
		cb_bad_run++;
	}
}

static void rx_block(int16_t *spk)
{
	uint8_t seq = LOAD(rx_seq);
	if (seq != cb_rx_seq) {
		// a new call. The speaker route is off after an end or ambeVoiceStop(); re-send it in any case
#if CONFIG_RX_AGC
		rx_agc_end(&agc);
#endif
		cb_rx_seq = seq;
		cb_speaker = false;
		cb_rx_live = true;
		cb_rx_playing = false;
		cb_rx_primed = false;
		cb_bad_run = 0;
		cb_call_frames = 0;
		have_last = false;
		stats.rx_peak = 0;
		if (voc_ok()) {
			if (cb_tx_on) {
				cb_dec_fresh = true;	// not now: it would reset the encoder too (decode())
			} else {
				voc->reset();
			}
		}
	}
	// Drop entries of earlier calls
	uint8_t t = rx_tail, h = LOAD(rx_head);
	while (t != h && rxq[t & (AMBE_VOICE_QUEUE - 1)].seq != cb_rx_seq) {
		t++;
	}
	STORE(rx_tail, t);

	bool ended = LOAD(rx_end_seq) == cb_rx_seq;
	uint8_t queued = (uint8_t)(h - t);
#if CONFIG_RX_AGC
	if (queued != 0) {
		const rx_entry_t *first = &rxq[t & (AMBE_VOICE_QUEUE - 1)];
		if (!agc.started)
			rx_agc_begin(&agc, (rx_agc_mode_t)first->mode, first->source, first->scope);
		else
			rx_agc_identify(&agc, first->source, first->scope);
	}
#endif
	if (!cb_rx_live) {
		memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
		return;
	}
	if (!cb_rx_primed) {
		if (queued >= AMBE_VOICE_PRIME || (ended && queued > 0)) {
			cb_rx_primed = true;
			cb_rx_playing = true;
			stats.rx_calls++;
			speaker(true);
		} else {
			if (ended) {
				cb_rx_live = false;	// a call that ended before playing anything
			}
			memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
			return;
		}
	}
	if (queued == 0) {
		if (ended) {
			cb_rx_live = false;
			cb_rx_playing = false;
			speaker(false);
			memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
		} else {
			stats.rx_underruns++;
			stats.rx_underrun_at = cb_call_frames;
			conceal(spk);
		}
		return;
	}
	const rx_entry_t *e = &rxq[t & (AMBE_VOICE_QUEUE - 1)];
	if (e->bad == 0) {
		memcpy(last_bits, e->bits, VOCODER_BITS);
		have_last = true;
		cb_bad_run = 0;
		STORE(rx_tail, (uint8_t)(t + 1));
		stats.rx_frames++;
		cb_call_frames++;
		if (voc_ok()) {
			decode(last_bits, spk);
#if CONFIG_RX_AGC
			cb_rx_good = !cb_tx_on;
#endif
			// A decoder fed the wrong bits plays silence with every counter clean (a codec reading stale voice RAM)
			for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
				uint32_t a = (uint32_t)(spk[i] < 0 ? -spk[i] : spk[i]);
				if (a > stats.rx_peak) {
					stats.rx_peak = a;
				}
			}
		} else {
			memset(spk, 0, AUDIO_BLOCK_SAMPLES * sizeof(int16_t));
		}
	} else {
		STORE(rx_tail, (uint8_t)(t + 1));
		conceal(spk);
	}
}

#if CONFIG_AUDIO_PROBE
// The mic statistics (ambe_voice_stats_t.tx_mic_*): histograms of the blocks' levels and zero crossings, the audio
// callback only
#define MIC_LEVEL_BINS	32u	// floor(log2(mean square)): 3 dB a bin
#define MIC_ZC_BINS	21u	// zero crossings / 8
static uint16_t mic_level_hist[MIC_LEVEL_BINS];
static uint16_t mic_zc_hist[MIC_ZC_BINS];
static int16_t mic_prev;		// the last sample of the previous block

// The bin holding the given fraction (per 1000) of the counts
static uint32_t hist_at(const uint16_t *h, uint32_t bins, uint32_t total, uint32_t permille)
{
	uint32_t want = (total * permille + 999u) / 1000u, sum = 0;
	for (uint32_t i = 0; i < bins; i++) {
		sum += h[i];
		if (sum >= want && sum > 0) {
			return i;
		}
	}
	return bins - 1u;
}

static void mic_stats(const int16_t *mic)
{
	int32_t mean = 0;
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		mean += mic[i];
	}
	mean /= AUDIO_BLOCK_SAMPLES;
	if (stats.tx_mic_blocks == 0) {
		mic_prev = mic[0];
	}
	// The level from the sample-to-sample difference: a first-order high pass (gain 2 sin(pi f / 8 kHz)) that leaves
	// mains hum and rumble 30 dB down and the voice band within about 6 dB of flat
	uint64_t e = 0;
	uint32_t zc = 0;
	bool neg = mic[0] < mean;
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		int32_t v = mic[i] - mean, d = (int32_t)mic[i] - mic_prev;
		mic_prev = mic[i];
		e += (uint64_t)((int64_t)d * d);
		if ((v < 0) != neg) {
			neg = v < 0;
			zc++;
		}
	}
	uint32_t ms = (uint32_t)(e / AUDIO_BLOCK_SAMPLES), bin = 0;
	while (ms > 1u && bin < MIC_LEVEL_BINS - 1u) {
		ms >>= 1;
		bin++;
	}
	if (stats.tx_mic_blocks == 0) {	// a new transmission, or ambeVoiceResetStats
		memset(mic_level_hist, 0, sizeof mic_level_hist);
		memset(mic_zc_hist, 0, sizeof mic_zc_hist);
	}
	if (stats.tx_mic_blocks >= 0xFFFFu) {
		return;	// 21 minutes: the counters would wrap
	}
	mic_level_hist[bin]++;
	mic_zc_hist[zc / 8u < MIC_ZC_BINS ? zc / 8u : MIC_ZC_BINS - 1u]++;
	uint32_t n = ++stats.tx_mic_blocks;
	uint32_t loud = hist_at(mic_level_hist, MIC_LEVEL_BINS, n, 900u);
	stats.tx_mic_level_db = 3u * loud;
	stats.tx_mic_spread_db = 3u * (loud - hist_at(mic_level_hist, MIC_LEVEL_BINS, n, 100u));
	stats.tx_mic_zc = 8u * hist_at(mic_zc_hist, MIC_ZC_BINS, n, 500u) + 4u;
}
#endif

#if CONFIG_TX_MIC_LIMITER
static uint16_t tx_target_of(uint8_t profile)
{
	return profile < AMBE_TX_PROFILES ? LOAD(tx_target[profile]) : 0u;
}
#endif

static void tx_block(const int16_t *mic)
{
	uint8_t seq = LOAD(tx_seq);
	cb_tx_on = LOAD(tx_end_seq) != seq;
	if (!cb_tx_on) {
		return;	// not transmitting
	}
	if (seq != cb_tx_seq) {
		cb_tx_seq = seq;
#if CONFIG_AUDIO_PROBE
		stats.tx_mic_level_db = stats.tx_mic_spread_db = stats.tx_mic_zc = stats.tx_mic_blocks = 0;
		stats.tx_mic_peak = 0;
#endif
		if (voc_ok()) {
			voc->reset();	// fresh encoder: the first frame of a transmission
		}
		stats.tx_enc_peak = stats.tx_limited_blocks = 0;
		stats.tx_mic_muted = 0;
		mic_auto_begin();
		uint16_t gain_q8 = LOAD(mic_gain_q8);
		stats.tx_gain_q16 = (uint32_t)gain_q8 << 8;
#if CONFIG_TX_MIC_LIMITER
		tx_level_reset(&mic_level, stats.tx_gain_q16);
		stats.tx_mic_low_q8 = mic_low_q8 = gain_q8;
		stats.tx_profile = LOAD(tx_profile);
#endif
#if CONFIG_TX_AGC2
		mic_agc2_target = tx_target_of((uint8_t)stats.tx_profile);
		tx_agc2_reset(&mic_agc2, tx_agc2_target_db10(mic_agc2_target), tx_agc2_q8_db10(gain_q8));
		stats.tx_agc2 = 0;
		stats.tx_agc2_capped = 0;
		stats.tx_agc2_held = 0;
#endif
#if CONFIG_TX_DEESS
		tx_deess_reset(&mic_deess);
		stats.tx_deess_blocks = 0;
#endif
		tx_have_prev = false;
		test_blocks = 0;
#if CONFIG_TX_DC_BLOCK
		dc_block_reset(&mic_dc);
#endif
	}
	// Options change only between frames, in this task, so both halves of a frame see the same ones
	uint32_t opts = LOAD(enc_opts);
#if CONFIG_TX_MIC_LIMITER
	uint16_t target = tx_target_of((uint8_t)stats.tx_profile);
	stats.tx_target_rms = target;
	if (target != 0) {
		opts &= ~VOCODER_OPT_AGC;	// the leveler sets the level: the codec's AGC would undo it
	}
#endif
	if (voc_ok() && voc->set_options != NULL && (!cb_enc_opts_set || opts != cb_enc_opts)) {
		voc->set_options(opts);
		cb_enc_opts = opts;
		cb_enc_opts_set = true;
	}
#if CONFIG_AUDIO_PROBE
	mic_stats(mic);
	uint16_t mic_peak = tx_level_measure(mic, AUDIO_BLOCK_SAMPLES, false).peak;
	if (mic_peak > stats.tx_mic_peak) {
		stats.tx_mic_peak = mic_peak;
	}
#endif
	uint8_t bits[VOCODER_BITS];
	static int16_t scaled[AUDIO_BLOCK_SAMPLES];	// the audio callback only (off its stack)
	// A beep on the speaker is in the mic's samples too: the block goes out as silence. Not a block the test signal
	// replaces (below): that one isn't the mic's, so it isn't counted either
	bool replaced = LOAD(test_signal);
	ambe_voice_mic_gate_t gate = LOAD(mic_gate);
	bool gated = false;
	if (!replaced && gate != NULL && gate()) {
		memset(scaled, 0, sizeof(scaled));
		mic = scaled;
		stats.tx_mic_muted++;
		gated = true;
	}
	if (LOAD(test_signal)) {
		test_block(scaled);
		mic = scaled;
	}
	uint16_t enc_peak;
	if (gated) {
		// Silence for a beep's echo: the limiter's gain, its lowest-gain record and the limited count stay as they
		// were, so the speech after the beep starts at the gain it had before it
		enc_peak = 0;
	} else {
		mic_auto_block(mic, AUDIO_BLOCK_SAMPLES);
#if CONFIG_TX_DC_BLOCK
		// A board's mic can carry a steady offset (a thousand counts and more): the leveler would take it for speech
		// level and the manual gain would multiply it, so it goes before both. Only the mic's own blocks feed the
		// estimate, not the test signal
		if (!LOAD(test_signal)) {
			dc_block_process(&mic_dc, mic, scaled, AUDIO_BLOCK_SAMPLES);
			mic = scaled;
		}
#endif
		uint16_t gain_q8 = LOAD(mic_gain_q8);
		stats.tx_gain_q16 = (uint32_t)gain_q8 << 8;
#if CONFIG_TX_MIC_LIMITER
#if CONFIG_TX_AGC2
		// DMR with a target only: Off (the manual gain), NXDN and YSF keep tx_level_process
		if (stats.tx_profile == AMBE_TX_DMR && target != 0) {
			if (target != mic_agc2_target) {
				mic_agc2_target = target;
				tx_agc2_reset(&mic_agc2, tx_agc2_target_db10(target), tx_agc2_q8_db10(gain_q8));
#if CONFIG_TX_DEESS
				tx_deess_reset(&mic_deess);
#endif
			}
			uint32_t held_before = mic_agc2.held;
			uint32_t g = tx_agc2_process(&mic_agc2, mic, scaled, tx_agc2_target_db10(target),
						     tx_agc2_q8_db10(gain_q8), target, &enc_peak);
			stats.tx_agc2_held += mic_agc2.held - held_before;
#if CONFIG_TX_DEESS
			// after the leveler, so it can't undo the cut; enc_peak follows a block it changed
			uint32_t cut_before = mic_deess.cut_blocks;
			tx_deess_process(&mic_deess, scaled, tx_agc2_target_db10(target), &enc_peak);
			stats.tx_deess_blocks += mic_deess.cut_blocks - cut_before;	// the whole over, across restarts
#endif
			// the legacy leveler's state follows, so a target turned Off mid-transmission goes on from this gain
			mic_level.gain_q16 = g;
			mic_level.limited_blocks = mic_agc2.limited;
			stats.tx_agc2 = 1;
			stats.tx_agc2_capped = mic_agc2.capped;
		} else {
			mic_agc2_target = 0;	// a target back from Off starts tx_agc2 (and the de-esser) afresh
			enc_peak = tx_level_process(&mic_level, mic, scaled, AUDIO_BLOCK_SAMPLES, stats.tx_gain_q16,
						    target, NULL);
		}
#else
		enc_peak = tx_level_process(&mic_level, mic, scaled, AUDIO_BLOCK_SAMPLES, stats.tx_gain_q16, target, NULL);
#endif
		stats.tx_gain_q16 = mic_level.gain_q16;
		stats.tx_limited_blocks = mic_level.limited_blocks;
#if CONFIG_TX_AGC2
		uint32_t applied = mic_level.gain_q16 >> 8;
		uint16_t applied_q8 = (uint16_t)(applied > 0xFFFFu ? 0xFFFFu : applied);
#else
		uint16_t applied_q8 = (uint16_t)(mic_level.gain_q16 >> 8);
#endif
		if (applied_q8 < mic_low_q8) {
			mic_low_q8 = applied_q8;
		}
		stats.tx_mic_low_q8 = mic_low_q8;
		mic = scaled;
#else
		if (gain_q8 != 256) {
			for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
				scaled[i] = fxp_sat16((int32_t)mic[i] * gain_q8 / 256);
			}
			mic = scaled;
		}
		enc_peak = tx_level_measure(mic, AUDIO_BLOCK_SAMPLES, false).peak;
#endif
	}
	if (enc_peak > stats.tx_enc_peak) {
		stats.tx_enc_peak = enc_peak;
	}
	if (voc_ok()) {
		voc->encode(mic, bits);
	} else {
		memset(bits, 0, sizeof bits);
	}
	if (tx_have_prev && memcmp(bits, tx_prev, VOCODER_BITS) == 0) {
		stats.tx_repeats++;
	}
	memcpy(tx_prev, bits, VOCODER_BITS);
	tx_have_prev = true;
	uint8_t h = tx_head;
	if ((uint8_t)(h - LOAD(tx_tail)) >= AMBE_VOICE_QUEUE) {
		stats.tx_overflows++;
		return;
	}
	tx_entry_t *e = &txq[h & (AMBE_VOICE_QUEUE - 1)];
	e->seq = seq;
	ambeFecEncode(bits, e->frame);
	STORE(tx_head, (uint8_t)(h + 1));
	stats.tx_frames++;
}

void ambeVoiceAudioBlock(const int16_t *mic, int16_t *spk, void *ctx)
{
	(void)ctx;
	// DMR is simplex: TX first (a fresh transmission resets the vocoder), then RX playback (silent while transmitting)
	tx_block(mic);
#if CONFIG_RX_AGC
	cb_rx_good = false;
#endif
	rx_block(spk);
	// the voice's gain before the beeps are mixed in
	miclimit_play_block(&cb_spk_limit, LOAD(spk_gain_q8), cb_rx_playing, spk, AUDIO_BLOCK_SAMPLES);
#if CONFIG_RX_AGC
	if (agc.started) {
		if (!cb_rx_live || cb_tx_on)
			rx_agc_end(&agc);
		else if (cb_rx_playing)
			rx_agc_process(&agc, spk, cb_rx_good);
	}
#endif
	ambe_voice_mixer_t mix = LOAD(mixer);
	if (mix != NULL && mix(spk)) {
		cb_mixing = true;
		speaker(true);
	} else if (cb_mixing) {
		cb_mixing = false;
		if (!cb_rx_playing) {
			speaker(false);
		}
	}
	if (LOAD(cb_speaker_unsent)) {
		speaker(cb_speaker);
	}
}

// --- set-up ---

void ambeVoiceSetMicGainQ8(uint16_t q8)
{
	STORE(mic_gain_q8, q8);
}

void ambeVoiceSetTxTarget(ambe_tx_profile_t profile, uint16_t target_rms)
{
#if CONFIG_TX_MIC_LIMITER
	if (profile < AMBE_TX_PROFILES) {
		STORE(tx_target[profile], target_rms);
	}
#else
	(void)profile;
	(void)target_rms;
#endif
}

uint16_t ambeVoiceTxTarget(ambe_tx_profile_t profile)
{
#if CONFIG_TX_MIC_LIMITER
	return tx_target_of((uint8_t)profile);
#else
	(void)profile;
	return 0;
#endif
}

void ambeVoiceTxProfile(ambe_tx_profile_t profile)
{
#if CONFIG_TX_MIC_LIMITER
	STORE(tx_profile_next, (uint8_t)(profile < AMBE_TX_PROFILES ? profile : AMBE_TX_DMR));
#else
	(void)profile;
#endif
}

void ambeVoiceSetMicGain(uint8_t step)
{
	ambeVoiceSetMicGainQ8(mic_gain_step_q8(step));
}

void ambeVoiceSetEncodeOptions(uint32_t opts)
{
	STORE(enc_opts, opts);
}

uint32_t ambeVoiceEncodeOptions(void)
{
	return LOAD(enc_opts) & ambeVoiceEncodeOptionsSupported();
}

uint32_t ambeVoiceEncodeOptionsSupported(void)
{
	return voc != NULL && voc->options != NULL && voc->set_options != NULL ? voc->options() : 0;
}

static const dmr_voice_sink_t sink = {
	.begin = sink_begin, .frame = sink_frame, .lost = sink_lost, .end = sink_end, .ctx = NULL,
};
static const dmr_voice_source_t source = {
	.begin = source_begin, .next = source_next, .end = source_end,
	.ctx = NULL,
};

void ambeVoiceInit(const hal_audio_t *audio, const hal_vocoder_t *vocoder)
{
	aud = audio;
	voc = vocoder;
	cb_enc_opts_set = false;	// a new vocoder is told the options before its first frame
}

const dmr_voice_sink_t *ambeVoiceSink(void)
{
	return &sink;
}

const dmr_voice_source_t *ambeVoiceSource(void)
{
	return &source;
}

void ambeVoiceStop(void)
{
	STORE(rx_end_seq, rx_seq);
	STORE(tx_end_seq, tx_seq);
	if (streaming && aud != NULL) {
		aud->stop();
		if (aud->speaker_pcm != NULL) {
			aud->speaker_pcm(false);
		}
	}
	streaming = false;
	cb_enc_opts_set = false; // another local codec user may change HAL options while stopped
#if CONFIG_RX_AGC
	rx_agc_end(&agc);
	ambeVoiceRxIdentity(RX_AGC_DMR, 0, 0);
#endif
}

void ambeVoiceStart(void)
{
	ensure_streaming();
}

bool ambeVoiceStreaming(void)
{
	return streaming;
}

void ambeVoiceSetMixer(ambe_voice_mixer_t m)
{
	STORE(mixer, m);
}

void ambeVoiceSetMicGate(ambe_voice_mic_gate_t g)
{
	STORE(mic_gate, g);
}

void ambeVoiceSetSpkGainQ8(uint16_t q8)
{
	STORE(spk_gain_q8, q8);
}

ambe_voice_mic_gate_t ambeVoiceMicGate(void)
{
	return LOAD(mic_gate);
}


void ambeVoiceSetTestSignal(bool on)
{
	STORE(test_signal, on);
}

bool ambeVoiceTestSignal(void)
{
	return LOAD(test_signal);
}

void ambeVoiceResetStats(void)
{
	memset(&stats, 0, sizeof(stats));
}

void ambeVoiceGetStats(ambe_voice_stats_t *out)
{
	*out = stats;
}
