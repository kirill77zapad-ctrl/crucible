// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// D-STAR on a channel, the radio core's side (radio_dstar.h). The shape is radio_m17.c's; the voice is P25's path
// with the 2400 bit/s codec, as YSF VW uses P25's path for its IMBE frames (radio_ysf.c)
#include "config.h"
#if CONFIG_DSTAR	// the whole file
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "board.h"
#include "radio/radio_dstar.h"
#include "radio/radio_bands.h"
#include "dstar/dstar_engine.h"
#include "dstar/dstar_codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "p25/p25Voice.h"
#include "hal_time.h"
#if CONFIG_DSTAR_TX && CONFIG_APRS && CONFIG_POSITION
#include "aprs/aprs_fmt.h"
#include "position/position.h"
#endif

#define LOAD(x)		__atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v)	__atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

// The voice path's frames a burst brings at once (p25VoiceBegin2400 prime): the framer hands frames over one at a
// time, 20 ms apart, so a short lead covers the provider's chunks
#define DSTAR_VOICE_PRIME	4u

static dstar_engine_t *eng;		// while running
static radio_dstar_stats_t stats;
static dstar_engine_stats_t eng_base;	// the engine's counters already counted (they restart with it)
static p25_voice_stats_t voice_base;
static uint32_t calls_base, chunks_base, tx_calls_base, filler_base, under_base, syms_base;
static bool dprs;			// the radio record's D-PRS setting
#if CONFIG_DSTAR_TX
// What PTT sends on the channel D-STAR runs on (radio task): its header, the record's message, D-PRS
static dstar_header_t tx_h;
static dstar_tx_data_t tx_d;
static bool dprs_tx;			// the radio record's Send D-PRS setting
static bool no_call;			// no callsign to send as: PTT refused
static channel_t run_ch;		// the channel, and its number (0: the VFO), for the route
static uint16_t run_number;
#endif

// The caller's position from D-PRS, written by the provider's task and read by the radio task: a sequence count, odd
// while it is written
static uint32_t pos_seq;
static int32_t pos_lat, pos_lon;
static bool pos_ok;
static uint32_t pos_count;
#if CONFIG_APRS && CONFIG_POSITION
static char pos_src[RADIO_DSTAR_CALL + 1];	// the call's MY, for a GPS-A line's source (provider's task)
#endif

// The last message and position heard (radio task): they outlive the call and the channel (dstar.md 9.1)
// written by the radio task under a sequence count (odd while it is written), read by any task (radio_dstar_last)
static radio_dstar_last_t kept;
static uint32_t kept_seq;
static uint32_t kept_msg_call;		// the engine's rx_calls when the message was taken
static uint32_t kept_pos_count;		// pos_count when the position was taken

void radio_dstar_init(void)
{
	eng = NULL;
	dprs = false;
}

#if CONFIG_DSTAR_TX
// A field of the header: text space padded
static void pad(uint8_t *out, const char *s, unsigned n)
{
	size_t len = strlen(s);

	memset(out, ' ', n);
	memcpy(out, s, len < n ? len : n);
}

// The header PTT sends (docs/spec/dstar.md 11.2): the channel's route (simplex, "DIRECT" both, when it sets no
// repeater; CQCQCQ when UR is blank), our callsign and suffix
static void tx_header(const dstar_radio_t *r)
{
	dstar_route_t route;
	uint8_t packed[DSTAR_ROUTE_BYTES];
	char call[DSTAR_CALL_CHARS + 1];
	bool rpt;

	memset(&tx_h, 0, sizeof tx_h);
	if (run_number == 0 || !dstar_chan_load(run_number, &run_ch, &route) || !dstar_route_pack(&route, packed))
		memset(packed, ' ', sizeof packed);	// the VFO, or a route the radio can't send: simplex
	rpt = memcmp(&packed[DSTAR_RPT1 * DSTAR_CALL_CHARS], "        ", DSTAR_CALL_CHARS) != 0;
	if (rpt) {
		tx_h.flags[0] = DSTAR_FLAG_REPEATER;
		memcpy(tx_h.rpt1, &packed[DSTAR_RPT1 * DSTAR_CALL_CHARS], DSTAR_CALL_CHARS);
		memcpy(tx_h.rpt2, &packed[DSTAR_RPT2 * DSTAR_CALL_CHARS], DSTAR_CALL_CHARS);
	} else {
		pad(tx_h.rpt1, "DIRECT", DSTAR_CALL_CHARS);
		pad(tx_h.rpt2, "DIRECT", DSTAR_CALL_CHARS);
	}
	if (memcmp(&packed[DSTAR_UR * DSTAR_CALL_CHARS], "        ", DSTAR_CALL_CHARS) != 0)
		memcpy(tx_h.ur, &packed[DSTAR_UR * DSTAR_CALL_CHARS], DSTAR_CALL_CHARS);
	else
		pad(tx_h.ur, "CQCQCQ", DSTAR_CALL_CHARS);
	dstar_callsign(call);
	no_call = call[0] == '\0';
	pad(tx_h.my, call, DSTAR_CALL_CHARS);
	pad(tx_h.suffix, r->suffix, DSTAR_SUFFIX_CHARS);
	dstar_tx_message(tx_d.msg, r->msg);
}
#endif

void radio_dstar_reload(void)
{
	dstar_radio_t r;

	dstar_radio_load(&r);
	dprs = r.dprs;
#if CONFIG_DSTAR_TX
	dprs_tx = r.dprs_tx;
	tx_header(&r);
#endif
}

void radio_dstar_apply(const channel_t *ch, uint16_t number)
{
#if CONFIG_DSTAR_TX
	run_ch = *ch;
	run_number = number;
#else
	(void)ch;
	(void)number;
#endif
	radio_dstar_reload();
}

uint32_t radio_dstar_fit(void)
{
	return board.air != NULL ? dstar_engine_fit(board.air) : 0;
}

bool radio_dstar_fits(void)
{
	return (radio_dstar_fit() & AIR_FIT_RX) != 0;
}

bool radio_dstar_take(channel_t *ch)
{
	if (ch->kind != CODEPLUG_KIND_DSTAR || !radio_dstar_fits() || radio_listen_band(ch->rx_hz))
		return false;
	ch->mode = RADIO_MODE_DSTAR;
	ch->bw = RADIO_BW_12K5;
	return true;
}

bool radio_dstar_receives(void)
{
	return radio_dstar_fits();
}

// A header field as text: trailing spaces dropped
static void field(char *out, const uint8_t *b, unsigned n)
{
	while (n > 0 && b[n - 1] == ' ')
		n--;
	memcpy(out, b, n);
	out[n] = '\0';
}

// ── Voice and D-PRS. The hooks run in the provider's task, the only one feeding p25Voice while D-STAR runs ──
#if CONFIG_RX_AGC
// The caller for the receive AGC's memory: its MY folded to a number
static uint32_t caller_key(const dstar_call_t *c)
{
	uint32_t k = 2166136261u;

	if (!c->have_header)
		return 0;
	for (unsigned i = 0; i < DSTAR_CALL_CHARS; i++)
		k = (k ^ c->h.my[i]) * 16777619u;
	return k;
}
#endif

static void caller(const dstar_call_t *c)
{
#if CONFIG_RX_AGC
	p25VoiceRxIdentity(caller_key(c), 0);
#endif
#if CONFIG_APRS && CONFIG_POSITION
	if (c->have_header)
		field(pos_src, c->h.my, DSTAR_CALL_CHARS);
#else
	(void)c;
#endif
}

static void v_start(const dstar_call_t *c, void *ctx)
{
	(void)ctx;
#if CONFIG_APRS && CONFIG_POSITION
	pos_src[0] = '\0';
#endif
	STORE(pos_ok, false);
	p25VoiceHooks()->rx_start(NULL, NULL);
	caller(c);
}

static void v_update(const dstar_call_t *c, void *ctx)
{
	(void)ctx;
	caller(c);
}

static void v_voice(const uint8_t voice[DSTAR_VOICE_BYTES], bool first, void *ctx)
{
	uint8_t b[P25_IMBE_BYTES];	// the path copies a P25 frame's bytes: the 2400 bit/s frame in the first 9

	(void)first;
	(void)ctx;
	memcpy(b, voice, DSTAR_VOICE_BYTES);
	memset(b + DSTAR_VOICE_BYTES, 0, sizeof b - DSTAR_VOICE_BYTES);
	p25VoiceHooks()->rx_voice(b, 0, NULL);
}

static void v_end(void *ctx)
{
	(void)ctx;
	p25VoiceHooks()->rx_end(NULL);
}

static void v_data(const uint8_t *line, unsigned n, void *ctx)
{
	(void)ctx;
#if CONFIG_APRS && CONFIG_POSITION
	int32_t lat, lon;
	uint32_t s;

	if (!LOAD(dprs) || pos_src[0] == '\0' || dstar_position_parse(line, n, pos_src, &lat, &lon) != DSTAR_POS_FIX)
		return;
	s = LOAD(pos_seq);
	STORE(pos_seq, s + 1u);
	pos_lat = lat;
	pos_lon = lon;
	STORE(pos_seq, s + 2u);
	STORE(pos_ok, true);
	STORE(pos_count, LOAD(pos_count) + 1u);
#else
	(void)line;
	(void)n;
#endif
}

#if CONFIG_DSTAR_TX
// The encoder's next frame (provider's task): P25's voice path queues the mic's 2400 bit/s frames
static bool v_tx(uint8_t voice[DSTAR_VOICE_BYTES], void *ctx)
{
	uint8_t b[P25_IMBE_BYTES];

	(void)ctx;
	if (!p25VoiceHooks()->tx_voice(b, NULL))
		return false;
	memcpy(voice, b, DSTAR_VOICE_BYTES);
	return true;
}
#define V_TX	v_tx
#else
#define V_TX	NULL
#endif

static const dstar_engine_hooks_t voice_hooks = { v_start, v_update, v_voice, v_end, v_data, V_TX };

// The memory: 8-aligned and large enough, else none
static void *mem_get(void *(*get)(size_t *), size_t need)
{
	size_t len = 0;
	void *m = get(&len);

	if (m == NULL || len < need || ((uintptr_t)m & 7u) != 0)
		return NULL;
	return m;
}

bool radio_dstar_begin(const channel_t *ch, uint16_t number)
{
	p25_voice_mem_t *vm;

	radio_dstar_end();
	stats.begins++;
	radio_dstar_apply(ch, number);
	eng = mem_get(radio_dstar_engine_mem, sizeof(dstar_engine_t));
	vm = mem_get(radio_dstar_voice_mem, sizeof(p25_voice_mem_t));
	if (eng == NULL || vm == NULL || board.air == NULL || dstar_engine_fit(board.air) == 0) {
		eng = NULL;
		stats.begin_fails++;
		return false;
	}
	p25VoiceBegin2400(vm, DSTAR_VOICE_PRIME, RX_AGC_P25);	// before the engine: its first call may come at once
	STORE(pos_ok, false);
	if (!dstar_engine_begin(eng, board.air, &voice_hooks, NULL)) {
		p25VoiceEnd();
		eng = NULL;
		stats.begin_fails++;
		return false;
	}
	memset(&eng_base, 0, sizeof eng_base);
	p25VoiceGetStats(&voice_base);	// its counters run on across begins: what moved from here
	calls_base = chunks_base = tx_calls_base = filler_base = under_base = syms_base = 0;
	kept_msg_call = 0;	// a new engine counts its calls from 0
	return true;
}

void radio_dstar_end(void)
{
	if (eng == NULL)
		return;
	dstar_engine_end(eng);	// the provider closed: no hook runs after this
	p25VoiceEnd();		// the stream stops
	eng = NULL;
}

bool radio_dstar_running(void)
{
	return eng != NULL;
}

bool radio_dstar_streaming(void)
{
	return eng != NULL && p25VoiceStreaming();
}

void radio_dstar_retuned(void)
{
	if (eng != NULL)
		dstar_engine_retuned(eng);
}

// The engine's and the voice path's counters into ours; the engine's restart with it, so ours add what moved
static void count(const dstar_engine_view_t *ev)
{
	const dstar_engine_stats_t *e = &ev->stats;
	uint32_t chunks = eng->av.session.stats.rx_chunks;
	p25_voice_stats_t v;

	stats.air.rx_calls += ev->rx_calls - calls_base;
	stats.air.rx_chunks += chunks - chunks_base;
	calls_base = ev->rx_calls;
	chunks_base = chunks;
#if CONFIG_DSTAR_TX
	const air_session_t *a = &eng->av.session;

	stats.air.tx_calls += ev->tx_calls - tx_calls_base;
	stats.air.tx_filler += ev->tx_filler - filler_base;
	stats.air.tx_underruns += a->stats.tx_underruns - under_base;
	stats.air.tx_syms += a->stats.tx_syms - syms_base;
	tx_calls_base = ev->tx_calls;
	filler_base = ev->tx_filler;
	under_base = a->stats.tx_underruns;
	syms_base = a->stats.tx_syms;
	if (ev->tx_calls != 0) {
		stats.tx_frames = ev->tx_frames;	// the engine's last transmission (kept when the engine stops)
		stats.tx_slow_hdr = ev->tx_slow_hdr;
		stats.tx_slow_msg = ev->tx_slow_msg;
		stats.tx_slow_dprs = ev->tx_slow_dprs;
	}
#endif
#define ADD(f) stats.f += e->f - eng_base.f
	ADD(headers); ADD(hdr_fail); ADD(hdr_fixed); ADD(late); ADD(frames); ADD(ends); ADD(lost);
#undef ADD
	eng_base = *e;
	p25VoiceGetStats(&v);
	stats.v_frames += v.rx_frames - voice_base.rx_frames;
	stats.v_bad += v.rx_bad - voice_base.rx_bad;
	stats.v_bits += v.rx_bit_errors - voice_base.rx_bit_errors;
	stats.v_concealed += v.rx_concealed - voice_base.rx_concealed;
	stats.v_underruns += v.rx_underruns - voice_base.rx_underruns;
	stats.v_overflows += v.rx_overflows - voice_base.rx_overflows;
	voice_base = v;
	stats.positions = LOAD(pos_count);
}

// What this call brought into kept: a message (the stream hands on only a complete one) taken again in each call
// that sends it, so its time is the last time heard; a position each time D-PRS gives a checked one
static void keep(const radio_dstar_view_t *n, uint32_t rx_calls, uint32_t now)
{
	bool msg = n->msg[0] != '\0' && (rx_calls != kept_msg_call || strcmp(n->msg, kept.msg) != 0 ||
		strcmp(n->my, kept.msg_my) != 0);
	uint32_t c = LOAD(pos_count);
	bool pos = (n->flags & RADIO_DSTAR_POS) != 0 && c != kept_pos_count;

	if (!msg && !pos)
		return;
	uint32_t s = kept_seq;
	STORE(kept_seq, s + 1u);
	if (msg) {
		kept_msg_call = rx_calls;
		memcpy(kept.msg, n->msg, sizeof kept.msg);
		memcpy(kept.msg_my, n->my, sizeof kept.msg_my);
		kept.msg_ms = now;
	}
	if (pos) {
		kept_pos_count = c;
		kept.pos = true;
		memcpy(kept.pos_my, n->my, sizeof kept.pos_my);
		kept.lat_e7 = n->lat_e7;
		kept.lon_e7 = n->lon_e7;
		kept.pos_ms = now;
	}
	STORE(kept_seq, s + 2u);
}

bool radio_dstar_last(radio_dstar_last_t *out)
{
	for (int tries = 0; tries < 4; tries++) {
		uint32_t s = LOAD(kept_seq);

		if (s & 1u)
			continue;
		*out = kept;
		if (LOAD(kept_seq) == s)
			return true;
	}
	memset(out, 0, sizeof *out);	// the radio task kept writing: nothing this time
	return false;
}

// The caller's position, if one came in this call (radio task)
static bool position(int32_t *lat, int32_t *lon)
{
	for (int tries = 0; tries < 4; tries++) {
		uint32_t s = LOAD(pos_seq);

		if (!LOAD(pos_ok))
			return false;
		if (s & 1u)
			continue;
		*lat = pos_lat;
		*lon = pos_lon;
		if (LOAD(pos_seq) == s)
			return true;
	}
	return false;
}

bool radio_dstar_poll(radio_dstar_view_t *v)
{
	dstar_engine_view_t ev;
	radio_dstar_view_t n;

	if (eng == NULL) {
		n = *v;		// the last call heard stays
		n.flags &= (uint8_t)(RADIO_DSTAR_LATE | RADIO_DSTAR_HDR | RADIO_DSTAR_RPT | RADIO_DSTAR_POS);
	} else {
		p25VoicePoll();
		dstar_engine_view(eng, &ev);
		count(&ev);
		memset(&n, 0, sizeof n);
		n.flags = RADIO_DSTAR_ON;
		if (ev.rx_active) {
			n.flags |= RADIO_DSTAR_RX;
			if (ev.rx_played)
				n.flags |= RADIO_DSTAR_PLAYED;
		}
		if (ev.rx.late)
			n.flags |= RADIO_DSTAR_LATE;
		if (ev.rx.have_header) {
			n.flags |= RADIO_DSTAR_HDR;
			if (ev.rx.h.flags[0] & DSTAR_FLAG_REPEATER)
				n.flags |= RADIO_DSTAR_RPT;
			field(n.my, ev.rx.h.my, DSTAR_CALL_CHARS);
			field(n.suffix, ev.rx.h.suffix, DSTAR_SUFFIX_CHARS);
			field(n.ur, ev.rx.h.ur, DSTAR_CALL_CHARS);
			field(n.rpt1, ev.rx.h.rpt1, DSTAR_CALL_CHARS);
			field(n.rpt2, ev.rx.h.rpt2, DSTAR_CALL_CHARS);
		}
		memcpy(n.msg, ev.rx.msg, sizeof n.msg);
		n.msg[RADIO_DSTAR_MSG] = '\0';
		if (dprs && position(&n.lat_e7, &n.lon_e7))
			n.flags |= RADIO_DSTAR_POS;
		n.tx = ev.tx;
		keep(&n, ev.rx_calls, hal_millis());
	}
#if CONFIG_DSTAR_TX
	if (no_call)
		n.flags |= RADIO_DSTAR_NO_CALL;
	else
		n.flags &= (uint8_t)~RADIO_DSTAR_NO_CALL;
#endif
	n.fit = (uint16_t)radio_dstar_fit();
	bool changed = memcmp(&n, v, sizeof n) != 0;
	*v = n;
	return changed;
}

#if CONFIG_DSTAR_TX
// ── Transmit (docs/spec/dstar.md 11), radio_m17.c's shape: the voice path encodes from prepare, so the encoder's
// first frames are ready when the frames after the header want them ──
static bool dstar_no_tx(void)
{
	return eng != NULL && (eng->av.session.fit & AIR_FIT_TX) == 0;
}

// Send D-PRS: our position as a GPS-A line, when the setting is on and there is a position
static void tx_dprs(void)
{
	tx_d.dprs_len = 0;
#if CONFIG_APRS && CONFIG_POSITION
	position_fix_t fix;
	char pos[DSTAR_DPRS_MAX];

	if (!dprs_tx || position_fix(&fix, hal_millis()) == POSITION_SRC_NONE)
		return;
	aprs_report_t rep = {
		.pos = { .lat = fix.lat, .lon = fix.lon, .course = APRS_COURSE_NONE, .speed_kn = APRS_SPEED_NONE,
			 .alt_m = APRS_ALT_NONE, .sym_table = '/', .sym_code = '[' },
		.ambiguity = position_ambiguity(),
	};
	if (aprs_build_position(&rep, pos, sizeof pos) > 0)
		tx_d.dprs_len = dstar_dprs_line(tx_d.dprs, tx_h.my, pos);
#endif
}

static bool dstar_tx_prepare(void)
{
	if (eng == NULL || no_call)
		return false;
	tx_dprs();
	if (!dstar_engine_tx_prepare(eng, &tx_h, &tx_d))
		return false;
	p25VoiceTx(true);
	return true;
}

static bool dstar_tx_go(void)
{
	return eng != NULL && dstar_engine_tx_go(eng);
}

static void dstar_tx_stop(void)
{
	if (eng != NULL) {
		p25VoiceTx(false);
		dstar_engine_tx_stop(eng);
	}
}

static void dstar_tx_abort(void)
{
	if (eng != NULL) {
		p25VoiceTx(false);
		dstar_engine_tx_abort(eng);
	}
}

static uint8_t dstar_tx_state(void)
{
	return eng != NULL ? (uint8_t)dstar_engine_tx_state(eng) : (uint8_t)AIR_TX_IDLE;
}

static void dstar_tx_clear(void)
{
	if (eng != NULL) {
		p25VoiceTx(false);
		dstar_engine_tx_clear(eng);
	}
}

// At AIR_TX_DONE: the provider's path ended the transmission early (air_session_tx_failed)
static bool dstar_tx_failed(void)
{
	return eng != NULL && air_session_tx_failed(&eng->av.session);
}

const radio_air_ops_t radio_dstar_air = {
	radio_dstar_running, dstar_no_tx, dstar_tx_prepare, dstar_tx_go, dstar_tx_stop, dstar_tx_abort, dstar_tx_state,
	dstar_tx_clear, dstar_tx_failed,
};
#else
// ── Transmit: none (CONFIG_DSTAR_TX off). PTT is refused before anything is queued ──
static bool dstar_no_tx(void)
{
	return true;
}

static bool dstar_tx_false(void)
{
	return false;
}

static void dstar_tx_none(void)
{
}

static uint8_t dstar_tx_state(void)
{
	return (uint8_t)AIR_TX_IDLE;
}

const radio_air_ops_t radio_dstar_air = {
	radio_dstar_running, dstar_no_tx, dstar_tx_false, dstar_tx_false, dstar_tx_none, dstar_tx_none, dstar_tx_state,
	dstar_tx_none, dstar_tx_false,
};
#endif

void radio_dstar_stats(radio_dstar_stats_t *out)
{
	*out = stats;
}

#if CONFIG_DSTAR_TX
void radio_dstar_tx_info(radio_dstar_tx_info_t *out)
{
	out->msg = tx_d.msg[0] != '\0';
	out->dprs_on = dprs_tx;
	out->dprs_len = tx_d.dprs_len;
}
#endif

void radio_dstar_reset_stats(void)
{
	memset(&stats, 0, sizeof stats);
	STORE(pos_count, 0u);
	kept_pos_count = 0;	// the next position counts 1 again
}

#endif	// CONFIG_DSTAR
