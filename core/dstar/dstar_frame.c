// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 lyra XE1POC
// Copyright (c) 2026 David Behnke
// D-STAR frames (dstar.h): the header's FCS, code, interleave and scrambler, the voice frame's slow data. JARL D-STAR
// specification sections 4.1 and 6, appendices 1 and 2.
#include <string.h>

#include "dstar.h"
#include "fec/conv.h"

#define HDR_STEPS	(DSTAR_HDR_FCS_BYTES * 8 + 2)	// input bits through the encoder, the two tail bits included
#define ROWS		24				// the interleaver's

const uint8_t dstar_end_pattern[6] = { 0x55, 0x55, 0x55, 0x55, 0xC8, 0x7A };
const uint8_t dstar_silence[DSTAR_VOICE_BYTES] = { 0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8 };

static const uint8_t slow_mask[DSTAR_SLOW_BYTES] = { 0x70, 0x4F, 0x93 };
static const uint8_t slow_sync[DSTAR_SLOW_BYTES] = { 0x55, 0x2D, 0x16 };
// K = 3: G1 = 1 + D + D^2, G2 = 1 + D^2
static const fec_conv_code_t hdr_code = { .g1 = 0x7, .g2 = 0x5 };

static unsigned get(const uint8_t *b, unsigned at)
{
	return (b[at / 8] >> (at % 8)) & 1u;
}

static uint8_t reverse(uint8_t v)
{
	v = (uint8_t)((v & 0xF0u) >> 4 | (v & 0x0Fu) << 4);
	v = (uint8_t)((v & 0xCCu) >> 2 | (v & 0x33u) << 2);
	return (uint8_t)((v & 0xAAu) >> 1 | (v & 0x55u) << 1);
}

uint16_t dstar_fcs(const uint8_t *b, size_t n)
{
	uint16_t fcs = 0xFFFF;

	for (size_t i = 0; i < n; i++) {
		fcs ^= b[i];
		for (unsigned j = 0; j < 8; j++)
			fcs = (uint16_t)((fcs >> 1) ^ ((fcs & 1u) ? 0x8408u : 0u));
	}
	return (uint16_t)(fcs ^ 0xFFFFu);
}

// Appendix 2: coded bit i goes to row i mod 24, the rows sent in order; rows 0..11 hold 28 bits, the rest 27
static unsigned air_index(unsigned coded)
{
	unsigned row = coded % ROWS;

	return row * 27u + (row < 12u ? row : 12u) + coded / ROWS;
}

// The scrambler's bit for each of the 660 air bits: x^7 + x^4 + 1 from all ones
static void scrambler(uint8_t out[DSTAR_HDR_AIR_BYTES])
{
	uint8_t state = 0x7F;

	memset(out, 0, DSTAR_HDR_AIR_BYTES);
	for (unsigned i = 0; i < DSTAR_HDR_CODED; i++) {
		uint8_t fb = (uint8_t)(((state >> 6) ^ (state >> 3)) & 1u);

		out[i / 8] |= (uint8_t)(fb << (i % 8));
		state = (uint8_t)((state << 1) | fb);
	}
}

void dstar_header_pack(const dstar_header_t *h, uint8_t raw[DSTAR_HDR_FCS_BYTES])
{
	uint16_t fcs;

	memcpy(raw, h, DSTAR_HDR_BYTES);
	fcs = dstar_fcs(raw, DSTAR_HDR_BYTES);
	raw[DSTAR_HDR_BYTES] = (uint8_t)fcs;
	raw[DSTAR_HDR_BYTES + 1] = (uint8_t)(fcs >> 8);
}

bool dstar_header_unpack(const uint8_t raw[DSTAR_HDR_FCS_BYTES], dstar_header_t *h)
{
	uint16_t fcs = (uint16_t)(raw[DSTAR_HDR_BYTES] | raw[DSTAR_HDR_BYTES + 1] << 8);

	if (dstar_fcs(raw, DSTAR_HDR_BYTES) != fcs)
		return false;
	memcpy(h, raw, DSTAR_HDR_BYTES);
	return true;
}

_Static_assert(sizeof(((dstar_hdr_enc_t *)0)->in) >= (HDR_STEPS + 7) / 8, "the encoder's input room");

void dstar_header_encode_raw(const uint8_t raw[DSTAR_HDR_FCS_BYTES], uint8_t air[DSTAR_HDR_AIR_BYTES], dstar_hdr_enc_t *w)
{
	// fec_conv takes and gives bits MSB first
	memset(w->in, 0, sizeof w->in);
	for (unsigned i = 0; i < DSTAR_HDR_FCS_BYTES; i++)
		w->in[i] = reverse(raw[i]);
	fec_conv_encode(&hdr_code, w->in, HDR_STEPS, w->coded);
	scrambler(w->scr);
	memset(air, 0, DSTAR_HDR_AIR_BYTES);
	for (unsigned i = 0; i < DSTAR_HDR_CODED; i++) {
		unsigned a = air_index(i);
		unsigned b = (w->coded[i / 8] >> (7u - i % 8u)) & 1u;

		air[a / 8] |= (uint8_t)((b ^ get(w->scr, a)) << (a % 8));
	}
}

void dstar_header_encode(const dstar_header_t *h, uint8_t air[DSTAR_HDR_AIR_BYTES])
{
	uint8_t raw[DSTAR_HDR_FCS_BYTES];
	dstar_hdr_enc_t w;

	dstar_header_pack(h, raw);
	dstar_header_encode_raw(raw, air, &w);
}

int dstar_header_decode(const int8_t soft[DSTAR_HDR_CODED], dstar_hdr_work_t *w, dstar_header_t *h)
{
	uint8_t scr[DSTAR_HDR_AIR_BYTES];
	int fixed;

	scrambler(scr);
	for (unsigned i = 0; i < DSTAR_HDR_CODED; i++) {
		unsigned a = air_index(i);
		int8_t v = soft[a];

		// -128 has no positive twin
		if (v == -128)
			v = -127;
		w->soft[i] = get(scr, a) ? (int8_t)-v : v;
	}
	fixed = fec_conv_decode(&hdr_code, w->soft, HDR_STEPS, w->dec, w->raw);
	for (unsigned i = 0; i < DSTAR_HDR_FCS_BYTES; i++)
		w->raw[i] = reverse(w->raw[i]);
	return dstar_header_unpack(w->raw, h) ? fixed : -1;
}

int dstar_header_decode_bits(const uint8_t air[DSTAR_HDR_AIR_BYTES], dstar_hdr_work_t *w, dstar_header_t *h)
{
	int8_t soft[DSTAR_HDR_CODED];

	for (unsigned a = 0; a < DSTAR_HDR_CODED; a++)
		soft[a] = get(air, a) ? 1 : -1;
	return dstar_header_decode(soft, w, h);
}

void dstar_frame_encode(uint8_t out[DSTAR_FRAME_BYTES], const uint8_t voice[DSTAR_VOICE_BYTES],
	const uint8_t slow[DSTAR_SLOW_BYTES], unsigned seq)
{
	memcpy(out, voice, DSTAR_VOICE_BYTES);
	if (seq % DSTAR_FRAMES == 0) {
		memcpy(out + DSTAR_VOICE_BYTES, slow_sync, DSTAR_SLOW_BYTES);
		return;
	}
	for (unsigned i = 0; i < DSTAR_SLOW_BYTES; i++)
		out[DSTAR_VOICE_BYTES + i] = slow[i] ^ slow_mask[i];
}

bool dstar_frame_decode(const uint8_t frame[DSTAR_FRAME_BYTES], uint8_t voice[DSTAR_VOICE_BYTES],
	uint8_t slow[DSTAR_SLOW_BYTES])
{
	bool sync = memcmp(frame + DSTAR_VOICE_BYTES, slow_sync, DSTAR_SLOW_BYTES) == 0;

	memcpy(voice, frame, DSTAR_VOICE_BYTES);
	for (unsigned i = 0; i < DSTAR_SLOW_BYTES; i++)
		slow[i] = sync ? 0 : frame[DSTAR_VOICE_BYTES + i] ^ slow_mask[i];
	return sync;
}

unsigned dstar_end_errs(const uint8_t frame[DSTAR_FRAME_BYTES])
{
	unsigned errs = 0;

	for (unsigned i = 0; i < sizeof dstar_end_pattern; i++)
		errs += (unsigned)__builtin_popcount((unsigned)(frame[i] ^ dstar_end_pattern[i]));
	return errs;
}

// Section 6.4: each tagged five-byte block spans two slow-data fields, the odd frame's then the even one's
void dstar_slow_header(const uint8_t raw[DSTAR_HDR_FCS_BYTES], unsigned seq, uint8_t slow[DSTAR_SLOW_BYTES])
{
	unsigned at, n;

	memset(slow, 0x66, DSTAR_SLOW_BYTES);
	if (seq == 0 || seq >= DSTAR_FRAMES)
		return;
	at = (seq - 1u) / 2u * 5u;
	if (at >= DSTAR_HDR_FCS_BYTES)
		return;
	n = DSTAR_HDR_FCS_BYTES - at;
	if (n > 5)
		n = 5;
	if (seq & 1u) {
		slow[0] = (uint8_t)(0x50u | n);
		memcpy(slow + 1, raw + at, n < 2 ? n : 2);
	} else if (n > 2) {
		memcpy(slow, raw + at + 2, n - 2);
	}
}
