// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Henri Lavikainen OH6HL
// Copyright (c) 2026 David Behnke
// Host test of the MMDVM hotspot's M17 mode (core/hotspot/hotspotM17.c, docs/spec/hotspot-m17.md) through mmdvm.c
// and hotspot.c, on two made-up air interface providers whose transmit queues feed each other's receivers 30 ms at a
// time: the hotspot on one, an M17 radio on the other (core/m17's engine, which decodes and codes independently of
// the hotspot, which does neither). The modem test list of the M17 supplement to the MMDVM protocol is followed where
// a host can check it; frames recorded from an M17 host check that our framing reads its bytes as it means them.
#include <stdio.h>
#include <string.h>
#include "fuzz.h"
#include "hotspot/mmdvm.h"
#include "hotspot/hotspot.h"
#include "hotspot/hotspotM17.h"
#include "m17/m17.h"
#include "m17/m17_engine.h"
#include "air/air_syms.h"
#if CONFIG_HOTSPOT_SPLIT
#include "hotspot/hotspotSplit.h"
#endif

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// ---- core/m17's frames and addresses, in the shape this test reads them ----

#define TYPE_VOICE(can)	((uint16_t)(M17_TYPE_STREAM | M17_TYPE_DATA_VOICE | ((unsigned)(can) << M17_TYPE_CAN_SHIFT)))

typedef struct {
	uint64_t dst, src;
	uint16_t type;
} lsf_fields_t;

static uint64_t addr(const char *s)
{
	uint64_t a = 0;

	CHECK(m17_addr_encode(s, strlen(s), &a));
	return a;
}

static uint64_t dest(const char *s)
{
	uint64_t a = 0;

	CHECK(m17_addr_dest(s, strlen(s), &a));
	return a;
}

static void lsf_pack(const lsf_fields_t *l, uint8_t b[M17_LSF_BYTES])
{
	memset(b, 0, M17_LSF_BYTES);
	m17_addr_put(b + M17_LSF_DST, l->dst);
	m17_addr_put(b + M17_LSF_SRC, l->src);
	b[M17_LSF_TYPE] = (uint8_t)(l->type >> 8);
	b[M17_LSF_TYPE + 1] = (uint8_t)l->type;
	m17_lsf_crc_set(b);
}

static void lsf_unpack(const uint8_t b[M17_LSF_BYTES], lsf_fields_t *l)
{
	l->dst = m17_addr_get(b + M17_LSF_DST);
	l->src = m17_addr_get(b + M17_LSF_SRC);
	l->type = (uint16_t)((b[M17_LSF_TYPE] << 8) | b[M17_LSF_TYPE + 1]);
}

static void stream_frame(const uint8_t l[M17_LSF_BYTES], uint8_t n, uint16_t fn, const uint8_t *d, uint8_t f[48])
{
	uint8_t lich[M17_LICH_BYTES];

	m17_lich_make(l, n, lich);
	m17_stream_put(f, lich, fn, d);
}

typedef struct {
	bool lich_ok;
	uint8_t lich[M17_LICH_BYTES];
	uint16_t fn;
	int errs;
	uint8_t data[M17_STREAM_BYTES];
} stream_fields_t;

static void stream_decode(const uint8_t *f, m17_fec_work_t *w, stream_fields_t *s)
{
	s->lich_ok = m17_lich_get(f, NULL, s->lich) >= 0;
	s->errs = m17_stream_get(f, NULL, w, &s->fn, s->data);
}

// ---- Frames from the radio to the host ----

#define MAX_OUT 600
static struct { uint8_t b[MMDVM_FRAME_MAX]; size_t len; } out[MAX_OUT];
static int out_count;

static void io_write(const uint8_t *buf, size_t len)
{
	if (out_count < MAX_OUT) {
		memcpy(out[out_count].b, buf, len);
		out[out_count].len = len;
		out_count++;
	}
}

static const mmdvm_io_t io = { .write = io_write, .description = "RadioFoundry Test 0123abcd" };

static int count_out(uint8_t cmd)
{
	int n = 0;

	for (int i = 0; i < out_count; i++) {
		n += out[i].b[2] == cmd;
	}
	return n;
}

static bool nak_for(uint8_t cmd, uint8_t reason)
{
	for (int i = 0; i < out_count; i++) {
		if ((out[i].b[2] == MMDVM_NAK) && (out[i].b[3] == cmd) && (out[i].b[4] == reason)) {
			return true;
		}
	}
	return false;
}

static bool answered(uint8_t cmd)
{
	for (int i = 0; i < out_count; i++) {
		if (((out[i].b[2] == MMDVM_NAK) || (out[i].b[2] == MMDVM_ACK)) && (out[i].b[3] == cmd)) {
			return true;
		}
	}
	return false;
}

static bool ack_for(uint8_t cmd)
{
	for (int i = 0; i < out_count; i++) {
		if ((out[i].b[2] == MMDVM_ACK) && (out[i].b[3] == cmd)) {
			return true;
		}
	}
	return false;
}

// ---- Fake DMR modem and radio core (the DMR side only has to start and stop) ----

static struct { int starts, stops; bool started, busy; int stopped_calls; } m;

static bool f_start(const dmr_config_t *cfg, dmr_event_cb_t cb, void *ctx) { m.starts++; m.started = true; return true; }
static void f_stop(void) { m.stops++; m.started = false; }
// A call on the stopped modem is a fault: hotspot_dmr_resume starts it with what is current
static void f_configure(const dmr_config_t *cfg) { m.stopped_calls += !m.started; }
static void f_rx_restart(void) { m.stopped_calls += !m.started; }
static void f_rx_lock_slot(int8_t ts) { }
static bool f_tx_begin(dmr_timing_t t, int8_t ts, dmr_access_t a) { return true; }
static bool f_tx_queue(const dmr_tx_burst_t *b) { return true; }
static uint8_t f_tx_queue_space(void) { return 8; }
static void f_tx_end(void) { }
static void f_tx_abort(void) { m.stopped_calls += !m.started; }
static void f_set_embedded_lc(const uint8_t lc[9]) { }
static void f_set_cc_filter(int8_t cc) { m.stopped_calls += !m.started; }
static bool f_is_transmitting(void) { return m.busy; }	// DMR still on air: the radio can't be taken

static const hal_dmr_modem_t fake_modem = {
	.start = f_start, .stop = f_stop, .configure = f_configure, .rx_restart = f_rx_restart,
	.rx_lock_slot = f_rx_lock_slot, .tx_begin = f_tx_begin, .tx_queue = f_tx_queue,
	.tx_queue_space = f_tx_queue_space, .tx_end = f_tx_end, .tx_abort = f_tx_abort,
	.set_embedded_lc = f_set_embedded_lc, .set_cc_filter = f_set_cc_filter, .is_transmitting = f_is_transmitting,
};

static int leaves;
static bool r_enter(uint32_t rx) { return true; }
static bool r_set_freq(uint32_t rx, uint32_t tx) { return true; }
static void r_set_power(uint8_t level) { }
static void r_leave(void) { leaves++; }
static const hotspot_radio_ops_t radio_ops = {
	.enter = r_enter, .set_freq = r_set_freq, .set_power = r_set_power, .leave = r_leave,
};

// ---- Two providers: 0 the hotspot's, 1 the far radio's ----

#define CHUNK		144
#define DEPTH		4
#define CAPTURE		(48 * 400)
typedef struct {
	air_event_cb_t cb;
	void *ctx;
	bool open, on, begun_ev;
	air_tx_chunk_t q[DEPTH];
	uint8_t qn;
	uint32_t now_us, underruns, opens;
	// What it put on air in its transmissions (whole bytes: every chunk is a multiple of four symbols here)
	uint8_t cap[CAPTURE];
	uint32_t cap_n;
	uint32_t keyups, unkeys;
} prov_t;
static prov_t prov[2];

// What the hotspot's receiver hears while nobody transmits: steady +1, or noise (NOISE_UNIFORM: any symbol;
// NOISE_OUTER: +3 and -3 only, as clipped receiver noise slices, and every sync pattern is outer symbols only), or
// the bytes queued in heard[] first. deaf: chunks of the far radio's transmission the hotspot misses (late entry)
enum { NOISE_OFF, NOISE_UNIFORM, NOISE_OUTER };
static uint8_t noise;
static uint32_t noise_seed = 1;
static uint8_t heard[48 * 64];
static uint32_t heard_n, heard_at;
static unsigned deaf;

static uint8_t noise_byte(void)
{
	noise_seed ^= noise_seed << 13;
	noise_seed ^= noise_seed >> 17;
	noise_seed ^= noise_seed << 5;
	if (noise == NOISE_UNIFORM) {
		return (uint8_t)noise_seed;
	}
	uint8_t b = 0;

	for (int k = 0; k < 4; k++) {
		b = (uint8_t)((b << 2) | (((noise_seed >> k) & 1) ? 3 : 1));	// -3 or +3
	}
	return b;
}

static void idle_air(uint8_t c[CHUNK / 4])
{
	for (int i = 0; i < CHUNK / 4; i++) {
		c[i] = heard_at < heard_n ? heard[heard_at++] : noise != NOISE_OFF ? noise_byte() : 0;
	}
}

static void ev(prov_t *p, uint8_t kind, const air_chunk_t *c)
{
	air_event_t e = { .kind = kind, .t_us = p->now_us, .chunk = c };

	if (p->cb) {
		p->cb(&e, p->ctx);
	}
}

static void deliver(prov_t *to, const uint8_t *syms, uint16_t n)
{
	int8_t soft[CHUNK];
	air_chunk_t c = { .t_us = to->now_us, .nsyms = n, .sync_at = -1, .hard = syms, .soft = soft };

	for (uint16_t i = 0; i < n; i++) {
		soft[i] = (int8_t)(air_sym_level(air_sym_get(syms, i)) * AIR_SOFT_OUTER / 3);
	}
	if (to->open && !to->on) {
		ev(to, AIR_EV_RX, &c);
	}
}

static void capture(prov_t *p, const uint8_t *syms, uint16_t n)
{
	for (uint16_t i = 0; i < n / 4 && p->cap_n < CAPTURE; i++) {
		p->cap[p->cap_n++] = syms[i];
	}
}

// 30 ms of air: a transmitter sends a chunk to the other side; with nobody sending, a receiver hears a steady +1
// (no sync pattern matches it, so nothing locks by chance)
static void step(uint8_t i)
{
	prov_t *p = &prov[i], *far = &prov[i ^ 1];

	p->now_us += 30000;
	if (!p->on) {
		if (!far->on) {
			uint8_t c[CHUNK / 4];

			idle_air(c);
			deliver(p, c, CHUNK);
		}
		return;
	}
	if (!p->begun_ev) {
		p->begun_ev = true;
		p->keyups++;
		ev(p, AIR_EV_TX_STARTED, NULL);
	}
	if (!p->qn) {
		uint8_t idle[CHUNK / 4];

		memset(idle, M17_PREAMBLE_BYTE, sizeof(idle));
		p->underruns++;
		capture(p, idle, CHUNK);
		deliver(far, idle, CHUNK);
		ev(p, AIR_EV_TX_UNDERRUN, NULL);
		return;
	}
	air_tx_chunk_t c = p->q[0];

	memmove(p->q, p->q + 1, (size_t)(--p->qn) * sizeof(c));
	capture(p, c.syms, c.nsyms);
	if (i == 1 && deaf > 0) {
		uint8_t q[CHUNK / 4];

		deaf--;
		memset(q, 0, sizeof(q));
		deliver(far, q, c.nsyms);	// the hotspot misses this part of the call
	} else {
		deliver(far, c.syms, c.nsyms);
	}
	if (c.flags & AIR_TX_LAST) {
		p->on = false;
		p->unkeys++;
		ev(p, AIR_EV_TX_DONE, NULL);
	} else {
		ev(p, AIR_EV_TX_SPACE, NULL);
	}
}

static uint32_t p_fit(const air_profile_t *pr) { return pr->sym_rate == 4800 ? AIR_FIT_RX | AIR_FIT_TX | AIR_FIT_SOFT : 0; }
static bool p_open(uint8_t i, air_event_cb_t cb, void *ctx)
{
	prov[i].cb = cb;
	prov[i].ctx = ctx;
	prov[i].open = true;
	prov[i].on = false;
	prov[i].qn = 0;
	prov[i].opens++;
	return true;
}
static void p_close(uint8_t i) { prov[i].open = prov[i].on = false; prov[i].cb = NULL; prov[i].qn = 0; }
static bool p_begin(uint8_t i) { if (!prov[i].qn) return false; prov[i].on = true; prov[i].begun_ev = false; return true; }
static bool p_queue(uint8_t i, const air_tx_chunk_t *c)
{
	if (prov[i].qn == DEPTH) {
		return false;
	}
	prov[i].q[prov[i].qn++] = *c;
	return true;
}
static void p_end(uint8_t i) { if (prov[i].qn) prov[i].q[prov[i].qn - 1].flags |= AIR_TX_LAST; }
static void p_abort(uint8_t i)
{
	bool was = prov[i].on;

	prov[i].qn = 0;
	prov[i].on = false;
	if (was) {
		prov[i].unkeys++;
	}
	ev(&prov[i], AIR_EV_TX_DONE, NULL);
}

#define PROVIDER(i) \
	static bool open##i(const air_profile_t *pr, air_event_cb_t cb, void *ctx) { (void)pr; return p_open(i, cb, ctx); } \
	static void close##i(void) { p_close(i); } \
	static void restart##i(void) { } \
	static bool begin##i(void) { return p_begin(i); } \
	static bool queue##i(const air_tx_chunk_t *c) { return p_queue(i, c); } \
	static uint8_t space##i(void) { return (uint8_t)(DEPTH - prov[i].qn); } \
	static void end##i(void) { p_end(i); } \
	static void abort##i(void) { p_abort(i); } \
	static uint32_t now##i(void) { return prov[i].now_us; } \
	static hal_air_t air##i = { p_fit, open##i, close##i, restart##i, begin##i, queue##i, space##i, end##i, abort##i, \
				    now##i, NULL, NULL, NULL, NULL, CHUNK, DEPTH, 60, 100 };
PROVIDER(0)
PROVIDER(1)

// ---- The far radio: core/m17's engine ----

#define VMAX	200
static struct {
	m17_engine_t e;
	unsigned starts, ends, nvoice;
	m17_call_t call;
	char src[M17_CALL_TEXT], dst[M17_CALL_TEXT];	// the call's addresses as text
	unsigned made, taken;	// stream frames the far radio's encoder has ready, and those it took
	bool half;		// the second Codec 2 frame of a stream frame is next
} far;

static const uint8_t silence[M17_VOICE_FRAME_BYTES];

static void h_start(const m17_call_t *c, void *ctx)
{
	far.starts++;
	far.call = *c;
	m17_addr_decode(c->src, far.src);
	m17_addr_decode(c->dst, far.dst);
}
static void h_end(void *ctx) { far.ends++; }
static void h_voice(const uint8_t d[M17_STREAM_BYTES], bool first, void *ctx) { far.nvoice++; }
static void pattern(unsigned k, uint8_t d[M17_STREAM_BYTES])
{
	for (int i = 0; i < M17_STREAM_BYTES; i++) {
		d[i] = (uint8_t)(k * 7 + i + 1);
	}
}
// One Codec 2 frame at a time: stream frame k carries pattern(k), its two halves in turn
static bool h_tx(uint8_t *v, void *ctx)
{
	uint8_t d[M17_STREAM_BYTES];

	if (far.taken == far.made) {
		return false;
	}
	pattern(far.taken, d);
	memcpy(v, d + (far.half ? M17_VOICE_FRAME_BYTES : 0), M17_VOICE_FRAME_BYTES);
	if (far.half) {
		far.taken++;
	}
	far.half = !far.half;
	return true;
}
static const m17_engine_hooks_t hooks = { .rx_start = h_start, .rx_voice = h_voice, .rx_end = h_end, .tx_voice = h_tx };

static m17_engine_cfg_t far_cfg(uint8_t tx_can)
{
	m17_engine_cfg_t cfg = { .can = 0, .hear_any = true, .tx = { .src = addr("N0CALL"), .dst = dest("ALL"),
				 .can = tx_can }, .silence = silence };

	return cfg;
}

static void far_begin(void)
{
	m17_engine_cfg_t cfg = far_cfg(0);

	memset(&far, 0, sizeof(far));
	CHECK(m17_engine_begin(&far.e, &air1, &cfg, &hooks, NULL));
}

// ---- Time and the host ----

static uint32_t now = 1000;
static uint32_t air_ms;

// Run t ms: the host link polls every 5 ms, the air moves every 30 ms
static void run(uint32_t ms)
{
	for (uint32_t t = 0; t < ms; t += 5) {
		now += 5;
		air_ms += 5;
		if (air_ms >= 30) {
			air_ms -= 30;
			step(0);
			step(1);
		}
		mmdvm_poll(now);
	}
}

static void host(uint8_t cmd, const uint8_t *payload, uint8_t len)
{
	uint8_t f[MMDVM_FRAME_MAX];

	f[0] = 0xE0;
	f[1] = (uint8_t)(len + 3);
	f[2] = cmd;
	if (len > 0) {
		memcpy(f + 3, payload, len);
	}
	mmdvm_frame(f, (uint16_t)(len + 3), now);
}

static void m17_frame_to_modem(uint8_t cmd, const uint8_t *frame)
{
	uint8_t p[1 + 48];

	p[0] = 0;
	memcpy(p + 1, frame, 48);
	host(cmd, p, sizeof(p));
}

static void set_mode(uint8_t mode)
{
	host(MMDVM_SET_MODE, &mode, 1);
}

// The status reply's bytes, length in *len
static const uint8_t *status(size_t *len)
{
	int before = out_count;

	host(MMDVM_GET_STATUS, NULL, 0);
	CHECK(out_count == before + 1 && out[before].b[2] == MMDVM_GET_STATUS);
	*len = out[before].len;
	return out[before].b;
}

// A host's SET_CONFIG (23 bytes, as in the traces: simplex, TX delay 100 ms, CC 1, M17 level 80, TX hang hang)
static void set_config(uint8_t modes, uint8_t hang)
{
	uint8_t p[23] = { 0x80, modes, 0x0A, 0x00, 0x80, 0x80, 0x01, 0x00, 0x80, 0x80, 0x80, 0x80,
			  0x80, 0x80, 0x80, 0x80, 0x04, 0x80, 0x80, 0x05, 0x05, 0x80, hang };

	host(MMDVM_SET_CONFIG, p, sizeof(p));
}

static void start(uint8_t modes)
{
	static const uint8_t freq[14] = { 0x00, 0x50, 0x2E, 0xE5, 0x19, 0x50, 0x2E, 0xE5, 0x19, 0x00, 0x40, 0x0E, 0xCF, 0x19 };

	mmdvm_end();
	memset(prov, 0, sizeof(prov));
	noise = NOISE_OFF;
	heard_n = heard_at = 0;
	deaf = 0;
	memset(&m, 0, sizeof(m));
	hotspot_init(&fake_modem, mmdvm_send);
	hotspot_set_radio(&radio_ops);
	mmdvm_init(&io);
	hotspot_m17_init(&air0, mmdvm_send);
#if CONFIG_HOTSPOT_SPLIT
	hotspot_split_init();
#endif
	far_begin();
	out_count = 0;
	host(MMDVM_GET_VERSION, NULL, 0);
	host(MMDVM_SET_FREQ, freq, sizeof(freq));
	set_config(modes, 5);
	set_mode(MMDVM_MODE_IDLE);
	run(50);
	out_count = 0;
}

// ---- Frames ----

static uint8_t lsf[M17_LSF_BYTES];

static void make_lsf(const char *src, uint16_t type)
{
	lsf_fields_t l = { .dst = dest("ALL"), .src = addr(src), .type = type };

	lsf_pack(&l, lsf);
}

static void stream(unsigned fn, bool last, uint8_t f[48])
{
	uint8_t d[M17_STREAM_BYTES];

	pattern(fn, d);
	stream_frame(lsf, (uint8_t)(fn % 6u), (uint16_t)(fn | (last ? 0x8000u : 0)), d, f);
}

// Where the n bytes at b sit in what provider p put on air, -1 if not there
static int find(const prov_t *p, const uint8_t *b, uint32_t n, uint32_t from)
{
	for (uint32_t i = from; i + n <= p->cap_n; i++) {
		if (memcmp(p->cap + i, b, n) == 0) {
			return (int)i;
		}
	}
	return -1;
}

// ---- Frames an M17 host wrote in a recorded network call: its LSF (source OH6HL to OH6HL) and stream frames 0-5 ----

static const struct { uint8_t cmd; uint8_t f[48]; } trace[7] = {
	{ 0x45, {
		0x55, 0xF7, 0xD7, 0xBD, 0xEA, 0x70, 0xA2, 0xF7, 0xA4, 0x6A, 0xFB, 0x46,
		0x96, 0x90, 0x8A, 0x80, 0xE5, 0x47, 0x06, 0xC8, 0x5C, 0x47, 0x93, 0x09,
		0xE8, 0x76, 0x70, 0x25, 0x35, 0xDA, 0x94, 0xF8, 0xD8, 0xF2, 0x19, 0x8D,
		0xD0, 0x80, 0xF2, 0x30, 0x87, 0x13, 0x77, 0x3C, 0x6D, 0x09, 0x78, 0xC2,
	} },
	{ 0x46, {
		0xFF, 0x5D, 0xD0, 0xA9, 0xD2, 0x98, 0x84, 0xEE, 0xA4, 0x70, 0x7F, 0x4D,
		0xD4, 0x57, 0x1B, 0xBB, 0x5E, 0xFC, 0x01, 0x54, 0x9E, 0xB2, 0x31, 0x4C,
		0xEB, 0x6D, 0x59, 0x0D, 0x5E, 0xBB, 0x5F, 0xEA, 0x94, 0x77, 0x61, 0xE9,
		0xBF, 0x5A, 0x83, 0xF1, 0x77, 0x01, 0xC9, 0x96, 0x73, 0x7B, 0x27, 0xC4,
	} },
	{ 0x46, {
		0xFF, 0x5D, 0x3E, 0x77, 0xE0, 0x3B, 0x99, 0x75, 0x8B, 0xEA, 0x69, 0x1E,
		0x43, 0x81, 0xC4, 0xBD, 0xF0, 0xD5, 0x89, 0x5D, 0x36, 0xF6, 0x48, 0xE8,
		0x32, 0xA5, 0xCF, 0x66, 0x4C, 0x5A, 0x71, 0x7B, 0xD4, 0x2A, 0x2F, 0xDF,
		0xF4, 0xA9, 0xE1, 0x8D, 0x51, 0xEC, 0x50, 0x5A, 0x70, 0x31, 0xBD, 0x9D,
	} },
	{ 0x46, {
		0xFF, 0x5D, 0x8E, 0xF3, 0x72, 0x0D, 0x09, 0xE8, 0x07, 0x67, 0x8A, 0x2A,
		0x12, 0x08, 0x70, 0x0E, 0x11, 0x72, 0xAC, 0xBE, 0x53, 0x87, 0xA0, 0x98,
		0xB1, 0x33, 0xC4, 0xD4, 0xBF, 0x72, 0xAE, 0xC5, 0x79, 0x2A, 0x1E, 0x92,
		0xC6, 0x61, 0xD1, 0x69, 0x69, 0x46, 0x3C, 0xAC, 0x5F, 0xB7, 0xE7, 0x1B,
	} },
	{ 0x46, {
		0xFF, 0x5D, 0x80, 0x25, 0xE8, 0xAE, 0x94, 0xF1, 0xC4, 0x6D, 0xAC, 0xDA,
		0x14, 0x17, 0xF7, 0xA8, 0x5E, 0x5B, 0x2F, 0xFE, 0x72, 0xE3, 0xB1, 0x18,
		0x5D, 0xAC, 0x22, 0x67, 0x9C, 0xD3, 0x90, 0xFA, 0x21, 0x37, 0x69, 0x85,
		0x9C, 0x98, 0xB9, 0x2B, 0xBF, 0x19, 0x2E, 0x66, 0x09, 0x69, 0x34, 0xC5,
	} },
	{ 0x46, {
		0xFF, 0x5D, 0x9A, 0x23, 0x3C, 0xA2, 0x18, 0xF8, 0x5A, 0xE6, 0xBF, 0x4A,
		0x01, 0x9E, 0x6B, 0x04, 0xFC, 0x7E, 0x2E, 0xD9, 0x14, 0x07, 0x54, 0x7D,
		0xFE, 0x09, 0x85, 0x46, 0x7D, 0xDA, 0x5D, 0x33, 0x7C, 0x9F, 0x58, 0xF4,
		0xC6, 0x1A, 0xC9, 0x03, 0xA5, 0x71, 0x12, 0x58, 0x67, 0x35, 0x30, 0xD9,
	} },
	{ 0x46, {
		0xFF, 0x5D, 0xD8, 0xB9, 0x22, 0x04, 0x20, 0x6B, 0x41, 0x7C, 0xED, 0x19,
		0xD6, 0x0A, 0xE6, 0x82, 0xD3, 0x59, 0xAF, 0xDB, 0x91, 0x46, 0x05, 0x49,
		0xA9, 0xC5, 0x63, 0x8F, 0x9E, 0xB9, 0xB4, 0xAF, 0x35, 0xCB, 0x14, 0xC4,
		0x8C, 0xE1, 0xBB, 0xFB, 0x27, 0xE8, 0x0A, 0x34, 0x34, 0x2E, 0x60, 0xC3,
	} },
};

// The host's frames are what core/m17 puts on air: sync word first, then the payload bits MSB first, randomized
// and interleaved, so its decoder reads them (the host does the coding, the radio none)
static void test_trace_frames(void)
{
	m17_fec_work_t w;
	uint8_t l[M17_LSF_BYTES];
	lsf_fields_t f;
	char cs[M17_CALL_TEXT];

	CHECK(m17_lsf_get(trace[0].f, NULL, &w, l) == 0);
	lsf_unpack(l, &f);
	m17_addr_decode(f.src, cs);
	CHECK(strcmp(cs, "OH6HL") == 0);
	m17_addr_decode(f.dst, cs);
	CHECK(strcmp(cs, "OH6HL") == 0);
	CHECK((f.type & M17_TYPE_STREAM) && m17_type_data(f.type) == M17_TYPE_DATA_VOICE && m17_type_can(f.type) == 0);
	for (unsigned k = 1; k < 7; k++) {
		stream_fields_t s;

		stream_decode(trace[k].f, &w, &s);
		CHECK(s.lich_ok && s.fn == k - 1 && s.errs == 0 && (s.lich[5] >> 5) == (k - 1) % 6);
	}
}

// Test list 1-4: the version marker, SET_CONFIG with M17, the 14-byte status and its space, SET_MODE 07
static void test_setup(void)
{
	start(MMDVM_MODE_BIT_M17);

	// 1: "v1.6." in the description, which stays printable ASCII of at most 120 bytes
	host(MMDVM_GET_VERSION, NULL, 0);
	CHECK(out_count == 1 && out[0].b[2] == MMDVM_GET_VERSION && out[0].b[3] == 1);
	size_t dl = out[0].len - 4;
	char d[MMDVM_FRAME_MAX];

	memcpy(d, out[0].b + 4, dl);
	d[dl] = '\0';
	CHECK(dl <= 120 && strlen(d) == dl && strstr(d, "v1.6.") != NULL);
	CHECK(strstr(d, " ModeOffsets") == NULL && strstr(d, " Lights") == NULL);

	// 2: modes 42 and 40 ACKed, whatever the TX hang at offset 22
	out_count = 0;
	set_config(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_M17, 0xFF);
	CHECK(out_count == 1 && ack_for(MMDVM_SET_CONFIG));
	out_count = 0;
	set_config(MMDVM_MODE_BIT_M17, 5);
	CHECK(out_count == 1 && ack_for(MMDVM_SET_CONFIG));
	run(20);

	// 3: 14 bytes, offset 13 the M17 space: the ring less the margin; modes byte with M17, idle
	size_t n;
	const uint8_t *s = status(&n);

	CHECK(n == 14 && s[1] == 14 && s[3] == MMDVM_MODE_BIT_M17 && s[4] == MMDVM_MODE_IDLE);
	CHECK(s[13] == HOTSPOT_M17_RING - HOTSPOT_AIR_SPACE_MARGIN && s[13] <= HOTSPOT_M17_RING - 2);
	CHECK(s[8] == 0);		// no DMR frames: M17 holds the radio
	CHECK(hotspot_m17_on() && m.stops >= 1 && prov[0].open);

	// 4: 07 ACKed and the state reads 07; 00 back to idle
	out_count = 0;
	set_mode(MMDVM_MODE_M17);
	CHECK(ack_for(MMDVM_SET_MODE));
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_M17);
	set_mode(MMDVM_MODE_IDLE);
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_IDLE);

	// DMR alone: the status as before M17 (13 bytes), SET_MODE 07 refused with 4, the M17 commands with 2
	set_config(MMDVM_MODE_BIT_DMR, 5);
	run(20);
	out_count = 0;
	s = status(&n);
	CHECK(n == 13 && s[3] == MMDVM_MODE_BIT_DMR && !hotspot_m17_on() && m.started && !prov[0].open);
	set_mode(MMDVM_MODE_M17);
	CHECK(nak_for(MMDVM_SET_MODE, MMDVM_NAK_INVALID));
	uint8_t f[48];

	make_lsf("N0CALL", TYPE_VOICE(0));
	m17_lsf_put(f, lsf);
	m17_frame_to_modem(MMDVM_M17_LINK_SETUP, f);
	CHECK(nak_for(MMDVM_M17_LINK_SETUP, MMDVM_NAK_WRONG_MODE));
}

// Test list 5, 6, 8: a network call 45, 46 x n, 49, paced as a host paces it: no reply to any frame; on air the
// preamble, then the frames back to back as written, the transmitter off within a frame of the EoT; the TX flag from
// the 45 to then. The far radio hears the call
static void test_net_call(void)
{
	enum { N = 30 };
	uint8_t f[N + 2][48];
	size_t n;
	const uint8_t *s;
	bool tx_all = true;

	start(MMDVM_MODE_BIT_M17);
	make_lsf("N0CALL", TYPE_VOICE(0));
	m17_lsf_put(f[0], lsf);
	for (unsigned k = 0; k < N; k++) {
		stream(k, k == N - 1, f[1 + k]);
	}
	m17_eot_put(f[N + 1]);

	set_mode(MMDVM_MODE_M17);
	out_count = 0;
	m17_frame_to_modem(MMDVM_M17_LINK_SETUP, f[0]);
	s = status(&n);
	CHECK(s[5] & MMDVM_STATUS_TX);		// from the moment the 45 is taken
	run(10);
	for (unsigned k = 0; k < N; k++) {
		m17_frame_to_modem(MMDVM_M17_STREAM, f[1 + k]);
		if (k == N - 1) {
			m17_frame_to_modem(MMDVM_M17_EOT, f[N + 1]);
		}
		run(40);
		s = status(&n);
		tx_all = tx_all && (s[5] & MMDVM_STATUS_TX);
		CHECK(s[13] >= 2);		// the host never runs out of space at network pace
	}
	CHECK(tx_all);
	CHECK(!answered(MMDVM_M17_LINK_SETUP) && !answered(MMDVM_M17_STREAM) && !answered(MMDVM_M17_EOT));
	run(400);
	s = status(&n);
	CHECK(!(s[5] & MMDVM_STATUS_TX) && s[13] == HOTSPOT_M17_RING - HOTSPOT_AIR_SPACE_MARGIN);
	CHECK(prov[0].keyups == 1 && prov[0].unkeys == 1 && prov[0].underruns == 0);

	// On air: the preamble, then every frame in order with nothing between, then at most a frame to the unkey
	int at = find(&prov[0], f[0], 48, 0);

	CHECK(at >= 48);
	for (int i = 0; i < at; i++) {
		CHECK(prov[0].cap[i] == M17_PREAMBLE_BYTE);
	}
	for (unsigned k = 0; at >= 0 && k < N + 2; k++) {
		CHECK(memcmp(prov[0].cap + at + 48 * k, f[k], 48) == 0);
	}
	CHECK(at >= 0 && prov[0].cap_n - (uint32_t)(at + 48 * (N + 2)) < 48);

	// The far radio heard the call the host coded
	CHECK(far.starts == 1 && far.ends == 1 && !far.call.late);
	CHECK(strcmp(far.src, "N0CALL") == 0 && far.nvoice == N);
	hotspot_m17_stats_t st;

	hotspot_m17_get_stats(&st);
	printf("hotspotM17 net call: %u frames on air, %u fill, %u bytes before the LSF\n", (unsigned)st.air.tx_frames,
	       (unsigned)st.air.tx_fill, (unsigned)at);

	// 6: 51 and 53 bytes: NAK 4
	uint8_t p[50];

	memset(p, 0, sizeof(p));
	out_count = 0;
	host(MMDVM_M17_STREAM, p, 48);
	CHECK(nak_for(MMDVM_M17_STREAM, MMDVM_NAK_INVALID));
	out_count = 0;
	host(MMDVM_M17_STREAM, p, 50);
	CHECK(nak_for(MMDVM_M17_STREAM, MMDVM_NAK_INVALID));
}

// Keep the serial header valid so mutations reach the shared raw-mode parser.
static void test_host_raw_frame_fuzz(void)
{
	fuzz_t fuzz;
	uint8_t frame[MMDVM_FRAME_MAX] = { MMDVM_FRAME_START, 0, MMDVM_M17_STREAM, 0 };
	const int payload_len = 1 + sizeof(trace[1].f);

	start(MMDVM_MODE_BIT_M17);
	set_mode(MMDVM_MODE_M17);
	fuzz_init(&fuzz, 0x4D3137);
	for (long i = 0; i < fuzz_iters(2000); i++) {
		frame[3] = 0;
		memcpy(frame + 4, trace[1].f, sizeof(trace[1].f));
		int len = fuzz_mutate(&fuzz, frame + 3, payload_len, sizeof(frame) - 3);

		frame[1] = (uint8_t)(len + 3);
		uint8_t *input = fuzz_exact(frame, frame[1]);

		CHECK(input != NULL);
		if (input == NULL) {
			return;
		}
		out_count = 0;
		mmdvm_frame(input, frame[1], now);
		free(input);
		if (len != payload_len) {
			CHECK(out_count == 1 && nak_for(MMDVM_M17_STREAM, MMDVM_NAK_INVALID));
		} else {
			CHECK(out_count == 0 || (out_count == 1 && nak_for(MMDVM_M17_STREAM, MMDVM_NAK_FULL)));
		}
	}
}

// The host's recorded frames go out as they are and the far radio decodes them: their call from OH6HL
static void test_trace_call(void)
{
	start(MMDVM_MODE_BIT_M17);
	set_mode(MMDVM_MODE_M17);
	for (unsigned k = 0; k < 7; k++) {
		m17_frame_to_modem(trace[k].cmd, trace[k].f);
		run(k == 0 ? 10 : 40);
	}
	uint8_t eot[48];

	m17_eot_put(eot);
	m17_frame_to_modem(MMDVM_M17_EOT, eot);
	run(500);
	int at = find(&prov[0], trace[0].f, 48, 0);

	CHECK(at >= 0);
	for (unsigned k = 0; at >= 0 && k < 7; k++) {
		CHECK(memcmp(prov[0].cap + at + 48 * k, trace[k].f, 48) == 0);
	}
	CHECK(far.starts == 1 && strcmp(far.src, "OH6HL") == 0 && strcmp(far.dst, "OH6HL") == 0);
	CHECK(far.nvoice == 6 && far.ends == 1);
}

// Test list 7: frames written past the space get NAK 5 (and the TX overflow flag once); nothing queued is lost
static void test_full(void)
{
	uint8_t f[HOTSPOT_M17_RING + 1][48];
	size_t n;
	const uint8_t *s;

	start(MMDVM_MODE_BIT_M17);
	set_mode(MMDVM_MODE_M17);
	make_lsf("N0CALL", TYPE_VOICE(0));
	m17_lsf_put(f[0], lsf);
	for (unsigned k = 1; k <= HOTSPOT_M17_RING; k++) {
		stream(k - 1, false, f[k]);
	}
	out_count = 0;
	for (unsigned k = 0; k < HOTSPOT_M17_RING; k++) {
		m17_frame_to_modem(k ? MMDVM_M17_STREAM : MMDVM_M17_LINK_SETUP, f[k]);
	}
	CHECK(out_count == 0);
	s = status(&n);
	CHECK(s[13] == 0);
	m17_frame_to_modem(MMDVM_M17_STREAM, f[HOTSPOT_M17_RING]);
	CHECK(nak_for(MMDVM_M17_STREAM, MMDVM_NAK_FULL));
	s = status(&n);
	CHECK(s[5] & MMDVM_STATUS_TX_OVERFLOW);
	s = status(&n);
	CHECK(!(s[5] & MMDVM_STATUS_TX_OVERFLOW));
	run(1500);
	int at = find(&prov[0], f[0], 48, 0);

	CHECK(at >= 0);
	for (unsigned k = 0; at >= 0 && k < HOTSPOT_M17_RING; k++) {
		CHECK(memcmp(prov[0].cap + at + 48 * k, f[k], 48) == 0);
	}
	CHECK(find(&prov[0], f[HOTSPOT_M17_RING], 48, 0) < 0);
}

// Test list 9: the ring runs dry mid-call with no EoT: preamble frames for the hang, then off; the TX flag clears.
// A frame that comes late inside the hang carries on in the same transmission
static void test_dry(void)
{
	uint8_t f[48];
	size_t n;
	const uint8_t *s;
	hotspot_m17_stats_t a, b;

	start(MMDVM_MODE_BIT_M17);
	set_mode(MMDVM_MODE_M17);
	make_lsf("N0CALL", TYPE_VOICE(0));
	m17_lsf_put(f, lsf);
	hotspot_m17_get_stats(&a);
	m17_frame_to_modem(MMDVM_M17_LINK_SETUP, f);
	for (unsigned k = 0; k < 8; k++) {
		stream(k, false, f);
		m17_frame_to_modem(MMDVM_M17_STREAM, f);
		run(40);
	}
	run(120);			// a late frame: the air waits on preamble frames
	stream(8, false, f);
	m17_frame_to_modem(MMDVM_M17_STREAM, f);
	run(40);
	CHECK(prov[0].keyups == 1 && prov[0].on);
	run(1000);			// and then nothing more
	s = status(&n);
	CHECK(!(s[5] & MMDVM_STATUS_TX) && !prov[0].on && prov[0].keyups == 1 && prov[0].unkeys == 1);
	hotspot_m17_get_stats(&b);
	CHECK(b.air.tx_frames - a.air.tx_frames == 10 && b.air.tx_fill - a.air.tx_fill > HOTSPOT_M17_HANG_FRAMES);
	// The far radio heard the frames before the gap (behind three preamble frames it lost the call, as any receiver
	// whose flywheel is two frames would: the late frame is a late entry it can't complete alone)
	CHECK(far.starts == 1 && far.nvoice >= 8);
}

// Test list 10: a packet (46 of preamble, 45, 47 x n, 49) goes out verbatim, no preamble of ours added. And a call
// behind another without unkeying gets a preamble ahead of its LSF
static void test_packet(void)
{
	uint8_t f[6][48];
	hotspot_m17_stats_t a, b;

	start(MMDVM_MODE_BIT_M17);
	set_mode(MMDVM_MODE_M17);
	memset(f[0], M17_PREAMBLE_BYTE, 48);
	make_lsf("N0CALL", 0x0002);	// packet mode, data
	m17_lsf_put(f[1], lsf);
	for (unsigned k = 2; k < 5; k++) {
		f[k][0] = 0x75;
		f[k][1] = 0xFF;
		for (unsigned i = 2; i < 48; i++) {
			f[k][i] = (uint8_t)(k * 31 + i * 7);
		}
	}
	m17_eot_put(f[5]);
	hotspot_m17_get_stats(&a);
	out_count = 0;
	m17_frame_to_modem(MMDVM_M17_STREAM, f[0]);
	m17_frame_to_modem(MMDVM_M17_LINK_SETUP, f[1]);
	for (unsigned k = 2; k < 5; k++) {
		m17_frame_to_modem(MMDVM_M17_PACKET, f[k]);
	}
	m17_frame_to_modem(MMDVM_M17_EOT, f[5]);
	CHECK(out_count == 0);
	run(600);
	int at = find(&prov[0], f[0], 48 * 6, 0);

	CHECK(at >= 0);
	hotspot_m17_get_stats(&b);
	CHECK(b.air.tx_preambles == a.air.tx_preambles && prov[0].unkeys == 1);

	// Back to back: call 2's LSF behind call 1's EoT while still keyed: a preamble frame between them
	uint8_t c[4][48];

	make_lsf("N0CALL", TYPE_VOICE(0));
	m17_lsf_put(c[0], lsf);
	stream(0, true, c[1]);
	m17_lsf_put(c[2], lsf);
	m17_eot_put(c[3]);
	prov[0].cap_n = 0;
	for (unsigned k = 0; k < 6; k++) {
		m17_frame_to_modem(k == 0 || k == 3 ? MMDVM_M17_LINK_SETUP : (k == 2 || k == 5) ? MMDVM_M17_EOT : MMDVM_M17_STREAM,
				   k == 0 || k == 3 ? c[0] : (k == 2 || k == 5) ? c[3] : c[1]);
	}
	run(800);
	hotspot_m17_get_stats(&a);
	CHECK(a.air.tx_preambles == b.air.tx_preambles + 1 && prov[0].keyups == 2);
	at = find(&prov[0], c[3], 48, 0);
	CHECK(at >= 0);
	uint8_t pre[48];

	memset(pre, M17_PREAMBLE_BYTE, 48);
	CHECK(at >= 0 && memcmp(prov[0].cap + at + 48, pre, 48) == 0 && memcmp(prov[0].cap + at + 96, c[0], 48) == 0);
}

// The far radio sends a call of n stream frames; abort_after > 0 cuts its carrier after that many 30 ms steps
static void far_call(unsigned nframes, unsigned abort_after)
{
	unsigned t = 0;

	far.made = 2;
	far.taken = 0;
	far.half = false;
	CHECK(m17_engine_tx_prepare(&far.e) && m17_engine_tx_go(&far.e));
	while (m17_engine_tx_state(&far.e) != AIR_TX_DONE && t < 3000) {
		if (far.made < nframes && (t % 4) != 3) {
			far.made++;
		}
		if (far.made >= nframes && far.taken >= nframes) {
			m17_engine_tx_stop(&far.e);
		}
		run(30);
		t++;
		if (abort_after && t == abort_after) {
			m17_engine_tx_abort(&far.e);
		}
	}
	m17_engine_tx_clear(&far.e);
	run(300);
}

// The uplink frames sent to the host since out_count was cleared, in order: their commands and flag bytes
static int uplink(uint8_t *cmds, uint8_t *flags, int max)
{
	int n = 0;

	for (int i = 0; i < out_count && n < max; i++) {
		uint8_t c = out[i].b[2];

		if (c >= MMDVM_M17_LINK_SETUP && c <= MMDVM_M17_EOT) {
			cmds[n] = c;
			flags[n] = out[i].len > 3 ? out[i].b[3] : 0xFF;
			n++;
		}
	}
	return n;
}

// Test list 11, 13: an LSF, 25 stream frames and an EoT heard in state 00: 45, 46 x 25 (sync flag 01, the frames as
// sent), then 49 and no 48. Test list 12: the carrier cut mid-stream: two more 46 without a sync, then 48
static void test_uplink(void)
{
	uint8_t cmds[64], flags[64];
	int n;

	start(MMDVM_MODE_BIT_M17);
	out_count = 0;
	far_call(25, 0);
	n = uplink(cmds, flags, 64);
	int sent = (int)far.e.tx.frames;	// 25 and the closing frame the engine adds at the end of a transmission

	CHECK(sent >= 25 && n == sent + 2);
	CHECK(cmds[0] == MMDVM_M17_LINK_SETUP && flags[0] == 1);
	for (int k = 1; k <= sent && k < n; k++) {
		CHECK(cmds[k] == MMDVM_M17_STREAM && flags[k] == 1);
	}
	CHECK(n == sent + 2 && cmds[n - 1] == MMDVM_M17_EOT && flags[n - 1] == 0xFF);
	CHECK(count_out(MMDVM_M17_LOST) == 0);

	// The bytes: what the far radio coded, from its sync word
	uint8_t want[48];
	lsf_fields_t l = { .dst = dest("ALL"), .src = addr("N0CALL"), .type = TYPE_VOICE(0) };

	lsf_pack(&l, lsf);
	m17_lsf_put(want, lsf);
	for (int i = 0; i < out_count; i++) {
		if (out[i].b[2] == MMDVM_M17_LINK_SETUP) {
			CHECK(out[i].len == 52 && memcmp(out[i].b + 4, want, 48) == 0);
		}
		if (out[i].b[2] == MMDVM_M17_STREAM && out[i].len == 52) {
			uint8_t d[M17_STREAM_BYTES];
			m17_fec_work_t w;
			stream_fields_t s;

			stream_decode(out[i].b + 4, &w, &s);
			pattern(s.fn & 0x7FFFu, d);
			CHECK(s.lich_ok && s.errs == 0);
			CHECK((s.fn & 0x7FFFu) >= far.taken || memcmp(s.data, d, sizeof(d)) == 0);
		}
	}

	// 12: the carrier cut after 20 steps (600 ms: LSF and about 12 stream frames)
	out_count = 0;
	far_call(40, 20);
	n = uplink(cmds, flags, 64);
	CHECK(n >= 4 && cmds[n - 1] == MMDVM_M17_LOST);
	CHECK(n >= 4 && cmds[n - 2] == MMDVM_M17_STREAM && flags[n - 2] == 0 && cmds[n - 3] == MMDVM_M17_STREAM &&
	      flags[n - 3] == 0 && flags[n - 4] == 1);
	CHECK(count_out(MMDVM_M17_EOT) == 0 && count_out(MMDVM_M17_LOST) == 1);

	// A retune during a call heard: M17_LOST before the ACK, and nothing from before it after
	static const uint8_t freq[14] = { 0x00, 0x50, 0x2E, 0xE5, 0x19, 0x50, 0x2E, 0xE5, 0x19, 0xFF, 0x40, 0x0E, 0xCF, 0x19 };
	unsigned t = 0;

	far.made = 40;
	far.taken = 0;
	far.half = false;
	CHECK(m17_engine_tx_prepare(&far.e) && m17_engine_tx_go(&far.e));
	run(300);
	CHECK(hotspot_m17_carrier());
	out_count = 0;
	host(MMDVM_SET_FREQ, freq, sizeof(freq));
	CHECK(out_count == 2 && out[0].b[2] == MMDVM_M17_LOST && out[1].b[2] == MMDVM_ACK);
	m17_engine_tx_abort(&far.e);
	while (m17_engine_tx_state(&far.e) != AIR_TX_DONE && t++ < 10) {
		run(30);
	}
	m17_engine_tx_clear(&far.e);
	run(300);
	CHECK(prov[0].open && prov[0].opens == 2);	// the session opened again after the retune
}

// Test list 14 (as far as this version goes): DMR and M17 both enabled. DMR holds the radio in idle; SET_MODE 07
// hands it to M17 for a network call, SET_MODE 00 gives it back once the transmission is over. M17 data in idle also
// switches to M17
static void test_dmr_and_m17(void)
{
	uint8_t f[48];
	size_t n;
	const uint8_t *s;
	uint8_t dmr[34];

	start(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_M17);
	s = status(&n);
	CHECK(n == 14 && s[3] == (MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_M17) && s[8] > 0 && s[13] > 0);
	CHECK(!hotspot_m17_on() && m.started && !prov[0].open);

	set_mode(MMDVM_MODE_M17);
	CHECK(hotspot_m17_on() && !m.started && prov[0].open);
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_M17 && s[8] == 0 && s[13] > 0);
	memset(dmr, 0, sizeof(dmr));
	out_count = 0;
	host(MMDVM_DMR_DATA2, dmr, sizeof(dmr));
	CHECK(nak_for(MMDVM_DMR_DATA2, MMDVM_NAK_WRONG_MODE));

	make_lsf("N0CALL", TYPE_VOICE(0));
	m17_lsf_put(f, lsf);
	m17_frame_to_modem(MMDVM_M17_LINK_SETUP, f);
	stream(0, true, f);
	m17_frame_to_modem(MMDVM_M17_STREAM, f);
	m17_eot_put(f);
	m17_frame_to_modem(MMDVM_M17_EOT, f);
	set_mode(MMDVM_MODE_IDLE);	// too early: what is queued is dropped, the air ends cleanly
	run(600);
	CHECK(!hotspot_m17_on() && m.started && !prov[0].open && m.starts == 2);
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_IDLE && s[8] > 0 && !(s[5] & MMDVM_STATUS_TX));

	// Network call again, its frames left to go out before SET_MODE 00
	set_mode(MMDVM_MODE_M17);
	make_lsf("N0CALL", TYPE_VOICE(0));
	m17_lsf_put(f, lsf);
	m17_frame_to_modem(MMDVM_M17_LINK_SETUP, f);
	for (unsigned k = 0; k < 6; k++) {
		stream(k, k == 5, f);
		m17_frame_to_modem(MMDVM_M17_STREAM, f);
		run(40);
	}
	m17_eot_put(f);
	m17_frame_to_modem(MMDVM_M17_EOT, f);
	run(600);
	CHECK(far.starts >= 1 && far.nvoice == 6);
	set_mode(MMDVM_MODE_IDLE);
	run(20);
	CHECK(!hotspot_m17_on() && m.started && m.starts == 3);

	// M17 data in idle: to M17 as the reference modems do
	out_count = 0;
	m17_lsf_put(f, lsf);
	m17_frame_to_modem(MMDVM_M17_LINK_SETUP, f);
	CHECK(out_count == 0 && hotspot_m17_on());
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_M17);

	// DMR mode (02) refuses M17 data
	set_mode(MMDVM_MODE_IDLE);
	run(800);
	set_mode(MMDVM_MODE_DMR);
	run(20);
	out_count = 0;
	m17_frame_to_modem(MMDVM_M17_STREAM, f);
	CHECK(nak_for(MMDVM_M17_STREAM, MMDVM_NAK_WRONG_MODE) && !hotspot_m17_on());
}

// Review of #297. M17 data in idle while DMR is still on air gets NAK 2 and leaves the state idle (it switches to M17
// only once a frame is taken). While M17 holds the radio the stopped DMR modem is left alone (SET_FREQ, SET_CONFIG),
// and a split role can't start: 0xD6 gets NAK 2, so no split TX role hands DMR frames to the stopped modem
// (docs/spec/hotspot-air.md 4). Once the radio is given back, 0xD6 is the split extension's again
static void test_hold_rules(void)
{
	static const uint8_t freq[14] = { 0x00, 0x50, 0x2E, 0xE5, 0x19, 0x50, 0x2E, 0xE5, 0x19, 0x00, 0x40, 0x0E, 0xCF, 0x19 };
	uint8_t f[48];
	size_t n;
	const uint8_t *s;

	start(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_M17);
	make_lsf("N0CALL", TYPE_VOICE(0));
	m17_lsf_put(f, lsf);
	m.busy = true;
	out_count = 0;
	m17_frame_to_modem(MMDVM_M17_LINK_SETUP, f);
	CHECK(nak_for(MMDVM_M17_LINK_SETUP, MMDVM_NAK_WRONG_MODE) && !hotspot_m17_on() && m.started);
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_IDLE);
	m.busy = false;
	out_count = 0;
	m17_frame_to_modem(MMDVM_M17_LINK_SETUP, f);
	CHECK(out_count == 0 && hotspot_m17_on() && !m.started);
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_M17);

	m.stopped_calls = 0;
	host(MMDVM_SET_FREQ, freq, sizeof(freq));
	set_config(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_M17, 5);
	run(20);
	CHECK(m.stopped_calls == 0);
#if CONFIG_HOTSPOT_SPLIT
	const uint8_t role[4] = { SPLIT_SUB_SET_ROLE, SPLIT_ROLE_TX, 10, 50 };

	set_mode(MMDVM_MODE_M17);
	CHECK(hotspot_m17_on());
	out_count = 0;
	host(MMDVM_RFOUNDRY_SPLIT, role, sizeof(role));
	CHECK(nak_for(MMDVM_RFOUNDRY_SPLIT, MMDVM_NAK_WRONG_MODE) && hotspot_m17_on());
	out_count = 0;
	host(MMDVM_RFOUNDRY_SPLIT, (const uint8_t[]){ SPLIT_SUB_INFO }, 1);
	CHECK(nak_for(MMDVM_RFOUNDRY_SPLIT, MMDVM_NAK_WRONG_MODE));
	set_mode(MMDVM_MODE_IDLE);
	run(600);
	CHECK(!hotspot_m17_on() && m.started);
	out_count = 0;
	host(MMDVM_RFOUNDRY_SPLIT, (const uint8_t[]){ SPLIT_SUB_INFO }, 1);
	CHECK(count_out(MMDVM_RFOUNDRY_SPLIT) == 1 && !nak_for(MMDVM_RFOUNDRY_SPLIT, MMDVM_NAK_WRONG_MODE));
#endif
	CHECK(m.stopped_calls == 0);
}

// The receiver on an idle channel. On the radio, noise matched the packet (and stream) pattern from search and went up
// as 47 and two flywheel frames, about 50 times a minute. Now: two minutes of uniform noise send nothing up. A minute
// of outer-only noise, the worst case (every sync pattern is outer symbols only: an 8-symbol one turns up once in 256
// symbols, and a stream sync is tried several hundred times), sends up a few calls at most: a stream sync confirmed
// by chance one frame on (1 in 256 tries), the 16-symbol LSF pattern now and then (its CRC fails); never a packet
// frame. A real call heard through the noise still goes up as before
static void test_noise(void)
{
	hotspot_m17_stats_t st;
	uint8_t cmds[64], flags[64];

	start(MMDVM_MODE_BIT_M17);
	noise = NOISE_UNIFORM;
	run(120000);
	hotspot_m17_get_stats(&st);
	printf("hotspotM17 noise: uniform 120 s: %u frames up, %u late entries unconfirmed\n", (unsigned)st.air.rx_frames,
	       (unsigned)st.rx_unconfirmed);
	CHECK(out_count == 0 && st.air.rx_frames == 0 && st.air.rx_lost == 0 && st.air.rx_eot == 0 && st.rx_unconfirmed > 0);

	start(MMDVM_MODE_BIT_M17);
	noise = NOISE_OUTER;
	run(60000);
	hotspot_m17_get_stats(&st);
	printf("hotspotM17 noise: outer only 60 s: %u frames up, %u M17_LOST, %u late entries unconfirmed\n",
	       (unsigned)st.air.rx_frames, (unsigned)st.air.rx_lost, (unsigned)st.rx_unconfirmed);
	CHECK(st.rx_unconfirmed > 300 && st.air.rx_lost <= 12 && st.air.rx_frames <= 4 * st.air.rx_lost);
	// No packet frame; the odd chance LSF pattern (16 outer symbols, one may be off) fails its CRC: the screen keeps
	// no call
	hotspot_view_t v;

	hotspot_get_view(&v);
	CHECK(count_out(MMDVM_M17_PACKET) == 0 && count_out(MMDVM_M17_LINK_SETUP) <= 4);
	CHECK(st.lsf_ok == 0 && st.lsf_bad == (uint32_t)count_out(MMDVM_M17_LINK_SETUP) && !v.air_call);

	// A call from the far radio through the noise: 45, 46 per frame (sync flag 01), 49, as without it
	out_count = 0;
	far_call(25, 0);
	int n = uplink(cmds, flags, 64), first = -1;

	for (int k = 0; k < n && first < 0; k++) {
		first = cmds[k] == MMDVM_M17_LINK_SETUP ? k : -1;
	}
	CHECK(first >= 0 && flags[first] == 1);
	for (int k = first + 1; first >= 0 && k < n && cmds[k] != MMDVM_M17_EOT; k++) {
		CHECK(cmds[k] == MMDVM_M17_STREAM && flags[k] == 1);
	}
	CHECK(count_out(MMDVM_M17_EOT) == 1);
}

// Frames with the packet pattern and no LSF ahead of them send nothing up (a packet transmission starts with an LSF);
// a lone stream sync with noise behind it neither: no frame, no M17_LOST, one unconfirmed late entry
static void test_false_syncs(void)
{
	hotspot_m17_stats_t st;

	start(MMDVM_MODE_BIT_M17);
	noise = NOISE_UNIFORM;
	heard_n = 0;
	for (unsigned k = 0; k < 20; k++) {
		heard[heard_n++] = 0x75;
		heard[heard_n++] = 0xFF;
		for (unsigned i = 2; i < 48; i++) {
			heard[heard_n++] = noise_byte();
		}
	}
	run(1500);
	hotspot_m17_get_stats(&st);
	CHECK(out_count == 0 && st.air.rx_frames == 0);

	start(MMDVM_MODE_BIT_M17);
	run(100);
	heard_n = heard_at = 0;
	heard[heard_n++] = 0xFF;
	heard[heard_n++] = 0x5D;
	noise = NOISE_UNIFORM;
	noise_seed = 7;
	for (unsigned i = 2; i < 48 * 4; i++) {
		heard[heard_n++] = noise_byte();
	}
	noise = NOISE_OFF;
	uint32_t before = 0;

	hotspot_m17_get_stats(&st);
	before = st.rx_unconfirmed;
	run(1000);
	hotspot_m17_get_stats(&st);
	CHECK(out_count == 0 && st.air.rx_frames == 0 && st.air.rx_lost == 0 && st.rx_unconfirmed == before + 1);
	CHECK(!hotspot_m17_carrier());
}

// Late entry: the hotspot misses the start of the far radio's call (preamble and LSF). The first stream frame heard is
// held until the next one's sync confirms the lock, then both go up: 46 from the first, frame numbers in a row with
// none lost, then 49, never a 45 or a 48. The screen keeps the last call (late entry doesn't decode the LSF)
static void test_late_entry(void)
{
	uint8_t cmds[64], flags[64];
	hotspot_m17_stats_t st;

	start(MMDVM_MODE_BIT_M17);
	deaf = 4;			// 120 ms: the preamble, the LSF and the start of the first stream frame
	out_count = 0;
	far_call(25, 0);
	int n = uplink(cmds, flags, 64);
	int prev = -1, nstream = 0;

	CHECK(n >= 20 && cmds[0] == MMDVM_M17_STREAM && flags[0] == 1 && cmds[n - 1] == MMDVM_M17_EOT);
	CHECK(count_out(MMDVM_M17_LINK_SETUP) == 0 && count_out(MMDVM_M17_LOST) == 0);
	for (int i = 0; i < out_count; i++) {
		if (out[i].b[2] == MMDVM_M17_STREAM && out[i].len == 52) {
			m17_fec_work_t w;
			stream_fields_t s;

			stream_decode(out[i].b + 4, &w, &s);
			CHECK(s.lich_ok && s.errs == 0);
			CHECK(prev < 0 || (int)(s.fn & 0x7FFFu) == prev + 1);
			prev = (int)(s.fn & 0x7FFFu);
			nstream++;
		}
	}
	CHECK(nstream == n - 1 && prev >= 24);
	hotspot_m17_get_stats(&st);
	CHECK(st.lsf_ok == 0 && st.rx_unconfirmed == 0);
	hotspot_view_t v;

	hotspot_get_view(&v);
	CHECK(v.air && !v.air_call);
}

// The hotspot screen's view (hotspot_view_t) while M17 holds the radio: no call until an LSF is decoded; a network
// call from the LSF the host wrote (the recorded one: OH6HL to OH6HL, CAN 0), decoded at the next poll and not as the
// frame is taken; an RF call from its LSF as it goes up (N0CALL to ALL on the far radio's CAN 7), once per call;
// receiving while the far radio talks; an LSF that fails its CRC leaves the last call; back to DMR, DMR's view
static void test_screen(void)
{
	hotspot_view_t v;
	hotspot_m17_stats_t st;
	uint8_t f[48];

	start(MMDVM_MODE_BIT_M17);
	hotspot_get_view(&v);
	CHECK(v.running && v.air && !v.air_call && !v.transmitting && !v.receiving);

	set_mode(MMDVM_MODE_M17);
	m17_frame_to_modem(trace[0].cmd, trace[0].f);
	hotspot_get_view(&v);
	CHECK(!v.air_call);
	run(5);
	hotspot_get_view(&v);
	CHECK(v.air_call && v.air_from_net && v.air_code == 0);
	CHECK(strcmp(v.air_src, "OH6HL") == 0 && strcmp(v.air_dst, "OH6HL") == 0);
	CHECK(v.transmitting && !v.receiving);
	for (unsigned k = 1; k < 7; k++) {
		m17_frame_to_modem(trace[k].cmd, trace[k].f);
		run(40);
	}
	m17_eot_put(f);
	m17_frame_to_modem(MMDVM_M17_EOT, f);
	run(500);
	hotspot_get_view(&v);
	hotspot_m17_get_stats(&st);
	CHECK(!v.transmitting && st.lsf_ok == 1 && st.lsf_bad == 0);

	m17_engine_cfg_t cfg = far_cfg(7);

	m17_engine_set(&far.e, &cfg);
	far_call(20, 0);
	hotspot_get_view(&v);
	hotspot_m17_get_stats(&st);
	CHECK(v.air_call && !v.air_from_net && v.air_code == 7);
	CHECK(strcmp(v.air_src, "N0CALL") == 0 && strcmp(v.air_dst, "@ALL") == 0);
	CHECK(st.lsf_ok == 2 && st.lsf_bad == 0 && !v.receiving);

	// Receiving while a call is heard (its LSF is the third decoded)
	unsigned t = 0;

	far.made = 40;
	far.taken = 0;
	far.half = false;
	CHECK(m17_engine_tx_prepare(&far.e) && m17_engine_tx_go(&far.e));
	run(300);
	hotspot_get_view(&v);
	hotspot_m17_get_stats(&st);
	CHECK(v.receiving && !v.transmitting && st.lsf_ok == 3);
	m17_engine_tx_abort(&far.e);
	while (m17_engine_tx_state(&far.e) != AIR_TX_DONE && t++ < 10) {
		run(30);
	}
	m17_engine_tx_clear(&far.e);
	run(300);
	hotspot_get_view(&v);
	CHECK(!v.receiving);

	// A host LSF too damaged for the Viterbi decoder: counted, the last call stays (the frame still goes out)
	memcpy(f, trace[0].f, sizeof(f));
	for (unsigned i = 2; i < sizeof(f); i += 2) {
		f[i] ^= 0xFF;
	}
	m17_frame_to_modem(MMDVM_M17_LINK_SETUP, f);
	run(5);
	hotspot_get_view(&v);
	hotspot_m17_get_stats(&st);
	CHECK(st.lsf_bad == 1 && st.lsf_ok == 3 && strcmp(v.air_src, "N0CALL") == 0 && v.air_code == 7);
	m17_eot_put(f);
	m17_frame_to_modem(MMDVM_M17_EOT, f);
	run(500);

	// DMR alone again: the screen shows the DMR hotspot
	set_config(MMDVM_MODE_BIT_DMR, 5);
	run(20);
	hotspot_get_view(&v);
	CHECK(!hotspot_m17_on() && !v.air && v.running);
}

// The host goes away while M17 holds the radio: the session closes and the radio core gets the radio back
// The transmit guard (docs/spec/mmdvm-protocol.md 2.15) holds the raw air modes too: a network stream longer than
// max_key_s is cut off; in the cool-down M17 frames get NAK 2, the M17 space is 0 and nothing keys up, but the mode
// still gives the radio back to DMR (SET_MODE idle); after it the space is back
static void test_guard(void)
{
	uint8_t f[48];
	size_t n;
	const uint8_t *s;
	hotspot_stats_t st;
	hotspot_view_t v;
	unsigned k = 0;

	start(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_M17);
	hotspot_set_guard(0, 2, 1, 100, 0);		// 2 s a key-up, 1 s to cool down, no duty limit
	set_mode(MMDVM_MODE_M17);
	make_lsf("N0CALL", TYPE_VOICE(0));
	m17_lsf_put(f, lsf);
	m17_frame_to_modem(MMDVM_M17_LINK_SETUP, f);
	for (; k < 100; k++) {				// 40 ms a frame: 4 s, if nothing stops it
		stream(k, false, f);
		m17_frame_to_modem(MMDVM_M17_STREAM, f);
		run(40);
		hotspot_get_stats(&st);
		if (st.guard_trips > 0) {
			break;
		}
	}
	hotspot_get_view(&v);
	CHECK(st.guard_trips == 1 && v.cooling && k >= 45 && k <= 56);
	run(100);
	s = status(&n);
	CHECK(s[13] == 0 && !(s[5] & MMDVM_STATUS_TX) && !prov[0].on);
	out_count = 0;
	stream(k + 1, false, f);
	m17_frame_to_modem(MMDVM_M17_STREAM, f);
	CHECK(nak_for(MMDVM_M17_STREAM, MMDVM_NAK_WRONG_MODE));
	uint32_t keyups = prov[0].keyups;

	run(300);
	CHECK(prov[0].keyups == keyups);		// nothing keys up in the cool-down
	set_mode(MMDVM_MODE_IDLE);
	run(100);
	CHECK(!hotspot_m17_on() && m.started);		// the radio back to DMR, in the cool-down too
	run(700);
	hotspot_get_view(&v);
	s = status(&n);
	CHECK(!v.cooling && s[13] > 0);
	hotspot_set_guard(0, 0, 0, 0, 0);
}

static void test_end(void)
{
	start(MMDVM_MODE_BIT_M17);
	CHECK(hotspot_m17_on() && prov[0].open);
	leaves = 0;
	mmdvm_end();
	CHECK(!hotspot_m17_on() && !prov[0].open && leaves == 1 && !hotspot_running());
	// A new session starts on DMR and takes the radio for M17 again
	start(MMDVM_MODE_BIT_M17);
	CHECK(hotspot_m17_on() && prov[0].open && hotspot_running());
}

int main(void)
{
	test_trace_frames();
	test_setup();
	test_net_call();
	test_trace_call();
	test_full();
	test_dry();
	test_packet();
	test_uplink();
	test_dmr_and_m17();
	test_hold_rules();
	test_noise();
	test_false_syncs();
	test_late_entry();
	test_screen();
	test_guard();
	test_end();
	test_host_raw_frame_fuzz();
	if (failures == 0) {
		printf("hotspotM17Test: all passed\n");
	}
	return failures != 0;
}
