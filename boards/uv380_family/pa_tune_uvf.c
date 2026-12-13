// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// UV380 family transmit power tuning (hal/hal_pa_tune.h, docs/spec/hardware-dm1701.md 7.3): a person's own bytes for
// the four power rows of the calibration table (very low, low, mid, high) at each of its points, laid over the table's
// by calibration_uvf.c and stored in the board's power tuning sector (flash_uvf.c). The calibration table and its
// working copy are only read.
//
// Checked twice. At set: each value from UVF_PA_MIN to the band's cap, and with the table's values where none is set,
// the rows rise at every point; else nothing is stored. At start-up: a stored band that no longer passes (a changed
// calibration, a lower cap in a newer firmware) is ignored, the table's rows apply, and patune.ignored says so. The cap
// is the radio's uvf_variant.pa_tune_max, or without one the highest value of the band's high row, so a tuning never
// drives harder than the calibration's top. Pure: the flash comes through uvf_flash_pa_load/store, so pa_tune_uvf
// runs in uvfPaTuneTest against the calibration reader with a fake store.
#include <string.h>
#include "config.h"
#include "uvf.h"

#if CONFIG_PA_TUNE

#define VHF_POINTS	5u
#define UHF_POINTS	9u
// The lowest own value: 176 DAC counts, so the levels under 1 W, parts of the rows' drives (power_uvf.h), still have drive
#define UVF_PA_MIN	11u

enum { VHF, UHF };

// The calibration's power points (hardware-dm1701.md 12.3): 10 MHz apart from 135 and 400 MHz
static const uint32_t vhf_hz[VHF_POINTS] = { 135000000u, 145000000u, 155000000u, 165000000u, 175000000u };
static const uint32_t uhf_hz[UHF_POINTS] = {
	400000000u, 410000000u, 420000000u, 430000000u, 440000000u, 450000000u, 460000000u, 470000000u, 480000000u,
};
// The range is set at load: the cap comes from the calibration when the radio has none of its own
static pa_tune_band_t bands[2] = {
	[VHF] = { "VHF", VHF_POINTS, vhf_hz, UVF_PA_MIN, 0, 0 },
	[UHF] = { "UHF", UHF_POINTS, uhf_hz, UVF_PA_MIN, 0, 0 },
};
// The table's names for its rows (hardware-dm1701.md 12.2), lowest drive first
static const char *const row_names[UVF_PA_ROWS] = { "Very low", "Low", "Mid", "High" };

static uint8_t stored[UVF_PA_TUNE_BYTES];	// as in the record: VHF rows x 5, then UHF rows x 9; 0 = the table's
static uint8_t own_tab[2][UVF_PA_ROWS * UVF_PA_POINTS_MAX];
static bool ignored_band[2];

static uint8_t *stored_in(uint8_t *s, uint8_t band, uint8_t row, uint8_t i)
{
	return band == UHF ? &s[UVF_PA_ROWS * VHF_POINTS + row * UHF_POINTS + i] : &s[row * VHF_POINTS + i];
}

// The highest value the high row has on the band, or the radio's own cap; 0 without calibration
static uint8_t cap(uint8_t band)
{
	uint8_t top = 0, v;
	for (uint8_t i = 0; i < bands[band].points; i++) {
		if (uvf_cal_pa_factory(band, UVF_PA_ROWS - 1u, i, &v) && v > top) {
			top = v;
		}
	}
	return uvf_variant.pa_tune_max[band] != 0u && top != 0u ? uvf_variant.pa_tune_max[band] : top;
}

// A band's own rows (UVF_PA_ROWS x UVF_PA_POINTS_MAX, 0 = the table's) in range and rising over the table's
static pa_tune_result_t check(uint8_t band, const uint8_t *t)
{
	for (uint8_t i = 0; i < bands[band].points; i++) {
		uint8_t prev = 0;
		for (uint8_t r = 0; r < UVF_PA_ROWS; r++) {
			uint8_t v = t[r * UVF_PA_POINTS_MAX + i], f;
			if (v != 0u && (v < bands[band].min || v > bands[band].max)) {
				return PA_TUNE_RANGE;
			}
			if (!uvf_cal_pa_factory(band, r, i, &f)) {
				return PA_TUNE_RANGE;	// no calibration on the band: nothing to tune
			}
			v = v != 0u ? v : f;
			if (r > 0u && v <= prev) {
				return PA_TUNE_ORDER;
			}
			prev = v;
		}
	}
	return PA_TUNE_OK;
}

// The stored bytes into the rows calibration_uvf.c lays over the table's, each band checked as at set
static void apply(void)
{
	for (uint8_t b = 0; b < 2u; b++) {
		uint8_t t[sizeof own_tab[0]] = { 0 };
		bool any = false;
		for (uint8_t r = 0; r < UVF_PA_ROWS; r++) {
			for (uint8_t i = 0; i < bands[b].points; i++) {
				t[r * UVF_PA_POINTS_MAX + i] = *stored_in(stored, b, r, i);
				any |= t[r * UVF_PA_POINTS_MAX + i] != 0u;
			}
		}
		bool bad = any && check(b, t) != PA_TUNE_OK;
		// The radio task reads the rows at each key-up; the debug link only writes them while the radio receives
		uvf_cal_pa_own(b, NULL);
		memcpy(own_tab[b], t, sizeof t);
		ignored_band[b] = bad;
		uvf_cal_pa_own(b, any && !bad ? own_tab[b] : NULL);
	}
}

void uvf_pa_tune_load(void)
{
	uvf_pa_tune.levels = board.power_count < PA_TUNE_LEVELS_MAX ? board.power_count : PA_TUNE_LEVELS_MAX;
	for (uint8_t b = 0; b < 2u; b++) {
		bands[b].max = cap(b);
	}
	if (!uvf_flash_pa_load(stored)) {
		memset(stored, 0, sizeof stored);
	}
	apply();
}

static uint16_t factory(uint8_t band, uint8_t row, uint8_t point)
{
	uint8_t v;
	return band < 2u && uvf_cal_pa_factory(band, row, point, &v) ? v : PA_TUNE_NONE;
}

static uint16_t own(uint8_t band, uint8_t row, uint8_t point)
{
	if (band >= 2u || row >= UVF_PA_ROWS || point >= bands[band].points) {
		return PA_TUNE_NONE;
	}
	uint8_t v = *stored_in(stored, band, row, point);
	return v != 0u ? v : PA_TUNE_NONE;
}

static pa_tune_result_t set(uint8_t band, const uint16_t *values)
{
	uint8_t t[sizeof own_tab[0]] = { 0 };
	if (band >= 2u) {
		return PA_TUNE_RANGE;
	}
	for (uint8_t r = 0; r < UVF_PA_ROWS; r++) {
		for (uint8_t i = 0; i < bands[band].points; i++) {
			uint16_t v = values[r * bands[band].points + i];
			if (v == PA_TUNE_NONE) {
				continue;
			}
			if (v < bands[band].min || v > bands[band].max) {
				return PA_TUNE_RANGE;
			}
			t[r * UVF_PA_POINTS_MAX + i] = (uint8_t)v;
		}
	}
	pa_tune_result_t res = check(band, t);
	if (res != PA_TUNE_OK) {
		return res;
	}
	uint8_t next[sizeof stored];
	memcpy(next, stored, sizeof next);
	for (uint8_t r = 0; r < UVF_PA_ROWS; r++) {
		for (uint8_t i = 0; i < bands[band].points; i++) {
			*stored_in(next, band, r, i) = t[r * UVF_PA_POINTS_MAX + i];
		}
	}
	if (!uvf_flash_pa_store(next)) {
		return PA_TUNE_STORE;
	}
	memcpy(stored, next, sizeof stored);
	apply();
	return PA_TUNE_OK;
}

static bool clear(void)
{
	static const uint8_t none[UVF_PA_TUNE_BYTES];
	if (!uvf_flash_pa_store(none)) {
		return false;
	}
	memset(stored, 0, sizeof stored);
	apply();
	return true;
}

static uint16_t level_drive(uint8_t band, uint8_t point, uint8_t level)
{
	if (band >= 2u || point >= bands[band].points) {
		return PA_TUNE_NONE;
	}
	uint16_t d = uvf_level_dac(bands[band].point_hz[point], level);
	return d == 0xFFFFu ? PA_TUNE_NONE : d;
}

static bool ignored(uint8_t band)
{
	return band < 2u && ignored_band[band];
}

// Not const: the levels are the radio's (board.power_count), set at load
hal_pa_tune_t uvf_pa_tune = {
	.rows = UVF_PA_ROWS,
	.row_names = row_names,
	.band_count = 2,
	.bands = bands,
	.unit = "drive step",
	.factory = factory,
	.own = own,
	.set = set,
	.clear = clear,
	.level_drive = level_drive,
	.ignored = ignored,
	// No level_fixed: every level comes from the calibrated rows (power_uvf.h), the five-level radios' lowest two too
};

#else

void uvf_pa_tune_load(void)
{
}

#endif
