// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2016-2018, 2020, 2024-2025 Jonathan Naylor G4KLX
// Copyright (c) 2026 David Behnke
// The position of a YSF voice call (ysf_pos.h, docs/spec/ysf.md 4.5). The record's layout and the coordinates' ranges
// are from YSFGateway's GPS.cpp (g4klx/YSFClients, GPL-2.0-or-later; CREDITS.md). The record is received as it comes,
// without a buffer for its longest form: its end is the first ETX followed by the sum of every byte before it.
#include "ysf_pos.h"

#include <string.h>

#define REC_ETX		0x03
#define REC_COORDS	5	// the coordinates: bytes 5..13
#define REC_SHORT_ETX	18	// the short record's ETX
#define REC_ETX_MIN	14	// the first byte that can be the ETX

// The coordinates' digit: its low nibble, its high nibble 5 or 3. False when it is neither
static bool digit(uint8_t b, uint8_t *v, bool *five)
{
	*v = b & 0x0Fu;
	*five = (b & 0xF0u) == 0x50u;
	return *five || (b & 0xF0u) == 0x30u;
}

// Degrees and hundredths of a minute in 1e-7 degree
static int32_t e7(uint32_t deg, uint32_t min100)
{
	return (int32_t)(deg * 10000000u + min100 * 5000u / 3u);
}

// The coordinates c[9], byte 5 of the record on
static bool coords(const uint8_t c[9], int32_t *lat, int32_t *lon)
{
	uint8_t v[6];
	bool five[6];

	for (uint8_t i = 0; i < 6; i++)
		if (!digit(c[i], &v[i], &five[i]) || v[i] > (i == 5 ? 10 : 9))
			return false;		// (some radios send 10 for the last digit)
	uint32_t deg = v[0] * 10u + v[1], min = v[2] * 10u + v[3], frac = v[4] * 10u + v[5];

	if (deg > 89 || min > 59 || frac > 99)
		return false;
	int32_t la = e7(deg, min * 100u + frac);

	if (!five[4]) {
		if (c[6] < 0x26 || c[6] > 0x7F)
			return false;
		deg = c[6] - 0x26u + 10u;	// 10-99
	} else if (c[6] >= 0x76 && c[6] <= 0x7F) {
		deg = c[6] - 0x76u;		// 0-9
	} else if (c[6] >= 0x6C && c[6] <= 0x75) {
		deg = c[6] - 0x6Cu + 100u;	// 100-109
	} else if (c[6] >= 0x26 && c[6] <= 0x6B) {
		deg = c[6] - 0x26u + 110u;	// 110-179
	} else {
		return false;
	}
	if (c[7] >= 0x58 && c[7] <= 0x61)
		min = c[7] - 0x58u;		// 0-9
	else if (c[7] >= 0x26 && c[7] <= 0x57)
		min = c[7] - 0x26u + 10u;	// 10-59
	else
		return false;
	if (c[8] < 0x1C || c[8] > 0x1C + 99)
		return false;
	int32_t lo = e7(deg, min * 100u + c[8] - 0x1Cu);

	*lat = five[3] ? la : -la;	// north
	*lon = five[5] ? -lo : lo;	// west
	return true;
}

bool ysf_pos_rx(ysf_pos_rx_t *r, uint8_t first, uint8_t fn, const uint8_t *d, uint8_t len, int32_t *lat, int32_t *lon)
{
	if (fn == first)
		memset(r, 0, sizeof *r);
	else if (r->next == 0 || fn != r->next) {
		r->next = 0;
		return false;
	}
	r->next = (uint8_t)(fn < 7 ? fn + 1 : 0);
	for (uint8_t i = 0; i < len; i++, r->n++) {
		if (r->n > REC_ETX_MIN && r->last == REC_ETX && d[i] == r->sum) {
			r->next = 0;
			// The kinds that carry a position: the short record, and the long one
			return ((r->head[1] == 0x22 && r->head[2] == 0x62) || (r->head[1] == 0x47 && r->head[2] == 0x64)) &&
			       coords(r->head + REC_COORDS, lat, lon);
		}
		if (r->n < sizeof r->head)
			r->head[r->n] = d[i];
		r->sum = (uint8_t)(r->sum + d[i]);
		r->last = d[i];
	}
	return false;
}

// 1e-7 degree as whole degrees and hundredths of a minute, both cut down
static void dm(uint32_t v, uint8_t *deg, uint16_t *min100)
{
	*deg = (uint8_t)(v / 10000000u);
	*min100 = (uint16_t)(v % 10000000u * 3u / 5000u);
}

bool ysf_pos_put(uint8_t rec[YSF_POS_REC_BYTES], int32_t lat, int32_t lon)
{
	// What is around the coordinates: the block and the kind (a short record), the equipment's byte as our FN 6 gives
	// it without a position (ysf.md 4.2), then the two symbol bytes and a space, as radios send them
	static const uint8_t start[REC_COORDS] = { 0x01, 0x22, 0x62, 0x5F, 0x2B }, end[4] = { 0x6C, 0x20, 0x1C, 0x20 };
	uint8_t d, sum = 0, *c = rec + REC_COORDS;
	uint16_t m;

	if (lat <= -900000000 || lat >= 900000000 || lon <= -1800000000 || lon >= 1800000000)
		return false;
	memcpy(rec, start, sizeof start);
	dm((uint32_t)(lat < 0 ? -lat : lat), &d, &m);
	c[0] = (uint8_t)(0x50u + d / 10u);
	c[1] = (uint8_t)(0x30u + d % 10u);
	c[2] = (uint8_t)(0x50u + m / 1000u);
	c[3] = (uint8_t)((lat < 0 ? 0x30u : 0x50u) + m / 100u % 10u);
	uint8_t f = (uint8_t)(m % 100u);	// the latitude's hundredths: in c[4] and c[5], which also say where the longitude is

	dm((uint32_t)(lon < 0 ? -lon : lon), &d, &m);
	c[4] = (uint8_t)((d < 10 || d >= 100 ? 0x50u : 0x30u) + f / 10u);
	c[5] = (uint8_t)((lon < 0 ? 0x50u : 0x30u) + f % 10u);
	c[6] = (uint8_t)(d < 10 ? 0x76u + d : d < 100 ? 0x26u + d - 10u : d < 110 ? 0x6Cu + d - 100u : 0x26u + d - 110u);
	c[7] = (uint8_t)(m < 1000 ? 0x58u + m / 100u : 0x26u + m / 100u - 10u);
	c[8] = (uint8_t)(0x1Cu + m % 100u);
	memcpy(rec + REC_ETX_MIN, end, sizeof end);
	rec[REC_SHORT_ETX] = REC_ETX;
	for (uint8_t i = 0; i <= REC_SHORT_ETX; i++)
		sum = (uint8_t)(sum + rec[i]);
	rec[REC_SHORT_ETX + 1] = sum;
	return true;
}
