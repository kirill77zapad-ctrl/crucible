// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// Five power levels from the radio's PA calibration and the PA ramps (hardware-dm32.md 11.4). Their names are in
// board_keys.h in the same order.
#ifndef DM32_POWER_LEVELS_H
#define DM32_POWER_LEVELS_H

#include <stdint.h>
#include <stdbool.h>
#include "cal/baofeng/baofeng_cal.h"
#include "radio/apc_ramp.h"
#include "radio/pa_level.h"

#define DM32_POWER_LEVELS	5u
#define DM32_UHF_FROM_HZ	280000000u	// the PA / LNA band split (8.5): the levels follow it

// -L and L use Low, M uses Mid, and H and H+ use High unless a preset has its own drive.
static inline uint8_t dm32_power_row(uint8_t level)
{
	return level < 2u ? 0u : level == 2u ? 1u : 2u;
}

static inline uint16_t dm32_level_drive(const bf_cal_power_points_t *rows, uint32_t hz, uint8_t level)
{
	uint8_t row = dm32_power_row(level);
	uint16_t drive = row == 0u ? rows->low : row == 1u ? rows->mid : rows->high;
	if (drive != 0u) {
		return drive;
	}
	// Without a usable row, keep the conservative drives used before factory presets.
	return row == 0u ? (hz < DM32_UHF_FROM_HZ ? 1064u : 1217u) : BF_CAL_FALLBACK_DAC;
}

static inline uint16_t dm32_level_drive_at(uint32_t hz, uint8_t level)
{
	bf_cal_power_points_t rows = { 0 };
	(void)bf_cal_power_held(hz, &rows);
	return dm32_level_drive(&rows, hz, level);
}

// Reference above the PA's turn-on. The previous low-power sweep set these two curve points and extended their
// slope down by a third of their difference. Retain that reference for ramp timing and the tuning floor.
static inline uint16_t dm32_floor_drive(const bf_cal_power_points_t *rows, uint32_t hz)
{
	int32_t lower, upper;
	if (hz < DM32_UHF_FROM_HZ) {
		lower = bf_cal_drive_pos(rows, 782);
		upper = bf_cal_drive_pos(rows, 1122);
	} else {
		lower = ((uint32_t)rows->high * 418u + 500u) / 1000u;
		upper = ((uint32_t)rows->high * 563u + 500u) / 1000u;
	}
	// 500 mW on the straight line in power through 1 W (lower) and 2.5 W (upper), extended down (radio/pa_level.h)
	return pa_level_below((uint16_t)(lower > 0 ? lower : 0), 1000u, (uint16_t)(upper > 0 ? upper : 0), 2500u, 500u);
}

static inline uint16_t dm32_ramp_drive_at(uint32_t hz)
{
	bf_cal_power_points_t rows;
	if (bf_cal_power_held(hz, &rows) && rows.high != 0u &&
	    (hz >= DM32_UHF_FROM_HZ || (rows.low != 0u && rows.mid != 0u))) {
		return dm32_floor_drive(&rows, hz);
	}
	return hz < DM32_UHF_FROM_HZ ? 946u : 1076u;
}

// The PA ramps' knee and DMR key-up lift use the ramp reference. The measured turn-on was 0.83-0.91 of this
// reference. At 0.92 of the reference, the knee is within 0.94-1.02 of where the ramps and lift were measured.
#define DM32_KNEE_PM	920u
static inline uint16_t dm32_knee_drive(uint16_t floor)
{
	return (uint16_t)((uint32_t)floor * DM32_KNEE_PM / 1000u);
}

// The PA ramps (hardware-dm32.md 11.4): DAC B in two parts on the shared APC ramp's curve, with the PA selected. The
// crawl runs between a part of the knee and the knee (dm32_knee_drive, or the level's own drive when lower): the PA's
// turn-on lies between them. The rise runs between the knee and the level's drive. Under about 0.5 W the PA loop
// follows the drive over milliseconds: on a shorter crawl the control winds up while the PA is dark and the carrier
// then comes up in 0.1-0.2 ms, which put the adjacent channel 17-30 dB under the carrier at the top of the UHF band.
// The key-up crawls 15 ms from 90 % of the knee (from 80 % the first part is dark and the edge came later and harder),
// then rises in 3 ms: 18 ms in all, under the 25 ms attack time of ETSI EN 300 113 clause 7.7.3. The key-up's start
// sits at or under the PA's turn-on at every swept frequency. The key-down rises down in 4 ms and crawls down in 6 ms
// to 80 % of the knee, then goes on to 0 in 2 ms: at the bottom of the UHF band 80 % of the knee was still lit, and a
// step to 0 from there put the adjacent channel 45 dB under the carrier. 12 ms in all, under the 20 ms release time of
// clause 7.8.3
#define DM32_UP_START_PCT	90u
#define DM32_UP_CRAWL_STEPS	60u
#define DM32_UP_CRAWL_US	250u	// 15 ms
#define DM32_UP_RISE_STEPS	30u
#define DM32_UP_RISE_US		100u	// 3 ms
#define DM32_DOWN_END_PCT	80u
#define DM32_DOWN_RISE_STEPS	40u
#define DM32_DOWN_RISE_US	100u	// 4 ms
#define DM32_DOWN_CRAWL_STEPS	60u
#define DM32_DOWN_CRAWL_US	100u	// 6 ms
#define DM32_DOWN_TAIL_STEPS	20u
#define DM32_DOWN_TAIL_US	100u	// 2 ms
// A DMR burst ends inside the 1.5 ms the burst's power mask (ETSI TS 102 361-1 clause 10.2.3.1.1) leaves, too short
// for the loop to follow a ramp. The drive goes to 0 with the PA still selected, and the loop takes the carrier down
// on its own, fast at 1 W and under and slower at the top levels (hardware-dm32.md 11.4); then the PA select goes off.
// A ramp of the drive in that time left the carrier 1-3 dB down, and the PA select's cut then fell 60 dB in 20 us. The
// fall starts DM32_DMR_OFF_AFTER_US after the last symbol's point (8.5)
#define DM32_DMR_OFF_AFTER_US	300u
#define DM32_DMR_FALL_US	800u

// The ramp's start: pct of the knee
static inline uint16_t dm32_ramp_start(uint16_t drive, uint16_t floor, uint8_t pct)
{
	uint16_t knee = floor < drive ? floor : drive;
	return (uint16_t)((uint32_t)knee * pct / 100u);
}

// DAC B at step i of crawl + rise steps up from the start (step 0, pct of the knee) to the drive (the last)
static inline uint16_t dm32_ramp_level(uint16_t drive, uint16_t floor, uint8_t pct, uint16_t i, uint16_t crawl,
				       uint16_t rise)
{
	uint16_t knee = floor < drive ? floor : drive;
	uint16_t start = dm32_ramp_start(drive, floor, pct);
	if (i <= crawl) {
		return (uint16_t)(start + apc_ramp_level((uint16_t)(knee - start), i, crawl));
	}
	return (uint16_t)(knee + apc_ramp_level((uint16_t)(drive - knee), (uint16_t)(i - crawl), rise));
}

// DAC B at step i of the key-down's tail, from the crawl's end (step 0, end) to 0 (the last)
static inline uint16_t dm32_tail_level(uint16_t end, uint16_t i)
{
	return (uint16_t)(end - apc_ramp_level(end, i, DM32_DOWN_TAIL_STEPS));
}

#endif
