// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 lyra XE1POC
// Copyright (c) 2026 David Behnke
// D-STAR DV transmit (dstar_tx.h): a transmission's symbols for air_voice's call layer, and what its slow data
// carries. The slow data's schedule and the D-PRS line follow lyra XE1POC's GPL-3.0 fork (src/dstar/dv_frame.c
// dstar_slow_tx and dstar_dprs_packet, src/dstar/dv_engine.c); the symbols are built here a part at a time, as
// m17_call.c's transmit side does.
#include "config.h"
#if CONFIG_DSTAR_TX	// the whole file
#include "dstar_tx.h"

#include <string.h>

#include "../air/air_syms.h"

enum { TX_HEAD, TX_FRAME, TX_END, TX_DONE };

#define MSG_BLOCKS	4u	// the message: four five-character blocks, type 0x4n
#define SLOT_BYTES	5u	// a slow-data block's payload, over two frames
#define SLOTS		((DSTAR_FRAMES - 1u) / 2u)


// The frame sync after the preamble, earliest bit first
static const uint8_t frame_sync[DSTAR_HDR_SYNC_BITS] = { 1, 1, 1, 0, 1, 1, 0, 0, 1, 0, 1, 0, 0, 0, 0 };

void dstar_tx_message(char out[DSTAR_MSG_CHARS + 1], const char *text)
{
	unsigned n = 0, used = 0;

	for (; text && text[n] && n < DSTAR_MSG_CHARS; n++) {
		char c = text[n];

		out[n] = c < ' ' || c > '~' ? ' ' : c;
		if (out[n] != ' ')
			used = n + 1u;
	}
	if (!used) {
		memset(out, 0, DSTAR_MSG_CHARS + 1);
		return;
	}
	memset(out + n, ' ', DSTAR_MSG_CHARS - n);
	out[DSTAR_MSG_CHARS] = '\0';
}

uint8_t dstar_dprs_line(uint8_t out[DSTAR_DPRS_MAX], const uint8_t my[DSTAR_CALL_CHARS], const char *position)
{
	static const char route[] = ">APRS,DSTAR*:";
	static const char hex[] = "0123456789ABCDEF";
	size_t call = 0, pos = position ? strlen(position) : 0, n;
	uint16_t crc;

	while (call < DSTAR_CALL_CHARS && my[call] != ' ' && my[call] != '\0')
		call++;
	// "$$CRCxxxx," the callsign, the route, the position, CR
	if (!call || !pos || 10u + call + (sizeof route - 1u) + pos + 1u > DSTAR_DPRS_MAX)
		return 0;
	memcpy(out, "$$CRC0000,", 10);
	n = 10;
	memcpy(out + n, my, call);
	n += call;
	memcpy(out + n, route, sizeof route - 1u);
	n += sizeof route - 1u;
	memcpy(out + n, position, pos);
	n += pos;
	out[n++] = '\r';
	// The CRC covers what follows its comma, the CR included
	crc = dstar_fcs(out + 10, n - 10u);
	for (unsigned i = 0; i < 4; i++)
		out[5 + i] = (uint8_t)hex[(crc >> (12u - 4u * i)) & 15u];
	return (uint8_t)n;
}

// A superframe's room for the D-PRS line: the slots the message leaves
static unsigned dprs_room(const dstar_tx_data_t *d)
{
	return (SLOTS - (d->msg[0] ? MSG_BLOCKS : 0u)) * SLOT_BYTES;
}

static bool header_cycle(const dstar_tx_data_t *d, unsigned cycle)
{
	if (!d->msg[0] && !d->dprs_len)
		return true;
	return cycle != 0 && cycle * dprs_room(d) >= d->dprs_len;
}

unsigned dstar_slow_tx(const uint8_t raw[DSTAR_HDR_FCS_BYTES], const dstar_tx_data_t *d, unsigned seq, unsigned cycle,
	uint8_t slow[DSTAR_SLOW_BYTES])
{
	unsigned what = DSTAR_SLOW_MSG;

	uint8_t block[1 + SLOT_BYTES];
	unsigned slot, blocks = d->msg[0] ? MSG_BLOCKS : 0u;

	// The data first, so a short transmission still carries it; then a superframe of the header
	if (header_cycle(d, cycle)) {
		dstar_slow_header(raw, seq, slow);
		return DSTAR_SLOW_HDR;
	}
	memset(slow, 0x66, DSTAR_SLOW_BYTES);
	if (seq == 0 || seq >= DSTAR_FRAMES)
		return DSTAR_SLOW_FILL;
	slot = (seq - 1u) / 2u;
	memset(block, 0x66, sizeof block);
	if (slot < blocks) {
		block[0] = (uint8_t)(0x40u | slot);
		memcpy(block + 1, d->msg + slot * SLOT_BYTES, SLOT_BYTES);
	} else {
		unsigned at = cycle * dprs_room(d) + (slot - blocks) * SLOT_BYTES, n;

		if (at >= d->dprs_len)
			return DSTAR_SLOW_FILL;
		n = d->dprs_len - at;
		if (n > SLOT_BYTES)
			n = SLOT_BYTES;
		block[0] = (uint8_t)(0x30u | n);
		memcpy(block + 1, d->dprs + at, n);
		what = DSTAR_SLOW_DPRS;
	}
	// The odd frame carries the type and two bytes, the even one the other three
	memcpy(slow, block + ((seq & 1u) ? 0u : 3u), DSTAR_SLOW_BYTES);
	return what;
}

unsigned dstar_slow_next(const dstar_tx_data_t *d, unsigned cycle)
{
	return cycle != 0 && header_cycle(d, cycle) ? 0u : cycle + 1u;
}

// ── The symbols: a 1 is +3 (dibit 01), a 0 is -3 (11) ──
static void put_bit(dstar_tx_t *t, unsigned b)
{
	air_sym_put(t->syms, t->nsyms++, b ? 1u : 3u);
}

// nbits from bytes that carry the earliest bit in bit 0
static void put_bytes(dstar_tx_t *t, const uint8_t *b, unsigned nbits)
{
	for (unsigned i = 0; i < nbits; i++)
		put_bit(t, (b[i >> 3] >> (i & 7u)) & 1u);
}

static void build(dstar_tx_t *t, uint8_t state)
{
	t->state = state;
	t->nsyms = t->sent = 0;
	if (state == TX_END)
		put_bytes(t, dstar_end_pattern, DSTAR_END_BITS);
}

void dstar_tx_begin(dstar_tx_t *t, const dstar_header_t *h, const dstar_tx_data_t *d)
{
	uint8_t air[DSTAR_HDR_AIR_BYTES];

	memset(t, 0, sizeof *t);
	if (d)
		t->data = *d;
	dstar_header_pack(h, t->raw);
	dstar_header_encode(h, air);
	build(t, TX_HEAD);
	for (unsigned i = 0; i < DSTAR_PREAMBLE_BITS; i++)
		put_bit(t, !(i & 1u));
	for (unsigned i = 0; i < DSTAR_HDR_SYNC_BITS; i++)
		put_bit(t, frame_sync[i]);
	put_bytes(t, air, DSTAR_HDR_CODED);
}

uint16_t dstar_tx_ready(const dstar_tx_t *t, uint16_t *first)
{
	*first = t->sent;
	return (uint16_t)(t->nsyms - t->sent);
}

const uint8_t *dstar_tx_syms(const dstar_tx_t *t)
{
	return t->syms;
}

// The next frame, of voice, into syms (TX_FRAME, empty)
static void put_frame(dstar_tx_t *t, const uint8_t voice[DSTAR_VOICE_BYTES])
{
	uint8_t slow[DSTAR_SLOW_BYTES], frame[DSTAR_FRAME_BYTES];

	switch (dstar_slow_tx(t->raw, &t->data, t->seq, t->cycle, slow)) {
	case DSTAR_SLOW_HDR: t->slow_hdr++; break;
	case DSTAR_SLOW_MSG: t->slow_msg++; break;
	case DSTAR_SLOW_DPRS: t->slow_dprs++; break;
	default: break;
	}
	dstar_frame_encode(frame, voice, slow, t->seq);
	put_bytes(t, frame, DSTAR_FRAME_BITS);
	t->frames++;
	if (++t->seq == DSTAR_FRAMES) {
		t->seq = 0;
		t->cycle = (uint8_t)dstar_slow_next(&t->data, t->cycle);
	}
}

// Letting go with nothing to send: the end pattern, but never right after the header. A transmission carries at
// least one frame (silence), as a repeater or a gateway may want voice after the header
static void finish(dstar_tx_t *t)
{
	build(t, TX_FRAME);
	if (t->frames == 0)
		put_frame(t, dstar_silence);
	else
		build(t, TX_END);
}

void dstar_tx_sent(dstar_tx_t *t, uint16_t n)
{
	t->sent = (uint16_t)(t->sent + n);
	if (t->sent < t->nsyms || t->state == TX_DONE)
		return;
	if (t->state == TX_END)
		build(t, TX_DONE);
	else if (t->ending)
		finish(t);
	else
		build(t, TX_FRAME);	// a frame waits for its voice
}

bool dstar_tx_voice(dstar_tx_t *t, const uint8_t voice[DSTAR_VOICE_BYTES])
{
	if (t->state != TX_FRAME || t->nsyms || t->ending)
		return false;
	put_frame(t, voice);
	return true;
}

void dstar_tx_end(dstar_tx_t *t)
{
	t->ending = true;
	// Between frames: now. In the head or a frame: after it (dstar_tx_sent)
	if (t->state == TX_FRAME && !t->nsyms)
		finish(t);
}

bool dstar_tx_done(const dstar_tx_t *t)
{
	return t->state == TX_DONE;
}

#endif	// CONFIG_DSTAR_TX
