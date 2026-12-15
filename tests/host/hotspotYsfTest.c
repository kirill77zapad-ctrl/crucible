// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Host test of the MMDVM hotspot's YSF mode (core/hotspot/hotspotYsf.c, docs/spec/hotspot-ysf.md) through mmdvm.c
// and hotspot.c, on two made-up air interface providers whose transmit queues feed each other's receivers 30 ms at a
// time: the hotspot on one, a YSF radio on the other (core/ysf's engine, which decodes and codes independently of the
// hotspot, which does neither). The host's frames are core/ysf's call frames, as an MMDVM host codes them.
#include <stdio.h>
#include <string.h>
#include "hotspot/mmdvm.h"
#include "hotspot/hotspot.h"
#include "hotspot/hotspotYsf.h"
#ifdef HSYS_REAL_SFR
#include "hotspot/hotspotSfr.h"
#endif
#include "ysf/ysf.h"
#include "ysf/ysf_engine.h"
#include "ysf/ysf_codeplug.h"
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

// ---- The far radio: core/ysf's engine ----

#define FAR_CALL	"N1FAR"
#define FAR_ID		"AB123"
#define FAR_DGID	12

static struct {
	ysf_engine_t e;
	unsigned starts, ends, nvoice;
	unsigned vbad;		// voice frames heard that are not the next one sent (1, 2, ... in each call)
	ysf_call_t call;
	unsigned made, taken;	// voice frames the far radio's encoder has ready, and those it took
} far;

static uint8_t silence[YSF_VOICE_BYTES];

// A voice frame the DMR side's way (ysf.h): parameter bits from n, coded
static void voice_frame(unsigned n, uint8_t v[YSF_VOICE_BYTES])
{
	uint8_t bits[AMBE_PARAM_BITS];

	for (uint8_t i = 0; i < AMBE_PARAM_BITS; i++) {
		bits[i] = (uint8_t)(((n * 7u + i * 3u) >> (i % 5)) & 1u);
	}
	ambeFecEncode(bits, v);
}

static void h_start(const ysf_call_t *c, void *ctx) { far.starts++; far.call = *c; }
static void h_update(const ysf_call_t *c, void *ctx) { far.call = *c; }
static void h_voice(const uint8_t v[YSF_VOICE_BYTES], void *ctx)
{
	uint8_t want[YSF_VOICE_BYTES];

	voice_frame(far.nvoice + 1, want);
	far.vbad += memcmp(v, want, YSF_VOICE_BYTES) != 0;
	far.nvoice++;
}
static void h_end(void *ctx) { far.ends++; }
static bool h_tx(uint8_t *v, void *ctx)
{
	if (far.taken == far.made) {
		return false;
	}
	voice_frame(far.taken + 1, v);
	far.taken++;
	return true;
}
static const ysf_engine_hooks_t hooks = { .rx_start = h_start, .rx_update = h_update, .rx_voice = h_voice,
					  .rx_end = h_end, .tx_voice = h_tx };

static void far_begin(void)
{
	ysf_engine_cfg_t cfg = { .rx_dgid = YSF_DGID_ALL, .voice = YSF_CP_VOICE_DN, .silence = silence };

	memset(&far, 0, sizeof(far));
	voice_frame(0, silence);
	strcpy(cfg.tx.callsign, FAR_CALL);
	strcpy(cfg.tx.radio_id, FAR_ID);
	cfg.tx.dgid = FAR_DGID;
	CHECK(ysf_engine_begin(&far.e, &air1, &cfg, &hooks, NULL));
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

static void to_modem(const uint8_t *frame)
{
	uint8_t p[1 + YSF_FRAME_BYTES];

	p[0] = 0;
	memcpy(p + 1, frame, YSF_FRAME_BYTES);
	host(MMDVM_YSF_DATA, p, sizeof(p));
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

static void set_config_flags(uint8_t flags, uint8_t modes, uint8_t hang)
{
	uint8_t p[23] = { flags, modes, 0x0A, 0x00, 0x80, 0x80, 0x01, 0x00, 0x80, 0x80, 0x80, 0x80,
			  0x80, 0x80, 0x80, 0x80, 0x04, 0x80, 0x80, 0x05, 0x05, 0x80, hang };

	host(MMDVM_SET_CONFIG, p, sizeof(p));
}

static void set_config(uint8_t modes, uint8_t hang)
{
	set_config_flags(0x80, modes, hang);	// simplex
}

static void start_doubled(uint8_t modes, bool doubled)
{
	static const uint8_t freq[14] = { 0x00, 0x50, 0x2E, 0xE5, 0x19, 0x50, 0x2E, 0xE5, 0x19, 0x00, 0x40, 0x0E, 0xCF, 0x19 };

	mmdvm_end();
	memset(prov, 0, sizeof(prov));
	prov[0].doubled = doubled;
	air0.tx_chunk_syms = doubled ? TX_CHUNK_MAX : RX_CHUNK;
	noise = NOISE_OFF;
	deaf = 0;
	memset(&m, 0, sizeof(m));
	hotspot_init(&fake_modem, mmdvm_send);
	hotspot_set_radio(&radio_ops);
	mmdvm_init(&io);
	hotspot_ysf_init(&air0, mmdvm_send);
	far_begin();
	out_count = 0;
	host(MMDVM_GET_VERSION, NULL, 0);
	host(MMDVM_SET_FREQ, freq, sizeof(freq));
	set_config(modes, 5);
	set_mode(MMDVM_MODE_IDLE);
	run(50);
	out_count = 0;
}

static void start(uint8_t modes)
{
	start_doubled(modes, false);
}

// ---- Frames: a call as an MMDVM host codes it (core/ysf's call layer), the preamble left out ----

#define MAX_FRAMES 40
static uint8_t frames[MAX_FRAMES][YSF_FRAME_BYTES];

// A DN call from callsign (radio ID id) with this DG-ID: its header, ncomms communications frames (5 VCH each) and
// its terminator; returns the frames made
static unsigned make_call(const char *callsign, const char *id, uint8_t dgid, unsigned ncomms)
{
	ysf_tx_id_t tid = { .dgid = dgid, .mr = YSF_MR_DIRECT };
	ysf_call_tx_t t;
	unsigned n = 0, vch = 0;

	strcpy(tid.callsign, callsign);
	strcpy(tid.radio_id, id);
	ysf_call_tx_begin(&t, &tid, YSF_DT_VD2, false);
	for (unsigned guard = 0; guard < 10000 && !ysf_call_tx_done(&t); guard++) {
		uint16_t first;
		uint16_t r = ysf_call_tx_ready(&t, &first);

		if (r > 0) {
			const uint8_t *f = ysf_call_tx_syms(&t);

			// A frame, not the preamble, once its last piece is ready: the call layer fills a frame as its voice
			// channels arrive, so at its first piece the buffer still holds the frame before's
			if (t.nsyms == YSF_FRAME_SYMS && first + r == YSF_FRAME_SYMS && ysf_sync_errs(f) == 0 &&
			    n < MAX_FRAMES) {
				memcpy(frames[n++], f, YSF_FRAME_BYTES);
			}
			ysf_call_tx_sent(&t, r);
		} else if (ysf_call_tx_wants_voice(&t) && vch < YSF_VCH_PER_FRAME * ncomms) {
			uint8_t v[YSF_VOICE_BYTES];

			voice_frame(vch + 1, v);
			CHECK(ysf_call_tx_voice(&t, v));
			vch++;
		} else if (!t.ending) {
			ysf_call_tx_end(&t, silence);
		} else {
			break;
		}
	}
	return n;
}

// What a frame is, from its FICH (-1: not decoded)
static int frame_fi(const uint8_t *f)
{
	ysf_fec_work_t w;
	ysf_fich_t fich;

	return ysf_fich_get(f, NULL, &w, &fich) >= 0 ? fich.fi : -1;
}

static int find(const prov_t *p, const uint8_t *b, uint32_t n, uint32_t from)
{
	for (uint32_t i = from; i + n <= p->cap_n; i++) {
		if (memcmp(p->cap + i, b, n) == 0) {
			return (int)i;
		}
	}
	return -1;
}

// The far radio sends a call of nvch voice frames (5 to a communications frame); abort_after: steps until the carrier
// is cut (0 never)
static void far_call(unsigned nvch, unsigned abort_after)
{
	unsigned t = 0;

	far.made = 5;
	far.taken = 0;
	CHECK(ysf_engine_tx_prepare(&far.e) && ysf_engine_tx_go(&far.e));
	while (ysf_engine_tx_state(&far.e) != AIR_TX_DONE && t < 3000) {
		if (far.made < nvch && (t % 8) != 7) {
			far.made += 2;
		}
		if (far.made >= nvch && far.taken >= nvch) {
			ysf_engine_tx_stop(&far.e);
		}
		run(30);
		t++;
		if (abort_after && t == abort_after) {
			ysf_engine_tx_abort(&far.e);
		}
	}
	ysf_engine_tx_clear(&far.e);
	run(800);
}

// The uplink's YSF frames in order: their flag bytes (0xFF for YSF_LOST)
static int uplink(uint8_t *flags, int max)
{
	int n = 0;

	for (int i = 0; i < out_count && n < max; i++) {
		if (out[i].b[2] == MMDVM_YSF_DATA) {
			CHECK(out[i].len == 3 + 1 + YSF_FRAME_BYTES || out[i].len == 3 + 1 + YSF_FRAME_BYTES + 2);	// RSSI if known
			flags[n++] = out[i].b[3];
		} else if (out[i].b[2] == MMDVM_YSF_LOST) {
			CHECK(out[i].len == 3);
			flags[n++] = 0xFF;
		}
	}
	return n;
}

// SET_CONFIG with YSF (04) is ACKed; the status stays 13 bytes with YSF's space at frame offset 9; SET_MODE 03
// ACKed, the state reads 03. DMR alone: SET_MODE 03 refused, YSF data with 2
static void test_setup(void)
{
	size_t n;
	const uint8_t *s;

	start(MMDVM_MODE_BIT_YSF);
	out_count = 0;
	set_config(MMDVM_MODE_BIT_YSF, 5);
	CHECK(out_count == 1 && ack_for(MMDVM_SET_CONFIG));
	run(20);
	s = status(&n);
	CHECK(n == 13 && s[3] == MMDVM_MODE_BIT_YSF && s[4] == MMDVM_MODE_IDLE);
	CHECK(s[9] == HOTSPOT_YSF_RING - HOTSPOT_AIR_SPACE_MARGIN && s[11] == 0 && s[13 - 1] == 0);
	CHECK(hotspot_ysf_on() && m.stops >= 1 && prov[0].open);

	out_count = 0;
	set_mode(MMDVM_MODE_YSF);
	CHECK(ack_for(MMDVM_SET_MODE));
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_YSF);
	set_mode(MMDVM_MODE_IDLE);
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_IDLE);

	set_config(MMDVM_MODE_BIT_DMR, 5);
	run(20);
	out_count = 0;
	s = status(&n);
	CHECK(n == 13 && s[3] == MMDVM_MODE_BIT_DMR && s[9] == 0 && !hotspot_ysf_on() && m.started && !prov[0].open);
	set_mode(MMDVM_MODE_YSF);
	CHECK(nak_for(MMDVM_SET_MODE, MMDVM_NAK_INVALID));
	CHECK(make_call("N0CALL", "K7Q2Z", 0, 1) == 3);
	to_modem(frames[0]);
	CHECK(nak_for(MMDVM_YSF_DATA, MMDVM_NAK_WRONG_MODE));

	// A frame of the wrong length: NAK 4
	uint8_t p[YSF_FRAME_BYTES + 2];

	start(MMDVM_MODE_BIT_YSF);
	memset(p, 0, sizeof(p));
	out_count = 0;
	host(MMDVM_YSF_DATA, p, YSF_FRAME_BYTES);
	CHECK(nak_for(MMDVM_YSF_DATA, MMDVM_NAK_INVALID));
	out_count = 0;
	host(MMDVM_YSF_DATA, p, YSF_FRAME_BYTES + 2);
	CHECK(nak_for(MMDVM_YSF_DATA, MMDVM_NAK_INVALID));
}

// A network call paced as a host paces it (a frame each 100 ms, no reply to any): on air the preamble pattern (77),
// then every frame back to back; the transmitter off a few frames after the last one (no end in YSF's MMDVM commands:
// the hang). The far radio hears the call with its call sign, DG-ID and voice
static void test_net_call(void)
{
	size_t n;
	const uint8_t *s;
	bool tx_all = true;
	unsigned nf = make_call("N0CALL", "K7Q2Z", 7, 6);

	start(MMDVM_MODE_BIT_YSF);
	CHECK(nf == 8);
	CHECK(frame_fi(frames[0]) == YSF_FI_HEADER && frame_fi(frames[1]) == YSF_FI_COMMS &&
	      frame_fi(frames[nf - 1]) == YSF_FI_TERM);
	out_count = 0;
	to_modem(frames[0]);
	CHECK(!answered(MMDVM_YSF_DATA));
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_YSF && (s[5] & MMDVM_STATUS_TX));	// the state switched on the frame taken
	for (unsigned k = 1; k < nf; k++) {
		run(100);
		to_modem(frames[k]);
		s = status(&n);
		tx_all = tx_all && (s[5] & MMDVM_STATUS_TX);
		CHECK(s[9] >= 1);
	}
	CHECK(tx_all && !answered(MMDVM_YSF_DATA));
	run(1500);
	s = status(&n);
	CHECK(!(s[5] & MMDVM_STATUS_TX) && s[9] == HOTSPOT_YSF_RING - HOTSPOT_AIR_SPACE_MARGIN);
	CHECK(prov[0].keyups == 1 && prov[0].unkeys == 1 && prov[0].underruns == 0);

	int at = find(&prov[0], frames[0], YSF_FRAME_BYTES, 0);
	bool lead = at >= 0;

	for (int i = 0; at >= 0 && i < at; i++) {
		lead = lead && (prov[0].cap[i] == 0x77);
	}
	CHECK(lead && at >= 240);	// 200 ms of the preamble pattern at least
	for (unsigned k = 0; at >= 0 && k < nf; k++) {
		CHECK(memcmp(prov[0].cap + at + YSF_FRAME_BYTES * k, frames[k], YSF_FRAME_BYTES) == 0);
	}
	// The terminator ends it: off right after it, no hang of the pattern (FI read with ysf_fich_fi_peek)
	hotspot_air_stats_t st0;

	hotspot_air_get_stats(&st0);
	CHECK(at >= 0 && prov[0].cap_n == (uint32_t)(at + YSF_FRAME_BYTES * nf) && st0.tx_fill == 0);

	CHECK(far.starts == 1 && far.ends == 1 && !far.call.late && far.call.dgid == 7);
	CHECK(strcmp(far.call.src, "N0CALL") == 0 && strcmp(far.call.src_id, "K7Q2Z") == 0);
	CHECK(far.nvoice == YSF_VCH_PER_FRAME * 6 && far.vbad == 0);
	hotspot_air_stats_t st;

	hotspot_air_get_stats(&st);
	printf("hotspotYsf net call: %u frames on air, %u fill, %u bytes before the first frame\n",
	       (unsigned)st.tx_frames, (unsigned)st.tx_fill, (unsigned)at);
}

// A call from the far radio goes up as YSF_DATA from its first frame, flag 01 per frame with a sync, the frame's 120
// bytes as on air; then, the carrier gone, three frames without a sync (flag 00) and YSF_LOST, as MMDVM does
static void test_uplink(void)
{
	uint8_t flags[200];
	int n;

	start(MMDVM_MODE_BIT_YSF);
	out_count = 0;
	far_call(30, 0);
	n = uplink(flags, 200);
	CHECK(n >= 8 + 4 && flags[n - 1] == 0xFF);
	int synced = 0;

	for (int k = 0; k < n - 4; k++) {
		synced += flags[k] == 1;
	}
	CHECK(synced == n - 4 && flags[0] == 1);
	for (int k = n - 4; k < n - 1; k++) {
		CHECK(flags[k] == 0);
	}
	CHECK(count_out(MMDVM_YSF_LOST) == 1);

	// The first frame up: the far radio's header, sync first, which core/ysf decodes; the last synced one its terminator
	int first = -1, last = -1;

	for (int i = 0; i < out_count; i++) {
		if (out[i].b[2] == MMDVM_YSF_DATA && out[i].b[3] == 1) {
			last = i;
			if (first < 0) {
				first = i;
			}
		}
	}
	CHECK(first >= 0 && out[first].b[4] == 0xD4 && out[first].b[5] == 0x71 &&
	      frame_fi(out[first].b + 4) == YSF_FI_HEADER);
	CHECK(last >= 0 && frame_fi(out[last].b + 4) == YSF_FI_TERM);

	// The carrier cut mid-call: frames, three flywheel frames, YSF_LOST
	out_count = 0;
	far_call(60, 12);
	n = uplink(flags, 200);
	CHECK(n >= 5 && flags[n - 1] == 0xFF && flags[n - 2] == 0 && flags[n - 4] == 0 && flags[n - 5] == 1);
	CHECK(count_out(MMDVM_YSF_LOST) == 1);
}

// A transmission without its terminator (the host stopped mid-call): the pattern for the hang, then off. The
// terminator alone ends at once (test_net_call)
static void test_no_terminator(void)
{
	hotspot_air_stats_t st;
	unsigned nf = make_call("N0CALL", "K7Q2Z", 0, 4);

	start(MMDVM_MODE_BIT_YSF);
	for (unsigned k = 0; k + 1 < nf; k++) {		// all but the terminator
		to_modem(frames[k]);
		run(100);
	}
	run(1500);
	hotspot_air_get_stats(&st);
	int at = find(&prov[0], frames[0], YSF_FRAME_BYTES, 0);

	CHECK(prov[0].keyups == 1 && prov[0].unkeys == 1 && st.tx_fill == HOTSPOT_YSF_HANG_FRAMES);
	CHECK(at >= 0 && prov[0].cap_n == (uint32_t)(at + YSF_FRAME_BYTES * (nf - 1 + HOTSPOT_YSF_HANG_FRAMES)));
	CHECK(ysf_fich_fi_peek(frames[0]) == YSF_FI_HEADER && ysf_fich_fi_peek(frames[1]) == YSF_FI_COMMS &&
	      ysf_fich_fi_peek(frames[nf - 1]) == YSF_FI_TERM);
}

// SET_CONFIG's low deviation flag (08, MMDVMHost LowDeviation=1): the session opens with half the deviation; without
// it, wide. A call still goes out and the far radio, wide, still decodes it (the test channel carries symbols)
static void test_low_deviation(void)
{
	hotspot_ysf_stats_t x;
	unsigned nf = make_call("N0CALL", "K7Q2Z", 0, 2);

	start(MMDVM_MODE_BIT_YSF);
	hotspot_ysf_get_stats(&x);
	CHECK(prov[0].open && prov[0].dev == 2700 && !x.lodev);
	set_config(MMDVM_MODE_BIT_DMR, 5);		// DMR takes the radio back: the YSF session closes
	run(100);
	CHECK(!prov[0].open);
	set_config_flags(0x80 | MMDVM_CONFIG_YSF_LODEV, MMDVM_MODE_BIT_YSF, 5);
	run(100);
	hotspot_ysf_get_stats(&x);
	CHECK(prov[0].open && prov[0].dev == 1350 && x.lodev);
	CHECK(hotspot_ysf_air_mode_lo->profile.dev_outer_hz == 1350 && hotspot_ysf_air_mode->profile.dev_outer_hz == 2700);
	for (unsigned k = 0; k < nf; k++) {
		to_modem(frames[k]);
		run(100);
	}
	run(1000);
	CHECK(far.starts == 1 && far.ends == 1);
	set_config(MMDVM_MODE_BIT_DMR, 5);
	run(100);
	set_config(MMDVM_MODE_BIT_YSF, 5);
	run(100);
	hotspot_ysf_get_stats(&x);
	CHECK(prov[0].open && prov[0].dev == 2700 && !x.lodev);
}

// DMR and YSF both enabled: DMR holds the radio in idle; YSF data in idle hands it to YSF, SET_MODE 00 gives it back
// once the transmission is over
static void test_dmr_and_ysf(void)
{
	size_t n;
	const uint8_t *s;
	unsigned nf = make_call("N0CALL", "K7Q2Z", 0, 2);

	start(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_YSF);
	s = status(&n);
	CHECK(n == 13 && s[3] == (MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_YSF) && m.started && !hotspot_ysf_on());
	CHECK(s[9] == 0 || s[9] == HOTSPOT_YSF_RING - HOTSPOT_AIR_SPACE_MARGIN);
	out_count = 0;
	for (unsigned k = 0; k < nf; k++) {
		to_modem(frames[k]);
		run(100);
	}
	CHECK(out_count == 0 && hotspot_ysf_on() && !m.started);
	s = status(&n);
	CHECK(s[4] == MMDVM_MODE_YSF);
	run(1000);
	set_mode(MMDVM_MODE_IDLE);
	run(600);
	CHECK(!hotspot_ysf_on() && m.started && far.starts == 1);
}

// A host that paces itself as MMDVMHost does (Modem.cpp): it reads the status every 250 ms and writes a YSF frame only
// while the space it read is above 1, counting one down per frame; its frames come from the network every 100 ms.
// The ring (8 frames, space 6 when empty) keeps the transmitter fed: one key-up, no fill, every frame in order. With
// 4 frames (space at most 2) the host could write one frame per status read and the call would fall apart
static void test_host_pacing(void)
{
	size_t n;
	const uint8_t *s;
	unsigned nf = make_call("N0CALL", "K7Q2Z", 0, 30), arrived = 0, sent = 0;
	uint8_t space = 0;
	hotspot_air_stats_t st;

	start(MMDVM_MODE_BIT_YSF);
	CHECK(nf == 32);
	for (unsigned t = 0; t < 6000 && sent < nf; t += 10) {
		if (t % 100 == 0 && arrived < nf) {
			arrived++;			// from the network
		}
		if (t % 250 == 0) {
			s = status(&n);
			space = s[9];
		}
		while (space > 1 && sent < arrived) {
			to_modem(frames[sent++]);
			space--;
		}
		run(10);
	}
	run(1500);
	hotspot_air_get_stats(&st);
	int at = find(&prov[0], frames[0], YSF_FRAME_BYTES, 0);
	bool order = at >= 0;

	for (unsigned k = 0; order && k < nf; k++) {
		order = memcmp(prov[0].cap + at + YSF_FRAME_BYTES * k, frames[k], YSF_FRAME_BYTES) == 0;
	}
	printf("hotspotYsf host pacing: %u of %u frames sent, %u keyups, %u fill frames\n", sent, nf,
	       (unsigned)prov[0].keyups, (unsigned)st.tx_fill);
	CHECK(sent == nf && order && prov[0].keyups == 1 && prov[0].underruns == 0);
	CHECK(st.tx_fill == 0);		// no gap, and no hang after the terminator
	CHECK(far.starts == 1 && far.ends == 1 && far.nvoice == YSF_VCH_PER_FRAME * 30 && far.vbad == 0);
}

// The receiver on an idle channel: two minutes of uniform noise and a minute of outer-only noise send nothing up (the
// sync has inner symbols, and a lock needs it with at most one symbol wrong). A real call heard through the noise
// still goes up
static void test_noise(void)
{
	hotspot_air_stats_t st;
	hotspot_ysf_stats_t x;
	uint8_t flags[200];

	start(MMDVM_MODE_BIT_YSF);
	noise = NOISE_UNIFORM;
	run(120000);
	hotspot_air_get_stats(&st);
	printf("hotspotYsf noise: uniform 120 s: %u frames up\n", (unsigned)st.rx_frames);
	CHECK(out_count == 0 && st.rx_frames == 0 && st.rx_lost == 0);

	start(MMDVM_MODE_BIT_YSF);
	noise = NOISE_OUTER;
	run(60000);
	hotspot_air_get_stats(&st);
	hotspot_ysf_get_stats(&x);
	printf("hotspotYsf noise: outer only 60 s: %u frames up, %u YSF_LOST\n", (unsigned)st.rx_frames,
	       (unsigned)st.rx_lost);
	CHECK(st.rx_frames == 0 && st.rx_lost == 0 && x.head_ok == 0);

	out_count = 0;
	far_call(20, 0);
	int n = uplink(flags, 200);

	CHECK(n >= 6 && flags[n - 1] == 0xFF && count_out(MMDVM_YSF_LOST) >= 1);
	hotspot_ysf_get_stats(&x);
	CHECK(x.head_ok >= 1);
}

// Late entry: the hotspot misses the start of the far radio's call (preamble and header). Every frame has the sync,
// so the first frame heard goes up at once, flag 01. The screen shows the call from its terminator at the end
static void test_late_entry(void)
{
	uint8_t flags[200];
	hotspot_ysf_stats_t x;
	hotspot_view_t v;

	start(MMDVM_MODE_BIT_YSF);
	deaf = 8;			// 240 ms: the preamble (100 ms), the header and the start of the next frame
	out_count = 0;
	far_call(30, 0);
	int n = uplink(flags, 200);

	CHECK(n >= 6 && flags[0] == 1 && flags[n - 1] == 0xFF);
	for (int k = 0; k < n - 4; k++) {
		CHECK(flags[k] == 1);
	}
	for (int i = 0; i < out_count; i++) {
		if (out[i].b[2] == MMDVM_YSF_DATA) {
			CHECK(frame_fi(out[i].b + 4) == YSF_FI_COMMS);	// the header was missed
			break;
		}
	}
	hotspot_ysf_get_stats(&x);
	CHECK(x.head_ok == 1);		// the terminator
	hotspot_get_view(&v);
	CHECK(v.air && v.air_call && !v.air_from_net && strcmp(v.air_src, FAR_CALL) == 0 && strcmp(v.air_dst, "ALL") == 0);
}

// The screen's view while YSF holds the radio: no call before one; a network call from the header the host wrote,
// decoded at the next poll; an RF call from its header as it goes up; the DG-ID with each
static void test_screen(void)
{
	hotspot_view_t v;
	hotspot_ysf_stats_t x;
	unsigned nf = make_call("JA1YSF", "Q1Z9X", 5, 2);

	start(MMDVM_MODE_BIT_YSF);
	hotspot_get_view(&v);
	CHECK(v.air && !v.air_call);
	for (unsigned k = 0; k < nf; k++) {
		to_modem(frames[k]);
		run(100);
	}
	run(20);
	hotspot_get_view(&v);
	CHECK(v.air_call && v.air_from_net && v.air_code_name != NULL && strcmp(v.air_code_name, "DG-ID") == 0);
	CHECK(v.air_code == 5 && strcmp(v.air_src, "JA1YSF") == 0 && strcmp(v.air_dst, "ALL") == 0 && !v.air_group);
	hotspot_ysf_get_stats(&x);
	CHECK(x.head_ok == 2 && x.head_bad == 0);	// the header and the terminator
	run(1500);

	far_call(10, 0);
	hotspot_get_view(&v);
	CHECK(v.air_call && !v.air_from_net && v.air_code == FAR_DGID && strcmp(v.air_src, FAR_CALL) == 0 &&
	      strcmp(v.air_dst, "ALL") == 0);
}

// The SFR (a stand-in extension) with YSF enabled: YSF's space is inside the base status (frame offset 11), so a
// duplex SET_CONFIG still reaches the SFR as not simplex, and its bytes still follow byte 12 (docs/spec/hotspot-air.md
// 3). M17's space at 13 turns the SFR off instead (hotspotM17Test)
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
	uint8_t p[23] = { 0x00, MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_YSF, 0x0A, 0x00, 0x80, 0x80, 0x01, 0x00, 0x80, 0x80,
			  0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x04, 0x80, 0x80, 0x05, 0x05, 0x80, 5 };	// duplex
	size_t n;
	const uint8_t *s;

	start(MMDVM_MODE_BIT_YSF);
	mmdvm_set_ext(&fake_sfr);
	memset(&ext_seen, 0, sizeof(ext_seen));
	host(MMDVM_SET_CONFIG, p, sizeof(p));
	run(20);
	CHECK(ext_seen.calls >= 1 && !ext_seen.simplex);
	s = status(&n);
	CHECK(n == 15 && s[3] == (MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_YSF) && s[13] == 0xAB && s[14] == 0xCD);
	CHECK(s[9] == 0 || s[9] == HOTSPOT_YSF_RING - HOTSPOT_AIR_SPACE_MARGIN);
	p[1] = MMDVM_MODE_BIT_YSF;
	host(MMDVM_SET_CONFIG, p, sizeof(p));
	run(20);
	s = status(&n);
	CHECK(!ext_seen.simplex && n == 15 && s[9] == HOTSPOT_YSF_RING - HOTSPOT_AIR_SPACE_MARGIN && s[13] == 0xAB);
	mmdvm_set_ext(NULL);
}

#ifdef HSYS_REAL_SFR
// The real SFR (hotspotYsfTestSfr, HSYS_REAL_SFR; CONFIG_SFR alone defaults on in config.h): a duplex SET_CONFIG or
// SET_FREQ with RX = TX while YSF holds the radio makes the SFR wanted, but it stays off until YSF gives the radio
// back. Turned on there, it would take back the memory lent to YSF, start its runner on the stopped DMR modem, call
// itself repeating through YSF's transmission and put its space in the status's slot bytes. Its poll turns it on after
// the give-back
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
	uint8_t p[23] = { 0x00, MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_YSF, 0x0A, MMDVM_MODE_YSF, 0x80, 0x80, 0x01, 0x00,
			  0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x04, 0x80, 0x80, 0x05, 0x05, 0x80, 5 };	// duplex
	size_t n;
	const uint8_t *s;
	unsigned nf = make_call("N0CALL", "K7Q2Z", 0, 6);
	bool repeating = false, slots_zero = true;

	start(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_YSF);
	hotspot_sfr_init();
	set_mode(MMDVM_MODE_YSF);
	run(20);
	CHECK(hotspot_ysf_on() && hotspot_dmr_held() && !m.started && !sfr_on());
	host(MMDVM_SET_CONFIG, p, sizeof(p));
	host(MMDVM_SET_FREQ, freq, sizeof(freq));
	run(20);
	CHECK(hotspot_ysf_on() && hotspot_dmr_held() && !m.started && !sfr_on());
	for (unsigned k = 0; k < nf; k++) {
		to_modem(frames[k]);
		run(100);
		s = status(&n);
		repeating = repeating || hotspot_sfr_repeating();
		slots_zero = slots_zero && (s[7] == 0) && (s[8] == 0);
	}
	CHECK(!repeating && slots_zero && !sfr_on());
	run(1500);
	int at = find(&prov[0], frames[0], YSF_FRAME_BYTES, 0);

	for (unsigned k = 0; at >= 0 && k < nf; k++) {
		CHECK(memcmp(prov[0].cap + at + YSF_FRAME_BYTES * k, frames[k], YSF_FRAME_BYTES) == 0);
	}
	CHECK(at >= 0 && far.starts == 1 && far.ends == 1 && far.nvoice == YSF_VCH_PER_FRAME * 6);
	set_mode(MMDVM_MODE_IDLE);
	run(200);
	CHECK(!hotspot_ysf_on() && !hotspot_dmr_held() && m.started && sfr_on());	// the SFR, after
	s = status(&n);
	CHECK(n >= 13 && s[9] == HOTSPOT_YSF_RING - HOTSPOT_AIR_SPACE_MARGIN);
	mmdvm_set_ext(NULL);
	hotspot_set_alt(NULL);
}
#endif

// ---- The transmit guard (docs/spec/mmdvm-protocol.md 2.15): generic in hotspot.c, YSF held to it too ----

// Feeds a long network call, a frame every 100 ms (the air's rate), until the guard trips or max frames went in;
// returns the frames fed
static unsigned feed_until_trip(unsigned nf, unsigned max)
{
	hotspot_stats_t st;
	unsigned k = 0;

	for (; k < max; k++) {
		to_modem(frames[k % nf]);
		run(100);
		hotspot_get_stats(&st);
		if (st.guard_trips + st.guard_duty_trips > 0) {
			return k + 1;
		}
	}
	return k;
}

// A key-up longer than max_key_s is cut off. In the cool-down YSF frames get NAK 2, the YSF space is 0 and
// nothing keys up, but SET_MODE idle still gives the radio back to DMR; after it the space is back and a call keys up
static void test_guard_key_limit(void)
{
	size_t n;
	const uint8_t *s;
	hotspot_stats_t st;
	hotspot_view_t v;
	unsigned nf = make_call("N0CALL", "K7Q2Z", 0, 38);

	start(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_YSF);
	hotspot_set_guard(0, 2, 1, 100, 0);		// 2 s a key-up, 1 s to cool down, no duty limit
	set_mode(MMDVM_MODE_YSF);
	unsigned k = feed_until_trip(nf, 60);		// 6 s, if nothing stops it

	hotspot_get_stats(&st);
	hotspot_get_view(&v);
	// keyed once the prebuffer (2 frames) is in, 100 ms after the first; cut 2 s on
	CHECK(st.guard_trips == 1 && st.guard_duty_trips == 0 && v.cooling && k >= 20 && k <= 23);
	CHECK(prov[0].keyups == 1 && prov[0].unkeys == 1 && !prov[0].on);
	run(100);
	s = status(&n);
	CHECK(s[9] == 0 && !(s[5] & MMDVM_STATUS_TX));
	out_count = 0;
	to_modem(frames[0]);
	CHECK(nak_for(MMDVM_YSF_DATA, MMDVM_NAK_WRONG_MODE));
	run(300);
	CHECK(prov[0].keyups == 1);			// nothing keys up in the cool-down
	set_mode(MMDVM_MODE_IDLE);
	run(100);
	CHECK(!hotspot_ysf_on() && m.started);		// the radio back to DMR, in the cool-down too
	run(700);
	hotspot_get_view(&v);
	s = status(&n);
	CHECK(!v.cooling && s[9] == HOTSPOT_YSF_RING - HOTSPOT_AIR_SPACE_MARGIN);
	nf = make_call("N0CALL", "K7Q2Z", 0, 1);
	for (unsigned i = 0; i < nf; i++) {
		to_modem(frames[i]);
		run(100);
	}
	run(1000);
	CHECK(prov[0].keyups == 2 && prov[0].unkeys == 2);	// keys up again after it
	hotspot_set_guard(0, 0, 0, 0, 0);
}

// The duty budget: a call shorter than max_key_s uses it up (a window of 3 s at 50 %: full after 3 s keyed); the
// cool-down then lasts past cooldown_s, until the bucket is half empty (1.5 s)
static void test_guard_duty(void)
{
	size_t n;
	const uint8_t *s;
	hotspot_stats_t st;
	hotspot_view_t v;
	unsigned nf = make_call("N0CALL", "K7Q2Z", 0, 38);

	start(MMDVM_MODE_BIT_YSF);
	hotspot_set_guard(0, 600, 1, 50, 3);
	unsigned k = feed_until_trip(nf, 60);

	hotspot_get_stats(&st);
	hotspot_get_view(&v);
	CHECK(st.guard_duty_trips == 1 && st.guard_trips == 0 && v.cooling && k >= 28 && k <= 32);
	out_count = 0;
	to_modem(frames[0]);
	CHECK(nak_for(MMDVM_YSF_DATA, MMDVM_NAK_WRONG_MODE));
	s = status(&n);
	CHECK(s[9] == 0 && !prov[0].on);
	run(1200);
	hotspot_get_view(&v);
	CHECK(v.cooling && v.duty_fill > 50);		// past cooldown_s, the bucket still over half full
	run(500);
	hotspot_get_view(&v);
	CHECK(!v.cooling && v.duty_fill <= 50);
	hotspot_set_guard(0, 0, 0, 0, 0);
}

// A cool-down that starts while the key-up is on air (the lead-in): the transmission stops there, and the next call
// after the cool-down starts over with the whole lead-in, not the rest of the cut one's
static void test_guard_mid_keyup(void)
{
	hotspot_stats_t st;
	hotspot_view_t v;
	unsigned nf = make_call("N0CALL", "K7Q2Z", 0, 38);

	start(MMDVM_MODE_BIT_YSF);
	hotspot_set_guard(0, 600, 1, 50, 4);		// the bucket: 4 s keyed; 1 % of it is 40 ms keyed
	unsigned fed = 0;

	do {						// fill it to 84 %; what is queued and the hang add some 13 %
		to_modem(frames[fed++ % nf]);
		run(100);
		hotspot_get_view(&v);
	} while (v.duty_fill < 84 && fed < 60);
	do {
		run(5);
		hotspot_get_view(&v);
	} while (prov[0].on);
	while (v.duty_fill > 97) {			// at most 3 % left (120 ms keyed) of the 200 ms lead-in
		run(5);
		hotspot_get_view(&v);
	}
	hotspot_get_stats(&st);
	CHECK(st.guard_duty_trips == 0 && !v.cooling && !prov[0].on);
	uint32_t keyups = prov[0].keyups, c0 = prov[0].cap_n;

	for (unsigned i = 0; i < HOTSPOT_YSF_PREBUFFER; i++) {
		to_modem(frames[i]);			// the prebuffer: keys up now
	}
	run(400);
	hotspot_get_stats(&st);
	hotspot_get_view(&v);
	CHECK(st.guard_duty_trips == 1 && v.cooling && prov[0].keyups == keyups + 1 && !prov[0].on);
	uint32_t cut = prov[0].cap_n - c0;
	bool fill_only = true;

	for (uint32_t i = c0; i < prov[0].cap_n; i++) {
		fill_only = fill_only && (prov[0].cap[i] == 0x77);
	}
	// cut in the lead-in (240 bytes): nothing but the preamble pattern went out, at least a chunk of it
	CHECK(fill_only && cut >= 36 && cut < 240);

	do {
		run(50);
		hotspot_get_view(&v);
	} while (v.cooling && (prov[0].cap_n - c0) < CAPTURE / 2);
	CHECK(!v.cooling);
	uint32_t c1 = prov[0].cap_n;

	nf = make_call("N0CALL", "K7Q2Z", 0, 1);
	for (unsigned i = 0; i < nf; i++) {
		to_modem(frames[i]);
		run(100);
	}
	run(1000);
	int at = find(&prov[0], frames[0], YSF_FRAME_BYTES, c1);
	bool lead = at >= 0;

	for (int i = (int)c1; at >= 0 && i < at; i++) {
		lead = lead && (prov[0].cap[i] == 0x77);
	}
	CHECK(prov[0].keyups == keyups + 2 && lead && at - (int)c1 >= 240);	// the whole lead-in again
	hotspot_set_guard(0, 0, 0, 0, 0);
}

// With the hotspot stopped, nothing is held: the session closes and the radio is left; a new session takes it again
static void test_end(void)
{
	start(MMDVM_MODE_BIT_YSF);
	CHECK(hotspot_ysf_on() && prov[0].open);
	leaves = 0;
	mmdvm_end();
	CHECK(!hotspot_ysf_on() && !prov[0].open && leaves == 1 && !hotspot_running());
	start(MMDVM_MODE_BIT_YSF);
	CHECK(hotspot_ysf_on() && prov[0].open && hotspot_running());
}

int main(void)
{
	test_setup();
	test_net_call();
	test_uplink();
	test_no_terminator();
	test_low_deviation();
	test_dmr_and_ysf();
	test_host_pacing();
	test_noise();
	test_late_entry();
	test_screen();
	test_sfr_coexists();
#ifdef HSYS_REAL_SFR
	test_sfr_real();
#endif
	test_guard_key_limit();
	test_guard_duty();
	test_guard_mid_keyup();
	test_end();
	if (failures == 0) {
		printf("hotspotYsfTest: all passed\n");
	}
	return failures != 0;
}
