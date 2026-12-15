// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// DM-32UV power tuning (pa_tune_dm32.c) on the Baofeng calibration reader (baofeng_cal.c) with a synthetic image and a
// RAM flash: the description (rows, points, range from 1 to the high row or the radio's cap),
// the factory values, tables refused for range, order or a lowest level under its
// floor with nothing stored, a stored table laid over the factory rows and the levels made from it, the record read back
// at start-up, the store failing, back to factory, a stored table that no longer passes ignored (a changed calibration,
// a table stored under older rules), no calibration and no flash, and never a write or erase outside the tuning sector. Built with no cap of its own, with -DTEST_CAP, and with the switch off (dm32PaTuneTestOff).
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "pa_tune_dm32.h"
#include "power_levels.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

#if !CONFIG_PA_TUNE
#define TEST_NAME	"dm32PaTuneTestOff"
#elif TEST_CAP
#define TEST_NAME	"dm32PaTuneTestCap"
#define VHF_MAX		180	// DM32_PA_TUNE_MAX_VHF from the build
#define UHF_MAX		170
#else
#if DM32_PA_BENCH
#define TEST_NAME	"dm32PaTuneTestBench"
#else
#define TEST_NAME	"dm32PaTuneTest"
#endif
#define VHF_MAX		193	// the VHF high row's top: 189 + 4
#define UHF_MAX		176	// the UHF high row's top at point 0
#endif

// The record's CRC-32 (storage.c's, which needs the whole storage layer)
uint32_t storage_crc32(uint32_t crc, const void *buf, uint32_t len);
uint32_t storage_crc32(uint32_t crc, const void *buf, uint32_t len)
{
	const uint8_t *p = buf;
	crc = ~crc;
	while (len-- > 0) {
		crc ^= *p++;
		for (int k = 0; k < 8; k++) {
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
		}
	}
	return ~crc;
}

enum { VHF = BF_CAL_VHF, UHF = BF_CAL_UHF, LOW = 0, MID, HIGH, MINUS_L, L, M, H, H_PLUS };
#define LEGACY_N (BF_CAL_PA_ROWS * BF_CAL_PA_POINTS)
#define N	((H_PLUS + 1u) * BF_CAL_PA_POINTS)
#define NONE	PA_TUNE_NONE

// A RAM data flash around the power tuning sector: erase to 0xFF, a write clears bits as NOR does
static uint8_t mem[DM32_PA_SECTOR_SIZE];
static bool write_fails, write_torn;
static int writes;
static int outside;	// writes and erases anywhere but the tuning sector: the factory calibration is never written

static bool in_sector(uint32_t addr, uint32_t len)
{
	return addr >= DM32_PA_SECTOR && addr + len <= DM32_PA_SECTOR + DM32_PA_SECTOR_SIZE;
}
static bool f_read(uint32_t addr, void *buf, uint32_t len)
{
	if (!in_sector(addr, len)) {
		return false;
	}
	memcpy(buf, &mem[addr - DM32_PA_SECTOR], len);
	return true;
}
static bool f_write(uint32_t addr, const void *buf, uint32_t len)
{
	writes++;
	outside += !in_sector(addr, len);
	if (write_fails || !in_sector(addr, len)) {
		return false;
	}
	for (uint32_t i = write_torn ? 1u : 0u; i < len; i++) {
		mem[addr - DM32_PA_SECTOR + i] &= ((const uint8_t *)buf)[i];
	}
	return true;
}
static bool f_erase(uint32_t addr)
{
	if (addr != DM32_PA_SECTOR) {
		outside++;
		return false;
	}
	memset(mem, 0xFF, sizeof mem);
	return true;
}
static hal_flash_t flash = {
	.size = 0x1000000u, .erase_size = DM32_PA_SECTOR_SIZE, .read = f_read, .write = f_write, .erase = f_erase,
};

#if CONFIG_PA_TUNE

#include "storage/record_sector.h"

static const hal_pa_tune_t *pt = &dm32_pa_tune;

// A calibration image: UHF low 92 + i, mid 123 + i, high uhf_high - i; VHF low vhf_low + i, mid vhf_mid - i, high 189 + i
// (176 and 116: about the measured radio's rows, as dm32PowerTest)
static void calibrate(uint8_t uhf_high, uint8_t vhf_low, uint8_t vhf_mid)
{
	uint8_t img[BF_CAL_LEN];
	memset(img, 0, sizeof img);
	for (int i = 0; i < 5; i++) {
		img[0x40 + i] = (uint8_t)(92 + i);
		img[0x45 + i] = (uint8_t)(123 + i);
		img[0x4A + i] = (uint8_t)(uhf_high - i);
		img[0xD0 + i] = (uint8_t)(vhf_low + i);
		img[0xD5 + i] = (uint8_t)(vhf_mid - i);
		img[0xDA + i] = (uint8_t)(189 + i);
	}
	bf_cal_set_image(img, true);
}

// A band's table with every value NONE but the ones given
static void table(uint16_t *t)
{
	for (unsigned i = 0; i < N; i++) {
		t[i] = NONE;
	}
}

static bool sector_blank(void)
{
	for (unsigned i = 0; i < sizeof mem; i++) {
		if (mem[i] != 0xFFu) {
			return false;
		}
	}
	return true;
}

static void start(void)
{
	memset(mem, 0xFF, sizeof mem);
	write_fails = false;
	writes = 0;
	calibrate(176, 86, 116);
	dm32_pa_tune_load(&flash);
}

static void test_describe(void)
{
	start();
	CHECK(pt->rows == 8 && pt->band_count == 2 && pt->levels == DM32_POWER_LEVELS);
	CHECK(strcmp(pt->row_names[LOW], "Low") == 0 && strcmp(pt->row_names[HIGH], "High") == 0);
	CHECK(strcmp(pt->row_names[MINUS_L], "-L") == 0 && strcmp(pt->row_names[H_PLUS], "H+") == 0);
	CHECK(pt->unordered_rows == 0xF8u);
	CHECK(strcmp(pt->bands[VHF].name, "VHF") == 0 && strcmp(pt->bands[UHF].name, "UHF") == 0);
	CHECK(pt->bands[VHF].points == 5 && pt->bands[VHF].point_hz[0] == 136000000u &&
	      pt->bands[VHF].point_hz[1] == 145500000u && pt->bands[VHF].point_hz[4] == 174000000u);
	CHECK(pt->bands[UHF].point_hz[0] == 400000000u && pt->bands[UHF].point_hz[4] == 470000000u);
	CHECK(pt->bands[VHF].min == 1 && pt->bands[UHF].min == 1);
	CHECK(pt->bands[VHF].first_min == 0 && pt->bands[UHF].first_min == 0);	// no first-row rule
	CHECK(pt->bands[VHF].max == VHF_MAX && pt->bands[UHF].max == UHF_MAX);
	CHECK(pt->row_used == NULL);	// all factory rows on both bands
	CHECK(pt->factory(UHF, LOW, 0) == 92 && pt->factory(UHF, HIGH, 4) == 172 && pt->factory(VHF, MID, 4) == 112);
	CHECK(pt->factory(2, 0, 0) == NONE && pt->factory(VHF, pt->rows, 0) == NONE && pt->factory(VHF, 0, 5) == NONE);
	CHECK(pt->factory(VHF, MINUS_L, 0) == pt->factory(VHF, L, 0));
	CHECK(pt->factory(UHF, H_PLUS, 0) == pt->factory(UHF, H, 0));
	CHECK(pt->own(VHF, LOW, 0) == NONE && !pt->ignored(VHF) && !pt->ignored(UHF));
	// Every preset follows its factory row at each calibration point on both bands.
	static const uint8_t factory_row[] = { LOW, LOW, MID, HIGH, HIGH };
	for (uint8_t b = 0; b < 2u; b++) {
		for (uint8_t l = 0; l < DM32_POWER_LEVELS; l++) {
			for (uint8_t i = 0; i < BF_CAL_PA_POINTS; i++) {
				uint16_t expected = pt->factory(b, factory_row[l], i);
				CHECK(pt->factory(b, MINUS_L + l, i) == expected);
				CHECK(pt->level_drive(b, i, l) == expected * 16u);
			}
		}
	}
	CHECK(pt->level_drive(VHF, 0, 5) == NONE && pt->level_drive(VHF, 5, 0) == NONE);
}

static void test_refused(void)
{
	uint16_t t[N];
	start();
	table(t);
	t[LOW * 5 + 0] = 0;	// zero is reserved for factory in stored records
	CHECK(pt->set(VHF, t) == PA_TUNE_RANGE);
	table(t);
	t[HIGH * 5 + 0] = VHF_MAX + 1;
	CHECK(pt->set(VHF, t) == PA_TUNE_RANGE);
	table(t);
	t[LOW * 5 + 0] = 123;	// equal to the factory Mid byte
	CHECK(pt->set(UHF, t) == PA_TUNE_ORDER);
	table(t);
	t[MID * 5 + 2] = 80;	// VHF mid under the factory low (88)
	CHECK(pt->set(VHF, t) == PA_TUNE_ORDER);
	table(t);
	t[LOW * 5 + 3] = 113;	// low at the factory mid (116 - 3)
	CHECK(pt->set(VHF, t) == PA_TUNE_ORDER);
	CHECK(pt->set(2, t) == PA_TUNE_RANGE);
	CHECK(writes == 0 && sector_blank() && pt->own(VHF, LOW, 3) == NONE);
}

static void test_uhf_low_mid(void)
{
	uint16_t t[N];
	uint8_t factory;
	start();
	uint16_t defaults[DM32_POWER_LEVELS];
	for (uint8_t l = 0; l < DM32_POWER_LEVELS; l++) {
		defaults[l] = pt->level_drive(UHF, 0, l);
	}
	uint32_t between = 408750000u;
	uint16_t between_l = dm32_pa_tune_drive(between, 1);
	table(t);
	t[LOW * 5 + 0] = 93;
	CHECK(pt->set(UHF, t) == PA_TUNE_OK);
	CHECK(pt->level_drive(UHF, 0, 0) > defaults[0] && pt->level_drive(UHF, 0, 1) == defaults[1] + 16u);
	CHECK(pt->level_drive(UHF, 0, 2) == defaults[2] && pt->level_drive(UHF, 0, 4) == defaults[4]);
	CHECK(dm32_pa_tune_drive(between, 1) == between_l + 8u);
	CHECK(bf_cal_power_factory(UHF, LOW, 0, &factory) && factory == 92u);
	t[MID * 5 + 0] = 124;
	CHECK(pt->set(UHF, t) == PA_TUNE_OK);
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(UHF, LOW, 0) == 93u && pt->own(UHF, MID, 0) == 124u);
	CHECK(pt->level_drive(UHF, 0, 1) == defaults[1] + 16u && pt->level_drive(UHF, 0, 2) == defaults[2] + 16u);
	CHECK(pt->level_drive(UHF, 0, 3) == defaults[3] && pt->level_drive(UHF, 0, 4) == defaults[4]);
	CHECK(bf_cal_power_factory(UHF, MID, 0, &factory) && factory == 123u);
	CHECK(pt->clear());
	dm32_pa_tune_load(&flash);
	for (uint8_t l = 0; l < DM32_POWER_LEVELS; l++) {
		CHECK(pt->level_drive(UHF, 0, l) == defaults[l]);
	}
	CHECK(dm32_pa_tune_drive(between, 1) == between_l);
}

static void test_low_factory_value(void)
{
	uint16_t t[N];
	start();
	calibrate(176, 49, 100);
	dm32_pa_tune_load(&flash);
	CHECK(pt->factory(VHF, LOW, 0) == 49);
	CHECK(pt->bands[VHF].min <= 50);
	table(t);
	t[LOW * 5 + 0] = 50;
	CHECK(pt->set(VHF, t) == PA_TUNE_OK);
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(VHF, LOW, 0) == 50 && !pt->ignored(VHF));
	CHECK(pt->factory(VHF, LOW, 0) == 49 && pt->factory(VHF, L, 0) == 49);
	CHECK(pt->level_drive(VHF, 0, 1) == 50u * 16u);
	table(t);
	t[L * 5 + 0] = 50;
	CHECK(pt->set(VHF, t) == PA_TUNE_OK);
	CHECK(pt->level_drive(VHF, 0, 0) == 50u * 16u);
}

static void test_presets(void)
{
	uint16_t t[N];
	static const uint16_t point0[][DM32_POWER_LEVELS] = { { 63, 70, 91, 117, 130 }, { 67, 75, 100, 135, 155 } };
	start();
	for (uint8_t b = 0; b < 2u; b++) {
		CHECK(pt->level_drive(b, 0, 0) == pt->level_drive(b, 0, 1));
		CHECK(pt->level_drive(b, 0, 4) == pt->level_drive(b, 0, 3));
		uint16_t next = pt->level_drive(b, 1, 0);
		uint32_t hz = pt->bands[b].point_hz[0];
		uint16_t ramp = dm32_ramp_drive_at(hz);
		table(t);
		for (uint8_t l = 0; l < DM32_POWER_LEVELS; l++) {
			t[(MINUS_L + l) * BF_CAL_PA_POINTS] = point0[b][l];
		}
		CHECK(pt->set(b, t) == PA_TUNE_OK);
		dm32_pa_tune_load(&flash);
		for (uint8_t l = 0; l < DM32_POWER_LEVELS; l++) {
			CHECK(pt->own(b, MINUS_L + l, 0) == point0[b][l]);
			CHECK(pt->level_drive(b, 0, l) == point0[b][l] * 16u);
		}
		int32_t first = point0[b][0] * 16u;
		uint32_t mid = (hz + pt->bands[b].point_hz[1]) / 2u;
		CHECK(dm32_pa_tune_drive(mid, 0) == first + (next - first) / 2);
		CHECK(dm32_ramp_drive_at(hz) == ramp);
		t[MINUS_L * BF_CAL_PA_POINTS] = 10;
		CHECK(pt->set(b, t) == PA_TUNE_RANGE);
		t[MINUS_L * BF_CAL_PA_POINTS] = point0[b][0];
		t[H_PLUS * BF_CAL_PA_POINTS] = point0[b][3] - 1u;
		CHECK(pt->set(b, t) == PA_TUNE_ORDER);
	}
	CHECK(pt->clear());
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(VHF, MINUS_L, 0) == NONE && pt->own(UHF, H_PLUS, 0) == NONE);
	CHECK(pt->level_drive(VHF, 0, 0) == pt->level_drive(VHF, 0, 1));
	CHECK(pt->level_drive(UHF, 0, 4) == pt->level_drive(UHF, 0, 3));
}

static void test_store(void)
{
	uint16_t t[N];
	bf_cal_power_points_t p;
	start();
	uint16_t uhf_l1 = pt->level_drive(UHF, 0, 1), vhf_l1 = pt->level_drive(VHF, 0, 1);
	uint16_t uhf_mid = pt->level_drive(UHF, 0, 2);
	// Each UHF calibration row affects just its corresponding presets.
	table(t);
	t[HIGH * 5 + 0] = 170;
	CHECK(pt->set(UHF, t) == PA_TUNE_OK);
	CHECK(pt->own(UHF, HIGH, 0) == 170 && pt->own(UHF, HIGH, 1) == NONE && pt->own(UHF, LOW, 0) == NONE);
	CHECK(bf_cal_power_held(400000000u, &p) && p.high == 170u * 16u && p.low == 92u * 16u);
	CHECK(pt->level_drive(UHF, 0, 0) == uhf_l1 && pt->level_drive(UHF, 0, 1) == uhf_l1);
	CHECK(pt->level_drive(UHF, 0, 2) == uhf_mid);
	CHECK(pt->level_drive(UHF, 0, 3) == 170u * 16u && pt->level_drive(UHF, 0, 4) == 170u * 16u);
	// VHF Low higher at 136 MHz: -L and L take the override.
	table(t);
	t[LOW * 5 + 0] = 90;
	CHECK(pt->set(VHF, t) == PA_TUNE_OK);
	CHECK(bf_cal_power_held(136000000u, &p) && p.low == 90u * 16u && p.mid == 116u * 16u);
	CHECK(pt->level_drive(VHF, 0, 0) == vhf_l1 + 4u * 16u);
	CHECK(pt->level_drive(VHF, 0, 1) == vhf_l1 + 4u * 16u);
	CHECK(pt->level_drive(VHF, 0, 2) == 116u * 16u);
	CHECK(pt->own(UHF, HIGH, 0) == 170);	// the other band kept
	// Read back at start-up
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(VHF, LOW, 0) == 90 && pt->own(UHF, HIGH, 0) == 170 && !pt->ignored(VHF) && !pt->ignored(UHF));
	CHECK(bf_cal_power_held(400000000u, &p) && p.high == 170u * 16u);
	// The store failing: nothing changes
	write_fails = true;
	table(t);
	t[HIGH * 5 + 0] = 169;
	CHECK(pt->set(UHF, t) == PA_TUNE_STORE && pt->own(UHF, HIGH, 0) == 170);
	CHECK(!pt->clear() && pt->own(VHF, LOW, 0) == 90);
	write_fails = false;
	// Back to factory, also after a restart
	CHECK(pt->clear());
	CHECK(pt->own(VHF, LOW, 0) == NONE && pt->own(UHF, HIGH, 0) == NONE);
	CHECK(bf_cal_power_held(400000000u, &p) && p.high == 176u * 16u);
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(UHF, HIGH, 0) == NONE && pt->level_drive(UHF, 0, 1) == uhf_l1);
}

static void test_outer_presets(void)
{
	uint16_t t[N];
	start();
	table(t);
	t[MINUS_L * 5 + 0] = 70;
	CHECK(pt->set(VHF, t) == PA_TUNE_OK);
	CHECK(pt->level_drive(VHF, 0, 0) == 70u * 16u);
	CHECK(pt->level_drive(VHF, 0, 1) == 86u * 16u);
	CHECK(pt->level_drive(VHF, 0, 2) == 116u * 16u);
	// A cap on edits does not lower the factory High drive.
	CHECK(pt->level_drive(VHF, 0, 3) == 189u * 16u && pt->level_drive(VHF, 0, 4) == 189u * 16u);
	table(t);
	t[H * 5 + 0] = 150;
	t[H_PLUS * 5 + 0] = 160;
	CHECK(pt->set(VHF, t) == PA_TUNE_OK);
	CHECK(pt->level_drive(VHF, 0, 3) == 150u * 16u && pt->level_drive(VHF, 0, 4) == 160u * 16u);
}

// Records the radio can't trust: a write cut short (its tail still erased) or a payload bit gone bad. record_sector skips
// a record whose CRC fails, so the record before it counts, the next save goes after the bad one, and with none left
// the factory rows apply
#define LEGACY_REC (8u + DM32_PA_TUNE_BYTES)
#define REC	(3u * LEGACY_REC)
static void uhf_high(uint16_t v)
{
	uint16_t t[N];
	table(t);
	t[HIGH * 5 + 0] = v;
	CHECK(pt->set(UHF, t) == PA_TUNE_OK);
}
static void test_torn(void)
{
	bf_cal_power_points_t p;
	start();
	uhf_high(168);	// slot 0
	uhf_high(169);	// slot 1
	CHECK(mem[REC - 1u] != 0xFFu && mem[2u * REC] == 0xFFu);	// two records, the third slot blank
	// slot 1 cut short: its CRC and the last payload bytes never written
	memset(&mem[2u * REC - 8u], 0xFF, 8u);
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(UHF, HIGH, 0) == 168 && !pt->ignored(UHF));
	CHECK(bf_cal_power_held(400000000u, &p) && p.high == 168u * 16u);
	// the next save goes after the torn record, and counts
	uhf_high(170);
	CHECK(mem[2u * REC] == 'D' && mem[2u * REC - 1u] == 0xFFu);
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(UHF, HIGH, 0) == 170);
	// a bit gone in the newest payload (NOR loses a 1): the CRC fails, the one before counts
	mem[2u * REC + 4u + BF_CAL_UHF * LEGACY_N + HIGH * 5u] &= 0x7Fu;
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(UHF, HIGH, 0) == 168);
	// every record bad: the factory rows, nothing shown as stored or ignored
	mem[0] = 0x00u;	// slot 0's magic; slot 1 is the torn one, slot 2 the bad bit
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(UHF, HIGH, 0) == NONE && !pt->ignored(UHF) && !pt->ignored(VHF));
	CHECK(bf_cal_power_held(400000000u, &p) && p.high == 176u * 16u);
}

// Raw row edits must keep the PA ramp reference above the floor. Direct edits leave the ramp reference alone.
static void test_floor(void)
{
	uint16_t t[N];
	start();
	// UHF: 500 mW is about 0.37 of the high row, so 168 (994) passes and 167 (988) doesn't
	uhf_high(168);
	CHECK(dm32_ramp_drive_at(400000000u) == 994u);
	table(t);
	t[HIGH * 5 + 0] = 167;
	CHECK(pt->set(UHF, t) == PA_TUNE_RANGE && pt->own(UHF, HIGH, 0) == 168);
	// VHF at 136 MHz: the factory rows give 956, under 994, so 956 is the floor there: the low row can't go lower,
	// and a mid row more than a step higher takes 500 mW under it too (2.5 W rises, 500 mW is extended down from 1 W)
	CHECK(dm32_ramp_drive_at(136000000u) == 956u);
	table(t);
	t[LOW * 5 + 0] = 85;
	CHECK(pt->set(VHF, t) == PA_TUNE_RANGE);
	table(t);
	t[MID * 5 + 0] = 118;
	CHECK(pt->set(VHF, t) == PA_TUNE_RANGE);
	t[MID * 5 + 0] = 117;
	CHECK(pt->set(VHF, t) == PA_TUNE_OK && dm32_ramp_drive_at(136000000u) == 956u);
	CHECK(pt->own(VHF, LOW, 0) == NONE && pt->own(UHF, HIGH, 0) == 168);
}

// A table stored under older rules (a newer firmware's, whose lowest level was a fixed drive and allowed UHF high 120)
// put in the sector directly: at start-up its UHF band is ignored and the factory rows apply; VHF in it still counts
static void test_floor_ignored(void)
{
	static const record_sector_t sector = {
		.addr = DM32_PA_SECTOR, .size = DM32_PA_SECTOR_SIZE, .magic = { 'D', '3', '2', 'P' },
		.record_size = LEGACY_REC,
	};
	uint8_t rec[DM32_PA_TUNE_BYTES] = { 0 };
	bf_cal_power_points_t p;
	start();
	rec[BF_CAL_UHF * LEGACY_N + HIGH * 5u] = 120;
	rec[BF_CAL_VHF * LEGACY_N + LOW * 5u] = 90;
	CHECK(record_sector_save(&flash, &sector, rec));
	dm32_pa_tune_load(&flash);
	CHECK(pt->ignored(UHF) && !pt->ignored(VHF));
	CHECK(bf_cal_power_held(400000000u, &p) && p.high == 176u * 16u);
	CHECK(bf_cal_power_held(136000000u, &p) && p.low == 90u * 16u);
	CHECK(pt->own(UHF, HIGH, 0) == 120 && pt->level_drive(UHF, 0, 0) > 994u);	// shown, so it can be corrected
}

static void test_legacy_migration(void)
{
	static const record_sector_t sector = {
		.addr = DM32_PA_SECTOR, .size = DM32_PA_SECTOR_SIZE, .magic = { 'D', '3', '2', 'P' },
		.record_size = LEGACY_REC,
	};
	uint8_t legacy[DM32_PA_TUNE_BYTES] = { 0 };
	uint16_t t[N];
	start();
	legacy[BF_CAL_UHF * LEGACY_N + HIGH * 5u] = 169;
	CHECK(record_sector_save(&flash, &sector, legacy));
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(UHF, HIGH, 0) == 169 && pt->own(UHF, H_PLUS, 0) == NONE);
	write_torn = true;
	CHECK(!pt->clear());	// a bad new record cannot confirm an all-zero clear
	write_torn = false;
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(UHF, HIGH, 0) == 169);
	table(t);
	t[L * 5 + 0] = 70;
	t[H * 5 + 0] = 125;
	CHECK(pt->set(VHF, t) == PA_TUNE_OK);
	CHECK(mem[0] == 'D' && mem[2u * REC] == 'D');
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(VHF, L, 0) == 70 && pt->own(UHF, HIGH, 0) == 169);
	CHECK(pt->level_drive(VHF, 0, 0) == 70 * 16u && pt->level_drive(VHF, 0, 4) == 125 * 16u);
	CHECK(pt->clear());
	dm32_pa_tune_load(&flash);
	CHECK(pt->own(VHF, L, 0) == NONE && pt->own(UHF, HIGH, 0) == NONE);
}

// A stored table that no longer passes: the factory mid row now as low as the stored low (a new calibration)
static void test_ignored(void)
{
	uint16_t t[N];
	bf_cal_power_points_t p;
	start();
	table(t);
	t[LOW * 5 + 0] = 100;
	CHECK(pt->set(VHF, t) == PA_TUNE_OK);
	calibrate(176, 86, 100);
	dm32_pa_tune_load(&flash);
	CHECK(pt->ignored(VHF) && !pt->ignored(UHF));
	CHECK(bf_cal_power_held(136000000u, &p) && p.low == 86u * 16u);
	CHECK(pt->own(VHF, LOW, 0) == 100);	// still shown, so it can be corrected
	CHECK(pt->clear() && !pt->ignored(VHF));
}

static void test_guided_profiles(void)
{
	start();
	const pa_tune_guided_t *g = pt->guided;
	CHECK(g->count == 3 && g->points[0].hz == 146000000u && g->points[1].hz == 446000000u &&
	      g->points[2].hz == 436000000u);

	uint16_t v[DM32_POWER_LEVELS];
	bool tested, saved;
	uint32_t hz = 0u;
	uint16_t cap = g->get(1, &hz, v, &tested, &saved);
	CHECK(hz == 446000000u && cap >= 150u && !tested && !saved);
	const uint32_t custom = 446012500u;
	const uint16_t upper[] = { 8, 16, 98, 150, 150 };
	const uint16_t lower[] = { 9, 18, 80, 140, 150 };
	const uint16_t bad_order[] = { 11, 10, 98, 150, 150 };
	const uint16_t bad_cap[] = { 8, 16, 98, 150, 255 };
	CHECK(g->set(1, custom, bad_order) == PA_TUNE_ORDER);
	CHECK(g->set(1, custom, bad_cap) == PA_TUNE_RANGE);
	CHECK(g->set(2, custom, upper) == PA_TUNE_RANGE);
	CHECK(g->set(1, custom + 1u, upper) == PA_TUNE_RANGE);
	CHECK(writes == 0);
	CHECK(g->set(1, custom, upper) == PA_TUNE_OK);
	CHECK(g->set(2, 436000000u, lower) == PA_TUNE_OK);
	CHECK(dm32_pa_tune_drive(custom, 0) == upper[0] * 16u);
	CHECK(dm32_pa_tune_drive(custom, 4) == upper[4] * 16u);
	CHECK(dm32_pa_tune_drive(436000000u, 1) == lower[1] * 16u);
	CHECK(dm32_pa_tune_drive(445000000u, 1) < 20u * 16u);
	CHECK(dm32_pa_tune_drive(452500000u, 1) == pt->factory(UHF, LOW, 3) * 16u);
	CHECK(dm32_pa_tune_drive(146000000u, 1) == dm32_level_drive_at(146000000u, 1));
	write_fails = true;
	CHECK(g->set(1, 449000000u, lower) == PA_TUNE_STORE);
	CHECK(dm32_pa_tune_drive(custom, 1) == upper[1] * 16u);
	write_fails = false;

	dm32_pa_tune_load(&flash);
	hz = 0u;
	CHECK(g->get(1, &hz, v, &tested, &saved) > 0u && hz == custom && saved && !tested);
	CHECK(memcmp(v, upper, sizeof upper) == 0);
	CHECK(dm32_pa_tune_drive(436000000u, 1) == lower[1] * 16u);
	CHECK(pt->own(UHF, LOW, 0) == NONE);

	const uint16_t clear_slot[DM32_POWER_LEVELS] = { 0 };
	CHECK(g->set(2, 0, clear_slot) == PA_TUNE_OK);
	CHECK(dm32_pa_tune_drive(436000000u, 1) == dm32_level_drive_at(436000000u, 1));
	CHECK(dm32_pa_tune_drive(custom, 1) == upper[1] * 16u);
	CHECK(pt->clear());
	dm32_pa_tune_load(&flash);
	hz = 0u;
	CHECK(g->get(1, &hz, v, &tested, &saved) == cap && hz == 446000000u && !saved);
	CHECK(dm32_pa_tune_drive(custom, 1) == dm32_level_drive_at(custom, 1));
}

static void test_guided_trial(void)
{
	start();
	const pa_tune_guided_t *g = pt->guided;
	uint32_t hz = 146000000u;
	uint16_t v[DM32_POWER_LEVELS];
	bool tested, saved;
	CHECK(!g->test(1, hz, 16, false, 100u));
#if DM32_PA_BENCH
	CHECK(g->bench_max == 255u);
	CHECK(!g->test(0, hz, 256, false, 100u));
	CHECK(!g->test(0, hz, 255, true, 100u));
	CHECK(g->test(0, hz, 255, false, 100u));
	CHECK(dm32_pa_tune_trial(hz, true, true, false, 110u) == 4080u);
	CHECK(dm32_pa_tune_trial(hz, true, true, false, 120u) == 0u);
	const uint16_t above_factory[DM32_POWER_LEVELS] = { 10u, 20u, 30u, 40u, 255u };
	CHECK(g->set(0, hz, above_factory) == PA_TUNE_RANGE);
#else
	CHECK(g->bench_max == 0u);
	CHECK(!g->test(0, hz, 255, false, 100u));
#endif
	CHECK(g->test(0, hz, 16, false, 100u));
	CHECK(dm32_pa_tune_trial(hz + 10u, true, true, false, 110u) == 0);
	CHECK(dm32_pa_tune_trial(hz, true, true, false, 120u) == 0);
	CHECK(g->test(0, hz, 16, false, 100u));
	CHECK(dm32_pa_tune_trial(hz, true, false, true, 110u) == 0);
	CHECK(g->test(0, hz, 16, false, 100u));
	CHECK(dm32_pa_tune_trial(hz, true, true, false, 30100u) == 0);
	CHECK(g->get(0, &hz, v, &tested, &saved) > 0u && !tested && !saved);
	CHECK(g->test(0, hz, 16, false, UINT32_MAX - 5u));
	CHECK(dm32_pa_tune_trial(hz, false, true, false, 5u) == 0u);
	CHECK(g->get(0, &hz, v, &tested, &saved) > 0u && !tested);
	CHECK(dm32_pa_tune_trial(hz, true, true, false, 10u) == 256u);
	CHECK(g->get(0, &hz, v, &tested, &saved) > 0u && tested && !saved);
	CHECK(dm32_pa_tune_trial(hz, true, true, false, 11u) == 0);
	CHECK(g->test(0, hz, 8, true, 200u));
	CHECK(dm32_pa_tune_trial(hz, true, false, true, 210u) == 128u);
	CHECK(g->get(0, &hz, v, &tested, &saved) > 0u && tested);
	CHECK(g->test(0, hz, 0, false, 220u));
	CHECK(g->get(0, &hz, v, &tested, &saved) > 0u && !tested);
	CHECK(writes == 0);
}

static void test_no_calibration(void)
{
	uint16_t t[N];
	uint8_t none[BF_CAL_LEN] = { 0 };
	start();
	bf_cal_set_image(none, false);
	dm32_pa_tune_load(&flash);
	CHECK(pt->bands[VHF].max == 0 && pt->bands[UHF].max == 0);
	CHECK(pt->factory(VHF, LOW, 0) == NONE);
	CHECK(!pt->guided->test(0, 146000000u, 255, false, 100u));
	table(t);
	t[HIGH * 5 + 0] = 170;
	CHECK(pt->set(UHF, t) == PA_TUNE_RANGE && writes == 0);
	CHECK(pt->level_drive(UHF, 0, 0) == dm32_level_drive_at(400000000u, 1));
}

static void test_no_flash(void)
{
	uint16_t t[N];
	hal_flash_t odd = flash;
	odd.erase_size = 0x10000u;	// not the 4 KB sector the record needs
	calibrate(176, 86, 116);
	memset(mem, 0xFF, sizeof mem);
	dm32_pa_tune_load(NULL);
	table(t);
	t[HIGH * 5 + 0] = 170;
	CHECK(pt->set(UHF, t) == PA_TUNE_STORE && pt->own(UHF, HIGH, 0) == NONE);
	dm32_pa_tune_load(&odd);
	CHECK(pt->set(UHF, t) == PA_TUNE_STORE && sector_blank());
}

#endif

int main(void)
{
#if CONFIG_PA_TUNE
	test_describe();
	test_refused();
	test_store();
	test_uhf_low_mid();
	test_low_factory_value();
	test_presets();
	test_outer_presets();
	test_torn();
	test_floor();
	test_floor_ignored();
	test_legacy_migration();
	test_ignored();
	test_guided_profiles();
	test_guided_trial();
	test_no_calibration();
	test_no_flash();
#else
	dm32_pa_tune_load(&flash);	// the stub: nothing read
	(void)writes;
	(void)write_fails;
#endif
	CHECK(outside == 0);	// nothing but the tuning sector was ever written or erased
	if (failures) {
		printf("%s: %d failures\n", TEST_NAME, failures);
		return 1;
	}
	printf("%s: all passed\n", TEST_NAME);
	return 0;
}
