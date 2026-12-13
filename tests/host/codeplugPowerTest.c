// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// The open-firmware power byte (qdmr's 10-step scale) on radios with POWER_COUNT levels: decode, and encode back.
// POWER_BYTES: a board with its own table (board_t.power_bytes), here five levels over the bytes of an earlier six.
// Also the FM squelch byte beside it (0x37), which doesn't depend on the board
#include <stdio.h>
#include <string.h>
#include "codeplug/codeplug.h"
#include "board.h"

static int failures;

void storage_lock(void) {}
void storage_unlock(void) {}

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static band_t bands[] = { { 400000000, 480000000, true } };

#ifdef POWER_BYTES
static const uint8_t power_bytes[POWER_COUNT] = { 1, 5, 6, 8, 10 };
const board_t board = { .name = "test", .bands = bands, .band_count = 1, .power_count = POWER_COUNT,
			.power_bytes = power_bytes };
#else
const board_t board = { .name = "test", .bands = bands, .band_count = 1, .power_count = POWER_COUNT };
#endif

static uint8_t decode(uint8_t byte)
{
	uint8_t r[CODEPLUG_OPENFW_CHANNEL_SIZE];
	channel_t ch;
	memset(r, 0, sizeof(r));
	channel_t seed = { .rx_hz = 433450000, .tx_hz = 433450000, .power = 0 };
	codeplug_openfw_encode(&seed, r);
	r[0x19] = byte;
	CHECK(codeplug_openfw_decode(r, &ch));
	return ch.power;
}

// The FM channel squelch byte 0x37 (open-firmware-cps.md 7.3.3): 0, 1-21 and the always-open 22 round-trip; above 22
// is no level, the radio default both ways, never 10 (a stray byte opens or tightens nothing)
static void test_squelch_byte(void)
{
	uint8_t r[CODEPLUG_OPENFW_CHANNEL_SIZE];
	channel_t back;
	memset(r, 0xFF, sizeof(r));
	channel_t ch = { .name = "Monitor", .rx_hz = 433450000, .tx_hz = 433450000, .mode = RADIO_MODE_FM,
			 .timeslot = 1, .power = CODEPLUG_POWER_DEFAULT };
	for (unsigned sq = 0; sq <= CODEPLUG_SQUELCH_OPEN; sq++) {
		ch.squelch = (uint8_t)sq;
		codeplug_openfw_encode(&ch, r);
		CHECK(r[0x37] == sq);
		CHECK(codeplug_openfw_decode(r, &back) && back.squelch == sq);
	}
	for (unsigned b = CODEPLUG_SQUELCH_OPEN + 1u; b <= 0xFFu; b++) {
		r[0x37] = (uint8_t)b;
		CHECK(codeplug_openfw_decode(r, &back) && back.squelch == CODEPLUG_SQUELCH_DEFAULT);
	}
	ch.squelch = CODEPLUG_SQUELCH_OPEN + 1u;
	codeplug_openfw_encode(&ch, r);
	CHECK(r[0x37] == CODEPLUG_SQUELCH_DEFAULT);
	r[0x37] = 7;				// an edit of another field keeps it
	CHECK(codeplug_openfw_decode(r, &back));
	back.power = 0;
	codeplug_openfw_encode(&back, r);
	CHECK(r[0x37] == 7);
}

int main(void)
{
	test_squelch_byte();
	CHECK(decode(0) == CODEPLUG_POWER_DEFAULT);
#ifdef POWER_BYTES
	// Every byte: the highest level whose byte is not above it, never a higher one. The old six levels' bytes 1, 3,
	// 5, 6, 8, 10 read as 0, 0, 1, 2, 3, 4 (1 W to -L); a byte from another radio rounds down
	static const uint8_t want[11] = { 0, 0, 0, 0, 0, 1, 2, 2, 3, 3, 4 };
	for (uint8_t n = 1; n <= 10; n++) {
		CHECK(decode(n) == want[n]);
		CHECK(board_power_level(n) == want[n]);
	}
	CHECK(decode(200) == 4);
	for (uint8_t l = 0; l < POWER_COUNT; l++) {
		CHECK(board_power_byte(l) == power_bytes[l]);
	}
#else
	// Without a table the scale spreads over the levels, as before power_bytes; from BOARD_POWER_DIRECT_MIN to 8
	// levels one byte per level with the top at 9 instead
	for (uint8_t l = 0; l < POWER_COUNT; l++) {
		if (POWER_COUNT < BOARD_POWER_DIRECT_MIN || POWER_COUNT >= 9)
			CHECK(board_power_byte(l) == board_power_spread_byte(l, POWER_COUNT));
		else
			CHECK(board_power_byte(l) == l + 1u + (9u - POWER_COUNT));
	}
#endif
#if defined(POWER_BYTES)
#elif POWER_COUNT == 2
	// qdmr: 1 min, 3 low, 6 mid, 9 high, 10 max
	CHECK(decode(1) == 0 && decode(3) == 0 && decode(5) == 0);
	CHECK(decode(6) == 1 && decode(9) == 1 && decode(10) == 1);
#elif POWER_COUNT == 6
	// The spread a six-level radio stored: 1, 3, 5, 6, 8, 10
	static const uint8_t six[6] = { 1, 3, 5, 6, 8, 10 };
	for (uint8_t l = 0; l < 6; l++) {
		CHECK(board_power_byte(l) == six[l] && decode(six[l]) == l);
	}
#elif POWER_COUNT == 7 || POWER_COUNT == 8
	// The top level at 9 and one byte per level down from there, the bytes under the lowest level at it
	CHECK(decode(9) == POWER_COUNT - 1u && decode(10) == POWER_COUNT - 1u && decode(200) == POWER_COUNT - 1u);
	CHECK(decode(9u - POWER_COUNT) == 0 && decode(1) == 0 && decode(10u - POWER_COUNT) == 0);
	CHECK(decode(11u - POWER_COUNT) == 1);
#elif POWER_COUNT >= 9
	CHECK(decode(1) == 0 && decode(3) == 2 && decode(9) == 8);
	CHECK(decode(10) == POWER_COUNT - 1u && decode(200) == POWER_COUNT - 1u);
#endif
	// Every level encodes to a byte that decodes to the same level
	for (uint8_t level = 0; level < POWER_COUNT; level++) {
		uint8_t r[CODEPLUG_OPENFW_CHANNEL_SIZE];
		channel_t in = { .rx_hz = 433450000, .tx_hz = 433450000, .power = level }, out;
		memset(r, 0, sizeof(r));
		codeplug_openfw_encode(&in, r);
		CHECK(r[0x19] >= 1 && r[0x19] <= 10 + POWER_COUNT);
		CHECK(codeplug_openfw_decode(r, &out) && out.power == level);
	}
	printf(failures ? "# codeplugPowerTest FAILED (%d)\n" : "# codeplugPowerTest PASSED\n", failures);
	return failures ? 1 : 0;
}
