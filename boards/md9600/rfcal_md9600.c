// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// MD-9600 calibration as the RF code uses it (md9600.h; docs/spec/hardware-md9600.md 11, 19.8): the PA drive per power
// level and the squelch thresholds, on top of the row reader (cal_md9600.h). The layout is unverified, so the squelch
// rows count only when they look plausible: present and level 1 apart from level 9, else the noise reading stays
// unscaled. The PA rows are judged where they are used: a power level is refused only when the row it is built from
// holds no value at the frequency, isn't above the row below it, or would drive no harder than the level below. A bad
// point elsewhere in the band, or rows that don't fit the measured shape, once refused every level on the whole band
// (hardware-md9600.md 5.6).
#include "md9600.h"
#include "radio/pa_level.h"

// The factory PA rows, lowest first
static const md9600_cal_row_t pa_row[MD9600_FACTORY_PA_ROWS] = {
	MD9600_CAL_POWER_LOW, MD9600_CAL_POWER_MID_LOW, MD9600_CAL_POWER_MID, MD9600_CAL_POWER_HIGH,
};

// Keep the tested -L drives where they fit. Otherwise use their shares of the bench rows (456/816, 880/992).
// The ramp floor is 5% over the highest measured turn-on share (UHF 0.44, VHF 0.79).
#define LOW_FLOOR_STEP	16u		// one stored count over the ramp floor
typedef struct {
	uint16_t low;				// nominal -L drive
	uint16_t low_part;			// -L as a part of the lowest row, per mille
	uint16_t top_step;			// H+ over the top row
	uint16_t floor_part;			// PA turn-on as a part of the lowest row, per mille
	uint8_t tune_min;			// minimum editable row byte in the power tuning interface
} pa_band_t;

static const pa_band_t pa_band[2] = {
	[MD9600_UHF] = { 456, 559, 337, 470, 28 },
	[MD9600_VHF] = { 880, 887, 45, 830, 55 },
};

// The levels' places in md9600_cal_apc's table
enum { LV_MIN, LV_L, LV_M, LV_H, LV_TOP };	// -L, L to H (rows 0-2), H+

// A PA row's byte at point i: a person's own value where own has one (power tuning, pa_tune_md9600.c; 0 = none),
// else the factory's. own: MD9600_FACTORY_PA_ROWS x MD9600_PA_POINTS_MAX, or NULL for the factory rows alone. An own
// value only stands in for a factory one: a radio without its factory rows transmits on none, own values or not
static bool pa_point(uint8_t band, const uint8_t *own, uint8_t row, uint8_t i, int32_t *v)
{
	uint8_t b;
	if (!md9600_cal_row_point(pa_row[row], band == MD9600_VHF, i, &b)) {
		return false;
	}
	*v = own != NULL && own[row * MD9600_PA_POINTS_MAX + i] != 0u ? own[row * MD9600_PA_POINTS_MAX + i] : b;
	return true;
}

static bool pa_ok(uint8_t band, const uint8_t *own)
{
	for (uint8_t i = 0; i < md9600_cal_points(band); i++) {
		int32_t prev = 0;
		for (uint8_t l = 0; l < MD9600_FACTORY_PA_ROWS; l++) {
			int32_t v;
			if (!pa_point(band, own, l, i, &v) || v <= prev) {
				return false;
			}
			prev = v;
		}
	}
	return true;
}

static bool sql_ok(uint8_t band)
{
	for (uint8_t i = 0; i < md9600_cal_points(band); i++) {
		int32_t l1, l9;
		if (!md9600_cal_row(MD9600_CAL_SQ1_OPEN, md9600_cal_point_hz(band, i), &l1) ||
		    !md9600_cal_row(MD9600_CAL_SQ9_OPEN, md9600_cal_point_hz(band, i), &l9) || l1 == l9) {
			return false;
		}
	}
	return true;
}

uint8_t md9600_cal_rf_rows(uint8_t band)
{
	int32_t v;
	uint8_t r = 0;
	if (md9600_cal_row(MD9600_CAL_RX_TUNE, md9600_cal_point_hz(band, 0), &v)) {
		r |= MD9600_CALOK_RX;
	}
	if (pa_ok(band, md9600_pa_tune_own(band))) {
		r |= MD9600_CALOK_PA;
	}
	if (sql_ok(band)) {
		r |= MD9600_CALOK_SQL;
	}
	return r;
}

static uint8_t band_of_hz(uint32_t hz)
{
	return hz < MD9600_BAND_SPLIT_HZ ? MD9600_VHF : MD9600_UHF;
}

static uint16_t x16(int32_t v)
{
	v *= 16;	// DAC values and 12-bit readings are the stored byte x 16
	return (uint16_t)(v < 0 ? 0 : v > 4095 ? 4095 : v);
}

// A PA row at hz from its points (own values in place of the factory's where own has them), on the factory curve.
// Only when the points the value is read from hold one (neither 0xFF nor 0x00, as md9600_cal_row_near): a bad point
// elsewhere in the band leaves this frequency alone
static bool pa_row_at(uint32_t hz, const uint8_t *own, uint8_t row, uint16_t *dac)
{
	uint8_t band = band_of_hz(hz), lo;
	int32_t v[9] = { 0 };
	if (row >= MD9600_FACTORY_PA_ROWS) {
		return false;
	}
	uint8_t n = md9600_cal_curve_points(band == MD9600_VHF, hz, &lo);
	for (uint8_t i = lo; i < lo + n; i++) {
		if (!pa_point(band, own, row, i, &v[i]) || v[i] == 0 || v[i] == 0xFF) {
			return false;
		}
	}
	*dac = x16(md9600_cal_curve(band == MD9600_VHF, v, hz));
	return *dac != 0;
}

bool md9600_cal_pa_row(uint32_t hz, uint8_t row, uint16_t *dac)
{
	return pa_row_at(hz, md9600_pa_tune_own(band_of_hz(hz)), row, dac);
}

// A level's drive, judged level by level (hardware-md9600.md 5.6): every level needs the front-end row and the lowest
// PA row at this frequency, so a band the factory never set up for transmit stays refused. L, M, H and H+ each stand
// on their own row (rows 0-3, H+ a step over row 3), refused when that row holds no value here, isn't above the row
// below it where that one has a value, or drives no harder than the highest level under it that transmits
static bool apc(uint32_t hz, const uint8_t *own, uint8_t power, uint16_t *dac)
{
	const pa_band_t *b = &pa_band[band_of_hz(hz)];
	int32_t v;
	uint16_t row[MD9600_FACTORY_PA_ROWS];
	if (power >= MD9600_POWER_LEVELS || !md9600_cal_row(MD9600_CAL_RX_TUNE, hz, &v) ||
	    !pa_row_at(hz, own, 0, &row[0])) {
		return false;
	}
	uint16_t floor = pa_level_part(row[0], b->floor_part);
	uint16_t min = (uint16_t)(floor + LOW_FLOOR_STEP);
	uint16_t row0 = row[0] > MD9600_APC_MAX ? MD9600_APC_MAX : row[0];
	uint16_t low = b->low;
	if (low < min || low >= row0) {
		low = pa_level_part(row[0], b->low_part);
		if (low < min) {
			low = min;
		}
	}
	bool low_ok = low < row0;
	if (power == LV_MIN) {
		*dac = low_ok ? low : 0u;
		return low_ok;
	}
	uint16_t below = low_ok ? low : floor;	// start with the highest usable drive below L
	bool have = true;		// the row under this one holds a value here
	for (uint8_t l = LV_L; l <= power; l++) {
		uint8_t r = (uint8_t)(l - LV_L);
		bool has = r == 0u || pa_row_at(hz, own, r, &row[r]);
		bool ok = has && !(r > 0u && have && row[r] <= row[r - 1u]);
		uint16_t d = 0;
		if (ok) {
			// H+ follows the radio's own top row (the rows differ between radios), up to the most drive we give the
			// PA: the output is flat well before it (2250 gave 47.1 W), so a row past it gets the most and still
			// transmits
			uint32_t t = (uint32_t)row[r] + (l == LV_TOP ? b->top_step : 0u);
			d = (uint16_t)(t > MD9600_APC_MAX ? MD9600_APC_MAX : t);
			ok = d > below;
		}
		if (l == power) {
			*dac = d;
			return ok;
		}
		if (ok) {
			below = d;
		}
		have = has;
	}
	return false;
}

bool md9600_cal_apc(uint32_t hz, uint8_t power, uint16_t *dac)
{
	return apc(hz, md9600_pa_tune_own(band_of_hz(hz)), power, dac);
}

void md9600_cal_pa_range(uint8_t band, uint8_t *min, uint8_t *max)
{
	// Keep the power tuning editor's range. The drive checks use the rows in force at each frequency.
	*min = band < 2u ? pa_band[band].tune_min : 0xFFu;
	*max = (uint8_t)(MD9600_APC_MAX / 16u);
}

bool md9600_cal_pa_check(uint8_t band, const uint8_t *own)
{
	uint8_t min, max;
	if (band >= 2u) {
		return false;
	}
	md9600_cal_pa_range(band, &min, &max);
	for (uint8_t r = 0; r < MD9600_FACTORY_PA_ROWS; r++) {
		for (uint8_t i = 0; i < md9600_cal_points(band); i++) {
			uint8_t v = own[r * MD9600_PA_POINTS_MAX + i];
			if (v != 0u && (v < min || v > max)) {
				return false;
			}
		}
	}
	// Every level transmits at every point with these rows: the rows rise, and the levels they give rise too
	for (uint8_t i = 0; i < md9600_cal_points(band); i++) {
		int32_t row0;
		// Preserve the power tuning editor's first-row minimum for the effective table.
		if (!pa_point(band, own, 0, i, &row0) || row0 <= min) {
			return false;
		}
		for (uint8_t l = 0; l < MD9600_POWER_LEVELS; l++) {
			uint16_t d;
			if (!apc(md9600_cal_point_hz(band, i), own, l, &d)) {
				return false;
			}
		}
	}
	return true;
}

bool md9600_cal_pa_factory(uint8_t band, uint8_t row, uint8_t point, uint8_t *v)
{
	int32_t x;
	if (band >= 2u || row >= MD9600_FACTORY_PA_ROWS || point >= md9600_cal_points(band) ||
	    !pa_point(band, NULL, row, point, &x)) {
		return false;
	}
	*v = (uint8_t)x;
	return true;
}

uint16_t md9600_cal_apc_level(uint8_t band, uint8_t point, uint8_t power)
{
	uint16_t d;
	if (band >= 2u || point >= md9600_cal_points(band) || !md9600_cal_apc(md9600_cal_point_hz(band, point), power, &d)) {
		return 0xFFFFu;
	}
	return d;
}

uint16_t md9600_cal_apc_floor(uint32_t hz, uint16_t apc)
{
	uint16_t row0;
	if (!md9600_cal_pa_row(hz, 0, &row0)) {
		return 0u;
	}
	uint16_t floor = pa_level_part(row0, pa_band[band_of_hz(hz)].floor_part);
	return floor < apc ? floor : 0u;
}

bool md9600_cal_squelch(uint32_t hz, uint16_t *l1_open, uint16_t *l9_open)
{
	int32_t l1, l9;
	if (!sql_ok(band_of_hz(hz)) || !md9600_cal_row(MD9600_CAL_SQ1_OPEN, hz, &l1) ||
	    !md9600_cal_row(MD9600_CAL_SQ9_OPEN, hz, &l9)) {
		return false;
	}
	*l1_open = x16(l1);	// the thresholds are 8-bit readings: the 12-bit average >> 4 (unverified)
	*l9_open = x16(l9);
	return *l1_open != *l9_open;
}
