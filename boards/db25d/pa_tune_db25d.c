// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// DB25-D transmit power tuning (hal/hal_pa_tune.h, docs/spec/hardware-db25d.md 6.7): a person's own DAC values for the
// calibration page's two PA tables (low 0x056, high 0x045) at each of its eight points per band, laid over the page's
// by calibration_db25d.c and stored in the storage's power tuning sector (flash_db25d.c). The page is only read. The
// five power levels all come from the two rows (radio_db25d.c level_plan), so none is fixed.
//
// Checked twice. At set: each value from DB25D_PA_MIN to the band's cap, and with the page's values where none is set,
// low under high at every point; else nothing is stored. At start-up: a stored band that no longer passes (a changed
// page, a lower cap in a newer firmware) is ignored, the page's rows apply, and patune.ignored says so. The cap is
// DB25D_PA_TUNE_MAX_VHF / _UHF, or while that is 0 the highest value of the band's high row, so a tuning never drives
// harder than the page's top. Pure: the storage comes through db25d_flash_pa_load/store, so this runs in
// db25dPaTuneTest against the page reader with a fake store.
#include <string.h>
#include "config.h"
#include "db25d.h"

#if CONFIG_PA_TUNE

#define DB25D_PA_MIN	1u	// any drive: the levels scale the rows down, never under 1 (db25d_cal_tx_plan)
#define BANDS		2u
#define ROW_VALUES	(DB25D_PA_ROWS * DB25D_CAL_POINTS)

// The radio's own per-band cap in DAC counts, set from a wattmeter. 0: the band's highest high-row value
#ifndef DB25D_PA_TUNE_MAX_VHF
#define DB25D_PA_TUNE_MAX_VHF	0u
#endif
#ifndef DB25D_PA_TUNE_MAX_UHF
#define DB25D_PA_TUNE_MAX_UHF	0u
#endif
static const uint16_t cap_own[BANDS] = { DB25D_PA_TUNE_MAX_VHF, DB25D_PA_TUNE_MAX_UHF };

// The range is set at load: the cap comes from the page when the radio has none of its own
static pa_tune_band_t bands[BANDS] = {
	[DB25D_PA_VHF] = { "VHF", DB25D_CAL_POINTS, NULL, DB25D_PA_MIN, 0, 0 },
	[DB25D_PA_UHF] = { "UHF", DB25D_CAL_POINTS, NULL, DB25D_PA_MIN, 0, 0 },
};
// The stock TUNE page's names for its tables, lowest drive first (the radio's "L" and "H")
static const char *const row_names[DB25D_PA_ROWS] = { "Low", "High" };

static uint16_t own_tab[BANDS][ROW_VALUES];	// as stored: 0 = the page's
static uint16_t live[BANDS][ROW_VALUES];	// what calibration_db25d.c lays over the page while the band passes
static bool ignored_band[BANDS];

// The highest value the high row has on the band, or the radio's own cap; 0 without a page
static uint16_t cap(uint8_t band)
{
	uint16_t top = 0, v;
	for (uint8_t i = 0; i < DB25D_CAL_POINTS; i++) {
		if (db25d_cal_pa_factory(band, DB25D_PA_ROWS - 1u, i, &v) && v > top) {
			top = v;
		}
	}
	return cap_own[band] != 0u && top != 0u ? cap_own[band] : top;
}

// A band's own rows (0 = the page's) in range and rising over the page's
static pa_tune_result_t check(uint8_t band, const uint16_t *t)
{
	for (uint8_t i = 0; i < DB25D_CAL_POINTS; i++) {
		uint16_t prev = 0;
		for (uint8_t r = 0; r < DB25D_PA_ROWS; r++) {
			uint16_t v = t[r * DB25D_CAL_POINTS + i], f;
			if (v != 0u && (v < bands[band].min || v > bands[band].max)) {
				return PA_TUNE_RANGE;
			}
			if (!db25d_cal_pa_factory(band, r, i, &f)) {
				return PA_TUNE_RANGE;	// no page value there: nothing to tune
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

static void encode(uint8_t *out, const uint16_t tab[BANDS][ROW_VALUES])
{
	for (uint8_t b = 0; b < BANDS; b++) {
		for (uint8_t i = 0; i < ROW_VALUES; i++) {
			out[2u * (b * ROW_VALUES + i)] = (uint8_t)tab[b][i];
			out[2u * (b * ROW_VALUES + i) + 1u] = (uint8_t)(tab[b][i] >> 8);
		}
	}
}

// own_tab into the rows calibration_db25d.c lays over the page's, each band checked as at set
static void apply(void)
{
	for (uint8_t b = 0; b < BANDS; b++) {
		bool any = false;
		for (uint8_t i = 0; i < ROW_VALUES; i++) {
			any |= own_tab[b][i] != 0u;
		}
		bool bad = any && check(b, own_tab[b]) != PA_TUNE_OK;
		// The radio task reads the rows at each key-up; the debug link only writes them while the radio receives
		db25d_cal_pa_own(b, NULL);
		memcpy(live[b], own_tab[b], sizeof live[b]);
		ignored_band[b] = bad;
		db25d_cal_pa_own(b, any && !bad ? live[b] : NULL);
	}
}

void db25d_pa_tune_load(void)
{
	uint8_t rec[DB25D_PA_TUNE_BYTES];
	for (uint8_t b = 0; b < BANDS; b++) {
		bands[b].point_hz = db25d_cal_points(b);
		bands[b].max = cap(b);
	}
	if (!db25d_flash_pa_load(rec)) {
		memset(rec, 0, sizeof rec);
	}
	for (uint8_t b = 0; b < BANDS; b++) {
		for (uint8_t i = 0; i < ROW_VALUES; i++) {
			const uint8_t *p = &rec[2u * (b * ROW_VALUES + i)];
			own_tab[b][i] = (uint16_t)(p[0] | p[1] << 8);
		}
	}
	apply();
}

static uint16_t factory(uint8_t band, uint8_t row, uint8_t point)
{
	uint16_t v;
	return band < BANDS && db25d_cal_pa_factory(band, row, point, &v) ? v : PA_TUNE_NONE;
}

static uint16_t own(uint8_t band, uint8_t row, uint8_t point)
{
	if (band >= BANDS || row >= DB25D_PA_ROWS || point >= DB25D_CAL_POINTS) {
		return PA_TUNE_NONE;
	}
	uint16_t v = own_tab[band][row * DB25D_CAL_POINTS + point];
	return v != 0u ? v : PA_TUNE_NONE;
}

static bool save(const uint16_t next[BANDS][ROW_VALUES])
{
	uint8_t rec[DB25D_PA_TUNE_BYTES];
	encode(rec, next);
	if (!db25d_flash_pa_store(rec)) {
		return false;
	}
	memcpy(own_tab, next, sizeof own_tab);
	apply();
	return true;
}

static pa_tune_result_t set(uint8_t band, const uint16_t *values)
{
	uint16_t t[ROW_VALUES] = { 0 };
	if (band >= BANDS) {
		return PA_TUNE_RANGE;
	}
	for (uint8_t i = 0; i < ROW_VALUES; i++) {
		uint16_t v = values[i];
		if (v == PA_TUNE_NONE) {
			continue;
		}
		if (v < bands[band].min || v > bands[band].max) {
			return PA_TUNE_RANGE;
		}
		t[i] = v;
	}
	pa_tune_result_t res = check(band, t);
	if (res != PA_TUNE_OK) {
		return res;
	}
	uint16_t next[BANDS][ROW_VALUES];
	memcpy(next, own_tab, sizeof next);
	memcpy(next[band], t, sizeof t);
	return save(next) ? PA_TUNE_OK : PA_TUNE_STORE;
}

static bool clear(void)
{
	static const uint16_t none[BANDS][ROW_VALUES];
	return save(none);
}

static uint16_t level_drive(uint8_t band, uint8_t point, uint8_t level)
{
	if (band >= BANDS || point >= DB25D_CAL_POINTS || level >= board.power_count) {
		return PA_TUNE_NONE;
	}
	uint16_t d = db25d_level_drive(bands[band].point_hz[point], level);
	return d != 0u ? d : PA_TUNE_NONE;
}

static bool ignored(uint8_t band)
{
	return band < BANDS && ignored_band[band];
}

const hal_pa_tune_t db25d_pa_tune = {
	.rows = DB25D_PA_ROWS,
	.row_names = row_names,
	.band_count = BANDS,
	.bands = bands,
	.levels = 5,			// board.c power_names: all five from the two rows
	.unit = "DAC count",
	.factory = factory,
	.own = own,
	.set = set,
	.clear = clear,
	.level_drive = level_drive,
	.ignored = ignored,
};

#else

void db25d_pa_tune_load(void)
{
}

#endif
