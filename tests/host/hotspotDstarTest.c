// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Host test of the MMDVM hotspot's D-STAR mode (core/hotspot/hotspotDstar.c, docs/spec/hotspot-dstar.md) through
// mmdvm.c and hotspot.c, on two made-up air interface providers whose transmit queues feed each other's receivers
// 30 ms at a time: the hotspot on one, a D-STAR radio on the other (core/dstar's engine, which codes and decodes the
// header itself; the hotspot's code is its own). The host writes what MMDVMHost writes: a header's 41 bytes, voice
// frames of 12 bytes (frame 0 with the data sync) and an EOT.
#include <stdio.h>
#include <string.h>
#include "hotspot/mmdvm.h"
#include "hotspot/hotspot.h"
#include "hotspot/hotspotDstar.h"
#ifdef HSDS_REAL_SFR
#include "hotspot/hotspotSfr.h"
#endif
#include "dstar/dstar.h"
#include "dstar/dstar_engine.h"
#include "air/air_syms.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// ---- Frames from the radio to the host ----
#define MAX_OUT 600
static struct { uint8_t b[MMDVM_FRAME_MAX]; size_t len; } out[MAX_OUT];
static int out_count;

static void io_write(const uint8_t *buf, size_t len)
{
	if (out_count < MAX_OUT && len <= MMDVM_FRAME_MAX) {
		memcpy(out[out_count].b, buf, len);
		out[out_count].len = len;
		out_count++;
	}
}
static const mmdvm_io_t io = { .write = io_write, .description = "RadioFoundry Test 0123abcd" };

static bool nak_for(uint8_t cmd, uint8_t reason)
{
	for (int i = 0; i < out_count; i++) {
		if (out[i].b[2] == MMDVM_NAK && out[i].b[3] == cmd && out[i].b[4] == reason) {
			return true;
		}
	}
	return false;
}

static bool answered(uint8_t cmd)
{
	for (int i = 0; i < out_count; i++) {
		if ((out[i].b[2] == MMDVM_NAK || out[i].b[2] == MMDVM_ACK) && out[i].b[3] == cmd) {
			return true;
		}
	}
	return false;
}

static bool ack_for(uint8_t cmd)
{
	for (int i = 0; i < out_count; i++) {
		if (out[i].b[2] == MMDVM_ACK && out[i].b[3] == cmd) {
			return true;
		}
	}
	return false;
}

// ---- Fake DMR modem and radio core (the DMR side only has to start and stop) ----

static struct { int starts, stops; bool started, busy; } m;

static bool f_start(const dmr_config_t *cfg, dmr_event_cb_t cb, void *ctx) { m.starts++; m.started = true; return true; }
static void f_stop(void) { m.stops++; m.started = false; }
static void f_configure(const dmr_config_t *cfg) { }
static void f_rx_restart(void) { }
static void f_rx_lock_slot(int8_t ts) { }
static bool f_tx_begin(dmr_timing_t t, int8_t ts, dmr_access_t a) { return true; }
static bool f_tx_queue(const dmr_tx_burst_t *b) { return true; }
static uint8_t f_tx_queue_space(void) { return 8; }
static void f_tx_end(void) { }
static void f_tx_abort(void) { }
static void f_set_embedded_lc(const uint8_t lc[9]) { }
static void f_set_cc_filter(int8_t cc) { }
static bool f_is_transmitting(void) { return m.busy; }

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

#define RX_CHUNK	144		// 30 ms of air at 4800 symbols/s
#define TX_CHUNK_MAX	288		// a rate-doubled provider's 30 ms: each symbol twice
#define DEPTH		4
#define CAPTURE		(120 * 400)
typedef struct {
	air_event_cb_t cb;
	void *ctx;
	bool open, on, begun_ev;
	bool doubled;			// sends each symbol twice (AIR_FIT_RATE_DOUBLED): what is heard is every other one
	air_tx_chunk_t q[DEPTH];
	uint8_t qn, least_qn;		// least_qn: the fewest chunks left queued after a step while keyed
	uint32_t now_us, underruns, opens;
	uint8_t cap[CAPTURE];		// what it put on air, at the air's rate
	uint32_t cap_n;
	uint32_t keyups, unkeys;
	uint32_t dev;			// the outer deviation of the profile it was opened with
} prov_t;
static prov_t prov[2];

// What the hotspot's receiver hears while nobody transmits: steady +1, or noise (NOISE_UNIFORM: any symbol;
// NOISE_OUTER: +3 and -3 only, as clipped receiver noise slices). deaf: chunks of the far radio's transmission the
// hotspot misses (late entry)
enum { NOISE_OFF, NOISE_UNIFORM, NOISE_OUTER };
static uint8_t noise;
static uint32_t noise_seed = 1;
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
		b = (uint8_t)((b << 2) | (((noise_seed >> k) & 1) ? 3 : 1));
	}
	return b;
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
	int8_t soft[TX_CHUNK_MAX];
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

// 30 ms of air
static void step(uint8_t i)
{
	prov_t *p = &prov[i], *far = &prov[i ^ 1];

	p->now_us += 30000;
	if (!p->on) {
		if (!far->on) {
			uint8_t c[RX_CHUNK / 4];

			for (int k = 0; k < RX_CHUNK / 4; k++) {
				c[k] = noise != NOISE_OFF ? noise_byte() : 0;
			}
			deliver(p, c, RX_CHUNK);
		}
		return;
	}
	if (!p->begun_ev) {
		p->begun_ev = true;
		p->keyups++;
		ev(p, AIR_EV_TX_STARTED, NULL);
	}
	if (!p->qn) {
		uint8_t idle[RX_CHUNK / 4];

		memset(idle, 0x77, sizeof(idle));
		p->underruns++;
		capture(p, idle, RX_CHUNK);
		deliver(far, idle, RX_CHUNK);
		ev(p, AIR_EV_TX_UNDERRUN, NULL);
		return;
	}
	air_tx_chunk_t c = p->q[0];
	uint8_t heard[TX_CHUNK_MAX / 4];
	uint16_t n = c.nsyms;

	memmove(p->q, p->q + 1, (size_t)(--p->qn) * sizeof(c));
	if (p->doubled) {
		memset(heard, 0, sizeof(heard));
		n = (uint16_t)(c.nsyms / 2);
		for (uint16_t k = 0; k < n; k++) {
			CHECK(air_sym_get(c.syms, (uint16_t)(2 * k)) == air_sym_get(c.syms, (uint16_t)(2 * k + 1)));
			air_sym_put(heard, k, air_sym_get(c.syms, (uint16_t)(2 * k)));
		}
	} else {
		memcpy(heard, c.syms, (size_t)(n + 3) / 4);
	}
	capture(p, heard, n);
	if (i == 1 && deaf > 0) {
		deaf--;
		memset(heard, 0, sizeof(heard));
	}
	deliver(far, heard, n);
	if (c.flags & AIR_TX_LAST) {
		p->on = false;
		p->unkeys++;
		ev(p, AIR_EV_TX_DONE, NULL);
	} else {
		if (p->qn < p->least_qn) {
			p->least_qn = p->qn;	// what was left on air before the feed tops the queue up
		}
		ev(p, AIR_EV_TX_SPACE, NULL);
	}
}

static uint32_t p_fit(uint8_t i, const air_profile_t *pr)
{
	if (pr->sym_rate != 4800) {
		return 0;
	}
	return AIR_FIT_RX | AIR_FIT_TX | AIR_FIT_SOFT | (prov[i].doubled ? AIR_FIT_RATE_DOUBLED : 0);
}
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
static bool p_begin(uint8_t i)
{
	if (!prov[i].qn) {
		return false;
	}
	prov[i].on = true;
	prov[i].begun_ev = false;
	prov[i].least_qn = DEPTH;
	return true;
}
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
	static uint32_t fit##i(const air_profile_t *pr) { return p_fit(i, pr); } \
	static bool open##i(const air_profile_t *pr, air_event_cb_t cb, void *ctx) { prov[i].dev = pr->dev_outer_hz; return p_open(i, cb, ctx); } \
	static void close##i(void) { p_close(i); } \
	static void restart##i(void) { } \
	static bool begin##i(void) { return p_begin(i); } \
	static bool queue##i(const air_tx_chunk_t *c) { return p_queue(i, c); } \
	static uint8_t space##i(void) { return (uint8_t)(DEPTH - prov[i].qn); } \
	static void end##i(void) { p_end(i); } \
	static void abort##i(void) { p_abort(i); } \
	static uint32_t now##i(void) { return prov[i].now_us; } \
	static hal_air_t air##i = { fit##i, open##i, close##i, restart##i, begin##i, queue##i, space##i, end##i, \
				    abort##i, now##i, NULL, NULL, NULL, NULL, RX_CHUNK, DEPTH, 60, 100 };
PROVIDER(0)
PROVIDER(1)

// ---- The memory the header's coding borrows (the vocoder's lend on a radio) ----

static uint8_t lend_buf[4096];
static size_t lend_len = sizeof(lend_buf);
static unsigned lend_calls;	// on a radio each lend() drops the DMR codec's state: only as a session opens
static void *t_mem(size_t *len)
{
	lend_calls++;
	*len = lend_len;
	return lend_len ? lend_buf : NULL;
}

static unsigned session_tries(void)
{
	hotspot_air_stats_t st;

	hotspot_air_get_stats(&st);
	return (unsigned)(st.opens + st.open_fails);
}

// ---- Voice frames, call signs ----

// Voice frame k: 9 bytes no other k makes, never silence
static void voice_of(unsigned k, uint8_t v[DSTAR_VOICE_BYTES])
{
	for (unsigned i = 0; i < DSTAR_VOICE_BYTES; i++) {
		v[i] = (uint8_t)(k * 31u + i * 7u + 1u);
	}
	v[0] = (uint8_t)k;
	v[1] = (uint8_t)(k >> 8);
	v[8] = 0xA5;
}

static void cs(uint8_t *field, const char *s, unsigned n)
{
	memset(field, ' ', n);
	memcpy(field, s, strlen(s) < n ? strlen(s) : n);
}

static void header(dstar_header_t *h, const char *my, const char *ur)
{
	memset(h, 0, sizeof(*h));
	cs(h->my, my, DSTAR_CALL_CHARS);
	cs(h->ur, ur, DSTAR_CALL_CHARS);
	cs(h->rpt1, "DIRECT", DSTAR_CALL_CHARS);
	cs(h->rpt2, "DIRECT", DSTAR_CALL_CHARS);
	cs(h->suffix, "TEST", DSTAR_SUFFIX_CHARS);
}

// ---- The far radio: core/dstar's engine ----

#define FAR_CALL	"N1FAR"
#define VMAX		400

static struct {
	dstar_engine_t e;
	unsigned starts, ends;
	dstar_call_t call;
	uint8_t heard[VMAX][DSTAR_VOICE_BYTES];
	unsigned nheard;
	unsigned made, taken;
} far;

static void h_start(const dstar_call_t *c, void *ctx) { far.starts++; far.call = *c; }
static void h_update(const dstar_call_t *c, void *ctx) { far.call = *c; }
static void h_end(void *ctx) { far.ends++; }
static void h_voice(const uint8_t v[DSTAR_VOICE_BYTES], bool first, void *ctx)
{
	if (far.nheard < VMAX) {
		memcpy(far.heard[far.nheard++], v, DSTAR_VOICE_BYTES);
	}
}
static bool h_tx(uint8_t v[DSTAR_VOICE_BYTES], void *ctx)
{
	if (far.taken == far.made) {
		return false;
	}
	voice_of(1u + far.taken++, v);
	return true;
}
static const dstar_engine_hooks_t hooks = { h_start, h_update, h_voice, h_end, NULL, h_tx };

static void far_begin(void)
{
	memset(&far, 0, sizeof(far));
	CHECK(dstar_engine_begin(&far.e, &air1, &hooks, NULL));
}

// The voice frames the far radio heard are 1..n in order, silence aside; returns how many
static unsigned heard_in_order(unsigned n)
{
	unsigned k = 0;

	for (unsigned i = 0; i < far.nheard; i++) {
		uint8_t want[DSTAR_VOICE_BYTES];

		if (memcmp(far.heard[i], dstar_silence, DSTAR_VOICE_BYTES) == 0) {
			continue;
		}
		voice_of(k + 1, want);
		if (memcmp(far.heard[i], want, DSTAR_VOICE_BYTES) != 0) {
			return k;
		}
		k++;
	}
	return k;
}

static uint32_t now = 1000;
static uint32_t air_ms;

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

static void set_mode(uint8_t mode)
{
	host(MMDVM_SET_MODE, &mode, 1);
}

static const uint8_t *status(size_t *len)
{
	int before = out_count;

	host(MMDVM_GET_STATUS, NULL, 0);
	CHECK(out_count == before + 1 && out[before].b[2] == MMDVM_GET_STATUS);
	*len = out[before].len;
	return out[before].b;
}

static void set_config(uint8_t modes, uint8_t hang)
{
	uint8_t p[23] = { 0x80, modes, 0x0A, 0x00, 0x80, 0x80, 0x01, 0x00, 0x80, 0x80, 0x80, 0x80,
			  0x80, 0x80, 0x80, 0x80, 0x04, 0x80, 0x80, 0x05, 0x05, 0x80, hang };	// simplex

	host(MMDVM_SET_CONFIG, p, sizeof(p));
}

static void start(uint8_t modes)
{
	static const uint8_t freq[14] = { 0x00, 0x50, 0x2E, 0xE5, 0x19, 0x50, 0x2E, 0xE5, 0x19, 0x00, 0x40, 0x0E, 0xCF, 0x19 };

	CHECK(lend_calls == session_tries());	// the test before: every lend was a session opening
	mmdvm_end();
	memset(prov, 0, sizeof(prov));
	noise = NOISE_OFF;
	deaf = 0;
	memset(&m, 0, sizeof(m));
	hotspot_init(&fake_modem, mmdvm_send);
	hotspot_set_radio(&radio_ops);
	mmdvm_init(&io);
	hotspot_dstar_init(&air0, mmdvm_send, t_mem, lend_len);
	lend_calls = 0;			// counted from here, as the layer's session counters
	far_begin();
	out_count = 0;
	host(MMDVM_GET_VERSION, NULL, 0);
	host(MMDVM_SET_FREQ, freq, sizeof(freq));
	set_config(modes, 5);
	set_mode(MMDVM_MODE_IDLE);
	run(50);
	out_count = 0;
}

// ---- A network call as MMDVMHost writes it ----

#define MAX_FRAMES 300
static uint8_t net_hdr[DSTAR_HDR_FCS_BYTES];
static uint8_t net_frames[MAX_FRAMES][DSTAR_FRAME_BYTES];

// The header from my to ur, and n voice frames (voice k+1, the header in the slow data, frame 0 of each superframe
// with the data sync)
static void make_call(const char *my, const char *ur, unsigned n)
{
	dstar_header_t h;

	header(&h, my, ur);
	dstar_header_pack(&h, net_hdr);
	for (unsigned k = 0; k < n && k < MAX_FRAMES; k++) {
		uint8_t v[DSTAR_VOICE_BYTES], slow[DSTAR_SLOW_BYTES] = { 0x66, 0x66, 0x66 };
		unsigned seq = k % DSTAR_FRAMES;

		voice_of(k + 1, v);
		if (seq != 0) {
			dstar_slow_header(net_hdr, seq, slow);
		}
		dstar_frame_encode(net_frames[k], v, slow, seq);
	}
}

static void w_hdr(void) { host(MMDVM_DSTAR_HEADER, net_hdr, DSTAR_HDR_FCS_BYTES); }
static void w_frame(unsigned k) { host(MMDVM_DSTAR_DATA, net_frames[k], DSTAR_FRAME_BYTES); }
static void w_eot(void) { host(MMDVM_DSTAR_EOT, NULL, 0); }

// The far radio sends a call of nv voice frames; abort_after: periods (30 ms) until the carrier is cut (0 never)
static void far_call(const char *my, unsigned nv, unsigned abort_after)
{
	dstar_header_t h;
	unsigned t = 0;

	header(&h, my, "CQCQCQ");
	far.made = 3;
	far.taken = 0;
	CHECK(dstar_engine_tx_prepare(&far.e, &h, NULL) && dstar_engine_tx_go(&far.e));
	while (dstar_engine_tx_state(&far.e) != AIR_TX_DONE && t < 3000) {
		if (far.made < nv) {
			far.made += 1u + (t & 1u);
		}
		if (far.made >= nv && far.taken >= nv) {
			dstar_engine_tx_stop(&far.e);
		}
		run(30);
		t++;
		if (abort_after && t == abort_after) {
			dstar_engine_tx_abort(&far.e);
		}
	}
	dstar_engine_tx_clear(&far.e);
	run(600);
}

// The uplink in order: H (header), D (data), S (data with the sync), E (EOT), L (lost)
static int uplink(char *kinds, int max)
{
	int n = 0;

	for (int i = 0; i < out_count && n < max - 1; i++) {
		const uint8_t *b = out[i].b;

		if (b[2] == MMDVM_DSTAR_HEADER) {
			CHECK(out[i].len == 3 + DSTAR_HDR_FCS_BYTES || out[i].len == 3 + DSTAR_HDR_FCS_BYTES + 2);
			kinds[n++] = 'H';
		} else if (b[2] == MMDVM_DSTAR_DATA) {
			bool s = b[3 + 9] == 0x55 && b[3 + 10] == 0x2D && b[3 + 11] == 0x16;

			CHECK(out[i].len == 3 + DSTAR_FRAME_BYTES || (s && out[i].len == 3 + DSTAR_FRAME_BYTES + 2));
			kinds[n++] = s ? 'S' : 'D';
		} else if (b[2] == MMDVM_DSTAR_EOT) {
			CHECK(out[i].len == 3);
			kinds[n++] = 'E';
		} else if (b[2] == MMDVM_DSTAR_LOST) {
			CHECK(out[i].len == 3);
			kinds[n++] = 'L';
		}
	}
	kinds[n] = '\0';
	return n;
}

// The voice frames up, silence aside, are 1..n in order: returns how many in order
static unsigned up_voice_in_order(void)
{
	unsigned k = 0;

	for (int i = 0; i < out_count; i++) {
		uint8_t want[DSTAR_VOICE_BYTES];

		if (out[i].b[2] != MMDVM_DSTAR_DATA || memcmp(out[i].b + 3, dstar_silence, DSTAR_VOICE_BYTES) == 0) {
			continue;
		}
		voice_of(k + 1, want);
		if (memcmp(out[i].b + 3, want, DSTAR_VOICE_BYTES) != 0) {
			break;
		}
		k++;
	}
	return k;
}

static int count_kind(const char *k, char c)
{
	int n = 0;

	for (; *k; k++) {
		n += *k == c;
	}
	return n;
}

// Symbol i of what the hotspot sent (air_sym_get's index is 16 bits; the capture is longer)
static uint8_t cap_sym(uint32_t i)
{
	return (uint8_t)((prov[0].cap[i >> 2] >> (6 - 2 * (i & 3))) & 3);
}

// Where the hotspot's header pattern starts on air (the 24 symbols of the profile's), from symbol `from`; -1: none
static int32_t find_hdr(uint32_t from)
{
	const air_sync_t *p = &hotspot_dstar_air_mode->profile.sync[DSTAR_SID_HDR];

	for (uint32_t i = from; i + p->nsyms <= prov[0].cap_n * 4; i++) {
		uint16_t k = 0;

		while (k < p->nsyms && cap_sym(i + k) == air_sym_get(p->syms, k)) {
			k++;
		}
		if (k == p->nsyms) {
			return (int32_t)i;
		}
	}
	return -1;
}

// ---- Tests ----

// SET_CONFIG with D-Star (01) is ACKed; the status stays 13 bytes with D-Star's space at frame offset 6; SET_MODE 01
// ACKed. DMR alone: SET_MODE 01 refused, D-Star data with 2. Wrong lengths: NAK 4. No lent memory: no D-Star
static void test_setup(void)
{
	size_t n;
	const uint8_t *s;

	start(MMDVM_MODE_BIT_DSTAR);
	out_count = 0;
	set_config(MMDVM_MODE_BIT_DSTAR, 5);
	CHECK(out_count == 1 && ack_for(MMDVM_SET_CONFIG));
	run(20);
	s = status(&n);
	CHECK(n == 13 && s[3] == MMDVM_MODE_BIT_DSTAR && s[4] == MMDVM_MODE_IDLE);
	CHECK(s[6] == HOTSPOT_DSTAR_RING - HOTSPOT_AIR_SPACE_MARGIN && s[9] == 0 && s[11] == 0);
	CHECK(hotspot_dstar_on() && m.stops >= 1 && prov[0].open);
	out_count = 0;
	set_mode(MMDVM_MODE_DSTAR);
	CHECK(ack_for(MMDVM_SET_MODE));
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_DSTAR);
	set_mode(MMDVM_MODE_IDLE);
	// SET_CONFIG's state byte 01: ACK with D-Star enabled (C-6 without it: NAK 4, mmdvmTest)
	uint8_t c[23] = { 0x80, MMDVM_MODE_BIT_DSTAR, 0x0A, MMDVM_MODE_DSTAR, 0x80, 0x80, 0x01, 0x00, 0x80, 0x80, 0x80, 0x80,
			  0x80, 0x80, 0x80, 0x80, 0x04, 0x80, 0x80, 0x05, 0x05, 0x80, 5 };

	out_count = 0;
	host(MMDVM_SET_CONFIG, c, sizeof(c));
	CHECK(ack_for(MMDVM_SET_CONFIG));
	c[1] = MMDVM_MODE_BIT_DMR;
	out_count = 0;
	host(MMDVM_SET_CONFIG, c, sizeof(c));
	CHECK(nak_for(MMDVM_SET_CONFIG, MMDVM_NAK_INVALID));

	set_config(MMDVM_MODE_BIT_DMR, 5);
	run(20);
	out_count = 0;
	s = status(&n);
	CHECK(n == 13 && s[3] == MMDVM_MODE_BIT_DMR && s[6] == 0 && !hotspot_dstar_on() && m.started && !prov[0].open);
	set_mode(MMDVM_MODE_DSTAR);
	CHECK(nak_for(MMDVM_SET_MODE, MMDVM_NAK_INVALID));
	make_call("N0CALL", "CQCQCQ", 1);
	w_hdr();
	CHECK(nak_for(MMDVM_DSTAR_HEADER, MMDVM_NAK_WRONG_MODE));

	uint8_t p[48];

	start(MMDVM_MODE_BIT_DSTAR);
	memset(p, 0, sizeof(p));
	out_count = 0;
	host(MMDVM_DSTAR_HEADER, p, DSTAR_HDR_FCS_BYTES - 1);
	CHECK(nak_for(MMDVM_DSTAR_HEADER, MMDVM_NAK_INVALID));
	out_count = 0;
	host(MMDVM_DSTAR_HEADER, p, DSTAR_HDR_FCS_BYTES + 1);
	CHECK(nak_for(MMDVM_DSTAR_HEADER, MMDVM_NAK_INVALID));
	out_count = 0;
	host(MMDVM_DSTAR_DATA, p, DSTAR_FRAME_BYTES + 1);
	CHECK(nak_for(MMDVM_DSTAR_DATA, MMDVM_NAK_INVALID));
	out_count = 0;
	host(MMDVM_DSTAR_EOT, p, 1);
	CHECK(nak_for(MMDVM_DSTAR_EOT, MMDVM_NAK_INVALID));
	CHECK(prov[0].keyups == 0);

	// A board that lends no memory, or too little: the mode is not offered
	lend_len = 0;
	start(MMDVM_MODE_BIT_DSTAR);
	s = status(&n);
	CHECK(!hotspot_dstar_on() && !prov[0].open && s[6] == 0);
	out_count = 0;
	set_mode(MMDVM_MODE_DSTAR);
	CHECK(nak_for(MMDVM_SET_MODE, MMDVM_NAK_INVALID));
	lend_len = hotspot_dstar_mem_bytes() - 1;
	start(MMDVM_MODE_BIT_DSTAR);
	CHECK(!hotspot_dstar_on());
	lend_len = sizeof(lend_buf);
	CHECK(hotspot_dstar_mem_bytes() <= sizeof(lend_buf));
}

// A network call written a frame each 20 ms: on air the 1010 lead-in, the header (preamble, pattern, coded header),
// every frame in order, the end pattern; off right after it. The far radio hears the call: MY, UR, every voice frame
static void test_net_call(void)
{
	size_t n;
	const uint8_t *s;
	bool tx_all = true;
	hotspot_air_stats_t st;
	hotspot_dstar_stats_t d;
	const unsigned nf = 60;

	start(MMDVM_MODE_BIT_DSTAR);
	make_call("N0CALL", "CQCQCQ", nf);
	out_count = 0;
	w_hdr();
	CHECK(!answered(MMDVM_DSTAR_HEADER));
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_DSTAR && s[6] == HOTSPOT_DSTAR_RING - HOTSPOT_AIR_SPACE_MARGIN - HOTSPOT_DSTAR_HDR_SLOTS);
	for (unsigned k = 0; k < nf; k++) {
		w_frame(k);
		run(20);
		s = status(&n);
		tx_all = tx_all && (k < 3 || (s[5] & MMDVM_STATUS_TX));
	}
	w_eot();
	CHECK(tx_all && !answered(MMDVM_DSTAR_DATA) && !answered(MMDVM_DSTAR_EOT));
	run(1500);
	s = status(&n);
	CHECK(!(s[5] & MMDVM_STATUS_TX) && s[6] == HOTSPOT_DSTAR_RING - HOTSPOT_AIR_SPACE_MARGIN);
	CHECK(prov[0].keyups == 1 && prov[0].unkeys == 1 && prov[0].underruns == 0);
	hotspot_air_get_stats(&st);
	hotspot_dstar_get_stats(&d);
	CHECK(st.tx_fill == 0 && d.hdr_tx == 1);

	// The air: the 1010 lead-in up to the header's pattern, then the header, frames and the end pattern three times
	int32_t at = find_hdr(0);
	bool lead = at > 0;

	for (int32_t i = 0; lead && i < at; i++) {
		lead = cap_sym((uint32_t)i) == ((i & 1) ? 3u : 1u);
	}
	CHECK(lead && at >= 960 + 55);	// 200 ms, then the header's own preamble
	uint32_t total = (uint32_t)at + 24u + DSTAR_HDR_AIR_BITS + DSTAR_FRAME_BITS * nf + 3u * DSTAR_END_BITS;

	CHECK(prov[0].cap_n * 4 >= total - 3 && prov[0].cap_n * 4 <= total + RX_CHUNK);
	printf("hotspotDstar net call: header pattern at symbol %d, %u symbols on air for %u expected\n", (int)at,
	       (unsigned)prov[0].cap_n * 4, (unsigned)total);

	CHECK(far.starts == 1 && far.ends == 1 && !far.call.late && far.call.have_header);
	CHECK(memcmp(far.call.h.my, "N0CALL  ", 8) == 0 && memcmp(far.call.h.ur, "CQCQCQ  ", 8) == 0 &&
	      memcmp(far.call.h.suffix, "TEST", 4) == 0);
	CHECK(heard_in_order(nf) == nf);
}

// A host paced as MMDVMHost paces it (Modem.cpp): the status every 250 ms, a header only while the space is above 4
// (it takes four), a frame or EOT while above 1; frames from the network every 20 ms. One key-up, no fill, no gap
static void test_host_pacing(void)
{
	size_t n;
	const uint8_t *s;
	const unsigned nf = 200;
	unsigned arrived = 0, sent = 0;
	bool hdr = false, eot = false;
	uint8_t space = 0;
	hotspot_air_stats_t st;

	start(MMDVM_MODE_BIT_DSTAR);
	make_call("N0CALL", "CQCQCQ", nf);
	for (unsigned t = 0; t < 10000 && !eot; t += 5) {
		if (t % 20 == 0 && arrived < nf + 2) {
			arrived++;			// the header first, then the frames, then the EOT
		}
		if (t % 250 == 0) {
			s = status(&n);
			space = s[6];
		}
		if (!hdr && arrived > 0 && space > 4) {
			w_hdr();
			hdr = true;
			space -= 4;
		}
		while (hdr && space > 1 && sent < nf && sent + 1 < arrived) {
			w_frame(sent++);
			space--;
		}
		if (hdr && sent == nf && arrived == nf + 2 && space > 1) {
			w_eot();
			eot = true;
		}
		run(5);
	}
	run(1500);
	hotspot_air_get_stats(&st);
	printf("hotspotDstar host pacing: %u of %u frames sent, %u keyups, %u fill frames, %u underruns\n", sent, nf,
	       (unsigned)prov[0].keyups, (unsigned)st.tx_fill, (unsigned)prov[0].underruns);
	CHECK(sent == nf && eot && prov[0].keyups == 1 && prov[0].underruns == 0 && st.tx_fill == 0);
	CHECK(far.starts == 1 && far.ends == 1 && heard_in_order(nf) == nf);
}

// A transmission without its EOT (the host stopped mid-call): silence frames for the hang, then off
static void test_no_eot(void)
{
	hotspot_air_stats_t st;

	start(MMDVM_MODE_BIT_DSTAR);
	make_call("N0CALL", "CQCQCQ", 30);
	w_hdr();
	for (unsigned k = 0; k < 30; k++) {
		w_frame(k);
		run(20);
	}
	run(4000);
	hotspot_air_get_stats(&st);
	CHECK(prov[0].keyups == 1 && prov[0].unkeys == 1 && st.tx_fill == HOTSPOT_DSTAR_HANG_FRAMES);
	CHECK(heard_in_order(30) == 30 && far.starts == 1);
}

// A call from the far radio goes up: its header (decoded, FCS held) with MY, then every frame, frame 0 of each
// superframe with the data sync as the pattern, the voice as sent, then EOT at the end pattern
static void test_uplink(void)
{
	char k[600];
	hotspot_dstar_stats_t d;
	int hi = -1;

	start(MMDVM_MODE_BIT_DSTAR);
	out_count = 0;
	far_call(FAR_CALL, 100, 0);
	int n = uplink(k, sizeof(k));

	printf("hotspotDstar uplink: %d frames up, %d with the sync\n", n, count_kind(k, 'S'));
	CHECK(n >= 102 && k[0] == 'H' && k[1] == 'S' && k[n - 1] == 'E' && count_kind(k, 'L') == 0);
	CHECK(count_kind(k, 'H') == 1 && count_kind(k, 'E') == 1);
	for (int i = 1; i < n - 1; i++) {
		CHECK(k[i] == ((i - 1) % DSTAR_FRAMES == 0 ? 'S' : 'D'));
	}
	CHECK(up_voice_in_order() == 100);
	for (int i = 0; i < out_count; i++) {
		if (out[i].b[2] == MMDVM_DSTAR_HEADER) {
			hi = i;
			break;
		}
	}
	dstar_header_t h;

	CHECK(hi >= 0 && dstar_header_unpack(out[hi].b + 3, &h));
	CHECK(memcmp(h.my, "N1FAR   ", 8) == 0 && memcmp(h.ur, "CQCQCQ  ", 8) == 0);
	hotspot_dstar_get_stats(&d);
	CHECK(d.hdr_ok == 1 && d.hdr_bad == 0 && d.eot_rx == 1 && d.late == 0);

	// The carrier cut mid-call: frames, then (no data sync for about 150 frames) DSTAR_LOST
	out_count = 0;
	far_call(FAR_CALL, 300, 40);
	run(4000);
	n = uplink(k, sizeof(k));
	CHECK(n >= 20 && k[0] == 'H' && k[n - 1] == 'L' && count_kind(k, 'L') == 1 && count_kind(k, 'E') == 0);
}

// Late entry: the hotspot misses the lead, the header and the first data sync. The next data sync, clean, joins the
// call: its frames go up from there (no header), then EOT
static void test_late_entry(void)
{
	char k[600];
	hotspot_dstar_stats_t d;

	start(MMDVM_MODE_BIT_DSTAR);
	make_call("JA1OLD", "CQCQCQ", 5);		// a call before, to leave on the screen
	w_hdr();
	for (unsigned i = 0; i < 5; i++) {
		w_frame(i);
		run(20);
	}
	w_eot();
	run(1500);
	deaf = 11;			// 330 ms: the lead (100 ms), the header (154 ms) and frame 0
	out_count = 0;
	far_call(FAR_CALL, 100, 0);
	int n = uplink(k, sizeof(k));

	CHECK(n >= 60 && k[0] == 'S' && k[n - 1] == 'E' && count_kind(k, 'H') == 0);
	hotspot_dstar_get_stats(&d);
	CHECK(d.late == 1 && d.hdr_ok == 0 && d.eot_rx == 1);

	// The screen: the caller before is not left showing; the late call shows as unknown
	hotspot_view_t v;

	hotspot_get_view(&v);
	CHECK(v.air_call && !v.air_from_net && strcmp(v.air_src, "?") == 0 && v.air_dst[0] == '\0');
	out_count = 0;
	far_call(FAR_CALL, 30, 0);			// the next call, header heard: its call signs again
	hotspot_get_view(&v);
	CHECK(v.air_call && strcmp(v.air_src, FAR_CALL) == 0 && strcmp(v.air_dst, "CQCQCQ") == 0);
}

// The receiver on an idle channel: uniform noise and outer-only noise send nothing up. A call heard through the noise
// still goes up
static void test_noise(void)
{
	hotspot_air_stats_t st;
	hotspot_dstar_stats_t d;
	char k[600];

	start(MMDVM_MODE_BIT_DSTAR);
	noise = NOISE_UNIFORM;
	run(120000);
	hotspot_air_get_stats(&st);
	hotspot_dstar_get_stats(&d);
	printf("hotspotDstar noise: uniform 120 s: %u frames up, %u headers failed\n", (unsigned)st.rx_frames,
	       (unsigned)d.hdr_bad);
	CHECK(out_count == 0 && st.rx_frames == 0 && d.hdr_ok == 0 && d.late == 0);

	start(MMDVM_MODE_BIT_DSTAR);
	noise = NOISE_OUTER;
	run(60000);
	hotspot_air_get_stats(&st);
	hotspot_dstar_get_stats(&d);
	printf("hotspotDstar noise: outer only 60 s: %u frames up, %u headers failed\n", (unsigned)st.rx_frames,
	       (unsigned)d.hdr_bad);
	CHECK(out_count == 0 && st.rx_frames == 0 && d.hdr_ok == 0 && d.late == 0);

	out_count = 0;
	far_call(FAR_CALL, 40, 0);
	int n = uplink(k, sizeof(k));

	CHECK(n >= 40 && k[0] == 'H');
}

// The screen's view: no call before one; a network call from the header the host wrote (MY, UR); an RF call from
// the header heard. D-STAR's header has no access code
static void test_screen(void)
{
	hotspot_view_t v;

	start(MMDVM_MODE_BIT_DSTAR);
	hotspot_get_view(&v);
	CHECK(v.air && !v.air_call);
	make_call("JA1DST", "CQCQCQ", 10);
	w_hdr();
	for (unsigned k = 0; k < 10; k++) {
		w_frame(k);
		run(20);
	}
	w_eot();
	run(20);
	hotspot_get_view(&v);
	CHECK(v.air_call && v.air_from_net && v.air_code_name == NULL && !v.air_group);
	CHECK(strcmp(v.air_src, "JA1DST") == 0 && strcmp(v.air_dst, "CQCQCQ") == 0);
	run(1500);
	far_call(FAR_CALL, 20, 0);
	hotspot_get_view(&v);
	CHECK(v.air_call && !v.air_from_net && strcmp(v.air_src, FAR_CALL) == 0 && strcmp(v.air_dst, "CQCQCQ") == 0);

	// A header the full queue refused (NAK 5) leaves the screen as it was
	run(1500);
	make_call("N0CALL", "CQCQCQ", 40);
	out_count = 0;
	w_hdr();
	for (unsigned k = 0; k < 40 && !nak_for(MMDVM_DSTAR_DATA, MMDVM_NAK_FULL); k++) {
		w_frame(k);			// no time passes: the ring fills
	}
	make_call("JA9BAD", "CQCQCQ", 1);
	w_hdr();
	CHECK(nak_for(MMDVM_DSTAR_HEADER, MMDVM_NAK_FULL));
	run(5);					// the view is read at the poll
	hotspot_get_view(&v);
	CHECK(v.air_call && v.air_from_net && strcmp(v.air_src, "N0CALL") == 0);
	run(3000);
}

// DMR and D-Star both enabled: DMR holds the radio in idle; a D-Star header in idle hands it to D-Star, SET_MODE 00
// gives it back once the transmission is over
static void test_dmr_and_dstar(void)
{
	size_t n;
	const uint8_t *s;

	start(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_DSTAR);
	s = status(&n);
	CHECK(n == 13 && s[3] == (MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_DSTAR) && m.started && !hotspot_dstar_on());
	make_call("N0CALL", "CQCQCQ", 20);
	out_count = 0;
	w_hdr();
	for (unsigned k = 0; k < 20; k++) {
		w_frame(k);
		run(20);
	}
	w_eot();
	CHECK(out_count == 0 && hotspot_dstar_on() && !m.started);
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_DSTAR);
	run(1000);
	set_mode(MMDVM_MODE_IDLE);
	run(600);
	CHECK(!hotspot_dstar_on() && m.started && far.starts == 1 && heard_in_order(20) == 20);
}

// A stand-in SFR extension with D-Star enabled: D-Star's space is inside the base status (offset 6), so a duplex
// SET_CONFIG reaches the SFR as not simplex and its bytes still follow byte 12
static struct { int calls; bool simplex; } ext_seen;
static void x_config(bool simplex, uint32_t rx_hz, uint32_t tx_hz) { ext_seen.calls++; ext_seen.simplex = simplex; }
static uint8_t x_extra(uint8_t *buf, uint8_t max)
{
	buf[0] = 0xAB;
	buf[1] = 0xCD;
	return 2;
}
static const mmdvm_ext_t fake_sfr = { .status_extra = x_extra, .config_changed = x_config };

static void test_sfr_coexists(void)
{
	uint8_t p[23] = { 0x00, MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_DSTAR, 0x0A, 0x00, 0x80, 0x80, 0x01, 0x00, 0x80, 0x80,
			  0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x04, 0x80, 0x80, 0x05, 0x05, 0x80, 5 };	// duplex
	size_t n;
	const uint8_t *s;

	start(MMDVM_MODE_BIT_DSTAR);
	mmdvm_set_ext(&fake_sfr);
	memset(&ext_seen, 0, sizeof(ext_seen));
	host(MMDVM_SET_CONFIG, p, sizeof(p));
	run(20);
	CHECK(ext_seen.calls >= 1 && !ext_seen.simplex);
	s = status(&n);
	CHECK(n == 15 && s[3] == (MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_DSTAR) && s[13] == 0xAB && s[14] == 0xCD);
	p[1] = MMDVM_MODE_BIT_DSTAR;
	host(MMDVM_SET_CONFIG, p, sizeof(p));
	run(20);
	s = status(&n);
	CHECK(!ext_seen.simplex && n == 15 && s[6] == HOTSPOT_DSTAR_RING - HOTSPOT_AIR_SPACE_MARGIN && s[13] == 0xAB);
	mmdvm_set_ext(NULL);
}

#ifdef HSDS_REAL_SFR
// The real SFR (hotspotDstarTestSfr): wanted while D-Star holds the radio, it stays off until D-Star gives the radio
// back; the call goes out whole, the slot bytes stay 0, then the SFR turns on
static bool sfr_on(void)
{
	hotspot_sfr_view_t v;

	hotspot_sfr_get_view(&v);
	return v.on;
}

static void test_sfr_real(void)
{
	static const uint8_t freq[14] = { 0x00, 0x50, 0x2E, 0xE5, 0x19, 0x50, 0x2E, 0xE5, 0x19, 0x00, 0x40, 0x0E, 0xCF,
					  0x19 };	// RX = TX
	uint8_t p[23] = { 0x00, MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_DSTAR, 0x0A, MMDVM_MODE_DSTAR, 0x80, 0x80, 0x01, 0x00,
			  0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x04, 0x80, 0x80, 0x05, 0x05, 0x80, 5 };	// duplex
	size_t n;
	const uint8_t *s;
	bool repeating = false, slots_zero = true;

	start(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_DSTAR);
	hotspot_sfr_init();
	set_mode(MMDVM_MODE_DSTAR);
	run(20);
	CHECK(hotspot_dstar_on() && hotspot_dmr_held() && !m.started && !sfr_on());
	host(MMDVM_SET_CONFIG, p, sizeof(p));
	host(MMDVM_SET_FREQ, freq, sizeof(freq));
	run(20);
	CHECK(hotspot_dstar_on() && hotspot_dmr_held() && !m.started && !sfr_on());
	make_call("N0CALL", "CQCQCQ", 40);
	w_hdr();
	for (unsigned k = 0; k < 40; k++) {
		w_frame(k);
		run(20);
		s = status(&n);
		repeating = repeating || hotspot_sfr_repeating();
		slots_zero = slots_zero && (s[7] == 0) && (s[8] == 0);
	}
	w_eot();
	CHECK(!repeating && slots_zero && !sfr_on());
	run(1500);
	CHECK(far.starts == 1 && far.ends == 1 && heard_in_order(40) == 40);
	set_mode(MMDVM_MODE_IDLE);
	run(200);
	CHECK(!hotspot_dstar_on() && !hotspot_dmr_held() && m.started && sfr_on());
	mmdvm_set_ext(NULL);
	hotspot_set_alt(NULL);
}
#endif

// ---- The transmit guard (docs/spec/mmdvm-protocol.md 2.15): D-Star held to it too ----

// A key-up longer than max_key_s is cut off; in the cool-down D-Star commands get NAK 2 and the space is 0; after it
// a call keys up again, with its header
static void test_guard_key_limit(void)
{
	size_t n;
	const uint8_t *s;
	hotspot_stats_t st;
	hotspot_view_t v;
	unsigned k = 0;

	start(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_DSTAR);
	hotspot_set_guard(0, 2, 1, 100, 0);		// 2 s a key-up, 1 s to cool down
	set_mode(MMDVM_MODE_DSTAR);
	make_call("N0CALL", "CQCQCQ", 300);
	w_hdr();
	for (; k < 300; k++) {
		w_frame(k);
		run(20);
		hotspot_get_stats(&st);
		if (st.guard_trips > 0) {
			break;
		}
	}
	hotspot_get_view(&v);
	CHECK(st.guard_trips == 1 && v.cooling && k >= 95 && k <= 115);
	CHECK(prov[0].keyups == 1 && prov[0].unkeys == 1 && !prov[0].on);
	run(100);
	s = status(&n);
	CHECK(s[6] == 0 && !(s[5] & MMDVM_STATUS_TX));
	out_count = 0;
	w_frame(0);
	CHECK(nak_for(MMDVM_DSTAR_DATA, MMDVM_NAK_WRONG_MODE));
	set_mode(MMDVM_MODE_IDLE);
	run(1000);
	hotspot_get_view(&v);
	CHECK(!v.cooling);
	unsigned starts = far.starts;

	w_hdr();
	for (k = 0; k < 10; k++) {
		w_frame(k);
		run(20);
	}
	w_eot();
	run(1000);
	CHECK(prov[0].keyups == 2 && prov[0].unkeys == 2 && far.starts == starts + 1 && far.call.have_header);
	hotspot_set_guard(0, 0, 0, 0, 0);
}

// The duty budget: a window of 3 s at 50 % is full after 3 s keyed
static void test_guard_duty(void)
{
	hotspot_stats_t st;
	hotspot_view_t v;
	unsigned k = 0;

	start(MMDVM_MODE_BIT_DSTAR);
	hotspot_set_guard(0, 600, 1, 50, 3);
	make_call("N0CALL", "CQCQCQ", 300);
	w_hdr();
	for (; k < 300; k++) {
		w_frame(k);
		run(20);
		hotspot_get_stats(&st);
		if (st.guard_duty_trips > 0) {
			break;
		}
	}
	hotspot_get_view(&v);
	CHECK(st.guard_duty_trips == 1 && st.guard_trips == 0 && v.cooling && k >= 140 && k <= 170);
	out_count = 0;
	w_hdr();
	CHECK(nak_for(MMDVM_DSTAR_HEADER, MMDVM_NAK_WRONG_MODE));
	run(2000);
	hotspot_get_view(&v);
	CHECK(!v.cooling);
	hotspot_set_guard(0, 0, 0, 0, 0);
}

// The availability check asks nothing of the vocoder: status polls, SET_CONFIG and DMR holding the radio lend nothing
// (on a radio lend() drops the DMR codec's state mid-call). Memory is taken only as a D-STAR session opens
static void test_lend_only_in_session(void)
{
	size_t n;
	const uint8_t *s;

	start(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_DSTAR);
	unsigned l0 = lend_calls, t0 = session_tries();

	for (int i = 0; i < 20; i++) {
		s = status(&n);
		set_config(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_DSTAR, 5);
		run(50);
	}
	CHECK(s[3] == (MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_DSTAR) && m.started && !hotspot_dstar_on());
	CHECK(lend_calls == l0 && session_tries() == t0);
	set_mode(MMDVM_MODE_DSTAR);		// D-Star takes the radio: one session, one lend
	run(50);
	CHECK(hotspot_dstar_on() && lend_calls == l0 + 1 && session_tries() == t0 + 1);
	set_mode(MMDVM_MODE_IDLE);
	run(200);
	for (int i = 0; i < 10; i++) {
		s = status(&n);
		run(50);
	}
	CHECK(!hotspot_dstar_on() && m.started && lend_calls == l0 + 1);
}

// A gap mid-call (the network late): silence frames in the superframe's sequence, then the host's frames with the
// data sync moved to the count. The far radio hears one call, every voice frame in order, no late join
static void test_net_gap(void)
{
	hotspot_dstar_stats_t d;
	dstar_engine_view_t fv;
	const unsigned nf = 70;

	start(MMDVM_MODE_BIT_DSTAR);
	make_call("N0CALL", "CQCQCQ", nf);
	w_hdr();
	for (unsigned k = 0; k < nf; k++) {
		if (k == 30) {
			run(300);		// the network stalls past the 200 ms buffered: silence frames
		}
		w_frame(k);
		run(20);
	}
	w_eot();
	run(1500);
	hotspot_dstar_get_stats(&d);
	dstar_engine_view(&far.e, &fv);
	printf("hotspotDstar gap: %u silence frames, %u host frames moved in the sequence\n", (unsigned)d.tx_silence,
	       (unsigned)d.tx_resync);
	CHECK(prov[0].keyups == 1 && d.tx_silence >= 1 && d.tx_resync >= 2);
	CHECK(far.starts == 1 && far.ends == 1 && fv.stats.late == 0 && fv.stats.lost == 0);
	CHECK(heard_in_order(nf) == nf);
}

// A session closed while a call was heard (DMR takes the radio back; DSTAR_LOST goes up from the layer): the next
// late call still shows as unknown, not the caller before
static void test_late_after_close(void)
{
	dstar_header_t h;
	hotspot_view_t v;

	start(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_DSTAR);
	set_mode(MMDVM_MODE_DSTAR);
	run(50);
	header(&h, FAR_CALL, "CQCQCQ");
	far.made = 1000;
	far.taken = 0;
	CHECK(dstar_engine_tx_prepare(&far.e, &h, NULL) && dstar_engine_tx_go(&far.e));
	run(900);
	hotspot_get_view(&v);
	CHECK(v.air_call && strcmp(v.air_src, FAR_CALL) == 0);
	out_count = 0;
	set_mode(MMDVM_MODE_IDLE);		// mid-call: the session closes
	run(50);
	CHECK(!hotspot_dstar_on());
	dstar_engine_tx_abort(&far.e);
	run(100);
	dstar_engine_tx_clear(&far.e);
	set_mode(MMDVM_MODE_DSTAR);
	run(50);
	deaf = 11;
	far_call("N2LAT", 60, 0);
	hotspot_get_view(&v);
	CHECK(v.air_call && strcmp(v.air_src, "?") == 0);
}

// With the hotspot stopped, nothing is held: the session closes and the radio is left
static void test_end(void)
{
	start(MMDVM_MODE_BIT_DSTAR);
	CHECK(hotspot_dstar_on() && prov[0].open);
	leaves = 0;
	mmdvm_end();
	CHECK(!hotspot_dstar_on() && !prov[0].open && leaves == 1 && !hotspot_running());
	start(MMDVM_MODE_BIT_DSTAR);
	CHECK(hotspot_dstar_on() && prov[0].open && hotspot_running());
}

int main(void)
{
	test_setup();
	test_net_call();
	test_host_pacing();
	test_no_eot();
	test_uplink();
	test_late_entry();
	test_noise();
	test_screen();
	test_dmr_and_dstar();
	test_sfr_coexists();
#ifdef HSDS_REAL_SFR
	test_sfr_real();
#endif
	test_guard_key_limit();
	test_guard_duty();
	test_lend_only_in_session();
	test_net_gap();
	test_late_after_close();
	test_end();
	CHECK(lend_calls == session_tries());	// since the last start: every lend was a session opening
	if (failures == 0) {
		printf("hotspotDstarTest: all passed\n");
	}
	return failures != 0;
}
