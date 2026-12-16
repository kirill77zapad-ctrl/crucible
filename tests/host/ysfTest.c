// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// YSF (core/ysf): the frame's channels against reference frames from another implementation of the
// format, the FEC under bit errors and soft values, the transmit builder through the framer into the call layer, and
// two engines on two made-up providers whose transmit queues feed each other's receivers: a call heard with its
// callsigns and voice in order, late entry, the DG-ID squelch, an encoder that stalls, the end of an over.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ysf/ysf_engine.h"
#include "ysf/ysf_codeplug.h"
#include "ysf/ysf_id.h"
#include "ysf/ysf_vw.h"
#include "dmr/ambe/ambeFec.h"
#include "air/air_syms.h"
#include "fec/crc16.h"
#include "fuzz.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng_state = 0x5EED1234;
static uint32_t rng(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

static void hex(const char *s, uint8_t *out, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		unsigned v;

		sscanf(s + 2 * i, "%2x", &v);
		out[i] = (uint8_t)v;
	}
}

// ── Reference frames ──
// A communications frame's FICH (FI 1, CS 2, FN 3, FT 6, DT 2) and one with every field away from zero
static const char *fich_ref[2] = {
	"102D40AD99FEB2F3933D842011ECD20443F16F33CB1F81CD2C",
	"31D082B423FFB6082E3A839FA3C8203A57B57D393070B0EFF7",
};
static const ysf_fich_t fich_in[2] = {
	{ .fi = 1, .cs = 2, .fn = 3, .ft = 6, .dt = 2 },
	{ .fi = 1, .cs = 2, .cm = 3, .bn = 1, .bt = 2, .fn = 7, .ft = 7, .dev = true, .mr = 2, .voip = true, .dt = 3,
	  .sql = true, .dgid = 99 },
};
// A header's payload: CSD1 "ALL       SP9ABC    ", CSD2 all spaces
static const char *head_ref =
	"F7235C101FA07F3EC0DF2363C017607F1C88B7185A82969A1C149DB9A85ABA46921014BEA9A00B7FBE451C8EC675A8F77FB81110F2"
	"C613730070250C4992B83DEF0E84251E4994641373063ABBD58AD18B1373F60DFBD5890193";
// A DN payload: DCH "SP9ABC    " and five voice frames' 49 bits
static const char *dn_ref =
	"F73C376E944CCD265663B16BB0B50C6EA4778A23B606B7A2239CF9B7B3D003C0C5F66A890F8C7574875998374758097B93C1D5F72F"
	"55FFB917E0493FDC356114C53EC7D04C541FC95BD101D93B0CC5FB8A9C08E21B49592279BF";
static const char *dn_bits =
	"1011010101011010010010011010110001111001101111001010111101000100010111111111001011111011001100100010100110"
	"0001100001000011110100111001000000000001110110100110001000001001101010011100101101111011101100100011101001"
	"110000111010001010001100000011111";

static void testReference(void)
{
	static const uint8_t pn[20] = { 0x93, 0xD7, 0x51, 0x21, 0x9C, 0x2F, 0x6C, 0xD0, 0xEF, 0x0F,
					0xF8, 0x3D, 0xF1, 0x73, 0x20, 0x94, 0xED, 0x1E, 0x7C, 0xD8 };
	uint8_t frame[YSF_FRAME_BYTES], ref[90], c1[YSF_CSD_BYTES], c2[YSF_CSD_BYTES], out[YSF_CSD_BYTES];
	uint8_t bits[YSF_VCH_PER_FRAME][AMBE_PARAM_BITS];
	ysf_fec_work_t w;
	ysf_fich_t f;
	bool pn_ok = true;

	for (uint16_t i = 0; i < 160; i++)
		pn_ok &= ysf_pn(i) == ((pn[i / 8] >> (7 - i % 8)) & 1);
	CHECK(pn_ok, "the whitening sequence");
	CHECK(fec_crc_ccitt((const uint8_t *)"123456789", 9) == (uint16_t)~0x31C3, "the CRC-16 check value");

	for (uint8_t k = 0; k < 2; k++) {
		memset(frame, 0, sizeof frame);
		ysf_frame_begin(frame);
		ysf_fich_put(frame, &fich_in[k]);
		hex(fich_ref[k], ref, 25);
		CHECK(!memcmp(frame + 5, ref, 25) && ysf_sync_errs(frame) == 0, "FICH %u as the reference", k);
		CHECK(ysf_fich_get(frame, NULL, &w, &f) == 0 && !memcmp(&f, &fich_in[k], sizeof f), "FICH %u read back", k);
	}

	memset(c1, ' ', sizeof c1);
	memcpy(c1, "ALL", 3);
	memcpy(c1 + 10, "SP9ABC", 6);
	memset(c2, ' ', sizeof c2);
	ysf_csd_put(frame, c1, c2);
	hex(head_ref, ref, 90);
	CHECK(!memcmp(frame + 30, ref, 90), "header payload as the reference");
	CHECK(ysf_csd_get(frame, NULL, 0, &w, out) == 0 && !memcmp(out, c1, 20), "CSD1 read back");
	CHECK(ysf_csd_get(frame, NULL, 1, &w, out) == 0 && !memcmp(out, c2, 20), "CSD2 read back");

	for (uint8_t n = 0; n < YSF_VCH_PER_FRAME; n++)
		for (uint8_t i = 0; i < AMBE_PARAM_BITS; i++)
			bits[n][i] = (uint8_t)(dn_bits[n * AMBE_PARAM_BITS + i] - '0');
	ysf_dch_put(frame, (const uint8_t *)"SP9ABC    ");
	for (uint8_t n = 0; n < YSF_VCH_PER_FRAME; n++)
		ysf_vch_put(frame, n, bits[n]);
	hex(dn_ref, ref, 90);
	CHECK(!memcmp(frame + 30, ref, 90), "DN payload as the reference");
	CHECK(ysf_dch_get(frame, NULL, &w, out) == 0 && !memcmp(out, "SP9ABC    ", 10), "DCH read back");
	for (uint8_t n = 0; n < YSF_VCH_PER_FRAME; n++) {
		uint8_t b[AMBE_PARAM_BITS];

		CHECK(ysf_vch_get(frame, NULL, n, b) == 0 && !memcmp(b, bits[n], sizeof b), "VCH %u read back", n);
	}
}

// ── FEC: hard bit errors, then soft values with noise ──
static void flip(uint8_t *frame, uint16_t from, uint16_t to, uint8_t n)
{
	while (n--) {
		uint16_t b = (uint16_t)(from + rng() % (to - from));

		frame[b >> 3] ^= (uint8_t)(0x80 >> (b & 7));
	}
}

static void testFec(void)
{
	uint8_t frame[YSF_FRAME_BYTES], dch[YSF_DCH_BYTES], out[YSF_DCH_BYTES], bits[AMBE_PARAM_BITS], b[AMBE_PARAM_BITS];
	int8_t soft[YSF_FRAME_SYMS];
	ysf_fec_work_t w;
	ysf_fich_t f, g;
	unsigned fich_ok = 0, dch_ok = 0, vch_ok = 0, soft_fich = 0, hard_fich = 0;

	for (uint16_t it = 0; it < 300; it++) {
		f = (ysf_fich_t){ .fi = 1, .cs = 2, .fn = (uint8_t)(it % 7), .ft = 6, .dt = 2, .dgid = (uint8_t)(it % 100) };
		for (uint8_t i = 0; i < YSF_DCH_BYTES; i++)
			dch[i] = (uint8_t)rng();
		for (uint8_t i = 0; i < AMBE_PARAM_BITS; i++)
			bits[i] = (uint8_t)(rng() & 1);
		memset(frame, 0, sizeof frame);
		ysf_frame_begin(frame);
		ysf_fich_put(frame, &f);
		ysf_dch_put(frame, dch);
		for (uint8_t n = 0; n < YSF_VCH_PER_FRAME; n++)
			ysf_vch_put(frame, n, bits);
		// Six errors in the FICH's 200 bits, six in the frame's payload: the codes take them
		flip(frame, 40, 240, 6);
		flip(frame, 240, 960, 6);
		fich_ok += ysf_fich_get(frame, NULL, &w, &g) >= 0 && !memcmp(&f, &g, sizeof f);
		dch_ok += ysf_dch_get(frame, NULL, &w, out) >= 0 && !memcmp(out, dch, sizeof out);
		vch_ok += ysf_vch_get(frame, NULL, 0, b) >= 0 && !memcmp(b, bits, 27);

		// Soft values: the levels with noise of about half the spacing between them
		memset(frame, 0, sizeof frame);
		ysf_frame_begin(frame);
		ysf_fich_put(frame, &f);
		for (uint16_t s = 0; s < YSF_FRAME_SYMS; s++) {
			int v = 32 * air_sym_level(air_sym_get(frame, s)) + (int)(rng() % 49) - 24 + (int)(rng() % 49) - 24;
			uint8_t d = v >= 64 ? 1 : v >= 0 ? 0 : v > -64 ? 2 : 3;

			soft[s] = (int8_t)(v > 127 ? 127 : v < -127 ? -127 : v);
			air_sym_put(frame, s, d);
		}
		soft_fich += ysf_fich_get(frame, soft, &w, &g) >= 0 && !memcmp(&f, &g, sizeof f);
		hard_fich += ysf_fich_get(frame, NULL, &w, &g) >= 0 && !memcmp(&f, &g, sizeof f);
	}
	CHECK(fich_ok == 300 && dch_ok == 300, "hard errors: FICH %u, DCH %u of 300", fich_ok, dch_ok);
	CHECK(vch_ok >= 290, "hard errors: VCH repeated bits %u of 300", vch_ok);
	CHECK(soft_fich >= hard_fich && soft_fich >= 290, "noise: FICH soft %u, hard %u of 300", soft_fich, hard_fich);
}

// ── The transmit builder through the framer into the call layer, symbol by symbol ──
#define VMAX	200
typedef struct {
	uint8_t starts, updates, ends;
	ysf_call_t call;
	uint8_t voice[VMAX][YSF_VOICE_BYTES];
	uint16_t nvoice;
	uint8_t vw[VMAX][YSF_VW_BYTES];
	uint16_t nvw;
	uint8_t path_open, path_close, path_last;
} sink_t;

static void s_start(const ysf_call_t *c, void *ctx) { sink_t *x = ctx; x->starts++; x->call = *c; }
static void s_update(const ysf_call_t *c, void *ctx) { sink_t *x = ctx; x->updates++; x->call = *c; }
static void s_end(void *ctx) { sink_t *x = ctx; x->ends++; }
static void s_voice(const uint8_t v[YSF_VOICE_BYTES], void *ctx)
{
	sink_t *x = ctx;

	if (x->nvoice < VMAX)
		memcpy(x->voice[x->nvoice++], v, YSF_VOICE_BYTES);
}
static ysf_wx_t wx_got;
static uint8_t wx_n;
static void s_wx(const ysf_wx_t *w, void *ctx) { (void)ctx; wx_got = *w; wx_n++; }
static void s_vw(const uint8_t imbe[YSF_VW_BYTES], uint8_t errs, void *ctx)
{
	sink_t *x = ctx;

	(void)errs;
	if (x->nvw < VMAX)
		memcpy(x->vw[x->nvw++], imbe, YSF_VW_BYTES);
}
static const ysf_call_sink_t call_sink = { s_start, s_update, s_voice, s_end, s_wx, s_vw };

static void voice_frame(uint8_t v[YSF_VOICE_BYTES])
{
	uint8_t bits[AMBE_PARAM_BITS];

	for (uint8_t i = 0; i < AMBE_PARAM_BITS; i++)
		bits[i] = (uint8_t)(rng() & 1);
	ambeFecEncode(bits, v);
}

static void testCallThroughFramer(void)
{
	static ysf_call_rx_t rx;
	static ysf_call_tx_t tx;
	static sink_t s;
	static air_framer_t fr;
	static uint8_t fbuf[YSF_FRAME_BYTES], made[40][YSF_VOICE_BYTES], silence[YSF_VOICE_BYTES];
	ysf_tx_id_t id = { .callsign = "n0call", .radio_id = "K7Q2Z", .dgid = 12 };
	uint16_t nmade = 0, total = 0, first;
	uint8_t chunk[36];

	memset(&s, 0, sizeof s);
	voice_frame(silence);
	ysf_call_rx_init(&rx, &call_sink, &s);
	air_framer_init(&fr, &ysf_air_mode, &rx.rx, fbuf, NULL, YSF_FRAME_SYMS);
	ysf_call_tx_begin(&tx, &id, YSF_DT_VD2, false);
	while (!ysf_call_tx_done(&tx) && total < 20000) {
		uint16_t n = ysf_call_tx_ready(&tx, &first);
		air_chunk_t c = { .sync_at = -1 };

		if (!n) {
			if (nmade < 40) {
				voice_frame(made[nmade]);
				CHECK(ysf_call_tx_voice(&tx, made[nmade]), "voice taken");
				nmade++;
			} else {
				ysf_call_tx_end(&tx, silence);
			}
			continue;
		}
		if (n > 144)
			n = 144;
		memset(chunk, 0, sizeof chunk);
		air_syms_copy(chunk, 0, ysf_call_tx_syms(&tx), first, n);
		c.nsyms = n;
		c.hard = chunk;
		air_framer_rx(&fr, &c);
		ysf_call_tx_sent(&tx, n);
		total = (uint16_t)(total + n);
	}
	CHECK(ysf_call_tx_done(&tx), "the builder finished");
	// 100 ms of preamble, the header, eight communications frames (40 voice frames), the terminator
	CHECK(total == 11 * YSF_FRAME_SYMS, "symbols sent: %u", total);
	CHECK(s.starts == 1 && s.ends == 1 && !s.call.late, "one call, from its header: starts %u ends %u", s.starts, s.ends);
	CHECK(!strcmp(s.call.src, "N0CALL") && !strcmp(s.call.dst, "*****K7Q2Z") && !strcmp(s.call.src_id, "K7Q2Z") &&
	      s.call.dgid == 12 && s.call.dt == YSF_DT_VD2, "fields: '%s' '%s' '%s' DG-ID %u", s.call.src, s.call.dst,
	      s.call.src_id, s.call.dgid);
	CHECK(s.nvoice == 40, "voice frames heard: %u", s.nvoice);
	for (uint16_t i = 0; i < s.nvoice && i < nmade; i++)
		if (memcmp(s.voice[i], made[i], YSF_VOICE_BYTES)) {
			CHECK(0, "voice frame %u differs", i);
			break;
		}
	CHECK(rx.stats.fich_fail == 0 && rx.stats.dch_fail == 0 && rx.stats.csd_fail == 0, "no channel failed");

	// The DCH a DN transmission carries by FN
	uint8_t d[YSF_DCH_BYTES];

	ysf_dch_content(&id, 0, d);
	CHECK(!memcmp(d, "*****K7Q2Z", 10), "FN 0: destination");
	ysf_dch_content(&id, 1, d);
	CHECK(!memcmp(d, "N0CALL    ", 10), "FN 1: source");
	ysf_dch_content(&id, 5, d);
	CHECK(!memcmp(d, "     K7Q2Z", 10), "FN 5: remarks with the radio ID");
}

// ── Two engines on two providers, each other's far end. A chunk is 30 ms of symbols ──
#define CHUNK_MAX	144
#define DEPTH		4
typedef struct {
	air_event_cb_t cb;
	void *ctx;
	bool open, on, begun_ev, keyed;
	air_tx_chunk_t q[DEPTH];
	uint8_t qn;
	uint32_t underruns, now_us, keyed_violations;
	bool deaf;			// nothing reaches its receiver (late entry: switched on mid-call)
} prov_t;
static prov_t prov[2];
static uint16_t opened_dev_hz[2];	// the outer deviation each provider was last opened at

static void ev(prov_t *p, uint8_t kind, const air_chunk_t *c)
{
	air_event_t e = { .kind = kind, .t_us = p->now_us, .chunk = c };

	if (p->cb)
		p->cb(&e, p->ctx);
}

static void deliver(prov_t *to, const uint8_t *syms, uint16_t n)
{
	int8_t soft[CHUNK_MAX];
	air_chunk_t c = { .t_us = to->now_us, .nsyms = n, .sync_at = -1, .hard = syms, .soft = soft };

	for (uint16_t i = 0; i < n; i++)
		soft[i] = (int8_t)(32 * air_sym_level(air_sym_get(syms, i)));
	if (to->open && !to->on && !to->deaf)
		ev(to, AIR_EV_RX, &c);
}

static void step(uint8_t i)
{
	prov_t *p = &prov[i], *far = &prov[i ^ 1];

	p->now_us += 30000;
	if (!p->on) {
		if (!far->on) {
			uint8_t noise[CHUNK_MAX / 4];

			for (uint8_t k = 0; k < sizeof noise; k++)
				noise[k] = (uint8_t)rng();
			deliver(p, noise, CHUNK_MAX);
		}
		return;
	}
	if (!p->keyed)
		p->keyed_violations++;
	if (!p->begun_ev) {
		p->begun_ev = true;
		ev(p, AIR_EV_TX_STARTED, NULL);
	}
	if (!p->qn) {
		uint8_t idle[CHUNK_MAX / 4];

		memset(idle, 0x77, sizeof idle);
		p->underruns++;
		deliver(far, idle, CHUNK_MAX);
		ev(p, AIR_EV_TX_UNDERRUN, NULL);
		return;
	}
	air_tx_chunk_t c = p->q[0];

	memmove(p->q, p->q + 1, (size_t)(--p->qn) * sizeof c);
	deliver(far, c.syms, c.nsyms);
	if (c.flags & AIR_TX_LAST) {
		p->on = false;
		ev(p, AIR_EV_TX_DONE, NULL);
	} else {
		ev(p, AIR_EV_TX_SPACE, NULL);
	}
}

static uint32_t p_fit(const air_profile_t *pr)
{
	// Wide and Narrow (ADR 005 5); a deviation the engine never asks for is refused
	return pr->sym_rate == 4800 && (pr->dev_outer_hz == 2700 || pr->dev_outer_hz == 1350) ?
	       AIR_FIT_RX | AIR_FIT_TX | AIR_FIT_SOFT : 0;
}
static bool p_open(uint8_t i, const air_profile_t *pr, air_event_cb_t cb, void *ctx)
{
	opened_dev_hz[i] = pr->dev_outer_hz;
	memset(&prov[i], 0, sizeof prov[i]);
	prov[i].cb = cb;
	prov[i].ctx = ctx;
	prov[i].open = true;
	return true;
}
static void p_close(uint8_t i) { prov[i].open = prov[i].on = false; prov[i].cb = NULL; }
static bool p_begin(uint8_t i) { if (!prov[i].qn) return false; prov[i].on = true; prov[i].begun_ev = false; return true; }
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
	static bool open##i(const air_profile_t *pr, air_event_cb_t cb, void *ctx) { return p_open(i, pr, cb, ctx); } \
	static void close##i(void) { p_close(i); } \
	static void restart##i(void) { } \
	static bool begin##i(void) { return p_begin(i); } \
	static bool queue##i(const air_tx_chunk_t *c) { return p_queue(i, c); } \
	static uint8_t space##i(void) { return (uint8_t)(DEPTH - prov[i].qn); } \
	static void end##i(void) { p_end(i); } \
	static void abort##i(void) { p_abort(i); } \
	static uint32_t now##i(void) { return prov[i].now_us; } \
	static hal_air_t air##i = { p_fit, open##i, close##i, restart##i, begin##i, queue##i, space##i, end##i, abort##i, \
				    now##i, NULL, NULL, NULL, NULL, CHUNK_MAX, DEPTH, 60, 100 };
PROVIDER(0)
PROVIDER(1)

typedef struct {
	ysf_engine_t e;
	sink_t s;
	uint8_t enc[VMAX][AIR_VOICE_FRAME_MAX];
	uint16_t enc_made, enc_taken;
} radio_t;
static radio_t r[2];
static uint8_t silence[YSF_VOICE_BYTES];

static void h_start(const ysf_call_t *c, void *ctx) { s_start(c, &((radio_t *)ctx)->s); }
static void h_update(const ysf_call_t *c, void *ctx) { s_update(c, &((radio_t *)ctx)->s); }
static void h_end(void *ctx) { s_end(&((radio_t *)ctx)->s); }
static void h_voice(const uint8_t v[YSF_VOICE_BYTES], void *ctx) { s_voice(v, &((radio_t *)ctx)->s); }
static bool h_tx_voice(uint8_t *v, void *ctx)
{
	radio_t *x = ctx;

	if (x->enc_taken == x->enc_made)
		return false;
	memcpy(v, x->enc[x->enc_taken++], x->e.tx.dt == YSF_DT_VW ? YSF_VW_BYTES : YSF_VOICE_BYTES);
	return true;
}
static const ysf_engine_hooks_t hooks = { h_start, h_update, h_voice, h_end, h_tx_voice, NULL, NULL, NULL };
static void h_path(uint8_t path, bool open, void *ctx)
{
	sink_t *x = &((radio_t *)ctx)->s;

	if (open)
		x->path_open++;
	else
		x->path_close++;
	x->path_last = path;
}
static void h_vw(const uint8_t imbe[YSF_VW_BYTES], uint8_t errs, void *ctx) { s_vw(imbe, errs, &((radio_t *)ctx)->s); }
static const ysf_engine_hooks_t hooks_vw = { h_start, h_update, h_voice, h_end, h_tx_voice, NULL, h_path, h_vw };

static ysf_engine_cfg_t cfg_for(uint8_t i, uint8_t rx_dgid, uint8_t tx_dgid)
{
	ysf_engine_cfg_t c = { .rx_dgid = rx_dgid, .silence = silence };

	snprintf(c.tx.callsign, sizeof c.tx.callsign, i ? "N1ABC" : "N0CALL");
	snprintf(c.tx.radio_id, sizeof c.tx.radio_id, i ? "AB123" : "K7Q2Z");
	c.tx.dgid = tx_dgid;
	return c;
}

static void begin(uint8_t i, const ysf_engine_cfg_t *cfg)
{
	memset(&r[i], 0, sizeof r[i]);
	CHECK(ysf_engine_begin(&r[i].e, i ? &air1 : &air0, cfg, &hooks, &r[i]), "radio %u begins", i);
}

static void steps(uint16_t n)
{
	while (n--) {
		step(0);
		step(1);
	}
}

// Radio 0 transmits: n chunk periods with the key down (the encoder makes 3 frames per 2 periods, none in
// stall_from..stall_to), then lets go and runs until the air is quiet. Returns the periods it took
static uint16_t over(uint16_t n_key, uint16_t stall_from, uint16_t stall_to)
{
	uint16_t n = 0;

	CHECK(ysf_engine_tx_prepare(&r[0].e), "the preamble and header are queued");
	CHECK(ysf_engine_tx_state(&r[0].e) == AIR_TX_PRIMING && !prov[0].on, "primed, not sending");
	prov[0].keyed = true;
	CHECK(ysf_engine_tx_go(&r[0].e), "go");
	for (; n < 800; n++) {
		if (n == n_key)
			ysf_engine_tx_stop(&r[0].e);
		if (n < n_key && !(n >= stall_from && n < stall_to)) {
			for (uint8_t k = (uint8_t)(1 + (n & 1)); k && r[0].enc_made < VMAX; k--) {
				uint8_t *f = r[0].enc[r[0].enc_made++];

				if (r[0].e.cfg.voice == YSF_CP_VOICE_VW) {
					for (uint8_t b = 0; b < YSF_VW_BYTES; b++)
						f[b] = (uint8_t)rng();
				} else {
					voice_frame(f);
				}
			}
		}
		steps(1);
		if (ysf_engine_tx_state(&r[0].e) == AIR_TX_DONE) {
			prov[0].keyed = false;
			ysf_engine_tx_clear(&r[0].e);
			break;
		}
	}
	steps(20);
	return n;
}

// The frames heard against the frames made, in order from the first heard (silence between them is filler).
// Returns the number out of order or wrong
static uint16_t check_order(const radio_t *rx, const radio_t *tx, uint16_t *first)
{
	uint16_t bad = 0, k = 0, i = 0;

	while (i < rx->s.nvoice && !memcmp(rx->s.voice[i], silence, YSF_VOICE_BYTES))
		i++;
	while (k < tx->enc_made && i < rx->s.nvoice && memcmp(rx->s.voice[i], tx->enc[k], YSF_VOICE_BYTES))
		k++;
	*first = k;
	for (; i < rx->s.nvoice; i++) {
		if (!memcmp(rx->s.voice[i], silence, YSF_VOICE_BYTES))
			continue;
		if (k >= tx->enc_made || memcmp(rx->s.voice[i], tx->enc[k++], YSF_VOICE_BYTES))
			bad++;
	}
	return bad;
}

static void testEngines(void)
{
	ysf_engine_cfg_t c0 = cfg_for(0, 0, 0), c1 = cfg_for(1, 0, 0);
	ysf_engine_view_t v;
	uint16_t n, first;

	voice_frame(silence);
	CHECK(ysf_engine_fit(&air0, false) == (AIR_FIT_RX | AIR_FIT_TX | AIR_FIT_SOFT) &&
	      ysf_engine_fit(&air0, true) == (AIR_FIT_RX | AIR_FIT_TX | AIR_FIT_SOFT) && ysf_engine_fit(NULL, false) == 0,
	      "fit");
	CHECK(ysf_air_mode.profile.dev_outer_hz == 2700 && ysf_air_mode_narrow.profile.dev_outer_hz == 1350 &&
	      ysf_air_mode_narrow.profile.sym_rate == ysf_air_mode.profile.sym_rate &&
	      ysf_air_mode_narrow.frame_syms == ysf_air_mode.frame_syms, "Narrow is Wide at half deviation");
	// The session opens at the channel's deviation
	ysf_engine_cfg_t cn = cfg_for(0, 0, 0);
	cn.narrow = true;
	begin(0, &cn);
	CHECK(opened_dev_hz[0] == 1350, "Narrow opens at 1350 Hz");
	ysf_engine_end(&r[0].e);
	begin(0, &c0);
	CHECK(opened_dev_hz[0] == 2700, "Wide opens at 2700 Hz");
	ysf_engine_end(&r[0].e);

	// A call: callsigns, voice in order, no underrun, the over ends soon after the key comes up
	begin(0, &c0);
	begin(1, &c1);
	steps(30);
	CHECK(r[0].s.starts == 0 && r[1].s.starts == 0, "noise starts no call");
	n = over(100, 1000, 1000);
	CHECK(n > 100 && n < 115, "the over ended %u periods after 100", n);
	CHECK(prov[0].underruns == 0 && prov[0].keyed_violations == 0 && r[0].e.av.session.stats.tx_underruns == 0,
	      "no underrun: %u", prov[0].underruns);
	ysf_engine_view(&r[0].e, &v);
	CHECK(v.tx == AIR_TX_IDLE && v.tx_calls == 1 && v.tx_filler <= 10, "sender: tx %u calls %u filler %u", v.tx,
	      v.tx_calls, v.tx_filler);
	CHECK(r[1].s.starts == 1 && r[1].s.ends == 1 && !r[1].s.call.late && !strcmp(r[1].s.call.src, "N0CALL") &&
	      !strcmp(r[1].s.call.src_id, "K7Q2Z"), "receiver: starts %u ends %u src '%s'", r[1].s.starts, r[1].s.ends,
	      r[1].s.call.src);
	CHECK(check_order(&r[1], &r[0], &first) == 0 && first == 0 && r[1].s.nvoice % 5 == 0 && r[1].s.nvoice >= r[0].enc_made,
	      "voice in order: heard %u made %u first %u", r[1].s.nvoice, r[0].enc_made, first);
	ysf_engine_view(&r[1].e, &v);
	CHECK(!v.rx_active && v.rx_calls == 1 && !strcmp(v.rx.src, "N0CALL"), "receiver's view after the call");
	CHECK(r[0].s.starts == 0, "the sender did not hear itself");

	// The encoder stalls: silence covers the gap, the air never runs dry
	begin(0, &c0);
	begin(1, &c1);
	over(100, 30, 50);
	ysf_engine_view(&r[0].e, &v);
	CHECK(prov[0].underruns == 0 && v.tx_filler >= 10, "stall: underruns %u filler %u", prov[0].underruns, v.tx_filler);
	CHECK(r[1].s.starts == 1 && check_order(&r[1], &r[0], &first) == 0, "stall: voice still in order");

	// Late entry: the receiver comes on after the header; the fields come from the DCH
	begin(0, &c0);
	begin(1, &c1);
	prov[1].deaf = true;
	CHECK(ysf_engine_tx_prepare(&r[0].e), "prime");
	prov[0].keyed = true;
	CHECK(ysf_engine_tx_go(&r[0].e), "go");
	for (n = 0; n < 400; n++) {
		if (n == 20)
			prov[1].deaf = false;
		if (n == 120)
			ysf_engine_tx_stop(&r[0].e);
		if (n < 120)
			for (uint8_t k = (uint8_t)(1 + (n & 1)); k && r[0].enc_made < VMAX; k--)
				voice_frame(r[0].enc[r[0].enc_made++]);
		steps(1);
		if (ysf_engine_tx_state(&r[0].e) == AIR_TX_DONE) {
			prov[0].keyed = false;
			ysf_engine_tx_clear(&r[0].e);
			break;
		}
	}
	steps(20);
	CHECK(r[1].s.starts == 1 && r[1].s.call.late && r[1].s.ends == 1 && check_order(&r[1], &r[0], &first) == 0 &&
	      first > 0, "late entry: starts %u late %u first %u", r[1].s.starts, r[1].s.call.late, first);
	CHECK(!strcmp(r[1].s.call.src, "N0CALL") && !strcmp(r[1].s.call.src_id, "K7Q2Z"), "late entry: fields from the DCH");

	// DG-ID: another one is seen, not played; ours, and 0 at the receiver, are
	c0 = cfg_for(0, 0, 33);
	c1 = cfg_for(1, 44, 0);
	begin(0, &c0);
	begin(1, &c1);
	over(60, 1000, 1000);
	ysf_engine_view(&r[1].e, &v);
	CHECK(r[1].s.starts == 0 && r[1].s.nvoice == 0 && v.rx_calls == 1 && v.rx.dgid == 33, "DG-ID 33 to 44: seen, not played");
	c1.rx_dgid = 33;
	ysf_engine_set(&r[1].e, &c1);
	r[0].enc_made = r[0].enc_taken = 0;
	over(60, 1000, 1000);
	CHECK(r[1].s.starts == 1 && r[1].s.nvoice > 0, "DG-ID 33 to 33: played");
	// A call with DG-ID 0 or break-out (127) plays whatever the receiver's DG-ID, as on Yaesu radios
	for (unsigned k = 0; k < 2; k++) {
		uint8_t tx = k ? YSF_DGID_BREAK_OUT : 0;

		c0 = cfg_for(0, 0, tx);
		c1 = cfg_for(1, 44, 0);
		begin(0, &c0);
		begin(1, &c1);
		over(60, 1000, 1000);
		ysf_engine_view(&r[1].e, &v);
		CHECK(r[1].s.starts == 1 && r[1].s.nvoice > 0 && v.rx.dgid == tx, "DG-ID %u to 44: played", tx);
	}

	// An abort: the air goes quiet without a terminator; the receiver gives up on the lost signal
	c0 = cfg_for(0, 0, 0);
	c1 = cfg_for(1, 0, 0);
	begin(0, &c0);
	begin(1, &c1);
	CHECK(ysf_engine_tx_prepare(&r[0].e), "prime");
	prov[0].keyed = true;
	CHECK(ysf_engine_tx_go(&r[0].e), "go");
	for (n = 0; n < 40; n++) {
		for (uint8_t k = (uint8_t)(1 + (n & 1)); k && r[0].enc_made < VMAX; k--)
			voice_frame(r[0].enc[r[0].enc_made++]);
		steps(1);
	}
	ysf_engine_tx_abort(&r[0].e);
	CHECK(ysf_engine_tx_state(&r[0].e) == AIR_TX_DONE, "abort: done at once");
	prov[0].keyed = false;
	ysf_engine_tx_clear(&r[0].e);
	steps(40);
	CHECK(r[1].s.starts == 1 && r[1].s.ends == 1, "abort: the call ended on the lost signal");

	// No callsign: PTT refused
	c0.tx_inhibit = true;
	begin(0, &c0);
	CHECK(!ysf_engine_tx_prepare(&r[0].e), "inhibited: refused");
	ysf_engine_end(&r[0].e);
	ysf_engine_end(&r[1].e);
}

// ── The radio ID: the same every start, different between radios, every value as likely ──
static int cmp_rid(const void *a, const void *b)
{
	return memcmp(a, b, YSF_RID_LEN);
}

static void testRid(void)
{
	static char ids[100000][YSF_RID_LEN + 1];
	uint32_t uid[3] = { 0x12345678, 0x9ABCDEF0, 0x0F1E2D3C }, near[3];
	char a[YSF_RID_LEN + 1], b[YSF_RID_LEN + 1];
	unsigned same = 0, bad_chars = 0, diff_bits = 0;

	ysf_rid_from_uid(uid, a);
	ysf_rid_from_uid(uid, b);
	CHECK(!strcmp(a, b) && strlen(a) == YSF_RID_LEN, "the same ID gives the same RID: %s", a);
	// One bit apart, anywhere in the 96: never the same RID
	for (uint8_t bit = 0; bit < 96; bit++) {
		memcpy(near, uid, sizeof near);
		near[bit / 32] ^= 1u << (bit % 32);
		ysf_rid_from_uid(near, b);
		same += !strcmp(a, b);
		for (uint8_t i = 0; i < YSF_RID_LEN; i++)
			diff_bits += a[i] != b[i];
	}
	CHECK(same == 0 && diff_bits > 96 * 4, "one bit apart: %u alike, %u of %u characters differ", same, diff_bits, 96 * 5);
	// 100000 radios: the pairs that share a RID are about n^2 / (2 x 36^5) = 83
	for (uint32_t i = 0; i < 100000; i++) {
		uint32_t u[3] = { rng(), rng(), rng() };

		ysf_rid_from_uid(u, ids[i]);
		for (uint8_t k = 0; k < YSF_RID_LEN; k++)
			bad_chars += !((ids[i][k] >= '0' && ids[i][k] <= '9') || (ids[i][k] >= 'A' && ids[i][k] <= 'Z'));
	}
	qsort(ids, 100000, sizeof ids[0], cmp_rid);
	same = 0;
	for (uint32_t i = 1; i < 100000; i++)
		same += !memcmp(ids[i - 1], ids[i], YSF_RID_LEN);
	CHECK(bad_chars == 0 && same > 40 && same < 140, "100000 radios: %u shared RIDs (83 expected)", same);
	uint32_t zero[3] = { 0, 0, 0 }, ones[3] = { ~0u, ~0u, ~0u };
	CHECK(!ysf_uid_usable(zero) && !ysf_uid_usable(ones) && ysf_uid_usable(uid), "unusable IDs");
	ysf_rid_fallback(2602100, "N0CALL", a);
	ysf_rid_fallback(2602101, "N0CALL", b);
	CHECK(strlen(a) == YSF_RID_LEN && strcmp(a, b), "fallback: %s %s", a, b);

	// A caller heard, for the receive AGC's memory: the callsign's hash, else the RID as its number, never 0
	uint32_t cs = ysf_caller_key("K7Q2Z", "N0CALL");
	CHECK((cs & 0x80000000u) && cs == ysf_caller_key("", "N0CALL") && cs == ysf_caller_key(NULL, "N0CALL") &&
	      cs != ysf_caller_key("K7Q2Z", "N0CALM"), "caller key: the callsign decides, the RID never changes it");
	CHECK(ysf_caller_key("00000", "") == 1u && ysf_caller_key("ZZZZZ", NULL) == YSF_RID_SPACE &&
	      ysf_caller_key("K7Q2Z", "") != ysf_caller_key("K7Q2Y", ""), "caller key: RID without a callsign");
	CHECK(ysf_caller_key("", "") == 0 && ysf_caller_key(NULL, NULL) == 0 && ysf_caller_key("K7-2Z", "") == 0 &&
	      ysf_caller_key("k7q2z", "") == 0 && ysf_caller_key("K7Q2", "") == 0 && ysf_caller_key("K7Q2ZZ", "") == 0,
	      "caller key: nobody");
}

// ── Rooms (ysf.md 9): commands as a node reads them, replies as a node sends them, through the framer ──
static void put_text(uint8_t *d, const char *s, unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		d[i] = *s ? (uint8_t)*s++ : ' ';
}

static uint16_t reply_end(uint8_t *d, uint16_t n)
{
	uint8_t s = 0;

	d[n++] = 0x03;
	for (uint16_t i = 0; i < n; i++)
		s = (uint8_t)(s + d[i]);
	d[n++] = s;
	return n;
}

// A node's data transmission of d through the framer into a call layer: header, blocks of FN 0..FT, terminator
enum room_fault {
	ROOM_CLEAN, ROOM_BURST40, ROOM_OTHER_BURST40, ROOM_BURST41, ROOM_WRONG_GROUP, ROOM_CSD1, ROOM_CSD2,
	ROOM_DROP, ROOM_SECOND_FAILURE,
	ROOM_FOLLOW_GROUP, ROOM_FOLLOW_ROUTE, ROOM_FOLLOW_MODE, ROOM_FOLLOW_BLOCK, ROOM_FOLLOW_FRAME,
	ROOM_FOLLOW_TIME, ROOM_NO_TERM, ROOM_BENCH_BURST,
};

static void room_burst(uint8_t *frame, unsigned span)
{
	for (unsigned j = YSF_FICH_SYM + 23; j < YSF_FICH_SYM + 23 + span; j++)
		air_sym_put(frame, (uint16_t)j, air_sym_get(frame, (uint16_t)j) ^ 3u);
}

static void send_room_frames(air_framer_t *fr, FILE *out, const uint8_t *d, uint16_t len, int lose_fn,
			     enum room_fault fault)
{
	static uint8_t frame[YSF_FRAME_BYTES];
	static ysf_fec_work_t work;
	ysf_fich_t f = { .cs = 2, .cm = 1, .dt = YSF_DT_DATA };
	uint8_t c1[20], c2[20];
	uint16_t at = 0;
	uint8_t last_bn = 0;
	uint32_t now_us = 0;

	for (int part = 0; part < 3; part++) {
		uint8_t blk = 0;

		if (fault == ROOM_NO_TERM && part == 2)
			break;
		do {
			uint8_t ft = 1;
			if (part == 1) {
				unsigned left = len > at ? len - at : 0, first = blk == 0 ? 20u : 19u;

				while (ft < 7 && first + (ft - 1u) * 40u < left)
					ft++;
			}
			for (uint8_t fn = 0; fn <= (part == 1 ? ft : 0); fn++) {
				memset(frame, 0, sizeof frame);
				f.fi = part == 0 ? YSF_FI_HEADER : part == 1 ? YSF_FI_COMMS : YSF_FI_TERM;
				f.fn = fn;
				f.ft = part == 1 ? ft : 0;
				f.bn = part == 2 ? last_bn : blk & 3;
				if (part == 1)
					last_bn = f.bn;
				f.bt = 0;
				ysf_frame_begin(frame);
				ysf_fich_put(frame, &f);
				memset(c1, ' ', 20);
				memset(c2, ' ', 20);
				if (part == 0)
					memcpy(c1, "ALL       N0RPT     ", 20);	// the header's CSD1: to all, from the node
				if (part == 1 && fn == 1) {
					uint8_t k = 0;

					if (blk)
						c2[k++] = 0x00;
					for (; k < 20 && at < len; k++)
						c2[k] = d[at++];
				} else if (part == 1 && fn >= 2) {
					for (uint8_t k = 0; k < 20 && at < len; k++)
						c1[k] = d[at++];
					for (uint8_t k = 0; k < 20 && at < len; k++)
						c2[k] = d[at++];
				}
				ysf_csd_put(frame, c1, c2);
				bool first_fault = fault != ROOM_CLEAN && fault != ROOM_OTHER_BURST40 && blk == 2 && fn == 5;
				bool second_fault = (fault == ROOM_OTHER_BURST40 || fault == ROOM_SECOND_FAILURE) &&
						    blk == 3 && fn == 3;
				bool bench_fault = fault == ROOM_BENCH_BURST && blk == 0 && fn == 2;

				if (part == 1 && (first_fault || second_fault || bench_fault)) {
					if (fault == ROOM_DROP) {
						now_us += 100000;
						continue;
					}
					if (fault == ROOM_WRONG_GROUP) {
						ysf_fich_t wrong = f;

						wrong.dgid = 2;
						ysf_fich_put(frame, &wrong);
					}
					room_burst(frame, fault == ROOM_BURST41 ? 41 : 40);
					ysf_fich_t decoded;

					CHECK(ysf_fich_get(frame, NULL, &work, &decoded) < 0,
					      "impaired room frame really fails FICH (fault %d)", fault);
					if (fault == ROOM_CSD1 || fault == ROOM_CSD2) {
						uint8_t channel = fault == ROOM_CSD1 ? 0 : 1;

						for (uint8_t b = 0; b < 5; b++)
							memset(frame + (YSF_BLOCK_SYM(b) + channel * 36) / 4, 0, 9);
						CHECK(ysf_csd_get(frame, NULL, channel, &work, c1) < 0 &&
						      ysf_csd_get(frame, NULL, channel ^ 1u, &work, c2) >= 0,
						      "the impaired room frame fails only payload channel %u", channel + 1u);
					}
				}
				if (part == 1 && blk == 2 && fn == 6 && fault >= ROOM_FOLLOW_GROUP && fault <= ROOM_FOLLOW_TIME) {
					ysf_fich_t wrong = f;

					switch (fault) {
					case ROOM_FOLLOW_GROUP: wrong.dgid = 2; break;
					case ROOM_FOLLOW_ROUTE: wrong.mr = 1; break;
					case ROOM_FOLLOW_MODE: wrong.dt = YSF_DT_VD2; break;
					case ROOM_FOLLOW_BLOCK: wrong.bn = 3; break;
					case ROOM_FOLLOW_FRAME: wrong.fn = 7; break;
					case ROOM_FOLLOW_TIME: now_us += 10000; break;
					default: break;
					}
					ysf_fich_put(frame, &wrong);
				}
				if ((lose_fn == -2 || lose_fn == -3) && part == 0)
					continue;	// no transmission header
				if (lose_fn == -3 && part == 1 && blk == 0 && fn == 0)
					continue;	// the first communications frame was lost too
				if (part == 1 && fn == lose_fn && blk == 0)
					memset(frame + 5, 0, 25);	// its FICH lost
				if (lose_fn == -4 && part == 1 && blk == 0 && fn == 3) {
					for (uint8_t b = 0; b < 5; b++)
						memset(frame + (YSF_BLOCK_SYM(b) + 36) / 4, 0, 9);
					CHECK(ysf_csd_get(frame, NULL, 0, &work, c1) >= 0 &&
					      ysf_csd_get(frame, NULL, 1, &work, c2) < 0, "only the second payload CRC fails");
				}
				if ((lose_fn == -5 || lose_fn == -6) && part == 1 && blk == 0 && fn == -lose_fn - 5) {
					for (uint8_t b = 0; b < 5; b++)
						memset(frame + YSF_BLOCK_SYM(b) / 4, 0, 9);
					CHECK(ysf_csd_get(frame, NULL, 0, &work, c1) < 0 &&
					      ysf_csd_get(frame, NULL, 1, &work, c2) >= 0, "only the first payload CRC fails");
				}
				if (out) {
					if (fwrite(frame, sizeof frame, 1, out) != 1) {
						perror("write WIRES-X fixture");
						exit(1);
					}
					continue;
				}
				for (uint16_t s0 = 0; s0 < YSF_FRAME_SYMS; s0 += 120) {
					air_chunk_t c = { .sync_at = -1, .nsyms = 120, .t_us = now_us };
					uint8_t chunk[30];

					air_syms_copy(chunk, 0, frame, s0, 120);
					c.hard = chunk;
					air_framer_rx(fr, &c);
					now_us += 25000;
				}
			}
			blk++;
		} while (part == 1 && at < len);
	}
}

static void send_data(air_framer_t *fr, FILE *out, const uint8_t *d, uint16_t len, int lose_fn)
{
	send_room_frames(fr, out, d, len, lose_fn, ROOM_CLEAN);
}

static void room_control_recovery(air_framer_t *fr, ysf_call_rx_t *rx, uint8_t *d, uint16_t len)
{
	ysf_wx_t expected = wx_got;

	for (int header = -1; header >= -2; header--) {
		for (unsigned fault = ROOM_BURST40; fault <= ROOM_NO_TERM; fault++) {
			wx_n = 0;
			uint32_t recovered = rx->stats.wx_recovered, failed = rx->stats.fich_fail;

			send_room_frames(fr, NULL, d, len, header, (enum room_fault)fault);
			if (fault == ROOM_BURST40 || fault == ROOM_OTHER_BURST40) {
				CHECK(wx_n == 1 && wx_got.rooms == expected.rooms &&
				      wx_got.rooms_total == expected.rooms_total &&
				      memcmp(wx_got.room, expected.room, sizeof expected.room) == 0,
				      "recover all 20 room records from a 40-symbol burst (fault %u, header %d)", fault, header);
				CHECK(rx->stats.wx_recovered == recovered + 1 && rx->stats.fich_fail == failed + 1,
				      "one FICH failure and one completed recovery (header %d)", header);
			} else {
				CHECK(wx_n == 0 && rx->stats.wx_recovered == recovered,
				      "room recovery rejects fault %u (header %d)", fault, header);
			}
			const air_chunk_t loss = { .flags = AIR_CHUNK_NO_SIGNAL };

			air_framer_rx(fr, &loss);
		}
	}
	d[len - 1] ^= 1;
	wx_n = 0;
	send_room_frames(fr, NULL, d, len, -1, ROOM_BURST40);
	CHECK(wx_n == 0, "an otherwise recoverable room frame cannot bypass the message checksum");
	d[len - 1] ^= 1;

	d[5] = '0';
	d[22] = '1';
	for (unsigned j = 0; j < 20; j++)
		d[29 + j * 50] = '1';
	reply_end(d, len - 2);
	wx_n = 0;
	send_data(fr, NULL, d, len, -1);
	CHECK(wx_n == 1 && wx_got.search && wx_got.rooms == 20, "the clean search fixture decodes");
	wx_n = 0;
	send_room_frames(fr, NULL, d, len, -1, ROOM_BURST40);
	CHECK(wx_n == 0, "the same burst in a search reply cannot be repaired");
	d[5] = '2';
	d[22] = '0';
	for (unsigned j = 0; j < 20; j++)
		d[29 + j * 50] = '5';
	reply_end(d, len - 2);
	wx_n = 0;
	send_data(fr, NULL, d, len, -1);
	CHECK(wx_n == 1 && !wx_got.search && memcmp(wx_got.room, expected.room, sizeof expected.room) == 0,
	      "a clean room page still works after rejected recovery");
}

static void fuzz_room_replies(air_framer_t *fr, const uint8_t *seed, uint16_t len)
{
	fuzz_t fuzz;
	uint8_t bytes[1100];
	long iterations = fuzz_iters(500);
	bool bounded = true;

	fuzz_init(&fuzz, 0x525F25u + len);
	for (long i = 0; i < iterations; i++) {
		memcpy(bytes, seed, len);
		int n = fuzz_mutate(&fuzz, bytes, len, sizeof bytes - 2);
		if (i % 2 == 0)
			n = reply_end(bytes, (uint16_t)n);
		uint8_t *payload = fuzz_exact(bytes, n);
		if (!payload) {
			CHECK(false, "allocate WIRES-X fuzz payload");
			return;
		}
		wx_n = 0;
		send_data(fr, NULL, payload, (uint16_t)n, -1);
		free(payload);
		bounded &= wx_n <= 1 && wx_got.rooms <= YSF_WX_ROOMS;
	}
	CHECK(bounded, "WIRES-X fuzz replies remain bounded (%ld trials)", iterations);
}

static uint16_t room_list_reply(uint8_t *d, unsigned rooms, unsigned total)
{
	memcpy(d, "\x00\x5D\x46\x5F\x25" "2154321N0RPT     ", 22);
	char counts[7];

	snprintf(counts, sizeof counts, "%03u%03u", rooms, total);
	memcpy(d + 22, counts, 6);
	d[28] = '\r';
	for (unsigned j = 0; j < rooms; j++) {
		uint8_t *e = d + 29 + j * 50;
		char id[6], name[17];

		memset(e, ' ', 50);
		snprintf(id, sizeof id, "%05u", 10000 + j);
		snprintf(name, sizeof name, "ROOM-%u", j);
		e[0] = '5';
		put_text(e + 1, id, 5);
		put_text(e + 6, name, 16);
		e[22] = '0';
		e[23] = (uint8_t)('0' + j / 10);
		e[24] = (uint8_t)('0' + j % 10);
		e[49] = '\r';
	}
	return reply_end(d, (uint16_t)(29 + rooms * 50));
}

// Packed, synthetic WIRES-X replies for the opt-in receiver tests on the SDR bench.
static int write_wx_reply(const char *path, bool rooms)
{
	uint8_t d[181];	// up to three rooms, fitting the bench API's inline request
	FILE *out = fopen(path, "wb");

	if (!out) {
		perror(path);
		return 1;
	}
	uint8_t preamble[YSF_FRAME_BYTES];
	memset(preamble, 0x77, sizeof preamble);
	if (fwrite(preamble, sizeof preamble, 1, out) != 1) {
		perror(path);
		fclose(out);
		return 1;
	}
	if (rooms) {
		send_room_frames(NULL, out, d, room_list_reply(d, 3, 3), -1, ROOM_BENCH_BURST);
	} else {
		memset(d, ' ', sizeof d);
		memcpy(d, "\x00\x5D\x52\x5F\x25", 5);
		put_text(d + 23, "54321", 5);
		put_text(d + 28, "N0RPT", 10);
		put_text(d + 38, "TEST-NODE", 14);
		put_text(d + 52, "05", 2);
		put_text(d + 54, "27299", 5);
		put_text(d + 59, "TEST-ROOM", 16);
		send_data(NULL, out, d, reply_end(d, 75), -1);
	}
	return fclose(out) != 0 || failures != 0;
}

static void testRooms(void)
{
	static ysf_call_rx_t rx;
	static sink_t s;
	static air_framer_t fr;
	static uint8_t fbuf[YSF_FRAME_BYTES], d[1100];
	uint8_t cmd[YSF_WX_CMD_MAX];
	uint8_t n;
	uint16_t len;

	// Commands, byte for byte
	n = ysf_wx_command(YSF_WX_DX, 0, NULL, cmd);
	CHECK(n == 7 && !memcmp(cmd, "\x00\x5D\x71\x5F\x26\x03", 6) && cmd[6] == (uint8_t)(0x5D + 0x71 + 0x5F + 0x26 + 0x03), "DX");
	n = ysf_wx_command(YSF_WX_CONNECT, 12345, NULL, cmd);
	CHECK(n == 13 && !memcmp(cmd + 1, "\x5D\x23\x5F\x26" "12345 \x03", 11), "CONNECT 12345");
	n = ysf_wx_command(YSF_WX_ALL, 21, NULL, cmd);
	CHECK(n == 12 && !memcmp(cmd + 4, "\x26" "01021\x03", 7), "ALL from 21");
	n = ysf_wx_command(YSF_WX_SEARCH, 0, "test", cmd);
	CHECK(n == 28 && !memcmp(cmd + 5, "11001TEST            \x03", 22), "SEARCH");
	CHECK(ysf_wx_command(9, 0, NULL, cmd) == 0, "no such command");

	memset(&s, 0, sizeof s);
	ysf_call_rx_init(&rx, &call_sink, &s);
	air_framer_init(&fr, &ysf_air_mode, &rx.rx, fbuf, NULL, YSF_FRAME_SYMS);

	// The node's status: connected to a room
	memset(d, ' ', sizeof d);
	d[0] = 0x00;
	memcpy(d + 1, "\x5D\x51\x5F\x26", 4);
	put_text(d + 5, "54321", 5);
	put_text(d + 10, "N0RPT", 10);
	put_text(d + 20, "NODE-RPT", 14);
	put_text(d + 34, "15", 2);
	put_text(d + 36, "27299", 5);
	put_text(d + 41, "TEST-ROOM", 16);
	len = reply_end(d, 57);
	wx_n = 0;
	send_data(&fr, NULL, d, len, -1);
	CHECK(wx_n == 1 && wx_got.kind == YSF_WX_DX && wx_got.connected && !strcmp(wx_got.node_name, "NODE-RPT") &&
	      !strcmp(wx_got.room_id, "27299") && !strcmp(wx_got.room_name, "TEST-ROOM") && !strcmp(wx_got.node_call, "N0RPT"),
	      "DX reply: n %u kind %u '%s' '%s'", wx_n, wx_got.kind, wx_got.node_name, wx_got.room_name);
	// ... and shows as a call without voice, from the node's callsign, ended by its terminator
	CHECK(s.starts == 1 && s.ends == 1 && s.call.dt == YSF_DT_DATA && !strcmp(s.call.src, "N0RPT") && s.nvoice == 0,
	      "a data transmission as a call: starts %u ends %u dt %u src '%s'", s.starts, s.ends, s.call.dt, s.call.src);

	// The status digits, in a status and in a connect reply: 13 (YSFGateway since May 2025) and 15 (before) are in a
	// room, 10 (offline, or a connect that failed), 11 (busy) and 12 (disconnected) are not
	for (unsigned i = 0; i < 10; i++) {
		static const char *const st[5] = { "13", "15", "10", "11", "12" };
		bool in = i % 5 < 2, dx = i < 5;

		d[2] = dx ? 0x51 : 0x41;
		put_text(d + 34, st[i % 5], 2);
		len = reply_end(d, 57);
		wx_n = 0;
		send_data(&fr, NULL, d, len, -1);
		CHECK(wx_n == 1 && wx_got.connected == in &&
		      wx_got.kind == (dx ? YSF_WX_DX : in ? YSF_WX_CONNECT : YSF_WX_DISCONNECT) &&
		      !strcmp(wx_got.room_id, in ? "27299" : "") && !strcmp(wx_got.room_name, in ? "TEST-ROOM" : ""),
		      "%s reply, status %s: n %u kind %u connected %d room '%s' '%s'", dx ? "DX" : "connect", st[i % 5], wx_n,
		      wx_got.kind, wx_got.connected, wx_got.room_id, wx_got.room_name);
	}

	// A commercial node's extended layout. The observed 05 gives no reliable link state.
	memmove(d + 23, d + 5, 52);
	memset(d + 5, ' ', 18);
	for (unsigned i = 0; i < 2; i++) {
		d[2] = i == 0 ? 0x52 : 0x42;
		d[4] = i == 0 ? 0x25 : 0x26;
		put_text(d + 52, "05", 2);
		len = reply_end(d, 75);
		wx_n = 0;
		send_data(&fr, NULL, d, len, -1);
		CHECK(wx_n == 1 && !wx_got.link_known && !wx_got.connected &&
		      wx_got.kind == (i == 0 ? YSF_WX_DX : YSF_WX_LINK_UNKNOWN) && !strcmp(wx_got.node_id, "54321") &&
		      !strcmp(wx_got.node_name, "NODE-RPT") && !strcmp(wx_got.room_id, "27299") &&
		      !strcmp(wx_got.room_name, "TEST-ROOM"), "a long status layout with fields");
	}
	fuzz_room_replies(&fr, d, len);
	wx_n = 0;
	len = reply_end(d, 74);
	send_data(&fr, NULL, d, len, -1);
	CHECK(wx_n == 0, "a truncated long status with a valid checksum is refused");

	wx_n = 0;
	d[4] = 0x27;
	send_data(&fr, NULL, d, reply_end(d, 75), -1);
	CHECK(wx_n == 0, "an unknown reply separator is refused");

	// A room list of 20 rooms, in four blocks.
	len = room_list_reply(d, 20, 137);
	wx_n = 0;
	send_data(&fr, NULL, d, len, -1);
	CHECK(wx_n == 1 && wx_got.kind == YSF_WX_ALL && !wx_got.search && wx_got.rooms == 20 && wx_got.rooms_total == 137,
	      "list: n %u kind %u rooms %u total %u", wx_n, wx_got.kind, wx_got.rooms, wx_got.rooms_total);
	CHECK(!strcmp(wx_got.room[0].id, "10000") && !strcmp(wx_got.room[19].name, "ROOM-19") && wx_got.room[19].users == 19,
	      "list: rooms read");
	room_control_recovery(&fr, &rx, d, len);
	// Without the header, FN 0 still identifies a complete data transmission; entry at FN 1 does not.
	wx_n = 0;
	send_data(&fr, NULL, d, len, -2);
	CHECK(wx_n == 1 && wx_got.rooms == 20, "the complete list survives header-only loss");
	wx_n = 0;
	send_data(&fr, NULL, d, len, -3);
	CHECK(wx_n == 0, "late entry without FN 0 cannot publish a page");

	d[len - 1] ^= 1;
	send_data(&fr, NULL, d, len, -1);
	CHECK(wx_n == 0, "a bad message checksum cannot publish a page");
	d[len - 1] ^= 1;
	uint16_t cut = 29 + 19 * 50;
	uint8_t saved[2] = { d[cut], d[cut + 1] };
	send_data(&fr, NULL, d, reply_end(d, cut), -1);
	CHECK(wx_n == 0, "a checksum-valid list missing a claimed row is refused");
	memcpy(d + cut, saved, sizeof saved);

	// A frame lost: the reply is dropped, not taken half
	wx_n = 0;
	send_data(&fr, NULL, d, len, 3);
	CHECK(wx_n == 0, "a lost frame drops the reply");
	send_data(&fr, NULL, d, len, -4);
	CHECK(wx_n == 0, "a valid FICH with bad payload CRC drops the reply");
	send_data(&fr, NULL, d, len, -5);
	CHECK(wx_n == 0, "bad address CRC on FN 0 drops the reply");
	send_data(&fr, NULL, d, len, -6);
	CHECK(wx_n == 0, "bad first channel CRC on FN 1 drops the reply");
	send_data(&fr, NULL, d, len, -1);
	CHECK(wx_n == 1 && wx_got.rooms == 20 && !strcmp(wx_got.room[19].name, "ROOM-19"),
	      "a clean follow-up publishes the full page");
	// A status reply after the list: the list stays in the parser for the screens (the reply only sets its own fields)
	memset(d, ' ', sizeof d);
	d[0] = 0x00;
	memcpy(d + 1, "\x5D\x51\x5F\x26", 4);
	put_text(d + 5, "54321", 5);
	put_text(d + 10, "N0RPT", 10);
	put_text(d + 20, "NODE-RPT", 14);
	put_text(d + 34, "12", 2);
	len = reply_end(d, 57);
	wx_n = 0;
	send_data(&fr, NULL, d, len, -1);
	CHECK(wx_n == 1 && wx_got.kind == YSF_WX_DX && !wx_got.connected && wx_got.room_name[0] == '\0' &&
	      !strcmp(wx_got.room[0].id, "10000") && !strcmp(wx_got.room[19].name, "ROOM-19"),
	      "status after a list: the rooms stay, no room now");

	uint32_t recovered = rx.stats.wx_recovered;

	wx_n = 0;
	send_room_frames(&fr, NULL, d, room_list_reply(d, 3, 3), -1, ROOM_BENCH_BURST);
	CHECK(wx_n == 1 && wx_got.rooms == 3 && wx_got.rooms_total == 3 && rx.stats.wx_recovered == recovered + 1,
	      "the short SDR fixture exercises interior control recovery");

	// A node's status with its name and room, then a list from another node: that name and room are not the new one's
	memset(d, ' ', sizeof d);
	d[0] = 0x00;
	memcpy(d + 1, "\x5D\x51\x5F\x26", 4);
	put_text(d + 5, "54321", 5);
	put_text(d + 10, "N0RPT", 10);
	put_text(d + 20, "NODE-RPT", 14);
	put_text(d + 34, "15", 2);
	put_text(d + 36, "27299", 5);
	put_text(d + 41, "TEST-ROOM", 16);
	len = reply_end(d, 57);
	send_data(&fr, NULL, d, len, -1);
	CHECK(wx_got.connected && !strcmp(wx_got.node_name, "NODE-RPT"), "status from N0RPT");
	memset(d, ' ', sizeof d);
	d[0] = 0x00;
	memcpy(d + 1, "\x5D\x46\x5F\x26", 4);
	put_text(d + 5, "21", 2);
	put_text(d + 7, "22222", 5);
	put_text(d + 12, "N9XYZ", 10);
	put_text(d + 22, "001", 3);
	put_text(d + 25, "001", 3);
	d[28] = '\r';
	d[29] = '5';
	put_text(d + 30, "30001", 5);
	put_text(d + 35, "OTHER-ROOM", 16);
	put_text(d + 51, "002", 3);
	d[78] = '\r';
	len = reply_end(d, 29 + 50);
	wx_n = 0;
	send_data(&fr, NULL, d, len, -1);
	CHECK(wx_n == 1 && !strcmp(wx_got.node_call, "N9XYZ") && wx_got.node_name[0] == '\0' && !wx_got.connected &&
	      wx_got.room_name[0] == '\0' && wx_got.rooms == 1 && !strcmp(wx_got.room[0].name, "OTHER-ROOM"),
	      "a list from another node: '%s' name '%s' connected %d", wx_got.node_call, wx_got.node_name, wx_got.connected);
	memcpy(d + 51, "1X2", 3);
	wx_n = 0;
	send_data(&fr, NULL, d, reply_end(d, 29 + 50), -1);
	CHECK(wx_n == 0, "a malformed user count cannot publish a row");
	memcpy(d + 51, " 2 ", 3);
	send_data(&fr, NULL, d, reply_end(d, 29 + 50), -1);
	CHECK(wx_n == 1 && wx_got.room[0].users == 2, "a space-padded user count remains readable");

	// YSFGateway fills short pages and searches with blank CR-terminated records, and reports the real total.
	for (unsigned j = 1; j < 20; j++) {
		memset(d + 29 + j * 50, ' ', 49);
		d[29 + j * 50 + 49] = '\r';
	}
	memcpy(d + 22, "020021", 6);
	wx_n = 0;
	send_data(&fr, NULL, d, reply_end(d, 29 + 20 * 50), -1);
	CHECK(wx_n == 1 && wx_got.rooms == 1 && wx_got.rooms_total == 21 && !wx_got.search,
	      "a padded final page includes only populated rows");
	d[5] = '0';
	d[29] = '1';
	memcpy(d + 22, "120001", 6);
	wx_n = 0;
	len = reply_end(d, 29 + 20 * 50);
	send_data(&fr, NULL, d, len, -1);
	CHECK(wx_n == 1 && wx_got.rooms == 1 && wx_got.rooms_total == 1 && wx_got.search,
	      "a padded search includes only populated rows");
	d[79] = 'X';
	wx_n = 0;
	send_data(&fr, NULL, d, reply_end(d, 29 + 20 * 50), -1);
	CHECK(wx_n == 0, "a padded row with invalid data drops the reply");
	d[79] = ' ';
	fuzz_room_replies(&fr, d, reply_end(d, 29 + 20 * 50));
}

// ── VW and V/D mode 1 (ysf.md 3.5) ──
// Against MMDVMHost's fields (tests/vectors/ysf-vw-vd1.txt): each "out" is what its decoder and encoder make of "in",
// so ours must make the same of it, and read "out" back with nothing to correct
static void testVwVd1Vectors(void)
{
	FILE *f = fopen("../vectors/ysf-vw-vd1.txt", "r");
	char line[256], kind[8], a[96], b[96];
	unsigned n_vw = 0, n_vd1 = 0, n_sub = 0, e;

	CHECK(f != NULL, "the VW and V/D mode 1 vectors open");
	if (!f)
		return;
	while (fgets(line, sizeof line, f)) {
		uint8_t in[YSF_VW_VCH_BYTES], out[YSF_VW_VCH_BYTES], got[YSF_VW_VCH_BYTES], imbe[YSF_VW_BYTES];

		if (line[0] == '#' || sscanf(line, "%7s %95s %95s", kind, a, b) < 3)
			continue;
		if (!strcmp(kind, "vw") && sscanf(line, "%*s %*s %*s %u", &e) == 1) {
			uint8_t errs;

			hex(a, in, sizeof in);
			hex(b, out, sizeof out);
			errs = ysf_vw_decode(in, imbe);
			ysf_vw_encode(imbe, got);
			CHECK(!memcmp(got, out, sizeof got), "vw vector %u: corrected as MMDVMHost", n_vw);
			CHECK(e > 3 || (errs & 15) == e, "vw vector %u: %u bits corrected, MMDVMHost %u", n_vw, errs & 15, e);
			CHECK(ysf_vw_decode(out, imbe) == 0, "vw vector %u: MMDVMHost's field reads clean", n_vw);
			n_vw++;
		} else if (!strcmp(kind, "vd1") && sscanf(line, "%*s %*s %*s %u", &e) == 1) {
			uint8_t bits[AMBE_PARAM_BITS];

			hex(a, in, AMBE_FRAME_BYTES);
			hex(b, out, AMBE_FRAME_BYTES);
			ambeFecDecode(in, bits, NULL);
			ambeFecEncode(bits, got);
			CHECK(!memcmp(got, out, AMBE_FRAME_BYTES), "vd1 vector %u: corrected as MMDVMHost", n_vd1);
			n_vd1++;
		} else if (!strcmp(kind, "vwsub")) {
			uint8_t frame[YSF_FRAME_BYTES], content[YSF_CSD_BYTES], air[45], back[YSF_CSD_BYTES];
			ysf_fec_work_t w;

			hex(a, content, sizeof content);
			hex(b, air, sizeof air);
			memset(frame, 0xA5, sizeof frame);
			ysf_vw_dch_put(frame, content);
			CHECK(!memcmp(frame + YSF_BLOCK_SYM(0) / 4, air, sizeof air), "vw sub-header %u: DCH as MMDVMHost", n_sub);
			CHECK(frame[YSF_BLOCK_SYM(0) / 4 + 45] == 0 && frame[YSF_BLOCK_SYM(0) / 4 + 53] == 0, "vw sub-header %u: the gap is zero", n_sub);
			CHECK(ysf_vw_dch_get(frame, NULL, &w, back) == 0 && !memcmp(back, content, sizeof back), "vw sub-header %u read back", n_sub);
			n_sub++;
		}
	}
	fclose(f);
	CHECK(n_vw == 48 && n_vd1 == 32 && n_sub == 3, "vectors read: vw %u, vd1 %u, vwsub %u", n_vw, n_vd1, n_sub);
}

// The channels in a frame: where each sits (MMDVMHost's byte offsets: block n at payload byte 18 n, a V/D mode 1 VCH 9
// bytes into it), that they leave each other alone, and the DCH under bit errors
static void testVwVd1Frames(void)
{
	uint8_t frame[YSF_FRAME_BYTES], v[YSF_VCH_PER_FRAME][AMBE_FRAME_BYTES], got[AMBE_FRAME_BYTES], back[YSF_CSD_BYTES];
	uint8_t imbe[YSF_VCH_PER_FRAME][YSF_VW_BYTES], ib[YSF_VW_BYTES], field[YSF_VW_VCH_BYTES];
	const uint8_t *payload = frame + YSF_BLOCK_SYM(0) / 4;
	static const uint8_t dch[YSF_CSD_BYTES] = { 'K', 'F', '8', 'S', ' ', ' ', ' ', ' ', ' ', ' ', 'A', 'L', 'L', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
	ysf_fec_work_t w;
	unsigned ok = 0;

	for (uint8_t n = 0; n < YSF_VCH_PER_FRAME; n++) {
		uint8_t bits[AMBE_PARAM_BITS];

		for (uint8_t i = 0; i < AMBE_PARAM_BITS; i++)
			bits[i] = (uint8_t)(rng() & 1);
		ambeFecEncode(bits, v[n]);
		for (uint8_t i = 0; i < YSF_VW_BYTES; i++)
			imbe[n][i] = (uint8_t)rng();
		imbe[n][YSF_VW_BYTES - 1] &= 0xFE;	// 88 bits: the last byte's low bit is not sent
	}

	// V/D mode 1
	memset(frame, 0, sizeof frame);
	ysf_vd1_dch_put(frame, dch);
	for (uint8_t n = 0; n < YSF_VCH_PER_FRAME; n++)
		ysf_vd1_vch_put(frame, n, v[n]);
	for (uint8_t n = 0; n < YSF_VCH_PER_FRAME; n++) {
		ysf_vd1_vch_get(frame, n, got);
		CHECK(!memcmp(got, v[n], sizeof got) && !memcmp(payload + 18 * n + 9, v[n], sizeof got), "vd1 VCH %u in place", n);
	}
	CHECK(ysf_vd1_dch_get(frame, NULL, &w, back) == 0 && !memcmp(back, dch, sizeof back), "vd1 DCH read back");
	for (unsigned t = 0; t < 200; t++) {
		uint8_t g[YSF_FRAME_BYTES];

		memcpy(g, frame, sizeof g);
		for (uint8_t k = 0; k < 4; k++) {
			uint8_t n = (uint8_t)(rng() % YSF_BLOCKS);

			flip(g, (uint16_t)(2 * YSF_BLOCK_SYM(n)), (uint16_t)(2 * YSF_BLOCK_SYM(n) + 72), 1);
		}
		ok += ysf_vd1_dch_get(g, NULL, &w, back) > 0 && !memcmp(back, dch, sizeof back);
	}
	CHECK(ok >= 195, "vd1 DCH with 4 bit errors: %u of 200", ok);

	// VW: five VCH, then a sub-header's DCH with VCH 3 and 4
	memset(frame, 0, sizeof frame);
	for (uint8_t n = 0; n < YSF_VCH_PER_FRAME; n++)
		ysf_vw_put(frame, n, imbe[n]);
	for (uint8_t n = 0; n < YSF_VCH_PER_FRAME; n++) {
		ysf_vw_encode(imbe[n], field);
		CHECK(ysf_vw_get(frame, n, ib) == 0 && !memcmp(ib, imbe[n], sizeof ib) &&
		      !memcmp(payload + 18 * n, field, sizeof field), "vw VCH %u in place", n);
	}
	memset(frame, 0xFF, sizeof frame);
	ysf_vw_dch_put(frame, dch);
	for (uint8_t n = YSF_VW_SUB_VCH; n < YSF_VCH_PER_FRAME; n++)
		ysf_vw_put(frame, n, imbe[n]);
	CHECK(ysf_vw_dch_get(frame, NULL, &w, back) == 0 && !memcmp(back, dch, sizeof back), "vw sub-header DCH beside its VCH");
	for (uint8_t n = YSF_VW_SUB_VCH; n < YSF_VCH_PER_FRAME; n++)
		CHECK(ysf_vw_get(frame, n, ib) == 0 && !memcmp(ib, imbe[n], sizeof ib), "vw sub-header VCH %u", n);

	// A VW VCH corrects up to three bits in each Golay word and one in each Hamming word; the last seven bits are bare
	ok = 0;
	for (unsigned t = 0; t < 300; t++) {
		uint8_t g[YSF_FRAME_BYTES], e;

		memcpy(g, frame, sizeof g);
		ysf_vw_encode(imbe[4], field);
		// Air bit 0 is c0's first bit; air bits 12-15 are in c0, c1, c2 and c3 (vw_interleave): two words hit
		g[YSF_BLOCK_SYM(4) / 4] ^= 0x80;
		g[YSF_BLOCK_SYM(4) / 4 + 1] ^= (uint8_t)(0x01 << (rng() % 4));
		e = ysf_vw_get(g, 4, ib);
		ok += !memcmp(ib, imbe[4], sizeof ib) && (e & 15) == 2;
	}
	CHECK(ok == 300, "vw VCH with two bit errors: %u of 300", ok);
}

// ── A Yaesu radio's V/D mode 1 or VW transmission, frame by frame (ysf.md 3.5) ──
#define XMIT_FRAMES	8
static uint8_t vd1_made[5 * XMIT_FRAMES][AMBE_FRAME_BYTES], vw_made[5 * XMIT_FRAMES][YSF_VW_BYTES];

static void xmit_make(void)
{
	for (uint8_t n = 0; n < 5 * XMIT_FRAMES; n++) {
		voice_frame(vd1_made[n]);
		for (uint8_t i = 0; i < YSF_VW_BYTES; i++)
			vw_made[n][i] = (uint8_t)rng();
		vw_made[n][YSF_VW_BYTES - 1] &= 0xFE;
	}
}

// Frame i of a transmission of data type dt: 0 the header, 1..XMIT_FRAMES communications frames, then the terminator.
// A VW call's first communications frame is its sub-header (FN 0, FT 1): CSD3 and VCH 3, 4. Returns the voice frames
// it carries; *at: the index of its first in vd1_made or vw_made
static uint8_t xmit_frame(uint8_t dt, uint8_t dgid, uint8_t i, uint8_t frame[YSF_FRAME_BYTES], uint8_t *at)
{
	static const uint8_t ids[YSF_CSD_BYTES] = { 'A', 'L', 'L', ' ', ' ', ' ', ' ', ' ', ' ', ' ', 'J', 'A', '1', 'Y', 'S', 'F', ' ', ' ', ' ', ' ' };
	ysf_fich_t f = { .cs = 2, .cm = 0, .dt = dt, .sql = dgid != 0, .dgid = dgid };
	uint8_t c = (uint8_t)(i - 1), first = 0, n = 0;

	memset(frame, 0, YSF_FRAME_BYTES);
	ysf_frame_begin(frame);
	*at = 0;
	if (i == 0 || i > XMIT_FRAMES) {
		f.fi = i == 0 ? YSF_FI_HEADER : YSF_FI_TERM;
		ysf_fich_put(frame, &f);
		ysf_csd_put(frame, ids, ids);
		return 0;
	}
	f.fi = YSF_FI_COMMS;
	if (dt == YSF_DT_VW) {
		bool sub = c == 0;

		f.fn = sub ? 0 : (uint8_t)(c % 8);
		f.ft = sub ? 1 : 7;
		first = sub ? YSF_VW_SUB_VCH : 0;
		*at = sub ? 0 : (uint8_t)(2 + 5 * (c - 1));
		if (sub)
			ysf_vw_dch_put(frame, ids);
		for (n = first; n < YSF_VCH_PER_FRAME; n++)
			ysf_vw_put(frame, n, vw_made[*at + n - first]);
	} else {
		f.fn = (uint8_t)(c % 7);
		f.ft = YSF_FT_DN;
		*at = (uint8_t)(5 * c);
		ysf_vd1_dch_put(frame, ids);
		for (n = 0; n < YSF_VCH_PER_FRAME; n++)
			ysf_vd1_vch_put(frame, n, vd1_made[*at + n]);
	}
	ysf_fich_put(frame, &f);
	return (uint8_t)(n - first);
}

static void frame_to_framer(air_framer_t *fr, const uint8_t *frame)
{
	for (uint16_t s0 = 0; s0 < YSF_FRAME_SYMS; s0 += 120) {
		air_chunk_t c = { .sync_at = -1, .nsyms = 120 };
		uint8_t chunk[30];

		air_syms_copy(chunk, 0, frame, s0, 120);
		c.hard = chunk;
		air_framer_rx(fr, &c);
	}
}

static void frame_to_provider(prov_t *p, const uint8_t *frame)
{
	for (uint16_t s0 = 0; s0 < YSF_FRAME_SYMS; s0 += 120) {
		uint8_t chunk[30];

		p->now_us += 25000;
		air_syms_copy(chunk, 0, frame, s0, 120);
		deliver(p, chunk, 120);
	}
}

// The call layer: V/D mode 1's voice to the DMR side's sink as sent, its DCH's callsigns; VW's to the IMBE sink
static void testVwVd1Calls(void)
{
	static ysf_call_rx_t rx;
	static sink_t s;
	static air_framer_t fr;
	static uint8_t fbuf[YSF_FRAME_BYTES], frame[YSF_FRAME_BYTES];
	uint8_t at;
	bool same = true;

	xmit_make();
	memset(&s, 0, sizeof s);
	ysf_call_rx_init(&rx, &call_sink, &s);
	air_framer_init(&fr, &ysf_air_mode, &rx.rx, fbuf, NULL, YSF_FRAME_SYMS);
	for (uint8_t i = 0; i <= XMIT_FRAMES + 1; i++) {
		xmit_frame(YSF_DT_VD1, 0, i, frame, &at);
		frame_to_framer(&fr, frame);
	}
	CHECK(s.starts == 1 && s.ends == 1 && s.call.dt == YSF_DT_VD1, "vd1: one call, starts %u ends %u dt %u", s.starts,
	      s.ends, s.call.dt);
	CHECK(!strcmp(s.call.src, "JA1YSF") && !strcmp(s.call.dst, "ALL"), "vd1: from '%s' to '%s'", s.call.src, s.call.dst);
	CHECK(s.nvoice == 5 * XMIT_FRAMES && s.nvw == 0, "vd1: voice %u vw %u", s.nvoice, s.nvw);
	for (uint16_t n = 0; n < s.nvoice; n++)
		same &= !memcmp(s.voice[n], vd1_made[n], AMBE_FRAME_BYTES);
	CHECK(same, "vd1: voice frames as sent");
	CHECK(rx.stats.vd1_frames == 5 * XMIT_FRAMES && rx.stats.voice_held == 0 && rx.stats.dch_fail == 0,
	      "vd1: stats frames %u held %u dch_fail %u", (unsigned)rx.stats.vd1_frames, (unsigned)rx.stats.voice_held,
	      (unsigned)rx.stats.dch_fail);

	memset(&s, 0, sizeof s);
	for (uint8_t i = 0; i <= XMIT_FRAMES + 1; i++) {
		xmit_frame(YSF_DT_VW, 0, i, frame, &at);
		frame_to_framer(&fr, frame);
	}
	CHECK(s.starts == 1 && s.ends == 1 && s.call.dt == YSF_DT_VW, "vw: one call, dt %u", s.call.dt);
	CHECK(s.nvw == 2 + 5 * (XMIT_FRAMES - 1) && s.nvoice == 0, "vw: imbe %u voice %u", s.nvw, s.nvoice);
	same = true;
	for (uint16_t n = 0; n < s.nvw; n++)
		same &= !memcmp(s.vw[n], vw_made[n], YSF_VW_BYTES);
	CHECK(same, "vw: IMBE frames as sent, the sub-header's two first");
	CHECK(rx.stats.vw_frames == s.nvw && rx.stats.vw_fec_bits == 0, "vw: stats frames %u fec %u",
	      (unsigned)rx.stats.vw_frames, (unsigned)rx.stats.vw_fec_bits);
}

// Our transmit in each data type through the framer into our receiver: the voice comes back as sent, with the FICH
// each data type's cycle gives (ysf.md 4.4)
static void tx_round(uint8_t dt, bool narrow)
{
	static ysf_call_rx_t rx;
	static ysf_call_tx_t tx;
	static sink_t s;
	static air_framer_t fr;
	static ysf_fec_work_t w;
	static uint8_t fbuf[YSF_FRAME_BYTES], made[40][YSF_VW_BYTES], quiet[YSF_VW_BYTES];
	ysf_tx_id_t id = { .callsign = "n0call", .radio_id = "K7Q2Z", .dgid = 7 };
	uint16_t nmade = 0, total = 0, first, frames = 0;
	uint8_t chunk[36], bytes = dt == YSF_DT_VW ? YSF_VW_BYTES : YSF_VOICE_BYTES;
	bool fich_ok = true, same = true;
	const char *name = dt == YSF_DT_VW ? "vw tx" : "vd1 tx";

	memset(&s, 0, sizeof s);
	memset(quiet, 0, sizeof quiet);
	if (dt != YSF_DT_VW)
		voice_frame(quiet);
	ysf_call_rx_init(&rx, &call_sink, &s);
	air_framer_init(&fr, &ysf_air_mode, &rx.rx, fbuf, NULL, YSF_FRAME_SYMS);
	ysf_call_tx_begin(&tx, &id, dt, narrow);
	while (!ysf_call_tx_done(&tx) && total < 20000) {
		uint16_t n = ysf_call_tx_ready(&tx, &first);
		air_chunk_t c = { .sync_at = -1 };

		if (!n) {
			if (nmade < 40) {
				if (dt == YSF_DT_VW) {
					for (uint8_t i = 0; i < YSF_VW_BYTES; i++)
						made[nmade][i] = (uint8_t)rng();
				} else {
					voice_frame(made[nmade]);
				}
				CHECK(ysf_call_tx_voice(&tx, made[nmade]), "%s: voice taken", name);
				nmade++;
			} else {
				ysf_call_tx_end(&tx, quiet);
			}
			continue;
		}
		// Each frame's FICH as it goes out: the header, the communications frames, the terminator
		if (first == 0 && tx.state != 0) {
			ysf_fich_t f;
			bool sub = tx.state == 2 && frames == 0;
			uint8_t ft = dt == YSF_DT_VW ? (sub ? 1 : 0) : YSF_FT_VD1;

			if (ysf_fich_get(ysf_call_tx_syms(&tx), NULL, &w, &f) < 0 || f.dt != dt || f.dev != narrow ||
			    f.dgid != 7 || f.ft != ft || (dt == YSF_DT_VW ? f.fn != 0 : (tx.state == 2 && f.fn != frames % 3))) {
				fich_ok = false;
				printf("  %s: frame %u state %u: dt %u dev %u ft %u fn %u\n", name, frames, tx.state, f.dt,
				       f.dev, f.ft, f.fn);
			}
			if (tx.state == 2)
				frames++;
		}
		if (n > 144)
			n = 144;
		memset(chunk, 0, sizeof chunk);
		air_syms_copy(chunk, 0, ysf_call_tx_syms(&tx), first, n);
		c.nsyms = n;
		c.hard = chunk;
		air_framer_rx(&fr, &c);
		ysf_call_tx_sent(&tx, n);
		total = (uint16_t)(total + n);
	}
	CHECK(ysf_call_tx_done(&tx), "%s: the builder finished", name);
	CHECK(fich_ok, "%s: FICH data type, deviation, DG-ID, FT and FN per frame", name);
	CHECK(s.starts == 1 && s.ends == 1 && s.call.dt == dt && !strcmp(s.call.src, "N0CALL"),
	      "%s: one call from '%s', dt %u", name, s.call.src, s.call.dt);
	if (dt == YSF_DT_VW) {
		// The sub-header holds 2, each later frame 5: 40 frames fill 8 frames and 2 more of quiet
		CHECK(frames == 9 && s.nvw == 42 && s.nvoice == 0, "%s: frames %u imbe %u", name, frames, s.nvw);
		for (uint16_t i = 0; i < nmade; i++)
			same &= !memcmp(s.vw[i], made[i], bytes);
		same &= !memcmp(s.vw[40], quiet, bytes) && !memcmp(s.vw[41], quiet, bytes);
	} else {
		CHECK(frames == 8 && s.nvoice == 40 && s.nvw == 0, "%s: frames %u voice %u", name, frames, s.nvoice);
		for (uint16_t i = 0; i < nmade; i++)
			same &= !memcmp(s.voice[i], made[i], bytes);
	}
	CHECK(same, "%s: voice as sent", name);
	CHECK(rx.stats.fich_fail == 0 && rx.stats.dch_fail == 0 && rx.stats.csd_fail == 0, "%s: no channel failed", name);
}

static void testTxVd1Vw(void)
{
	tx_round(YSF_DT_VD1, false);
	tx_round(YSF_DT_VW, true);

	// An end before a frame's first voice: no communications frame goes out, the terminator follows the header
	static ysf_call_tx_t tx;
	ysf_tx_id_t id = { .callsign = "n0call" };
	uint16_t first, n, total = 0;
	uint8_t quiet[YSF_VW_BYTES] = { 0 };

	ysf_call_tx_begin(&tx, &id, YSF_DT_VW, false);
	while (!ysf_call_tx_done(&tx) && total < 5000) {
		n = ysf_call_tx_ready(&tx, &first);
		if (!n) {
			ysf_call_tx_end(&tx, quiet);
			continue;
		}
		ysf_call_tx_sent(&tx, n);
		total = (uint16_t)(total + n);
	}
	CHECK(total == 3 * YSF_FRAME_SYMS, "vw tx: an end before voice sends preamble, header, terminator: %u", total);
}

// A VW channel's over between two engines: radio 0 sends VW from its IMBE encoder, radio 1 (also a VW channel, so its
// home path is IMBE) plays every frame in order; between calls both want the IMBE path, a DN channel the AMBE path
static void testEngineVwTx(void)
{
	static const uint8_t vw_quiet[YSF_VW_BYTES] = { 0 };
	ysf_engine_cfg_t c0 = cfg_for(0, 0, 0), c1 = cfg_for(1, 0, 0);
	uint16_t i = 0, k = 0, bad = 0;

	c0.voice = c1.voice = YSF_CP_VOICE_VW;
	c0.silence_vw = c1.silence_vw = vw_quiet;
	memset(prov, 0, sizeof prov);
	memset(r, 0, sizeof r);
	CHECK(ysf_engine_begin(&r[0].e, &air0, &c0, &hooks_vw, &r[0]) && ysf_engine_begin(&r[1].e, &air1, &c1, &hooks_vw,
	      &r[1]), "vw engines begin");
	CHECK(ysf_engine_tx_dt(&r[0].e) == YSF_DT_VW && ysf_engine_path_home(&r[0].e) == YSF_PATH_IMBE &&
	      ysf_engine_path_want(&r[1].e) == YSF_PATH_IMBE, "a VW channel sends VW from the IMBE path");
	over(60, 0, 0);
	CHECK(r[1].s.starts == 1 && r[1].s.ends == 1 && r[1].s.call.dt == YSF_DT_VW && !strcmp(r[1].s.call.src, "N0CALL"),
	      "vw over: one call from '%s', dt %u", r[1].s.call.src, r[1].s.call.dt);
	CHECK(r[1].s.path_open == 1 && r[1].s.path_last == YSF_PATH_IMBE && r[1].s.nvoice == 0,
	      "vw over: played on IMBE, opened %u, AMBE frames %u", r[1].s.path_open, r[1].s.nvoice);
	// In order from the first; silence frames (filler, the last frame's end) skipped
	while (i < r[1].s.nvw && !memcmp(r[1].s.vw[i], vw_quiet, YSF_VW_BYTES))
		i++;
	for (; i < r[1].s.nvw; i++) {
		if (!memcmp(r[1].s.vw[i], vw_quiet, YSF_VW_BYTES))
			continue;
		if (k >= r[0].enc_made || memcmp(r[1].s.vw[i], r[0].enc[k++], YSF_VW_BYTES))
			bad++;
	}
	CHECK(bad == 0 && k + 2 >= r[0].enc_taken && k >= 60, "vw over: %u frames in order of %u sent, %u wrong", k,
	      r[0].enc_taken, bad);
	CHECK(ysf_engine_path_want(&r[1].e) == YSF_PATH_IMBE, "after the call: the home path, IMBE");

	// The channel changes to DN: the engine wants the AMBE path at once (no call playing)
	c1.voice = YSF_CP_VOICE_DN;
	ysf_engine_set(&r[1].e, &c1);
	CHECK(ysf_engine_path_want(&r[1].e) == YSF_PATH_AMBE && ysf_engine_tx_dt(&r[1].e) == YSF_DT_VD2,
	      "a DN channel wants the AMBE path");
	// Without an IMBE silence frame VW can't transmit
	c0.silence_vw = NULL;
	ysf_engine_set(&r[0].e, &c0);
	CHECK(!ysf_engine_tx_prepare(&r[0].e), "no IMBE silence: PTT refused");
	ysf_engine_end(&r[0].e);
	ysf_engine_end(&r[1].e);
}

// The engine: a VW call asks for the IMBE path and drops its voice until the radio core switches; after the switch
// the path opens before its first frame and closes at the call's end; between calls the AMBE path is wanted again
static void testEnginePaths(void)
{
	static uint8_t frame[YSF_FRAME_BYTES];
	ysf_engine_cfg_t c1 = cfg_for(1, 0, 0);
	ysf_engine_view_t v;
	uint8_t at, tok, got_at = 0;
	bool same = true;

	xmit_make();
	memset(&r[1], 0, sizeof r[1]);
	memset(&prov[1], 0, sizeof prov[1]);
	CHECK(ysf_engine_begin(&r[1].e, &air1, &c1, &hooks_vw, &r[1]), "path engine begins");
	CHECK(ysf_engine_path_want(&r[1].e) == YSF_PATH_AMBE, "AMBE wanted at the start");
	for (uint8_t i = 0; i <= 2; i++) {
		xmit_frame(YSF_DT_VW, 0, i, frame, &at);
		frame_to_provider(&prov[1], frame);
	}
	ysf_engine_view(&r[1].e, &v);
	CHECK(r[1].s.starts == 1 && r[1].s.nvw == 0 && r[1].s.nvoice == 0 && v.path_drops > 0,
	      "vw on the AMBE path: starts %u imbe %u drops %u", r[1].s.starts, r[1].s.nvw, (unsigned)v.path_drops);
	CHECK(ysf_engine_path_want(&r[1].e) == YSF_PATH_IMBE, "the VW call wants IMBE");
	tok = ysf_engine_path_close(&r[1].e);
	CHECK(ysf_engine_path_quiet(&r[1].e, tok), "no hook ran at the close: quiet at once");
	ysf_engine_path_open(&r[1].e, YSF_PATH_IMBE);
	for (uint8_t i = 3; i <= XMIT_FRAMES + 1; i++) {
		xmit_frame(YSF_DT_VW, 0, i, frame, &at);
		if (i == 3)
			got_at = at;
		frame_to_provider(&prov[1], frame);
	}
	for (uint8_t i = 0; i < 20; i++) {
		uint8_t idle[30];

		memset(idle, 0x77, sizeof idle);
		prov[1].now_us += 25000;
		deliver(&prov[1], idle, 120);
	}
	CHECK(r[1].s.path_open == 1 && r[1].s.path_close == 1 && r[1].s.path_last == YSF_PATH_IMBE,
	      "IMBE opened %u closed %u", r[1].s.path_open, r[1].s.path_close);
	CHECK(r[1].s.nvw >= 5 * (XMIT_FRAMES - 2), "vw after the switch: %u frames", r[1].s.nvw);
	for (uint16_t n = 0; n < r[1].s.nvw && got_at + n < 5 * XMIT_FRAMES; n++)
		same &= !memcmp(r[1].s.vw[n], vw_made[got_at + n], YSF_VW_BYTES);
	CHECK(same, "vw after the switch: frames in order from the first one let through");
	CHECK(r[1].s.ends == 1 && ysf_engine_path_want(&r[1].e) == YSF_PATH_AMBE, "after the call: ends %u, AMBE wanted",
	      r[1].s.ends);

	// A V/D mode 1 call while the IMBE path is still on drops until AMBE is back
	tok = ysf_engine_path_close(&r[1].e);
	ysf_engine_path_open(&r[1].e, YSF_PATH_AMBE);
	for (uint8_t i = 0; i <= XMIT_FRAMES + 1; i++) {
		xmit_frame(YSF_DT_VD1, 0, i, frame, &at);
		frame_to_provider(&prov[1], frame);
	}
	CHECK(r[1].s.nvoice >= 5 * (XMIT_FRAMES - 1) && r[1].s.path_open == 2 && r[1].s.path_last == YSF_PATH_AMBE,
	      "vd1 on AMBE: voice %u opened %u", r[1].s.nvoice, r[1].s.path_open);

	// The gate: a close made while a hook runs (odd) is quiet only once the hook returns
	r[1].e.gate = 7;
	tok = ysf_engine_path_close(&r[1].e);
	CHECK(!ysf_engine_path_quiet(&r[1].e, tok), "a hook running at the close: not quiet");
	r[1].e.gate = 8;
	CHECK(ysf_engine_path_quiet(&r[1].e, tok), "the hook returned: quiet");
	ysf_engine_end(&r[1].e);
}

// ── The caller's position (ysf.md 4.5) ──
// A frame of a call through the framer: DN (dt VD2) or V/D mode 1 with d in its DCH
static void pos_frame(air_framer_t *fr, uint8_t dt, uint8_t fi, uint8_t fn, uint8_t ft, const uint8_t *d, bool dch_ok, bool fich_ok)
{
	uint8_t frame[YSF_FRAME_BYTES], bits[AMBE_PARAM_BITS] = { 0 };
	ysf_fich_t f = { .fi = fi, .cs = 2, .cm = 1, .fn = fn, .ft = ft, .dt = dt };

	memset(frame, 0, sizeof frame);
	ysf_frame_begin(frame);
	ysf_fich_put(frame, &f);
	if (dt == YSF_DT_VD2) {
		ysf_dch_put(frame, d);
		for (uint8_t n = 0; n < YSF_VCH_PER_FRAME; n++)
			ysf_vch_put(frame, n, bits);
	} else {
		ysf_vd1_dch_put(frame, d);
	}
	if (!dch_ok)
		for (uint16_t b = 240; b < 960; b += 2)
			frame[b >> 3] ^= (uint8_t)(0x80 >> (b & 7));
	if (!fich_ok)
		for (uint16_t b = 40; b < 240; b += 2)
			frame[b >> 3] ^= (uint8_t)(0x80 >> (b & 7));
	for (uint16_t at = 0; at < YSF_FRAME_SYMS; at += 120) {
		air_chunk_t c = { .sync_at = -1, .nsyms = 120, .hard = frame + at / 4 };

		air_framer_rx(fr, &c);
	}
}

// A call's frames: the position record rec (len bytes, padded with spaces to its last DCH) in each of cycles cycles.
// bad_fn's DCH fails (or, bad_fich, its FICH too: the frame goes by the call's order), from_fn the first frame's FN without a header (0: from the header). True: a position was heard
static ysf_call_rx_t prx;
static sink_t ps;
#define NO_FN	99
static bool pos_call(uint8_t dt, const uint8_t *rec, uint16_t len, uint8_t cycles, uint8_t bad_fn, bool bad_fich, uint8_t from_fn)
{
	static air_framer_t fr;
	static uint8_t fbuf[YSF_FRAME_BYTES];
	uint8_t step = dt == YSF_DT_VD2 ? YSF_DCH_BYTES : YSF_CSD_BYTES, first = dt == YSF_DT_VD2 ? 6 : 3;
	uint8_t ft = (uint8_t)(first + (len + step - 1) / step - 1), d[YSF_CSD_BYTES];

	memset(&ps, 0, sizeof ps);
	ysf_call_rx_init(&prx, &call_sink, &ps);
	air_framer_init(&fr, &ysf_air_mode, &prx.rx, fbuf, NULL, YSF_FRAME_SYMS);
	for (uint8_t c = 0; c < cycles; c++)
		for (uint8_t fn = c ? 0 : from_fn; fn <= ft; fn++) {
			memset(d, ' ', sizeof d);
			for (uint16_t i = 0; fn >= first && i < step && (fn - first) * step + i < len; i++)
				d[i] = rec[(fn - first) * step + i];
			if (c == 0 && fn == 0) {
				uint8_t h[YSF_FRAME_BYTES] = { 0 }, csd[YSF_CSD_BYTES];
				ysf_fich_t f = { .fi = YSF_FI_HEADER, .cs = 2, .cm = 1, .ft = ft, .dt = dt };

				memset(csd, ' ', sizeof csd);
				ysf_frame_begin(h);
				ysf_fich_put(h, &f);
				ysf_csd_put(h, csd, csd);
				air_chunk_t k = { .sync_at = -1, .nsyms = 120 };
				for (k.hard = h; k.hard < h + sizeof h; k.hard += 30)
					air_framer_rx(&fr, &k);
			}
			pos_frame(&fr, dt, YSF_FI_COMMS, fn, ft, d, fn != bad_fn || bad_fich, fn != bad_fn || !bad_fich);
		}
	return prx.call.pos;
}

static uint16_t pos_seal(uint8_t *rec, uint16_t etx)
{
	uint8_t sum = 0;

	rec[etx] = 0x03;
	for (uint16_t i = 0; i <= etx; i++)
		sum = (uint8_t)(sum + rec[i]);
	rec[etx + 1] = sum;
	return (uint16_t)(etx + 2);
}

static void testPosition(void)
{
	// A short record as a radio sent it on the air (DSDcc's sample recording ysf_f5zoo.dis): 43 27.24 N, 6 41.83 E
	static const uint8_t air[20] = { 0x33, 0x22, 0x62, 0x5F, 0x28, 0x54, 0x33, 0x52, 0x57, 0x52, 0x34, 0x7C, 0x45, 0x6F,
					 0x6C, 0x20, 0x7E, 0x20, 0x03, 0x51 };
	static const uint8_t dts[2] = { YSF_DT_VD2, YSF_DT_VD1 };
	uint8_t rec[100], d[20];
	uint16_t len;

	for (uint8_t k = 0; k < 2; k++) {
		uint8_t dt = dts[k], first = k ? 3 : 6;

		CHECK(pos_call(dt, air, 20, 1, NO_FN, false, 0) && prx.call.lat == 434540000 && prx.call.lon == 66971666,
		      "dt %u: a radio's position: %d %d", dt, (int)prx.call.lat, (int)prx.call.lon);
		CHECK(ps.call.pos && ps.call.lat == 434540000 && ps.ends == 0, "dt %u: the sink got it", dt);
		uint8_t updates = ps.updates;
		CHECK(pos_call(dt, air, 20, 3, NO_FN, false, 0) && ps.updates == updates, "dt %u: the same one again is no update", dt);
		// Its first part lost, alone and with the FICH (placed by the call's order), then heard whole the next cycle
		CHECK(!pos_call(dt, air, 20, 2, first, false, 0), "dt %u: FN %u fails each cycle: none", dt, first);
		CHECK(pos_call(dt, air, 20, 1, first, true, 0) && prx.stats.fich_fail == 1, "dt %u: FN %u by the call's order: its DCH still reads", dt, first);
		// Late entry: from the record's second part on, the first whole one is the next cycle's
		CHECK(pos_call(dt, air, 20, 1, NO_FN, false, first), "dt %u: entry at its first part", dt);
		// A wrong byte with the DCH's own check right: the record's sum fails
		memcpy(rec, air, 20);
		rec[8] ^= 1;
		CHECK(!pos_call(dt, rec, 20, 2, NO_FN, false, 0), "dt %u: a wrong sum", dt);
		// A long record: other text after the coordinates
		memset(rec, 'X', sizeof rec);
		memcpy(rec, air, 18);
		rec[1] = 0x47;
		rec[2] = 0x64;
		len = pos_seal(rec, k ? 69 : 18);
		CHECK(pos_call(dt, rec, len, 1, NO_FN, false, 0) && prx.call.lat == 434540000, "dt %u: a long record of %u", dt, len);
		// Another kind (the equipment's, or any other) is none
		rec[1] = 0x22;
		rec[2] = 0x61;
		len = pos_seal(rec, 18);
		CHECK(!pos_call(dt, rec, len, 1, NO_FN, false, 0), "dt %u: a record of another kind", dt);
		// The sum is itself 0x03, the ETX's value (YSFGateway's search from the end takes it for the ETX)
		memcpy(rec, air, 20);
		for (unsigned b = 0; b < 256; b++) {
			rec[0] = (uint8_t)b;
			pos_seal(rec, 18);
			if (rec[19] == 0x03)
				break;
		}
		CHECK(rec[19] == 0x03 && pos_call(dt, rec, 20, 1, NO_FN, false, 0) && prx.call.lat == 434540000, "dt %u: a sum of 0x03", dt);
	}
	// DN: each half lost, and entry at the second half
	CHECK(!pos_call(YSF_DT_VD2, air, 20, 2, 7, false, 0), "FN 7 lost: none");
	CHECK(!pos_call(YSF_DT_VD2, air, 20, 1, NO_FN, false, 7), "entry at FN 7: none");
	CHECK(pos_call(YSF_DT_VD2, air, 20, 2, NO_FN, false, 7), "entry at FN 7: the next cycle's");
	CHECK(pos_call(YSF_DT_VD2, air, 20, 1, 7, true, 0) && prx.stats.fich_fail == 1, "FN 7 by the call's order, in a cycle of 8");
	// V/D mode 1: a long record with a part missing in the middle
	memset(rec, 'X', sizeof rec);
	memcpy(rec, air, 18);
	rec[1] = 0x47;
	rec[2] = 0x64;
	len = pos_seal(rec, 98);
	CHECK(pos_call(YSF_DT_VD1, rec, len, 1, NO_FN, false, 0), "V/D 1: the longest record, FN 3-7");
	CHECK(!pos_call(YSF_DT_VD1, rec, len, 2, 5, false, 0), "V/D 1: FN 5 lost: none");

	// Two halves of different cycles never join: FN 6 of one, then FN 7 of the next whose FN 6 was lost
	{
		static air_framer_t fr;
		static uint8_t fbuf[YSF_FRAME_BYTES];

		memset(&ps, 0, sizeof ps);
		ysf_call_rx_init(&prx, &call_sink, &ps);
		air_framer_init(&fr, &ysf_air_mode, &prx.rx, fbuf, NULL, YSF_FRAME_SYMS);
		memset(d, ' ', sizeof d);
		pos_frame(&fr, YSF_DT_VD2, YSF_FI_COMMS, 6, 7, air, true, true);
		pos_frame(&fr, YSF_DT_VD2, YSF_FI_COMMS, 7, 7, d, false, true);
		for (uint8_t fn = 0; fn < 6; fn++)
			pos_frame(&fr, YSF_DT_VD2, YSF_FI_COMMS, fn, 7, d, true, true);
		pos_frame(&fr, YSF_DT_VD2, YSF_FI_COMMS, 6, 7, air, false, true);
		pos_frame(&fr, YSF_DT_VD2, YSF_FI_COMMS, 7, 7, air + 10, true, true);
		CHECK(!prx.call.pos && prx.stats.dch_fail == 2, "halves of two cycles: none (%u DCH failed)", (unsigned)prx.stats.dch_fail);
		// The next call starts without the last one's position
		prx.call.pos = true;
		pos_frame(&fr, YSF_DT_VD2, YSF_FI_TERM, 0, 7, d, true, true);
		pos_frame(&fr, YSF_DT_VD2, YSF_FI_COMMS, 0, 7, d, true, true);
		CHECK(prx.active && !prx.call.pos, "a new call has no position");
	}

	// The coordinates' ranges: hemispheres, the longitude's zones, what is not a position
	static const struct { uint8_t c[9]; bool ok; int32_t lat, lon; } v[] = {
		{ { 0x53, 0x33, 0x35, 0x31, 0x50, 0x50, 0x6B, 0x57, 0x1C }, true, -338500000, -1799833333 },	// 33 51.00 S 179 59.00 W
		{ { 0x50, 0x30, 0x50, 0x50, 0x50, 0x30, 0x76, 0x58, 0x1C }, true, 0, 0 },
		{ { 0x50, 0x30, 0x50, 0x50, 0x50, 0x30, 0x7F, 0x61, 0x1C }, true, 0, 91500000 },	// 9 9.00 E
		{ { 0x50, 0x30, 0x50, 0x50, 0x30, 0x30, 0x26, 0x26, 0x1C }, true, 0, 101666666 },	// 10 10.00 E
		{ { 0x50, 0x30, 0x50, 0x50, 0x30, 0x30, 0x7F, 0x26, 0x1C }, true, 0, 991666666 },	// 99
		{ { 0x50, 0x30, 0x50, 0x50, 0x50, 0x30, 0x6C, 0x58, 0x1C }, true, 0, 1000000000 },
		{ { 0x50, 0x30, 0x50, 0x50, 0x50, 0x30, 0x75, 0x58, 0x1C }, true, 0, 1090000000 },
		{ { 0x50, 0x30, 0x50, 0x50, 0x50, 0x30, 0x26, 0x58, 0x1C }, true, 0, 1100000000 },
		{ { 0x58, 0x39, 0x55, 0x59, 0x59, 0x39, 0x76, 0x58, 0x7F }, true, 899998333, 165000 },	// 89 59.99 N
		{ { 0x59, 0x30, 0x50, 0x50, 0x50, 0x30, 0x76, 0x58, 0x1C }, false, 0, 0 },	// 90 degrees
		{ { 0x50, 0x30, 0x56, 0x50, 0x50, 0x30, 0x76, 0x58, 0x1C }, false, 0, 0 },	// 60 minutes
		{ { 0x50, 0x3A, 0x50, 0x50, 0x50, 0x30, 0x76, 0x58, 0x1C }, false, 0, 0 },	// a digit past 9
		{ { 0x50, 0x30, 0x50, 0x50, 0x50, 0x3A, 0x76, 0x58, 0x1C }, true, 16666, 0 },	// but 10 for the last: 0.10
		{ { 0x50, 0x30, 0x50, 0x50, 0x50, 0x40, 0x76, 0x58, 0x1C }, false, 0, 0 },	// a nibble neither 5 nor 3
		{ { 0x50, 0x30, 0x50, 0x50, 0x50, 0x30, 0x25, 0x58, 0x1C }, false, 0, 0 },	// degrees below the code
		{ { 0x50, 0x30, 0x50, 0x50, 0x50, 0x30, 0x76, 0x62, 0x1C }, false, 0, 0 },	// minutes past it
		{ { 0x50, 0x30, 0x50, 0x50, 0x50, 0x30, 0x76, 0x58, 0x80 }, false, 0, 0 },	// hundredths past it
	};
	for (uint8_t i = 0; i < sizeof v / sizeof v[0]; i++) {
		ysf_pos_rx_t pr = { 0 };
		int32_t lat = 1, lon = 1;

		memcpy(rec, air, 20);
		memcpy(rec + 5, v[i].c, 9);
		pos_seal(rec, 18);
		bool ok = ysf_pos_rx(&pr, 3, 3, rec, 20, &lat, &lon);
		CHECK(ok == v[i].ok && (!ok || (lat == v[i].lat && lon == v[i].lon)), "coordinates %u: %u %d %d", i, ok, (int)lat, (int)lon);
	}
}

// Every symbol a transmission sends, as one number (FNV-1a). 60 voice frames, with rec our position if not NULL;
// cmd: the data transmission instead. With rx the symbols also go to our receiver
static uint32_t tx_all(uint8_t dt, const char *cmd, const uint8_t *rec, ysf_call_rx_t *rx)
{
	static ysf_call_tx_t tx;
	static air_framer_t fr;
	static uint8_t fbuf[YSF_FRAME_BYTES];
	ysf_tx_id_t id = { .callsign = "n0call", .radio_id = "K7Q2Z", .dgid = 7 };
	uint8_t chunk[YSF_FRAME_BYTES], v[YSF_VW_BYTES], made = 0;
	uint16_t first, n, total = 0;
	uint32_t h = 2166136261u;

	memset(v, 0, sizeof v);
	if (rx)
		air_framer_init(&fr, &ysf_air_mode, &rx->rx, fbuf, NULL, YSF_FRAME_SYMS);
	if (cmd)
		ysf_call_tx_begin_data(&tx, &id, (const uint8_t *)cmd, (uint8_t)strlen(cmd));
	else
		ysf_call_tx_begin(&tx, &id, dt, false);
	if (rec)
		ysf_call_tx_position(&tx, rec);
	while (!ysf_call_tx_done(&tx) && total < 30000) {
		n = ysf_call_tx_ready(&tx, &first);
		if (!n) {
			if (made++ < 60)
				ysf_call_tx_voice(&tx, v);
			else
				ysf_call_tx_end(&tx, v);
			continue;
		}
		n = n > 100 ? 100 : n;
		memset(chunk, 0, sizeof chunk);
		air_syms_copy(chunk, 0, ysf_call_tx_syms(&tx), first, n);
		for (uint16_t i = 0; i < (n + 3) / 4; i++)
			h = (h ^ chunk[i]) * 16777619u;
		if (rx) {
			air_chunk_t c = { .sync_at = -1, .nsyms = n, .hard = chunk };

			air_framer_rx(&fr, &c);
		}
		ysf_call_tx_sent(&tx, n);
		total = (uint16_t)(total + n);
	}
	CHECK(ysf_call_tx_done(&tx), "dt %u: the builder finished", dt);
	return h;
}

static void testTxPosition(void)
{
	// What the firmware before this sent (0.11.0): none of it changes without a position
	static const uint32_t before[3] = { 0xF0F1D9E9u, 0x8223A6E4u, 0xBDC4ACC4u };	// V/D mode 1, DN, VW
	static const uint8_t dts[3] = { YSF_DT_VD1, YSF_DT_VD2, YSF_DT_VW };
	static const char cmd[] = "hello room 12345 command of forty bytes!";
	// The coordinates as a radio sent them (DSDcc's sample recording, as in testPosition), from the degrees
	static const uint8_t air[9] = { 0x54, 0x33, 0x52, 0x57, 0x52, 0x34, 0x7C, 0x45, 0x6F };
	uint8_t rec[YSF_POS_REC_BYTES], was[YSF_POS_REC_BYTES];

	CHECK(ysf_pos_put(rec, 434540000, 66971667) && !memcmp(rec + 5, air, sizeof air), "our coordinates as a radio codes them");
	for (uint8_t i = 0; i < 3; i++) {
		uint32_t h = tx_all(dts[i], NULL, NULL, NULL);

		CHECK(h == before[i], "dt %u without a position: the frames as before (%08X)", dts[i], (unsigned)h);
	}
	CHECK(tx_all(0, cmd, NULL, NULL) == 0xAA849DB0u, "a room command as before");

	// With one: our receiver reads it in DN and V/D mode 1, the voice and the callsign with it
	for (uint8_t i = 0; i < 2; i++) {
		memset(&ps, 0, sizeof ps);
		ysf_call_rx_init(&prx, &call_sink, &ps);
		CHECK(tx_all(dts[i], NULL, rec, &prx) != before[i] && ps.call.pos && ps.call.lat == 434540000 && ps.call.lon == 66971666,
		      "dt %u with a position: %u %d %d", dts[i], ps.call.pos, (int)ps.call.lat, (int)ps.call.lon);
		CHECK(ps.starts == 1 && ps.ends == 1 && ps.nvoice == 60 && !strcmp(ps.call.src, "N0CALL") && !strcmp(ps.call.src_id, "K7Q2Z"),
		      "dt %u with a position: %u voice from '%s' '%s'", dts[i], ps.nvoice, ps.call.src, ps.call.src_id);
		CHECK(!prx.stats.fich_fail && !prx.stats.dch_fail && !prx.stats.csd_fail, "dt %u with a position: no channel failed", dts[i]);
	}
	// VW and a room command have no place for one
	CHECK(tx_all(YSF_DT_VW, NULL, rec, NULL) == before[2], "VW: the position isn't sent");
	CHECK(tx_all(0, cmd, rec, NULL) == 0xAA849DB0u, "a room command: the position isn't sent");

	// The codes' zones: longitude degrees, then minutes; hemispheres; what has no code
	static const struct { int32_t lat, lon; uint8_t at, want; } v[] = {
		{ 0, 0, 9, 0x50 }, { 0, 0, 11, 0x76 }, { 0, 95000000, 11, 0x7F }, { 0, 95000000, 9, 0x50 },
		{ 0, 105000000, 11, 0x26 }, { 0, 105000000, 9, 0x30 }, { 0, 995000000, 11, 0x7F }, { 0, 995000000, 9, 0x30 },
		{ 0, 1005000000, 11, 0x6C }, { 0, 1005000000, 9, 0x50 }, { 0, 1095000000, 11, 0x75 },
		{ 0, 1105000000, 11, 0x26 }, { 0, 1105000000, 9, 0x50 }, { 0, 1799999999, 11, 0x6B },
		{ 0, 1799999999, 12, 0x57 }, { 0, 1799999999, 13, 0x1C + 99 }, { 0, 0, 12, 0x58 }, { 0, 1500000, 12, 0x61 },
		{ 0, 1666667, 12, 0x26 }, { -1, -1, 8, 0x30 }, { -1, -1, 10, 0x50 }, { 1, 1, 8, 0x50 }, { 1, 1, 10, 0x30 },
	};
	for (uint8_t i = 0; i < sizeof v / sizeof v[0]; i++)
		CHECK(ysf_pos_put(rec, v[i].lat, v[i].lon) && rec[v[i].at] == v[i].want, "code %u: %02X", i, rec[v[i].at]);
	memcpy(was, rec, sizeof was);
	CHECK(!ysf_pos_put(rec, 900000000, 0) && !ysf_pos_put(rec, -900000000, 0) && !ysf_pos_put(rec, 0, 1800000000) &&
	      !ysf_pos_put(rec, 0, -1800000000) && !memcmp(rec, was, sizeof was), "no code: nothing written");
	// All around the world: read back within the hundredth of a minute it is cut to
	bool near = true;
	for (int64_t la = -899999999; la < 900000000; la += 7919993)
		for (int64_t lo = -1799999999; lo < 1800000000; lo += 47119993) {
			ysf_pos_rx_t pr = { 0 };
			int32_t a, o;

			near &= ysf_pos_put(rec, (int32_t)la, (int32_t)lo) && ysf_pos_rx(&pr, 3, 3, rec, sizeof rec, &a, &o) &&
				llabs(la - a) <= 1667 && llabs(lo - o) <= 1667;
		}
	CHECK(near, "every position reads back");
}

int main(int argc, char **argv)
{
	if (argc == 3 && strcmp(argv[1], "--write-wx-status") == 0)
		return write_wx_reply(argv[2], false);
	if (argc == 3 && strcmp(argv[1], "--write-wx-rooms") == 0)
		return write_wx_reply(argv[2], true);
	if (argc != 1)
		return 2;
	testRid();
	testReference();
	testFec();
	testVwVd1Vectors();
	testVwVd1Frames();
	testCallThroughFramer();
	testEngines();
	testRooms();
	testVwVd1Calls();
	testTxVd1Vw();
	testEngineVwTx();
	testEnginePaths();
	testPosition();
	testTxPosition();
	printf("# ysfTest %s (%d checks, %d failures)\n", failures ? "FAILED" : "PASSED", checks, failures);
	return failures != 0;
}
