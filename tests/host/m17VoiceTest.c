// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// M17 voice (core/m17/m17_voice.c) and the Codec 2 benchmark (core/m17/m17_bench.c) on the host: the benchmark's
// hashes, which the radio's run is checked against; the synthesized test speech through the encoder, the transmit
// queue, the receive queue and the decoder, bit for bit as the codec alone; priming, a call shorter than the
// priming, a late frame, a new call, a full queue.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "config.h"
#include "audio/rx_agc.h"
#include "m17/m17_bench.h"
#include "m17/m17_voice.h"
#include "dsp/tx_level.h"
#include "dsp/dc_block.h"
#if CONFIG_TX_AGC2
#include "dsp/tx_agc2.h"
#if CONFIG_TX_DEESS
#include "dsp/tx_deess.h"
#endif
#endif

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t fnv(uint32_t h, const void *p, size_t n)
{
	const uint8_t *b = p;

	while (n--) {
		h ^= *b++;
		h *= 16777619u;
	}
	return h;
}
#define FNV0	2166136261u

// FNV-1a of the Codec 2 bits of tests/data/voice/test_transmission.pcm: a regression of the whole codec on speech
#define SPEECH_BITS_HASH	0xf7a75934u
// The same through the transmit path at unity gain: the mic's DC taken out first (dsp/dc_block.h)
#define SPEECH_DC_BITS_HASH	0xe9fa65ceu

// ── The benchmark, with a clock that ticks once per read ──
static uint32_t clock_now, pauses;
static uint32_t tick(void) { return clock_now++; }
static void pause_cb(void) { pauses++; }

static void testBench(void)
{
	static m17_bench_mem_t mem;
	m17_bench_io_t io = { tick, pause_cb };
	m17_bench_result_t r;

	m17_bench_run(&mem, &io, &r);
	printf("bench: enc %08x dec %08x\n", r.enc_hash, r.dec_hash);
	CHECK(r.enc_frames == M17_BENCH_ENC_FRAMES && r.dec_frames == M17_BENCH_DEC_FRAMES, "frames %u %u", r.enc_frames,
	      r.dec_frames);
	CHECK(r.enc_hash == M17_BENCH_ENC_HASH, "the encoder's bits as codec2-fixed-point's reference: %08x", r.enc_hash);
	CHECK(r.dec_hash == M17_BENCH_DEC_HASH, "the decoder's samples: %08x", r.dec_hash);
	CHECK(m17_bench_ok(&r), "the run is good");
	CHECK(r.enc_us == M17_BENCH_ENC_FRAMES && r.enc_max_us == 1 && r.dec_us == M17_BENCH_DEC_FRAMES,
	      "each frame timed once: %u %u %u", r.enc_us, r.enc_max_us, r.dec_us);
	CHECK(pauses == M17_BENCH_ENC_FRAMES + M17_BENCH_DEC_FRAMES, "a pause after each frame: %u", pauses);
	io.pause = NULL;
	m17_bench_run(&mem, &io, &r);
	CHECK(m17_bench_ok(&r), "without a pause");
}

// ── Voice ──
static m17_voice_mem_t vmem;
static c2fxp_encoder_t ref_enc;
static c2fxp_decoder_t ref_dec;

static int16_t *load_pcm(const char *path, size_t *blocks)
{
	FILE *f = fopen(path, "rb");
	int16_t *p = NULL;
	long n;

	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	p = malloc((size_t)n);
	if (p && fread(p, 1, (size_t)n, f) != (size_t)n) {
		free(p);
		p = NULL;
	}
	fclose(f);
	*blocks = (size_t)n / (M17_VOICE_SAMPLES * 2);
	return p;
}

static bool silent(const int16_t *s)
{
	for (int i = 0; i < M17_VOICE_SAMPLES; i++)
		if (s[i])
			return false;
	return true;
}

// Two frames, a stream frame's payload, the way the engine takes them; false with fewer queued
static bool take(uint8_t payload[M17_STREAM_BYTES])
{
	if (!m17_voice_tx_next(payload))
		return false;
	return m17_voice_tx_next(&payload[M17_VOICE_BYTES]);
}

static void testSpeech(void)
{
	size_t blocks = 0;
	int16_t *pcm = load_pcm("../data/voice/test_transmission.pcm", &blocks);
	int16_t spk[M17_VOICE_SAMPLES], want[M17_VOICE_SAMPLES];
	m17_voice_stats_t st;

	CHECK(pcm != NULL && blocks == 104, "the test speech: %zu blocks", blocks);
	if (!pcm)
		return;
	size_t nframes = blocks / 2;
	uint8_t (*pl)[M17_STREAM_BYTES] = calloc(nframes, M17_STREAM_BYTES);

	// Transmit: a block per 20 ms, the engine takes a stream frame every other block
	m17_voice_begin(&vmem);
	m17_voice_tx(true);
	c2fxp_encoder_init(&ref_enc);
	uint32_t h = FNV0;
	size_t taken = 0;
	bool same = true;
	for (size_t b = 0; b < blocks; b++) {
		uint8_t bits[M17_VOICE_BYTES];
		const int16_t *mic = &pcm[b * M17_VOICE_SAMPLES];
		c2fxp_encode(&ref_enc, bits, mic);
		h = fnv(h, bits, sizeof bits);
		CHECK(!m17_voice_block(mic, spk), "nothing plays while transmitting");
		CHECK(silent(spk), "the speaker is quiet while transmitting");
		if ((b & 1) && taken < nframes && take(pl[taken]))
			taken++;
	}
	printf("speech bits %08x\n", h);
	CHECK(h == SPEECH_BITS_HASH, "the codec's bits for the test speech: %08x", h);
	CHECK(taken == nframes, "a stream frame per 40 ms: %zu of %zu", taken, nframes);
	uint8_t rest[M17_STREAM_BYTES];
	CHECK(!take(rest), "nothing left over");
	m17_voice_stats(&st);
	CHECK(st.tx_encoded == blocks && st.tx_frames == blocks && st.tx_dropped == 0, "tx stats %u %u %u", st.tx_encoded,
	      st.tx_frames, st.tx_dropped);

	// The payloads hold the codec's own bits for the mic with its DC taken out, in order
	dc_block_t dc;
	dc_block_reset(&dc);
	c2fxp_encoder_init(&ref_enc);
	for (size_t b = 0; b < blocks; b++) {
		uint8_t bits[M17_VOICE_BYTES];
		int16_t in[M17_VOICE_SAMPLES];
		dc_block_process(&dc, &pcm[b * M17_VOICE_SAMPLES], in, M17_VOICE_SAMPLES);
		c2fxp_encode(&ref_enc, bits, in);
		same &= !memcmp(bits, &pl[b / 2][(b & 1) * M17_VOICE_BYTES], M17_VOICE_BYTES);
	}
	CHECK(same, "the stream frames carry the codec's frames in order");

	// Receive: a stream frame every 40 ms, a block every 20 ms. Playback starts after the priming; every block played is
	// the codec's own decode of that frame
	m17_voice_tx(false);
	c2fxp_decoder_init(&ref_dec);
	size_t played = 0, quiet_lead = 0, f = 0;
	same = true;
	for (size_t b = 0; b < blocks + 8; b++) {
		if (!(b & 1) && f < nframes) {
			m17_voice_rx(pl[f], f == 0);
			f++;
			if (f == nframes)
				m17_voice_rx_end();
		}
		bool on = m17_voice_block(NULL, spk);
		if (played < blocks && !(played == 0 && silent(spk))) {
			if (!on)
				same = false;	// the speaker route follows the sound
			c2fxp_decode(&ref_dec, want, &pl[played / 2][(played & 1) * M17_VOICE_BYTES]);
			same &= !memcmp(spk, want, sizeof spk);
			played++;
		} else if (played == 0) {
			quiet_lead++;
			CHECK(!on, "not playing while priming (block %zu)", b);
		} else {
			CHECK(silent(spk) && !on, "silence after the call, not playing (block %zu)", b);
		}
	}
	CHECK(same && played == blocks, "every frame decoded as the codec decodes it: %zu of %zu", played, blocks);
	CHECK(quiet_lead == M17_VOICE_PRIME / 2u, "playback waits for the priming: %zu quiet blocks", quiet_lead);
	m17_voice_stats(&st);
	CHECK(st.rx_in == blocks && st.rx_frames == blocks && st.rx_calls == 1 && st.rx_underruns == 0 &&
	      st.rx_overflows == 0, "rx stats in %u played %u calls %u under %u over %u", st.rx_in, st.rx_frames,
	      st.rx_calls, st.rx_underruns, st.rx_overflows);
	m17_voice_end();
	CHECK(!m17_voice_block(NULL, spk), "ended: not playing");
	CHECK(silent(spk), "ended: silence");
	m17_voice_rx(pl[0], true);
	CHECK(!take(rest), "ended: nothing taken");
	free(pl);
	free(pcm);
}

// A payload: any bits decode to something, and a frame's bits differ from the next one's
static void payload(uint8_t *p, unsigned n)
{
	for (int i = 0; i < M17_STREAM_BYTES; i++)
		p[i] = (uint8_t)(n * 37u + (unsigned)i * 11u);
}

static void testQueue(void)
{
	uint8_t p[M17_STREAM_BYTES];
	int16_t spk[M17_VOICE_SAMPLES];
	m17_voice_stats_t st, st0;

	// A call of one stream frame, shorter than the priming: it plays once it ended
	m17_voice_begin(&vmem);
	m17_voice_stats(&st0);
	payload(p, 1);
	m17_voice_rx(p, true);
	m17_voice_block(NULL, spk);
	CHECK(silent(spk), "one frame queued: priming");
	m17_voice_rx_end();
	int n = 0;
	for (int i = 0; i < 4; i++) {
		m17_voice_block(NULL, spk);
		n += !silent(spk);
	}
	m17_voice_stats(&st);
	CHECK(n == 2 && st.rx_frames - st0.rx_frames == 2 && st.rx_underruns == st0.rx_underruns, "a short call plays out: %u",
	      st.rx_frames - st0.rx_frames);

	// A late frame: the last one plays again once, then silence, then the call goes on
	st0 = st;
	for (unsigned k = 0; k < 2; k++) {
		payload(p, 10 + k);
		m17_voice_rx(p, k == 0);
	}
	for (int i = 0; i < 4; i++)
		m17_voice_block(NULL, spk);
	m17_voice_stats(&st);
	CHECK(st.rx_frames - st0.rx_frames == 4, "primed and played: %u", st.rx_frames - st0.rx_frames);
	m17_voice_block(NULL, spk);
	CHECK(!silent(spk), "the first late block repeats the last frame");
	m17_voice_block(NULL, spk);
	CHECK(silent(spk), "the second is silence");
	m17_voice_stats(&st);
	CHECK(st.rx_underruns - st0.rx_underruns == 2 && st.rx_concealed - st0.rx_concealed == 2, "two underruns: %u",
	      st.rx_underruns - st0.rx_underruns);
	payload(p, 12);
	m17_voice_rx(p, false);
	m17_voice_block(NULL, spk);
	m17_voice_stats(&st);
	CHECK(st.rx_frames - st0.rx_frames == 5, "the call goes on without priming again");

	// A new call while the last one's frames wait: they are dropped, the new one primes
	st0 = st;
	m17_voice_rx(p, false);
	payload(p, 20);
	m17_voice_rx(p, true);
	m17_voice_block(NULL, spk);	// the old call's frames are dropped for the new call
	m17_voice_block(NULL, spk);
	m17_voice_stats(&st);
	CHECK(st.rx_frames == st0.rx_frames && st.rx_calls == st0.rx_calls, "the new call waits for its priming");
	payload(p, 21);
	m17_voice_rx(p, false);
	m17_voice_block(NULL, spk);
	m17_voice_stats(&st);
	CHECK(st.rx_calls == st0.rx_calls + 1 && st.rx_frames == st0.rx_frames + 1, "the new call plays: calls %u frames %u",
	      st.rx_calls - st0.rx_calls, st.rx_frames - st0.rx_frames);

	// A full queue drops what doesn't fit
	m17_voice_begin(&vmem);
	for (unsigned k = 0; k < M17_VOICE_QUEUE / 2 + 2; k++) {
		payload(p, k);
		m17_voice_rx(p, k == 0);
	}
	m17_voice_stats(&st);
	CHECK(st.rx_overflows - st0.rx_overflows == 4, "a full queue drops 4: %u", st.rx_overflows - st0.rx_overflows);

	// Transmit: the engine falling behind drops frames, and one frame is not a stream frame
	m17_voice_stats(&st0);
	m17_voice_tx(true);
	for (int i = 0; i < M17_VOICE_TX_QUEUE + 3; i++)
		m17_voice_block(NULL, spk);
	m17_voice_stats(&st);
	CHECK(st.tx_dropped - st0.tx_dropped == 3, "tx drops 3: %u", st.tx_dropped - st0.tx_dropped);
	for (int i = 0; i < M17_VOICE_TX_QUEUE / 2; i++)
		CHECK(take(p), "take %d", i);
	CHECK(!take(p), "empty");
	m17_voice_block(NULL, spk);
	CHECK(m17_voice_tx_next(p), "one frame");
	CHECK(!m17_voice_tx_next(p), "then none");

	// A new transmission: what the last one left is not sent
	m17_voice_block(NULL, spk);
	m17_voice_block(NULL, spk);
	m17_voice_tx(false);
	m17_voice_tx(true);
	CHECK(!m17_voice_tx_next(p), "the frames left from before dropped");
	m17_voice_block(NULL, spk);
	CHECK(m17_voice_tx_next(p), "the new transmission's frame");
	m17_voice_end();
}

// The mic gate (radio-features.md 4): a block the radio mutes (a beep the mic heard: mic NULL) is encoded as digital
// silence, whatever the mic held, and counted in tx_mic_muted; it leaves the leveler and the peak alone. The first
// block after the gate is the mic's again. A new transmission starts the count afresh
static void testMicGate(void)
{
	int16_t spk[M17_VOICE_SAMPLES], tone[M17_VOICE_SAMPLES], z[M17_VOICE_SAMPLES] = { 0 };
	uint8_t bits[M17_VOICE_BYTES], ref[M17_VOICE_BYTES];
	m17_voice_stats_t st;
	bool same = true;

	for (int k = 0; k < M17_VOICE_SAMPLES; k++)
		tone[k] = (int16_t)(12000.0 * sin(2.0 * M_PI * 1000.0 * k / 8000.0));	// a talk permit's 1 kHz
	m17_voice_begin(&vmem);
	m17_voice_tx(true);
	c2fxp_encoder_init(&ref_enc);
	for (int b = 0; b < 6; b++) {
		m17_voice_block(NULL, spk);	// muted: the beep's blocks
		c2fxp_encode(&ref_enc, ref, z);
		CHECK(m17_voice_tx_next(bits), "muted block %d encoded", b);
		same = same && !memcmp(bits, ref, sizeof bits);
	}
	CHECK(same, "muted blocks are the encoder's silence");
	m17_voice_stats(&st);
	CHECK(st.tx_mic_muted == 6 && st.tx_mic_peak == 0 && st.tx_gain_q16 == TX_LEVEL_UNITY,
	      "muted %u, peak %u, gain %u", st.tx_mic_muted, st.tx_mic_peak, st.tx_gain_q16);
	// The first word after the gate goes to the encoder
	m17_voice_block(tone, spk);
	c2fxp_encode(&ref_enc, ref, z);
	CHECK(m17_voice_tx_next(bits) && memcmp(bits, ref, sizeof bits) != 0, "the first word is encoded");
	m17_voice_stats(&st);
	CHECK(st.tx_mic_muted == 6 && st.tx_mic_peak >= 11000, "muted %u, peak %u", st.tx_mic_muted, st.tx_mic_peak);
	m17_voice_tx(false);
	m17_voice_tx(true);
	m17_voice_block(tone, spk);
	m17_voice_stats(&st);
	CHECK(st.tx_mic_muted == 0, "a new transmission: muted %u", st.tx_mic_muted);
	m17_voice_tx(false);
	m17_voice_end();
}

// The silence frame the engine fills with is what the encoder settles to on digital silence, and decodes near silent
static void testSilence(void)
{
	int16_t z[M17_VOICE_SAMPLES] = { 0 }, o[M17_VOICE_SAMPLES];
	uint8_t bits[M17_VOICE_BYTES];
	int peak = 0;

	c2fxp_encoder_init(&ref_enc);
	for (int i = 0; i < 6; i++)
		c2fxp_encode(&ref_enc, bits, z);
	CHECK(!memcmp(bits, m17_voice_silence, sizeof bits), "m17_voice_silence is the encoder's silence");
	c2fxp_decoder_init(&ref_dec);
	for (int i = 0; i < 10; i++) {
		c2fxp_decode(&ref_dec, o, m17_voice_silence);
		for (int k = 0; k < M17_VOICE_SAMPLES; k++)
			if (abs(o[k]) > peak)
				peak = abs(o[k]);
	}
	CHECK(peak < 100, "it decodes near silent: peak %d", peak);
}

// The mic leveling: a target lifts quiet speech; the manual gain scales it; 0 with unity is the mic as it comes
static double tx_rms(const int16_t *pcm, size_t blocks, uint16_t target, uint16_t manual_q8, uint32_t *hash)
{
	int16_t spk[M17_VOICE_SAMPLES], o[M17_VOICE_SAMPLES];
	uint8_t bits[M17_VOICE_BYTES];
	double sum = 0;
	size_t n = 0;

	m17_voice_set_tx_level(target, manual_q8);
	m17_voice_begin(&vmem);
	m17_voice_tx(true);
	c2fxp_decoder_init(&ref_dec);
	*hash = FNV0;
	for (size_t b = 0; b < blocks; b++) {
		m17_voice_block(&pcm[b * M17_VOICE_SAMPLES], spk);
		while (m17_voice_tx_next(bits)) {
			*hash = fnv(*hash, bits, sizeof bits);
			c2fxp_decode(&ref_dec, o, bits);
			for (int k = 0; b >= blocks / 2 && k < M17_VOICE_SAMPLES; k++, n++)
				sum += (double)o[k] * o[k];
		}
	}
	m17_voice_end();
	m17_voice_set_tx_level(0, 256);
	return n ? sqrt(sum / (double)n) : 0;
}

static void testLevel(void)
{
	size_t blocks;
	int16_t *pcm = load_pcm("../data/voice/test_transmission.pcm", &blocks);
	uint32_t h_raw, h_quiet, h_lev, h_man;

	if (!pcm)
		return;
	double raw = tx_rms(pcm, blocks, 0, 256, &h_raw);
	CHECK(h_raw == SPEECH_DC_BITS_HASH, "target 0, unity: the mic as it comes, less its DC (%08x)", h_raw);
	for (size_t i = 0; i < blocks * M17_VOICE_SAMPLES; i++)
		pcm[i] = (int16_t)(pcm[i] / 8);		// 18 dB down
	double quiet = tx_rms(pcm, blocks, 0, 256, &h_quiet);
	double lev = tx_rms(pcm, blocks, 2603, 256, &h_lev);	// -22 dBFS
	double man = tx_rms(pcm, blocks, 0, 512, &h_man);	// +6 dB
	printf("level: raw %.0f, 18 dB down %.0f, leveled to -22 dBFS %.0f, +6 dB manual %.0f\n", raw, quiet, lev, man);
	CHECK(lev > quiet * 2.5, "a target lifts quiet speech: %.0f from %.0f", lev, quiet);
	CHECK(man > quiet * 1.5 && man < quiet * 2.6, "the manual gain scales it: %.0f from %.0f", man, quiet);

	// Quiet speech reaches no clip; the same speech 30 dB up, saturated as an overdriven mic ADC gives it, counts
	// its clipped blocks, and the -30 dBFS target (DAGC_M17_TX_DB) still keeps the encoder's input under the ceiling
	m17_voice_stats_t s0, s1;
	m17_voice_stats(&s0);
	CHECK(s0.tx_clipped == 0 && s0.tx_mic_peak < M17_VOICE_CLIP, "quiet speech is not clipped: %u %u", s0.tx_clipped,
	      s0.tx_mic_peak);
	unsigned hot_blocks = 0;
	for (size_t i = 0; i < blocks * M17_VOICE_SAMPLES; i++) {
		int32_t v = pcm[i] * 256;	// the 1/8 copy 48 dB up: 30 dB over the original
		pcm[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
	}
	for (size_t b = 0; b < blocks; b++) {
		const int16_t *p = &pcm[b * M17_VOICE_SAMPLES];
		int peak = 0;
		for (int k = 0; k < M17_VOICE_SAMPLES; k++)
			peak = abs(p[k]) > peak ? abs(p[k]) : peak;
		hot_blocks += peak >= (int)M17_VOICE_CLIP;
	}
	uint32_t h_hot;
	tx_rms(pcm, blocks, tx_level_choice_rms(TX_LEVEL_CHOICE_OF_DBFS(-30)), 256, &h_hot);
	m17_voice_stats(&s1);
	printf("clipped: %u of %zu blocks, mic peak %u, gain %u, limited %u\n", s1.tx_clipped - s0.tx_clipped, blocks,
	       s1.tx_mic_peak, s1.tx_gain_q16, s1.tx_limited - s0.tx_limited);
	CHECK(hot_blocks > 0 && s1.tx_clipped - s0.tx_clipped == hot_blocks, "each clipped mic block counted: %u of %u",
	      s1.tx_clipped - s0.tx_clipped, hot_blocks);
	CHECK(s1.tx_mic_peak >= 32767 && s1.tx_gain_q16 < TX_LEVEL_UNITY, "the peak and the leveler's cut: %u %u",
	      s1.tx_mic_peak, s1.tx_gain_q16);
	free(pcm);
}

// A mic with a large DC offset (over 1,000 counts on some radios): the transmit path takes it out ahead of the leveler,
// so the -30 dBFS target levels the voice, not the offset. Without it the offset met the target, the voice went
// 6-10 dB under it, and Codec 2 warbled
#if CONFIG_M17_TX_CAPTURE
static void cap_level(double *mean, double *ac)
{
	const m17_capture_t *c = m17_voice_capture();
	double sum = 0, sq = 0, n = (double)M17_CAPTURE_FRAMES * M17_VOICE_SAMPLES;

	for (unsigned f = 0; f < M17_CAPTURE_FRAMES; f++)
		for (unsigned i = 0; i < M17_VOICE_SAMPLES; i++) {
			sum += c->pcm[f][i];
			sq += (double)c->pcm[f][i] * c->pcm[f][i];
		}
	*mean = sum / n;
	*ac = sqrt(sq / n - *mean * *mean);
}
#endif

static void testDcOffset(void)
{
	size_t blocks;
	int16_t *pcm = load_pcm("../data/voice/test_transmission.pcm", &blocks);
	uint16_t target = tx_level_choice_rms(TX_LEVEL_CHOICE_OF_DBFS(-30));	// -30 dBFS, DAGC_M17_TX_DB
	uint32_t h;

	if (!pcm)
		return;
	size_t n = blocks * M17_VOICE_SAMPLES;
	for (size_t i = 0; i < n; i++)
		pcm[i] = (int16_t)(pcm[i] / 8);		// a quiet voice, as the mic gives it
	double clean = tx_rms(pcm, blocks, target, 256, &h);
#if CONFIG_M17_TX_CAPTURE
	double m0, ac0, m1, ac1;
	cap_level(&m0, &ac0);
#endif
	for (size_t i = 0; i < n; i++)
		pcm[i] = (int16_t)(pcm[i] + 1100);
	double offset = tx_rms(pcm, blocks, target, 256, &h);
	printf("dc offset: decoded voice %.0f clean, %.0f with +1100 DC\n", clean, offset);
	CHECK(offset > clean * 0.84 && offset < clean * 1.19, "+1100 DC: the voice keeps its level, %.0f against %.0f",
	      offset, clean);
#if CONFIG_M17_TX_CAPTURE
	cap_level(&m1, &ac1);
	printf("dc offset: encoder input mean %.0f, AC %.0f (clean: mean %.0f, AC %.0f)\n", m1, ac1, m0, ac0);
	CHECK(fabs(m1) < 50, "+1100 DC: the encoder's input has no DC: mean %.0f", m1);
	CHECK(ac1 > ac0 * 0.84 && ac1 < ac0 * 1.19, "+1100 DC: the encoder's input is the clean voice's level: %.0f, %.0f",
	      ac1, ac0);
#endif
	free(pcm);
}

#if CONFIG_M17_TX_CAPTURE
// The bench probe (m17.md 7.4): frames 25..88 of each transmission, the encoder's input and output and the frames the
// engine took, which the host encoder replays bit for bit from the transmission's start
static void testCapture(void)
{
	static m17_voice_mem_t m;
	static c2fxp_encoder_t e;
	int16_t mic[M17_VOICE_SAMPLES], spk[M17_VOICE_SAMPLES];
	uint8_t bits[M17_VOICE_BYTES];
	const m17_capture_t *c = m17_voice_capture();
	long k = 0;
	uint32_t tx0 = c->tx;

	m17_voice_begin(&m);
	for (int round = 0; round < 2; round++) {
		m17_voice_tx(true);
		for (int b = 0; b < 120; b++) {
			for (int i = 0; i < M17_VOICE_SAMPLES; i++, k++)
				mic[i] = (int16_t)lrint(4000.0 * sin(2 * M_PI * 210.0 * k / 8000.0) +
							1500.0 * sin(2 * M_PI * 1330.0 * k / 8000.0));
			m17_voice_block(mic, spk);
			while (m17_voice_tx_next(bits))
				;
		}
		m17_voice_tx(false);
		m17_voice_block(NULL, spk);
		CHECK(c->magic == M17_CAPTURE_MAGIC && c->tx == tx0 + (uint32_t)round + 1u, "capture %d: tx %u", round, c->tx - tx0);
		CHECK(c->frames == M17_CAPTURE_FRAMES && c->sent == M17_CAPTURE_FRAMES && c->first == M17_CAPTURE_SKIP,
		      "capture %d: %u frames, %u sent, from %u", round, c->frames, c->sent, c->first);
		CHECK(memcmp(c->bits, c->out, sizeof c->bits) == 0, "capture %d: the engine took the encoder's frames", round);
		// The replay: the encoder's state at frame 25 is unknown to the host, so it runs on the captured PCM from a
		// fresh state and must agree once that state has caught up
		c2fxp_encoder_init(&e);
		unsigned same = 0;
		for (unsigned i = 0; i < M17_CAPTURE_FRAMES; i++) {
			c2fxp_encode(&e, bits, c->pcm[i]);
			if (i >= 8)
				same += memcmp(bits, c->bits[i], sizeof bits) == 0;
		}
		CHECK(same == M17_CAPTURE_FRAMES - 8, "capture %d: the host encoder agrees on %u of %u frames", round, same,
		      M17_CAPTURE_FRAMES - 8);
	}
	m17_voice_end();
}
#endif

// The mic's pace (m17.md 7.4): blocks timed on the clock, first to last, with the shortest and longest gap; a new
// transmission starts it again. Here a mic sampled at 5333 Hz: 30 ms a block, one late at 45 ms
static uint32_t fake_us;
static uint32_t fake_clock(void) { return fake_us; }

static void testMicPace(void)
{
	static m17_voice_mem_t m;
	int16_t mic[M17_VOICE_SAMPLES] = { 0 }, spk[M17_VOICE_SAMPLES];
	m17_voice_stats_t s;
	uint8_t bits[M17_VOICE_BYTES];

	fake_us = 0xFFFF0000u;	// across the wrap
	m17_voice_clock(fake_clock);
	m17_voice_begin(&m);
	for (int round = 0; round < 2; round++) {
		m17_voice_tx(true);
		for (int b = 0; b < 10; b++) {
			fake_us += b == 6 ? 45000u : 30000u;
			m17_voice_block(mic, spk);
			while (m17_voice_tx_next(bits))
				;
		}
		m17_voice_stats(&s);
		CHECK(s.tx_mic_blocks == 10 && s.tx_mic_span_us == 8 * 30000u + 45000u, "mic pace %d: %u blocks in %u us",
		      round, s.tx_mic_blocks, s.tx_mic_span_us);
		CHECK(s.tx_mic_gap_min_us == 30000u && s.tx_mic_gap_max_us == 45000u, "mic gaps %d: %u..%u us", round,
		      s.tx_mic_gap_min_us, s.tx_mic_gap_max_us);
		m17_voice_tx(false);
		m17_voice_block(NULL, spk);
		fake_us += 500000u;	// the gap between transmissions is no block's
	}
	m17_voice_end();
	m17_voice_clock(NULL);
}

// The leveling's cost per 20 ms frame against the codec's, on this host (printed, not checked): the radio's
// share is the ratio times the codec's measured share (m17.md 5)
static double secs(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + t.tv_nsec / 1e9;
}

static void testLevelCost(void)
{
	size_t blocks;
	int16_t *pcm = load_pcm("../data/voice/test_transmission.pcm", &blocks);
	int16_t out[M17_VOICE_SAMPLES];
	uint8_t bits[M17_VOICE_BYTES];
	volatile uint32_t sink = 0;
	const int reps = 20;

	if (!pcm)
		return;
	tx_level_t lv;
	double t0 = secs();
	for (int r = 0; r < reps; r++) {
		tx_level_reset(&lv, TX_LEVEL_UNITY);
		for (size_t b = 0; b < blocks; b++) {
			tx_level_meter_t in;
			sink += tx_level_process(&lv, &pcm[b * M17_VOICE_SAMPLES], out, M17_VOICE_SAMPLES, 0,
						 tx_level_choice_rms(TX_LEVEL_CHOICE_OF_DBFS(-30)), &in);
			sink += in.peak >= M17_VOICE_CLIP;
		}
	}
	double t_tx = secs() - t0;
#if CONFIG_RX_AGC
	rx_agc_t agc;
	rx_agc_reset();
	rx_agc_configure(RX_AGC_M17, 3);
	t0 = secs();
	for (int r = 0; r < reps; r++) {
		rx_agc_begin(&agc, RX_AGC_M17, 1, 0);
		for (size_t b = 0; b < blocks; b++) {
			memcpy(out, &pcm[b * M17_VOICE_SAMPLES], sizeof out);
			rx_agc_process(&agc, out, true);
			sink += (uint16_t)out[0];
		}
		rx_agc_end(&agc);
	}
	double t_rx = secs() - t0;
	rx_agc_configure(RX_AGC_M17, 0);
#else
	double t_rx = 0;
#endif
	c2fxp_encoder_init(&ref_enc);
	c2fxp_decoder_init(&ref_dec);
	t0 = secs();
	for (int r = 0; r < reps; r++)
		for (size_t b = 0; b < blocks; b++) {
			c2fxp_encode(&ref_enc, bits, &pcm[b * M17_VOICE_SAMPLES]);
			sink += bits[0];
		}
	double t_enc = secs() - t0;
	t0 = secs();
	for (int r = 0; r < reps; r++)
		for (size_t b = 0; b < blocks; b++) {
			c2fxp_decode(&ref_dec, out, bits);
			sink += (uint16_t)out[0];
		}
	double t_dec = secs() - t0;
	double n = (double)reps * (double)blocks;
	printf("level cost per 20 ms frame (host): tx leveler %.2f us (%.1f %% of encode %.1f us), rx AGC %.2f us "
	       "(%.1f %% of decode %.1f us)\n", t_tx / n * 1e6, 100 * t_tx / t_enc, t_enc / n * 1e6, t_rx / n * 1e6,
	       100 * t_rx / t_dec, t_dec / n * 1e6);
	(void)sink;
	free(pcm);
}

#if CONFIG_RX_AGC
// The receive AGC (RX_AGC_M17): quiet speech received, its output's RMS over the second half with a choice
static double rx_rms(const int16_t *pcm, size_t blocks, uint8_t choice, rx_agc_view_t *view)
{
	int16_t spk[M17_VOICE_SAMPLES];
	uint8_t pl[M17_STREAM_BYTES];
	double sum = 0;
	size_t n = 0, f = 0, nframes = blocks / 2;

	rx_agc_reset();
	rx_agc_configure(RX_AGC_M17, choice);
	c2fxp_encoder_init(&ref_enc);
	m17_voice_begin(&vmem);
	m17_voice_tx(false);
	m17_voice_rx_caller(9991234u, 3);
	for (size_t b = 0; b < blocks + 8; b++) {
		if (!(b & 1) && f < nframes) {
			c2fxp_encode(&ref_enc, pl, &pcm[2 * f * M17_VOICE_SAMPLES]);
			c2fxp_encode(&ref_enc, pl + M17_VOICE_BYTES, &pcm[(2 * f + 1) * M17_VOICE_SAMPLES]);
			m17_voice_rx(pl, f == 0);
			if (++f == nframes)
				m17_voice_rx_end();
		}
		m17_voice_block(NULL, spk);
		for (int k = 0; b >= blocks / 2 && b < blocks && k < M17_VOICE_SAMPLES; k++, n++)
			sum += (double)spk[k] * spk[k];
		if (b == blocks - 1)
			rx_agc_view(RX_AGC_M17, view);
	}
	m17_voice_end();
	rx_agc_configure(RX_AGC_M17, 0);
	return n ? sqrt(sum / (double)n) : 0;
}

static void testRxAgc(void)
{
	size_t blocks;
	int16_t *pcm = load_pcm("../data/voice/test_transmission.pcm", &blocks);
	rx_agc_view_t off, on;

	if (!pcm)
		return;
	for (size_t i = 0; i < blocks * M17_VOICE_SAMPLES; i++)
		pcm[i] = (int16_t)(pcm[i] / 8);		// 18 dB down
	double quiet = rx_rms(pcm, blocks, 0, &off);
	double lev = rx_rms(pcm, blocks, 5, &on);
	printf("rx agc: 18 dB down %.0f, leveled %.0f\n", quiet, lev);
	CHECK(!off.enabled, "choice 0: the AGC is Off");
	CHECK(on.enabled && on.valid, "a choice: the AGC runs on the call (enabled %d valid %d)", on.enabled, on.valid);
	CHECK(lev > quiet * 2, "it lifts quiet speech: %.0f from %.0f", lev, quiet);
	free(pcm);
}
#endif

#if CONFIG_TX_AGC2 && CONFIG_M17_TX_CAPTURE
// M17 reads the target once at the start of an over. Compare its captured encoder input and bits with separate
// kernel and Codec 2 state, then check that Off begins on the next over and the same target starts afresh later.
static void testTxStage(void)
{
	int16_t mic[M17_VOICE_SAMPLES], pcm[M17_VOICE_SAMPLES], conditioned[M17_VOICE_SAMPLES];
	int16_t spk[M17_VOICE_SAMPLES];
	uint8_t bits[M17_VOICE_BYTES], sent[M17_VOICE_BYTES];
	dc_block_t dc;
	tx_agc2_t ag = {0};
#if CONFIG_TX_DEESS
	tx_deess_t ds;
#endif
	c2fxp_encoder_t enc;
	const m17_capture_t *c = m17_voice_capture();
	unsigned pcm_diff = 0, bit_diff = 0, active_diff = 0;
	m17_voice_begin(&vmem);
	for (unsigned round = 0; round < 3; round++) {
		uint16_t target = round == 1 ? 0 : 1036;
		m17_voice_set_tx_level(target, 256);
		m17_voice_tx(true);
		dc_block_reset(&dc);
		if (target != 0) {
			tx_agc2_reset(&ag, tx_agc2_target_db10(target), 0);
#if CONFIG_TX_DEESS
			tx_deess_reset(&ds);
#endif
		}
		c2fxp_encoder_init(&enc);
		for (unsigned b = 0; b < M17_CAPTURE_SKIP + M17_CAPTURE_FRAMES; b++) {
			for (unsigned i = 0; i < M17_VOICE_SAMPLES; i++) {
				double t = (double)(b * M17_VOICE_SAMPLES + i) / 8000.0;
				int amp = b % 15 < 9 ? 650 : 140;
				mic[i] = (int16_t)lrint(1180 + amp * sin(2 * M_PI * 210 * t) +
							  (amp / 2) * sin(2 * M_PI * 830 * t) +
							  160 * sin(2 * M_PI * 3100 * t));
			}
			dc_block_process(&dc, mic, pcm, M17_VOICE_SAMPLES);
			memcpy(conditioned, pcm, sizeof pcm);
			if (target != 0) {
				uint16_t peak;
				tx_agc2_process(&ag, pcm, pcm, tx_agc2_target_db10(target), 0, target, &peak);
#if CONFIG_TX_DEESS
				tx_deess_process(&ds, pcm, tx_agc2_target_db10(target), &peak);
#endif
			}
			c2fxp_encode(&enc, bits, pcm);
			m17_voice_block(mic, spk);
			while (m17_voice_tx_next(sent)) ;
			if (round == 0 && b == 40)
				m17_voice_set_tx_level(0, 256);
			if (b >= M17_CAPTURE_SKIP) {
				unsigned k = b - M17_CAPTURE_SKIP;
				pcm_diff += memcmp(c->pcm[k], pcm, sizeof pcm) != 0;
				bit_diff += memcmp(c->bits[k], bits, sizeof bits) != 0;
				if (round == 0 && b >= 50)
					active_diff += memcmp(c->pcm[k], conditioned, sizeof conditioned) != 0;
			}
		}
		CHECK(c->frames == M17_CAPTURE_FRAMES && pcm_diff == 0 && bit_diff == 0,
		      "M17 round %u: capture %u, PCM differences %u, bit differences %u", round,
		      (unsigned)c->frames, pcm_diff, bit_diff);
		m17_voice_tx(false);
		m17_voice_block(NULL, spk);
	}
	CHECK(active_diff > 0, "target remained active after a mid-over Off request");
	m17_voice_end();
	m17_voice_set_tx_level(0, 256);
}
#endif

int main(void)
{
	testBench();
	testSpeech();
	testQueue();
	testSilence();
	testMicGate();
	testLevel();
#if CONFIG_TX_AGC2 && CONFIG_M17_TX_CAPTURE
	testTxStage();
#endif
	testDcOffset();
	testMicPace();
#if CONFIG_M17_TX_CAPTURE
	testCapture();
#endif
	testLevelCost();
#if CONFIG_RX_AGC
	testRxAgc();
#endif
	printf("m17VoiceTest: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
