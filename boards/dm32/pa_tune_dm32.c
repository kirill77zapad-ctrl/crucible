// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Transmit power tuning (hal/hal_pa_tune.h, hardware-dm32.md 11.5). The calibration overrides are applied by
// baofeng_cal.c. L, M, and H use the effective Low, Mid, and High rows. A preset override takes precedence, and
// unset -L and H+ use L and H. The factory page is read only. All writes go to the tuning sector.
// Stored overrides are checked again at startup. A band that no longer passes uses factory calibration and reports
// patune.ignored. Zero is the storage sentinel for automatic; the range for an override starts at 1.
#include <string.h>
#include "config.h"
#include "pa_tune_dm32.h"
#include "power_levels.h"

#if CONFIG_PA_TUNE

#include "storage/record_sector.h"

#define BANDS		2u
#define RAW_ROWS	BF_CAL_PA_ROWS
#define LEVELS		DM32_POWER_LEVELS
#define ROWS		(RAW_ROWS + LEVELS)
#define POINTS		BF_CAL_PA_POINTS
#define RAW_VALUES	(RAW_ROWS * POINTS)
#define LEGACY_RECORD_SIZE (8u + DM32_PA_TUNE_BYTES)
#define RECORD_SIZE	(3u * LEGACY_RECORD_SIZE)
#define GUIDED_POINTS	3u
#define GUIDED_TAG	1u
#define TRIAL_MS	30000u

static const pa_tune_guide_point_t guided_points[GUIDED_POINTS] = {
	{ 146000000u, 144000000u, 148000000u },
	{ 446000000u, 440000000u, 450000000u },
	{ 436000000u, 430000000u, 439999990u },
};

// Three old slots wide so a new record can append after old ones on the same erase sector. Zero is automatic.
typedef struct {
	uint8_t raw[BANDS][RAW_VALUES];
	uint8_t levels[BANDS][LEVELS][POINTS];
	uint8_t guided_tag;
	uint8_t guided_offset[GUIDED_POINTS][3];	// frequency as 10 Hz steps from the slot's lower edge
	uint8_t guided[GUIDED_POINTS][LEVELS];
	uint8_t reserved;
} tuning_record_t;
_Static_assert(sizeof(tuning_record_t) + 8u == RECORD_SIZE, "keep the existing tuning record size");

// The radio's own per-band cap in row bytes, set from a wattmeter. 0: the band's highest high-row byte
#ifndef DM32_PA_TUNE_MAX_VHF
#define DM32_PA_TUNE_MAX_VHF	0u
#endif
#ifndef DM32_PA_TUNE_MAX_UHF
#define DM32_PA_TUNE_MAX_UHF	0u
#endif
static const uint8_t cap_own[BANDS] = { DM32_PA_TUNE_MAX_VHF, DM32_PA_TUNE_MAX_UHF };

#ifndef DM32_PA_BENCH
#define DM32_PA_BENCH	0
#endif

// Highest PA drop-out from the sweep (934, hardware-dm32.md 11.4) plus 60 counts of margin. Use the
// factory's ramp reference or Low drive where either is lower.
#define DM32_TUNE_FLOOR_DAC	994u

static const record_sector_t legacy_sector = {
	.addr = DM32_PA_SECTOR, .size = DM32_PA_SECTOR_SIZE, .magic = { 'D', '3', '2', 'P' },
	.record_size = LEGACY_RECORD_SIZE,
};
static const record_sector_t pa_sector = {
	.addr = DM32_PA_SECTOR, .size = DM32_PA_SECTOR_SIZE, .magic = { 'D', '3', '2', 'Q' },
	.record_size = 8u + sizeof(tuning_record_t),
};

static uint32_t vhf_hz[POINTS], uhf_hz[POINTS];
// The cap is set at load. The lowest level's floor is checked from the combined rows at each point.
static pa_tune_band_t bands[BANDS] = {
	[BF_CAL_VHF] = { .name = "VHF", .points = POINTS, .point_hz = vhf_hz, .min = 1 },
	[BF_CAL_UHF] = { .name = "UHF", .points = POINTS, .point_hz = uhf_hz, .min = 1 },
};
static const char *const row_names[ROWS] = { "Low", "Mid", "High", "-L", "L", "M", "H", "H+" };

static const hal_flash_t *store;	// NULL: nothing can be stored
static tuning_record_t stored;
typedef struct {
	uint32_t hz;
	uint16_t max;
	uint8_t steps[LEVELS];
} guided_profile_t;

typedef struct {
	uint8_t raw[BANDS][RAW_VALUES];
	bool ignored[BANDS];
	uint16_t drives[BANDS][POINTS][LEVELS];
	uint8_t points[BANDS];
	guided_profile_t profiles[GUIDED_POINTS];
} tuning_snapshot_t;

static tuning_snapshot_t snapshots[2];
static uint8_t active_snapshot;
static volatile uint32_t trial_hz, trial_start, tested_hz;
static volatile uint16_t trial_step;
static volatile bool trial_dmr;

static void build_guided(guided_profile_t *profiles);

static const tuning_snapshot_t *active_tuning(void)
{
	return &snapshots[__atomic_load_n(&active_snapshot, __ATOMIC_ACQUIRE)];
}

static const uint8_t *calibration_rows(uint8_t band)
{
	return active_tuning()->raw[band];
}

// The highest byte the high row has on the band, or the radio's own cap; 0 without calibration
static uint8_t cap(uint8_t band)
{
	uint8_t top = 0, v;
	for (uint8_t i = 0; i < POINTS; i++) {
		if (bf_cal_power_factory(band, RAW_ROWS - 1u, i, &v) && v > top) {
			top = v;
		}
	}
	return cap_own[band] != 0u && top != 0u ? cap_own[band] : top;
}

static bf_cal_power_points_t drive_rows(const uint8_t v[RAW_ROWS])
{
	return (bf_cal_power_points_t){ .low = (uint16_t)(v[0] * 16u), .mid = (uint16_t)(v[1] * 16u),
		.high = (uint16_t)(v[2] * 16u) };
}

static void level_drives(const bf_cal_power_points_t *rows, uint32_t hz,
			 const uint8_t own[LEVELS][POINTS], uint8_t point, uint16_t out[LEVELS])
{
	for (uint8_t l = 1u; l < LEVELS - 1u; l++) {
		uint8_t v = own[l][point];
		out[l] = v != 0u ? v * 16u : dm32_level_drive(rows, hz, l);
	}
	uint8_t low = own[0][point], high = own[LEVELS - 1u][point];
	out[0] = low != 0u ? low * 16u : out[1];
	out[LEVELS - 1u] = high != 0u ? high * 16u : out[LEVELS - 2u];
}

static pa_tune_result_t check(uint8_t band, const uint8_t *t, const uint8_t direct[LEVELS][POINTS])
{
	for (uint8_t i = 0; i < POINTS; i++) {
		uint8_t fac[RAW_ROWS], use[RAW_ROWS];
		for (uint8_t r = 0; r < RAW_ROWS; r++) {
			uint8_t v = t[r * POINTS + i], f;
			if (v != 0u && (v < bands[band].min || v > bands[band].max)) {
				return PA_TUNE_RANGE;
			}
			if (!bf_cal_power_factory(band, r, i, &f)) {
				return PA_TUNE_RANGE;	// no calibration: nothing to tune
			}
			fac[r] = f;
			use[r] = v != 0u ? v : f;
		}
		bool raw_changed = memcmp(fac, use, sizeof fac) != 0;
		bool preset_changed = false;
		for (uint8_t l = 0; l < LEVELS; l++) {
			if (direct[l][i] > bands[band].max) {
				return PA_TUNE_RANGE;
			}
			preset_changed |= direct[l][i] != 0u;
		}
		if (!raw_changed && !preset_changed) {
			continue;
		}

		uint32_t hz = bands[band].point_hz[i];
		bf_cal_power_points_t factory = drive_rows(fac), effective = drive_rows(use);
		uint16_t least = dm32_floor_drive(&factory, hz);
		least = least < DM32_TUNE_FLOOR_DAC ? least : DM32_TUNE_FLOOR_DAC;
		if (factory.low != 0u && factory.low < least) {
			least = factory.low;
		}
		uint16_t drives[LEVELS];
		level_drives(&effective, hz, direct, i, drives);
		if ((raw_changed && dm32_floor_drive(&effective, hz) < least) || drives[0] < least) {
			return PA_TUNE_RANGE;
		}
		if (raw_changed && (use[1] <= use[0] || use[2] <= use[1])) {
			return PA_TUNE_ORDER;
		}
		if (drives[0] > drives[1] || drives[1] >= drives[2] || drives[2] >= drives[3] || drives[3] > drives[4]) {
			return PA_TUNE_ORDER;
		}
	}
	return PA_TUNE_OK;
}

static void build_direct(tuning_snapshot_t *next, uint8_t band)
{
	for (uint8_t l = 0; l < LEVELS; l++) {
		for (uint8_t i = 0; i < POINTS; i++) {
			if (stored.levels[band][l][i] != 0u) {
				next->points[band] |= (uint8_t)(1u << i);
			}
		}
	}
	if (next->points[band] == 0u) {
		return;
	}
	for (uint8_t i = 0; i < POINTS; i++) {
		uint8_t effective[RAW_ROWS];
		for (uint8_t r = 0; r < RAW_ROWS; r++) {
			uint8_t own_value = next->raw[band][r * POINTS + i];
			uint8_t factory_value = 0;
			(void)bf_cal_power_factory(band, r, i, &factory_value);
			effective[r] = own_value != 0u ? own_value : factory_value;
		}
		bf_cal_power_points_t rows = drive_rows(effective);
		level_drives(&rows, bands[band].point_hz[i], stored.levels[band], i, next->drives[band][i]);
	}
}

static void apply(void)
{
	// Host Link is the only runtime writer. The higher-priority radio task can key while a write is in
	// progress, so publish the raw rows, effective preset drives and guided profiles together.
	uint8_t index = active_snapshot ^ 1u;
	tuning_snapshot_t *next = &snapshots[index];
	memset(next, 0, sizeof *next);
	for (uint8_t b = 0; b < BANDS; b++) {
		static const uint8_t empty_rows[RAW_VALUES];
		static const uint8_t empty_levels[LEVELS][POINTS];
		const uint8_t *raw = stored.raw[b];
		const uint8_t (*levels)[POINTS] = stored.levels[b];
		if ((memcmp(raw, empty_rows, sizeof empty_rows) != 0 ||
		     memcmp(levels, empty_levels, sizeof empty_levels) != 0) &&
		    check(b, raw, levels) != PA_TUNE_OK) {
			next->ignored[b] = true;
			continue;
		}
		memcpy(next->raw[b], raw, sizeof next->raw[b]);
		build_direct(next, b);
	}
	build_guided(next->profiles);
	__atomic_store_n(&active_snapshot, index, __ATOMIC_RELEASE);
}

void dm32_pa_tune_load(const hal_flash_t *flash)
{
	store = flash != NULL && flash->size != 0u && flash->erase_size == DM32_PA_SECTOR_SIZE ? flash : NULL;
	for (uint8_t i = 0; i < POINTS; i++) {
		vhf_hz[i] = bf_cal_power_point_hz(BF_CAL_VHF, i);
		uhf_hz[i] = bf_cal_power_point_hz(BF_CAL_UHF, i);
	}
	for (uint8_t b = 0; b < BANDS; b++) {
		bands[b].max = cap(b);
	}
	memset(&stored, 0, sizeof stored);
	trial_step = 0u;
	tested_hz = 0u;
	if (store != NULL && !record_sector_load(store, &pa_sector, (uint8_t *)&stored)) {
		// A missing or torn new record leaves the latest legacy one available.
		(void)record_sector_load(store, &legacy_sector, (uint8_t *)&stored);
	}
	apply();
	bf_cal_power_own(calibration_rows);
}

static uint16_t factory(uint8_t band, uint8_t row, uint8_t point)
{
	if (row >= RAW_ROWS && row < ROWS) {
		row = dm32_power_row((uint8_t)(row - RAW_ROWS));
	}
	uint8_t v;
	return bf_cal_power_factory(band, row, point, &v) ? v : PA_TUNE_NONE;
}

static uint16_t own(uint8_t band, uint8_t row, uint8_t point)
{
	if (band >= BANDS || row >= ROWS || point >= POINTS) {
		return PA_TUNE_NONE;
	}
	uint8_t v = row >= RAW_ROWS ? stored.levels[band][row - RAW_ROWS][point] : stored.raw[band][row * POINTS + point];
	return v != 0u ? v : PA_TUNE_NONE;
}

static bool save(const tuning_record_t *next)
{
	if (store == NULL || !record_sector_save(store, &pa_sector, (const uint8_t *)next)) {
		return false;
	}
	stored = *next;
	apply();
	return true;
}

static pa_tune_result_t set(uint8_t band, const uint16_t *values)
{
	if (band >= BANDS) {
		return PA_TUNE_RANGE;
	}
	tuning_record_t next = stored;
	for (uint8_t i = 0; i < ROWS * POINTS; i++) {
		uint16_t v = values[i];
		if (v == PA_TUNE_NONE) {
			v = 0u;
		} else if (v < bands[band].min || v > bands[band].max) {
			return PA_TUNE_RANGE;
		}
		if (i < RAW_VALUES) {
			next.raw[band][i] = (uint8_t)v;
		} else {
			uint8_t j = (uint8_t)(i - RAW_VALUES);
			next.levels[band][j / POINTS][j % POINTS] = (uint8_t)v;
		}
	}
	pa_tune_result_t res = check(band, next.raw[band], next.levels[band]);
	if (res != PA_TUNE_OK) {
		return res;
	}
	return save(&next) ? PA_TUNE_OK : PA_TUNE_STORE;
}

static bool clear(void)
{
	trial_step = 0u;
	tested_hz = 0u;
	static const tuning_record_t none;
	return save(&none);
}

typedef struct {
	uint8_t low, high;
	int32_t part, span;
} frequency_window_t;

static frequency_window_t frequency_window(uint8_t band, uint32_t hz)
{
	const uint32_t *points = bands[band].point_hz;
	if (hz <= points[0]) {
		return (frequency_window_t){ .span = 1 };
	}
	if (hz >= points[POINTS - 1u]) {
		return (frequency_window_t){ .low = POINTS - 1u, .high = POINTS - 1u, .span = 1 };
	}
	// In 100 Hz units the signed products fit in 32 bits across a 17.5 MHz interval.
	uint32_t step = points[1] - points[0];
	uint8_t low = (uint8_t)((hz - points[0]) / step);
	int32_t part = (int32_t)((hz - points[low]) / 100u);
	return (frequency_window_t){ .low = low, .high = part == 0 ? low : low + 1u,
				     .part = part, .span = (int32_t)(step / 100u) };
}

static int32_t interpolate(frequency_window_t window, int32_t lo, int32_t hi)
{
	return lo + (hi - lo) * window.part / window.span;
}

static bool guided_frequency(uint8_t point, uint32_t hz)
{
	return point < GUIDED_POINTS && hz >= guided_points[point].low_hz &&
	       hz <= guided_points[point].high_hz;
}

static uint16_t guided_cap(uint8_t point, uint32_t hz)
{
	if (!guided_frequency(point, hz)) {
		return 0u;
	}
	uint8_t band = hz < DM32_UHF_FROM_HZ ? BF_CAL_VHF : BF_CAL_UHF;
	frequency_window_t w = frequency_window(band, hz);
	uint8_t lo, hi;
	if (!bf_cal_power_factory(band, RAW_ROWS - 1u, w.low, &lo) ||
	    !bf_cal_power_factory(band, RAW_ROWS - 1u, w.high, &hi)) {
		return 0u;
	}
	uint16_t max = (uint16_t)(interpolate(w, lo * 16, hi * 16) / 16);
	return max < bands[band].max ? max : bands[band].max;
}

static pa_tune_result_t guided_check(uint16_t max, const uint16_t *v)
{
	for (uint8_t i = 0; i < LEVELS; i++) {
		if (v[i] == 0u || v[i] > max) {
			return PA_TUNE_RANGE;
		}
		if (i != 0u && v[i] < v[i - 1u]) {
			return PA_TUNE_ORDER;
		}
	}
	return PA_TUNE_OK;
}

static void build_guided(guided_profile_t *profiles)
{
	for (uint8_t p = 0; p < GUIDED_POINTS; p++) {
		const uint8_t *f = stored.guided_offset[p];
		uint32_t offset = f[0] | ((uint32_t)f[1] << 8) | ((uint32_t)f[2] << 16);
		uint32_t hz = guided_points[p].low_hz + 10u * offset;
		uint16_t v[LEVELS];
		for (uint8_t l = 0; l < LEVELS; l++) {
			v[l] = stored.guided[p][l];
		}
		uint16_t cap = guided_cap(p, hz);
		guided_profile_t *profile = &profiles[p];
		profile->max = cap;
		profile->hz = stored.guided_tag == GUIDED_TAG && guided_check(cap, v) == PA_TUNE_OK ? hz : 0u;
		memcpy(profile->steps, stored.guided[p], sizeof profile->steps);
	}
}

uint16_t dm32_pa_tune_drive(uint32_t hz, uint8_t level)
{
	const tuning_snapshot_t *tuning = active_tuning();
	const guided_profile_t *profile = tuning->profiles;
	for (uint8_t p = 0; p < GUIDED_POINTS; p++) {
		if (profile[p].hz == 0u || !guided_frequency(p, hz)) {
			continue;
		}
		uint8_t step = profile[p].steps[level < LEVELS ? level : LEVELS - 1u];
		uint16_t cap = hz == profile[p].hz ? profile[p].max : guided_cap(p, hz);
		if (cap != 0u) {
			// Keep the measured drive at the calibration frequency. Follow the factory High curve
			// elsewhere in this slot, bounded by the local cap. Other slots keep their own profile.
			uint32_t drive = (uint32_t)step * 16u * cap / profile[p].max;
			return (uint16_t)(drive < 16u ? 16u : drive);
		}
	}
	uint8_t band = hz < DM32_UHF_FROM_HZ ? BF_CAL_VHF : BF_CAL_UHF;
	if (tuning->points[band] != 0u) {
		frequency_window_t window = frequency_window(band, hz);
		if ((tuning->points[band] & ((1u << window.low) | (1u << window.high))) != 0u) {
			// Interpolate the already ordered outputs together across a segment with a direct edit.
			uint8_t i = level < LEVELS ? level : LEVELS - 1u;
			return (uint16_t)interpolate(window, tuning->drives[band][window.low][i], tuning->drives[band][window.high][i]);
		}
	}
	return dm32_level_drive_at(hz, level);
}

static uint16_t guided_get(uint8_t point, uint32_t *hz, uint16_t *values, bool *tested, bool *saved)
{
	uint32_t saved_hz = active_tuning()->profiles[point].hz;
	if (*hz == 0u) {
		*hz = saved_hz != 0u ? saved_hz : guided_points[point].hz;
	}
	uint16_t max = guided_cap(point, *hz);
	for (uint8_t l = 0; l < LEVELS; l++) {
		uint16_t step = max == 0u ? 0u : dm32_pa_tune_drive(*hz, l) / 16u;
		values[l] = step < max ? step : max;
	}
	*saved = max != 0u && saved_hz == *hz;
	*tested = max != 0u && tested_hz == *hz;
	return max;
}

static pa_tune_result_t guided_set(uint8_t point, uint32_t hz, const uint16_t *values)
{
	if (point >= GUIDED_POINTS) {
		return PA_TUNE_RANGE;
	}
	bool empty = true;
	for (uint8_t l = 0; l < LEVELS; l++) {
		empty &= values[l] == 0u;
	}
	if (!empty) {
		pa_tune_result_t result = guided_check(hz % 10u == 0u ? guided_cap(point, hz) : 0u, values);
		if (result != PA_TUNE_OK) {
			return result;
		}
	}
	tuning_record_t next = stored;
	if (next.guided_tag != GUIDED_TAG) {
		memset(next.guided, 0, sizeof next.guided);
		memset(next.guided_offset, 0, sizeof next.guided_offset);
	}
	next.guided_tag = GUIDED_TAG;
	uint32_t offset = empty ? 0u : (hz - guided_points[point].low_hz) / 10u;
	uint8_t *f = next.guided_offset[point];
	f[0] = (uint8_t)offset;
	f[1] = (uint8_t)(offset >> 8);
	f[2] = (uint8_t)(offset >> 16);
	for (uint8_t l = 0; l < LEVELS; l++) {
		next.guided[point][l] = (uint8_t)values[l];
	}
	trial_step = 0u;
	tested_hz = 0u;
	return save(&next) ? PA_TUNE_OK : PA_TUNE_STORE;
}

static bool guided_test(uint8_t point, uint32_t hz, uint16_t step, bool dmr, uint32_t now_ms)
{
	trial_step = 0u;
	tested_hz = 0u;
	if (step == 0u) {
		return true;
	}
	uint16_t max = guided_cap(point, hz);
	if (DM32_PA_BENCH && !dmr && max != 0u) {
		max = UINT8_MAX;
	}
	if (hz % 10u != 0u || step > max) {
		return false;
	}
	trial_start = now_ms;
	trial_hz = hz;
	trial_dmr = dmr;
	trial_step = step;
	return true;
}

uint16_t dm32_pa_tune_trial(uint32_t hz, bool simplex_ptt, bool fm, bool dmr, uint32_t now_ms)
{
	if (!simplex_ptt) {
		return 0u;
	}
	uint16_t step = trial_step;
	trial_step = 0u;
	if (step == 0u || !(trial_dmr ? dmr : fm) || hz != trial_hz || now_ms - trial_start >= TRIAL_MS) {
		return 0u;
	}
	tested_hz = hz;
	return step * 16u;
}

static const pa_tune_guided_t guided = {
	.count = GUIDED_POINTS,
	.points = guided_points,
	.bench_max = DM32_PA_BENCH ? UINT8_MAX : 0u,
	.get = guided_get,
	.set = guided_set,
	.test = guided_test,
};

static uint16_t level_drive(uint8_t band, uint8_t point, uint8_t level)
{
	if (band >= BANDS || point >= POINTS || level >= DM32_POWER_LEVELS) {
		return PA_TUNE_NONE;
	}
	return dm32_pa_tune_drive(bands[band].point_hz[point], level);
}

static bool ignored(uint8_t band)
{
	return band < BANDS && active_tuning()->ignored[band];
}

const hal_pa_tune_t dm32_pa_tune = {
	.rows = ROWS,
	.row_names = row_names,
	.band_count = BANDS,
	.bands = bands,
	.levels = DM32_POWER_LEVELS,	// board.c power_names
	.unit = "drive step",
	.factory = factory,
	.own = own,
	.set = set,
	.clear = clear,
	.level_drive = level_drive,
	.ignored = ignored,
	.guided = &guided,
	.unordered_rows = ((1u << ROWS) - 1u) & ~((1u << RAW_ROWS) - 1u),
};

#else

void dm32_pa_tune_load(const hal_flash_t *flash)
{
	(void)flash;
}

#endif
