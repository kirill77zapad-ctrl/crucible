// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Transmit power tuning: a person's own values for the board's power amplifier drive, used in place of the factory
// calibration and stored apart from it. The factory values are only read, never written. The debug link reads and
// writes the tuning (PATUNE, docs/spec/debuglink.md 3.31) and the Codeplug Editor shows factory and own values side
// by side. Optional: board.pa_tune is NULL on a radio without it (docs/feature-matrix.md).
//
// The board owns everything about its amplifier: what a row is, the frequency points, the unit, the range a value may
// take and how the rows become the drive of each power level. The core only carries the values. The board checks every
// value twice: when it is set (a value outside the range, or rows that don't rise at a point, are refused and nothing
// is stored) and when it is used (a stored table that no longer passes is ignored and the factory values apply).
#ifndef HAL_PA_TUNE_H
#define HAL_PA_TUNE_H

#include <stdint.h>
#include <stdbool.h>

#define PA_TUNE_ROWS_MAX	8u	// rows of a band
#define PA_TUNE_POINTS_MAX	16u	// frequency points of a band
#define PA_TUNE_LEVELS_MAX	16u	// power levels the rows give
#define PA_TUNE_NONE		0xFFFFu	// no value: no own value (the factory one applies), or no factory value

// set(): why a table was or wasn't stored
typedef enum {
	PA_TUNE_OK,
	PA_TUNE_RANGE,		// a value outside the band's range
	PA_TUNE_ORDER,		// the rows don't rise at a point (with the factory value where no own value is given)
	PA_TUNE_STORE,		// the board couldn't store it
} pa_tune_result_t;

typedef struct {
	const char *name;		// "UHF"
	uint8_t points;			// up to PA_TUNE_POINTS_MAX
	const uint32_t *point_hz;	// each point's frequency, lowest first
	uint16_t min, max;		// the range an own value may take, in the board's unit
	// The lowest value the first row may hold (factory or own) for the levels it gives to transmit, when that is above
	// min (a board whose lowest level sits at a fixed drive the first row must clear); 0: min. Only told, so the
	// editor can name the cell set() would refuse; the board's own check decides
	uint16_t first_min;
} pa_tune_band_t;

typedef struct {
	uint32_t hz, low_hz, high_hz;	// suggested frequency and the inclusive interval for this slot
} pa_tune_guide_point_t;

typedef struct {
	uint8_t count;
	const pa_tune_guide_point_t *points;
	uint16_t bench_max;	// optional maximum for temporary FM tests in a bench build (0: no bench mode)
	// Effective drive steps at *hz (0 selects the saved frequency or the suggested one).
	// Returns the maximum permitted step, or 0 without factory calibration.
	uint16_t (*get)(uint8_t point, uint32_t *hz, uint16_t *values, bool *tested, bool *saved);
	// Store every level in this slot, or clear it with an all-zero table.
	pa_tune_result_t (*set)(uint8_t point, uint32_t hz, const uint16_t *values);
	// Arm a time-limited test for the next simplex PTT at this frequency and mode. Zero cancels it.
	bool (*test)(uint8_t point, uint32_t hz, uint16_t step, bool dmr, uint32_t now_ms);
} pa_tune_guided_t;

typedef struct {
	uint8_t rows;			// up to PA_TUNE_ROWS_MAX, the same on every band
	const char *const *row_names;	// lowest drive first: the factory's own names ("5 W"), not measured power
	uint8_t band_count;
	const pa_tune_band_t *bands;
	uint8_t levels;			// the power levels the rows give (board.power_count), up to PA_TUNE_LEVELS_MAX
	const char *unit;		// the value's unit, for a person ("drive step")
	// The factory value of a row at a point; PA_TUNE_NONE when the radio has none (no calibration, a blank row)
	uint16_t (*factory)(uint8_t band, uint8_t row, uint8_t point);
	// The stored own value; PA_TUNE_NONE when none is set there
	uint16_t (*own)(uint8_t band, uint8_t row, uint8_t point);
	// Store a band's own values, row-major (rows x points), PA_TUNE_NONE where the factory value applies. The whole
	// table or nothing. Only called while the radio receives
	pa_tune_result_t (*set)(uint8_t band, const uint16_t *values);
	// Remove every own value on every band: back to the factory values. False when the board couldn't store it
	bool (*clear)(void);
	// The drive power level l gets at a point with the values in force now (DAC counts); PA_TUNE_NONE when the level
	// can't transmit there
	uint16_t (*level_drive)(uint8_t band, uint8_t point, uint8_t level);
	// True when the stored own values of a band failed the check at use and the factory values apply
	bool (*ignored)(uint8_t band);
	// True when level l's drive is a fixed value of the board, not made from the rows: tuning doesn't change it.
	// NULL: every level comes from the rows
	bool (*level_fixed)(uint8_t level);
	// False when no power level's drive on the band is made from the row: an own value there would change nothing, so
	// set() refuses one and the rows need not rise through it. NULL: every row is used on every band
	bool (*row_used)(uint8_t band, uint8_t row);
	// Bits for editable rows outside the ordering of the raw calibration rows. The board checks how they affect drive.
	uint8_t unordered_rows;
	const pa_tune_guided_t *guided;	// optional exact-frequency wattmeter calibration
} hal_pa_tune_t;

#endif
