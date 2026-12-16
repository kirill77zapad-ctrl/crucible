// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// A YSF DN voice call (ysf.h, docs/spec/ysf.md 4): on receive, the frames of ysf_rx.c become a call with
// its fields and its voice frames in order; on transmit, the frames are built and released symbol by symbol.
#include "ysf.h"

#include <string.h>

#include "config.h"
#include "../air/air_syms.h"

// ── Fields ──
#define CM_RADIO_ID	1	// call mode a radio sends with a destination of "*****" and its radio ID (ysf.md 4.2)
#define CS_RADIO	2	// callsign information every radio heard sends

static void field_put(uint8_t out[YSF_CS_LEN], const char *s)
{
	uint8_t i = 0;

	for (; i < YSF_CS_LEN && s[i]; i++)
		out[i] = (uint8_t)((s[i] >= 'a' && s[i] <= 'z') ? s[i] - 'a' + 'A' : s[i]);
	for (; i < YSF_CS_LEN; i++)
		out[i] = ' ';
}

// A received field as text: printable characters only, trailing spaces dropped
static bool field_get(char out[YSF_CS_LEN + 1], const uint8_t in[YSF_CS_LEN])
{
	char t[YSF_CS_LEN + 1];
	int8_t n = YSF_CS_LEN;

	for (uint8_t i = 0; i < YSF_CS_LEN; i++)
		t[i] = (in[i] >= 0x20 && in[i] < 0x7F) ? (char)in[i] : ' ';
	while (n > 0 && t[n - 1] == ' ')
		n--;
	t[n] = '\0';
	if (!strcmp(t, out))
		return false;
	memcpy(out, t, (size_t)n + 1);
	return true;
}

static bool id_char(uint8_t c)
{
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z');
}

// A radio ID in the last five characters of a field: false when they aren't one, or it is the one we have
static bool id_get(char out[YSF_ID_LEN + 1], const uint8_t in[YSF_CS_LEN])
{
	for (uint8_t i = 0; i < YSF_ID_LEN; i++)
		if (!id_char(in[5 + i]))
			return false;
	if (!memcmp(out, in + 5, YSF_ID_LEN) && out[YSF_ID_LEN] == '\0')
		return false;
	memcpy(out, in + 5, YSF_ID_LEN);
	out[YSF_ID_LEN] = '\0';
	return true;
}

static void dst_field(const ysf_tx_id_t *id, uint8_t out[YSF_CS_LEN])
{
	memset(out, '*', 5);
	for (uint8_t i = 0; i < YSF_ID_LEN; i++)
		out[5 + i] = id_char((uint8_t)id->radio_id[i]) ? (uint8_t)id->radio_id[i] : '0';
}

void ysf_dch_content(const ysf_tx_id_t *id, uint8_t fn, uint8_t out[YSF_DCH_BYTES])
{
	// FN 6: what one maker's radio sends there (recorded on air; its meaning is unknown, ysf.md 4.2)
	static const uint8_t fn6[YSF_DCH_BYTES] = { 0x01, 0x22, 0x61, 0x5F, 0x2B, 0x03, 0x11, 0x00, 0x00, 0x00 };

	memset(out, ' ', YSF_DCH_BYTES);
	switch (fn) {
	case 0:
		dst_field(id, out);
		break;
	case 1:
		field_put(out, id->callsign);
		break;
	case 5:
		dst_field(id, out);
		memset(out, ' ', 5);
		break;
	case 6:
		memcpy(out, fn6, sizeof fn6);
		break;
	default:
		break;		// downlink, uplink, remarks 1-2: spaces
	}
}

void ysf_head_csd(const ysf_tx_id_t *id, uint8_t csd1[YSF_CSD_BYTES], uint8_t csd2[YSF_CSD_BYTES])
{
	dst_field(id, csd1);
	field_put(csd1 + YSF_CS_LEN, id->callsign);
	memset(csd2, ' ', YSF_CSD_BYTES);
}

// ── Receive ──
static void call_start(ysf_call_rx_t *c, const ysf_rx_frame_t *f, bool late)
{
	memset(&c->call, 0, sizeof c->call);
	memset(&c->pos, 0, sizeof c->pos);
	c->ft = YSF_FT_DN;	// until its first communications frame says
	c->call.late = late;
	c->call.dgid = f->fich.dgid;
	c->call.dt = f->fich.dt;
	c->call.mr = f->fich.mr;
	c->call.rssi_dbm = f->rssi_dbm;
	c->active = true;
	c->stats.calls++;
	if (c->sink->start)
		c->sink->start(&c->call, c->ctx);
}

static void call_end(ysf_call_rx_t *c)
{
	if (!c->active)
		return;
	c->active = false;
	if (c->sink->end)
		c->sink->end(c->ctx);
}

static void changed(ysf_call_rx_t *c)
{
	if (c->sink->update)
		c->sink->update(&c->call, c->ctx);
}

// Destination and source, from the header's CSD1 or DCH FN 0 / 1. The destination of "*****" and a radio ID
// carries the caller's radio ID
static bool take_dst(ysf_call_rx_t *c, const uint8_t f[YSF_CS_LEN])
{
	bool ch = field_get(c->call.dst, f);

	if (!memcmp(f, "*****", 5))
		ch |= id_get(c->call.src_id, f);
	return ch;
}

// A position record's DCH (ysf.md 4.5): the caller's position when it ends the record
static bool take_pos(ysf_call_rx_t *c, uint8_t first, uint8_t fn, const uint8_t *d, uint8_t len)
{
#if CONFIG_YSF_POSITION
	int32_t lat, lon;

	if (!ysf_pos_rx(&c->pos, first, fn, d, len, &lat, &lon) || (c->call.pos && c->call.lat == lat && c->call.lon == lon))
		return false;
	c->call.pos = true;
	c->call.lat = lat;
	c->call.lon = lon;
	return true;
#else
	(void)c;
	(void)first;
	(void)fn;
	(void)d;
	(void)len;
	return false;
#endif
}

static void on_dch(ysf_call_rx_t *c, uint8_t fn, const uint8_t d[YSF_DCH_BYTES])
{
	bool ch = false;

	if (fn < YSF_POS_FN_DN)
		c->pos.next = 0;	// another cycle: a position record cut short stays so
	switch (fn) {
	case 0:
		ch = take_dst(c, d);
		break;
	case 1:
		ch = field_get(c->call.src, d);
		break;
	case 5:
		ch = id_get(c->call.src_id, d);	// remarks 3-4: the radio ID last
		break;
	case 6:
	case 7:
		ch = take_pos(c, YSF_POS_FN_DN, fn, d, YSF_DCH_BYTES);
		break;
	default:
		break;
	}
	if (ch)
		changed(c);
}

// The frame's VCH to the sink by the call's data type (ysf.md 3.4, 3.5). sub: a VW sub-header, whose VCH are only its
// last blocks
static void voice(ysf_call_rx_t *c, const ysf_rx_frame_t *f, bool sub)
{
	uint8_t n = 0;

	switch (c->call.dt) {
	case YSF_DT_VD2:
		for (; n < YSF_VCH_PER_FRAME; n++) {
			uint8_t bits[AMBE_PARAM_BITS], v[YSF_VOICE_BYTES];

			c->stats.vch_fixed += (uint32_t)ysf_vch_get(f->hard, f->soft, n, bits);
			ambeFecEncode(bits, v);
			c->stats.voice++;
			if (c->sink->voice)
				c->sink->voice(v, c->ctx);
		}
		return;
	case YSF_DT_VD1:
		// The DMR side's 72-bit frame as it is: its FEC is the voice path's (ambeFecDecode)
		for (; n < YSF_VCH_PER_FRAME; n++) {
			uint8_t v[YSF_VOICE_BYTES];

			ysf_vd1_vch_get(f->hard, n, v);
			c->stats.voice++;
			c->stats.vd1_frames++;
			if (c->sink->voice)
				c->sink->voice(v, c->ctx);
		}
		return;
#if CONFIG_YSF_VW
	case YSF_DT_VW:
		if (c->sink->vw == NULL)
			break;
		for (n = sub ? YSF_VW_SUB_VCH : 0; n < YSF_VCH_PER_FRAME; n++) {
			uint8_t imbe[YSF_VW_BYTES], errs = ysf_vw_get(f->hard, n, imbe);

			c->stats.voice++;
			c->stats.vw_frames++;
			c->stats.vw_fec_bits += errs & 15u;
			c->sink->vw(imbe, errs, c->ctx);
		}
		return;
#endif
	default:
		break;
	}
	(void)sub;
	c->stats.voice_held += YSF_VCH_PER_FRAME;
}

// V/D mode 1's DCH (ysf.md 3.5): FN 0 is the destination and the source; downlink, uplink and remarks (FN 1, 2) are
// not shown, and of the data units (FN 3-7) only a position is
static void on_vd1_dch(ysf_call_rx_t *c, uint8_t fn, const uint8_t d[YSF_CSD_BYTES])
{
	if (fn < YSF_POS_FN_VD1)
		c->pos.next = 0;
	if (fn != 0) {
		if (fn >= YSF_POS_FN_VD1 && take_pos(c, YSF_POS_FN_VD1, fn, d, YSF_CSD_BYTES))
			changed(c);
		return;
	}
	bool dst = take_dst(c, d), src = field_get(c->call.src, d + YSF_CS_LEN);

	if (dst || src)
		changed(c);
}

enum { WX_REPAIR_NONE, WX_REPAIR_WAIT, WX_REPAIR_CONFIRMED };

static void wx_begin(ysf_call_rx_t *c, bool late)
{
	ysf_wx_rx_begin(&c->wx);
	c->wx.late = late;
	c->wx_prev.fi = YSF_FI_HEADER;
	c->wx_repair = WX_REPAIR_NONE;
}

static bool wx_adjacent(const ysf_call_rx_t *c, const ysf_rx_frame_t *f)
{
	uint32_t elapsed = f->t_us - c->wx_prev_us;

	return !(f->flags & AIR_FRAME_NO_SYNC) && elapsed >= 95000u && elapsed <= 105000u;
}

static bool wx_next_matches(const ysf_call_rx_t *c, const ysf_rx_frame_t *f)
{
	const ysf_fich_t *p = &c->wx_prev, *n = &f->fich;

	return f->fich_errs >= 0 && wx_adjacent(c, f) && n->fn == p->fn + 2u &&
	       n->fi == p->fi && n->cs == p->cs && n->cm == p->cm && n->bn == p->bn && n->bt == p->bt &&
	       n->ft == p->ft && n->dev == p->dev && n->mr == p->mr && n->voip == p->voip &&
	       n->dt == p->dt && n->sql == p->sql && n->dgid == p->dgid;
}

static bool wx_repair_frame(ysf_call_rx_t *c, const ysf_rx_frame_t *f)
{
	ysf_wx_rx_t *r = &c->wx;
	ysf_fich_t expected = c->wx_prev;

	if (c->wx_repair != WX_REPAIR_NONE || !c->active || c->call.dt != YSF_DT_DATA ||
	    !r->on || r->broken || r->complete || r->hold_rooms || !ysf_wx_rx_room_list(r) ||
	    expected.fi != YSF_FI_COMMS || expected.dgid != c->call.dgid ||
	    r->fn < 2 || r->fn >= r->ft || expected.fn + 1u != r->fn ||
	    expected.bn != (r->blk & 3u) || expected.ft != r->ft || !wx_adjacent(c, f))
		return false;

	// Reuse FEC scratch before either payload decode. Two distinct CRC-valid FICH codewords cannot both agree
	// with these symbols outside their own 40-symbol windows (ysf.md 9.3).
	uint8_t *encoded = (uint8_t *)c->rx.work.soft;
	uint16_t first = YSF_HEAD_SYMS;

	expected.fn++;
	memset(encoded, 0, YSF_HEAD_SYMS / 4);
	ysf_fich_put(encoded, &expected);
	for (uint16_t i = YSF_FICH_SYM; i < YSF_HEAD_SYMS; i++) {
		if (air_sym_get(encoded, i) == air_sym_get(f->hard, i))
			continue;
		if (first == YSF_HEAD_SYMS)
			first = i;
		if (i - first >= 40)
			return false;
	}

	uint8_t c1[YSF_CSD_BYTES], c2[YSF_CSD_BYTES];

	if (ysf_csd_get(f->hard, f->soft, 0, &c->rx.work, c1) < 0 ||
	    ysf_csd_get(f->hard, f->soft, 1, &c->rx.work, c2) < 0)
		return false;
	(void)ysf_wx_rx_frame(r, expected.fn, expected.bn, expected.ft, c1, c2, 3);
	c->stats.data_frames++;
	c->wx_repair = WX_REPAIR_WAIT;
	c->wx_prev_us = f->t_us;
	return true;
}

static void on_data(ysf_call_rx_t *c, const ysf_rx_frame_t *f)
{
	uint8_t c1[YSF_CSD_BYTES], c2[YSF_CSD_BYTES], ok = 0;
	bool whole = false;
	bool opening = !c->active || c->call.dt != YSF_DT_DATA;

	c->stats.data_frames++;
	if (c->active && (c->call.dt != YSF_DT_DATA || f->fich.fi == YSF_FI_HEADER))
		call_end(c);		// a voice call's terminator was lost, or a new transmission's header came
	// A data transmission is a call without voice: the header's CSD1 names its source and destination as a voice
	// call's does, so it shows (and goes into the list of calls heard) like one
	if (!c->active && f->fich.fi != YSF_FI_TERM) {
		call_start(c, f, f->fich.fi != YSF_FI_HEADER);
		if (f->fich.fi == YSF_FI_HEADER) {
			int errs = ysf_csd_get(f->hard, f->soft, 0, &c->rx.work, c1);

			if (errs < 0) {
				c->stats.csd_fail++;
			} else {
				c->stats.fec_bits += (uint32_t)errs;
				bool dst = take_dst(c, c1), src = field_get(c->call.src, c1 + YSF_CS_LEN);

				if (dst || src)
					changed(c);
			}
		}
	}
	switch (f->fich.fi) {
	case YSF_FI_HEADER:
		wx_begin(c, false);
		return;
	case YSF_FI_COMMS:
		if (!c->wx.on) {
			// FN 0 of block 0 repeats the addressing. A later start could omit payload.
			if (!opening || f->fich.fn != 0 || f->fich.bn != 0)
				return;
			wx_begin(c, true);
		}
		if (f->fich.dgid != c->call.dgid)
			c->wx.broken = true;
		ok = (uint8_t)((ysf_csd_get(f->hard, f->soft, 0, &c->rx.work, c1) >= 0) |
			       (ysf_csd_get(f->hard, f->soft, 1, &c->rx.work, c2) >= 0) << 1);
		whole = ysf_wx_rx_frame(&c->wx, f->fich.fn, f->fich.bn, f->fich.ft, c1, c2, ok);
		c->wx_prev = f->fich;
		c->wx_prev_us = f->t_us;
		if (f->flags & AIR_FRAME_NO_SYNC)
			c->wx_prev.fi = YSF_FI_HEADER;
		if (!whole || c->wx_repair != WX_REPAIR_NONE)
			return;
		break;
	case YSF_FI_TERM:
		if (c->wx.late || c->wx_repair != WX_REPAIR_NONE) {
			uint8_t last = c->wx.blk & 3u;
			bool next_block = c->wx.ft == 7 && f->fich.bn == ((last + 1u) & 3u);

			if ((!next_block && f->fich.bn != last) || f->fich.dgid != c->call.dgid)
				c->wx.broken = true;
		}
		break;
	default:
		return;
	}
	if (ysf_wx_rx_end(&c->wx)) {
		c->stats.wx_replies++;
		if (c->wx_repair == WX_REPAIR_CONFIRMED)
			c->stats.wx_recovered++;
		if (c->sink->wx)
			c->sink->wx(&c->wx.out, c->ctx);
	}
	if (f->fich.fi == YSF_FI_TERM)
		call_end(c);
}

static void on_frame(const ysf_rx_frame_t *f, void *ctx)
{
	ysf_call_rx_t *c = ctx;
	ysf_fec_work_t *w = &c->rx.work;
	uint8_t buf[YSF_CSD_BYTES];
	int errs;

	c->stats.frames++;
	if (f->rssi_dbm)
		c->call.rssi_dbm = f->rssi_dbm;
	if (c->wx_repair == WX_REPAIR_WAIT) {
		if (wx_next_matches(c, f))
			c->wx_repair = WX_REPAIR_CONFIRMED;
		else
			c->wx.broken = true;
	}
	if (f->fich_errs < 0) {
		c->stats.fich_fail++;
		if (wx_repair_frame(c, f))
			return;
		c->wx.broken = true;
		if (!c->active)
			return;
		if (c->call.dt == YSF_DT_VD2 && ysf_dch_get(f->hard, f->soft, w, buf) >= 0)
			on_dch(c, c->next_fn, buf);
		else if (c->call.dt == YSF_DT_VD1 && ysf_vd1_dch_get(f->hard, f->soft, w, buf) >= 0)
			on_vd1_dch(c, c->next_fn, buf);
		c->next_fn = (uint8_t)(c->next_fn >= c->ft ? 0 : c->next_fn + 1);
		voice(c, f, false);	// (a VW sub-header is a call's first frame, not one placed by its order)
		return;
	}
	c->stats.fec_bits += (uint32_t)f->fich_errs;
	// A data transmission (room data, ysf.md 9.3): no call, its frames to the reply being parsed
	if (f->fich.dt == YSF_DT_DATA) {
		on_data(c, f);
		return;
	}
	c->wx.on = false;
	switch (f->fich.fi) {
	case YSF_FI_HEADER:
		// A header inside a call: the old one's terminator was lost
		if (c->active)
			call_end(c);
		call_start(c, f, false);
		errs = ysf_csd_get(f->hard, f->soft, 0, w, buf);
		if (errs < 0) {
			c->stats.csd_fail++;
			break;
		}
		c->stats.fec_bits += (uint32_t)errs;
		bool dst = take_dst(c, buf), src = field_get(c->call.src, buf + YSF_CS_LEN);

		if (dst || src)
			changed(c);
		c->next_fn = 0;
		break;
	case YSF_FI_COMMS:
		if (!c->active)
			call_start(c, f, true);
		if (f->fich.dgid != c->call.dgid || f->fich.dt != c->call.dt || f->fich.mr != c->call.mr) {
			c->call.dgid = f->fich.dgid;
			c->call.dt = f->fich.dt;
			c->call.mr = f->fich.mr;
			changed(c);
		}
		c->ft = f->fich.ft;
		c->next_fn = (uint8_t)(f->fich.fn >= c->ft ? 0 : f->fich.fn + 1);
		if (f->fich.dt == YSF_DT_VD2 || f->fich.dt == YSF_DT_VD1) {
			errs = f->fich.dt == YSF_DT_VD2 ? ysf_dch_get(f->hard, f->soft, w, buf) :
							  ysf_vd1_dch_get(f->hard, f->soft, w, buf);
			if (errs < 0) {
				c->stats.dch_fail++;
				c->pos.next = 0;
			} else {
				c->stats.fec_bits += (uint32_t)errs;
				if (f->fich.dt == YSF_DT_VD2)
					on_dch(c, f->fich.fn, buf);
				else
					on_vd1_dch(c, f->fich.fn, buf);
			}
		}
		// A VW call's sub-header (FN 0, FT 1) carries CSD3 and two VCH; its content is not used (ysf.md 3.5)
		voice(c, f, f->fich.dt == YSF_DT_VW && f->fich.fn == 0 && f->fich.ft == 1);
		break;
	case YSF_FI_TERM:
		call_end(c);
		break;
	default:
		break;
	}
}

static void on_lost(void *ctx)
{
	ysf_call_rx_t *c = ctx;

	c->wx.on = false;
	c->wx_repair = WX_REPAIR_NONE;
	call_end(c);
}

void ysf_call_rx_init(ysf_call_rx_t *c, const ysf_call_sink_t *sink, void *ctx)
{
	memset(c, 0, sizeof *c);
	c->sink = sink;
	c->ctx = ctx;
	// (on_frame's context is c; the framer's is c->rx, the same address)
	ysf_rx_init(&c->rx, on_frame, on_lost, c);
}

// ── Transmit ──
enum { TX_PRE, TX_HEAD, TX_COMMS, TX_TERM, TX_DONE };

// A voice call's DCH cycle, its last FN; our position makes it one longer (ysf.md 4.4, 4.5)
static uint8_t cycle_ft(const ysf_call_tx_t *t)
{
	if (t->dt == YSF_DT_VD1)
		return t->pos ? YSF_FT_VD1_POS : YSF_FT_VD1;
	return t->pos ? YSF_FT_DN_POS : YSF_FT_DN;
}

static void fich_for(const ysf_call_tx_t *t, uint8_t fi, ysf_fich_t *f)
{
	memset(f, 0, sizeof *f);
	f->fi = fi;
	f->cs = CS_RADIO;
	f->cm = CM_RADIO_ID;
	f->fn = fi == YSF_FI_COMMS ? t->fn : 0;
	f->mr = t->id.mr;
	f->dt = t->data ? YSF_DT_DATA : t->dt;
	f->dgid = t->id.dgid;
	f->dev = t->narrow;
	if (t->data) {
		f->ft = t->data_ft;
		return;
	}
	// Each data type's cycle (ysf.md 4.4): DN FN 0-6; V/D mode 1 FN 0-2; one more each with our position; VW FN 0
	// throughout, FT 1 in its sub-header and 0 after it. V/D mode 1's and VW's FT follow the fork's reading of Yaesu's tables, unverified on air
	if (t->dt == YSF_DT_VW) {
		f->fn = 0;
		f->ft = fi == YSF_FI_COMMS && t->sub ? 1 : 0;
	} else {
		f->ft = cycle_ft(t);
	}
}

// V/D mode 1's DCH at FN 0-2: destination and source, then downlink and uplink, then remarks (ysf.md 3.5)
static void vd1_dch(const ysf_tx_id_t *id, uint8_t fn, uint8_t out[YSF_CSD_BYTES])
{
	uint8_t other[YSF_CSD_BYTES];

	if (fn == 0) {
		ysf_head_csd(id, out, other);
		return;
	}
	memset(out, ' ', YSF_CSD_BYTES);
}

// A data frame's two 20-byte channels: header, FN 0 and terminator carry the callsigns as a DN header does; FN 1 the
// remarks (our radio ID last) and data bytes 0-19; each later FN 40 bytes, space padded (ysf.md 9.1)
static void data_csd(const ysf_call_tx_t *t, uint8_t fi, uint8_t fn, uint8_t c1[YSF_CSD_BYTES], uint8_t c2[YSF_CSD_BYTES])
{
	if (fi != YSF_FI_COMMS || fn == 0) {
		ysf_head_csd(&t->id, c1, c2);
		return;
	}
	memset(c1, ' ', YSF_CSD_BYTES);
	memset(c2, ' ', YSF_CSD_BYTES);
	if (fn == 1) {
		dst_field(&t->id, c1 + YSF_CS_LEN);
		memset(c1 + YSF_CS_LEN, ' ', 5);
		memcpy(c2, t->data_buf, t->data_len < YSF_CSD_BYTES ? t->data_len : YSF_CSD_BYTES);
		return;
	}
	for (uint8_t i = 0; i < YSF_CSD_BYTES; i++) {
		unsigned at = 20u + (fn - 2u) * 40u + i;

		if (at < t->data_len && at < YSF_WX_CMD_MAX)
			c1[i] = t->data_buf[at];
		if (at + YSF_CSD_BYTES < t->data_len && at + YSF_CSD_BYTES < YSF_WX_CMD_MAX)
			c2[i] = t->data_buf[at + YSF_CSD_BYTES];
	}
}

static void tx_frame(ysf_call_tx_t *t, uint8_t state)
{
	ysf_fich_t f;
	uint8_t a[YSF_CSD_BYTES], b[YSF_CSD_BYTES];

	t->state = state;
	t->sent = 0;
	t->nvoice = 0;
	t->nsyms = YSF_FRAME_SYMS;
	switch (state) {
	case TX_PRE:
		memset(t->frame, 0x77, sizeof t->frame);	// +3 -3: the receivers' level and timing reference
		t->ready = YSF_FRAME_SYMS;
		break;
	case TX_HEAD:
	case TX_TERM:
		ysf_frame_begin(t->frame);
		fich_for(t, state == TX_HEAD ? YSF_FI_HEADER : YSF_FI_TERM, &f);
		ysf_fich_put(t->frame, &f);
		if (t->data)
			data_csd(t, f.fi, 0, a, b);
		else
			ysf_head_csd(&t->id, a, b);
		ysf_csd_put(t->frame, a, b);
		t->ready = YSF_FRAME_SYMS;
		break;
	case TX_COMMS:
		if (t->data) {
			ysf_frame_begin(t->frame);
			fich_for(t, YSF_FI_COMMS, &f);
			ysf_fich_put(t->frame, &f);
			data_csd(t, YSF_FI_COMMS, t->fn, a, b);
			ysf_csd_put(t->frame, a, b);
			t->ready = YSF_FRAME_SYMS;
			break;
		}
		// The DCH spreads over the blocks, so it is written first; each VCH releases its block. Nothing goes out
		// before the first VCH: an end that comes first sends the terminator right after the frame before
		ysf_frame_begin(t->frame);
		fich_for(t, YSF_FI_COMMS, &f);
		ysf_fich_put(t->frame, &f);
		switch (t->dt) {
		case YSF_DT_VD1:
			vd1_dch(&t->id, t->fn, a);
			if (t->pos && t->fn == YSF_POS_FN_VD1)
				memcpy(a, t->pos_rec, YSF_CSD_BYTES);
			ysf_vd1_dch_put(t->frame, a);
			break;
		case YSF_DT_VW:
			// The sub-header's DCH (CSD3, remarks 1-4) holds blocks 0-2: spaces, as receivers don't use it
			// (ysf.md 3.5); its voice is blocks 3 and 4. The frames after it are voice only
			if (t->sub) {
				memset(a, ' ', YSF_CSD_BYTES);
				ysf_vw_dch_put(t->frame, a);
				t->nvoice = YSF_VW_SUB_VCH;
			}
			break;
		default:
			ysf_dch_content(&t->id, t->fn, a);
			if (t->pos && t->fn >= YSF_POS_FN_DN)
				memcpy(a, t->pos_rec + (t->fn - YSF_POS_FN_DN) * YSF_DCH_BYTES, YSF_DCH_BYTES);
			ysf_dch_put(t->frame, a);
			break;
		}
		t->ready = 0;
		break;
	default:
		t->nsyms = t->ready = 0;
		break;
	}
}

void ysf_call_tx_begin(ysf_call_tx_t *t, const ysf_tx_id_t *id, uint8_t dt, bool narrow)
{
	memset(t, 0, sizeof *t);
	t->id = *id;
	t->dt = dt == YSF_DT_VD1 || (CONFIG_YSF_VW && dt == YSF_DT_VW) ? dt : YSF_DT_VD2;	// no VW: DN
	t->narrow = narrow;
	t->sub = t->dt == YSF_DT_VW;
	tx_frame(t, TX_PRE);
}

void ysf_call_tx_position(ysf_call_tx_t *t, const uint8_t rec[YSF_POS_REC_BYTES])
{
	if (t->data || t->dt == YSF_DT_VW)
		return;
	t->pos = true;
	memcpy(t->pos_rec, rec, YSF_POS_REC_BYTES);
}

uint16_t ysf_call_tx_ready(const ysf_call_tx_t *t, uint16_t *first)
{
	*first = t->sent;
	return (uint16_t)(t->ready - t->sent);
}

const uint8_t *ysf_call_tx_syms(const ysf_call_tx_t *t)
{
	return t->frame;
}

void ysf_call_tx_sent(ysf_call_tx_t *t, uint16_t n)
{
	t->sent = (uint16_t)(t->sent + n);
	if (t->sent < t->nsyms || t->state == TX_DONE)
		return;
	switch (t->state) {
	case TX_PRE:
		tx_frame(t, TX_HEAD);
		break;
	case TX_HEAD:
		t->fn = 0;
		tx_frame(t, t->ending ? TX_TERM : TX_COMMS);
		break;
	case TX_COMMS:
		if (t->data) {
			// The command's frames are FN 0 to its last, then the terminator
			if (t->fn >= t->data_ft) {
				tx_frame(t, TX_TERM);
			} else {
				t->fn++;
				tx_frame(t, TX_COMMS);
			}
			break;
		}
		t->sub = false;
		t->fn = (uint8_t)(t->fn >= cycle_ft(t) ? 0 : t->fn + 1);
		tx_frame(t, t->ending ? TX_TERM : TX_COMMS);
		break;
	default:
		tx_frame(t, TX_DONE);
		break;
	}
}

void ysf_call_tx_begin_data(ysf_call_tx_t *t, const ysf_tx_id_t *id, const uint8_t *data, uint8_t len)
{
	memset(t, 0, sizeof *t);
	t->id = *id;
	t->data = true;
	t->data_len = len < YSF_WX_CMD_MAX ? len : YSF_WX_CMD_MAX;
	memcpy(t->data_buf, data, t->data_len);
	// FN 1 holds 20 bytes, each later FN 40
	t->data_ft = 1;
	while (20u + (t->data_ft - 1u) * 40u < t->data_len && t->data_ft < 7)
		t->data_ft++;
	tx_frame(t, TX_PRE);
}

bool ysf_call_tx_wants_voice(const ysf_call_tx_t *t)
{
	return !t->data && t->state == TX_COMMS && t->nvoice < YSF_VCH_PER_FRAME;
}

bool ysf_call_tx_voice(ysf_call_tx_t *t, const uint8_t *v)
{
	uint8_t bits[AMBE_PARAM_BITS];
	uint16_t dch = 20;	// the next block's DCH part, which goes with this block

	if (!ysf_call_tx_wants_voice(t))
		return false;
	switch (t->dt) {
	case YSF_DT_VD1:
		ysf_vd1_vch_put(t->frame, t->nvoice, v);
		dch = 36;
		break;
#if CONFIG_YSF_VW
	case YSF_DT_VW:
		ysf_vw_put(t->frame, t->nvoice, v);
		dch = 0;
		break;
#endif
	default:
		ambeFecDecode(v, bits, NULL);
		ysf_vch_put(t->frame, t->nvoice, bits);
		break;
	}
	t->nvoice++;
	// Block n is whole with its VCH
	t->ready = t->nvoice < YSF_VCH_PER_FRAME ? (uint16_t)(YSF_BLOCK_SYM(t->nvoice) + dch) : YSF_FRAME_SYMS;
	return true;
}

void ysf_call_tx_end(ysf_call_tx_t *t, const uint8_t *silence)
{
	if (t->data)
		return;		// a data transmission ends by itself
	t->ending = true;
	// A communications frame with nothing on air yet is not sent at all
	if (t->state == TX_COMMS && t->ready == 0) {
		tx_frame(t, TX_TERM);
		return;
	}
	while (ysf_call_tx_voice(t, silence))
		;
}

bool ysf_call_tx_done(const ysf_call_tx_t *t)
{
	return t->state == TX_DONE;
}
