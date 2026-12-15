// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

#include <assert.h>
#include <stdio.h>
#include "md9600.h"
#include "modem/hrc6000/hrc6000.h"

static hrc_t modem;
static md9600_c6000_diag_t diag;
static int8_t mic_input_steps;
static volatile int8_t mic_offset_db;
#include "md9600_mic_gain_hook.h"

typedef struct {
	bool read_ok, write_ok;
	uint8_t status, gain;
	unsigned writes;
} fake_modem_t;

static bool transfer(void *ctx, const uint8_t *header, uint8_t header_len,
		     const uint8_t *tx, uint8_t *rx, uint16_t len)
{
	fake_modem_t *fake = ctx;
	assert(header_len == 2 && len == 1);
	if (rx != NULL) {
		assert(tx == NULL && header[0] == 0x84 && header[1] == 0x10);
		*rx = fake->status;
		return fake->read_ok;
	}
	assert(tx != NULL && header[0] == 4 && header[1] == 0xE4);
	fake->writes++;
	fake->gain = *tx;
	return fake->write_ok;
}

static bool check_tx(bool read_ok, uint8_t status, bool dmr, bool write_ok,
		     unsigned expected_writes, unsigned expected_errors)
{
	fake_modem_t fake = { .read_ok = read_ok, .write_ok = write_ok, .status = status };
	hrc_bus_t bus = { .ctx = &fake, .transfer = transfer };
	hrc6000_attach(&modem, &bus);
	diag = (md9600_c6000_diag_t){0};
	mic_input_steps = 2;
	md9600_c6000_mic_gain(4);
	diag.up = hrc_read(&modem, 4, 0x10, &diag.r10);
	diag.dmr = dmr;
	md9600_c6000_dmr_tx();
	// Factory 7 and two Mic input steps, with the 4 dB offset rounded to one step.
	bool ok = fake.writes == expected_writes && diag.errors == expected_errors &&
		  (expected_writes == 0 || fake.gain == 0x2A);
	if (!ok) {
		fprintf(stderr, "read=%d status=%02X dmr=%d write=%d: writes %u (expected %u), errors %u (expected %u), gain %02X\n",
			read_ok, status, dmr, write_ok, fake.writes, expected_writes, diag.errors, expected_errors, fake.gain);
	}
	return ok;
}

int main(void)
{
	bool ok = check_tx(false, 0, true, false, 0, 0);
	ok &= check_tx(true, 0x20, false, true, 0, 0);
	ok &= check_tx(true, 0x20, true, true, 1, 0);
	ok &= check_tx(true, 0x20, true, false, 1, 1);
	ok &= check_tx(true, 0xFF, true, true, 1, 0);	// the transfer result is cached even on an all-ones read
	if (!ok) {
		return 1;
	}
	puts("md9600MicGainTest: PASSED");
	return 0;
}
