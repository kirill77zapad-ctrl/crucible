// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// DMR voice glue (core/dmr/ambe/ambeVoice.c) against a fake audio driver and a fake vocoder
#include <stdio.h>
#include <string.h>
#include "dsp/mic_gain.h"
#include "dsp/tx_level.h"
#if CONFIG_TX_AGC2
#include <math.h>
#include <stdlib.h>
#include "dsp/dc_block.h"
#include "dsp/tx_agc2.h"
#endif
#if CONFIG_TX_DEESS
#include "dsp/tx_deess.h"
#endif

#include "dmr/ambe/ambeVoice.h"
#include "dmr/ambe/ambeFec.h"
#include "vocoder/ambe2_flags.h"

static int failures, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// --- fakes ---
static audio_block_cb_t cb;
static int starts, stops, speaker_on, speaker_calls;
static bool fake_start(audio_block_cb_t c, void *ctx) { (void)ctx; cb = c; starts++; return true; }
static void fake_stop(void) { stops++; cb = NULL; }
static void fake_speaker(bool on) { speaker_on = on; speaker_calls++; }
static const hal_audio_t audio = { .start = fake_start, .stop = fake_stop, .speaker_pcm = fake_speaker };

// Vocoder: encode copies the low bit of the first 49 samples; decode writes the bits into samples 0..48 and a frame
// marker into sample 159
static int resets, encodes, decodes;
static bool agc_wave;
static bool fake_present(void) { return true; }
static void fake_reset(void) { resets++; }
static void fake_encode(const int16_t pcm[VOCODER_FRAME_SAMPLES], uint8_t bits[VOCODER_BITS])
{
	encodes++;
	for (int i = 0; i < VOCODER_BITS; i++)
		bits[i] = (uint8_t)(pcm[i] & 1);
}
static void fake_decode(const uint8_t bits[VOCODER_BITS], int16_t pcm[VOCODER_FRAME_SAMPLES])
{
	decodes++;
	if (agc_wave) {
		for (int i = 0; i < VOCODER_FRAME_SAMPLES; i++)
			pcm[i] = i & 1 ? 464 : -464;
		return;
	}
	memset(pcm, 0, VOCODER_FRAME_SAMPLES * sizeof(int16_t));
	for (int i = 0; i < VOCODER_BITS; i++)
		pcm[i] = bits[i];
	pcm[159] = 1000;
}
static const hal_vocoder_t vocoder = { fake_present, fake_reset, fake_encode, fake_decode, NULL, NULL, NULL, NULL, NULL };

// A vocoder with encode options, built as the AMBE+2 hosts are: set_options keeps the flags word, and each frame is
// two codec calls (two halves) that both pass it. Every call's flags are recorded
static uint32_t opt_flags = 0xDEADBEEFu;	// "never set" until set_options
static uint32_t opt_sets, opt_last_set;
static uint32_t calls_flags[64];
static int ncalls;
static uint32_t opt_options(void) { return AMBE2_OPTIONS; }
static void opt_set(uint32_t opts) { opt_sets++; opt_last_set = opts; opt_flags = ambe2_enc_flags(opts); }
static uint32_t opt_encode_flags(void) { return opt_flags; }
static void opt_encode(const int16_t pcm[VOCODER_FRAME_SAMPLES], uint8_t bits[VOCODER_BITS])
{
	const uint32_t flags = opt_flags;
	for (int h = 0; h < 2; h++)
		if (ncalls < 64)
			calls_flags[ncalls++] = flags;
	fake_encode(pcm, bits);
}
static const hal_vocoder_t opt_vocoder = {
	.present = fake_present, .reset = fake_reset, .encode = opt_encode, .decode = fake_decode,
	.options = opt_options, .set_options = opt_set, .encode_flags = opt_encode_flags,
};

static void makeFrame(int n, uint8_t bits[49], uint8_t frame[9])
{
	for (int i = 0; i < 49; i++)
		bits[i] = (uint8_t)(((n * 7 + i * 3) >> 2) & 1);
	bits[0] = (uint8_t)(n & 1);
	bits[1] = (uint8_t)((n >> 1) & 1);
	bits[2] = (uint8_t)((n >> 2) & 1);
	ambeFecEncode(bits, frame);
}

static int16_t mic[160], spk[160];

static void block(void)
{
	memset(spk, 0x55, sizeof spk);
	cb(mic, spk, NULL);
}

static bool spkIs(const uint8_t bits[49])
{
	if (spk[159] != 1000)
		return false;
	for (int i = 0; i < 49; i++)
		if (spk[i] != bits[i])
			return false;
	return true;
}

static bool spkSilent(void)
{
	for (int i = 0; i < 160; i++)
		if (spk[i] != 0)
			return false;
	return true;
}

static void testRx(void)
{
	const dmr_voice_sink_t *s = ambeVoiceSink();
	uint8_t bits[8][49], frame[9];

	s->begin(NULL, s->ctx);
	CHECK(starts == 1 && cb != NULL, "audio started on the first begin");
	block();
	CHECK(spkSilent() && resets == 1 && !speaker_on, "new call: reset, silent while priming");

	for (int n = 0; n < 2; n++) {
		makeFrame(n, bits[n], frame);
		s->frame(frame, s->ctx);
	}
	block();
	CHECK(spkSilent() && !speaker_on, "2 frames: still priming");
	makeFrame(2, bits[2], frame);
	frame[0] ^= 0x80;	// one corrected error
	s->frame(frame, s->ctx);
	block();
	CHECK(speaker_on && spkIs(bits[0]), "primed: speaker on, frame 0 plays");
	block();
	CHECK(spkIs(bits[1]), "frame 1");
	block();
	CHECK(spkIs(bits[2]), "frame 2 (with a corrected bit error)");

	// Underrun: repeat the last good frame up to 3 times, then silence
	block();
	CHECK(spkIs(bits[2]), "underrun 1 repeats");
	block();
	block();
	CHECK(spkIs(bits[2]), "underrun 3 repeats");
	block();
	CHECK(spkSilent(), "underrun 4 silent");

	// A frame with 4 errors in C0 and a lost frame are concealed
	makeFrame(3, bits[3], frame);
	s->frame(frame, s->ctx);
	makeFrame(4, bits[4], frame);
	for (int k = 0; k < 4; k++) {
		uint8_t a = ambeAirBitOfSeq((uint8_t)k);
		frame[a >> 3] ^= (uint8_t)(0x80 >> (a & 7));
	}
	s->frame(frame, s->ctx);
	s->lost(s->ctx);
	makeFrame(5, bits[5], frame);
	s->frame(frame, s->ctx);
	block();
	CHECK(spkIs(bits[3]), "frame 3");
	block();
	CHECK(spkIs(bits[3]), "bad frame 4 concealed with 3");
	block();
	CHECK(spkIs(bits[3]), "lost frame concealed with 3");
	block();
	CHECK(spkIs(bits[5]), "frame 5");

	ambe_voice_stats_t st;
	ambeVoiceGetStats(&st);
	CHECK(st.rx_underrun_at == 3, "underruns after the call's 3rd frame: %u", st.rx_underrun_at);
	CHECK(st.rx_peak == 1000, "decoded peak: the fake decoder's frame marker: %u", st.rx_peak);
	CHECK(st.rx_bad == 1 && st.rx_lost == 1 && st.rx_frames == 5 && st.rx_bit_errors == 1 && st.rx_underruns == 4,
	      "stats bad %u lost %u frames %u biterr %u underruns %u", st.rx_bad, st.rx_lost, st.rx_frames,
	      st.rx_bit_errors, st.rx_underruns);
	// Frames 0-2 fill a burst, frame 3 starts the next: the bad frame 4 is a burst's second
	CHECK(st.rx_bad_at[0] == 0 && st.rx_bad_at[1] == 1 && st.rx_bad_at[2] == 0, "bad by place %u,%u,%u",
	      st.rx_bad_at[0], st.rx_bad_at[1], st.rx_bad_at[2]);

	// End: drain what's queued, then speaker off
	makeFrame(6, bits[6], frame);
	s->frame(frame, s->ctx);
	s->end(s->ctx);
	block();
	CHECK(spkIs(bits[6]) && speaker_on, "drains after end");
	block();
	CHECK(spkSilent() && !speaker_on, "speaker off once drained");

	// Frames left from an old call are dropped when a new call starts
	int r0 = resets;
	makeFrame(7, bits[7], frame);
	s->begin(NULL, s->ctx);
	s->frame(frame, s->ctx);
	s->end(s->ctx);
	block();
	CHECK(resets == r0 + 1 && spkIs(bits[7]), "short call plays once ended, with a reset");
	block();
	CHECK(!speaker_on, "and ends");
}

static void testTx(void)
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t frame[9], bits[49];
	int r0 = resets;
	CHECK(!src->next(frame, src->ctx), "nothing before begin");
	block();
	CHECK(!src->next(frame, src->ctx), "no encoding while idle");

	src->begin(src->ctx);
	for (int n = 0; n < 3; n++) {
		for (int i = 0; i < 160; i++)
			mic[i] = (int16_t)((i * 5 + n) & 1 ? 301 : 300);
		block();
	}
	CHECK(resets == r0 + 1, "encoder reset at the start of a transmission");
	for (int n = 0; n < 3; n++) {
		CHECK(src->next(frame, src->ctx), "frame %d ready", n);
		int e = ambeFecDecode(frame, bits, NULL);
		int ok = e == 0;
		for (int i = 0; i < 49; i++)
			if (bits[i] != (((i * 5 + n) & 1) ? 1 : 0))
				ok = 0;
		CHECK(ok, "TX frame %d carries the encoded mic block", n);
	}
	CHECK(!src->next(frame, src->ctx), "queue empty");

	// Overflow when the stack doesn't pull
	int encoded = encodes;
	for (int n = 0; n < AMBE_VOICE_QUEUE + 2; n++)
		block();
	ambe_voice_stats_t st;
	ambeVoiceGetStats(&st);
	CHECK(st.tx_overflows == 2, "tx overflows %u", st.tx_overflows);
	CHECK(encodes - encoded == AMBE_VOICE_QUEUE, "full queue skips codec work (%d calls)", encodes - encoded);
	CHECK(src->next(frame, src->ctx), "consumer frees a slot");
	block();
	CHECK(encodes - encoded == AMBE_VOICE_QUEUE + 1, "encoder resumes as soon as there is room");
	src->end(src->ctx);
	block();
	ambeVoiceGetStats(&st);
	uint32_t f = st.tx_frames;
	block();
	ambeVoiceGetStats(&st);
	CHECK(st.tx_frames == f, "no encoding after end");

	// Stale frames of the previous transmission are dropped at the next one
	src->begin(src->ctx);
	block();
	int got = 0;
	while (src->next(frame, src->ctx))
		got++;
	CHECK(got == 1, "only the new transmission's frame (%d)", got);
	src->end(src->ctx);
}

// Simplex: a transmission started while a call plays decodes nothing (a platform may keep both codec states in one
// block, hal_vocoder_t); the call goes on as silence, and the decoder starts fresh once the transmission is over. A call
// that begins during a transmission doesn't reset the codec then (that would reset the encoder too)
static void testSimplex(void)
{
	const dmr_voice_sink_t *s = ambeVoiceSink();
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t bits[8][49], frame[9];

	s->begin(NULL, s->ctx);
	for (int n = 0; n < 6; n++) {
		makeFrame(n, bits[n], frame);
		s->frame(frame, s->ctx);
	}
	block();
	CHECK(spkIs(bits[0]), "simplex: the call plays");
	int d0 = decodes, r0 = resets;
	src->begin(src->ctx);
	block();
	CHECK(spkSilent() && decodes == d0, "no decode while transmitting");
	CHECK(resets == r0 + 1, "the transmission's own reset only");
	block();
	CHECK(spkSilent() && decodes == d0, "still none");
	s->begin(NULL, s->ctx);	// a new call meanwhile
	for (int n = 6; n < 8; n++) {
		makeFrame(n, bits[n], frame);
		s->frame(frame, s->ctx);
	}
	block();
	CHECK(spkSilent() && decodes == d0 && resets == r0 + 1, "a call beginning during a transmission: no reset");
	src->end(src->ctx);
	makeFrame(5, bits[5], frame);	// a third frame: the new call primes
	s->frame(frame, s->ctx);
	s->end(s->ctx);
	block();
	CHECK(decodes == d0 + 1 && resets == r0 + 2 && spkIs(bits[6]), "after the transmission: fresh decoder, plays");
	while (src->next(frame, src->ctx))
		;
	for (int n = 0; n < 4; n++)
		block();
	CHECK(!speaker_on, "and ends");
}

// One transmission of n blocks from gen(sample index), then its mic statistics
static ambe_voice_stats_t micOver(int n, int16_t (*gen)(int))
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t out[9];
	src->begin(src->ctx);
	for (int b = 0; b < n; b++) {
		for (int i = 0; i < 160; i++)
			mic[i] = gen(b * 160 + i);
		block();
		while (src->next(out, src->ctx))
			;
	}
	ambe_voice_stats_t st;
	ambeVoiceGetStats(&st);
	src->end(src->ctx);
	block();
	return st;
}

static uint32_t lcg = 1;
static int16_t genFloor(int i)	// a cut mic: the ADC's own floor, white, a couple of LSB
{
	(void)i;
	lcg = lcg * 1103515245u + 12345u;
	return (int16_t)((int)((lcg >> 16) % 5u) - 2);
}
static int16_t genTri(int i, int period, int amp)
{
	int p = i % period, h = period / 2;
	return (int16_t)((p < h ? p * 4 * amp / period - amp : (period - p) * 4 * amp / period - amp));
}
static int16_t genHum(int i)	// a connected mic in a quiet room: mains hum, steady and loud next to the floor
{
	return genTri(i, 160, 60);
}
static int16_t genTone(int i)	// a tone burst every 200 ms (UART-injected test pattern) on top of the hum
{
	return (int16_t)(genHum(i) + ((i / 800) % 2 == 0 ? genTri(i, 7, 30) : 0));
}
static int16_t genSpeech(int i)	// syllables: 400 Hz, 150 ms loud, 100 ms quiet, a 600 ms pause each second
{
	int ms = (i / 8) % 1000;
	int amp = ms >= 400 ? 3 : (ms % 250) < 150 ? 6000 : 300;
	return genTri(i, 20, amp);
}

// The mic statistics tell speech from a cut mic and from a steady hum, which the peak can't (a click is a peak)
static void testMicStats(void)
{
	ambeVoiceResetStats();
	ambe_voice_stats_t st = micOver(200, genFloor);
	CHECK(st.tx_mic_blocks == 200, "blocks %u", st.tx_mic_blocks);
	CHECK(st.tx_mic_level_db <= 6 && st.tx_mic_spread_db <= 3 && st.tx_mic_zc >= 60,
	      "cut mic: level %u spread %u zc %u (<= 6, <= 3, >= 60)", st.tx_mic_level_db, st.tx_mic_spread_db,
	      st.tx_mic_zc);
	st = micOver(200, genHum);
	CHECK(st.tx_mic_blocks == 200, "a new transmission counts from 0: %u", st.tx_mic_blocks);
	CHECK(st.tx_mic_level_db <= 6 && st.tx_mic_spread_db <= 3 && st.tx_mic_zc <= 8,
	      "hum: level %u spread %u zc %u (<= 6: the high pass, <= 3, <= 8)", st.tx_mic_level_db, st.tx_mic_spread_db,
	      st.tx_mic_zc);
	st = micOver(200, genTone);
	CHECK(st.tx_mic_level_db >= 21 && st.tx_mic_spread_db >= 18,
	      "small tone bursts over a louder hum: level %u spread %u (>= 21, >= 18)", st.tx_mic_level_db,
	      st.tx_mic_spread_db);
	st = micOver(250, genSpeech);
	CHECK(st.tx_mic_level_db >= 60 && st.tx_mic_spread_db >= 30 && st.tx_mic_zc >= 12 && st.tx_mic_zc <= 20,
	      "speech: level %u spread %u zc %u (>= 60, >= 30, 12-20)", st.tx_mic_level_db, st.tx_mic_spread_db,
	      st.tx_mic_zc);
	ambeVoiceResetStats();
	ambeVoiceGetStats(&st);
	CHECK(st.tx_mic_blocks == 0 && st.tx_mic_spread_db == 0, "reset");
}

// The option -> flags word mapping of the AMBE+2 hosts (drivers/vocoder/ambe2_flags.h)
static void testFlagsMap(void)
{
	CHECK(ambe2_enc_flags(0) == 0x0800u, "no options: noise gate only (%#x)", (unsigned)ambe2_enc_flags(0));
	CHECK(ambe2_enc_flags(VOCODER_OPT_NOISE_REDUCTION) == 0x0840u, "noise reduction");
	CHECK(ambe2_enc_flags(VOCODER_OPT_TONE_FRAMES) == 0x1800u, "tone frames");
	CHECK(ambe2_enc_flags(VOCODER_OPT_DEFAULT) == 0x1840u, "the defaults are the full pattern");
	CHECK(AMBE2_ENC_DEFAULT == ambe2_enc_flags(VOCODER_OPT_DEFAULT), "the hosts' initial word");
	CHECK(ambe2_enc_flags(VOCODER_OPT_AGC) == 0x2800u, "AGC");
	CHECK(ambe2_enc_flags(VOCODER_OPT_DEFAULT | VOCODER_OPT_AGC) == 0x3840u, "all three");
	// Nothing ever sets the DC filter off or test mode bits, whatever is asked for
	CHECK((ambe2_enc_flags(0xFFFFFFFFu) & 0x4100u) == 0, "never 0x100, 0x4000");
	CHECK(ambe2_enc_flags(0xFFFFFFFFu) == 0x3840u, "all options");
	CHECK(AMBE2_OPTIONS == (VOCODER_OPT_NOISE_REDUCTION | VOCODER_OPT_TONE_FRAMES | VOCODER_OPT_AGC), "offered");
}

// The checks a frame counter can't make: the same stale voice bytes every burst (the HR_C7000 voice-access flag on the
// wrong slot, 2026-10-22), a stuck encoder, a silent mic. Each counter starts over with a call / transmission
static void testRepeats(void)
{
	const dmr_voice_sink_t *s = ambeVoiceSink();
	uint8_t bits[49], frame[9], other[9];

	ambeVoiceResetStats();
	s->begin(NULL, s->ctx);
	makeFrame(1, bits, frame);
	for (int n = 0; n < 6; n++)
		s->frame(frame, s->ctx);	// one frame six times: the stale RAM signature
	makeFrame(2, bits, other);
	s->frame(other, s->ctx);
	s->frame(frame, s->ctx);
	s->end(s->ctx);
	ambe_voice_stats_t st;
	ambeVoiceGetStats(&st);
	CHECK(st.rx_in == 8 && st.rx_repeats == 5, "rx repeats %u of %u (5 of 8)", st.rx_repeats, st.rx_in);
	s->begin(NULL, s->ctx);
	s->frame(frame, s->ctx);	// the first frame of a new call repeats nothing
	s->end(s->ctx);
	ambeVoiceGetStats(&st);
	CHECK(st.rx_repeats == 5, "a new call starts the comparison over: %u", st.rx_repeats);
	for (int n = 0; n < 12; n++)
		block();	// play it all out

	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t out[9];
	ambeVoiceResetStats();
	src->begin(src->ctx);
	for (int i = 0; i < 160; i++)
		mic[i] = (int16_t)(i == 7 ? -1234 : 0);
	for (int n = 0; n < 4; n++)
		block();	// the same mic block four times: three repeats
	ambeVoiceGetStats(&st);
	CHECK(st.tx_frames == 4 && st.tx_repeats == 3, "tx repeats %u of %u (3 of 4)", st.tx_repeats, st.tx_frames);
	CHECK(st.tx_mic_peak == 1234, "mic peak %u", st.tx_mic_peak);
	while (src->next(out, src->ctx))
		;
	src->end(src->ctx);

	// The test signal replaces the mic: frames differ block after block, and the mic peak still shows the mic
	CHECK(!ambeVoiceTestSignal(), "test signal off by default");
	ambeVoiceSetTestSignal(true);
	CHECK(ambeVoiceTestSignal(), "test signal on");
	ambeVoiceResetStats();
	src->begin(src->ctx);
	memset(mic, 0, sizeof mic);
	bool differs = true;
	uint8_t prev[49] = { 0 };
	for (int n = 0; n < 7; n++) {
		block();
		CHECK(src->next(out, src->ctx), "test frame %d", n);
		CHECK(ambeFecDecode(out, bits, NULL) == 0, "test frame %d decodes", n);
		if (n > 0 && memcmp(bits, prev, sizeof bits) == 0)
			differs = false;
		memcpy(prev, bits, sizeof prev);
	}
	ambeVoiceGetStats(&st);
	CHECK(differs && st.tx_repeats == 0, "the test signal's frames all differ (repeats %u)", st.tx_repeats);
	CHECK(st.tx_mic_peak == 0, "a silent mic shows as 0 with the test signal on: %u", st.tx_mic_peak);
	src->end(src->ctx);
	ambeVoiceSetTestSignal(false);

	// The new transmission starts the mic peak over
	src->begin(src->ctx);
	mic[3] = 50;
	block();
	ambeVoiceGetStats(&st);
	CHECK(st.tx_mic_peak == 50, "mic peak of the latest transmission: %u", st.tx_mic_peak);
	while (src->next(out, src->ctx))
		;
	src->end(src->ctx);
	block();
}

// core -> hal: the options reach the vocoder before the first frame and between frames, and every codec call of a
// transmission passes the same flags (also the first call after the reset at the start)
static void testEncodeOptions(void)
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t frame[AMBE_FRAME_BYTES];

	// The vocoder without options: nothing in force, nothing supported
	CHECK(ambeVoiceEncodeOptionsSupported() == 0 && ambeVoiceEncodeOptions() == 0, "no options without hooks");

	ambeVoiceInit(&audio, &opt_vocoder);
	CHECK(ambeVoiceEncodeOptionsSupported() == AMBE2_OPTIONS, "supported");
	CHECK(ambeVoiceEncodeOptions() == VOCODER_OPT_DEFAULT, "defaults in force (%#x)", (unsigned)ambeVoiceEncodeOptions());
	opt_sets = 0;
	ncalls = 0;
	int r0 = resets;
	src->begin(src->ctx);
	for (int i = 0; i < 5; i++)
		block();
	CHECK(resets == r0 + 1, "reset at the start of the transmission");
	CHECK(opt_sets == 1 && opt_last_set == VOCODER_OPT_DEFAULT, "options given once (%u)", (unsigned)opt_sets);
	CHECK(ncalls == 10, "two calls per frame (%d)", ncalls);
	for (int i = 0; i < ncalls; i++)
		CHECK(calls_flags[i] == 0x1840u, "call %d flags %#x", i, (unsigned)calls_flags[i]);
	CHECK(opt_encode_flags() == 0x1840u, "the debug word");

	// Noise reduction off mid-transmission: from the next frame on, both halves
	ambeVoiceSetEncodeOptions(VOCODER_OPT_TONE_FRAMES);
	CHECK(opt_sets == 1, "not applied outside the audio callback");
	ncalls = 0;
	block();
	block();
	CHECK(opt_sets == 2 && opt_last_set == VOCODER_OPT_TONE_FRAMES, "applied before the next frame");
	CHECK(ncalls == 4, "calls %d", ncalls);
	for (int i = 0; i < ncalls; i++)
		CHECK(calls_flags[i] == 0x1800u, "call %d flags %#x", i, (unsigned)calls_flags[i]);
	CHECK(ambeVoiceEncodeOptions() == VOCODER_OPT_TONE_FRAMES, "in force");
	src->end(src->ctx);
	while (src->next(frame, src->ctx))
		;

	// A new transmission (vocoder reset) keeps them, and the same value isn't given again
	ncalls = 0;
	src->begin(src->ctx);
	block();
	CHECK(opt_sets == 2 && ncalls == 2 && calls_flags[0] == 0x1800u && calls_flags[1] == 0x1800u,
	      "kept across the reset (%u, %#x)", (unsigned)opt_sets, (unsigned)calls_flags[0]);
	src->end(src->ctx);
	while (src->next(frame, src->ctx))
		;

	// AGC on: in force, both halves
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT | VOCODER_OPT_AGC);
	CHECK(ambeVoiceEncodeOptions() == (VOCODER_OPT_DEFAULT | VOCODER_OPT_AGC), "AGC in force");
	ncalls = 0;
	src->begin(src->ctx);
	block();
	CHECK(ncalls == 2 && calls_flags[0] == 0x3840u && calls_flags[1] == 0x3840u, "AGC flags (%#x)",
	      (unsigned)calls_flags[0]);
	src->end(src->ctx);
	while (src->next(frame, src->ctx))
		;
	// An option the vocoder doesn't take is not in force
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT | 0x80u);
	CHECK(ambeVoiceEncodeOptions() == VOCODER_OPT_DEFAULT, "unknown option not in force");
	ncalls = 0;
	src->begin(src->ctx);
	block();
	CHECK(ncalls == 2 && calls_flags[0] == 0x1840u, "unknown option dropped (%#x)", (unsigned)calls_flags[0]);
	src->end(src->ctx);
	while (src->next(frame, src->ctx))
		;
	// A local diagnostic can change HAL options while voice is stopped; the cached word is no longer authoritative.
	ambeVoiceStop();
	opt_set(VOCODER_OPT_NOISE_REDUCTION);
	ncalls = 0;
	src->begin(src->ctx);
	block();
	CHECK(ncalls == 2 && calls_flags[0] == 0x1840u && calls_flags[1] == 0x1840u,
	      "stopped-stream option cache hid diagnostic changes");
	src->end(src->ctx);
	while (src->next(frame, src->ctx))
		;
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT);
	ambeVoiceInit(&audio, &vocoder);
}

#if CONFIG_VOICE_CAPTURE
// The capture keeps the frames as received, before the FEC, lost ones marked, up to the number armed
static void testCapture(void)
{
	const dmr_voice_sink_t *s = ambeVoiceSink();
	const ambe_cap_entry_t *e;
	uint8_t want, bits[49], frame[9], sent[3][9];
	CHECK(ambeVoiceCapture(&e, &want) == 0 && want == 0, "not armed: nothing");
	s->begin(NULL, s->ctx);
	makeFrame(1, bits, frame);
	s->frame(frame, s->ctx);
	CHECK(ambeVoiceCapture(&e, &want) == 0, "nothing before arming");
	ambeVoiceCaptureArm(3);
	makeFrame(2, bits, sent[0]);
	sent[0][4] ^= 0x10;	// an error: kept as received
	s->frame(sent[0], s->ctx);
	s->lost(s->ctx);
	makeFrame(3, bits, sent[2]);
	s->frame(sent[2], s->ctx);
	s->frame(frame, s->ctx);	// past the three asked for
	uint8_t n = ambeVoiceCapture(&e, &want);
	CHECK(n == 3 && want == 3, "three captured of three: %u of %u", n, want);
	CHECK(!e[0].lost && memcmp(e[0].frame, sent[0], 9) == 0, "the first as received, error and all");
	CHECK(e[1].lost, "a lost frame is marked");
	CHECK(!e[2].lost && memcmp(e[2].frame, sent[2], 9) == 0, "the third");
	ambeVoiceCaptureArm(200);
	CHECK(ambeVoiceCapture(&e, &want) == 0 && want == AMBE_VOICE_CAP, "armed again: cleared, capped at %u", want);
	for (unsigned i = 0; i < AMBE_VOICE_CAP + 5; i++) {
		s->frame(frame, s->ctx);
	}
	CHECK(ambeVoiceCapture(&e, &want) == AMBE_VOICE_CAP, "full");
	ambeVoiceCaptureArm(0);
	s->frame(frame, s->ctx);
	CHECK(ambeVoiceCapture(&e, &want) == 0 && want == 0, "0 stops");
	s->end(s->ctx);
}
#endif

// A vocoder that keeps the PCM it was handed and the options in force for each encode
static int16_t cap_pcm[64][160];
static uint32_t cap_opts[64];
static int ncap;
static void cap_encode(const int16_t pcm[VOCODER_FRAME_SAMPLES], uint8_t bits[VOCODER_BITS])
{
	if (ncap < 64) {
		memcpy(cap_pcm[ncap], pcm, sizeof cap_pcm[0]);
		cap_opts[ncap] = opt_last_set;
	}
	ncap++;
	fake_encode(pcm, bits);
}
static const hal_vocoder_t cap_vocoder = {
	.present = fake_present, .reset = fake_reset, .encode = cap_encode, .decode = fake_decode,
	.options = opt_options, .set_options = opt_set, .encode_flags = opt_encode_flags,
};

static void testMicGain(void)
{
	ambeVoiceInit(&audio, &cap_vocoder);
	const dmr_voice_source_t *src = ambeVoiceSource();
	ambe_voice_stats_t st;
	ambeVoiceSetMicGain(3);
	for (unsigned i = 0; i < 160; i++) mic[i] = i & 1 ? -1000 : 1000;
	ncap = 0;
	src->begin(src->ctx); block();
	bool exact = true;
	for (unsigned i = 0; i < 160; i++) exact = exact && cap_pcm[0][i] == (int32_t)mic[i] * 161 / 256;
	CHECK(exact, "manual gain preserves the legacy below-ceiling scaling");
	src->end(src->ctx); block();

	// A calibrated board uses its +12 dB even when the codec's own AGC selects manual step 5.
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT | VOCODER_OPT_AGC);
	ambeVoiceSetMicGainQ8(mic_gain_db_q8(12));
	ncap = 0;
	src->begin(src->ctx); block();
	ambeVoiceGetStats(&st);
	CHECK(cap_pcm[0][0] == 1000 * 1019 / 256 && cap_pcm[0][1] == -1000 * 1019 / 256 &&
	      st.tx_mic_peak == 1000 && st.tx_enc_peak == (uint32_t)cap_pcm[0][0] &&
	      cap_opts[0] == (VOCODER_OPT_DEFAULT | VOCODER_OPT_AGC), "board calibration and codec AGC both apply");
	CHECK(st.tx_mic_low_q8 == (CONFIG_TX_MIC_LIMITER ? 1019 : 0), "lowest gain is available with protection");
	src->end(src->ctx); block();
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT);

	// The same calibrated board at step 10 uses +22 dB exactly once, including when the limiter is omitted.
	ambeVoiceSetMicGainQ8(mic_gain_db_q8(22));
	ncap = 0;
	src->begin(src->ctx); block();
	CHECK(cap_pcm[0][0] == 1000 * 3223 / 256 && cap_pcm[0][1] == -1000 * 3223 / 256,
	      "manual gain adds to board calibration before encoding");
	src->end(src->ctx); block();

	for (unsigned i = 0; i < 160; i++) mic[i] = i & 1 ? -32768 : 32767;
	ncap = 0;
	src->begin(src->ctx); block();
	ambeVoiceGetStats(&st);
#if CONFIG_TX_MIC_LIMITER
	bool safe = true;
	for (unsigned i = 0; i < 160; i++)
		safe = safe && cap_pcm[0][i] >= -TX_LEVEL_CEILING && cap_pcm[0][i] <= TX_LEVEL_CEILING;
	CHECK(safe && st.tx_enc_peak == TX_LEVEL_CEILING && st.tx_limited_blocks == 1, "loud PCM protected before codec");
	CHECK(st.tx_mic_peak == 32768 && st.tx_gain_q16 < TX_LEVEL_UNITY && st.tx_mic_low_q8 == st.tx_gain_q16 >> 8 &&
	      mic_gain_q8_db((uint16_t)st.tx_mic_low_q8) == -1, "raw input, applied gain, and limiter telemetry");
#else
	CHECK(cap_pcm[0][0] == INT16_MAX && cap_pcm[0][1] == INT16_MIN && st.tx_enc_peak == 32768 &&
	      st.tx_limited_blocks == 0, "manual gain saturates when protection is omitted");
#endif
	src->end(src->ctx); block();

#if CONFIG_TX_MIC_LIMITER
	ambeVoiceSetMicGain(5);
	ncap = 0;
	src->begin(src->ctx); block();
	CHECK(cap_pcm[0][0] <= TX_LEVEL_CEILING && cap_pcm[0][1] >= -TX_LEVEL_CEILING, "unity gain still protects peaks");
	src->end(src->ctx); block();
	for (unsigned i = 0; i < 160; i++) mic[i] = i & 1 ? -1234 : 1234;
	ncap = 0;
	src->begin(src->ctx); block();
	ambeVoiceGetStats(&st);
	CHECK(memcmp(cap_pcm[0], mic, sizeof mic) == 0 && st.tx_limited_blocks == 0 && st.tx_gain_q16 == TX_LEVEL_UNITY,
	      "fresh call resets limiter, clean unity stays exact");
	src->end(src->ctx); block();
#endif
	ambeVoiceSetMicGain(5);
	ambeVoiceInit(&audio, &vocoder);
}

#if CONFIG_TX_MIC_LIMITER
// Per-profile leveling: a target levels the mic and turns the codec's AGC off; the YSF profile is one-shot
static void testTxProfiles(void)
{
	ambeVoiceInit(&audio, &cap_vocoder);
	const dmr_voice_source_t *src = ambeVoiceSource();
	ambe_voice_stats_t st;
	ambeVoiceSetMicGain(5);
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT | VOCODER_OPT_AGC);
	for (unsigned i = 0; i < 160; i++) mic[i] = i & 1 ? -1000 : 1000;	// RMS 1000, about -30 dBFS

	// No target: the manual gain as before, and the codec's AGC as set
	ncap = 0;
	src->begin(src->ctx); block();
	ambeVoiceGetStats(&st);
	CHECK(cap_pcm[0][0] == 1000 && st.tx_profile == AMBE_TX_DMR && st.tx_target_rms == 0 &&
	      cap_opts[0] == (VOCODER_OPT_DEFAULT | VOCODER_OPT_AGC), "no target: manual gain, codec AGC kept");
	src->end(src->ctx); block();

	// A YSF target: only the transmission begun as YSF levels to it, the codec's AGC off for it
	ambeVoiceSetTxTarget(AMBE_TX_YSF, 3277);	// -20 dBFS
	CHECK(ambeVoiceTxTarget(AMBE_TX_YSF) == 3277 && ambeVoiceTxTarget(AMBE_TX_DMR) == 0, "targets kept per profile");
	ambeVoiceTxProfile(AMBE_TX_YSF);
	ncap = 0;
	src->begin(src->ctx);
	uint8_t frame[DMR_AMBE_FRAME_BYTES];
	for (int b = 0; b < 40; b++) {	// the gain rises at most 0.5 dB a block
		block();
		CHECK(src->next(frame, src->ctx), "consumer pulls each block while gain settles");
	}
	ambeVoiceGetStats(&st);
	CHECK(st.tx_profile == AMBE_TX_YSF && st.tx_target_rms == 3277, "YSF transmission takes its target");
	CHECK((cap_opts[0] & VOCODER_OPT_AGC) == 0, "codec AGC off while the leveler sets the level");
	int last = cap_pcm[ncap - 1][0];
	CHECK(last > 3000 && last < 3600, "quiet mic leveled up to the target");
	src->end(src->ctx); block();

	// The next transmission, its profile never set, is DMR again: no target, manual gain
	ncap = 0;
	src->begin(src->ctx); block();
	ambeVoiceGetStats(&st);
	CHECK(st.tx_profile == AMBE_TX_DMR && cap_pcm[0][0] == 1000, "profile is one-shot: DMR after YSF");
	src->end(src->ctx); block();

	// A loud mic with a DMR target comes down to it, peaks still under the ceiling
	ambeVoiceSetTxTarget(AMBE_TX_DMR, 3277);
	for (unsigned i = 0; i < 160; i++) mic[i] = i & 1 ? -20000 : 20000;
	ncap = 0;
	src->begin(src->ctx); block(); block();
	ambeVoiceGetStats(&st);
	CHECK(cap_pcm[ncap - 1][0] > 3000 && cap_pcm[ncap - 1][0] < 3600 && st.tx_gain_q16 < TX_LEVEL_UNITY,
	      "loud mic leveled down to the target");
	src->end(src->ctx); block();
	ambeVoiceSetTxTarget(AMBE_TX_DMR, 0);
	ambeVoiceSetTxTarget(AMBE_TX_YSF, 0);
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT);
	ambeVoiceInit(&audio, &vocoder);
}
#endif

#if CONFIG_TX_DC_BLOCK
// The mean and the RMS about it of an encoded block
static void blockLevel(const int16_t *p, int32_t *mean, int32_t *ac_rms)
{
	int64_t sum = 0, sq = 0;
	for (int i = 0; i < 160; i++) sum += p[i];
	*mean = (int32_t)(sum / 160);
	for (int i = 0; i < 160; i++) sq += (int64_t)(p[i] - *mean) * (p[i] - *mean);
	int32_t r = 0;
	while ((int64_t)(r + 1) * (r + 1) * 160 <= sq) r++;
	*ac_rms = r;
}

// A mic with a steady +1100 count offset under quiet speech (a 1 kHz tone, RMS 300): the offset is taken out before
// the gain. With a target the leveler brings the tone itself to the target, not tone and offset together; with manual
// gain the offset isn't multiplied into the encoder's input
static void testTxDcBlock(void)
{
	static const int16_t tone[8] = { 0, 300, 424, 300, 0, -300, -424, -300 };
	ambeVoiceInit(&audio, &cap_vocoder);
	const dmr_voice_source_t *src = ambeVoiceSource();
	ambe_voice_stats_t st;
	uint8_t frame[DMR_AMBE_FRAME_BYTES];
	int32_t mean, rms;
	for (unsigned i = 0; i < 160; i++) mic[i] = (int16_t)(1100 + tone[i & 7]);
	ambeVoiceSetMicGain(5);
#if CONFIG_TX_MIC_LIMITER
	ambeVoiceSetTxTarget(AMBE_TX_DMR, 1642);	// -26 dBFS
	ncap = 0;
	src->begin(src->ctx);
	for (int b = 0; b < 60; b++) {	// the gain rises at most 0.5 dB a block
		block();
		CHECK(src->next(frame, src->ctx), "consumer pulls each block while gain settles");
	}
	ambeVoiceGetStats(&st);
	blockLevel(cap_pcm[ncap - 1], &mean, &rms);
	CHECK(mean > -50 && mean < 50, "leveled: offset removed, mean %d", (int)mean);
#if CONFIG_TX_AGC2
	// A steady tone is noise to tx_agc2 (its level is the noise estimate): it stays at the manual gain, not lifted
	CHECK(rms > 280 && rms < 320 && st.tx_agc2 == 1, "steady tone: not lifted, RMS %d", (int)rms);
#else
	CHECK(rms > 1400 && rms < 1900, "leveled: the speech itself at the target, RMS %d", (int)rms);
#endif
	src->end(src->ctx); block();
	ambeVoiceSetTxTarget(AMBE_TX_DMR, 0);
#endif
	// Manual gain, +12 dB
	ambeVoiceSetMicGainQ8(mic_gain_db_q8(12));
	ncap = 0;
	src->begin(src->ctx);
	for (int b = 0; b < 20; b++) {
		block();
		CHECK(src->next(frame, src->ctx), "consumer pulls each block during DC removal");
	}
	ambeVoiceGetStats(&st);
	blockLevel(cap_pcm[ncap - 1], &mean, &rms);
	CHECK(mean > -50 && mean < 50, "manual: offset removed, mean %d", (int)mean);
	CHECK(rms > 1100 && rms < 1300 && st.tx_enc_peak < 2000, "manual: +12 dB on the speech only, RMS %d peak %u",
	      (int)rms, (unsigned)st.tx_enc_peak);
	src->end(src->ctx); block();
	// The first block of a transmission starts from that block's own mean: no step from zero
	ncap = 0;
	src->begin(src->ctx); block();
	blockLevel(cap_pcm[0], &mean, &rms);
	CHECK(mean > -50 && mean < 50, "first block: offset removed, mean %d", (int)mean);
	src->end(src->ctx); block();
	ambeVoiceSetMicGain(5);
	ambeVoiceInit(&audio, &vocoder);
}
#endif

// A beep's own stream left the speaker route on, and DMR voice took the running stream over (the first key-up after
// power-on or an FM channel, #705): the voice stream's first block gives the route back, though its own state says off
static void testRouteTakeover(void)
{
	ambeVoiceStop();
	fake_speaker(true);	// the beep's callback routed the speaker
	int calls = speaker_calls;
	ambeVoiceStart();
	block();
	CHECK(!speaker_on && speaker_calls == calls + 1, "the beep's route left on after the takeover (%d, %d calls)",
	      speaker_on, speaker_calls - calls);
	block();
	CHECK(speaker_calls == calls + 1, "the route sent again with nothing changed");
	ambeVoiceStop();
	ambeVoiceStart();
	block();
	CHECK(!speaker_on, "a restart with the route off");
	ambeVoiceStop();
	starts = stops = 0;
}


#if CONFIG_RX_AGC
static void testReceiveAgc(void)
{
	const dmr_voice_sink_t *s = ambeVoiceSink();
	uint8_t bits[49], frame[9];
	ambeVoiceStop();
	rx_agc_reset();
	agc_wave = true;
	for (unsigned mode = RX_AGC_DMR; mode <= RX_AGC_NXDN; mode += 2) {
		rx_agc_configure((rx_agc_mode_t)mode, 5);
		ambeVoiceRxIdentity((rx_agc_mode_t)mode, 12345, 7);
		s->begin(NULL, s->ctx);
		makeFrame(1, bits, frame);
		for (int i = 0; i < 3; i++)
			s->frame(frame, s->ctx);
		for (int i = 0; i < 65; i++) {
			s->frame(frame, s->ctx);
			block();
		}
		rx_agc_view_t v;
		rx_agc_view((rx_agc_mode_t)mode, &v);
		CHECK(v.valid && v.input_dbfs >= -38 && v.input_dbfs <= -36,
		      "mode %u measures decoded input: %d", mode, v.input_dbfs);
		CHECK(v.output_dbfs >= -26 && v.output_dbfs <= -24 && spk[159] > 1600,
		      "mode %u normalizes playback: %d, sample %d", mode, v.output_dbfs, spk[159]);
		s->end(s->ctx);
		for (int i = 0; i < 6; i++) block();
		ambeVoiceRxIdentity((rx_agc_mode_t)mode, 12345, 7);
		s->begin(NULL, s->ctx);
		for (int i = 0; i < 3; i++) s->frame(frame, s->ctx);
		block();
		rx_agc_view((rx_agc_mode_t)mode, &v);
		CHECK(v.cached && spk[159] > 1600, "mode %u recalls caller at first playback", mode);
		ambeVoiceStop();
	}
	agc_wave = false;
	rx_agc_reset();
}
#endif

// The mic gate (a beep on the speaker, which the mic hears): the gated block goes to the encoder as silence and is
// counted; the mic's own figures still see the board's samples
static bool gate;
static bool gateOn(void) { return gate; }

static void testMicGate(void)
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t frame[9], bits[49];
	ambe_voice_stats_t st;

	ambeVoiceSetMicGate(gateOn);
	src->begin(src->ctx);
	for (int n = 0; n < 2; n++) {
		gate = n == 0;
		for (int i = 0; i < 160; i++)
			mic[i] = (int16_t)(i & 1 ? 301 : 300);
		block();
		CHECK(src->next(frame, src->ctx) && ambeFecDecode(frame, bits, NULL) == 0, "frame %d", n);
		int ones = 0;
		for (int i = 0; i < 49; i++)
			ones += bits[i];
		CHECK(gate ? ones == 0 : ones == 24, "frame %d: %d bits set, gate %d", n, ones, gate);
	}
	ambeVoiceGetStats(&st);
	CHECK(st.tx_mic_muted == 1 && st.tx_mic_peak == 301, "muted %u, mic peak %u", (unsigned)st.tx_mic_muted,
	      (unsigned)st.tx_mic_peak);
	src->end(src->ctx);
	block();
	// A new transmission counts from 0
	src->begin(src->ctx);
	block();
	ambeVoiceGetStats(&st);
	CHECK(st.tx_mic_muted == 0, "muted %u in a new transmission", (unsigned)st.tx_mic_muted);
	src->end(src->ctx);
	block();
	ambeVoiceSetMicGate(NULL);
}

#if CONFIG_TX_MIC_LIMITER
// A gated block holds the limiter: the gain it cut to, and the limited count, are what the speech after the beep starts
// from. Control: the same number of quiet ungated blocks lets the gain recover
static void gateBlocks(const dmr_voice_source_t *src, int n, int16_t amp)
{
	uint8_t frame[9];
	for (int b = 0; b < n; b++) {
		for (int i = 0; i < 160; i++)
			mic[i] = (int16_t)(i & 1 ? -amp : amp);
		block();
		CHECK(src->next(frame, src->ctx), "frame queued");
	}
}

static void testMicGateHoldsLimiter(void)
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	ambe_voice_stats_t cut, st;
	ambeVoiceSetMicGainQ8(mic_gain_db_q8(12));
	ambeVoiceSetMicGate(gateOn);
	for (int run = 0; run < 2; run++) {
		gate = false;
		src->begin(src->ctx);
		gateBlocks(src, 1, 32767);
		ambeVoiceGetStats(&cut);
		CHECK(cut.tx_limited_blocks == 1 && cut.tx_gain_q16 < (uint32_t)mic_gain_db_q8(12) << 8,
		      "run %d: full scale cuts the gain", run);
		gate = run == 0;
		gateBlocks(src, 5, 200);
		ambeVoiceGetStats(&st);
		if (gate)
			CHECK(st.tx_gain_q16 == cut.tx_gain_q16 && st.tx_limited_blocks == cut.tx_limited_blocks &&
			      st.tx_mic_low_q8 == cut.tx_mic_low_q8 && st.tx_mic_muted == 5,
			      "gated: gain %u (was %u), muted %u", (unsigned)st.tx_gain_q16, (unsigned)cut.tx_gain_q16,
			      (unsigned)st.tx_mic_muted);
		else
			CHECK(st.tx_gain_q16 > cut.tx_gain_q16 && st.tx_mic_muted == 0, "quiet ungated blocks recover: %u > %u",
			      (unsigned)st.tx_gain_q16, (unsigned)cut.tx_gain_q16);
		src->end(src->ctx);
		block();
	}
	gate = false;
	ambeVoiceSetMicGate(NULL);
	ambeVoiceSetMicGain(5);
}
#endif

#if CONFIG_TX_AGC2
// DMR's adaptive level revision 3 through the voice glue. The reference is the same chain built from its parts (dc_block
// then tx_agc2 from a fresh state, then the de-esser when it is built, or tx_level_process for the paths it must leave
// alone): the encoder's input must be that, sample for sample. Then the behavior the 2026-12-14 study chose it for
#define AG_BLOCKS	150	// 3 s
static int16_t ag_raw[AG_BLOCKS][160], ag_out[AG_BLOCKS][160], ag_ref[AG_BLOCKS][160];
static int16_t ag_pre[AG_BLOCKS][160];	// the reference before the de-esser (tx_agc2's output); ag_ref without one
static uint32_t ag_ref_cut_blocks;	// the reference de-esser's blocks with a cut
static uint32_t ag_seed;

static int16_t ag_noise(void)
{
	ag_seed = ag_seed * 1103515245u + 12345u;
	return (int16_t)((int32_t)((ag_seed >> 16) & 0x7FFF) - 16384);
}

// Syllables: a 250 Hz tone with harmonics, 200 ms on and 100 ms off, at speech_db (dBFS RMS when on), over a noise
// floor at noise_db, plus the mic's DC. click_block: a 5 ms 900 Hz click of peak 20000 at that block (-1: none);
// thump_block: a 300 ms 55 Hz thump of peak 20000 from that block (-1: none)
static void ag_signal2(double speech_db, double noise_db, int click_block, int thump_block)
{
	double a = 32768.0 * pow(10, speech_db / 20) * sqrt(2) / 1.2, nz = 32768.0 * pow(10, noise_db / 20) / 9459.0;
	ag_seed = 1;
	for (int b = 0; b < AG_BLOCKS; b++) {
		for (int i = 0; i < 160; i++) {
			int t = b * 160 + i;
			bool on = (t % 2400) < 1600;
			double ph = 2 * M_PI * 250 * t / 8000.0;
			double v = on ? a * (sin(ph) + 0.5 * sin(2 * ph + 0.4) + 0.4 * sin(3 * ph + 1.1)) / 1.2 * 1.2 / 1.24 : 0;
			v += nz * ag_noise() + 1180;
			if (b == click_block && i < 40)
				v += 20000 * sin(2 * M_PI * 900 * i / 8000.0 + 0.3) * exp(-i / 10.0);
			int u = t - thump_block * 160;
			if (thump_block >= 0 && u >= 0 && u < 2400)
				v += 20000 * sin(2 * M_PI * 55 * u / 8000.0) * exp(-u / 960.0);
			ag_raw[b][i] = (int16_t)lrint(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
	}
}

static void ag_signal(double speech_db, double noise_db, int click_block)
{
	ag_signal2(speech_db, noise_db, click_block, -1);
}

// One transmission of n blocks through the glue, the encoder's input kept
static void ag_over(const dmr_voice_source_t *src, int n)
{
	uint8_t frame[9];
	src->begin(src->ctx);
	for (int b = 0; b < n; b++) {
		memcpy(mic, ag_raw[b], sizeof mic);
		ncap = 0;
		block();
		memcpy(ag_out[b], cap_pcm[0], sizeof ag_out[0]);
		while (src->next(frame, src->ctx)) {}
	}
	src->end(src->ctx);
	block();
}

// The reference: dc_block, then tx_agc2 (target set) or tx_level_process (agc2 false), each fresh
static void ag_reference(int n, uint16_t target, uint16_t gain_q8, bool agc2, uint32_t *last_gain)
{
	dc_block_t dc;
	tx_agc2_t a;
	tx_level_t lv;
	int16_t x[160];
	dc_block_reset(&dc);
	tx_agc2_reset(&a, tx_agc2_target_db10(target), tx_agc2_q8_db10(gain_q8));
	tx_level_reset(&lv, (uint32_t)gain_q8 << 8);
#if CONFIG_TX_DEESS
	tx_deess_t d;
	tx_deess_reset(&d);
#endif
	for (int b = 0; b < n; b++) {
		dc_block_process(&dc, ag_raw[b], x, 160);
		if (agc2)
			*last_gain = tx_agc2_process(&a, x, ag_ref[b], tx_agc2_target_db10(target), tx_agc2_q8_db10(gain_q8),
						     target, NULL);
		else {
			tx_level_process(&lv, x, ag_ref[b], 160, (uint32_t)gain_q8 << 8, target, NULL);
			*last_gain = lv.gain_q16;
		}
		memcpy(ag_pre[b], ag_ref[b], sizeof ag_pre[0]);
#if CONFIG_TX_DEESS
		if (agc2)
			tx_deess_process(&d, ag_ref[b], tx_agc2_target_db10(target), NULL);
#endif
	}
#if CONFIG_TX_DEESS
	ag_ref_cut_blocks = d.cut_blocks;
#else
	ag_ref_cut_blocks = 0;
#endif
}

static bool ag_same(int n)
{
	for (int b = 0; b < n; b++)
		if (memcmp(ag_out[b], ag_ref[b], sizeof ag_out[0]) != 0)
			return false;
	return true;
}

static double ag_db(const int16_t *p)
{
	return tx_level_db10(tx_level_measure(p, 160, true).power) / 10.0;
}

// The loudest 30 % of the blocks from..to-1, dBFS
static double ag_loud30(int from, int to)
{
	double r[AG_BLOCKS];
	int n = 0;
	for (int b = from; b < to; b++) r[n++] = ag_db(ag_out[b]);
	for (int i = 0; i < n; i++)
		for (int j = i + 1; j < n; j++)
			if (r[j] > r[i]) { double t = r[i]; r[i] = r[j]; r[j] = t; }
	int k = n * 3 / 10;
	double p = 0;
	for (int i = 0; i < k; i++) p += pow(10, r[i] / 10);
	return 10 * log10(p / k);
}

// An over that starts on a quiet S after a near-silent lead-in, integer only (the same on every host): 300 ms of
// noise (+-4 counts), 200 ms of S (the second difference of +-32 counts of noise: all high band, about -57 dBFS),
// then 400 ms of vowel (a 250 Hz triangle of +-400 counts) and 200 ms of S again, repeated; the mic's DC
static void hf_signal(void)
{
	uint32_t seed = 11;
	int32_t w1 = 0, w2 = 0;
	for (int b = 0; b < AG_BLOCKS; b++) {
		int c = b < 15 ? -1 : (b - 15) % 30;
		for (int i = 0; i < 160; i++) {
			int t = b * 160 + i;
			seed = seed * 1103515245u + 12345u;
			int32_t v = (int32_t)((seed >> 16) & 7u) - 4;
			seed = seed * 1103515245u + 12345u;
			int32_t w = (int32_t)((seed >> 16) & 63u) - 32;
			if (c >= 0 && c < 10)
				v += w - 2 * w1 + w2;
			else if (c >= 10) {
				int ph = t % 32;
				v += ph < 16 ? -400 + 50 * ph : 1200 - 50 * ph;
			}
			w2 = w1;
			w1 = w;
			ag_raw[b][i] = (int16_t)(v + 1180);
		}
	}
}

// FNV-1a over n blocks
static uint32_t ag_hash(int16_t (*p)[160], int n)
{
	uint32_t h = 2166136261u;
	for (int b = 0; b < n; b++)
		for (int i = 0; i < 160; i++) {
			h = (h ^ (uint8_t)p[b][i]) * 16777619u;
			h = (h ^ (uint8_t)((uint16_t)p[b][i] >> 8)) * 16777619u;
		}
	return h;
}

static void testAgc2(void)
{
	ambeVoiceInit(&audio, &cap_vocoder);
	const dmr_voice_source_t *src = ambeVoiceSource();
	ambe_voice_stats_t st;
	const uint16_t q8 = mic_gain_db_q8(18), target = 1036;	// +18 dB PCM gain, -30 dBFS
	uint32_t g = 0;
	CHECK(tx_agc2_target_db10(1036) == -300 && tx_agc2_q8_db10(q8) == 180 && tx_agc2_q8_db10(256) == 0,
	      "levels in dB x10: %d %d %d", (int)tx_agc2_target_db10(1036), (int)tx_agc2_q8_db10(q8),
	      (int)tx_agc2_q8_db10(256));
	ambeVoiceSetMicGainQ8(q8);
	ambeVoiceSetTxTarget(AMBE_TX_DMR, target);

	// HF hold on a sensitive input: an over that starts on a quiet S. Its blocks keep the manual gain (v0.15.1's
	// acquisition lifted them about 10 dB), measured from the input to tx_agc2's output, and the whole over hashes to
	// what the 2026-12-14 study's locked chain gives (its own tx_agc2_hf.h and tx_deess.h over v0.15.1's dc_block,
	// computed apart from this tree; v0.15.1's tx_agc2 gives 0xbd9d6309, and 0x76f3b0c3 with the de-esser)
	hf_signal();
	ag_over(src, AG_BLOCKS);
	ag_reference(AG_BLOCKS, target, q8, true, &g);
	ambeVoiceGetStats(&st);
	CHECK(ag_same(AG_BLOCKS), "quiet S start: the encoder's input is the reference's");
	{
		dc_block_t dc;
		int16_t x[160];
		double off = 0;
		dc_block_reset(&dc);
		for (int b = 0; b < 25; b++) {
			dc_block_process(&dc, ag_raw[b], x, 160);
			double px = 0, py = 0;
			for (int i = 0; i < 160; i++) {
				px += (double)x[i] * x[i];
				py += (double)(CONFIG_TX_DEESS ? ag_pre : ag_out)[b][i] * (CONFIG_TX_DEESS ? ag_pre : ag_out)[b][i];
			}
			double d = fabs(10 * log10(py / px) - 18);
			if (b >= 16 && d > off) off = d;
		}
		CHECK(off < 0.5 && st.tx_agc2_held >= 9, "the S at the manual gain: within %.2f dB, %u blocks held", off,
		      (unsigned)st.tx_agc2_held);
	}
	CHECK(ag_hash(ag_pre, AG_BLOCKS) == 0x27522234u &&
	      ag_hash(ag_out, AG_BLOCKS) == (CONFIG_TX_DEESS ? 0xcd82822bu : 0x27522234u),
	      "quiet S start: the study's locked output (0x%08x, 0x%08x)", (unsigned)ag_hash(ag_pre, AG_BLOCKS),
	      (unsigned)ag_hash(ag_out, AG_BLOCKS));

	// Quiet start: speech at -62 dBFS in -75 dBFS noise. The glue's output is the reference's, bit for bit
	ag_signal(-62, -75, -1);
	ag_over(src, AG_BLOCKS);
	ag_reference(AG_BLOCKS, target, q8, true, &g);
	ambeVoiceGetStats(&st);
	CHECK(ag_same(AG_BLOCKS), "quiet start: the encoder's input is dc_block + tx_agc2");
	CHECK(st.tx_agc2 == 1 && st.tx_gain_q16 == g && st.tx_target_rms == target, "telemetry: agc2 %u gain %u (%u)",
	      (unsigned)st.tx_agc2, (unsigned)st.tx_gain_q16, (unsigned)g);
	double first = ag_loud30(0, 50), steady = ag_loud30(50, AG_BLOCKS);
	CHECK(first > -33 && first < -27 && steady > -32 && steady < -28, "quiet start lifted: first second %.1f, then %.1f",
	      first, steady);
	CHECK(st.tx_mic_low_q8 <= q8 && st.tx_mic_low_q8 > 0, "lowest gain %u", (unsigned)st.tx_mic_low_q8);

	// Every block of every case below: RMS at most target + 2 dB (and a little rounding), no sample over the ceiling
	double worst = -96;
	int peak = 0;
#define AG_SCAN(n) do { for (int b_ = 0; b_ < (n); b_++) { double d_ = ag_db(ag_out[b_]); if (d_ > worst) worst = d_; \
	for (int i_ = 0; i_ < 160; i_++) if (abs(ag_out[b_][i_]) > peak) peak = abs(ag_out[b_][i_]); } } while (0)
	AG_SCAN(AG_BLOCKS);

	// A click at PTT over the same quiet speech: its block is held to target + 2 dB, and the speech after it still lifted
	ag_signal(-62, -75, 1);
	ag_over(src, AG_BLOCKS);
	ag_reference(AG_BLOCKS, target, q8, true, &g);
	ambeVoiceGetStats(&st);
	CHECK(ag_same(AG_BLOCKS), "click: the encoder's input is the reference's");
	CHECK(ag_db(ag_out[1]) <= -27.9, "click block %.1f dBFS", ag_db(ag_out[1]));
	CHECK(ag_loud30(50, AG_BLOCKS) > -32, "speech after the click lifted: %.1f", ag_loud30(50, AG_BLOCKS));
	AG_SCAN(AG_BLOCKS);

	// A thump (low frequency: it never moves the speech level) a second in: only the RMS cap holds it to the speech
	ag_signal2(-56, -75, -1, 50);
	ag_over(src, AG_BLOCKS);
	ag_reference(AG_BLOCKS, target, q8, true, &g);
	ambeVoiceGetStats(&st);
	CHECK(ag_same(AG_BLOCKS), "thump: the encoder's input is the reference's");
	CHECK(st.tx_agc2_capped > 0, "the cap counted: %u", (unsigned)st.tx_agc2_capped);
	double thump = -96;
	for (int b = 50; b < 65; b++) if (ag_db(ag_out[b]) > thump) thump = ag_db(ag_out[b]);
	CHECK(thump <= -27.9, "thump blocks at most %.1f dBFS", thump);
	CHECK(ag_loud30(75, AG_BLOCKS) > -32, "speech after the thump: %.1f", ag_loud30(75, AG_BLOCKS));
	AG_SCAN(AG_BLOCKS);

	// Re-key: a loud over, then the quiet one again. Each over starts fresh: the second is the reference's from reset
	ag_signal(-26, -70, -1);
	ag_over(src, AG_BLOCKS);
	AG_SCAN(AG_BLOCKS);
	double loud = ag_loud30(50, AG_BLOCKS);
	CHECK(loud > -31.5 && loud < -28.5, "loud talker leveled down: %.1f", loud);
	ag_signal(-62, -75, -1);
	ag_over(src, 60);
	ag_reference(60, target, q8, true, &g);
	CHECK(ag_same(60), "re-key: nothing kept from the loud over");

	// Noise only (no speech): never lifted past where the noise would reach -35 dBFS, nor above the manual gain's level
	// when that is already louder (-50 dBFS noise at +18 dB is about -31)
	static const double noise_in[] = { -60, -50 }, noise_max[] = { -34.5, -30.5 };
	for (unsigned k = 0; k < 2; k++) {
		ag_signal(-200, noise_in[k], -1);
		ag_over(src, AG_BLOCKS);
		ag_reference(AG_BLOCKS, target, q8, true, &g);
		CHECK(ag_same(AG_BLOCKS), "noise %.0f: the reference's", noise_in[k]);
		double most = -96;
		for (int b = 0; b < AG_BLOCKS; b++) if (ag_db(ag_out[b]) > most) most = ag_db(ag_out[b]);
		CHECK(most <= noise_max[k], "noise %.0f: out at most %.1f dBFS", noise_in[k], most);
	}

	// Bounds: a full-scale square with the mic's DC, clipped at both rails. No overflow, no sample past the ceiling
	for (int b = 0; b < AG_BLOCKS; b++)
		for (int i = 0; i < 160; i++)
			ag_raw[b][i] = (int16_t)((i / 4) & 1 ? -32768 : 32767);
	ag_over(src, AG_BLOCKS);
	ag_reference(AG_BLOCKS, target, q8, true, &g);
	ambeVoiceGetStats(&st);
	CHECK(ag_same(AG_BLOCKS), "full scale: the reference's");
	CHECK(st.tx_limited_blocks > 0 && st.tx_enc_peak <= TX_LEVEL_CEILING, "full scale: limited %u, peak %u",
	      (unsigned)st.tx_limited_blocks, (unsigned)st.tx_enc_peak);
	AG_SCAN(AG_BLOCKS);
	CHECK(worst <= -27.9 && peak <= TX_LEVEL_CEILING, "every block: worst %.2f dBFS, peak %d", worst, peak);

	// A custom target, -20 dBFS: the soft talker comes up to it
	ambeVoiceSetTxTarget(AMBE_TX_DMR, 3277);
	ag_signal(-50, -75, -1);
	ag_over(src, AG_BLOCKS);
	ag_reference(AG_BLOCKS, 3277, q8, true, &g);
	CHECK(ag_same(AG_BLOCKS), "target -20: the reference's");
	steady = ag_loud30(50, AG_BLOCKS);
	CHECK(steady > -22 && steady < -18, "target -20: %.1f", steady);

	// Off (no target): the manual gain with the limiter, exactly as without tx_agc2
	ambeVoiceSetTxTarget(AMBE_TX_DMR, 0);
	ag_signal(-40, -70, 3);
	ag_over(src, AG_BLOCKS);
	ag_reference(AG_BLOCKS, 0, q8, false, &g);
	ambeVoiceGetStats(&st);
	CHECK(ag_same(AG_BLOCKS) && st.tx_agc2 == 0, "Off: the manual gain, untouched (agc2 %u)", (unsigned)st.tx_agc2);

	// NXDN and YSF use the same adaptive chain when their own target is active.
	static const ambe_tx_profile_t other[] = { AMBE_TX_NXDN, AMBE_TX_YSF };
	for (unsigned k = 0; k < 2; k++) {
		ambeVoiceSetTxTarget(other[k], target);
		ambeVoiceTxProfile(other[k]);
		ag_signal(-50, -70, 3);
		ag_over(src, AG_BLOCKS);
		ag_reference(AG_BLOCKS, target, q8, true, &g);
		ambeVoiceGetStats(&st);
		CHECK(ag_same(AG_BLOCKS) && st.tx_agc2 == 1 && st.tx_profile == other[k], "profile %u: the adaptive stage",
		      (unsigned)other[k]);
		ambeVoiceSetTxTarget(other[k], 0);
	}
	ambeVoiceSetMicGain(5);
	ambeVoiceInit(&audio, &vocoder);
}
#endif

#if CONFIG_TX_DEESS
// The de-esser after tx_agc2 (tx_deess.h). The encoder's input must be the reference chain's, sample for sample, and,
// checked apart from that chain by a plain DFT of each block: vowels pass unchanged, a sibilant's high band (2.5 kHz
// and up) falls by at most 9 dB, the cut leaves the band under 1 kHz alone, steady noise is never cut, no sample
// passes the ceiling, and the telemetry counts what happened
static char ds_lab[AG_BLOCKS];	// 'S' sibilant, 'V' vowel, 'Q' quiet

// Overs that start on an S: per 300 ms, 100 ms of sibilant (five tones 2.65-3.85 kHz, s_rel dB over the vowel), 140 ms
// of vowel (ag_signal2's 250 Hz syllable) at speech_db, 60 ms quiet; noise at noise_db, the mic's DC
static void ds_signal(double speech_db, double s_rel, double noise_db)
{
	double a = 32768.0 * pow(10, speech_db / 20) * sqrt(2) / 1.24, nz = 32768.0 * pow(10, noise_db / 20) / 9459.0;
	double as = 32768.0 * pow(10, (speech_db + s_rel) / 20) * sqrt(2) / sqrt(5);
	ag_seed = 7;
	for (int b = 0; b < AG_BLOCKS; b++) {
		int c = b % 15;
		ds_lab[b] = c < 5 ? 'S' : c < 12 ? 'V' : 'Q';
		for (int i = 0; i < 160; i++) {
			int t = b * 160 + i;
			double v = 0;
			if (ds_lab[b] == 'S')
				for (int k = 0; k < 5; k++)
					v += as * sin(2 * M_PI * (2650 + 300 * k) * t / 8000.0 + 1.7 * k);
			else if (ds_lab[b] == 'V') {
				double ph = 2 * M_PI * 250 * t / 8000.0;
				v = a * (sin(ph) + 0.5 * sin(2 * ph + 0.4) + 0.4 * sin(3 * ph + 1.1)) / 1.2;
			}
			v += nz * ag_noise() + 1180;
			ag_raw[b][i] = (int16_t)lrint(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
	}
}

// Power of a block's DFT bins lo..hi (50 Hz each), dBFS; -200 for none
static double ds_band(const int16_t *p, int lo, int hi)
{
	double sum = 0;
	for (int k = lo; k <= hi; k++) {
		double re = 0, im = 0;
		for (int i = 0; i < 160; i++) {
			re += p[i] * cos(2 * M_PI * k * i / 160.0);
			im -= p[i] * sin(2 * M_PI * k * i / 160.0);
		}
		sum += (re * re + im * im) * (k == 0 || k == 80 ? 1 : 2) / (160.0 * 160.0);
	}
	return sum > 0 ? 10 * log10(sum / (32768.0 * 32768.0)) : -200;
}

// The glue's composition with a target per block: dc_block throughout; a nonzero target runs tx_agc2 and the
// de-esser, both started afresh when the target differs from the one they ran with (after Off too); Off runs
// tx_level_process from tx_agc2's last gain
static void ds_reference(int n, const uint16_t *targets, uint16_t gain_q8)
{
	dc_block_t dc;
	tx_agc2_t a;
	tx_deess_t d;
	tx_level_t lv;
	int16_t x[160];
	uint16_t cur = 0;
	dc_block_reset(&dc);
	tx_level_reset(&lv, (uint32_t)gain_q8 << 8);
	ag_ref_cut_blocks = 0;
	for (int b = 0; b < n; b++) {
		dc_block_process(&dc, ag_raw[b], x, 160);
		if (targets[b] != 0) {
			if (targets[b] != cur || b == 0) {
				cur = targets[b];
				tx_agc2_reset(&a, tx_agc2_target_db10(cur), tx_agc2_q8_db10(gain_q8));
				tx_deess_reset(&d);
			}
			lv.gain_q16 = tx_agc2_process(&a, x, ag_pre[b], tx_agc2_target_db10(cur), tx_agc2_q8_db10(gain_q8), cur,
						      NULL);
			memcpy(ag_ref[b], ag_pre[b], sizeof ag_ref[0]);
			uint32_t before = d.cut_blocks;
			tx_deess_process(&d, ag_ref[b], tx_agc2_target_db10(cur), NULL);
			ag_ref_cut_blocks += d.cut_blocks - before;
		} else {
			cur = 0;
			tx_level_process(&lv, x, ag_ref[b], 160, (uint32_t)gain_q8 << 8, 0, NULL);
			memcpy(ag_pre[b], ag_ref[b], sizeof ag_pre[0]);
		}
	}
}

// One transmission with a DMR target per block (set between blocks, as the menu would)
static void ds_over(const dmr_voice_source_t *src, int n, const uint16_t *targets)
{
	uint8_t frame[9];
	src->begin(src->ctx);
	for (int b = 0; b < n; b++) {
		ambeVoiceSetTxTarget(AMBE_TX_DMR, targets[b]);
		memcpy(mic, ag_raw[b], sizeof mic);
		ncap = 0;
		block();
		memcpy(ag_out[b], cap_pcm[0], sizeof ag_out[0]);
		while (src->next(frame, src->ctx)) {}
	}
	src->end(src->ctx);
	block();
}

typedef struct {
	int changed, s_cut3;	// blocks out != pre; sibilant blocks whose high band fell 3 dB or more
	double s_drop, max_drop, max_rise, vowel_dev, lf_resid, peak;	// mean S drop; extremes, dB
} ds_eval_t;

static ds_eval_t ds_eval(int n, const uint16_t *targets)
{
	ds_eval_t e = { .lf_resid = -200 };
	double s_sum = 0;
	int s_n = 0;
	for (int b = 0; b < n; b++) {
		for (int i = 0; i < 160; i++)
			if (abs(ag_out[b][i]) > e.peak) e.peak = abs(ag_out[b][i]);
		if (memcmp(ag_out[b], ag_pre[b], sizeof ag_out[0]) == 0) continue;
		e.changed++;
		if (targets != NULL && targets[b] == 0) e.max_drop = 99;	// Off: never touched
		double hb_pre = ds_band(ag_pre[b], 50, 80), hb_out = ds_band(ag_out[b], 50, 80), drop = hb_pre - hb_out;
		if (drop > e.max_drop) e.max_drop = drop;
		// a block's high band may rise only where it is 25 dB under the target (-55 dBFS) and stays there: the
		// filter's state carries the last block's cut into a quiet one
		if (-drop > e.max_rise && hb_out > -55) e.max_rise = -drop;
		if (ds_lab[b] == 'S') {
			s_sum += drop;
			s_n++;
			if (drop >= 3) e.s_cut3++;
		}
		if (ds_lab[b] == 'V') {
			double dv = fabs(ds_band(ag_pre[b], 0, 80) - ds_band(ag_out[b], 0, 80));
			if (dv > e.vowel_dev) e.vowel_dev = dv;
		}
		// what the de-esser took away under 500 Hz, against the block (the study's click check: no thump). The worst is
		// the vowel right after a cut S, where the high-pass still rings with the S: -38.3 dB here, -36.8 for a hot S
		int16_t r[160];
		for (int i = 0; i < 160; i++) r[i] = (int16_t)(ag_pre[b][i] - ag_out[b][i]);
		double lf = ds_band(r, 0, 10) - ds_band(ag_pre[b], 0, 80);
		if (lf > e.lf_resid) e.lf_resid = lf;
	}
	e.s_drop = s_n ? s_sum / s_n : 0;
	return e;
}

static void testDeess(void)
{
	ambeVoiceInit(&audio, &cap_vocoder);
	const dmr_voice_source_t *src = ambeVoiceSource();
	ambe_voice_stats_t st;
	const uint16_t q8 = mic_gain_db_q8(18), target = 1036;
	uint16_t tg[AG_BLOCKS];
	ambeVoiceSetMicGainQ8(q8);
	for (int b = 0; b < AG_BLOCKS; b++) tg[b] = target;

	// The block of the de-esser's own: a gain table within 0.05 dB of 10^(-c/200) and the 2 kHz Butterworth high-pass
	// its coefficients round (bilinear transform, Q14)
	double worst_gain = 0;
	for (int c = 0; c <= 150; c++) {
		double want = pow(10, -c / 200.0), dbe = fabs(20 * log10(tx_deess_gain(c) / 32768.0 / want));
		if (dbe > worst_gain) worst_gain = dbe;
	}
	double k = tan(M_PI * 2000 / 8000), q = 1 / sqrt(2), norm = 1 / (1 + k / q + k * k);
	CHECK(worst_gain < 0.05 && tx_deess_gain(-5) == 32768u && tx_deess_gain(400) == tx_deess_gain(150),
	      "gain table within %.3f dB", worst_gain);
	CHECK(lrint(norm * 16384) == TX_DEESS_B0 && lrint(-2 * (k * k - 1) * norm * 16384) == TX_DEESS_A1 &&
	      lrint(-(1 - k / q + k * k) * norm * 16384) == TX_DEESS_A2, "the 2 kHz Butterworth high-pass, Q14");

	// An over that starts on an S at a normal level (-50 dBFS at the mic, -32 after +18 dB): the reference's, bit for
	// bit; the S's high band cut by 3 to 9 dB and the vowels unchanged
	ds_signal(-50, 0, -80);
	ds_over(src, AG_BLOCKS, tg);
	ds_reference(AG_BLOCKS, tg, q8);
	ambeVoiceGetStats(&st);
	CHECK(ag_same(AG_BLOCKS), "S start: the encoder's input is dc_block + tx_agc2 + tx_deess");
	ds_eval_t e = ds_eval(AG_BLOCKS, tg);
	CHECK(e.changed > 0 && e.s_cut3 >= 10 && e.s_drop >= 3 && e.max_drop <= 9.2 && e.max_rise <= 0.2,
	      "S start: %d blocks changed, %d sibilants cut 3 dB+, mean %.1f, at most %.2f dB, rise %.2f dB", e.changed,
	      e.s_cut3, e.s_drop, e.max_drop, e.max_rise);
	CHECK(e.vowel_dev < 0.2 && e.lf_resid < -35, "vowels within %.2f dB; under 500 Hz the cut is %.1f dB down",
	      e.vowel_dev, e.lf_resid);
	CHECK(e.peak <= TX_LEVEL_CEILING && st.tx_enc_peak == (uint32_t)e.peak, "peak %.0f, telemetry %u", e.peak,
	      (unsigned)st.tx_enc_peak);
	CHECK(st.tx_deess_blocks == ag_ref_cut_blocks && st.tx_deess_blocks > 0 && st.tx_agc2 == 1,
	      "telemetry: %u blocks cut (%u)", (unsigned)st.tx_deess_blocks, (unsigned)ag_ref_cut_blocks);
	// HF hold: the leading S never raises the gain. Its blocks leave tx_agc2 at the manual +18 dB, measured on the
	// dc-blocked input apart from the chain (v0.15.1's acquisition lifted it 3 dB a block)
	CHECK(st.tx_agc2_held >= 4, "HF hold: %u blocks held", (unsigned)st.tx_agc2_held);
	{
		dc_block_t dc;
		int16_t x[160];
		double worst = 0;
		dc_block_reset(&dc);
		for (int b = 0; b < 5; b++) {
			dc_block_process(&dc, ag_raw[b], x, 160);
			double g = ds_band(ag_pre[b], 0, 80) - ds_band(x, 0, 80) - 18;
			if (b >= 1 && fabs(g) > worst) worst = fabs(g);
		}
		CHECK(worst < 0.5, "the leading S at the manual gain: within %.2f dB", worst);
	}

	// Re-key: the same over again starts afresh, the de-esser's noise floor and cut included
	ds_over(src, AG_BLOCKS, tg);
	CHECK(ag_same(AG_BLOCKS), "re-key: nothing kept from the last over");

	// A hot S (+8 dB over the vowel) is still cut at most 9 dB; a soft talker's S (-62 dBFS) mostly stays
	ds_signal(-50, 8, -80);
	ds_over(src, AG_BLOCKS, tg);
	ds_reference(AG_BLOCKS, tg, q8);
	e = ds_eval(AG_BLOCKS, tg);
	CHECK(ag_same(AG_BLOCKS) && e.max_drop <= 9.2 && e.s_drop >= 4 && e.vowel_dev < 0.2,
	      "hot S: mean %.1f, at most %.2f dB, vowels %.2f", e.s_drop, e.max_drop, e.vowel_dev);

	// Steady noise with no speech is never cut: hiss (-55 dBFS), and a 3.1 kHz whine over it from the first block
	static const double nz_db[] = { -70, -55, -45 };
	for (unsigned i = 0; i < 3; i++) {
		ds_signal(-200, 0, nz_db[i]);
		if (i == 2)
			for (int b = 0; b < AG_BLOCKS; b++)
				for (int j = 0; j < 160; j++)
					ag_raw[b][j] = (int16_t)(ag_raw[b][j] + lrint(300 * sin(2 * M_PI * 3100 * (b * 160 + j) / 8000.0)));
		ds_over(src, AG_BLOCKS, tg);
		ds_reference(AG_BLOCKS, tg, q8);
		ambeVoiceGetStats(&st);
		e = ds_eval(AG_BLOCKS, tg);
		CHECK(ag_same(AG_BLOCKS) && e.changed == 0 && st.tx_deess_blocks == 0, "noise %.0f dBFS: never cut (%d, %u)",
		      nz_db[i], e.changed, (unsigned)st.tx_deess_blocks);
	}

	// A click on an S over: its block is still held to target + 2 dB, nothing over the ceiling
	ds_signal(-50, 0, -80);
	for (int j = 0; j < 40; j++)
		ag_raw[20][j] = (int16_t)(ag_raw[20][j] + lrint(20000 * sin(2 * M_PI * 1800 * j / 8000.0 + 0.3) * exp(-j / 10.0)));
	ds_over(src, AG_BLOCKS, tg);
	ds_reference(AG_BLOCKS, tg, q8);
	e = ds_eval(AG_BLOCKS, tg);
	CHECK(ag_same(AG_BLOCKS) && ag_db(ag_out[20]) <= -27.9 && e.peak <= TX_LEVEL_CEILING,
	      "click: block %.1f dBFS, peak %.0f", ag_db(ag_out[20]), e.peak);

	// Bypass and back, then a target change: each start of tx_agc2 starts the de-esser too; Off is the shared
	// leveler, untouched
	for (int b = 0; b < AG_BLOCKS; b++) tg[b] = b < 40 ? target : b < 70 ? 0 : b < 110 ? target : 3277;
	ds_over(src, AG_BLOCKS, tg);
	ds_reference(AG_BLOCKS, tg, q8);
	ambeVoiceGetStats(&st);
	e = ds_eval(AG_BLOCKS, tg);
	CHECK(ag_same(AG_BLOCKS) && e.max_drop <= 9.2 && st.tx_deess_blocks == ag_ref_cut_blocks,
	      "bypass and target change: the reference's (%u blocks cut)", (unsigned)st.tx_deess_blocks);
	{
		bool off_same = true;
		for (int b = 40; b < 70; b++) off_same = off_same && memcmp(ag_out[b], ag_pre[b], sizeof ag_out[0]) == 0;
		CHECK(off_same, "Off blocks: no de-esser");
	}

	// Custom levels: targets -40, -20 and -10 dBFS with manual 0, +12 and +24 dB, a normal and a hot S
	static const uint16_t targets[] = { 328, 3277, 10362 };
	static const int gains[] = { 0, 12, 24 };
	int bad = 0;
	double worst_drop = 0, worst_vowel = 0, worst_peak = 0;
	for (unsigned ti = 0; ti < 3; ti++)
		for (unsigned gi = 0; gi < 3; gi++)
			for (int hot = 0; hot < 2; hot++) {
				uint16_t g8 = gains[gi] ? mic_gain_db_q8(gains[gi]) : 256;
				ambeVoiceSetMicGainQ8(g8);
				for (int b = 0; b < AG_BLOCKS; b++) tg[b] = targets[ti];
				ds_signal(-50 + 10 * (int)ti - gains[gi] + 18, hot ? 8 : 0, -80);
				ds_over(src, AG_BLOCKS, tg);
				ds_reference(AG_BLOCKS, tg, g8);
				ambeVoiceGetStats(&st);
				e = ds_eval(AG_BLOCKS, tg);
				bad += !ag_same(AG_BLOCKS) || st.tx_deess_blocks != ag_ref_cut_blocks ||
				       st.tx_enc_peak != (uint32_t)e.peak;
				if (e.max_drop > worst_drop) worst_drop = e.max_drop;
				if (e.vowel_dev > worst_vowel) worst_vowel = e.vowel_dev;
				if (e.peak > worst_peak) worst_peak = e.peak;
			}
	CHECK(bad == 0 && worst_drop <= 9.2 && worst_vowel < 0.2 && worst_peak <= TX_LEVEL_CEILING,
	      "custom levels: %d differ, cut at most %.2f dB, vowels %.2f, peak %.0f", bad, worst_drop, worst_vowel,
	      worst_peak);

	// NXDN and YSF with a target use the same de-esser after the adaptive level.
	static const ambe_tx_profile_t other[] = { AMBE_TX_NXDN, AMBE_TX_YSF };
	uint32_t g = 0;
	ambeVoiceSetMicGainQ8(q8);
	ambeVoiceSetTxTarget(AMBE_TX_DMR, target);
	ds_signal(-50, 8, -80);
	for (unsigned i = 0; i < 2; i++) {
		ambeVoiceSetTxTarget(other[i], target);
		ambeVoiceTxProfile(other[i]);
		ag_over(src, AG_BLOCKS);
		ag_reference(AG_BLOCKS, target, q8, true, &g);
		ambeVoiceGetStats(&st);
		CHECK(ag_same(AG_BLOCKS) && st.tx_deess_blocks == ag_ref_cut_blocks && st.tx_agc2 == 1,
		      "profile %u: adaptive stage and de-esser",
		      (unsigned)other[i]);
		ambeVoiceSetTxTarget(other[i], 0);
	}
	ambeVoiceSetTxTarget(AMBE_TX_DMR, 0);
	ambeVoiceSetMicGain(5);
	ambeVoiceInit(&audio, &vocoder);
}
#endif

int main(void)
{
	ambeVoiceInit(&audio, &vocoder);
	testRouteTakeover();
	testRx();
	testTx();
	testSimplex();
	testMicStats();
	testFlagsMap();
	testEncodeOptions();
	// These check the encoder's input sample for sample, or feed a steady level as the mic, which the DC block would
	// take out. The gain after the DC block is the same code: ambeVoiceTest and ambeVoiceLevelTest run them
	if (!CONFIG_TX_DC_BLOCK) {
		testMicGain();
#if CONFIG_TX_MIC_LIMITER
		testTxProfiles();
#endif
		testRepeats();
	}
	testMicGate();
#if CONFIG_TX_MIC_LIMITER
	testMicGateHoldsLimiter();
#endif
#if CONFIG_VOICE_CAPTURE
	testCapture();
#endif
#if CONFIG_TX_DC_BLOCK
	testTxDcBlock();
#endif
#if CONFIG_TX_AGC2
	testAgc2();
#endif
#if CONFIG_TX_DEESS
	testDeess();
#endif
	int previous_stops = stops, previous_starts = starts;
	ambeVoiceStop();
	CHECK(stops == previous_stops + 1 && !speaker_on, "stop");
	ambeVoiceSink()->begin(NULL, NULL);
	CHECK(starts == previous_starts + 1, "restarted after stop");
	// A beep's own stream routed the speaker (a talk permit tone), then the voice stream took the callback over with
	// nothing to play: its first block gives the route back
	ambeVoiceStop();
	fake_speaker(true);
	ambeVoiceSink()->begin(NULL, NULL);
	block();
	CHECK(starts == previous_starts + 2 && !speaker_on,
	      "the route a beep left on is sent off on the stream's first block");
	block();
	CHECK(!speaker_on, "and stays off");
#if CONFIG_RX_AGC
	testReceiveAgc();
#endif
	printf("# ambeVoiceTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
