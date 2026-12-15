// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// MD-9600 transmit power tuning (hal/hal_pa_tune.h, docs/spec/hardware-md9600.md 5.7): a person's own bytes for the
// four factory PA rows at each calibration point, used in place of the factory's by rfcal_md9600.c and stored in the
// board's power tuning sector (store_md9600.h). The factory rows in the security registers are only read.
//
// Checked twice. At set: each value from one step over the band's zero point to the most drive a level gets, and with
// them every power level must transmit at every point (the rows rise there); else nothing is stored. At start-up: a
// stored band that no longer passes (the factory rows it fills in from changed, a newer firmware's limits) is ignored,
// the factory rows apply, and patune.ignored says so. Pure: the flash comes through md9600_flash_pa_load/store
// (flash_md9600.c), so md9600PaTuneTest runs it against the calibration reader with a fake store.
#include <string.h>
#include "md9600.h"
#include "store_md9600.h"

#if CONFIG_PA_TUNE

#define UHF_POINTS	9u
#define VHF_POINTS	5u

static const uint32_t uhf_hz[UHF_POINTS] = {
	400000000u, 410000000u, 420000000u, 430000000u, 440000000u, 450000000u, 460000000u, 470000000u, 480000000u,
};
static const uint32_t vhf_hz[VHF_POINTS] = { 136000000u, 145500000u, 155000000u, 164500000u, 174000000u };

// The editor keeps its existing calibration bounds. The factory rows can still be used for TX below them.
static const pa_tune_band_t bands[2] = {
	[MD9600_UHF] = { "UHF", UHF_POINTS, uhf_hz, 28, 218, 29 },
	[MD9600_VHF] = { "VHF", VHF_POINTS, vhf_hz, 55, 218, 56 },
};
// Each row by the level it places (L, M, H; H+ sits a step over the top row), with the factory's name beside it
// (hardware-md9600.md 5.6): what the factory calls the row, not measured power
static const char *const row_names[MD9600_FACTORY_PA_ROWS] = { "L (5 W)", "M (10 W)", "H (25 W)", "H+ (40 W)" };

static uint8_t stored[MD9600_PA_TUNE_BYTES];	// as in the record: UHF rows x 9, then VHF rows x 5; 0 = factory
static uint8_t own_tab[2][MD9600_FACTORY_PA_ROWS * MD9600_PA_POINTS_MAX];
static bool has_own[2], ignored_band[2];

static uint8_t *stored_at(uint8_t band, uint8_t row, uint8_t i)
{
	return band == MD9600_VHF ? &stored[MD9600_FACTORY_PA_ROWS * UHF_POINTS + row * VHF_POINTS + i]
				  : &stored[row * UHF_POINTS + i];
}

// The stored bytes into the tables rfcal_md9600.c reads, each band checked as at set
static void apply(void)
{
	for (uint8_t b = 0; b < 2u; b++) {
		uint8_t t[sizeof own_tab[0]] = { 0 };
		bool any = false;
		for (uint8_t r = 0; r < MD9600_FACTORY_PA_ROWS; r++) {
			for (uint8_t i = 0; i < bands[b].points; i++) {
				t[r * MD9600_PA_POINTS_MAX + i] = *stored_at(b, r, i);
				any |= *stored_at(b, r, i) != 0u;
			}
		}
		bool bad = any && !md9600_cal_pa_check(b, t);
		// The radio task reads the table at each key-up; the debug link only writes it while the radio receives
		has_own[b] = false;
		memcpy(own_tab[b], t, sizeof t);
		ignored_band[b] = bad;
		has_own[b] = any && !bad;
	}
}

void md9600_pa_tune_load(void)
{
	if (!md9600_flash_pa_load(stored)) {
		memset(stored, 0, sizeof stored);
	}
	apply();
}

const uint8_t *md9600_pa_tune_own(uint8_t band)
{
	return band < 2u && has_own[band] ? own_tab[band] : NULL;
}

static uint16_t factory(uint8_t band, uint8_t row, uint8_t point)
{
	uint8_t v;
	return band < 2u && md9600_cal_pa_factory(band, row, point, &v) ? v : PA_TUNE_NONE;
}

static uint16_t own(uint8_t band, uint8_t row, uint8_t point)
{
	if (band >= 2u || row >= MD9600_FACTORY_PA_ROWS || point >= bands[band].points) {
		return PA_TUNE_NONE;
	}
	uint8_t v = *stored_at(band, row, point);
	return v != 0u ? v : PA_TUNE_NONE;
}

static pa_tune_result_t set(uint8_t band, const uint16_t *values)
{
	uint8_t t[sizeof own_tab[0]] = { 0 }, min, max;
	md9600_cal_pa_range(band, &min, &max);
	for (uint8_t r = 0; r < MD9600_FACTORY_PA_ROWS; r++) {
		for (uint8_t i = 0; i < bands[band].points; i++) {
			uint16_t v = values[r * bands[band].points + i];
			if (v == PA_TUNE_NONE) {
				continue;
			}
			if (v < min || v > max) {
				return PA_TUNE_RANGE;
			}
			t[r * MD9600_PA_POINTS_MAX + i] = (uint8_t)v;
		}
	}
	if (!md9600_cal_pa_check(band, t)) {
		return PA_TUNE_ORDER;
	}
	uint8_t next[sizeof stored];
	memcpy(next, stored, sizeof next);
	for (uint8_t r = 0; r < MD9600_FACTORY_PA_ROWS; r++) {
		for (uint8_t i = 0; i < bands[band].points; i++) {
			uint8_t *p = band == MD9600_VHF ? &next[MD9600_FACTORY_PA_ROWS * UHF_POINTS + r * VHF_POINTS + i]
						    : &next[r * UHF_POINTS + i];
			*p = t[r * MD9600_PA_POINTS_MAX + i];
		}
	}
	if (!md9600_flash_pa_store(next)) {
		return PA_TUNE_STORE;
	}
	memcpy(stored, next, sizeof stored);
	apply();
	return PA_TUNE_OK;
}

static bool clear(void)
{
	static const uint8_t none[MD9600_PA_TUNE_BYTES];
	if (!md9600_flash_pa_store(none)) {
		return false;
	}
	memset(stored, 0, sizeof stored);
	apply();
	return true;
}

static uint16_t level_drive(uint8_t band, uint8_t point, uint8_t level)
{
	uint16_t d = md9600_cal_apc_level(band, point, level);
	return d == 0xFFFFu ? PA_TUNE_NONE : d;
}

static bool ignored(uint8_t band)
{
	return band < 2u && ignored_band[band];
}

const hal_pa_tune_t md9600_pa_tune = {
	.rows = MD9600_FACTORY_PA_ROWS,
	.row_names = row_names,
	.band_count = 2,
	.bands = bands,
	.levels = MD9600_POWER_LEVELS,
	.unit = "drive step",
	.factory = factory,
	.own = own,
	.set = set,
	.clear = clear,
	.level_drive = level_drive,
	.ignored = ignored,
};

#else

void md9600_pa_tune_load(void)
{
}

const uint8_t *md9600_pa_tune_own(uint8_t band)
{
	(void)band;
	return NULL;	// the factory rows alone; a stored tuning waits in its sector for a build with the switch on
}

#endif
