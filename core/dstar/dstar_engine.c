// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// D-STAR DV on a channel (dstar_engine.h), on the shared voice engine (air_voice.h). The shape is m17_engine.c's;
// the framer's hooks are here, since the stream (dstar_stream.c) takes whole frames; the transmit call layer is
// dstar_tx.c.
#include "config.h"
#include "dstar_engine.h"

#include <stddef.h>
#include <string.h>

#include "../air/air_syms.h"

// Superframes in a row without their data sync before the signal counts as lost: one may go missing in a fade. The
// call ends at most two superframes (840 ms) after the signal stops without its end pattern
#define LOST_UNITS	3u

uint32_t dstar_engine_fit(const hal_air_t *air)
{
	return air_session_fit(air, &dstar_air_mode);
}

// ── The stream's callbacks (provider's task) ──
static void publish(dstar_engine_t *e, bool start)
{
	air_voice_event_t ev = air_voice_rx_fields(&e->av, &e->call, start, true, &e->heard, sizeof e->heard);

	if (ev == AIR_VOICE_START) {
		e->first = true;
		if (e->hooks.rx_start)
			e->hooks.rx_start(&e->call, e->ctx);
	} else if (ev == AIR_VOICE_UPDATE && e->hooks.rx_update) {
		e->hooks.rx_update(&e->call, e->ctx);
	}
}

static void on_start(const dstar_header_t *h, void *ctx)
{
	dstar_engine_t *e = ctx;

	memset(&e->call, 0, sizeof e->call);
	e->call.inverted = e->inv;
	if (h) {
		e->call.h = *h;
		e->call.have_header = true;
	} else {
		e->call.late = true;
		e->stats.late++;
	}
	publish(e, true);
}

static void on_header(const dstar_header_t *h, void *ctx)
{
	dstar_engine_t *e = ctx;

	e->call.h = *h;
	e->call.have_header = true;
	publish(e, false);
}

static void on_voice(const uint8_t voice[DSTAR_VOICE_BYTES], void *ctx)
{
	dstar_engine_t *e = ctx;

	e->stats.frames++;
	if (air_voice_rx_voice(&e->av) && e->hooks.rx_voice) {
		e->hooks.rx_voice(voice, e->first, e->ctx);
		e->first = false;
	}
}

static void on_end(void *ctx)
{
	dstar_engine_t *e = ctx;

	if (air_voice_rx_end(&e->av) == AIR_VOICE_END && e->hooks.rx_end)
		e->hooks.rx_end(e->ctx);
}

static void on_message(const char text[DSTAR_MSG_CHARS + 1], void *ctx)
{
	dstar_engine_t *e = ctx;

	if (strcmp(e->call.msg, text) == 0)
		return;
	memcpy(e->call.msg, text, sizeof e->call.msg);
	publish(e, false);
}

static void on_data(const uint8_t *line, unsigned n, void *ctx)
{
	dstar_engine_t *e = ctx;

	if (e->hooks.rx_data)
		e->hooks.rx_data(line, n, e->ctx);
}

static const dstar_stream_ops_t stream_ops = { on_start, on_header, on_voice, on_end, on_message, on_data };

// ── The framer's hooks (provider's task) ──
static bool is_hdr(uint8_t id) { return id == DSTAR_SID_HDR || id == DSTAR_SID_HDR_INV; }
static bool is_data(uint8_t id) { return id == DSTAR_SID_DATA || id == DSTAR_SID_DATA_INV; }

// A header piece: its coded bits' soft values, in the sense sent; from the hard symbols when the provider gives none
static void hdr_piece(dstar_engine_t *e, const air_frame_t *f)
{
	for (uint16_t i = 0; i < f->nsyms; i++) {
		uint16_t at = (uint16_t)(f->offset + i);
		int v;

		if (at < DSTAR_HDR_PATTERN_SYMS || at >= DSTAR_HDR_UNIT_SYMS)
			continue;
		if (f->soft)
			v = f->soft[i];
		else
			v = (air_sym_get(f->hard, i) & 2u) ? -AIR_SOFT_OUTER : AIR_SOFT_OUTER;
		if (e->inv)
			v = -v;
		e->hdr[at - DSTAR_HDR_PATTERN_SYMS] = (int8_t)(v < -127 ? -127 : v > 127 ? 127 : v);
	}
}

static void hdr_done(dstar_engine_t *e)
{
	int fixed = dstar_header_decode(e->hdr, &e->work, &e->cur_h);

	if (fixed < 0) {
		// Noise, or a header lost: the data sync of the frame after it still finds the call
		e->stats.hdr_fail++;
		return;
	}
	e->stats.hdr_fixed += (uint32_t)fixed;
	if (dstar_stream_header(&e->stream, &e->cur_h))
		e->stats.headers++;
}

// At a unit's first frame: what it is and how long. A late join takes two data syncs a superframe apart: one 24-bit
// match with an error turns up in noise every minute or so, two in a row are rare as the header's FCS
static uint16_t rx_head(const air_frame_t *f, void *ctx)
{
	dstar_engine_t *e = ctx;
	bool sync = !(f->flags & AIR_FRAME_NO_SYNC), pending = e->pending;

	e->hdr_unit = e->skip_unit = e->pending = false;
	if (sync && is_hdr(f->sync_id)) {
		e->inv = DSTAR_SID_INVERTED(f->sync_id);
		e->hdr_unit = true;
		return DSTAR_HDR_UNIT_SYMS;
	}
	if (sync && is_data(f->sync_id)) {
		bool inv = DSTAR_SID_INVERTED(f->sync_id);

		if (!e->stream.in_call && (!pending || inv != e->inv))
			e->pending = e->skip_unit = true;
		e->inv = inv;
		return DSTAR_SF_UNIT_SYMS;
	}
	// Frame 0's data sync missed: a superframe of the call in hand, else nothing of ours
	return e->stream.in_call ? DSTAR_SF_UNIT_SYMS : 0;
}

// A piece of a unit: a voice frame, or a part of the header
static void rx_frame(const air_frame_t *f, void *ctx)
{
	dstar_engine_t *e = ctx;
	uint8_t frame[DSTAR_FRAME_BYTES];

	if (e->hdr_unit) {
		hdr_piece(e, f);
		if (f->offset + f->nsyms == DSTAR_HDR_UNIT_SYMS)
			hdr_done(e);
		return;
	}
	if (e->skip_unit || f->nsyms != DSTAR_FRAME_BITS)
		return;		// the second test never passes: a superframe is whole frames: a superframe is whole frames, the buffer one frame
	memset(frame, 0, sizeof frame);
	for (uint16_t i = 0; i < DSTAR_FRAME_BITS; i++) {
		bool one = !(air_sym_get(f->hard, i) & 2u);

		if (one != e->inv)
			frame[i >> 3] |= (uint8_t)(1u << (i & 7u));
	}
	if (e->stream.in_call && dstar_end_errs(frame) <= 3)
		e->stats.ends++;
	dstar_stream_frame(&e->stream, frame, f->offset == 0 && !(f->flags & AIR_FRAME_NO_SYNC) && is_data(f->sync_id));
}

static void rx_lost(void *ctx)
{
	dstar_engine_t *e = ctx;

	if (e->stream.in_call)
		e->stats.lost++;
	dstar_stream_reset(&e->stream);
}

const air_mode_t dstar_air_mode = {
	.name = "D-STAR",
	.profile = DSTAR_AIR_PROFILE,
	// A unit a superframe long: the framer counts a unit without its sync as a miss, and searches every pattern
	// anywhere after one, which random voice bits match now and then. The data sync ends frame 0, so the whole frame
	// is in before the hook can see it
	.frame_syms = DSTAR_SF_UNIT_SYMS,
	.head_syms = DSTAR_FRAME_BITS,
	.lost_frames = LOST_UNITS,
	.head = rx_head,
	.rx_frame = rx_frame,
	.rx_lost = rx_lost,
};

#if CONFIG_DSTAR_TX
// ── Transmit: the call layer behind air_voice's tx_fill ──
static uint16_t t_ready(void *t, uint16_t *first) { return dstar_tx_ready(t, first); }
static const uint8_t *t_syms(void *t) { return dstar_tx_syms(t); }
static void t_sent(void *t, uint16_t n) { dstar_tx_sent(t, n); }
static bool t_done(void *t) { return dstar_tx_done(t); }
static bool t_voice(void *t, const uint8_t *v) { return dstar_tx_voice(t, v); }
static void t_end(void *t, const uint8_t *silence) { (void)silence; dstar_tx_end(t); }

static int8_t t_next(void *eng, uint8_t v[AIR_VOICE_FRAME_MAX])
{
	dstar_engine_t *e = eng;

	if (!e->hooks.tx_voice)
		return -1;
	return e->hooks.tx_voice(v, e->ctx) ? 1 : 0;
}

static const uint8_t *t_silence(void *eng)
{
	(void)eng;
	return dstar_silence;
}
#else
// ── Transmit: none (CONFIG_DSTAR_TX off). The session's transmit side refuses every step ──
static uint16_t t_ready(void *t, uint16_t *first) { (void)t; *first = 0; return 0; }
static const uint8_t *t_syms(void *t) { (void)t; return NULL; }
static void t_sent(void *t, uint16_t n) { (void)t; (void)n; }
static bool t_done(void *t) { (void)t; return true; }
static bool t_voice(void *t, const uint8_t *v) { (void)t; (void)v; return false; }
static void t_end(void *t, const uint8_t *silence) { (void)t; (void)silence; }
static int8_t t_next(void *eng, uint8_t v[AIR_VOICE_FRAME_MAX]) { (void)eng; (void)v; return -1; }
static const uint8_t *t_silence(void *eng) { (void)eng; return NULL; }
#endif

_Static_assert(DSTAR_VOICE_BYTES <= AIR_VOICE_FRAME_MAX, "a D-STAR voice field fits air_voice's frame");
_Static_assert(offsetof(dstar_engine_t, av) == 0, "air_voice_t first: tx_fill reaches the engine from it");
_Static_assert(DSTAR_SF_UNIT_SYMS % DSTAR_FRAME_BITS == 0, "a superframe is whole frames: each piece one");
#if CONFIG_DSTAR_TX
#define TX_AT	offsetof(dstar_engine_t, tx)
#else
#define TX_AT	0
#endif
static const air_voice_tx_ops_t tx_ops = {
	TX_AT, t_ready, t_syms, t_sent, t_done, t_voice, t_end, t_next, t_silence,
};

bool dstar_engine_begin(dstar_engine_t *e, const hal_air_t *air, const dstar_engine_hooks_t *hooks, void *ctx)
{
	memset(e, 0, sizeof *e);
	e->hooks = *hooks;
	e->ctx = ctx;
	dstar_stream_init(&e->stream, &stream_ops, e);
	return air_voice_open(&e->av, air, &dstar_air_mode, e, e->frame, e->soft, DSTAR_FRAME_BITS, &tx_ops);
}

void dstar_engine_end(dstar_engine_t *e)
{
	air_voice_close(&e->av);
}

void dstar_engine_retuned(dstar_engine_t *e)
{
	air_voice_retuned(&e->av);
	// The call in hand was on the old frequency and ends here, as a lost signal does: from the task that retunes, as
	// the framer's reset above (p25_engine.c does the same for a trunked receiver)
	rx_lost(e);
}

void dstar_engine_view(const dstar_engine_t *e, dstar_engine_view_t *out)
{
	air_voice_view_t v;

	air_voice_view(&e->av, &v, &e->heard, &out->rx, sizeof out->rx);
	out->rx_active = v.rx_active;
	out->rx_played = v.rx_played;
	out->tx = v.tx;
	out->rx_calls = v.rx_calls;
	out->tx_calls = v.tx_calls;
	out->tx_filler = v.tx_filler;
#if CONFIG_DSTAR_TX
	out->tx_frames = e->tx.frames;
	out->tx_slow_hdr = e->tx.slow_hdr;
	out->tx_slow_msg = e->tx.slow_msg;
	out->tx_slow_dprs = e->tx.slow_dprs;
#else
	out->tx_frames = 0;
	out->tx_slow_hdr = out->tx_slow_msg = out->tx_slow_dprs = 0;
#endif
	out->stats = e->stats;
}

#if CONFIG_DSTAR_TX
bool dstar_engine_tx_prepare(dstar_engine_t *e, const dstar_header_t *h, const dstar_tx_data_t *d)
{
	if (!air_voice_tx_can(&e->av, true))
		return false;
	if (air_voice_tx_begin(&e->av)) {
		dstar_tx_begin(&e->tx, h, d);
		air_session_tx_lead_in(&e->av.session, DSTAR_TX_LEAD_BYTE, DSTAR_TX_LEAD_MS);
	}
	return air_voice_tx_prime(&e->av);
}

bool dstar_engine_tx_go(dstar_engine_t *e)
{
	return air_voice_tx_go(&e->av);
}

void dstar_engine_tx_stop(dstar_engine_t *e)
{
	air_voice_tx_stop(&e->av);
}

void dstar_engine_tx_abort(dstar_engine_t *e)
{
	air_voice_tx_abort(&e->av);
}

air_tx_state_t dstar_engine_tx_state(const dstar_engine_t *e)
{
	return air_voice_tx_state(&e->av);
}

void dstar_engine_tx_clear(dstar_engine_t *e)
{
	air_voice_tx_clear(&e->av);
}
#endif	// CONFIG_DSTAR_TX
