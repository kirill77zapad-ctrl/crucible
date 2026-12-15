// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// D-STAR receive: the engine (core/dstar/dstar_engine.c) through the framer and the air interface session, on a
// made-up provider fed whole transmissions (preamble, header pattern, coded header, voice frames with slow data, end
// pattern) a chunk at a time, with noise between them. A call from its header with every voice frame in order, in
// both senses; the slow data's message; late entry at a data sync, its header from the slow data; a header that fails
// its FCS; the signal lost; a retune; noise alone; soft noise; a provider without soft values.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dstar/dstar_engine.h"
#include "air/air_syms.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng_state = 0xD5A2D5A2;
static uint32_t rng(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}
static double gauss(void)
{
	double u = ((rng() >> 8) + 1.0) / 16777217.0, v = ((rng() >> 8) + 1.0) / 16777217.0;

	return sqrt(-2.0 * log(u)) * cos(6.283185307179586 * v);
}

// ── The provider: receive only. A chunk is 30 ms ──
#define CHUNK	144
static air_event_cb_t prov_cb;
static void *prov_ctx;
static uint32_t now_us;
static double noise_sd;		// soft noise, in units of the outer symbol's level
static bool prov_soft = true;

static uint32_t p_fit(const air_profile_t *pr)
{
	return pr->sym_rate == 4800 && pr->levels == 2 ? AIR_FIT_RX | (prov_soft ? AIR_FIT_SOFT : 0) : 0;
}
static bool p_open(const air_profile_t *pr, air_event_cb_t cb, void *ctx) { (void)pr; prov_cb = cb; prov_ctx = ctx; return true; }
static void p_close(void) { prov_cb = NULL; }
static void p_restart(void) { }
static bool p_begin(void) { return false; }
static bool p_queue(const air_tx_chunk_t *c) { (void)c; return false; }
static uint8_t p_space(void) { return 0; }
static void p_end(void) { }
static void p_abort(void) { }
static uint32_t p_now(void) { return now_us; }
static hal_air_t air = { p_fit, p_open, p_close, p_restart, p_begin, p_queue, p_space, p_end, p_abort, p_now,
			 NULL, NULL, NULL, NULL, 72, 4, 60, 100 };

// The bits on air: 1 is +3, 0 is -3
#define AIR_MAX	(120000u)
static uint8_t on_air[AIR_MAX];
static uint32_t nair;
static bool air_inv;

static void put_bit(unsigned b)
{
	if (nair < AIR_MAX)
		on_air[nair++] = (uint8_t)(b & 1u);
}
static void put_bytes(const uint8_t *b, unsigned nbits)
{
	for (unsigned i = 0; i < nbits; i++)
		put_bit(b[i >> 3] >> (i & 7u));
}
static void put_noise(unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		put_bit(rng() >> 7);
}

static void play_air(void)
{
	for (uint32_t at = 0; at < nair; at += CHUNK) {
		uint8_t hard[CHUNK / 4];
		int8_t soft[CHUNK];
		uint16_t n = (uint16_t)(nair - at < CHUNK ? nair - at : CHUNK);

		for (uint16_t i = 0; i < n; i++) {
			unsigned b = on_air[at + i] ^ (air_inv ? 1u : 0u);
			double v = (b ? 1.0 : -1.0) + noise_sd * gauss();
			int s = (int)lround(v * AIR_SOFT_OUTER);

			soft[i] = (int8_t)(s > 127 ? 127 : s < -127 ? -127 : s);
			air_sym_put(hard, i, v >= 0 ? 1 : 3);
		}
		air_chunk_t c = { .t_us = now_us, .nsyms = n, .sync_at = -1, .hard = hard, .soft = prov_soft ? soft : NULL };
		air_event_t e = { .kind = AIR_EV_RX, .t_us = now_us, .chunk = &c };
		now_us += 30000;
		if (prov_cb)
			prov_cb(&e, prov_ctx);
	}
	nair = 0;
}

// ── A transmission ──
typedef struct {
	const char *my, *ur, *rpt1, *rpt2, *suffix;
	const char *msg;	// the slow data's message in the first superframe, else the header repeats
	uint16_t frames;	// voice frames
	uint16_t skip;		// frames before this one are not on air (joined late); the header neither
	bool bad_header;	// the coded header's bits garbled
	bool no_end;		// the transmission stops without its end pattern
	bool data_flag;		// a DD header
} tx_t;

// Voice bytes that look random, as coded voice does (a counting pattern matches a sync now and then), and tell the
// frame they came from
static uint8_t voice_byte(uint16_t n, int i)
{
	uint32_t x = n * 0x9E3779B1u + (uint32_t)i * 0x85EBCA77u + 1u;

	x ^= x >> 15;
	x *= 0x2C1B3C6Du;
	x ^= x >> 12;
	return (uint8_t)(x >> 24);
}

static void callsign(uint8_t *out, const char *s, unsigned n)
{
	memset(out, ' ', n);
	for (unsigned i = 0; s && s[i] && i < n; i++)
		out[i] = (uint8_t)s[i];
}

static void header_make(const tx_t *t, dstar_header_t *h)
{
	memset(h, 0, sizeof *h);
	h->flags[0] = t->data_flag ? DSTAR_FLAG_DATA : 0;
	callsign(h->my, t->my, DSTAR_CALL_CHARS);
	callsign(h->ur, t->ur ? t->ur : "CQCQCQ", DSTAR_CALL_CHARS);
	callsign(h->rpt1, t->rpt1 ? t->rpt1 : "DIRECT", DSTAR_CALL_CHARS);
	callsign(h->rpt2, t->rpt2 ? t->rpt2 : "DIRECT", DSTAR_CALL_CHARS);
	callsign(h->suffix, t->suffix, DSTAR_SUFFIX_CHARS);
}

static void slow_msg(const char *msg, unsigned seq, uint8_t slow[DSTAR_SLOW_BYTES])
{
	char m[DSTAR_MSG_CHARS];
	unsigned blk = (seq - 1u) / 2u;

	memset(slow, 0x66, DSTAR_SLOW_BYTES);
	if (blk >= 4)
		return;
	memset(m, ' ', sizeof m);
	memcpy(m, msg, strlen(msg) < sizeof m ? strlen(msg) : sizeof m);
	if (seq & 1u) {
		slow[0] = (uint8_t)(0x40u + blk);
		memcpy(slow + 1, m + blk * 5u, 2);
	} else {
		memcpy(slow, m + blk * 5u + 2u, 3);
	}
}

static void tx_put(const tx_t *t)
{
	static const uint16_t fsync = 0x7650;
	dstar_header_t h;
	uint8_t raw[DSTAR_HDR_FCS_BYTES], coded[DSTAR_HDR_AIR_BYTES];

	header_make(t, &h);
	dstar_header_pack(&h, raw);
	if (!t->skip) {
		for (unsigned k = 0; k < DSTAR_PREAMBLE_BITS; k++)
			put_bit((k & 1u) ? 0 : 1);
		for (unsigned k = 0; k < DSTAR_HDR_SYNC_BITS; k++)
			put_bit(fsync >> (14 - k));
		dstar_header_encode(&h, coded);
		if (t->bad_header)
			for (unsigned k = 0; k < 120; k++)
				coded[(k * 37u) % DSTAR_HDR_AIR_BYTES] ^= (uint8_t)(1u << (k % 8u));
		put_bytes(coded, DSTAR_HDR_CODED);
	}
	for (uint16_t n = t->skip; n < t->frames; n++) {
		uint8_t voice[DSTAR_VOICE_BYTES], slow[DSTAR_SLOW_BYTES], fr[DSTAR_FRAME_BYTES];
		unsigned seq = n % DSTAR_FRAMES;

		for (int i = 0; i < DSTAR_VOICE_BYTES; i++)
			voice[i] = voice_byte(n, i);
		if (t->msg && n < DSTAR_FRAMES)
			slow_msg(t->msg, seq, slow);
		else
			dstar_slow_header(raw, seq, slow);
		dstar_frame_encode(fr, voice, slow, seq);
		put_bytes(fr, DSTAR_FRAME_BITS);
	}
	if (!t->no_end) {
		put_bytes(dstar_end_pattern, DSTAR_END_BITS);
		for (unsigned k = 0; k < 48; k++)
			put_bit(k & 1u);
	}
}

// ── What the engine hands on ──
static struct {
	unsigned starts, updates, ends, voice;
	unsigned firsts;
	int16_t first_n;	// the frame number of the first voice frame, -1 none
	unsigned out_of_order;	// frames whose voice is not the next one expected
	dstar_call_t start, last;
	int16_t next;
} got;

static void reset_got(void)
{
	memset(&got, 0, sizeof got);
	got.first_n = -1;
	got.next = -1;
}

// Which frame a voice field is: frame numbers run below 256 in these tests
static int16_t frame_no(const uint8_t v[DSTAR_VOICE_BYTES])
{
	for (int16_t n = 0; n < 256; n++)
		if (memcmp(v, (uint8_t[]){ voice_byte((uint16_t)n, 0), voice_byte((uint16_t)n, 1), voice_byte((uint16_t)n, 2),
				voice_byte((uint16_t)n, 3), voice_byte((uint16_t)n, 4), voice_byte((uint16_t)n, 5),
				voice_byte((uint16_t)n, 6), voice_byte((uint16_t)n, 7), voice_byte((uint16_t)n, 8) }, 9) == 0)
			return n;
	return -1;
}

static void h_start(const dstar_call_t *c, void *ctx) { (void)ctx; got.starts++; got.start = *c; got.last = *c; }
static void h_update(const dstar_call_t *c, void *ctx) { (void)ctx; got.updates++; got.last = *c; }
static void h_voice(const uint8_t v[DSTAR_VOICE_BYTES], bool first, void *ctx)
{
	int16_t n = frame_no(v);

	(void)ctx;
	got.voice++;
	if (first) {
		got.firsts++;
		got.first_n = n;
	} else if (n != got.next) {
		got.out_of_order++;
	}
	got.next = (int16_t)(n + 1);
}
static void h_end(void *ctx) { (void)ctx; got.ends++; }

static const dstar_engine_hooks_t hooks = { h_start, h_update, h_voice, h_end, NULL, NULL };
static dstar_engine_t eng;

static bool field_is(const uint8_t *f, const char *s, unsigned n)
{
	uint8_t want[DSTAR_CALL_CHARS];

	callsign(want, s, n);
	return memcmp(f, want, n) == 0;
}

static void run(const tx_t *t, unsigned noise_before)
{
	reset_got();
	put_noise(noise_before);
	tx_put(t);
	// A data sync noise matches holds the framer a superframe; two of them, so the next test starts searching
	put_noise(2 * DSTAR_SYNC_EVERY + 1000);
	play_air();
}

static void test_call(bool inv)
{
	tx_t t = { .my = "N0CALL", .ur = "CQCQCQ", .rpt1 = "W1AW   B", .rpt2 = "W1AW   G", .suffix = "ID51", .frames = 50 };
	dstar_engine_view_t v;

	air_inv = inv;
	run(&t, 1000);
	CHECK(got.starts == 1, "%s: one call, %u", inv ? "inverted" : "normal", got.starts);
	CHECK(got.ends == 1, "%s: it ended, %u", inv ? "inverted" : "normal", got.ends);
	CHECK(got.start.have_header && !got.start.late, "%s: started from its header", inv ? "inverted" : "normal");
	CHECK(got.start.inverted == inv, "%s: the sense", inv ? "inverted" : "normal");
	CHECK(field_is(got.start.h.my, "N0CALL", 8) && field_is(got.start.h.rpt1, "W1AW   B", 8) &&
	      field_is(got.start.h.suffix, "ID51", 4), "%s: the header's fields", inv ? "inverted" : "normal");
	CHECK(got.voice == 50 && got.first_n == 0 && got.out_of_order == 0, "%s: every voice frame in order: %u from %d, %u out",
	      inv ? "inverted" : "normal", got.voice, got.first_n, got.out_of_order);
	dstar_engine_view(&eng, &v);
	CHECK(!v.rx_active && v.stats.ends >= 1, "%s: the view: ended by the end pattern", inv ? "inverted" : "normal");
	air_inv = false;
}

static void test_message(void)
{
	tx_t t = { .my = "K1ABC", .msg = "Hello from the lab", .frames = 63 };

	run(&t, 500);
	CHECK(got.starts == 1 && strcmp(got.last.msg, "Hello from the lab") == 0, "message: \"%s\"", got.last.msg);
	CHECK(got.updates >= 1, "message: an update for it");
}

static void test_late(unsigned skip)
{
	tx_t t = { .my = "JA1XYZ", .suffix = "D74", .frames = 130, .skip = (uint16_t)skip };
	// The first data sync on air is confirmed by the next: voice from that superframe on
	unsigned first = (skip + DSTAR_FRAMES - 1u) / DSTAR_FRAMES * DSTAR_FRAMES + DSTAR_FRAMES;

	run(&t, 777);
	CHECK(got.starts == 1 && got.start.late && !got.start.have_header, "late %u: joined at a data sync", skip);
	CHECK(got.first_n == (int16_t)first, "late %u: first voice frame %d, want %u", skip, got.first_n, first);
	CHECK(got.voice == 130u - first && got.out_of_order == 0, "late %u: %u voice frames, %u out", skip, got.voice,
	      got.out_of_order);
	CHECK(got.last.have_header && field_is(got.last.h.my, "JA1XYZ", 8) && field_is(got.last.h.suffix, "D74", 4),
	      "late %u: its header from the slow data", skip);
	CHECK(got.ends == 1, "late %u: ended", skip);
}

static void test_bad_header(void)
{
	tx_t t = { .my = "G4ABC", .frames = 64, .bad_header = true };
	dstar_engine_view_t v;
	uint32_t fail0;

	dstar_engine_view(&eng, &v);
	fail0 = v.stats.hdr_fail;
	run(&t, 400);
	dstar_engine_view(&eng, &v);
	CHECK(v.stats.hdr_fail == fail0 + 1, "bad header: counted, %u", v.stats.hdr_fail - fail0);
	CHECK(got.starts == 1 && got.start.late, "bad header: joined at frame 21's data sync, confirming frame 0's");
	CHECK(got.first_n == DSTAR_FRAMES && got.voice == 64 - DSTAR_FRAMES, "bad header: voice from frame %d, %u", got.first_n, got.voice);
	CHECK(got.last.have_header, "bad header: the header from the slow data");
}

static void test_data_header(void)
{
	tx_t t = { .my = "DD1ABC", .frames = 0, .data_flag = true };	// DD data follows in its own format

	run(&t, 300);
	CHECK(got.starts == 0 && got.voice == 0, "DD header: not a voice call (%u, %u)", got.starts, got.voice);
}

static void test_lost(void)
{
	tx_t t = { .my = "VK2XX", .frames = 40, .no_end = true };
	dstar_engine_view_t v;
	uint32_t lost0;

	dstar_engine_view(&eng, &v);
	lost0 = v.stats.lost;
	reset_got();
	put_noise(300);
	tx_put(&t);
	put_noise(9000);	// two superframes without a data sync, from wherever the last unit stood
	play_air();
	dstar_engine_view(&eng, &v);
	CHECK(got.starts == 1 && got.ends == 1, "lost: started and ended (%u, %u)", got.starts, got.ends);
	CHECK(v.stats.lost == lost0 + 1, "lost: counted");
	CHECK(got.voice >= 40, "lost: every voice frame (%u; frames of noise may follow until the loss)", got.voice);
}

static void test_retune(void)
{
	tx_t t = { .my = "W9ZZZ", .frames = 30, .no_end = true };

	reset_got();
	put_noise(200);
	tx_put(&t);
	play_air();
	CHECK(got.starts == 1 && got.ends == 0, "retune: in a call");
	dstar_engine_retuned(&eng);
	put_noise(150);
	play_air();
	CHECK(got.ends == 1, "retune: the call ended at the next chunk (%u)", got.ends);
}

static void test_noise(void)
{
	reset_got();
	noise_sd = 0;
	put_noise(48000);	// 10 s
	play_air();
	CHECK(got.starts == 0, "noise alone: no call (%u)", got.starts);
}

static void test_soft_noise(void)
{
	tx_t t = { .my = "N0CALL", .frames = 105 };

	noise_sd = 0.38;	// about 0.4 % of bits wrong
	run(&t, 500);
	noise_sd = 0;
	CHECK(got.starts == 1 && got.start.have_header && !got.start.late, "soft noise: from its header (%u)", got.starts);
	CHECK(got.voice >= 100, "soft noise: %u of 105 voice frames", got.voice);
}

int main(void)
{
	CHECK(dstar_engine_fit(&air) & AIR_FIT_RX, "the provider takes the profile");
	CHECK(dstar_engine_begin(&eng, &air, &hooks, NULL), "begin");
	test_call(false);
	test_call(true);
	test_message();
	for (unsigned skip = 1; skip < 40; skip += 7)
		test_late(skip);
	test_bad_header();
	test_data_header();
	test_lost();
	test_retune();
	test_noise();
	test_soft_noise();
	dstar_engine_end(&eng);

	prov_soft = false;
	CHECK(dstar_engine_begin(&eng, &air, &hooks, NULL), "begin, no soft values");
	test_call(false);
	test_late(9);
	dstar_engine_end(&eng);

	printf("dstarEngineTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
