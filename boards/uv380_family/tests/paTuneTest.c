// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// UV380 family power tuning (pa_tune_uvf.c) on the calibration reader (calibration_uvf.c) with a synthetic working
// copy and a fake store: the description (rows, points, range from the high row or the radio's cap, the levels, none
// of them fixed), the factory values, a table refused for range or order with nothing stored, a stored table
// laid over the calibration's power rows, the store failing, back to factory, and a stored table that no longer passes
// ignored at start-up. Built for a five-level radio (no cap of its own) and with -DTEST_CAP for an eight-level one
// with its own cap, and with the switch off (uvfPaTuneTestOff).
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "uvf.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

#if !CONFIG_PA_TUNE
#define TEST_NAME	"uvfPaTuneTestOff"
#elif TEST_CAP
#define TEST_NAME	"uvfPaTuneTestCap"
#else
#define TEST_NAME	"uvfPaTuneTest"
#endif

#if TEST_CAP
const uvf_variant_t uvf_variant = { .cal_k = { { 610, 1000, 850, 1300 }, { 650, 1000, 860, 1700 } },
				    .pa_tune_max = { 125, 170 } };
const board_t board = { .power_count = 8 };
#define VHF_MAX		125
#define UHF_MAX		170
#else
static const uvf_power_band_t power5[2] = { { { 723, 791 } }, { { 838, 809 } } };
const uvf_variant_t uvf_variant = { .cal_k = { { 610, 1000, 850, 1300 }, { 650, 1000, 860, 1700 } }, .power5 = power5 };
const board_t board = { .power_count = 5 };
#define VHF_MAX		128	// the high row's top: 120 + 2 x 4
#define UHF_MAX		176	// 160 + 2 x 8
#endif

// The working copy (calibration_uvf.c reads it whole) and the security registers it never needs here
static uint8_t working[512];

static bool fake_init(void) { return true; }
static bool fake_read(uint32_t addr, void *buf, uint32_t len)
{
	if (addr != 0x010000u || len != sizeof working) {
		return false;
	}
	memcpy(buf, working, len);
	return true;
}
static bool fake_write(uint32_t addr, const void *buf, uint32_t len) { return false; }
static bool fake_erase(uint32_t addr) { return false; }
hal_flash_t stm32_spi_flash = { .init = fake_init, .size = 16u << 20, .erase_size = 4096,
				.read = fake_read, .write = fake_write, .erase = fake_erase };
bool stm32_spi_flash_read_security(uint8_t reg, uint32_t offset, void *buf, uint32_t len) { return false; }

// The store (flash_uvf.c)
static uint8_t store[UVF_PA_TUNE_BYTES];
static bool store_fails;
static int stores;
bool uvf_flash_pa_load(uint8_t own[UVF_PA_TUNE_BYTES])
{
	memcpy(own, store, sizeof store);
	for (unsigned i = 0; i < sizeof store; i++) {
		if (store[i] != 0u) {
			return true;
		}
	}
	return false;
}
bool uvf_flash_pa_store(const uint8_t own[UVF_PA_TUNE_BYTES])
{
	stores++;
	if (store_fails) {
		return false;
	}
	memcpy(store, own, sizeof store);
	return true;
}

// The level's drive as radio_uvf.c would read it: here simply its power row, so the test sees the rows in force
uint16_t uvf_level_dac(uint32_t hz, uint8_t level)
{
	uvf_cal_point_t p;
	return uvf_cal_at(hz, &p) && p.valid ? p.power_dac[level % UVF_PA_ROWS] : 0xFFFFu;
}

static void fill(uint16_t off, uint8_t n, uint8_t first, uint8_t step)
{
	for (uint8_t i = 0; i < n; i++) {
		working[off + i] = (uint8_t)(first + step * i);
	}
}

// A working copy with its marker: VHF very low 30, low 60, mid 90, high 120 (+2 a point), UHF 40, 64, 100, 160
static void build_working(void)
{
	static const uint8_t marker[8] = { 0x00, 0x25, 0x00, 0x40, 0x00, 0x45, 0x01, 0x40 };
	memset(working, 0xFF, sizeof working);
	fill(0x1A9, 5, 30, 1);
	fill(0x029, 5, 60, 1);
	fill(0x199, 5, 90, 1);
	fill(0x019, 5, 120, 2);
	fill(0x1A0, 9, 40, 1);
	fill(0x020, 9, 64, 1);
	fill(0x190, 9, 100, 1);
	fill(0x010, 9, 160, 2);
	static const uint16_t gains[] = { 0x130, 0x139, 0x140, 0x149, 0x170, 0x179, 0x180, 0x189 };
	for (unsigned g = 0; g < sizeof gains / sizeof gains[0]; g++) {
		fill(gains[g], g & 1u ? 5 : 9, 0x40, 0);	// UHF rows 9 points, VHF 5
	}
	working[0x009] = 128;
	working[0x00C] = 128;
	memcpy(&working[0x1B0], marker, sizeof marker);
}

static void start(void)
{
	CHECK(uvf_cal_load());
	uvf_pa_tune_load();
}

#if CONFIG_PA_TUNE

static uint16_t tab[UVF_PA_ROWS * UVF_PA_POINTS_MAX];

static void none(uint8_t points)
{
	for (unsigned i = 0; i < UVF_PA_ROWS * points; i++) {
		tab[i] = PA_TUNE_NONE;
	}
}

static void test_describe(void)
{
	const hal_pa_tune_t *pt = &uvf_pa_tune;
	CHECK(pt->rows == 4 && strcmp(pt->row_names[0], "Very low") == 0 && strcmp(pt->row_names[3], "High") == 0);
	CHECK(pt->band_count == 2 && pt->levels == board.power_count && strcmp(pt->unit, "drive step") == 0);
	CHECK(strcmp(pt->bands[0].name, "VHF") == 0 && pt->bands[0].points == 5);
	CHECK(pt->bands[0].point_hz[0] == 135000000u && pt->bands[0].point_hz[4] == 175000000u);
	CHECK(strcmp(pt->bands[1].name, "UHF") == 0 && pt->bands[1].points == 9);
	CHECK(pt->bands[1].point_hz[0] == 400000000u && pt->bands[1].point_hz[8] == 480000000u);
	CHECK(pt->bands[0].min == 11 && pt->bands[0].max == VHF_MAX);
	CHECK(pt->bands[1].min == 11 && pt->bands[1].max == UHF_MAX);
	CHECK(pt->level_fixed == NULL);	// every level from the calibrated rows (power_uvf.h)
	// The factory values: the table's power rows, lowest first
	CHECK(pt->factory(0, 0, 0) == 30 && pt->factory(0, 1, 4) == 64 && pt->factory(0, 3, 4) == 128);
	CHECK(pt->factory(1, 2, 3) == 103 && pt->factory(1, 3, 8) == 176);
	CHECK(pt->factory(1, 4, 0) == PA_TUNE_NONE && pt->factory(0, 0, 5) == PA_TUNE_NONE && pt->factory(2, 0, 0) == PA_TUNE_NONE);
	CHECK(pt->own(0, 0, 0) == PA_TUNE_NONE && !pt->ignored(0) && !pt->ignored(1));
	// The level drives: the rows x 16 at the point
	CHECK(pt->level_drive(1, 0, 1) == 64u * 16u && pt->level_drive(0, 2, 3) == 124u * 16u);
}

static void test_refused(void)
{
	const hal_pa_tune_t *pt = &uvf_pa_tune;
	int before = stores;
	none(5);
	tab[0] = 10;				// under the lowest value
	CHECK(pt->set(0, tab) == PA_TUNE_RANGE);
	tab[0] = PA_TUNE_NONE;
	tab[3 * 5 + 1] = VHF_MAX + 1;		// high row past the cap
	CHECK(pt->set(0, tab) == PA_TUNE_RANGE);
	tab[3 * 5 + 1] = PA_TUNE_NONE;
	tab[1 * 5 + 2] = 92;			// low over the factory mid (92) at point 2: doesn't rise
	CHECK(pt->set(0, tab) == PA_TUNE_ORDER);
	tab[1 * 5 + 2] = PA_TUNE_NONE;
	tab[0 * 5 + 4] = 64;			// very low equal to the factory low (64)
	CHECK(pt->set(0, tab) == PA_TUNE_ORDER);
	CHECK(pt->set(2, tab) == PA_TUNE_RANGE);
	CHECK(stores == before && pt->own(0, 0, 4) == PA_TUNE_NONE);
}

static void test_set_and_clear(void)
{
	const hal_pa_tune_t *pt = &uvf_pa_tune;
	uvf_cal_point_t p;
	none(9);
	tab[1 * 9 + 0] = 70;			// UHF low at 400 MHz: 64 -> 70
	tab[3 * 9 + 8] = UHF_MAX;		// UHF high at 480 MHz up to the cap
	tab[0 * 9 + 4] = 20;			// very low at 440 MHz: 44 -> 20
	CHECK(pt->set(1, tab) == PA_TUNE_OK);
	CHECK(store[4 * 5 + 1 * 9 + 0] == 70 && store[4 * 5 + 3 * 9 + 8] == UHF_MAX && store[4 * 5 + 4] == 20);
	CHECK(pt->own(1, 1, 0) == 70 && pt->own(1, 1, 1) == PA_TUNE_NONE && pt->factory(1, 1, 0) == 64);
	CHECK(uvf_cal_at(400000000u, &p) && p.power_dac[1] == 70u * 16u && p.power_dac[2] == 100u * 16u);
	CHECK(uvf_cal_at(440000000u, &p) && p.power_dac[0] == 20u * 16u);
	CHECK(uvf_cal_at(405000000u, &p) && p.power_dac[1] == (70u * 16u + 65u * 16u) / 2u);	// between own and factory
	CHECK(pt->level_drive(1, 0, 1) == 70u * 16u);
	// VHF untouched; a VHF set keeps the UHF values
	CHECK(uvf_cal_at(145000000u, &p) && p.power_dac[1] == 61u * 16u);
	none(5);
	tab[2 * 5 + 0] = 95;
	CHECK(pt->set(0, tab) == PA_TUNE_OK && pt->own(0, 2, 0) == 95 && pt->own(1, 1, 0) == 70);
	// The store failing: nothing changes
	store_fails = true;
	none(5);
	CHECK(pt->set(0, tab) == PA_TUNE_STORE && pt->own(0, 2, 0) == 95);
	CHECK(!pt->clear() && pt->own(1, 1, 0) == 70);
	store_fails = false;
	// A restart reads the same tuning
	start();
	CHECK(pt->own(0, 2, 0) == 95 && !pt->ignored(0) && uvf_cal_at(400000000u, &p) && p.power_dac[1] == 70u * 16u);
	// Back to factory
	CHECK(pt->clear() && pt->own(1, 1, 0) == PA_TUNE_NONE && pt->own(0, 2, 0) == PA_TUNE_NONE);
	for (unsigned i = 0; i < sizeof store; i++) {
		CHECK(store[i] == 0u);
	}
	CHECK(uvf_cal_at(400000000u, &p) && p.power_dac[1] == 64u * 16u);
}

static void test_ignored(void)
{
	const hal_pa_tune_t *pt = &uvf_pa_tune;
	uvf_cal_point_t p;
	// A stored UHF table that rose over the old calibration: the new one has a higher low row at 400 MHz
	memset(store, 0, sizeof store);
	store[4 * 5 + 2 * 9 + 0] = 90;		// UHF mid 100 -> 90 at 400 MHz, over the low row's 64
	store[1 * 5 + 0] = 65;			// VHF low 60 -> 65 at 135 MHz: still fits
	working[0x020] = 95;			// the calibration's UHF low is now 95 at 400 MHz
	start();
	CHECK(pt->ignored(1) && !pt->ignored(0));
	CHECK(uvf_cal_at(400000000u, &p) && p.power_dac[2] == 100u * 16u);	// the table's mid applies
	CHECK(uvf_cal_at(135000000u, &p) && p.power_dac[1] == 65u * 16u);
	CHECK(pt->own(1, 2, 0) == 90);		// still shown as stored
	working[0x020] = 64;
	memset(store, 0, sizeof store);
	start();
}

static void test_uncalibrated(void)
{
	const hal_pa_tune_t *pt = &uvf_pa_tune;
	memset(working, 0xFF, sizeof working);
	CHECK(!uvf_cal_load());
	uvf_pa_tune_load();
	CHECK(pt->bands[0].max == 0 && pt->factory(0, 0, 0) == PA_TUNE_NONE && pt->level_drive(0, 0, 0) == PA_TUNE_NONE);
	none(5);
	CHECK(pt->set(0, tab) == PA_TUNE_RANGE);
	build_working();
	start();
}

#endif

int main(void)
{
	build_working();
	start();
#if CONFIG_PA_TUNE
	test_describe();
	test_refused();
	test_set_and_clear();
	test_ignored();
	test_uncalibrated();
#else
	// Without the switch: the stored tuning stays in its sector, the calibration's rows alone
	store[4 * 5 + 1 * 9] = 70;
	start();
	uvf_cal_point_t p;
	CHECK(uvf_cal_at(400000000u, &p) && p.power_dac[1] == 64u * 16u);
#endif
	printf("%s: %s (%d failures)\n", TEST_NAME, failures ? "FAILED" : "passed", failures);
	return failures ? 1 : 0;
}
