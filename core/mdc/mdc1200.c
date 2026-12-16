/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 lyra XE1POC */
/* Copyright (c) 2026 David Behnke */
/* MDC-1200 burst encoder (mdc1200.h) */
#include "mdc1200.h"

#define DATA_BITS (8u * MDC1200_DATA_BYTES)  /* 112 */
#define INTERLEAVE 16u                       /* bit n goes to 16 n mod 112, columns in turn */

static const uint8_t sync_word[MDC1200_SYNC_BYTES] = { 0x07, 0x09, 0x2A, 0x44, 0x6F };

uint16_t mdc1200_crc(const uint8_t *p, size_t n)
{
	uint16_t crc = 0;
	while (n--) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++) crc = (uint16_t)((crc >> 1) ^ ((crc & 1u) ? 0x8408u : 0u));
	}
	return (uint16_t)~crc;
}

void mdc1200_frame(uint8_t op, uint8_t arg, uint16_t unit, uint8_t frame[MDC1200_BURST_BYTES])
{
	uint8_t d[MDC1200_DATA_BYTES] = { op, arg, (uint8_t)(unit >> 8), (uint8_t)unit };
	uint16_t crc = mdc1200_crc(d, 4);
	d[4] = (uint8_t)crc;
	d[5] = (uint8_t)(crc >> 8);
	d[6] = 0;
	/* Parity: each data bit (low bit first) gives one parity bit, the sum of it and the bits 2, 5 and 6 before it */
	uint8_t sr = 0;
	for (unsigned i = 0; i < 7u; i++) {
		uint8_t par = 0;
		for (unsigned j = 0; j < 8u; j++) {
			sr = (uint8_t)((sr << 1) | ((d[i] >> j) & 1u));
			par |= (uint8_t)(((sr ^ (sr >> 2) ^ (sr >> 5) ^ (sr >> 6)) & 1u) << j);
		}
		d[7u + i] = par;
	}
	uint8_t *out = frame;
	for (unsigned i = 0; i < MDC1200_PREAMBLE_BYTES; i++) *out++ = 0x55;
	for (unsigned i = 0; i < MDC1200_SYNC_BYTES; i++) *out++ = sync_word[i];
	for (unsigned i = 0; i < MDC1200_DATA_BYTES; i++) out[i] = 0;
	/* Interleave: bit n of the 112 (low bit first) is sent as bit 16 n mod 112, plus one for each time around */
	unsigned k = 0, wrap = 0;
	for (unsigned n = 0; n < DATA_BITS; n++) {
		if ((d[n >> 3] >> (n & 7u)) & 1u) out[k >> 3] |= (uint8_t)(0x80u >> (k & 7u));
		k += INTERLEAVE;
		if (k >= DATA_BITS) k = ++wrap;
	}
}

uint16_t mdc1200_tones(uint8_t op, uint8_t arg, uint16_t unit, uint8_t tones[MDC1200_BURST_BYTES])
{
	uint8_t frame[MDC1200_BURST_BYTES];
	mdc1200_frame(op, arg, unit, frame);
	/* The line starts as if a 1 came before: the first preamble bit (0) sends the changing tone like the rest */
	unsigned last = 1;
	for (unsigned i = 0; i < MDC1200_BURST_BYTES; i++) tones[i] = 0;
	for (unsigned n = 0; n < MDC1200_BURST_BITS; n++) {
		unsigned bit = (frame[n >> 3] >> (7u - (n & 7u))) & 1u;
		if (bit == last) tones[n >> 3] |= (uint8_t)(1u << (n & 7u));
		last = bit;
	}
	return (uint16_t)MDC1200_BURST_BITS;
}

/* --- Receive --- */

#define SYNC_HI 0x07u
#define SYNC_LO 0x092A446Fu
#define SYNC_ERRORS 3u /* bits of the 40 that may differ */
#define QUARTERS MDC1200_DEC_QUARTERS

/* 32767 sin(2 pi p / 2^32), within about 0.1 %: a parabola with its correction (no libm, init only) */
static int32_t isin(uint32_t p)
{
	int32_t x = (int32_t)p >> 16;                       /* -1 to 1 half cycles, Q15 */
	int32_t ax = x < 0 ? -x : x;
	int32_t y = (int32_t)(((int64_t)4 * x * (32768 - ax)) >> 15);
	int32_t ay = y < 0 ? -y : y;
	y += (int32_t)(((int64_t)7373 * (((int64_t)y * ay >> 15) - y)) >> 15);  /* 0.225 */
	return y > 32767 ? 32767 : y < -32767 ? -32767 : y;
}

static unsigned ones(uint32_t v)
{
	unsigned n = 0;
	for (; v != 0; v &= v - 1u) n++;
	return n;
}

int mdc1200_dec_init(mdc1200_dec_t *d, uint32_t rate_hz)
{
	unsigned char *p = (unsigned char *)d;
	for (size_t i = 0; i < sizeof(*d); i++) p[i] = 0;
	if (rate_hz < MDC1200_DEC_RATE_MIN || rate_hz > MDC1200_DEC_RATE_MAX) return 0;
	d->clock_step = (uint32_t)(((uint64_t)MDC1200_BAUD << 32) / rate_hz);
	/* 127 sin(2 pi f t) at the samples before a bit's end, newest first: t = (q + 1/2) / 4 - 1 - tap sample
	 * periods, 0 where the sample is before the bit's start. t is counted in eighths of a sample period (t8) */
	static const uint16_t tone_hz[2] = { MDC1200_MARK_HZ, MDC1200_SPACE_HZ };
	unsigned taps = 0;
	for (unsigned q = 0; q < QUARTERS; q++) {
		for (unsigned t = 0; t < MDC1200_DEC_TAPS_MAX; t++) {
			int32_t t8 = (int32_t)(2u * q + 1u) - 8 - 8 * (int32_t)t;
			if ((int64_t)-t8 * MDC1200_BAUD > (int64_t)8 * rate_hz) continue;   /* before the bit */
			if (t + 1u > taps) taps = t + 1u;
			for (unsigned f = 0; f < 2u; f++) {
				int64_t ph = (int64_t)tone_hz[f] * t8 * ((int64_t)1 << 32) / ((int64_t)8 * rate_hz);	// t8 < 0: no <<
				int32_t v = isin((uint32_t)ph);
				d->kernel[f][q][t] = (int8_t)((v * 127 + (v < 0 ? -16384 : 16384)) / 32768);
			}
		}
	}
	d->taps = (uint8_t)taps;
	return 1;
}

/* The 112 bits of a burst (as sent, high bit first) to a packet: false when they are not one */
static int decode_data(const uint8_t *sent, mdc1200_packet_t *out)
{
	uint8_t d[MDC1200_DATA_BYTES] = { 0 };
	/* the interleaver sent bit 7 col + row at position 16 row + col */
	for (unsigned k = 0; k < DATA_BITS; k++) {
		if ((sent[k >> 3] >> (7u - (k & 7u))) & 1u) {
			unsigned n = 7u * (k % INTERLEAVE) + k / INTERLEAVE;
			d[n >> 3] |= (uint8_t)(1u << (n & 7u));
		}
	}
	/* Syndromes: each parity bit against the data bits it was made of. A data bit is in four of them (its own and
	 * those 2, 5 and 6 on), and no two data bits share more than one: a bit with three or more of its syndromes set
	 * is wrong (majority decoding, with the corrected bit taken out of the syndromes that follow) */
	uint8_t syn[7];
	uint8_t sr = 0;
	for (unsigned i = 0; i < 7u; i++) {
		uint8_t par = 0;
		for (unsigned j = 0; j < 8u; j++) {
			sr = (uint8_t)((sr << 1) | ((d[i] >> j) & 1u));
			par |= (uint8_t)(((sr ^ (sr >> 2) ^ (sr >> 5) ^ (sr >> 6)) & 1u) << j);
		}
		syn[i] = par ^ d[7u + i];
	}
	static const uint8_t taps[4] = { 0, 2, 5, 6 };
	for (unsigned n = 0; n < 56u; n++) {
		unsigned votes = 0;
		for (unsigned t = 0; t < 4u; t++) {
			unsigned k = n + taps[t];
			if (k < 56u && ((syn[k >> 3] >> (k & 7u)) & 1u)) votes++;
		}
		if (votes < 3u) continue;
		d[n >> 3] ^= (uint8_t)(1u << (n & 7u));
		for (unsigned t = 0; t < 4u; t++) {
			unsigned k = n + taps[t];
			if (k < 56u) syn[k >> 3] ^= (uint8_t)(1u << (k & 7u));
		}
	}
	uint16_t crc = mdc1200_crc(d, 4);
	if (d[4] != (uint8_t)crc || d[5] != (uint8_t)(crc >> 8)) return 0;
	out->op = d[0];
	out->arg = d[1];
	out->unit = (uint16_t)((d[2] << 8) | d[3]);
	return 1;
}

/* One bit at one timing. Returns 1 when it completed a burst */
static int phase_bit(mdc1200_dec_t *d, mdc1200_dec_phase_t *p, unsigned bit, mdc1200_packet_t *out)
{
	if (p->count != 0) {
		unsigned k = p->count - 1u;
		if (bit ^ p->invert) p->bits[k >> 3] |= (uint8_t)(0x80u >> (k & 7u));
		if (++p->count <= DATA_BITS) return 0;
		p->count = 0;
		if (decode_data(p->bits, out)) return 1;
		d->bad++;
		return 0;
	}
	p->sync_hi = (uint8_t)((p->sync_hi << 1) | (p->sync_lo >> 31));
	p->sync_lo = (p->sync_lo << 1) | bit;
	unsigned diff = ones(p->sync_lo ^ SYNC_LO) + ones((uint32_t)(p->sync_hi ^ SYNC_HI));
	if (diff <= SYNC_ERRORS || diff >= 40u - SYNC_ERRORS) {
		p->invert = diff > SYNC_ERRORS;
		p->count = 1;
		for (unsigned i = 0; i < MDC1200_DATA_BYTES; i++) p->bits[i] = 0;
	}
	return 0;
}

unsigned mdc1200_dec(mdc1200_dec_t *d, const int16_t *s, size_t n, mdc1200_packet_t *out)
{
	unsigned found = 0;
	while (n--) {
		/* High pass, corner near 250 Hz: y = a (y + x - x'), a = 0.836 in Q15. The 1800 Hz kernel is not free of
		 * DC (a cycle and a half), so hum and a sub-audio tone would lean on its bits */
		int32_t x = *s++;
		d->hp_y = (27394 * (d->hp_y + x - d->hp_x)) >> 15;
		d->hp_x = (int16_t)x;
		if (d->taps == 0) return 0;     /* not set up for a rate */
		d->pos = (uint8_t)((d->pos + 1u) & 15u);
		d->hist[d->pos] = (int16_t)(d->hp_y > 32767 ? 32767 : d->hp_y < -32768 ? -32768 : d->hp_y);
		uint32_t before = d->clock;
		d->clock += d->clock_step;
		for (unsigned k = 0; k < MDC1200_DEC_PHASES; k++) {
			uint32_t off = (uint32_t)(0x100000000ull / MDC1200_DEC_PHASES) * k;
			uint32_t now = d->clock + off;
			if (now >= (uint32_t)(before + off)) continue; /* no wrap: this timing's bit goes on */
			/* Its bit ended now / clock_step of a sample period ago: the kernels for that quarter, over the samples
			 * before this one */
			unsigned q = now / (d->clock_step / QUARTERS); /* now < clock_step: 32-bit, no long division */
			if (q >= QUARTERS) q = QUARTERS - 1u;
			int32_t mark = 0, space = 0;
			for (unsigned t = 0; t < d->taps; t++) {
				int32_t v = d->hist[(d->pos - 1u - t) & 15u];
				mark += v * d->kernel[0][q][t];
				space += v * d->kernel[1][q][t];
			}
			int32_t am = mark < 0 ? -mark : mark, as = space < 0 ? -space : space;
			unsigned bit = (am >= as ? mark : space) > 0;
			if (phase_bit(d, &d->phase[k], bit, out)) {
				/* the other timings hold the same burst: they start over with it */
				for (unsigned j = 0; j < MDC1200_DEC_PHASES; j++) {
					d->phase[j].count = 0;
					d->phase[j].sync_lo = 0;
					d->phase[j].sync_hi = 0;
				}
				d->bursts++;
				found++;
			}
		}
	}
	return found;
}
