// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// M17 transmit (docs/spec/m17.md 7): the call layer's frames (core/m17/m17_call.c) against frames built here from the
// specification's layout, on the frame encoders m17Test checks bit for bit against libm17's vectors: the preamble
// (+3 -3), the LSF (DST, SRC, TYPE with the CAN, META empty, CRC), stream frames whose LICH counter runs 0-5 over the
// LSF's bytes and whose FN counts up from 0 with the end bit on the last, then EoT (0x555D over the frame). Where the
// operator lets go: in the preamble, with half a frame of voice, with a whole frame not yet sent, with one half sent.
// Then two engines on made-up providers, one transmitting into the other's receiver through the session and the
// framer: the call heard with our callsign, the destination and the CAN, every voice frame in order, the end bit and
// EoT; an encoder that stalls is covered with silence; PTT refused without a callsign or a transmitter.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "m17/m17_engine.h"
#include "air/air_syms.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const uint8_t silence[M17_VOICE_FRAME_BYTES] = { 0x01, 0x00, 0x09, 0x43, 0x9C, 0xE4, 0x21, 0x08 };

// Voice frame k: 8 bytes no other k makes (its first two bytes are k), never silence's
static void voice_of(uint16_t k, uint8_t v[M17_VOICE_FRAME_BYTES])
{
	v[0] = (uint8_t)(k >> 8);
	v[1] = (uint8_t)k;
	for (int i = 2; i < M17_VOICE_FRAME_BYTES; i++)
		v[i] = (uint8_t)(k * 31u + (unsigned)i * 7u + 0xA0u);
}

// ── The call layer alone ──
#define FRAMES_MAX	64
static uint8_t out[FRAMES_MAX][M17_FRAME_BYTES];
static uint16_t nout;

// Moves `n` symbols out, in pieces of `piece` (a provider takes what it has room for)
static void drain(m17_call_tx_t *t, uint16_t piece, uint16_t max_syms)
{
	while (max_syms) {
		uint16_t first, n = m17_call_tx_ready(t, &first);

		if (n == 0)
			return;
		if (n > piece)
			n = piece;
		if (n > max_syms)
			n = max_syms;
		uint32_t at = (uint32_t)nout * M17_FRAME_SYMS + first;
		for (uint16_t i = 0; i < n; i++)
			air_sym_put(out[0], (uint16_t)(at + i), air_sym_get(m17_call_tx_syms(t), (uint16_t)(first + i)));
		m17_call_tx_sent(t, n);
		max_syms = (uint16_t)(max_syms - n);
		if (first + n == M17_FRAME_SYMS)
			nout++;
	}
}

// What the specification says the transmission is: preamble, LSF, stream frames of these voice frames (silence
// where a frame of them is short), EoT
static uint16_t expect(const m17_tx_id_t *id, const uint16_t *voice, uint16_t nvoice, uint16_t min_frames,
		       uint8_t want[][M17_FRAME_BYTES])
{
	uint8_t lsf[M17_LSF_BYTES] = { 0 };
	uint16_t type = (uint16_t)(0x0001u | 0x0004u | (unsigned)id->can << 7);	// stream, Codec 2 3200 voice, the CAN
	uint16_t n = 0, frames = (uint16_t)((nvoice + 1u) / 2u);

	if (frames < min_frames)
		frames = min_frames;

	memset(want[n++], 0x77, M17_FRAME_BYTES);			// +3 -3 (dibits 01 11)
	for (int i = 0; i < 6; i++) {
		lsf[i] = (uint8_t)(id->dst >> (40 - 8 * i));
		lsf[6 + i] = (uint8_t)(id->src >> (40 - 8 * i));
	}
	lsf[12] = (uint8_t)(type >> 8);
	lsf[13] = (uint8_t)type;
	m17_lsf_crc_set(lsf);
	CHECK(m17_lsf_crc_ok(lsf), "the expected LSF's CRC");
	m17_lsf_put(want[n++], lsf);
	for (uint16_t f = 0; f < frames; f++) {
		uint8_t lich[M17_LICH_BYTES], payload[M17_STREAM_BYTES];
		uint8_t cnt = (uint8_t)(f % 6u);

		memcpy(lich, &lsf[5 * cnt], 5);
		lich[5] = (uint8_t)(cnt << 5);
		for (int h = 0; h < 2; h++) {
			uint16_t k = (uint16_t)(2 * f + (uint16_t)h);

			if (k < nvoice)
				voice_of(voice[k], &payload[h * M17_VOICE_FRAME_BYTES]);
			else
				memcpy(&payload[h * M17_VOICE_FRAME_BYTES], silence, M17_VOICE_FRAME_BYTES);
		}
		m17_stream_put(want[n++], lich, (uint16_t)(f | (f + 1u == frames ? 0x8000u : 0u)), payload);
	}
	for (int i = 0; i < M17_FRAME_BYTES; i += 2) {
		want[n][i] = 0x55;
		want[n][i + 1] = 0x5D;
	}
	return (uint16_t)(n + 1);
}

static void compare(const char *what, const uint8_t want[][M17_FRAME_BYTES], uint16_t nwant)
{
	CHECK(nout == nwant, "%s: %u frames, want %u", what, nout, nwant);
	for (uint16_t f = 0; f < nout && f < nwant; f++)
		CHECK(memcmp(out[f], want[f], M17_FRAME_BYTES) == 0, "%s: frame %u as the specification's", what, f);
}

static m17_tx_id_t id_echo(uint8_t can)
{
	m17_tx_id_t id = { .can = can };

	CHECK(m17_addr_encode("N0CALL", 6, &id.src) && id.src == 0x00004B13D106ull, "N0CALL's address");
	CHECK(m17_addr_dest("#ECHO", 5, &id.dst), "#ECHO's address");
	return id;
}

static uint8_t want[FRAMES_MAX][M17_FRAME_BYTES];

static void test_frames(void)
{
	m17_call_tx_t t;
	m17_tx_id_t id = id_echo(5);
	uint16_t v[20];
	uint8_t f[M17_VOICE_FRAME_BYTES];

	CHECK(id.dst >= 0xEE6B28000000ull, "#ECHO is a special address");
	// 14 voice frames, the operator lets go with the 7th stream frame built and nothing of it sent
	for (uint16_t k = 0; k < 14; k++)
		v[k] = (uint16_t)(k + 1u);
	nout = 0;
	m17_call_tx_begin(&t, &id);
	CHECK(!m17_call_tx_voice(&t, f), "no voice taken during the preamble");
	drain(&t, 72, M17_FRAME_SYMS);
	CHECK(nout == 1, "the preamble went alone");
	drain(&t, 50, M17_FRAME_SYMS);
	CHECK(nout == 2, "then the LSF");
	for (uint16_t k = 0; k < 14; k++) {
		voice_of(v[k], f);
		CHECK(m17_call_tx_voice(&t, f), "voice %u taken", k);
		CHECK(!m17_call_tx_done(&t), "not done");
		if (k < 13)
			drain(&t, 72, 0xFFFF);
	}
	m17_call_tx_end(&t, silence);
	drain(&t, 72, 0xFFFF);
	CHECK(m17_call_tx_done(&t), "done after EoT");
	compare("14 frames", want, expect(&id, v, 14, 1, want));
	CHECK(t.frames == 7, "7 stream frames: %u", t.frames);

	// The operator lets go in the preamble: one stream frame, all silence, the last
	nout = 0;
	m17_call_tx_begin(&t, &id);
	drain(&t, 100, 100);
	m17_call_tx_end(&t, silence);
	for (int i = 0; i < 10 && !m17_call_tx_done(&t); i++) {
		drain(&t, 72, 0xFFFF);
		m17_call_tx_voice(&t, silence);
	}
	compare("let go in the preamble", want, expect(&id, v, 0, 1, want));

	// Half a frame of voice: the other half silence, and the end bit
	id.can = 15;
	nout = 0;
	m17_call_tx_begin(&t, &id);
	drain(&t, 72, 0xFFFF);
	drain(&t, 72, 0xFFFF);
	voice_of(v[0], f);
	m17_call_tx_voice(&t, f);
	m17_call_tx_end(&t, silence);
	drain(&t, 72, 0xFFFF);
	compare("half a frame", want, expect(&id, v, 1, 1, want));
	CHECK(m17_call_tx_done(&t), "done");

	// A whole frame with part of it sent: it goes without the end bit; the next, all silence, carries it
	id.can = 0;
	nout = 0;
	m17_call_tx_begin(&t, &id);
	drain(&t, 72, 0xFFFF);
	drain(&t, 72, 0xFFFF);
	for (uint16_t k = 0; k < 2; k++) {
		voice_of(v[k], f);
		m17_call_tx_voice(&t, f);
	}
	drain(&t, 40, 40);
	m17_call_tx_end(&t, silence);
	for (int i = 0; i < 10 && !m17_call_tx_done(&t); i++) {
		drain(&t, 72, 0xFFFF);
		m17_call_tx_voice(&t, silence);
	}
	compare("one half sent", want, expect(&id, v, 2, 2, want));
	m17_call_tx_end(&t, silence);
	CHECK(m17_call_tx_done(&t), "a second let-go changes nothing");
}

// LICH counter and FN over a long stream, and FN's wrap
static void test_long(void)
{
	m17_call_tx_t t;
	m17_tx_id_t id = id_echo(3);
	uint8_t f[M17_VOICE_FRAME_BYTES], lsf[M17_LSF_BYTES];
	m17_fec_work_t w;
	bool lich_ok = true, fn_ok = true, voice_ok = true;

	m17_lsf_voice(&id, lsf);
	m17_call_tx_begin(&t, &id);
	nout = 0;
	drain(&t, 192, 0xFFFF);
	drain(&t, 192, 0xFFFF);
	t.fn = 0x7FFD;		// near the wrap
	for (uint16_t s = 0; s < 20; s++) {
		for (int h = 0; h < 2; h++) {
			voice_of((uint16_t)(2 * s + (uint16_t)h), f);
			m17_call_tx_voice(&t, f);
		}
		nout = 2;
		drain(&t, 192, 0xFFFF);
		// Decoded as a receiver would: the LICH chunk, the FN, the payload
		uint8_t lich[M17_LICH_BYTES], payload[M17_STREAM_BYTES];
		uint16_t fn = 0;

		if (m17_lich_get(out[2], NULL, lich) < 0 || m17_lich_count(lich) != s % 6 ||
		    memcmp(lich, &lsf[5 * (s % 6)], 5) != 0)
			lich_ok = false;
		if (m17_stream_get(out[2], NULL, &w, &fn, payload) < 0 || fn != ((0x7FFDu + s) & 0x7FFFu))
			fn_ok = false;
		for (int h = 0; h < 2; h++) {
			voice_of((uint16_t)(2 * s + (uint16_t)h), f);
			if (memcmp(&payload[h * M17_VOICE_FRAME_BYTES], f, sizeof f) != 0)
				voice_ok = false;
		}
	}
	CHECK(lich_ok, "the LICH counter runs 0-5 over the LSF's bytes");
	CHECK(fn_ok, "FN counts and wraps from 7FFF to 0, end bit off");
	CHECK(voice_ok, "the voice frames in order");
}

// ── Two engines: radio 0 transmits into radio 1's receiver ──
#define CHUNK	144
#define DEPTH	4
typedef struct {
	air_event_cb_t cb;
	void *ctx;
	bool open, on, started;
	air_tx_chunk_t q[DEPTH];
	uint8_t qn;
	uint32_t underruns, now_us;
	bool tx_ok;
} prov_t;
static prov_t prov[2];

static void ev(prov_t *p, uint8_t kind, const air_chunk_t *c)
{
	air_event_t e = { .kind = kind, .t_us = p->now_us, .chunk = c };

	if (p->cb)
		p->cb(&e, p->ctx);
}

// What radio 1 heard while radio 0 was on, a symbol (dibit) a byte
#define CAP_MAX	(400 * M17_FRAME_SYMS)
static uint8_t cap[CAP_MAX];
static uint32_t ncap;

static void hear(prov_t *p, const uint8_t *syms, uint16_t n)
{
	int8_t soft[CHUNK];
	air_chunk_t c = { .t_us = p->now_us, .nsyms = n, .sync_at = -1, .hard = syms, .soft = soft };

	for (uint16_t i = 0; i < n; i++)
		soft[i] = (int8_t)(air_sym_level(air_sym_get(syms, i)) * AIR_SOFT_OUTER / 3);
	if (p->open && !p->on)
		ev(p, AIR_EV_RX, &c);
}

static uint32_t rng_state = 0x1717u;
static void tick(uint8_t i)
{
	prov_t *p = &prov[i], *far = &prov[i ^ 1u];
	uint8_t idle[CHUNK / 4];

	p->now_us += 30000;
	if (!p->on) {
		if (!far->on) {
			for (unsigned k = 0; k < sizeof idle; k++) {
				rng_state = rng_state * 1103515245u + 12345u;
				idle[k] = (uint8_t)(rng_state >> 16);
			}
			hear(p, idle, CHUNK);
		}
		return;
	}
	if (!p->started) {
		p->started = true;
		ev(p, AIR_EV_TX_STARTED, NULL);
	}
	if (p->qn == 0) {
		memset(idle, 0x77, sizeof idle);
		p->underruns++;
		hear(far, idle, CHUNK);
		ev(p, AIR_EV_TX_UNDERRUN, NULL);
		return;
	}
	air_tx_chunk_t c = p->q[0];

	memmove(p->q, p->q + 1, (size_t)--p->qn * sizeof c);
	for (uint16_t k = 0; k < c.nsyms && ncap < CAP_MAX; k++)
		cap[ncap++] = air_sym_get(c.syms, k);
	hear(far, c.syms, c.nsyms);
	if (c.flags & AIR_TX_LAST) {
		p->on = false;
		ev(p, AIR_EV_TX_DONE, NULL);
	} else {
		ev(p, AIR_EV_TX_SPACE, NULL);
	}
}

static uint32_t p_fit(uint8_t i, const air_profile_t *pr)
{
	return pr->sym_rate == 4800 ? AIR_FIT_RX | AIR_FIT_SOFT | (prov[i].tx_ok ? AIR_FIT_TX : 0u) : 0u;
}
static bool p_open(uint8_t i, air_event_cb_t cb, void *ctx)
{
	bool tx_ok = prov[i].tx_ok;

	memset(&prov[i], 0, sizeof prov[i]);
	prov[i].tx_ok = tx_ok;
	prov[i].cb = cb;
	prov[i].ctx = ctx;
	prov[i].open = true;
	return true;
}
static bool p_begin(uint8_t i) { if (!prov[i].qn) return false; prov[i].on = true; prov[i].started = false; return true; }
static bool p_queue(uint8_t i, const air_tx_chunk_t *c)
{
	if (prov[i].qn == DEPTH)
		return false;
	prov[i].q[prov[i].qn++] = *c;
	return true;
}
static void p_end(uint8_t i) { if (prov[i].qn) prov[i].q[prov[i].qn - 1].flags |= AIR_TX_LAST; }
static void p_abort(uint8_t i) { prov[i].qn = 0; prov[i].on = false; ev(&prov[i], AIR_EV_TX_DONE, NULL); }

#define PROVIDER(i) \
	static uint32_t fit##i(const air_profile_t *pr) { return p_fit(i, pr); } \
	static bool open##i(const air_profile_t *pr, air_event_cb_t cb, void *ctx) { (void)pr; return p_open(i, cb, ctx); } \
	static void close##i(void) { prov[i].open = prov[i].on = false; prov[i].cb = NULL; } \
	static void restart##i(void) { } \
	static bool begin##i(void) { return p_begin(i); } \
	static bool queue##i(const air_tx_chunk_t *c) { return p_queue(i, c); } \
	static uint8_t space##i(void) { return (uint8_t)(DEPTH - prov[i].qn); } \
	static void end##i(void) { p_end(i); } \
	static void abort##i(void) { p_abort(i); } \
	static uint32_t now##i(void) { return prov[i].now_us; } \
	static hal_air_t air##i = { fit##i, open##i, close##i, restart##i, begin##i, queue##i, space##i, end##i, \
				    abort##i, now##i, NULL, NULL, NULL, NULL, 144, DEPTH, 60, 100 };
PROVIDER(0)
PROVIDER(1)

#define VMAX	512
typedef struct {
	m17_engine_t e;
	uint16_t starts, ends;
	m17_call_t call;
	uint8_t heard[VMAX][M17_VOICE_FRAME_BYTES];
	uint16_t nheard;
	uint16_t made, taken;		// the encoder's frames: made so far, taken by the engine
} radio_t;
static radio_t r[2];

static void h_start(const m17_call_t *c, void *ctx) { radio_t *x = ctx; x->starts++; x->call = *c; }
static void h_update(const m17_call_t *c, void *ctx) { radio_t *x = ctx; x->call = *c; }
static void h_end(void *ctx) { ((radio_t *)ctx)->ends++; }
static void h_voice(const uint8_t p[M17_STREAM_BYTES], bool first, void *ctx)
{
	radio_t *x = ctx;

	(void)first;
	for (int h = 0; h < 2 && x->nheard < VMAX; h++)
		memcpy(x->heard[x->nheard++], &p[h * M17_VOICE_FRAME_BYTES], M17_VOICE_FRAME_BYTES);
}
static bool h_tx(uint8_t *v, void *ctx)
{
	radio_t *x = ctx;

	if (x->taken == x->made)
		return false;
	voice_of((uint16_t)(1u + x->taken++), v);
	return true;
}
static const m17_engine_hooks_t hooks = { h_start, h_update, h_voice, h_end, h_tx };

static void start(uint8_t i, const hal_air_t *air, const m17_engine_cfg_t *cfg)
{
	memset(&r[i], 0, sizeof r[i]);
	CHECK(m17_engine_begin(&r[i].e, air, cfg, &hooks, &r[i]), "radio %u begins", i);
}

// Radio 0 keys for n_key chunk periods; its encoder makes 3 frames each 2 periods (20 ms frames, 30 ms periods) except
// during stall_from..stall_to. Returns the periods to the end
static uint16_t over(uint16_t n_key, uint16_t stall_from, uint16_t stall_to)
{
	uint16_t n;

	CHECK(m17_engine_tx_prepare(&r[0].e), "primed");
	CHECK(m17_engine_tx_state(&r[0].e) == AIR_TX_PRIMING && !prov[0].on, "primed, not sending");
	CHECK(m17_engine_tx_go(&r[0].e), "go");
	for (n = 0; n < 1000; n++) {
		if (n == n_key)
			m17_engine_tx_stop(&r[0].e);
		if (n < n_key && !(n >= stall_from && n < stall_to))
			r[0].made = (uint16_t)(r[0].made + 1u + (n & 1u));
		tick(0);
		tick(1);
		if (m17_engine_tx_state(&r[0].e) == AIR_TX_DONE) {
			m17_engine_tx_clear(&r[0].e);
			break;
		}
	}
	for (int k = 0; k < 20; k++) {
		tick(0);
		tick(1);
	}
	return n;
}

// The transmission ends with a whole EoT frame: 0x555D (+3 +3 +3 +3 +3 +3 -3 +3) 24 times, the last symbols sent
static bool ends_with_eot(void)
{
	static const uint8_t word[8] = { 1, 1, 1, 1, 1, 1, 3, 1 };	// dibits: 01 +3, 11 -3

	if (ncap < M17_FRAME_SYMS)
		return false;
	for (uint32_t i = 0; i < M17_FRAME_SYMS; i++)
		if (cap[ncap - M17_FRAME_SYMS + i] != word[i % 8])
			return false;
	return true;
}

// The frames heard: silence aside, voice 1, 2, 3, ... in order with none missing
static bool in_order(const radio_t *x, uint16_t *n_voice, uint16_t *n_silence, uint16_t *gaps)
{
	uint8_t f[M17_VOICE_FRAME_BYTES];
	uint16_t next = 1;
	bool ok = true;

	*n_voice = *n_silence = *gaps = 0;
	for (uint16_t i = 0; i < x->nheard; i++) {
		if (memcmp(x->heard[i], silence, sizeof silence) == 0) {
			(*n_silence)++;
			continue;
		}
		uint16_t k = (uint16_t)(x->heard[i][0] << 8 | x->heard[i][1]);
		voice_of(k, f);
		if (memcmp(f, x->heard[i], sizeof f) != 0 || k < next) {
			ok = false;
			continue;
		}
		if (k != next)
			(*gaps)++;
		next = (uint16_t)(k + 1u);
		(*n_voice)++;
	}
	return ok;
}

static void test_loopback(void)
{
	m17_engine_cfg_t c0 = { .can = 7, .silence = silence }, c1 = { .can = 7 };
	char s[16];
	uint16_t nv, ns, gaps;

	CHECK(m17_addr_encode("KF8S", 4, &c0.tx.src), "KF8S");
	CHECK(m17_addr_encode("WC8MI-7", 7, &c0.tx.dst), "WC8MI-7");
	c0.tx.can = 7;
	prov[0].tx_ok = true;
	start(0, &air0, &c0);
	start(1, &air1, &c1);
	CHECK(m17_engine_fit(&air0) & AIR_FIT_TX, "radio 0 transmits");
	ncap = 0;
	uint16_t periods = over(100, 0xFFFF, 0xFFFF);	// 3 s
	CHECK(periods >= 100 && periods < 110, "ended %u periods after the key went down", periods);
	CHECK(prov[0].underruns == 0, "never short of symbols on air: %u", prov[0].underruns);
	CHECK(r[1].starts == 1 && r[1].ends == 1, "one call heard: %u starts, %u ends", r[1].starts, r[1].ends);
	m17_addr_decode(r[1].call.src, s);
	CHECK(strcmp(s, "KF8S") == 0, "src %s", s);
	m17_addr_decode(r[1].call.dst, s);
	CHECK(strcmp(s, "WC8MI-7") == 0, "dst %s", s);
	CHECK(r[1].call.can == 7 && !r[1].call.late, "CAN %u, from the LSF", r[1].call.can);
	CHECK(r[1].call.type == (M17_TYPE_STREAM | M17_TYPE_DATA_VOICE | 7u << M17_TYPE_CAN_SHIFT), "TYPE %04X",
	      r[1].call.type);
	CHECK(in_order(&r[1], &nv, &ns, &gaps) && gaps == 0, "every voice frame in order: %u voice, %u silence, %u gaps", nv,
	      ns, gaps);
	CHECK(nv == r[0].taken && r[0].taken + 4u >= r[0].made, "all taken heard: %u of %u (%u made)", nv, r[0].taken,
	      r[0].made);
	bool pre = ncap >= M17_FRAME_SYMS;
	for (uint32_t i = 0; pre && i < M17_FRAME_SYMS; i++)
		pre = cap[i] == (i & 1u ? 3u : 1u);
	CHECK(pre, "the first frame on air is the preamble, +3 -3");
	CHECK(ncap >= 2u * M17_FRAME_SYMS && cap[192] == 1 && cap[193] == 1 && cap[194] == 1 && cap[195] == 1 &&
	      cap[196] == 3 && cap[197] == 3 && cap[198] == 1 && cap[199] == 3, "then the LSF's sync, 0x55F7");
	CHECK(ends_with_eot(), "the last frame on air is EoT");
	CHECK(ncap % M17_FRAME_SYMS == 0, "whole frames on air: %u symbols", ncap);
	CHECK(r[1].e.rx.stats.fn_gaps == 0 && r[1].e.rx.stats.lsf_ok == 1, "no FN gap (%u), one LSF",
	      r[1].e.rx.stats.fn_gaps);
	m17_engine_view_t v;
	m17_engine_view(&r[0].e, &v);
	CHECK(v.tx_calls == 1 && v.tx_frames == (nv + ns + 1u) / 2u, "radio 0: one call, %u stream frames", v.tx_frames);

	// An encoder that stalls for 300 ms: silence covers it, the air never runs dry, the voice after it in order
	r[1].starts = r[1].ends = r[1].nheard = 0;
	r[0].made = r[0].taken = 0;
	over(60, 20, 30);
	m17_engine_view(&r[0].e, &v);
	CHECK(prov[0].underruns == 0, "a stall: no underrun (%u)", prov[0].underruns);
	CHECK(v.tx_filler >= 10, "silence sent for it: %u", v.tx_filler);
	CHECK(r[1].starts == 1 && in_order(&r[1], &nv, &ns, &gaps) && gaps == 0, "heard in order: %u voice, %u gaps", nv,
	      gaps);

	// PTT let go with frames still queued (the encoder ahead of the air, as at the start of a call): every one goes out,
	// in order, before the last frame and EoT
	r[1].starts = r[1].ends = r[1].nheard = 0;
	r[0].made = r[0].taken = 0;
	ncap = 0;
	CHECK(m17_engine_tx_prepare(&r[0].e) && m17_engine_tx_go(&r[0].e), "drain: go");
	for (uint16_t n = 0; n < 1000; n++) {
		if (n < 40)
			r[0].made = (uint16_t)(r[0].made + 1u + (n & 1u));
		if (n == 40) {
			r[0].made = (uint16_t)(r[0].made + 6u);	// six more waiting when the key comes up
			m17_engine_tx_stop(&r[0].e);
		}
		tick(0);
		tick(1);
		if (m17_engine_tx_state(&r[0].e) == AIR_TX_DONE) {
			m17_engine_tx_clear(&r[0].e);
			break;
		}
	}
	for (int k = 0; k < 20; k++) {
		tick(0);
		tick(1);
	}
	CHECK(in_order(&r[1], &nv, &ns, &gaps) && gaps == 0 && nv == r[0].made && r[0].taken == r[0].made,
	      "drain: all %u made heard in order (%u voice, %u gaps)", r[0].made, nv, gaps);
	CHECK(r[1].ends == 1 && ends_with_eot() && prov[0].underruns == 0, "drain: then the end bit and EoT, no underrun");

	// Another CAN on the far end: sent, not played there
	c0.tx.can = 2;
	m17_engine_set(&r[0].e, &c0);
	r[1].starts = r[1].nheard = 0;
	over(20, 0xFFFF, 0xFFFF);
	CHECK(r[1].starts == 0 && r[1].nheard == 0, "CAN 2 to a CAN 7 radio: not played");

	// Aborted: the transmitter stops at once, nothing is heard as a whole call
	c0.tx.can = 7;
	m17_engine_set(&r[0].e, &c0);
	CHECK(m17_engine_tx_prepare(&r[0].e) && m17_engine_tx_go(&r[0].e), "keyed");
	for (int k = 0; k < 10; k++) {
		r[0].made++;
		tick(0);
		tick(1);
	}
	m17_engine_tx_abort(&r[0].e);
	CHECK(m17_engine_tx_state(&r[0].e) == AIR_TX_DONE && !prov[0].on, "aborted");
	m17_engine_tx_clear(&r[0].e);
	CHECK(m17_engine_tx_state(&r[0].e) == AIR_TX_IDLE, "cleared");

	// No callsign: refused before anything is queued
	c0.tx_inhibit = true;
	m17_engine_set(&r[0].e, &c0);
	CHECK(!m17_engine_tx_prepare(&r[0].e) && m17_engine_tx_state(&r[0].e) == AIR_TX_IDLE, "no callsign: refused");
	m17_engine_end(&r[0].e);
	m17_engine_end(&r[1].e);

	// A receive-only provider: refused
	prov[0].tx_ok = false;
	c0.tx_inhibit = false;
	start(0, &air0, &c0);
	CHECK(!m17_engine_tx_prepare(&r[0].e), "receive only: refused");
	m17_engine_end(&r[0].e);
}

int main(void)
{
	printf("m17_call_tx_t: %zu bytes\n", sizeof(m17_call_tx_t));
	test_frames();
	test_long();
	test_loopback();
	printf("m17TxTest: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
