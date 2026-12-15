// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// DB25-D power tuning (pa_tune_db25d.c) on the calibration page reader (calibration_db25d.c) with a synthetic TUNE page
// and a fake store: the description (rows, the page's points, range from the high row or the radio's cap, no fixed
// levels), the factory values, a table refused for range or order with nothing stored, a stored table laid over the
// page's PA tables, the store failing, back to factory, a stored table that no longer passes ignored at start-up, and
// no page. Built with no cap of its own, with -DTEST_CAP, and with the switch off (db25dPaTuneTestOff).
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "db25d.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

#if !CONFIG_PA_TUNE
#define TEST_NAME	"db25dPaTuneTestOff"
#elif TEST_CAP
#define TEST_NAME	"db25dPaTuneTestCap"
#define VHF_MAX		2400	// DB25D_PA_TUNE_MAX_VHF from the build
#define UHF_MAX		1900
#else
#define TEST_NAME	"db25dPaTuneTest"
#define VHF_MAX		3200	// the high row's top: 2500 + 100 x 7
#define UHF_MAX		2200	// 1500 + 100 x 7
#endif

const board_t board = { .power_count = 5 };

static uint8_t page[DB25D_CAL_LEN];

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

// The page's PA tables: high 1500 + 100 x point, low 900 + 20 x point; VHF 1000 above
static void build(void)
{
	memset(page, 0xFF, sizeof page);
	memcpy(page, "TUNE", 4);
	put16(page + 4, 1);
	put16(page + 6, 0);
	for (uint32_t h = 0; h <= 0x400u; h += 0x400u) {
		uint16_t band = h ? 1000 : 0;
		for (int p = 0; p < 8; p++) {
			put16(page + h + 0x045 + 1 + 2 * p, (uint16_t)(1500 + band + 100 * p));
			put16(page + h + 0x056 + 1 + 2 * p, (uint16_t)(900 + band + 20 * p));
		}
	}
}

// The store (flash_db25d.c)
static uint8_t store[DB25D_PA_TUNE_BYTES];
static bool store_fails;
static int stores;
bool db25d_flash_pa_load(uint8_t own[DB25D_PA_TUNE_BYTES])
{
	memcpy(own, store, sizeof store);
	for (unsigned i = 0; i < sizeof store; i++) {
		if (store[i] != 0u) {
			return true;
		}
	}
	return false;
}
bool db25d_flash_pa_store(const uint8_t own[DB25D_PA_TUNE_BYTES])
{
	stores++;
	if (store_fails) {
		return false;
	}
	memcpy(store, own, sizeof store);
	return true;
}

// The level's drive as radio_db25d.c would give it: here level 4 the high row, the others the low row
uint16_t db25d_level_drive(uint32_t hz, uint8_t level)
{
	return db25d_cal_pa(hz, level >= 4u);
}

// A stored value: band b, row r, point p
static uint16_t stored(uint8_t b, uint8_t r, uint8_t p)
{
	const uint8_t *s = &store[2u * (b * 16u + r * 8u + p)];
	return (uint16_t)(s[0] | s[1] << 8);
}

static void start(void)
{
	CHECK(db25d_cal_load(page, NULL));
	db25d_pa_tune_load();
}

#if CONFIG_PA_TUNE

static uint16_t tab[DB25D_PA_ROWS * DB25D_CAL_POINTS];

static void none(void)
{
	for (unsigned i = 0; i < sizeof tab / sizeof tab[0]; i++) {
		tab[i] = PA_TUNE_NONE;
	}
}

static void test_describe(void)
{
	const hal_pa_tune_t *pt = &db25d_pa_tune;
	CHECK(pt->rows == 2 && strcmp(pt->row_names[0], "Low") == 0 && strcmp(pt->row_names[1], "High") == 0);
	CHECK(pt->band_count == 2 && pt->levels == board.power_count && strcmp(pt->unit, "DAC count") == 0);
	CHECK(pt->level_fixed == NULL);
	CHECK(strcmp(pt->bands[0].name, "VHF") == 0 && pt->bands[0].points == 8);
	CHECK(pt->bands[0].point_hz[0] == 136125000u && pt->bands[0].point_hz[7] == 173125000u);
	CHECK(strcmp(pt->bands[1].name, "UHF") == 0 && pt->bands[1].points == 8);
	CHECK(pt->bands[1].point_hz[0] == 403175000u && pt->bands[1].point_hz[7] == 478825000u);
	CHECK(pt->bands[0].min == 1 && pt->bands[0].max == VHF_MAX);
	CHECK(pt->bands[1].min == 1 && pt->bands[1].max == UHF_MAX);
	CHECK(pt->factory(0, 0, 0) == 1900 && pt->factory(0, 1, 7) == 3200);
	CHECK(pt->factory(1, 0, 3) == 960 && pt->factory(1, 1, 2) == 1700);
	CHECK(pt->factory(1, 2, 0) == PA_TUNE_NONE && pt->factory(0, 0, 8) == PA_TUNE_NONE && pt->factory(2, 0, 0) == PA_TUNE_NONE);
	CHECK(pt->own(0, 0, 0) == PA_TUNE_NONE && !pt->ignored(0) && !pt->ignored(1));
	CHECK(pt->level_drive(1, 0, 0) == 900 && pt->level_drive(1, 3, 4) == 1800 && pt->level_drive(1, 0, 5) == PA_TUNE_NONE);
}

static void test_refused(void)
{
	const hal_pa_tune_t *pt = &db25d_pa_tune;
	int before = stores;
	none();
	tab[0] = 0;				// under the lowest value
	CHECK(pt->set(1, tab) == PA_TUNE_RANGE);
	tab[0] = PA_TUNE_NONE;
	tab[8 + 1] = UHF_MAX + 1;		// high row past the cap
	CHECK(pt->set(1, tab) == PA_TUNE_RANGE);
	tab[8 + 1] = PA_TUNE_NONE;
	tab[2] = 1700;				// low equal to the page's high (1700) at point 2
	CHECK(pt->set(1, tab) == PA_TUNE_ORDER);
	tab[2] = PA_TUNE_NONE;
	tab[8 + 4] = 900;			// high under the page's low (980) at point 4
	CHECK(pt->set(1, tab) == PA_TUNE_ORDER);
	CHECK(pt->set(2, tab) == PA_TUNE_RANGE);
	CHECK(stores == before && pt->own(1, 1, 4) == PA_TUNE_NONE);
}

static void test_set_and_clear(void)
{
	const hal_pa_tune_t *pt = &db25d_pa_tune;
	none();
	tab[0] = 1000;				// UHF low at 403.175 MHz: 900 -> 1000
	tab[8 + 7] = UHF_MAX;			// UHF high at 478.825 MHz up to the cap
	CHECK(pt->set(1, tab) == PA_TUNE_OK);
	CHECK(stored(1, 0, 0) == 1000 && stored(1, 1, 7) == UHF_MAX && stored(0, 0, 0) == 0);
	CHECK(pt->own(1, 0, 0) == 1000 && pt->own(1, 0, 1) == PA_TUNE_NONE && pt->factory(1, 0, 0) == 900);
	CHECK(db25d_cal_pa(403175000u, false) == 1000 && db25d_cal_pa(403175000u, true) == 1500);
	CHECK(db25d_cal_pa(478825000u, true) == UHF_MAX);
	CHECK(db25d_cal_pa(408675000u, false) == (1000 + 920) / 2);	// halfway to the page's point 1
	CHECK(pt->level_drive(1, 0, 0) == 1000);
	// VHF untouched; a VHF set keeps the UHF values
	CHECK(db25d_cal_pa(146125000u, false) == 1940);
	none();
	tab[8 + 0] = 2000;
	CHECK(pt->set(0, tab) == PA_TUNE_OK && pt->own(0, 1, 0) == 2000 && pt->own(1, 0, 0) == 1000);
	CHECK(db25d_cal_pa(136125000u, true) == 2000);
	// The store failing: nothing changes
	store_fails = true;
	none();
	CHECK(pt->set(0, tab) == PA_TUNE_STORE && pt->own(0, 1, 0) == 2000);
	CHECK(!pt->clear() && pt->own(1, 0, 0) == 1000);
	store_fails = false;
	// A restart reads the same tuning
	start();
	CHECK(pt->own(0, 1, 0) == 2000 && !pt->ignored(0) && db25d_cal_pa(403175000u, false) == 1000);
	// Back to factory
	CHECK(pt->clear() && pt->own(1, 0, 0) == PA_TUNE_NONE && pt->own(0, 1, 0) == PA_TUNE_NONE);
	for (unsigned i = 0; i < sizeof store; i++) {
		CHECK(store[i] == 0u);
	}
	CHECK(db25d_cal_pa(403175000u, false) == 900 && db25d_cal_pa(136125000u, true) == 2500);
}

static void test_ignored(void)
{
	const hal_pa_tune_t *pt = &db25d_pa_tune;
	// A stored UHF high that rose over the old page: the new page's low is above it at 403.175 MHz
	memset(store, 0, sizeof store);
	put16(&store[2u * (16u + 8u + 0u)], 1200);	// UHF high 1500 -> 1200, over the low's 900
	put16(&store[2u * 0u], 1950);			// VHF low 1900 -> 1950: still fits
	put16(page + 0x056 + 1, 1300);			// the page's UHF low is now 1300 at point 0
	start();
	CHECK(pt->ignored(1) && !pt->ignored(0));
	CHECK(db25d_cal_pa(403175000u, true) == 1500);	// the page's high applies
	CHECK(db25d_cal_pa(136125000u, false) == 1950);
	CHECK(pt->own(1, 1, 0) == 1200);		// still shown as stored
	build();
	memset(store, 0, sizeof store);
	start();
}

static void test_no_page(void)
{
	const hal_pa_tune_t *pt = &db25d_pa_tune;
	memset(page, 0xFF, sizeof page);
	CHECK(!db25d_cal_load(page, NULL));
	db25d_pa_tune_load();
	CHECK(pt->bands[0].max == 0 && pt->factory(0, 0, 0) == PA_TUNE_NONE && pt->level_drive(0, 0, 0) == PA_TUNE_NONE);
	none();
	CHECK(pt->set(0, tab) == PA_TUNE_RANGE);
	build();
	start();
}

#endif

int main(void)
{
	build();
	start();
#if CONFIG_PA_TUNE
	test_describe();
	test_refused();
	test_set_and_clear();
	test_ignored();
	test_no_page();
#else
	// Without the switch: the stored tuning stays in its sector, the page's rows alone
	put16(&store[2u * 16u], 1000);
	start();
	CHECK(db25d_cal_pa(403175000u, false) == 900);
	(void)stored;
	(void)store_fails;
	(void)stores;
#endif
	printf("%s: %s (%d failures)\n", TEST_NAME, failures ? "FAILED" : "passed", failures);
	return failures ? 1 : 0;
}
