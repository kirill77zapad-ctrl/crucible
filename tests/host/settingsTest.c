// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// core/storage (the sector journal) and core/settings (the record ring) on a simulated NOR flash, with power cuts
// at every point of a save and of a sector rewrite: after the next boot the old or the new content is there, whole,
// never a mix; wear goes round the ring; old and new record sizes load.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include "storage/storage.h"
#include "settings/settings.h"
#include "hal_audio.h"
#include "hal_radio.h"
#include "audio/rx_agc.h"
#include "dsp/tx_level.h"
#include "sim/sim_flash.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

void storage_lock(void) {}
void storage_unlock(void) {}
void storage_quick_lock(void) {}
void storage_quick_unlock(void) {}

#define FLASH_SIZE	0x40000u

static const hal_flash_map_t map = {
	.settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
	.openfw_eeprom = 0, .openfw_flash = 0x20000u, .openfw_end = FLASH_SIZE,
	.calibration_addr = 0x10000u, .calibration_size = 0x200u,
};

#ifdef POWER_BYTES
// A board whose levels changed and that set power_bytes for its old ones (board.h): stored levels are remapped, not reset.
// It also has the Experimental squelch On by default (board_t.sql_tone_hold_default)
static const uint8_t power_bytes[] = { 1, 5, 6, 8, 10 };
const board_t board = { .name = "test", .flash = &sim_flash, .power_count = 5, .power_bytes = power_bytes,
			.sql_tone_hold_default = true, .p25_rx_smoothing_default = true };
#define FM_DEFAULT	(SETTINGS_FM_SET | SETTINGS_FM_TONE_HOLD)
#else
const board_t board = { .name = "test", .flash = &sim_flash, .power_count = 5 };
#define FM_DEFAULT	SETTINGS_FM_SET
#endif

static void boot(void)
{
	sim_flash_power_on();
	CHECK(storage_init());
	settings_init();
}

// --- the journal ---

static void fill(uint8_t *b, uint8_t seed)
{
	for (unsigned i = 0; i < STORAGE_SECTOR; i++) {
		b[i] = (uint8_t)(seed + i * 7u + (i >> 8));
	}
}

static void test_journal_basic(void)
{
	uint8_t a[STORAGE_SECTOR];
	storage_stats_t st;

	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	fill(a, 1);
	CHECK(storage_sector_write(0x3000u, a));
	CHECK(memcmp(&sim_flash_data[0x3000], a, STORAGE_SECTOR) == 0);
	CHECK(storage_sector_write(0x3000u, a));	// same content: skipped
	storage_get_stats(&st);
	CHECK(st.sector_writes == 1 && st.sector_skips == 1);
	CHECK(!storage_sector_write(0x3001u, a));	// unaligned
	CHECK(!storage_sector_write(map.journal_addr, a));	// the journal itself
	CHECK(!storage_sector_write(FLASH_SIZE, a));
	// A range across two sectors, merged with what is there
	uint8_t s[100];
	memset(s, 0x42, sizeof(s));
	CHECK(storage_write(0x3FD0u, s, sizeof(s)));
	CHECK(sim_flash_data[0x3FCF] == a[0xFCF] && sim_flash_data[0x3FD0] == 0x42 && sim_flash_data[0x4033] == 0x42 &&
	      sim_flash_data[0x4034] == 0xFF);
	// The shared buffer: refused while taken
	uint8_t *b = storage_buffer_acquire();
	CHECK(b != NULL && storage_buffer_acquire() == NULL);
	CHECK(!storage_write(0x5000u, s, 4));
	storage_buffer_release();
	CHECK(storage_write(0x5000u, s, 4));
	CHECK(sim_flash_violations() == 0);
}

// A power cut at every unit of a rewrite: after the boot (journal replay) the target is the old or the new sector,
// and the new one whenever the journal header was complete
static void test_journal_cuts(void)
{
	uint8_t old[STORAGE_SECTOR], neu[STORAGE_SECTOR];
	const uint32_t target = 0x6000u;
	uint32_t total;

	fill(old, 3);
	fill(neu, 99);
	sim_flash_create(FLASH_SIZE, &map);
	storage_init();
	storage_sector_write(target, old);
	uint32_t u0 = sim_flash_units();
	storage_sector_write(target, neu);
	total = sim_flash_units() - u0;

	int old_seen = 0, new_seen = 0, bad = 0;
	for (uint32_t cut = 1; cut <= total + 1; cut += (cut < 40 || total - cut < 40 || cut % 97 == 0) ? 1 : 13) {
		sim_flash_create(FLASH_SIZE, &map);
		storage_init();
		storage_sector_write(target, old);
		sim_flash_cut_after(cut);
		bool ok = storage_sector_write(target, neu);
		bool was_cut = sim_flash_is_cut();
		CHECK(ok != was_cut || (ok && !was_cut));
		boot();
		if (memcmp(&sim_flash_data[target], neu, STORAGE_SECTOR) == 0) {
			new_seen++;
		} else if (memcmp(&sim_flash_data[target], old, STORAGE_SECTOR) == 0) {
			old_seen++;
		} else {
			bad++;
			printf("FAIL journal: cut after %u of %u units leaves a mixed sector\n", cut, total);
		}
		// The journal is idle again: a later rewrite works
		CHECK(storage_sector_write(target, old));
		CHECK(memcmp(&sim_flash_data[target], old, STORAGE_SECTOR) == 0);
	}
	CHECK(bad == 0 && old_seen > 0 && new_seen > 0);
	failures += bad != 0;
	printf("journal: %d cut points, old %d new %d (rewrite = %u units)\n", old_seen + new_seen + bad, old_seen,
	       new_seen, total);
}

// --- settings ---

static void test_settings_basic(void)
{
	settings_t s;
	settings_stats_t st;

	sim_flash_create(FLASH_SIZE, &map);
	boot();
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_DEFAULTS && st.seq == 0);
	settings_read(&s);
	CHECK(s.brightness == 100 && s.squelch == SETTINGS_UNSET8 && s.beeps == 1);
	CHECK(s.satellite_index == SETTINGS_UNSET8);
	CHECK((s.accent & SETTINGS_AUDIO_MASK) == 0);	// noise reduction on, AGC off (a record from before them: also 0)
	// Zone shares accepted by default, and by a record that stored the old Off (0) or Ask (1); only 2 turns them off
	CHECK(s.zs_offers == 0 && settings_zs_accept(&s));
	s.zs_offers = 1;
	CHECK(settings_zs_accept(&s));
	s.zs_offers = SETTINGS_ZS_OFF;
	CHECK(!settings_zs_accept(&s));

	settings_t *w = settings_begin();
	w->vfo_rx_hz = 146520000;
	w->squelch = 3;
	strcpy(w->radio_name, "Q0TEST");
	w->accent = SETTINGS_AUDIO_NO_NOISE_REDUCTION | SETTINGS_AUDIO_AGC | 3u;	// beside a highlight color
	settings_end(1000);
	settings_poll(1500);			// not rested yet
	settings_get_stats(&st);
	CHECK(st.dirty && st.saves == 0);
	w = settings_begin();
	w->squelch = 4;				// another change restarts the wait
	settings_end(2500);
	settings_poll(4000);
	settings_get_stats(&st);
	CHECK(st.dirty && st.saves == 0);
	settings_poll(4500);
	settings_get_stats(&st);
	CHECK(!st.dirty && st.saves == 1 && st.seq == 2);	// page 1 is record 1, page 0 record 2
	// No change, no save
	settings_begin();
	settings_end(5000);
	settings_poll(9000);
	settings_get_stats(&st);
	CHECK(st.saves == 1);

	boot();
	settings_get_stats(&st);
	settings_read(&s);
	CHECK(st.load == SETTINGS_LOADED && st.seq == 2);
	CHECK(s.vfo_rx_hz == 146520000 && s.squelch == 4 && strcmp(s.radio_name, "Q0TEST") == 0);
	CHECK(s.accent == (SETTINGS_AUDIO_NO_NOISE_REDUCTION | SETTINGS_AUDIO_AGC | 3u));

	// A change undone before the save: nothing written
	w = settings_begin();
	w->squelch = 9;
	settings_end(10000);
	w = settings_begin();
	w->squelch = 4;
	settings_end(10100);
	settings_get_stats(&st);
	CHECK(!st.dirty);
	CHECK(sim_flash_violations() == 0);
}

// Many saves: every sector of the ring is used, erases spread evenly, the newest always loads
static void test_settings_wear(void)
{
	settings_stats_t st;
	settings_t s;
	const unsigned sectors = map.settings_size / STORAGE_SECTOR;

	sim_flash_create(FLASH_SIZE, &map);
	boot();
	for (uint32_t i = 1; i <= 1000; i++) {
		settings_t *w = settings_begin();
		w->vfo_rx_hz = 430000000u + i;
		settings_end(i * 10);
		CHECK(settings_flush());
	}
	settings_get_stats(&st);
	CHECK(st.saves == 1000 && st.seq == 2000 && st.failures == 0);
	uint32_t lo = 0xFFFFFFFFu, hi = 0;
	for (unsigned k = 0; k < sectors; k++) {
		uint32_t e = sim_flash_erases(map.settings_addr + k * STORAGE_SECTOR);
		lo = e < lo ? e : lo;
		hi = e > hi ? e : hi;
	}
	CHECK(hi - lo <= 1 && lo >= 14);	// 2000 records (two pages a save) / 16 per sector = 125 over 8 sectors
	printf("settings wear: 1000 saves, %u..%u erases per sector over %u sectors\n", lo, hi, sectors);
	boot();
	settings_read(&s);
	CHECK(s.vfo_rx_hz == 430001000u);
	CHECK(sim_flash_violations() == 0);
}

// A power cut at every unit of a save, at a sector boundary and inside a sector: the next boot loads the old or the
// new record, never defaults, and the next save works
static void cut_run(unsigned saves_before)
{
	settings_t s;
	uint32_t total;

	sim_flash_create(FLASH_SIZE, &map);
	boot();
	for (unsigned i = 1; i <= saves_before; i++) {
		settings_t *w = settings_begin();
		w->vfo_rx_hz = w->vfo2_rx_hz = 1000u + i;
		settings_end(i);
		settings_flush();
	}
	uint8_t *snapshot = malloc(FLASH_SIZE);
	memcpy(snapshot, sim_flash_data, FLASH_SIZE);
	uint32_t u0 = sim_flash_units();
	settings_t *w = settings_begin();
	w->vfo_rx_hz = w->vfo2_rx_hz = 777777u;
	settings_end(9999);
	settings_flush();
	total = sim_flash_units() - u0;

	int old_seen = 0, new_seen = 0;
	for (uint32_t cut = 1; cut <= total; cut++) {
		memcpy(sim_flash_data, snapshot, FLASH_SIZE);
		boot();
		w = settings_begin();
		w->vfo_rx_hz = w->vfo2_rx_hz = 777777u;
		settings_end(9999);
		sim_flash_cut_after(cut);
		settings_flush();
		boot();
		settings_read(&s);
		if (s.vfo2_rx_hz != s.vfo_rx_hz) {	// both pages of one save, never one of each
			printf("FAIL settings: cut after %u of %u units mixes pages (%u, %u)\n", cut, total, s.vfo_rx_hz,
			       s.vfo2_rx_hz);
			failures++;
		} else if (s.vfo_rx_hz == 777777u) {
			new_seen++;
		} else if (s.vfo_rx_hz == 1000u + saves_before) {
			old_seen++;
		} else {
			printf("FAIL settings: cut after %u of %u units (after %u saves) loads %u\n", cut, total,
			       saves_before, s.vfo_rx_hz);
			failures++;
		}
		// And it keeps working afterwards
		settings_begin()->vfo_rx_hz = 555u;
		settings_end(20000);
		CHECK(settings_flush());
		boot();
		settings_read(&s);
		CHECK(s.vfo_rx_hz == 555u);
	}
	CHECK(old_seen > 0 && new_seen > 0);
	printf("settings cuts after %u saves: %u cut points, old %d new %d\n", saves_before, total, old_seen, new_seen);
	free(snapshot);
}

static void test_settings_cuts(void)
{
	// (slot 0 of the ring holds the ownership mark, so save n goes to slots 2n - 1 and 2n)
	cut_run(1);		// inside a sector
	cut_run(7);		// page 1 in the last slot of a sector, page 0 after the erase of the next
	cut_run(8);		// both pages in the next sector
	cut_run(8 * 8 - 1);	// round the ring: the erase of the first sector again
}

// Records from an older firmware (fewer fields) and a newer one (more), and an incompatible layout
static void test_settings_versions(void)
{
	settings_stats_t st;
	settings_t s;

	for (int variant = 0; variant < 3; variant++) {
		sim_flash_create(FLASH_SIZE, &map);
		uint8_t r[256];
		memset(r, 0xFF, sizeof(r));
		uint16_t n = variant == 0 ? 8 : variant == 1 ? 200 : 8;
		uint16_t layout = variant == 2 ? SETTINGS_LAYOUT + 1 : SETTINGS_LAYOUT;
		memcpy(r, "OSET", 4);
		r[4] = 5; r[5] = r[6] = r[7] = 0;
		r[8] = (uint8_t)layout; r[9] = 0;
		r[10] = (uint8_t)n; r[11] = 0;
		memset(&r[12], 0, n);
		r[12] = 1;		// vfo = 1
		r[13] = 7;		// squelch 7
		uint32_t crc = storage_crc32(0, r, 12u + n);
		memcpy(&r[12 + n], &crc, 4);	// host is little endian like the radio
		memset(&r[252], 0, 4);
		memcpy(&sim_flash_data[map.settings_addr + 3 * STORAGE_SECTOR], r, sizeof(r));
		boot();
		settings_get_stats(&st);
		settings_read(&s);
		if (variant < 2) {
			CHECK(st.load == SETTINGS_UPGRADED && st.seq == 5 && s.vfo == 1 && s.squelch == 7);
			if (variant == 0) {
				CHECK(s.brightness == 100 && s.beeps == 1);	// fields it didn't know: defaults
			}
			// The next save follows it in the same sector
			settings_begin()->squelch = 2;
			settings_end(1);
			CHECK(settings_flush());
			settings_get_stats(&st);
			CHECK(st.seq == 7 && st.sector == 3 && st.slot == 2);	// page 1 at slot 1, page 0 at 2
		} else {
			CHECK(st.load == SETTINGS_DEFAULTS && s.squelch == SETTINGS_UNSET8);
		}
	}
	// Garbage in a slot (a torn write) is skipped, counted, never reused
	sim_flash_create(FLASH_SIZE, &map);
	boot();
	settings_begin()->squelch = 1;
	settings_end(1);
	settings_flush();
	// (slot 0: the ownership mark storage_init wrote on the blank ring, slots 1 and 2: the record's pages)
	sim_flash_data[map.settings_addr + 3 * 256 + 7] = 0x12;	// junk in slot 3
	boot();
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_LOADED && st.skipped == 1 && st.slot == 2);
	settings_begin()->squelch = 2;
	settings_end(2);
	CHECK(settings_flush());
	settings_get_stats(&st);
	CHECK(st.slot == 5);
	// No flash map: RAM only
	sim_flash.map = NULL;
	CHECK(!storage_init());
	CHECK(settings_init() == SETTINGS_RAM);
	settings_begin()->squelch = 3;
	settings_end(3);
	CHECK(!settings_flush());
	settings_read(&s);
	CHECK(s.squelch == 3);
}

// --- the foreign region guard ---

static void junk(uint32_t addr, uint32_t len, uint8_t seed)
{
	for (uint32_t i = 0; i < len; i++) {
		sim_flash_data[addr + i] = (uint8_t)(seed + i * 13u + (i >> 7));
	}
}

// A boot that may find the region foreign (boot() checks it isn't)
static bool boot_any(void)
{
	sim_flash_power_on();
	bool ok = storage_init();
	settings_init();
	return ok;
}

// A detour's hold while the settings area is claimed: the release goes back to the state before the hold, and the
// claimed area then gets that state saved (not the "nothing stored" filler the claim puts in saved)
static void test_hold_claim(void)
{
	settings_stats_t st;
	settings_t s;

	sim_flash_create(FLASH_SIZE, &map);
	junk(map.settings_addr + 2 * STORAGE_SECTOR, 3000, 7);
	CHECK(!boot_any() && storage_region() == STORAGE_REGION_FOREIGN);
	settings_begin()->squelch = 5;
	settings_end(100);
	CHECK(settings_hold());
	settings_begin()->squelch = 9;		// the detour's change
	settings_end(200);
	CHECK(storage_claim_request());
	settings_poll(6000);			// claimed during the hold: nothing saved yet
	settings_get_stats(&st);
	CHECK(st.saves == 0);
	settings_release(true);
	settings_read(&s);
	CHECK(s.squelch == 5 && s.vfo_ts == 1);	// home, not 0xFF
	settings_get_stats(&st);
	CHECK(st.dirty);
	settings_poll(20000);
	CHECK(boot_any());
	settings_read(&s);
	CHECK(s.squelch == 5);
	CHECK(sim_flash_violations() == 0);
}

static void test_foreign(void)
{
	uint8_t a[STORAGE_SECTOR];
	settings_stats_t st;
	storage_stats_t ss;
	settings_t s;
	const uint32_t ring = map.settings_addr, jr = map.journal_addr;

	// Another firmware's data in the ring and in J0: foreign, nothing erased or programmed there, defaults in RAM
	sim_flash_create(FLASH_SIZE, &map);
	junk(ring + 2 * STORAGE_SECTOR, 3000, 7);
	junk(jr, 100, 9);
	uint8_t *snap = malloc(FLASH_SIZE);
	memcpy(snap, sim_flash_data, FLASH_SIZE);
	uint32_t u0 = sim_flash_units();
	CHECK(!boot_any());
	CHECK(storage_region() == STORAGE_REGION_FOREIGN && !storage_ready());
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_FOREIGN);
	settings_begin()->squelch = 5;
	settings_end(100);
	settings_poll(5000);
	CHECK(!settings_flush());
	settings_read(&s);
	CHECK(s.squelch == 5);			// the radio runs on, from RAM
	fill(a, 5);
	CHECK(!storage_sector_write(0x3000u, a));	// no journal use: codeplug edits and CPS commits fail
	CHECK(!storage_write(0x3000u, a, 16));
	storage_get_stats(&ss);
	CHECK(ss.foreign_refusals == 2 && ss.foreign_slots > 0 && !ss.claim_pending);
	CHECK(sim_flash_units() == u0 && memcmp(snap, sim_flash_data, FLASH_SIZE) == 0);
	// The same at the next boot (nothing was "repaired")
	CHECK(!boot_any() && storage_region() == STORAGE_REGION_FOREIGN);
	CHECK(memcmp(snap, sim_flash_data, FLASH_SIZE) == 0);
	settings_begin()->squelch = 5;		// (the boot started from the defaults again)
	settings_end(200);

	// The debug link's read window: the ring, the journal, the calibration copy; nothing else
	CHECK(storage_debug_read_allowed(ring, map.settings_size));
	CHECK(storage_debug_read_allowed(jr, 2 * STORAGE_SECTOR));
	CHECK(storage_debug_read_allowed(map.calibration_addr, map.calibration_size));
	CHECK(!storage_debug_read_allowed(ring - 1, 2));
	CHECK(!storage_debug_read_allowed(jr + 2 * STORAGE_SECTOR - 1, 2));
	CHECK(!storage_debug_read_allowed(map.calibration_addr + 0x1F0, 0x20));
	CHECK(!storage_debug_read_allowed(0x3000u, 16) && !storage_debug_read_allowed(ring, 0));
	CHECK(!storage_debug_read_allowed(0xFFFFFFF0u, 0x20));

	// Claim: the housekeeping erases the ring and the journal, then saves what the radio runs with
	CHECK(storage_claim_request() && storage_claim_pending());
	settings_poll(6000);
	CHECK(storage_region() == STORAGE_REGION_OURS && storage_ready() && !storage_claim_pending());
	settings_get_stats(&st);
	CHECK(!st.dirty && st.saves == 1);
	CHECK(sim_flash_data[jr] == 0xFF && sim_flash_data[jr + STORAGE_SECTOR + 5] == 0xFF);
	CHECK(sim_flash_data[ring + 2 * STORAGE_SECTOR + 5] == 0xFF);
	CHECK(memcmp(snap + 0x20000, sim_flash_data + 0x20000, FLASH_SIZE - 0x20000) == 0);	// nothing else touched
	CHECK(storage_sector_write(0x3000u, a));
	CHECK(boot_any());
	settings_get_stats(&st);
	settings_read(&s);
	CHECK(st.load == SETTINGS_LOADED && s.squelch == 5);
	CHECK(!storage_claim_request());	// ours: nothing to claim
	CHECK(sim_flash_violations() == 0);

	// Junk beside a valid record of ours (a torn erase in our own ring): ours, the junk is skipped
	sim_flash_create(FLASH_SIZE, &map);
	boot();
	settings_begin()->squelch = 6;
	settings_end(1);
	CHECK(settings_flush());
	junk(ring + 3 * STORAGE_SECTOR, 2000, 3);
	CHECK(boot_any() && storage_region() == STORAGE_REGION_OURS);
	settings_read(&s);
	CHECK(s.squelch == 6);

	// A sector copy in J1 with J0 never written, nothing else: foreign
	sim_flash_create(FLASH_SIZE, &map);
	junk(jr + STORAGE_SECTOR, STORAGE_SECTOR, 1);
	CHECK(!boot_any() && storage_region() == STORAGE_REGION_FOREIGN);
	// Our J0 header (any J1) beside junk in the ring: ours
	sim_flash_create(FLASH_SIZE, &map);
	boot();
	CHECK(storage_sector_write(0x3000u, a));
	memset(sim_flash_data + ring, 0xFF, map.settings_size);	// no settings record (no mark either)
	junk(ring + 5 * STORAGE_SECTOR, 500, 2);
	CHECK(boot_any() && storage_region() == STORAGE_REGION_OURS);

	// A blank region gets the ownership mark; a cut in the middle of a later journal rewrite (J0 erased, J1 full)
	// then never looks foreign
	sim_flash_create(FLASH_SIZE, &map);
	boot();
	CHECK(storage_sector_write(0x3000u, a));
	fill(a, 77);
	u0 = sim_flash_units();
	sim_flash_cut_after(STORAGE_SECTOR + 2u);	// J1 erased and programmed, J0 erased, header not yet
	CHECK(!storage_sector_write(0x3000u, a));
	CHECK(sim_flash_data[jr] == 0xFF && sim_flash_data[jr + STORAGE_SECTOR] != 0xFF);
	CHECK(boot_any() && storage_region() == STORAGE_REGION_OURS);
	// A cut inside the very first mark (a torn magic): still ours
	for (uint32_t cut = 1; cut <= 6; cut++) {
		sim_flash_create(FLASH_SIZE, &map);
		sim_flash_cut_after(cut);
		storage_init();
		CHECK(boot_any() && storage_region() == STORAGE_REGION_OURS);
	}
	free(snap);
}

// The native area on factory reset (storage_native_erase): blank stays blank, our data (the magic) is erased with
// the header sector last, anything else is left alone; a cut in the middle can be finished by running it again.
// And the deferred job the UI hands to the housekeeping task
static const hal_flash_map_t map_native = {
	.settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
	.openfw_eeprom = 0, .openfw_flash = 0x20000u, .openfw_end = 0x30000u,
	.calibration_addr = 0x10000u, .calibration_size = 0x200u,
	.native_addr = 0x30000u, .native_size = 0x8000u,
};

static int job_runs;
static void job(void *ctx) { job_runs += *(int *)ctx; }

static void test_native_and_jobs(void)
{
	const uint32_t na = map_native.native_addr, ns = map_native.native_size;
	static const uint8_t magic[4] = { 0x4F, 0x44, 0x52, 0x4E };
	uint8_t junk[16];
	memset(junk, 0x5A, sizeof(junk));

	sim_flash_create(FLASH_SIZE, &map_native);
	boot();
	CHECK(storage_native_erase() == STORAGE_NATIVE_BLANK);
	// Another firmware's bytes, no magic: untouched
	sim_flash.write(na + 0x5000u, junk, sizeof(junk));
	uint32_t e0 = sim_flash_units();
	CHECK(storage_native_erase() == STORAGE_NATIVE_FOREIGN);
	CHECK(sim_flash_units() == e0 && sim_flash_data[na + 0x5000u] == 0x5A);
	// Ours: everything erased, the header sector last
	sim_flash.write(na, magic, sizeof(magic));
	sim_flash.write(na + 0x2000u, junk, sizeof(junk));
	CHECK(storage_native_erase() == STORAGE_NATIVE_ERASED);
	for (uint32_t a = na; a < na + ns; a++) {
		if (sim_flash_data[a] != 0xFF) {
			CHECK(!"native area not blank");
			break;
		}
	}
	CHECK(sim_flash_erases(na + 0x7000u) == 0 && sim_flash_erases(na + 0x5000u) == 1 && sim_flash_erases(na) == 1);
	// A cut after the first erase: the magic is still there, a second run finishes
	sim_flash.write(na, magic, sizeof(magic));
	sim_flash.write(na + 0x6000u, junk, sizeof(junk));
	sim_flash.write(na + 0x1000u, junk, sizeof(junk));
	sim_flash_cut_after(1);
	CHECK(storage_native_erase() == STORAGE_NATIVE_FAILED);
	sim_flash_power_on();
	CHECK(memcmp(&sim_flash_data[na], magic, 4) == 0 && sim_flash_data[na + 0x6000u] == 0xFF);
	CHECK(storage_native_erase() == STORAGE_NATIVE_ERASED && sim_flash_data[na + 0x1000u] == 0xFF);
	// No native area in the map (a small chip's): nothing to empty, so a factory reset doesn't stop on it
	sim_flash_create(FLASH_SIZE, &map);
	boot();
	e0 = sim_flash_units();
	CHECK(storage_native_erase() == STORAGE_NATIVE_BLANK && sim_flash_units() == e0);

	// Jobs: one at a time, run by the poll, then the next may come
	int one = 1;
	CHECK(!storage_job_busy() && storage_job_post(job, &one));
	CHECK(storage_job_busy() && !storage_job_post(job, &one));
	storage_job_poll();
	CHECK(job_runs == 1 && !storage_job_busy());
	storage_job_poll();
	CHECK(job_runs == 1);
	CHECK(!storage_job_post(NULL, NULL));
	CHECK(sim_flash_violations() == 0);
}


// --- records and the ring at their limits ---

// A record built from the format in docs/spec/settings-store.md 2, written straight into the simulated flash
static void put_record(const hal_flash_map_t *m, unsigned sector, unsigned slot, uint32_t seq, uint16_t layout,
		       uint16_t n, const void *payload, bool commit, bool crc_ok)
{
	uint8_t r[256];
	memset(r, 0xFF, sizeof(r));
	memcpy(r, "OSET", 4);
	memcpy(&r[4], &seq, 4);		// the host is little endian like the radios
	memcpy(&r[8], &layout, 2);
	memcpy(&r[10], &n, 2);
	if (n <= 236) {
		memcpy(&r[12], payload, n);
		uint32_t crc = storage_crc32(0, r, 12u + n) ^ (crc_ok ? 0 : 0x10u);
		memcpy(&r[12 + n], &crc, 4);
	}
	if (commit) {
		memset(&r[252], 0, 4);
	}
	memcpy(&sim_flash_data[m->settings_addr + sector * STORAGE_SECTOR + slot * 256u], r, sizeof(r));
}

// A set saved before the IP gateway ID was appended (page 1 ended at ds_ip_gateway): it loads with the gateway ID 0,
// so a radio updated from it drops off-net packets until the owner sets one
static void test_settings_gateway_upgrade(void)
{
	settings_t s, old;
	settings_stats_t st;
	uint16_t n1 = (uint16_t)(offsetof(settings_t, ds_ip_gateway) - SETTINGS_PAGE_BYTES);

	CHECK(n1 == 32);
	sim_flash_create(FLASH_SIZE, &map);
	settings_defaults(&old);
	old.squelch = 4;
	old.ds_stored = 1;
	old.vfo2_rx_hz = 446006250u;
	old.ds_ip_gateway = 0x123456u;	// past the old page's end: never stored, never read
	put_record(&map, 0, 0, 1, SETTINGS_LAYOUT | (1u << SETTINGS_PAGE_SHIFT), n1, (const uint8_t *)&old + SETTINGS_PAGE_BYTES,
		   true, true);
	put_record(&map, 0, 1, 2, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &old, true, true);
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_UPGRADED && st.seq == 2 && s.squelch == 4 && s.ds_stored == 1 &&
	      s.vfo2_rx_hz == 446006250u && s.ds_ip_gateway == 0);
	// The next save stores it, and it loads whole
	settings_begin()->ds_ip_gateway = 9996543u;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_LOADED && s.ds_ip_gateway == 9996543u && s.vfo2_rx_hz == 446006250u);
}

// Stored power levels count against the board's level count (power_levels): a record from before it (0), or from a
// build whose board had another count, loads with the levels back to the defaults, since the same index may name a
// higher power now; a record of this count keeps them
static void power_record_with(uint32_t seq, uint8_t levels, uint8_t vfo, uint8_t vfo2, uint8_t master, uint8_t aprs)
{
	settings_t old;
	settings_defaults(&old);
	old.squelch = 3;
	old.vfo_power = vfo;
	old.master_power = master;
	old.aprs_power = aprs;
	old.vfo2_power = vfo2;
	old.power_levels = levels;
	sim_flash_create(FLASH_SIZE, &map);
	put_record(&map, 0, 0, seq, SETTINGS_LAYOUT | (1u << SETTINGS_PAGE_SHIFT),
		   SETTINGS_PAGE_BYTES, (const uint8_t *)&old + SETTINGS_PAGE_BYTES, true,
		   true);
	put_record(&map, 0, 1, seq + 1u, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &old, true, true);
	boot();
}

static void power_record(uint32_t seq, uint8_t levels)
{
	power_record_with(seq, levels, 4, 3, 4, 5);
}

static void test_settings_power_levels(void)
{
	settings_t s;
	settings_stats_t st;

	CHECK(board.power_count == 5);
	settings_defaults(&s);
	CHECK(s.power_levels == 5);
#ifdef POWER_BYTES
	// Six levels stored on the ten-step scale as 1, 3, 5, 6, 8, 10; the table keeps 1, 5, 6, 8, 10: level 1 (byte 3)
	// goes down to 0, the others keep their power (0,1->0; 2->1; 3->2; 4->3; 5->4)
	power_record_with(1, 6, 1, 1, 1, 2);
	settings_read(&s);
	CHECK(s.vfo_power == 0 && s.vfo2_power == 0 && s.master_power == 0 && s.aprs_power == 1 && s.power_levels == 5);
	power_record_with(1, 6, 2, 3, 4, 6);
	settings_read(&s);
	CHECK(s.vfo_power == 1 && s.vfo2_power == 2 && s.master_power == 3 && s.aprs_power == 5 && s.power_levels == 5);
	power_record_with(1, 6, 5, 0, SETTINGS_UNSET8, 0);
	settings_read(&s);
	CHECK(s.vfo_power == 4 && s.vfo2_power == 0 && s.master_power == SETTINGS_UNSET8 && s.aprs_power == 0);
	// Nine levels store level + 1: 4 (byte 5) -> 1, 3 (byte 4) -> 0, APRS 5 (level 4) -> level 1
	power_record(1, 9);
	settings_read(&s);
	CHECK(s.vfo_power == 1 && s.vfo2_power == 0 && s.master_power == 1 && s.aprs_power == 2 && s.power_levels == 5);
	// A level past the old count, or a record from before the count (0), goes back to the default
	static const uint8_t other[] = { 0, 2 };
#else
	static const uint8_t other[] = { 0, 2, 9 };	// an older record, then other counts
#endif
	for (unsigned i = 0; i < sizeof(other); i++) {
		power_record(1, other[i]);
		settings_read(&s);
		settings_get_stats(&st);
		CHECK(st.load == SETTINGS_LOADED && s.squelch == 3);
		CHECK(s.vfo_power == SETTINGS_UNSET8 && s.vfo2_power == SETTINGS_UNSET8 &&
		      s.master_power == SETTINGS_UNSET8 && s.aprs_power == 0 && s.power_levels == 5);
	}
	power_record(1, 5);
	settings_read(&s);
	CHECK(s.vfo_power == 4 && s.vfo2_power == 3 && s.master_power == 4 && s.aprs_power == 5 && s.power_levels == 5);
	CHECK(settings_power_levels_loaded() == 5);
	// The count a record was saved under, for the codeplug's power migration; the board's goes into the next save, so
	// the next start reads it
	power_record(1, 2);
	CHECK(settings_power_levels_loaded() == 2);
	CHECK(settings_flush());
	boot();
	CHECK(settings_power_levels_loaded() == 5);
	// A migration that failed keeps the old count in every save until a start migrates again
	power_record(1, 2);
	settings_power_levels_keep_loaded();
	settings_begin()->squelch = 4;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(settings_power_levels_loaded() == 2 && s.squelch == 4);
	// A level chosen after the reset is saved with the count, and kept
	power_record(1, 0);
	settings_begin()->master_power = 1;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.master_power == 1 && s.vfo_power == SETTINGS_UNSET8 && s.power_levels == 5);
}

// A new record holds none of the radio core's settings (rs_stored 0): the radio core's defaults apply, the scan delay's
// RADIO_SCAN_DELAY_MS among them (radio-features.md 1). A record with rs_stored 1 keeps what it holds
static void test_settings_radio_defaults(void)
{
	settings_t s;
	settings_defaults(&s);
	CHECK(s.rs_stored == 0 && s.rs_scan_delay_ms == 0);
}

// The opt-in caller policy uses a reserved byte without changing the stored layout.
static void test_settings_caller_lookup(void)
{
	settings_t s;
	const uint8_t marked = SETTINGS_P25_RX_SMOOTHING_SET;
	const uint8_t on = SETTINGS_P25_RX_SMOOTHING;
	const uint8_t default_flags = marked | (board.p25_rx_smoothing_default ? on : 0u);
	settings_defaults(&s);
	CHECK(s.caller_flags == default_flags);
	sim_flash_create(FLASH_SIZE, &map);
	boot();
	settings_read(&s);
	CHECK(s.caller_flags == default_flags);
	settings_begin()->caller_flags = marked | SETTINGS_CALLER_P25_DMR | on;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.caller_flags == (marked | SETTINGS_CALLER_P25_DMR | on));
	settings_begin()->caller_flags = marked | SETTINGS_CALLER_P25_DMR;
	settings_end(2);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.caller_flags == (marked | SETTINGS_CALLER_P25_DMR));
}

// hal_flash_map_end: where a map's highest area ends, so a driver can refuse a map its chip is too small for
static void test_map_end(void)
{
	hal_flash_map_t m = { .settings_addr = 0x711000u, .settings_size = 0x8000u, .journal_addr = 0x719000u,
			      .openfw_eeprom = 0x700000u, .openfw_flash = 0x720000u, .openfw_end = 0xF00000u,
			      .native_addr = 0xF00000u, .native_size = 0x100000u };
	CHECK(hal_flash_map_end(&m, 4096) == 0x1000000u);	// a 16 MB chip holds it, an 8 MB one doesn't
	m.native_size = 0;
	CHECK(hal_flash_map_end(&m, 4096) == 0xF00000u);
	m.staging_addr = 0xF40000u;
	m.staging_size = 0x40000u;
	CHECK(hal_flash_map_end(&m, 4096) == 0xF80000u);
	m.staging_size = 0x3D000u;
	m.satellite_addr = 0xF7D000u;
	m.satellite_size = 0x3000u;
	CHECK(hal_flash_map_end(&m, 4096) == 0xF80000u);
	hal_flash_map_t low = { .settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
				.openfw_eeprom = 0, .openfw_flash = 0x20000u, .openfw_end = 0x10000u };
	CHECK(hal_flash_map_end(&low, 4096) == 0x1B000u);		// the journal's 2 erase units end it
	CHECK(hal_flash_map_end(&low, 0x10000u) == 0x39000u);
	low.calibration_addr = 0x40000u;
	low.calibration_size = 0x1000u;
	CHECK(hal_flash_map_end(&low, 4096) == 0x41000u);
	low.calibration_size = 0;			// an area of size 0 is none, wherever its address points
	low.staging_addr = 0x80000u;
	CHECK(hal_flash_map_end(&low, 4096) == 0x1B000u);
}

// hal_flash_map_for: a board with two chip sizes (a 16 MB map and a 1 MB one) gets the map its chip holds, and a chip
// smaller than both gets none. Before the small map, a 1 MB part stored nothing and lost its settings at every restart
static void test_map_for(void)
{
	const hal_flash_map_t big = { .settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
				      .openfw_eeprom = 0, .openfw_flash = 0x20000u, .openfw_end = 0xE00000u,
				      .native_addr = 0xE00000u, .native_size = 0x100000u,
				      .staging_addr = 0xF00000u, .staging_size = 0x40000u };
	const hal_flash_map_t small = { .settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
					.openfw_eeprom = 0, .openfw_flash = 0x20000u, .openfw_end = 0x100000u };
	CHECK(hal_flash_map_for(&big, &small, 0x1000000u, 4096) == &big);
	CHECK(hal_flash_map_for(&big, &small, 0x800000u, 4096) == &small);
	CHECK(hal_flash_map_for(&big, &small, 0x100000u, 4096) == &small);
	CHECK(hal_flash_map_for(&big, &small, 0x80000u, 4096) == NULL);
	CHECK(hal_flash_map_for(&big, NULL, 0x100000u, 4096) == NULL);		// a board with one map: as before
	CHECK(hal_flash_map_for(&big, NULL, 0x1000000u, 4096) == &big);
	CHECK(hal_flash_map_for(NULL, NULL, 0x1000000u, 4096) == NULL);
}

// The crash report's mode and target live in spare bits of accent, theme and updown_home (settings.h): each field
// keeps its own bits whatever the other one does
static void test_crash_bits(void)
{
	settings_t s;
	memset(&s, 0, sizeof s);
	CHECK(settings_crash_mode(&s) == 0 && settings_crash_contact(&s) == 0);	// an older record: off, no target
	s.accent = 5 | SETTINGS_ACCENT_PLAIN;
	s.theme = 2;
	s.updown_home = 1;
	settings_set_crash_mode(&s, 2);
	settings_set_crash_contact(&s, 1024);
	CHECK(settings_crash_mode(&s) == 2 && settings_crash_contact(&s) == 1024);
	CHECK((s.accent & (SETTINGS_ACCENT_COLOR | SETTINGS_ACCENT_PLAIN)) == (5 | SETTINGS_ACCENT_PLAIN));
	CHECK(settings_theme(&s) == 2 && settings_updown_home(&s) == 1);
	for (uint16_t n = 0; n <= 2047; n++) {
		settings_set_crash_contact(&s, n);
		if (settings_crash_contact(&s) != n || settings_theme(&s) != 2 || settings_updown_home(&s) != 1) {
			printf("FAIL crash contact %u: read %u, theme %u, updown %u\n", n, settings_crash_contact(&s),
			       settings_theme(&s), settings_updown_home(&s));
			failures++;
			break;
		}
	}
	settings_set_crash_mode(&s, 1);
	CHECK(settings_crash_mode(&s) == 1 && (s.accent & 0x0F) == (5 | SETTINGS_ACCENT_PLAIN) && !(s.accent & 0xC0));
	CHECK(!(s.updown_home & 0x80));		// bit 7 stays free
	s.theme = 0xFF;				// bits 0-1 have no out-of-range value: 3 is the night theme
	CHECK(settings_theme(&s) == 3);
}

// The Settings > Sound tones share sound_flags with the knob lock: each keeps its bits, and firmware from before the
// tones (which only sets and clears SETTINGS_KNOB_LOCK) leaves them as they are
static void test_sound_flags(void)
{
	settings_t s;
	memset(&s, 0, sizeof s);
	CHECK(settings_tones_off(&s) == 0);		// an older record: every tone on
	s.sound_flags = SETTINGS_KNOB_LOCK;
	settings_set_tones_off(&s, 0x0A);
	CHECK(settings_tones_off(&s) == 0x0A && (s.sound_flags & SETTINGS_KNOB_LOCK));
	settings_set_tones_off(&s, 0xFF);		// only four bits are kept
	CHECK(settings_tones_off(&s) == 0x0F && (s.sound_flags & 0x0Eu) == 0);
	s.sound_flags &= (uint8_t)~SETTINGS_KNOB_LOCK;	// an older firmware's knob change
	CHECK(settings_tones_off(&s) == 0x0F);
	s.sound_flags |= SETTINGS_KNOB_LOCK;
	settings_set_tones_off(&s, 0);
	CHECK(settings_tones_off(&s) == 0 && s.sound_flags == SETTINGS_KNOB_LOCK);
	// Bluetooth off shares the byte too (bit 2: upstream's bt_off byte is Crucible's caller_flags)
	s.sound_flags = SETTINGS_BT_OFF;
	settings_set_tones_off(&s, 0x0F);
	CHECK(settings_tones_off(&s) == 0x0F && (s.sound_flags & (SETTINGS_BT_OFF | SETTINGS_KNOB_LOCK)) == SETTINGS_BT_OFF);
	CHECK((SETTINGS_BT_OFF & (SETTINGS_KNOB_LOCK | SETTINGS_GPS_FIX_BEEP | SETTINGS_TONES_OFF_MASK)) == 0);
}

// The last dual watch B in beeps bits 1-7 and mic_gain bits 4-7: every code reads back, beeps and the mic gain stay
// Two pages: both load; a save of page 0 alone (an older firmware's) keeps page 1 from before; a page 1 newer than
// page 0 (its save cut before page 0) isn't the set's; a set without page 1 loads page 1's defaults
static void test_settings_pages(void)
{
	settings_t s, pl;
	settings_stats_t st;

	CHECK(SETTINGS_PAGES == 4);
	sim_flash_create(FLASH_SIZE, &map);
	boot();
	settings_t *w = settings_begin();
	w->squelch = 6;
	w->dual_b = 1026;
	w->dual_state = SETTINGS_DUAL_ON | SETTINGS_DUAL_B_SEL;
	w->vfo2_rx_hz = 446006250u;
	w->vfo2_talk = 0x80000000u | 9996543u;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_LOADED && s.squelch == 6 && s.dual_b == 1026 &&
	      s.dual_state == (SETTINGS_DUAL_ON | SETTINGS_DUAL_B_SEL) && s.vfo2_rx_hz == 446006250u &&
	      s.vfo2_talk == (0x80000000u | 9996543u));

	// An older firmware saves page 0 only (seq 3, after this firmware's 1 and 2)
	pl = s;
	pl.squelch = 2;
	put_record(&map, 0, 3, 3, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &pl, true, true);
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_UPGRADED && st.seq == 3 && s.squelch == 2 && s.vfo2_rx_hz == 446006250u);
	// and the next save of this firmware writes both again
	settings_begin()->vfo2_rx_hz = 147000000u;
	settings_end(2);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_LOADED && st.seq == 5 && s.squelch == 2 && s.vfo2_rx_hz == 147000000u);

	// A page 1 newer than page 0 is not the set's
	settings_defaults(&pl);
	pl.squelch = 1;
	pl.vfo2_rx_hz = 440000000u;
	sim_flash_create(FLASH_SIZE, &map);
	put_record(&map, 1, 0, 10, SETTINGS_LAYOUT | (1u << SETTINGS_PAGE_SHIFT), SETTINGS_PAGE_BYTES,
		   (const uint8_t *)&pl + SETTINGS_PAGE_BYTES, true, true);
	put_record(&map, 1, 1, 11, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &pl, true, true);
	pl.vfo2_rx_hz = 450000000u;
	put_record(&map, 1, 2, 12, SETTINGS_LAYOUT | (1u << SETTINGS_PAGE_SHIFT), SETTINGS_PAGE_BYTES,
		   (const uint8_t *)&pl + SETTINGS_PAGE_BYTES, true, true);
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_LOADED && st.seq == 11 && s.squelch == 1 && s.vfo2_rx_hz == 440000000u);
	// The next save follows the newest record (page 1 at 12), with numbers past it
	settings_begin()->squelch = 3;
	settings_end(3);
	CHECK(settings_flush());
	settings_get_stats(&st);
	CHECK(st.seq == 14 && st.sector == 1 && st.slot == 4);
	boot();
	settings_read(&s);
	CHECK(s.squelch == 3 && s.vfo2_rx_hz == 440000000u);

	// Page 1 in sector 0, then an older firmware's page 0 saves round the ring to the end of sector 7: the next
	// save would erase sector 0, which holds the set's page 1, so it skips to sector 1
	settings_defaults(&pl);
	pl.vfo2_rx_hz = 445000000u;
	sim_flash_create(FLASH_SIZE, &map);
	put_record(&map, 0, 0, 1, SETTINGS_LAYOUT | (1u << SETTINGS_PAGE_SHIFT), SETTINGS_PAGE_BYTES,
		   (const uint8_t *)&pl + SETTINGS_PAGE_BYTES, true, true);
	for (uint32_t i = 1; i < 8u * 16u; i++) {
		pl.squelch = (uint8_t)(i % 10u);
		put_record(&map, i / 16u, i % 16u, 1u + i, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &pl, true, true);
	}
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_UPGRADED && s.vfo2_rx_hz == 445000000u && s.squelch == 7);
	settings_begin()->squelch = 4;
	settings_end(4);
	CHECK(settings_flush());
	settings_get_stats(&st);
	CHECK(st.sector == 1 && st.slot == 1 && st.failures == 0);
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_LOADED && s.squelch == 4 && s.vfo2_rx_hz == 445000000u);
	CHECK(sim_flash_violations() == 0);
}

static void test_copied_vfo_pages(void)
{
	settings_t s;
	settings_stats_t st;
	sim_flash_create(FLASH_SIZE, &map);
	boot();
	settings_t *w = settings_begin();
	w->vfo_rx_hz = 446100000u;
	w->vfo_memory[0] = (radio_vfo_memory_t){ .mode = RADIO_MODE_M17 + 1u, .air.m17 = { .can = 5 } };
	w->vfo_memory[1] = (radio_vfo_memory_t){ .mode = RADIO_MODE_NXDN + 1u, .air.nxdn = { .settings.tx_ran = 8 } };
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_LOADED && st.seq == 3 && s.vfo_rx_hz == 446100000u &&
	      s.vfo_memory[0].air.m17.can == 5 && s.vfo_memory[1].air.nxdn.settings.tx_ran == 8);
	CHECK(s.vfo_memory_stamp == 0);

	// Old firmware writes the first two pages, even if it kept a previous page 1 stamp.
	s.vfo_memory_stamp = 0x8003u;
	s.vfo_rx_hz = 433500000u;
	put_record(&map, 0, 4, 4, SETTINGS_LAYOUT | (1u << SETTINGS_PAGE_SHIFT), SETTINGS_PAGE_BYTES,
		   (const uint8_t *)&s + SETTINGS_PAGE_BYTES, true, true);
	put_record(&map, 0, 5, 5, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &s, true, true);
	boot();
	settings_read(&s);
	CHECK(s.vfo_rx_hz == 433500000u && s.vfo_memory[0].mode == 0 && s.vfo_memory[1].mode == 0);

	// A power cut commits just the new page 2. Another save without a profile follows it, two slots later.
	w = settings_begin();
	w->vfo_memory[0] = (radio_vfo_memory_t){ .mode = RADIO_MODE_M17 + 1u, .air.m17 = { .can = 9 } };
	settings_end(2);
	sim_flash_cut_after(sizeof s.vfo_memory + STORAGE_SLOT_HDR + 8u);
	CHECK(!settings_flush() && sim_flash_is_cut());
	boot();
	settings_read(&s);
	CHECK(s.vfo_rx_hz == 433500000u && s.vfo_memory[0].mode == 0);
	settings_begin()->vfo_rx_hz = 434100000u;
	settings_end(3);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.vfo_rx_hz == 434100000u && s.vfo_memory[0].mode == 0);

	// A short third page can have a valid CRC and sequence, but only a full profile page is usable.
	settings_get_stats(&st);
	uint32_t seq = st.seq + 3u;
	uint16_t slot = (uint16_t)(st.slot + 1u);
	s.vfo_memory[0].mode = RADIO_MODE_M17 + 1u;
	s.vfo_memory[0].rx_only = 1;
	s.vfo_memory_stamp = (uint16_t)(0x8000u | (seq & 0x7FFFu));
	put_record(&map, st.sector, slot, seq - 2u, SETTINGS_LAYOUT | (2u << SETTINGS_PAGE_SHIFT), 4,
		   s.vfo_memory, true, true);
	put_record(&map, st.sector, (uint16_t)(slot + 1u), seq - 1u, SETTINGS_LAYOUT | (1u << SETTINGS_PAGE_SHIFT),
		   SETTINGS_PAGE_BYTES, (const uint8_t *)&s + SETTINGS_PAGE_BYTES, true, true);
	put_record(&map, st.sector, (uint16_t)(slot + 2u), seq, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &s, true, true);
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_UPGRADED && s.vfo_memory[0].mode == 0 && !s.vfo_memory[0].rx_only);
}

// The payload is settings_t as in RAM, and layout 1 is frozen: fields are only appended (settings-store.md 3). A
// field that moved would make every stored record load into the wrong fields
static void test_settings_layout(void)
{
	static const struct { size_t got, want; } offs[] = {
		{ offsetof(settings_t, vfo), 0 },
		{ offsetof(settings_t, squelch), 1 },
		{ offsetof(settings_t, zone_index), 2 },
		{ offsetof(settings_t, channel), 4 },
		{ offsetof(settings_t, zone_pos), 6 },
		{ offsetof(settings_t, vfo_rx_hz), 8 },
		{ offsetof(settings_t, vfo_tx_hz), 12 },
		{ offsetof(settings_t, vfo_step_hz), 16 },
		{ offsetof(settings_t, vfo_mode), 20 },
		{ offsetof(settings_t, net_flags), 27 },
		{ offsetof(settings_t, vfo_rx_tone), 28 },
		{ offsetof(settings_t, brightness), 32 },
		{ offsetof(settings_t, usb_mode), 37 },
		{ offsetof(settings_t, accent), 38 },
		{ offsetof(settings_t, vfo_talk_lo), 39 },
		{ offsetof(settings_t, unused_dmr_id), 40 },
		{ offsetof(settings_t, radio_name), 44 },
		{ offsetof(settings_t, privacy_key), 60 },
		{ offsetof(settings_t, privacy_type), 76 },
		{ offsetof(settings_t, privacy_active), 80 },
		{ offsetof(settings_t, snmp_rf_manager), 81 },
		{ offsetof(settings_t, rs_tot_s), 84 },
		{ offsetof(settings_t, rs_stored), 101 },
		{ offsetof(settings_t, rs_backlight_off_s), 108 },
		{ offsetof(settings_t, aprsis_range_km), 110 },
		{ offsetof(settings_t, ds_ars_server), 112 },
		{ offsetof(settings_t, snmp_flags), 119 },
		{ offsetof(settings_t, rs_reply_s), 120 },
		{ offsetof(settings_t, pos_send_s), 130 },
		{ offsetof(settings_t, em_dst), 132 },
		{ offsetof(settings_t, em_stored), 140 },
		{ offsetof(settings_t, cw_wpm), 141 },
		{ offsetof(settings_t, cw_tone_hz), 142 },
		{ offsetof(settings_t, roam_rssi_dbm), 144 },
		{ offsetof(settings_t, roam_check_s), 148 },
		{ offsetof(settings_t, roam_zones), 150 },
		{ offsetof(settings_t, theme), 160 },
		{ offsetof(settings_t, auto_off_min), 164 },
		{ offsetof(settings_t, aprsis_port), 166 },
		{ offsetof(settings_t, roam_beacon_s), 168 },
		{ offsetof(settings_t, rpt_beacon), 172 },
		{ offsetof(settings_t, aprs_power), 173 },
		{ offsetof(settings_t, aprs_cp_path), 174 },
		{ offsetof(settings_t, volume), 175 },
		{ offsetof(settings_t, aprs_flags), 176 },
		{ offsetof(settings_t, aprs_freq_hz), 180 },
		{ offsetof(settings_t, aprs_lat), 184 },
		{ offsetof(settings_t, aprs_alt_m), 196 },
		{ offsetof(settings_t, aprs_symbol), 202 },
		{ offsetof(settings_t, aprs_stored), 209 },
		{ offsetof(settings_t, snmp_rf_gap_s), 210 },
		{ offsetof(settings_t, ds_ip_rule), 212 },
		{ offsetof(settings_t, aprsis_ip), 220 },
		{ offsetof(settings_t, net_link_ip), 224 },
		{ offsetof(settings_t, snmp_read_hash), 228 },
		{ offsetof(settings_t, snmp_write_hash), 232 },
		{ offsetof(settings_t, dual_b), 236 },		// page 1
		{ offsetof(settings_t, dual_state), 238 },
		{ offsetof(settings_t, vfo_index), 239 },
		{ offsetof(settings_t, vfo2_rx_hz), 240 },
		{ offsetof(settings_t, vfo2_talk), 248 },
		{ offsetof(settings_t, vfo2_rx_tone), 252 },
		{ offsetof(settings_t, vfo2_mode), 256 },
		{ offsetof(settings_t, vfo2_tx_tone_type), 262 },
		{ offsetof(settings_t, ds_ip_gateway), 268 },
		{ offsetof(settings_t, zone_jrn_index), 272 },
		{ offsetof(settings_t, zone_jrn_count), 274 },
		{ offsetof(settings_t, zone_jrn_kind), 276 },
		{ offsetof(settings_t, t3_stun), 396 },
		{ offsetof(settings_t, t3_kill), 397 },
		{ offsetof(settings_t, satellite_index), 398 },
		{ offsetof(settings_t, aprs_cp_freq), 399 },
		{ offsetof(settings_t, sig_dmr), 400 },
		{ offsetof(settings_t, sig_fm), 403 },
		{ offsetof(settings_t, caller_flags), 406 },
		{ offsetof(settings_t, tx_level_dmr), 407 },
		{ offsetof(settings_t, aes_mi_res), 408 },
		{ offsetof(settings_t, rx_agc), 412 },
		{ offsetof(settings_t, rx_audio_levels), 415 },
		{ offsetof(settings_t, aes_migration), 416 },
		{ offsetof(settings_t, rx_agc_ysf), 422 },
		{ offsetof(settings_t, tx_level_ysf), 423 },
		{ offsetof(settings_t, agc_marker), 424 },
		{ offsetof(settings_t, agc_manual), 425 },
		{ offsetof(settings_t, tx_level_p25), 426 },
		{ offsetof(settings_t, tx_level_nxdn), 427 },
		{ offsetof(settings_t, nxdn_marker), 428 },
		{ offsetof(settings_t, nxdn_flags), 429 },
		{ offsetof(settings_t, nxdn_rx_ran), 430 },
		{ offsetof(settings_t, nxdn_tx_ran), 431 },
		{ offsetof(settings_t, nxdn_tg), 432 },
		{ offsetof(settings_t, mic_input), 434 },
		{ offsetof(settings_t, ysf_vfo), 435 },
		{ offsetof(settings_t, sat_squelch), 436 },
		{ offsetof(settings_t, m17_vfo), 437 },
		{ offsetof(settings_t, m17_dest), 438 },
		{ offsetof(settings_t, tx_level_m17), 447 },
		{ offsetof(settings_t, rx_agc_m17), 448 },
		{ offsetof(settings_t, fw_build), 449 },
		{ offsetof(settings_t, p25_marker), 452 },
		{ offsetof(settings_t, p25_nac), 454 },
		{ offsetof(settings_t, p25_tg), 456 },
		{ offsetof(settings_t, trim_flags), 453 },
		{ offsetof(settings_t, ref_trim_vhf_ppb), 458 },
		{ offsetof(settings_t, fm_rx_level), 460 },
		{ offsetof(settings_t, mic_auto), 461 },
		{ offsetof(settings_t, mdc_id), 464 },
		{ offsetof(settings_t, mdc_when), 466 },
		{ offsetof(settings_t, sql_floor), 468 },
		{ offsetof(settings_t, vfo_memory_stamp), 470 },
		{ offsetof(settings_t, vfo_memory), 472 },
	};
	CHECK(offsetof(settings_t, pa_profile) == 512 && sizeof(settings_t) == 572);
	for (unsigned i = 0; i < sizeof(offs) / sizeof(offs[0]); i++) {
		if (offs[i].got != offs[i].want) {
			printf("FAIL settings_t field %u at %zu, layout 1 has it at %zu\n", i, offs[i].got, offs[i].want);
			failures++;
		}
	}
	// A full 236-byte record as another build of the same layout writes it, byte by byte
	uint8_t pl[236];
	memset(pl, 0, sizeof(pl));
	pl[1] = 4;					// squelch
	pl[8] = 0xA0; pl[9] = 0x69; pl[10] = 0xBB; pl[11] = 0x08;	// vfo_rx_hz 146500000
	memcpy(&pl[44], "W1AW", 4);			// radio_name
	pl[232] = 0x78; pl[233] = 0x56; pl[234] = 0x34; pl[235] = 0x12;	// snmp_write_hash, the last field
	sim_flash_create(FLASH_SIZE, &map);
	put_record(&map, 1, 0, 9, SETTINGS_LAYOUT, sizeof(pl), pl, true, true);
	boot();
	settings_t s;
	settings_stats_t st;
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_UPGRADED && st.seq == 9 && st.sector == 1 && st.slot == 0);	// no page 1: defaults
	CHECK(s.vfo2_cc == 1 && s.dual_b == 0);
	CHECK(s.squelch == 4 && s.vfo_rx_hz == 146500000u && strcmp(s.radio_name, "W1AW") == 0 &&
	      s.snmp_write_hash == 0x12345678u);

	// The DMR VFO's talk target shares bytes with the mode, bandwidth, color code, slot and the old reserved1 (settings-store.md 3):
	// an old record reads as no target, and each setter leaves the others' bits alone
	CHECK(settings_vfo_cc(&s) == 0 && settings_vfo_ts(&s) == 1 && settings_vfo_talk_id(&s) == 0 &&
	      !settings_vfo_talk_private(&s));
	settings_defaults(&s);
	CHECK(settings_vfo_cc(&s) == 1 && settings_vfo_ts(&s) == 1 && settings_vfo_talk_id(&s) == 0);
	settings_set_vfo_cc_ts(&s, 7, 2);
	CHECK(settings_vfo_cc(&s) == 7 && settings_vfo_ts(&s) == 2 && settings_vfo_talk_id(&s) == 0);
	settings_set_vfo_talk(&s, 0xABCDEFu, true);
	CHECK(settings_vfo_cc(&s) == 7 && settings_vfo_ts(&s) == 2 && settings_vfo_talk_id(&s) == 0xABCDEFu &&
	      settings_vfo_talk_private(&s));
	settings_set_vfo_cc_ts(&s, 15, 1);
	CHECK(settings_vfo_cc(&s) == 15 && settings_vfo_ts(&s) == 1 && settings_vfo_talk_id(&s) == 0xABCDEFu &&
	      settings_vfo_talk_private(&s));
	settings_set_vfo_mode_bw(&s, 1, 1);
	CHECK(settings_vfo_mode(&s) == 1 && settings_vfo_bw(&s) == 1 && settings_vfo_talk_id(&s) == 0xABCDEFu);
	settings_set_vfo_talk(&s, 9996543, false);
	CHECK(settings_vfo_cc(&s) == 15 && settings_vfo_ts(&s) == 1 && settings_vfo_talk_id(&s) == 9996543 &&
	      !settings_vfo_talk_private(&s) && s.vfo_talk_lo == (9996543 & 0xFF) && settings_vfo_mode(&s) == 1 &&
	      settings_vfo_bw(&s) == 1);
}

// Records that must not load: a bad CRC, no commit word, a length past the slot, a newer layout; the older valid
// record is in force, and the sequence numbers compare modulo 2^32
static void test_settings_bad_records(void)
{
	settings_t pl, s;
	settings_stats_t st;

	settings_defaults(&pl);
	for (int variant = 0; variant < 4; variant++) {
		sim_flash_create(FLASH_SIZE, &map);
		pl.squelch = 2;
		put_record(&map, 2, 0, 40, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &pl, true, true);
		pl.squelch = 8;
		if (variant == 0) {
			put_record(&map, 2, 1, 41, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &pl, true, false);	// CRC
		} else if (variant == 1) {
			put_record(&map, 2, 1, 41, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &pl, false, true);	// no commit
		} else if (variant == 2) {
			put_record(&map, 2, 1, 41, SETTINGS_LAYOUT, 237, &pl, true, true);		// too long
			// (no room for its CRC in the slot: whatever is there can't make it valid)
			memset(&sim_flash_data[map.settings_addr + 2 * STORAGE_SECTOR + 256 + 12], 0, 236);
		} else {
			put_record(&map, 2, 1, 41, SETTINGS_LAYOUT + 1, SETTINGS_PAGE_BYTES, &pl, true, true);	// newer layout
		}
		boot();
		settings_read(&s);
		settings_get_stats(&st);
		if (variant < 3) {
			CHECK(st.load == SETTINGS_UPGRADED && st.seq == 40 && s.squelch == 2 && st.skipped == 1);
		} else {
			// The newest record is a layout this firmware doesn't know: the defaults, and the next save
			// follows it (a newer firmware's records stay until the ring comes round)
			CHECK(st.load == SETTINGS_DEFAULTS && st.seq == 41 && s.squelch == SETTINGS_UNSET8);
			settings_begin()->squelch = 3;
			settings_end(1);
			CHECK(settings_flush());
			settings_get_stats(&st);
			CHECK(st.seq == 43 && st.sector == 2 && st.slot == 3);
		}
		CHECK(sim_flash_violations() == 0);
	}

	// Sequence wraparound: 0xFFFFFFFF then 0 then 1; the newest is 1, the next save 2
	sim_flash_create(FLASH_SIZE, &map);
	pl.squelch = 5;
	put_record(&map, 4, 15, 0xFFFFFFFFu, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &pl, true, true);
	pl.squelch = 6;
	put_record(&map, 5, 0, 0, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &pl, true, true);
	pl.squelch = 7;
	put_record(&map, 5, 1, 1, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &pl, true, true);
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.seq == 1 && s.squelch == 7 && st.sector == 5 && st.slot == 1);
	settings_begin()->squelch = 1;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.seq == 3 && s.squelch == 1);

	// A ring with no free slot and nothing valid (every slot torn): the save erases a sector and works
	sim_flash_create(FLASH_SIZE, &map);
	for (unsigned sec = 0; sec < map.settings_size / STORAGE_SECTOR; sec++) {
		for (unsigned sl = 0; sl < 16; sl++) {
			put_record(&map, sec, sl, sec * 16u + sl, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, &pl, false, true);
		}
	}
	boot();
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_DEFAULTS && st.skipped == 8 * 16);
	settings_begin()->squelch = 9;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.squelch == 9);
	CHECK(sim_flash_violations() == 0);
}

// A worn sector that no longer programs (its slots fail to read back): saves skip its slots, but never by erasing
// the sector that holds the newest valid record, which would leave nothing valid in the ring until the next write
// worked (a power cut there: the settings gone)
static const hal_flash_map_t map_two = {
	.settings_addr = 0x11000u, .settings_size = 0x2000u, .journal_addr = 0x19000u,
	.openfw_eeprom = 0, .openfw_flash = 0x20000u, .openfw_end = FLASH_SIZE,
	.calibration_addr = 0x10000u, .calibration_size = 0x200u,
};

static void test_settings_worn_sector(void)
{
	settings_t s;
	settings_stats_t st;

	sim_flash_create(FLASH_SIZE, &map_two);
	boot();
	// Sector 0 full but one slot: the ownership mark and 7 saves of two pages
	for (uint32_t i = 1; i <= 7; i++) {
		settings_begin()->vfo_rx_hz = 440000000u + i;
		settings_end(i);
		CHECK(settings_flush());
	}
	settings_get_stats(&st);
	CHECK(st.sector == 0 && st.slot == 14);
	sim_flash_bad_range(map_two.settings_addr + STORAGE_SECTOR, STORAGE_SECTOR);
	// Saves fail while sector 1 doesn't program; each one walks past 4 of its slots (the first erases sector 1).
	// From the second on, a power cut is armed at the first flash operation of the save: the one that would
	// erase sector 0 is cut. After that boot the last saved value must be there
	bool cut_seen = false;
	for (uint32_t i = 0; i < 8 && !cut_seen; i++) {
		settings_begin()->vfo_rx_hz = 145000000u + i;
		settings_end(100 + i);
		sim_flash_cut_after(i == 0 ? 0 : 1);
		CHECK(!settings_flush());
		cut_seen = sim_flash_is_cut();
		sim_flash_cut_after(0);
	}
	boot();
	settings_read(&s);
	if (s.vfo_rx_hz != 440000007u) {
		printf("FAIL worn sector: failed saves and a cut lose the settings (vfo_rx_hz %u, cut %d)\n", s.vfo_rx_hz,
		       cut_seen);
		failures++;
	}
	settings_get_stats(&st);
	CHECK(st.load == SETTINGS_LOADED);
	// The sector works again: saves go on
	sim_flash_bad_range(0, 0);
	settings_begin()->vfo_rx_hz = 150000000u;
	settings_end(1000);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.vfo_rx_hz == 150000000u);
	CHECK(sim_flash_violations() == 0);
}


// A record that crosses a sector end (an open-firmware channel, zone or contact record can): a power cut at every unit
// of storage_write, and again inside the replay at the next boot, leaves the whole record old or new, never half of
// each; nothing else in the flash changes (the calibration copy included)
static void test_write_across_sectors(void)
{
	uint8_t old[200], neu[200], back[200];
	const uint32_t at = 0x5FA0u;		// 0x60 bytes before the sector end, 0x68 after
	uint8_t cal[0x200];

	for (unsigned i = 0; i < sizeof(old); i++) {
		old[i] = (uint8_t)(0xA0 ^ i);
		neu[i] = (uint8_t)(0x31 + 3u * i);
	}
	for (unsigned i = 0; i < sizeof(cal); i++) {
		cal[i] = (uint8_t)(i * 5u + 2u);
	}
	sim_flash_create(FLASH_SIZE, &map);
	memcpy(&sim_flash_data[map.calibration_addr], cal, sizeof(cal));
	boot();
	CHECK(storage_write(at, old, sizeof(old)));
	uint8_t *snap = malloc(FLASH_SIZE);
	memcpy(snap, sim_flash_data, FLASH_SIZE);
	uint32_t u0 = sim_flash_units();
	CHECK(storage_write(at, neu, sizeof(neu)));
	uint32_t total = sim_flash_units() - u0;
	CHECK(memcmp(&sim_flash_data[at], neu, sizeof(neu)) == 0);
	CHECK(storage_write(at, neu, sizeof(neu)));		// the same again: skipped, nothing programmed
	CHECK(sim_flash_units() - u0 == total);

	int o = 0, n = 0, bad = 0;
	for (uint32_t cut = 1; cut <= total + 1; cut += (cut < 300 || total - cut < 300) ? 1 : 37) {
		memcpy(sim_flash_data, snap, FLASH_SIZE);
		sim_flash_power_on();
		CHECK(storage_init());
		sim_flash_cut_after(cut);
		storage_write(at, neu, sizeof(neu));
		bool was_cut = sim_flash_is_cut();
		// The boot's replay cut too, at a point that moves with the first cut
		sim_flash_power_on();
		sim_flash_cut_after(was_cut ? 1u + cut % 4111u : 0);
		storage_init();
		sim_flash_power_on();
		CHECK(storage_init());
		memcpy(back, &sim_flash_data[at], sizeof(back));
		if (memcmp(back, neu, sizeof(back)) == 0) {
			n++;
		} else if (memcmp(back, old, sizeof(back)) == 0) {
			o++;
		} else {
			bad++;
			if (bad < 4) {
				printf("FAIL write across sectors: cut after %u of %u units leaves a mixed record\n", cut, total);
			}
		}
		// Outside the two sectors, the journal and the settings ring (the ownership mark), nothing changed
		CHECK(memcmp(&sim_flash_data[map.calibration_addr], cal, sizeof(cal)) == 0);
		CHECK(memcmp(sim_flash_data + 0x7000u, snap + 0x7000u, map.settings_addr - 0x7000u) == 0);
		CHECK(memcmp(sim_flash_data, snap, 0x5000u) == 0);
		// The journal is idle again
		CHECK(storage_write(at, old, sizeof(old)) && memcmp(&sim_flash_data[at], old, sizeof(old)) == 0);
	}
	failures += bad;
	CHECK(o > 0 && n > 0);
	printf("write across sectors: %d cut points, old %d new %d (write = %u units)\n", o + n + bad, o, n, total);

	// Longer than the journal takes in one transaction: sector by sector (the CPS-sized path)
	uint8_t *big = malloc(3 * STORAGE_SECTOR);
	memset(big, 0x3C, 3 * STORAGE_SECTOR);
	CHECK(storage_write(0x20800u, big, 3 * STORAGE_SECTOR));
	CHECK(sim_flash_data[0x207FF] == 0xFF && sim_flash_data[0x20800] == 0x3C && sim_flash_data[0x237FF] == 0x3C &&
	      sim_flash_data[0x23800] == 0xFF);
	// Edges: nothing to write, past the end, wrapping round
	CHECK(storage_write(0x3000u, big, 0));
	CHECK(!storage_write(FLASH_SIZE - 4u, big, 8) && !storage_write(0xFFFFFFF0u, big, 0x20));
	free(big);

	// A patch transaction pending in J0 at boot is ours (the foreign guard), even with the settings ring blank
	storage_stats_t ss;
	storage_get_stats(&ss);
	uint32_t replays = ss.replays;
	memcpy(sim_flash_data, snap, FLASH_SIZE);
	sim_flash_power_on();
	storage_init();
	sim_flash_cut_after(STORAGE_SECTOR + 300u);	// J0 programmed, the first sector staged, not yet rewritten
	storage_write(at, neu, sizeof(neu));
	sim_flash_power_on();
	memset(&sim_flash_data[map.settings_addr], 0xFF, map.settings_size);
	CHECK(storage_init() && storage_region() == STORAGE_REGION_OURS);
	CHECK(memcmp(&sim_flash_data[at], neu, sizeof(neu)) == 0);
	storage_get_stats(&ss);
	CHECK(ss.replays == replays + 1);
	free(snap);
	CHECK(sim_flash_violations() == 0);
}

// settings_read_field: one field of the settings in force, whatever its width, as the struct holds it
static void test_read_field(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	settings_t d, s;
	settings_read(&d);
	CHECK(SETTINGS_FIELD(brightness) == d.brightness && SETTINGS_FIELD(vfo_step_hz) == d.vfo_step_hz);
	settings_t *w = settings_begin();
	w->brightness = 0xA5;
	w->auto_lock_s = 0xBEEF;
	w->vfo_step_hz = 0xDEADBEEFu;
	w->ref_trim_ppb = -1234;
	w->lang[0] = 'i';
	w->lang[1] = 't';
	w->privacy_key[0] = 0x80000001u;
	w->privacy_type[0] = 3;
	settings_end(1);
	settings_read(&s);
	CHECK(SETTINGS_FIELD(brightness) == 0xA5 && SETTINGS_FIELD(auto_lock_s) == 0xBEEF &&
	      SETTINGS_FIELD(vfo_step_hz) == 0xDEADBEEFu);
	CHECK(SETTINGS_FIELD(ref_trim_ppb) == -1234 && SETTINGS_FIELD(ref_trim_ppb) == s.ref_trim_ppb);	// the sign comes back
	CHECK(SETTINGS_FIELD(lang[0]) == 'i' && SETTINGS_FIELD(lang[1]) == 't');
	CHECK(SETTINGS_FIELD(privacy_key[0]) == 0x80000001u && SETTINGS_FIELD(privacy_type[0]) == 3);
	CHECK(SETTINGS_FIELD(zone_index) == s.zone_index && SETTINGS_FIELD(net_flags) == s.net_flags);
	// the last byte of the struct, and ranges that aren't a field
	CHECK(settings_read_field(sizeof(settings_t) - 1, 1) == ((const uint8_t *)&s)[sizeof(settings_t) - 1]);
	CHECK(settings_read_field(sizeof(settings_t), 1) == 0 && settings_read_field(sizeof(settings_t) - 1, 2) == 0);
	CHECK(settings_read_field((size_t)-1, 4) == 0 && settings_read_field(0, 3) == 0 && settings_read_field(0, 8) == 0);
	// the value readers the fields feed give what the struct's do
	CHECK(settings_theme_of(s.theme) == settings_theme(&s) && settings_updown_home_of(s.updown_home) == settings_updown_home(&s));
	CHECK(settings_crash_contact_of(s.theme, s.updown_home) == settings_crash_contact(&s) &&
	      settings_crash_mode_of(s.accent) == settings_crash_mode(&s) &&
	      settings_zs_accept_of(s.zs_offers) == settings_zs_accept(&s));
}


enum {
	PRE_AES_SETTINGS_BYTES = 408,
	LEGACY_SETTINGS_BYTES = 412,
	UNMARKED_SETTINGS_BYTES = 416,
	PRE_RSSI_SETTINGS_BYTES = 420,
	PRE_DAGC_SETTINGS_BYTES = 424,
	PRE_NXDN_SETTINGS_BYTES = 428,
	PRE_SAT_SQUELCH_SETTINGS_BYTES = 436,
	PRE_M17_SETTINGS_BYTES = 440,
	PRE_P25_SETTINGS_BYTES = 452,
	PRE_FM_RX_LEVEL_SETTINGS_BYTES = 460,
	PRE_MDC_SETTINGS_BYTES = 464,
	PRE_SQL_FLOOR_SETTINGS_BYTES = 468,
	CURRENT_SETTINGS_BYTES = 472,
};

static void boot_audio_record(const settings_t *settings, uint16_t bytes)
{
	sim_flash_create(FLASH_SIZE, &map);
	put_record(&map, 0, 0, 1, SETTINGS_LAYOUT | (1u << SETTINGS_PAGE_SHIFT),
		   bytes - SETTINGS_PAGE_BYTES, (const uint8_t *)settings + SETTINGS_PAGE_BYTES, true, true);
	put_record(&map, 0, 1, 2, SETTINGS_LAYOUT, SETTINGS_PAGE_BYTES, settings, true, true);
	boot();
}

static void test_p25_rx_smoothing_upgrade(void)
{
	settings_t record, loaded;
	const uint8_t caller_lookup = SETTINGS_CALLER_P25_DMR;
	const uint8_t marked = SETTINGS_P25_RX_SMOOTHING_SET;
	const uint8_t on = SETTINGS_P25_RX_SMOOTHING;
	const uint8_t default_flags = marked | (board.p25_rx_smoothing_default ? on : 0u);

	settings_defaults(&record);
	record.caller_flags = caller_lookup;
	boot_audio_record(&record, CURRENT_SETTINGS_BYTES);
	settings_read(&loaded);
	CHECK(loaded.caller_flags == (caller_lookup | default_flags));
	boot_audio_record(&record, offsetof(settings_t, caller_flags));
	settings_read(&loaded);
	CHECK(loaded.caller_flags == default_flags);
	record.caller_flags = caller_lookup | on;
	boot_audio_record(&record, CURRENT_SETTINGS_BYTES);
	settings_read(&loaded);
	CHECK(loaded.caller_flags == (caller_lookup | marked | on));
}

static void test_settings_scan_display(void)
{
	settings_t record, loaded;
	settings_defaults(&record);
	CHECK(record.scan_last_caller == 0);
	boot_audio_record(&record, CURRENT_SETTINGS_BYTES);	// previous releases wrote zero to the reserved byte
	settings_read(&loaded);
	CHECK(loaded.scan_last_caller == 0);

	settings_t *w = settings_begin();
	w->scan_last_caller = 1;
	settings_end(0);
	settings_poll(5000);
	boot();
	settings_read(&loaded);
	CHECK(loaded.scan_last_caller == 1);

	record.scan_last_caller = 1;
	boot_audio_record(&record, offsetof(settings_t, scan_last_caller));
	settings_read(&loaded);
	CHECK(loaded.scan_last_caller == 0);
	record.p25_marker = 0;
	boot_audio_record(&record, CURRENT_SETTINGS_BYTES);
	settings_read(&loaded);
	CHECK(loaded.scan_last_caller == 0);
}

static void check_audio_record(const settings_t *expected, settings_load_t load, uint32_t seq)
{
	settings_t s;
	settings_stats_t st;
	settings_read(&s);
	settings_get_stats(&st);
	CHECK(st.load == load && st.seq == seq);
	CHECK(memcmp(&s, expected, LEGACY_SETTINGS_BYTES) == 0);
	CHECK(memcmp(s.rx_agc, expected->rx_agc, sizeof s.rx_agc) == 0 && s.rx_audio_levels == expected->rx_audio_levels);
	CHECK(s.rx_agc_ysf == expected->rx_agc_ysf);
	CHECK(s.aes_migration == expected->aes_migration);
	CHECK(memcmp(s.rssi_correction, expected->rssi_correction, sizeof s.rssi_correction) == 0);
	CHECK(settings_aes_migration_required() == (expected->aes_migration != SETTINGS_AES_READY));
	CHECK(settings_aes_keep_reservation_allowed() == (expected->aes_migration == SETTINGS_AES_BLOCKED));
}

static void test_settings_receive_agc(void)
{
	settings_t old, current;
	settings_defaults(&old);
	old.squelch = 4;
	old.vfo2_rx_hz = 446006250u;
	current = old;
	current.aes_mi_res = 0xfedcba98u;
	current.rx_agc[0] = 5;
	current.rx_agc[1] = 7;
	current.rx_agc[2] = 9;
	current.rx_audio_levels = 1;

	boot_audio_record(&current, PRE_AES_SETTINGS_BYTES);
	check_audio_record(&old, SETTINGS_UPGRADED, 2);
	boot_audio_record(&current, UNMARKED_SETTINGS_BYTES);
	old.aes_mi_res = current.aes_mi_res;
	old.aes_migration = SETTINGS_AES_BLOCKED;
	check_audio_record(&old, SETTINGS_UPGRADED, 2);
	current.aes_mi_res = 0;
	boot_audio_record(&current, UNMARKED_SETTINGS_BYTES);
	old.aes_mi_res = 0;
	old.aes_migration = SETTINGS_AES_READY;
	check_audio_record(&old, SETTINGS_UPGRADED, 2);

	current.aes_mi_res = 0xfedcba98u;
	boot_audio_record(&current, PRE_RSSI_SETTINGS_BYTES);
	check_audio_record(&current, SETTINGS_UPGRADED, 2);
	current.rssi_correction[0] = -20;
	current.rssi_correction[1] = 20;
	current.rx_agc_ysf = 4;
	{	// a record from before the YSF byte reads it as 0, Off
		settings_t before = current;
		before.rssi_correction[0] = before.rssi_correction[1] = 0;
		before.rx_agc_ysf = 0;
		boot_audio_record(&current, PRE_RSSI_SETTINGS_BYTES);
		check_audio_record(&before, SETTINGS_UPGRADED, 2);
	}
	boot_audio_record(&current, CURRENT_SETTINGS_BYTES);
	check_audio_record(&current, SETTINGS_LOADED, 2);
	CHECK(settings_rx_agc(&current, RX_AGC_YSF) == 4 && settings_rx_agc(&current, RX_AGC_NXDN) == 9);
	CHECK(settings_rx_agc_offset(RX_AGC_YSF) == offsetof(settings_t, rx_agc_ysf) &&
	      settings_rx_agc_offset(RX_AGC_P25) == offsetof(settings_t, rx_agc) + 1);
	current.squelch = 5;
	settings_begin()->squelch = current.squelch;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	check_audio_record(&current, SETTINGS_LOADED, 4);
}

// Digital AGC (Crucible): the block's values are kept across a save, and a record without the marker (shorter, or
// another firmware's byte at 424) reads as both switches On, P25 and NXDN TX unset
static void test_settings_digital_agc(void)
{
	settings_t d;
	settings_defaults(&d);
	CHECK(d.agc_marker == SETTINGS_AGC_MARKER && d.agc_manual == 0 && d.tx_level_p25 == 0 && d.tx_level_nxdn == 0);

	settings_t manual = d;
	manual.squelch = 3;
	manual.agc_manual = SETTINGS_AGC_RX_MANUAL | SETTINGS_AGC_TX_MANUAL;
	manual.tx_level_p25 = 5;
	manual.tx_level_nxdn = 2;
	boot_audio_record(&manual, CURRENT_SETTINGS_BYTES);
	settings_t s;
	settings_read(&s);
	CHECK(s.agc_marker == SETTINGS_AGC_MARKER && s.agc_manual == manual.agc_manual && s.tx_level_p25 == 5 &&
	      s.tx_level_nxdn == 2);
	settings_begin()->squelch = 6;	// saved again: the block goes with it
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.squelch == 6 && s.agc_manual == manual.agc_manual && s.tx_level_p25 == 5 && s.tx_level_nxdn == 2);

	// A record from before the block: the defaults, marked in RAM
	boot_audio_record(&manual, PRE_DAGC_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.squelch == 3 && s.agc_marker == SETTINGS_AGC_MARKER && s.agc_manual == 0 && s.tx_level_p25 == 0 &&
	      s.tx_level_nxdn == 0);

	// A full-length record whose byte 424 is not the marker (a later upstream field): the defaults
	settings_t foreign = manual;
	foreign.agc_marker = 0x11;
	boot_audio_record(&foreign, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.agc_marker == SETTINGS_AGC_MARKER && s.agc_manual == 0 && s.tx_level_p25 == 0 && s.tx_level_nxdn == 0);
	CHECK(sim_flash_violations() == 0);
}

// The TX levels' 1 dB list (tx_level.h): a record marked for the 2 dB list (-32 + 2c dBFS) has every TX level byte
// moved to the same dB (choice dB + 41), once; Off and unset stay, a byte past the old list reads Off or unset
static void test_settings_tx_level_1db(void)
{
	settings_t old;
	settings_defaults(&old);
	old.agc_marker = SETTINGS_AGC_MARKER_2DB;
	old.agc_manual = SETTINGS_AGC_TX_MANUAL;
	old.tx_level_dmr = 1;		// -30 dBFS
	old.tx_level_ysf = 10;		// -12
	old.tx_level_p25 = 4;		// a choice + 1: 3, -26
	old.tx_level_nxdn = 1;		// Off
	old.tx_level_m17 = 2;		// 1, -30
	boot_audio_record(&old, CURRENT_SETTINGS_BYTES);
	settings_t s;
	settings_read(&s);
	CHECK(s.agc_marker == SETTINGS_AGC_MARKER && s.agc_manual == SETTINGS_AGC_TX_MANUAL);
	CHECK(s.tx_level_dmr == 11 && s.tx_level_ysf == 29 && s.tx_level_p25 == 16 && s.tx_level_nxdn == 1 &&
	      s.tx_level_m17 == 12);
	CHECK(TX_LEVEL_CHOICE_DBFS(s.tx_level_dmr) == -30 && TX_LEVEL_CHOICE_DBFS(s.tx_level_ysf) == -12 &&
	      TX_LEVEL_CHOICE_DBFS(s.tx_level_p25 - 1) == -26 && TX_LEVEL_CHOICE_DBFS(s.tx_level_m17 - 1) == -30);
	settings_begin()->squelch = 4;	// saved with the new marker: the next start moves nothing again
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.squelch == 4 && s.agc_marker == SETTINGS_AGC_MARKER && s.tx_level_dmr == 11 && s.tx_level_ysf == 29 &&
	      s.tx_level_p25 == 16 && s.tx_level_nxdn == 1 && s.tx_level_m17 == 12);

	// Unset and out of range
	old.tx_level_dmr = 11;
	old.tx_level_ysf = 0;
	old.tx_level_p25 = 0;
	old.tx_level_nxdn = 12;
	old.tx_level_m17 = 200;
	boot_audio_record(&old, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.tx_level_dmr == 0 && s.tx_level_ysf == 0 && s.tx_level_p25 == 0 && s.tx_level_nxdn == 0 &&
	      s.tx_level_m17 == 0);

	// A record from before the Digital AGC block: DMR and YSF move too, the block reads its defaults
	old.tx_level_dmr = 3;		// -26
	old.tx_level_ysf = 6;		// -20
	boot_audio_record(&old, PRE_DAGC_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.agc_marker == SETTINGS_AGC_MARKER && s.agc_manual == 0 && s.tx_level_dmr == 15 && s.tx_level_ysf == 21 &&
	      s.tx_level_p25 == 0 && s.tx_level_nxdn == 0);
	CHECK(sim_flash_violations() == 0);
}

// Crucible's audio defaults after a firmware change (settings_fw_build_check; boot-level cases in settingsFwTest.c):
// another build sets Mic AGC, Digital AGC RX and TX On, turns DMR basic privacy off, sets Speaker back to the board's
// default and records the build, the same build changes nothing, an
// unknown build (0) changes nothing. Only the low 24 bits of the commit count
static void test_settings_fw_build(void)
{
	const uint8_t both = SETTINGS_AGC_RX_MANUAL | SETTINGS_AGC_TX_MANUAL;
	settings_t s;
	settings_defaults(&s);
	CHECK(s.fw_build[0] == 0 && s.fw_build[1] == 0 && s.fw_build[2] == 0 && !(s.accent & SETTINGS_AUDIO_AGC));
	s.agc_manual = both | 0x40u;	// a bit the check leaves alone
	s.accent = SETTINGS_AUDIO_NO_NOISE_REDUCTION;
	CHECK(!settings_fw_build_check(&s, 0));
	CHECK(s.agc_manual == (both | 0x40u) && !(s.accent & SETTINGS_AUDIO_AGC));
	CHECK(settings_fw_build_check(&s, 0x12abcdefu));
	CHECK((s.accent & SETTINGS_AUDIO_AGC) && (s.accent & SETTINGS_AUDIO_NO_NOISE_REDUCTION) && s.agc_manual == 0x40u);
	CHECK(s.fw_build[0] == 0xef && s.fw_build[1] == 0xcd && s.fw_build[2] == 0xab);
	s.accent &= (uint8_t)~SETTINGS_AUDIO_AGC;	// the user turns them Off
	s.agc_manual |= both;
	CHECK(!settings_fw_build_check(&s, 0x12abcdefu) && !settings_fw_build_check(&s, 0x99abcdefu));
	CHECK(!(s.accent & SETTINGS_AUDIO_AGC) && (s.agc_manual & both) == both);
	CHECK(settings_fw_build_check(&s, 0x12abcdeeu));
	CHECK((s.accent & SETTINGS_AUDIO_AGC) && (s.agc_manual & both) == 0 && s.fw_build[0] == 0xee);

	// DMR basic privacy (ADR 009 6): kept by the same build, off once at a firmware change, its key kept
	s.privacy_active = 1;
	s.privacy_type[0] = 1;
	s.privacy_key[0] = 0x1234;
	CHECK(!settings_fw_build_check(&s, 0x12abcdeeu) && s.privacy_active == 1);
	CHECK(settings_fw_build_check(&s, 0x12abcdedu));
	CHECK(s.privacy_active == 0 && s.privacy_type[0] == 1 && s.privacy_key[0] == 0x1234);

	// Speaker (radio-features.md 4.6): the user's set kept by the same build, back to none chosen (the board's
	// default) at a firmware change; the other trim_flags bits kept
	s.trim_flags = SETTINGS_TRIM_VHF | SETTINGS_NO_CLICK_SUPPRESS | (SPEAKER_RADIO << SETTINGS_SPEAKER_SHIFT);
	CHECK(!settings_fw_build_check(&s, 0x12abcdedu));
	CHECK((s.trim_flags & SETTINGS_SPEAKER_MASK) >> SETTINGS_SPEAKER_SHIFT == SPEAKER_RADIO);
	CHECK(settings_fw_build_check(&s, 0x12abcdecu));
	CHECK((s.trim_flags & SETTINGS_SPEAKER_MASK) == 0 &&
	      s.trim_flags == (SETTINGS_TRIM_VHF | SETTINGS_NO_CLICK_SUPPRESS));
	static const hal_audio_t both_default = { .speakers = SPEAKER_ALL, .speaker_default = SPEAKER_ALL };
	CHECK(hal_speaker_set(&both_default, 0) == SPEAKER_ALL);	// a board whose default is both: both after the update
}

// The P25 radio default (ADR 009 4): kept across a save; a record without the block (an older Crucible record, or
// another firmware's bytes at 452) reads the defaults; a NAC past 0xFFF or talk group 0 reads its default
static void p25_block_is_default(const settings_t *s)
{
	CHECK(s->p25_marker == SETTINGS_P25_MARKER && s->p25_nac == SETTINGS_P25_NAC && s->p25_tg == SETTINGS_P25_TG);
}

// The radio-wide MDC-1200 ID (radio-features.md 3.8): kept across a save; a record from before it reads none, off;
// bits of mdc_when past start and end are dropped; the MDC roger is kept, and a value other than 1 reads off
static void test_settings_mdc(void)
{
	settings_t set;
	settings_defaults(&set);
	CHECK(set.mdc_id == 0 && set.mdc_when == 0 && set.mdc_roger == 0);
	set.squelch = 3;
	set.mdc_id = 0xBEEF;
	set.mdc_when = SETTINGS_MDC_WHEN_MASK;
	set.mdc_roger = 1;
	boot_audio_record(&set, CURRENT_SETTINGS_BYTES);
	settings_t s;
	settings_read(&s);
	CHECK(s.mdc_id == 0xBEEF && s.mdc_when == SETTINGS_MDC_WHEN_MASK && s.mdc_roger == 1);
	settings_begin()->squelch = 6;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.squelch == 6 && s.mdc_id == 0xBEEF && s.mdc_when == SETTINGS_MDC_WHEN_MASK);

	boot_audio_record(&set, PRE_MDC_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.squelch == 3 && s.mdc_id == 0 && s.mdc_when == 0 && s.mdc_roger == 0);

	set.mdc_when = 0xFE;
	set.mdc_roger = 0x55;
	boot_audio_record(&set, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mdc_when == 0x02 && s.mdc_roger == 0);
}

static void test_settings_voice(void)
{
	settings_t d;
	settings_defaults(&d);
	CHECK(settings_voice_flags(&d) == 0);	// Voice prompts Off, Callsigns Letters

	settings_t own = d, s;
	own.squelch = 3;
	settings_set_voice_flags(&own, 2u | SETTINGS_VOICE_PHONETIC);
	CHECK((own.fm_flags & ~SETTINGS_FM_VOICE_MASK) == (d.fm_flags & ~SETTINGS_FM_VOICE_MASK));	// FM bits kept
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(settings_voice_flags(&s) == (2u | SETTINGS_VOICE_PHONETIC));
	settings_begin()->squelch = 6;	// saved again: the bits go with it
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.squelch == 6 && settings_voice_flags(&s) == (2u | SETTINGS_VOICE_PHONETIC));

	// The FM flags and Scan display (462) are separate: each keeps its own value
	settings_set_voice_flags(&own, 1u);
	own.fm_flags |= SETTINGS_FM_TONE_HOLD | SETTINGS_FM_FLOOR_MANUAL;
	own.scan_last_caller = 1;
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(settings_voice_flags(&s) == 1u);
	CHECK((s.fm_flags & (SETTINGS_FM_TONE_HOLD | SETTINGS_FM_FLOOR_MANUAL)) ==
	      (SETTINGS_FM_TONE_HOLD | SETTINGS_FM_FLOOR_MANUAL));
	CHECK(s.scan_last_caller == 1);
	settings_set_voice_flags(&s, 0);	// Off does not touch them
	CHECK((s.fm_flags & SETTINGS_FM_TONE_HOLD) && s.scan_last_caller == 1);
	own = d;
	own.squelch = 3;

	// Records from before it: a record without SETTINGS_FM_SET (older, shorter, or another firmware's bytes) reads
	// Off, Letters
	own.fm_flags = SETTINGS_FM_VOICE_MASK;	// the bits, but no mark
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.squelch == 3 && settings_voice_flags(&s) == 0);
	settings_set_voice_flags(&own, 3u);
	own.fm_flags |= SETTINGS_FM_SET;
	boot_audio_record(&own, offsetof(settings_t, fm_flags));
	settings_read(&s);
	CHECK(settings_voice_flags(&s) == 0);
	boot_audio_record(&own, PRE_FM_RX_LEVEL_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.squelch == 3 && settings_voice_flags(&s) == 0);
	own.p25_marker = 0x55;	// another firmware's bytes
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(settings_voice_flags(&s) == 0);
	own.p25_marker = SETTINGS_P25_MARKER;
	own.fm_flags = 0xFF;	// every bit: the level and Phonetic read, the unknown bits are dropped
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(settings_voice_flags(&s) == (SETTINGS_VOICE_LEVEL | SETTINGS_VOICE_PHONETIC));
	CHECK((s.fm_flags & 0x60u) == 0);
}

static void test_settings_p25_default(void)
{
	settings_t d;
	settings_defaults(&d);
	p25_block_is_default(&d);

	settings_t set = d;
	set.squelch = 3;
	set.p25_nac = 0x123;
	set.p25_tg = SETTINGS_P25_TG_ALL;
	set.nxdn_tg = 4000;
	boot_audio_record(&set, CURRENT_SETTINGS_BYTES);
	settings_t s;
	settings_read(&s);
	CHECK(s.p25_nac == 0x123 && s.p25_tg == SETTINGS_P25_TG_ALL);
	settings_begin()->squelch = 6;	// saved again: the block goes with it
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.squelch == 6 && s.p25_nac == 0x123 && s.p25_tg == SETTINGS_P25_TG_ALL);

	// A record from before the block (fw_build its end): the defaults, the NXDN block kept
	boot_audio_record(&set, PRE_P25_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.squelch == 3 && s.nxdn_tg == 4000);
	p25_block_is_default(&s);

	// A full-length record whose byte 452 is not the marker: the defaults
	settings_t foreign = set;
	foreign.p25_marker = 0x11;
	boot_audio_record(&foreign, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	p25_block_is_default(&s);

	// Marked, out of range: each value its default
	settings_t wild = set;
	wild.p25_nac = 0x1000;
	wild.p25_tg = 0;
	boot_audio_record(&wild, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	p25_block_is_default(&s);
	CHECK(sim_flash_violations() == 0);
}

// The FM flags (byte 463; the Experimental squelch, SETTINGS_FM_TONE_HOLD): the board's default until the user chooses
// (FM_DEFAULT: On on a board with sql_tone_hold_default); a record from before the setting (no SETTINGS_FM_SET: older
// releases wrote 463 as 0), before the P25 block or with another firmware's marker takes the default once; a choice
// is kept across a save, Off too; bits this firmware doesn't know read 0
static void test_settings_fm_flags(void)
{
	settings_t d;
	settings_defaults(&d);
	CHECK(d.fm_flags == FM_DEFAULT);

	settings_t set = d;
	set.fm_flags = SETTINGS_FM_SET;		// the user's Off
	boot_audio_record(&set, CURRENT_SETTINGS_BYTES);
	settings_t s;
	settings_read(&s);
	CHECK(s.fm_flags == SETTINGS_FM_SET);
	settings_begin()->squelch = 6;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.squelch == 6 && s.fm_flags == SETTINGS_FM_SET);

	set.fm_flags = SETTINGS_FM_SET | SETTINGS_FM_TONE_HOLD;	// the user's On
	boot_audio_record(&set, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.fm_flags == (SETTINGS_FM_SET | SETTINGS_FM_TONE_HOLD));

	// An upgrade: byte 463 written 0 by the release before. The board's default, kept once saved; then the user's Off
	settings_t old = d;
	old.fm_flags = 0;
	boot_audio_record(&old, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.fm_flags == FM_DEFAULT);
	settings_begin()->fm_flags = SETTINGS_FM_SET;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.fm_flags == SETTINGS_FM_SET);
	old.fm_flags = SETTINGS_FM_TONE_HOLD;	// a test build that wrote the bit without the mark: the default too
	boot_audio_record(&old, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.fm_flags == FM_DEFAULT);

	boot_audio_record(&set, PRE_P25_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.fm_flags == FM_DEFAULT);

	settings_t foreign = set;
	foreign.p25_marker = 0x11;
	boot_audio_record(&foreign, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.fm_flags == FM_DEFAULT);

	settings_t wild = set;
	wild.fm_flags = 0xFF;
	boot_audio_record(&wild, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	// The voice prompts' bits (settings_voice_flags) are known too; bits 5-6 read 0
	CHECK(s.fm_flags == (SETTINGS_FM_SET | SETTINGS_FM_TONE_HOLD | SETTINGS_FM_FLOOR_MANUAL | SETTINGS_FM_VOICE_MASK));
	CHECK(sim_flash_violations() == 0);
}

// The Experimental squelch's manual floors (bytes 468-469, minus dBm): kept with On-Manual's bit across a save; a
// record from before them (468 bytes) reads 0, not set; a value out of 60..130 reads 0
static void test_settings_sql_floor(void)
{
	settings_t d;
	settings_defaults(&d);
	CHECK(d.sql_floor[0] == 0 && d.sql_floor[1] == 0);

	settings_t set = d;
	set.fm_flags = SETTINGS_FM_SET | SETTINGS_FM_TONE_HOLD | SETTINGS_FM_FLOOR_MANUAL;
	set.sql_floor[0] = 85;
	set.sql_floor[1] = 104;
	boot_audio_record(&set, CURRENT_SETTINGS_BYTES);
	settings_t s;
	settings_read(&s);
	CHECK(s.fm_flags == set.fm_flags && s.sql_floor[0] == 85 && s.sql_floor[1] == 104);
	settings_begin()->squelch = 4;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.squelch == 4 && s.fm_flags == set.fm_flags && s.sql_floor[0] == 85 && s.sql_floor[1] == 104);

	// 0.7.0's record: On, no floors. Read as On-Auto (no Manual bit), the floors not set
	settings_t old = d;
	old.fm_flags = SETTINGS_FM_SET | SETTINGS_FM_TONE_HOLD;
	old.sql_floor[0] = 90;		// past the record: not read
	boot_audio_record(&old, PRE_SQL_FLOOR_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.fm_flags == (SETTINGS_FM_SET | SETTINGS_FM_TONE_HOLD) && s.sql_floor[0] == 0 && s.sql_floor[1] == 0);

	settings_t wild = set;
	wild.sql_floor[0] = 59;
	wild.sql_floor[1] = 131;
	boot_audio_record(&wild, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.sql_floor[0] == 0 && s.sql_floor[1] == 0);
	wild.sql_floor[0] = SETTINGS_SQL_FLOOR_LO;
	wild.sql_floor[1] = SETTINGS_SQL_FLOOR_HI;
	boot_audio_record(&wild, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.sql_floor[0] == 60 && s.sql_floor[1] == 130);
	CHECK(sim_flash_violations() == 0);
}

// The VHF reference trim (radio-features.md 6.1): an update from the single trim gives VHF the value it had, from a
// record of this firmware with the P25 block (whose two reserved bytes it takes) or one from before the block; a
// record that has its own VHF value keeps it, a value of 0 too
static void test_settings_ref_trim_vhf(void)
{
	settings_t d;
	settings_defaults(&d);
	CHECK(d.ref_trim_ppb == 0 && d.ref_trim_vhf_ppb == 0 && d.trim_flags == SETTINGS_TRIM_VHF);

	// The release before: the block's bytes 453 and 458-459 written 0, one trim
	settings_t old = d;
	old.ref_trim_ppb = -2100;
	old.trim_flags = 0;
	old.ref_trim_vhf_ppb = 0;
	boot_audio_record(&old, CURRENT_SETTINGS_BYTES);
	settings_t s;
	settings_read(&s);
	CHECK(s.ref_trim_ppb == -2100 && s.ref_trim_vhf_ppb == -2100 && s.trim_flags == SETTINGS_TRIM_VHF);
	settings_begin()->squelch = 6;	// saved: marked, so the VHF value is its own from now on
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.ref_trim_ppb == -2100 && s.ref_trim_vhf_ppb == -2100 && s.trim_flags == SETTINGS_TRIM_VHF);

	// Older still: no P25 block at all
	boot_audio_record(&old, PRE_P25_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.ref_trim_ppb == -2100 && s.ref_trim_vhf_ppb == -2100 && s.trim_flags == SETTINGS_TRIM_VHF);
	p25_block_is_default(&s);

	// Set apart: kept, 0 on VHF too (every trim_flags bit has a use now; test_settings_knob has the knob's)
	settings_t own = d;
	own.ref_trim_ppb = -2100;
	own.ref_trim_vhf_ppb = 0;
	own.trim_flags = SETTINGS_TRIM_VHF;
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.ref_trim_ppb == -2100 && s.ref_trim_vhf_ppb == 0 && s.trim_flags == SETTINGS_TRIM_VHF);
	own.ref_trim_vhf_ppb = -3000;
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.ref_trim_vhf_ppb == -3000);
	CHECK(sim_flash_violations() == 0);
}

// Hold Up/Down (Crucible; trim_flags bits 1-2): Scan in a new or older record, a choice kept with the VHF trim's bit
// and the trim kept with it, 3 read as Scan
static void test_settings_hold_updown(void)
{
	settings_t d;
	settings_defaults(&d);
	CHECK(settings_hold_updown_of(d.trim_flags) == SETTINGS_HOLD_UPDOWN_SCAN);

	settings_t old = d;	// the release before: trim_flags 0
	old.trim_flags = 0;
	boot_audio_record(&old, CURRENT_SETTINGS_BYTES);
	settings_t s;
	settings_read(&s);
	CHECK(settings_hold_updown_of(s.trim_flags) == SETTINGS_HOLD_UPDOWN_SCAN && s.trim_flags == SETTINGS_TRIM_VHF);

	settings_t own = d;
	own.ref_trim_vhf_ppb = -3000;
	own.trim_flags = SETTINGS_TRIM_VHF | (SETTINGS_HOLD_UPDOWN_NOTHING << SETTINGS_HOLD_UPDOWN_SHIFT);
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(settings_hold_updown_of(s.trim_flags) == SETTINGS_HOLD_UPDOWN_NOTHING && s.ref_trim_vhf_ppb == -3000 &&
	      (s.trim_flags & SETTINGS_TRIM_VHF));

	// Without the VHF bit: the trim taken from UHF's, the choice kept
	own.trim_flags = SETTINGS_HOLD_UPDOWN_FAST << SETTINGS_HOLD_UPDOWN_SHIFT;
	own.ref_trim_ppb = -2100;
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(settings_hold_updown_of(s.trim_flags) == SETTINGS_HOLD_UPDOWN_FAST && s.ref_trim_vhf_ppb == -2100 &&
	      (s.trim_flags & SETTINGS_TRIM_VHF));

	own.trim_flags = SETTINGS_TRIM_VHF | SETTINGS_HOLD_UPDOWN_MASK;	// 3: not a choice
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.trim_flags == SETTINGS_TRIM_VHF);
	CHECK(sim_flash_violations() == 0);
}

// Click suppress (Crucible; trim_flags bit 3, stored inverted): on in a new or older record, off kept across a load
// beside Hold Up/Down and the VHF trim's bit
static void test_settings_click_suppress(void)
{
	settings_t d;
	settings_defaults(&d);
	CHECK(!(d.trim_flags & SETTINGS_NO_CLICK_SUPPRESS));

	settings_t old = d;	// the release before: trim_flags 0
	old.trim_flags = 0;
	boot_audio_record(&old, CURRENT_SETTINGS_BYTES);
	settings_t s;
	settings_read(&s);
	CHECK(!(s.trim_flags & SETTINGS_NO_CLICK_SUPPRESS));

	settings_t own = d;
	own.trim_flags = SETTINGS_TRIM_VHF | SETTINGS_NO_CLICK_SUPPRESS | (SETTINGS_HOLD_UPDOWN_FAST << SETTINGS_HOLD_UPDOWN_SHIFT);
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK((s.trim_flags & SETTINGS_NO_CLICK_SUPPRESS) && settings_hold_updown_of(s.trim_flags) == SETTINGS_HOLD_UPDOWN_FAST &&
	      (s.trim_flags & SETTINGS_TRIM_VHF));

	// An invalid Hold Up/Down choice reads Scan without touching the switch
	own.trim_flags = SETTINGS_TRIM_VHF | SETTINGS_NO_CLICK_SUPPRESS | SETTINGS_HOLD_UPDOWN_MASK;
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.trim_flags == (SETTINGS_TRIM_VHF | SETTINGS_NO_CLICK_SUPPRESS));
	CHECK(sim_flash_violations() == 0);
}

// Speaker (Crucible; trim_flags bits 4-5, radio-features.md 4.6): none chosen in a new or older record, a set kept
// across a load beside the other bits; hal_speaker_set gives the set in force
static void test_settings_speaker(void)
{
	settings_t d;
	settings_defaults(&d);
	CHECK((d.trim_flags & SETTINGS_SPEAKER_MASK) == 0);

	settings_t own = d, s;
	own.trim_flags = SETTINGS_TRIM_VHF | SETTINGS_NO_CLICK_SUPPRESS | (SPEAKER_ALL << SETTINGS_SPEAKER_SHIFT);
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(((s.trim_flags & SETTINGS_SPEAKER_MASK) >> SETTINGS_SPEAKER_SHIFT) == SPEAKER_ALL &&
	      (s.trim_flags & SETTINGS_NO_CLICK_SUPPRESS));
	own.trim_flags = SETTINGS_TRIM_VHF | (SPEAKER_MIC << SETTINGS_SPEAKER_SHIFT) | (SETTINGS_HOLD_UPDOWN_NOTHING << SETTINGS_HOLD_UPDOWN_SHIFT);
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(((s.trim_flags & SETTINGS_SPEAKER_MASK) >> SETTINGS_SPEAKER_SHIFT) == SPEAKER_MIC &&
	      settings_hold_updown_of(s.trim_flags) == SETTINGS_HOLD_UPDOWN_NOTHING);

	static const hal_audio_t one = { .speakers = 0 }, two = { .speakers = SPEAKER_ALL },
				 mic_first = { .speakers = SPEAKER_ALL, .speaker_default = SPEAKER_MIC };
	CHECK(hal_speaker_set(NULL, SPEAKER_MIC) == SPEAKER_RADIO);	// no audio: the radio's own
	CHECK(hal_speaker_set(&one, SPEAKER_ALL) == SPEAKER_RADIO);	// one speaker: nothing to pick
	CHECK(hal_speaker_set(&two, 0) == SPEAKER_RADIO && hal_speaker_set(&two, SPEAKER_MIC) == SPEAKER_MIC);
	CHECK(hal_speaker_set(&two, SPEAKER_ALL) == SPEAKER_ALL);
	CHECK(hal_speaker_set(&mic_first, 0) == SPEAKER_MIC && hal_speaker_set(&mic_first, SPEAKER_RADIO) == SPEAKER_RADIO);
	CHECK(sim_flash_violations() == 0);
}

// The mic input starts at the board's level. Check upgrades from saved automatic and manual levels,
// including builds without the automatic loop (radio-features.md 3.6).
static void test_settings_mic_auto(void)
{
	settings_t d;
	settings_defaults(&d);
	CHECK(d.mic_input == HAL_MIC_INPUT_DEFAULT && d.mic_auto == settings_mic_auto_byte(CONFIG_MIC_AUTO, HAL_MIC_INPUT_DEFAULT));
	CHECK(settings_mic_auto_step(d.mic_auto) == HAL_MIC_INPUT_DEFAULT);
	CHECK(settings_mic_auto_step(settings_mic_auto_byte(true, HAL_MIC_INPUT_MIN)) == HAL_MIC_INPUT_MIN);
	CHECK(settings_mic_auto_step(settings_mic_auto_byte(true, HAL_MIC_INPUT_MAX)) == HAL_MIC_INPUT_MAX);
	CHECK(settings_mic_auto_step(SETTINGS_MIC_AUTO_MARK | 0x1Fu) == 0);	// past the range

	settings_t own = d, s;
#if CONFIG_MIC_AUTO
	own.mic_auto = settings_mic_auto_byte(true, -3);	// learned
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_auto == settings_mic_auto_byte(true, -3));
	own.mic_auto = settings_mic_auto_byte(false, 5);	// Off keeps its step
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_auto == settings_mic_auto_byte(false, 5));
	own.mic_auto = SETTINGS_MIC_AUTO_MARK | SETTINGS_MIC_AUTO_ON | 0x20u | 0x1Eu;	// a stray bit, step 23
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_auto == settings_mic_auto_byte(true, 0));

	// From before: the byte was written 0
	own.mic_auto = 0;
	own.mic_input = 0;
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_auto == settings_mic_auto_byte(true, HAL_MIC_INPUT_DEFAULT) && s.mic_input == 0);
	own.mic_input = -2;	// chosen by hand: stays, Auto off
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_auto == settings_mic_auto_byte(false, HAL_MIC_INPUT_DEFAULT) && s.mic_input == -2);
	boot_audio_record(&own, PRE_FM_RX_LEVEL_SETTINGS_BYTES);	// shorter: the byte isn't there
	settings_read(&s);
	CHECK(s.mic_auto == settings_mic_auto_byte(false, HAL_MIC_INPUT_DEFAULT) && s.mic_input == -2);
	own.mic_auto = settings_mic_auto_byte(true, 4);
	boot_audio_record(&own, offsetof(settings_t, mic_auto));	// the FM receive level there, this byte not
	settings_read(&s);
	CHECK(s.mic_auto == settings_mic_auto_byte(false, HAL_MIC_INPUT_DEFAULT));
	own.p25_marker = 0x55;	// another firmware's bytes: unmarked, so the rule above
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_auto == settings_mic_auto_byte(false, HAL_MIC_INPUT_DEFAULT));
#else
	own.mic_auto = settings_mic_auto_byte(true, 6);
	own.mic_input = -3;
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_input == HAL_MIC_INPUT_DEFAULT && s.mic_auto == settings_mic_auto_byte(false, HAL_MIC_INPUT_DEFAULT));

	settings_begin()->mic_input = -2;	// the step chosen in Mic test survives the next boot
	settings_end(100);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.mic_input == -2 && s.mic_auto == settings_mic_auto_byte(false, HAL_MIC_INPUT_DEFAULT));

	own.mic_auto = settings_mic_auto_byte(false, 6);
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_input == -3 && s.mic_auto == settings_mic_auto_byte(false, HAL_MIC_INPUT_DEFAULT));

	own.mic_auto = settings_mic_auto_byte(true, 6);
	boot_audio_record(&own, PRE_FM_RX_LEVEL_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_input == -3 && s.mic_auto == settings_mic_auto_byte(false, HAL_MIC_INPUT_DEFAULT));
#endif
}

// FM receive level (Crucible; offset 460, radio-features.md 4.7): none chosen in a new or older record or behind another
// firmware's P25 block, a level kept across a load; hal_fm_rx_level gives the level in force
static void fm_rx_set(int8_t db) { (void)db; }
static void test_settings_fm_rx_level(void)
{
	settings_t d;
	settings_defaults(&d);
	CHECK(d.fm_rx_level == 0);

	settings_t own = d, s;
	own.fm_rx_level = 1;	// 0 dB
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.fm_rx_level == 1 && s.p25_marker == SETTINGS_P25_MARKER);
	boot_audio_record(&own, PRE_FM_RX_LEVEL_SETTINGS_BYTES);	// a record from before: the byte isn't there
	settings_read(&s);
	CHECK(s.fm_rx_level == 0);
	own.p25_marker = 0x55;	// another firmware's bytes
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.fm_rx_level == 0);

	static const hal_radio_t none = { .fm_rx_level_max_db = 12 },
				 twelve = { .fm_rx_level_max_db = 12, .fm_rx_level_step_db = 12, .fm_rx_level_default_db = 12,
					    .fm_rx_level = fm_rx_set },
				 fine = { .fm_rx_level_max_db = 9, .fm_rx_level = fm_rx_set };
	CHECK(!hal_fm_rx_level_offered(NULL) && !hal_fm_rx_level_offered(&none) && hal_fm_rx_level_offered(&twelve));
	CHECK(hal_fm_rx_level(NULL, 6) == 0 && hal_fm_rx_level(&none, 6) == 0);	// no setting: 0 dB
	CHECK(hal_fm_rx_level(&twelve, -1) == 12 && hal_fm_rx_level(&twelve, 0) == 0 && hal_fm_rx_level(&twelve, 12) == 12);
	CHECK(hal_fm_rx_level(&twelve, 6) == 12 && hal_fm_rx_level(&twelve, 13) == 12);	// not offered: its default
	CHECK(hal_fm_rx_level_ok(&twelve, 0) && !hal_fm_rx_level_ok(&twelve, 6) && !hal_fm_rx_level_ok(&twelve, -1));
	CHECK(hal_fm_rx_level_ok(&fine, 3) && !hal_fm_rx_level_ok(&fine, 12) && hal_fm_rx_level(&fine, -1) == 0);	// no default: 0 dB
	static const hal_radio_t def6 = { .fm_rx_level_max_db = 12, .fm_rx_level_step_db = 2, .fm_rx_level_default_db = 6,
					  .fm_rx_level = fm_rx_set },
				 def_odd = { .fm_rx_level_max_db = 12, .fm_rx_level_step_db = 2, .fm_rx_level_default_db = 5,
					     .fm_rx_level = fm_rx_set };
	CHECK(hal_fm_rx_level(&def6, -1) == 6 && hal_fm_rx_level(&def6, 0) == 0 && hal_fm_rx_level(&def6, 7) == 6);
	CHECK(hal_fm_rx_level(&def_odd, -1) == 0);	// a default it doesn't offer: 0 dB
	CHECK(sim_flash_violations() == 0);
}

// Settings > Keys > Knob (Crucible; trim_flags bits 6-7) and Knob sticky (nxdn_flags bits 1-3): Channel and sticky
// off in a new record; an older record's Volume bit still reads Volume; Zone, sticky and its job kept across a load
// beside the other bits; a record without the NXDN block reads sticky off
static void test_settings_knob(void)
{
	settings_t d;
	settings_defaults(&d);
	CHECK(!(d.trim_flags & SETTINGS_KNOB_MASK) && !(d.nxdn_flags & (SETTINGS_KNOB_STICKY | SETTINGS_KNOB_JOB_MASK)));

	settings_t own = d, s;
	own.trim_flags = SETTINGS_TRIM_VHF | 0x40u | (SPEAKER_ALL << SETTINGS_SPEAKER_SHIFT);	// a 0.7 release's Volume
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK((s.trim_flags & SETTINGS_KNOB_MASK) >> SETTINGS_KNOB_SHIFT == 1 && (s.trim_flags & SETTINGS_TRIM_VHF) &&
	      ((s.trim_flags & SETTINGS_SPEAKER_MASK) >> SETTINGS_SPEAKER_SHIFT) == SPEAKER_ALL);
	own.trim_flags = SETTINGS_TRIM_VHF | (2u << SETTINGS_KNOB_SHIFT);
	own.nxdn_flags = SETTINGS_NXDN_9600 | SETTINGS_KNOB_STICKY | (2u << SETTINGS_KNOB_JOB_SHIFT);
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK((s.trim_flags & SETTINGS_KNOB_MASK) >> SETTINGS_KNOB_SHIFT == 2 && (s.trim_flags & SETTINGS_TRIM_VHF));
	CHECK(s.nxdn_flags == own.nxdn_flags);
	own.trim_flags = SETTINGS_TRIM_VHF | (3u << SETTINGS_KNOB_SHIFT);	// Talkgroup (ADR 010), in both fields
	own.nxdn_flags = SETTINGS_KNOB_STICKY | (3u << SETTINGS_KNOB_JOB_SHIFT);
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK((s.trim_flags & SETTINGS_KNOB_MASK) >> SETTINGS_KNOB_SHIFT == 3 && s.nxdn_flags == own.nxdn_flags);
	own.trim_flags = SETTINGS_TRIM_VHF;
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(!(s.trim_flags & SETTINGS_KNOB_MASK));
	// Number keys (nxdn_flags bit 4): Search in a new record and in an older one; Shortcuts kept beside the other bits,
	// and gone with the block
	CHECK(!(d.nxdn_flags & SETTINGS_HOME_KEYS) && !(s.nxdn_flags & SETTINGS_HOME_KEYS));
	// Menu style (bit 5) the same: Grid in a new record and in an older one
	CHECK(!(d.nxdn_flags & SETTINGS_MENU_LIST) && !(s.nxdn_flags & SETTINGS_MENU_LIST));
	own.nxdn_flags = SETTINGS_NXDN_9600 | SETTINGS_HOME_KEYS | SETTINGS_MENU_LIST | SETTINGS_KNOB_JOB_MASK;
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.nxdn_flags == own.nxdn_flags);
	boot_audio_record(&own, offsetof(settings_t, nxdn_marker));	// a record from before the block
	settings_read(&s);
	CHECK(!(s.nxdn_flags & (SETTINGS_HOME_KEYS | SETTINGS_MENU_LIST)));
	own.nxdn_marker = 0;		// another firmware's byte: the block's defaults, sticky off
	boot_audio_record(&own, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(!(s.nxdn_flags & (SETTINGS_KNOB_STICKY | SETTINGS_KNOB_JOB_MASK | SETTINGS_HOME_KEYS |
				  SETTINGS_MENU_LIST)));
	CHECK(sim_flash_violations() == 0);
}

// The NXDN radio default (Crucible): kept across a save; a record without the block (shorter, or another firmware's
// byte at 428) reads the defaults; a value out of range reads its default, All (0xFFFF) is kept
static void nxdn_block_is_default(const settings_t *s)
{
	CHECK(s->nxdn_marker == SETTINGS_NXDN_MARKER && s->nxdn_flags == 0 && s->nxdn_rx_ran == 0 &&
	      s->nxdn_tx_ran == SETTINGS_NXDN_TX_RAN && s->nxdn_tg == SETTINGS_NXDN_TG);
}

static void test_settings_nxdn_default(void)
{
	settings_t d;
	settings_defaults(&d);
	nxdn_block_is_default(&d);
	CHECK(d.mic_input == HAL_MIC_INPUT_DEFAULT && d.ysf_vfo == 0 && d.sat_squelch == SETTINGS_SAT_SQUELCH_OPEN);
	CHECK(d.m17_vfo == 0 && d.m17_dest[0] == '\0' && d.tx_level_m17 == 0 && d.rx_agc_m17 == 0);

	settings_t set = d;
	set.squelch = 3;
	set.nxdn_flags = SETTINGS_NXDN_9600;
	set.nxdn_rx_ran = 12;
	set.nxdn_tx_ran = 13;
	set.nxdn_tg = 4000;
	boot_audio_record(&set, CURRENT_SETTINGS_BYTES);
	settings_t s;
	settings_read(&s);
	CHECK(s.nxdn_flags == SETTINGS_NXDN_9600 && s.nxdn_rx_ran == 12 && s.nxdn_tx_ran == 13 && s.nxdn_tg == 4000);
	settings_begin()->squelch = 6;	// saved again: the block goes with it
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.squelch == 6 && s.nxdn_flags == SETTINGS_NXDN_9600 && s.nxdn_rx_ran == 12 && s.nxdn_tx_ran == 13 &&
	      s.nxdn_tg == 4000);

	// A record from before the block (the Digital AGC block its end): the defaults, the AGC block kept
	settings_t agc = set;
	agc.agc_manual = SETTINGS_AGC_RX_MANUAL;
	boot_audio_record(&agc, PRE_NXDN_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.squelch == 3 && s.agc_manual == SETTINGS_AGC_RX_MANUAL);
	nxdn_block_is_default(&s);

	// A full-length record whose byte 428 is not the marker (a later upstream field): the defaults
	settings_t foreign = set;
	foreign.nxdn_marker = 0x11;
	boot_audio_record(&foreign, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	nxdn_block_is_default(&s);

	// Marked, out of range: each value its default
	settings_t wild = set;
	wild.nxdn_flags = 0xC0;		// no bit this firmware knows
	wild.nxdn_rx_ran = 64;
	wild.nxdn_tx_ran = 200;
	wild.nxdn_tg = 65520;
	boot_audio_record(&wild, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	nxdn_block_is_default(&s);
	wild.nxdn_tg = 0;
	boot_audio_record(&wild, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.nxdn_tg == SETTINGS_NXDN_TG);

	// The VFO's YSF voice mode and deviation ride in the block: kept, an unknown bit or mode dropped
	settings_t ysf = set;
	ysf.ysf_vfo = 2u | SETTINGS_YSF_NARROW;	// V/D mode 1, Narrow
	boot_audio_record(&ysf, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.ysf_vfo == (2u | SETTINGS_YSF_NARROW) && s.nxdn_tg == 4000);
	ysf.ysf_vfo = 0xF0u | SETTINGS_YSF_VOICE;
	boot_audio_record(&ysf, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.ysf_vfo == 0);
	foreign.ysf_vfo = SETTINGS_YSF_NARROW;	// another firmware's block: DN Wide
	boot_audio_record(&foreign, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.ysf_vfo == 0);

	// Pass squelch, appended at 436: kept; past Normal, a record from before it or another firmware's reads Open
	settings_t sq = set;
	sq.sat_squelch = 4u;
	boot_audio_record(&sq, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.sat_squelch == 4u && s.nxdn_tg == 4000);
	sq.sat_squelch = SETTINGS_SAT_SQUELCH_NORMAL;
	boot_audio_record(&sq, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.sat_squelch == SETTINGS_SAT_SQUELCH_NORMAL);
	sq.sat_squelch = SETTINGS_SAT_SQUELCH_NORMAL + 1u;
	boot_audio_record(&sq, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.sat_squelch == SETTINGS_SAT_SQUELCH_OPEN);
	sq.sat_squelch = 4u;
	sq.ysf_vfo = 1u;
	boot_audio_record(&sq, PRE_SAT_SQUELCH_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.sat_squelch == SETTINGS_SAT_SQUELCH_OPEN && s.ysf_vfo == 1u && s.nxdn_tg == 4000);
	foreign.sat_squelch = 4u;
	boot_audio_record(&foreign, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.sat_squelch == SETTINGS_SAT_SQUELCH_OPEN);

	// The VFO in M17 and its levels, appended at 437: kept; an unknown bit dropped, a destination with a character out
	// of the set reads BROADCAST; a record from before them or another firmware's reads the defaults
	settings_t m = set;
	m.m17_vfo = SETTINGS_M17_HEAR_ANY | 9u;
	memcpy(m.m17_dest, "M17-M17 A", 9);
	m.tx_level_m17 = 3;
	m.rx_agc_m17 = 4;
	boot_audio_record(&m, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.m17_vfo == (SETTINGS_M17_HEAR_ANY | 9u) && memcmp(s.m17_dest, "M17-M17 A", 9) == 0);
	CHECK(s.tx_level_m17 == 3 && s.rx_agc_m17 == 4 && s.nxdn_tg == 4000);
	m.m17_vfo = 0xE0u | 2u;
	memcpy(m.m17_dest, "n1abc    ", 9);
	boot_audio_record(&m, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.m17_vfo == 2u && s.m17_dest[0] == '\0' && s.m17_dest[8] == '\0');
	boot_audio_record(&m, PRE_M17_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.m17_vfo == 0 && s.m17_dest[0] == '\0' && s.tx_level_m17 == 0 && s.rx_agc_m17 == 0 && s.nxdn_tg == 4000);
	foreign.m17_vfo = 5u;
	foreign.tx_level_m17 = 2u;
	boot_audio_record(&foreign, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.m17_vfo == 0 && s.tx_level_m17 == 0);

	// All groups is a talk group the block holds
	settings_t all = set;
	all.nxdn_tg = SETTINGS_NXDN_TG_ALL;
	boot_audio_record(&all, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.nxdn_tg == SETTINGS_NXDN_TG_ALL && s.nxdn_tx_ran == 13);
	CHECK(sim_flash_violations() == 0);
}

// Loaded and left alone: nothing is dirty and a flush writes nothing (the load's fix-ups are carried by the next save)
static void check_no_save_forced(void)
{
	settings_stats_t st;
	settings_get_stats(&st);
	CHECK(!st.dirty && st.seq == 2);
	CHECK(settings_flush());
	settings_get_stats(&st);
	CHECK(st.saves == 0 && st.seq == 2);
}

// mic_input (Crucible) moved from offset 399 to 434 when upstream took 399 for aprs_cp_freq (ADR 004). A record longer
// than upstream's 412 bytes without the NXDN block marker 0xA8 is a Crucible release's, with the Mic input at 399: it
// comes across and the APRS mark reads none yet. A record of 412 bytes or fewer (RadioFoundry's) keeps its APRS mark
// and reads Mic input 0; a record in the new layout keeps both
static void test_settings_mic_input_move(void)
{
	settings_t s;
	settings_t d;
	settings_defaults(&d);
	CHECK(d.nxdn_marker == 0xA8 && d.mic_input == HAL_MIC_INPUT_DEFAULT && d.aprs_cp_freq == 0);

	// A Crucible release with the Digital AGC block: 428 bytes, the Mic input at 399
	settings_t rel = d;
	rel.squelch = 3;
	rel.agc_manual = SETTINGS_AGC_TX_MANUAL;
	rel.aprs_cp_freq = (uint8_t)(int8_t)-3;
	boot_audio_record(&rel, PRE_NXDN_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.squelch == 3 && s.agc_manual == SETTINGS_AGC_TX_MANUAL && s.mic_input == -3 && s.aprs_cp_freq == 0);
	nxdn_block_is_default(&s);
	CHECK((int8_t)SETTINGS_FIELD(mic_input) == -3 && SETTINGS_FIELD(aprs_cp_freq) == 0);
	check_no_save_forced();
	settings_begin()->squelch = 6;	// the next save writes the new layout
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.squelch == 6 && s.mic_input == -3 && s.aprs_cp_freq == 0 && s.nxdn_marker == SETTINGS_NXDN_MARKER);
	rel.aprs_cp_freq = (uint8_t)HAL_MIC_INPUT_MAX;
	boot_audio_record(&rel, PRE_NXDN_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_input == HAL_MIC_INPUT_MAX && s.aprs_cp_freq == 0);
	rel.aprs_cp_freq = (uint8_t)(HAL_MIC_INPUT_MAX + 1);	// out of range: the board's level
	boot_audio_record(&rel, PRE_NXDN_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_input == HAL_MIC_INPUT_DEFAULT && s.aprs_cp_freq == 0);
	check_no_save_forced();

	// The 26 Nov releases: 424 bytes, no Digital AGC block, the Mic input at 399
	settings_t nov = d;
	nov.squelch = 5;
	nov.aprs_cp_freq = (uint8_t)(int8_t)-3;
	boot_audio_record(&nov, PRE_DAGC_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.squelch == 5 && s.mic_input == -3 && s.aprs_cp_freq == 0 && s.agc_manual == 0);
	nxdn_block_is_default(&s);
	check_no_save_forced();
	// 420 bytes, Mic input never set (0 at 399): Mic input 0, no APRS mark
	nov.aprs_cp_freq = 0;
	boot_audio_record(&nov, PRE_RSSI_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_input == 0 && s.aprs_cp_freq == 0);

	// Full length with the pre-release NXDN marker 0xA7: still the Mic input at 399
	settings_t pre = d;
	pre.nxdn_marker = 0xA7;
	pre.nxdn_tg = 4000;
	pre.aprs_cp_freq = (uint8_t)(int8_t)HAL_MIC_INPUT_MIN;
	pre.mic_input = 5;		// a reserved byte then: not read
	boot_audio_record(&pre, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.mic_input == HAL_MIC_INPUT_MIN && s.aprs_cp_freq == 0);
	nxdn_block_is_default(&s);

	// RadioFoundry's record (412 bytes, no Crucible blocks): the APRS mark kept, Mic input 0
	settings_t rf = d;
	rf.squelch = 4;
	rf.aprs_cp_freq = 0x5A;
	boot_audio_record(&rf, LEGACY_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.squelch == 4 && s.aprs_cp_freq == 0x5A && s.mic_input == HAL_MIC_INPUT_DEFAULT);
	check_no_save_forced();
	boot_audio_record(&rf, PRE_AES_SETTINGS_BYTES);	// shorter still
	settings_read(&s);
	CHECK(s.aprs_cp_freq == 0x5A && s.mic_input == HAL_MIC_INPUT_DEFAULT);

	// Longer than upstream's records and another firmware's bytes where the Crucible markers go (an upstream that grew
	// past 412 bytes): read as a Crucible release, byte 399 a Mic input clamped to range (0x5A is out: 0) and the APRS
	// frequency taken from the codeplug once more; the block bytes are not read
	settings_t foreign = rf;
	foreign.agc_marker = 0x11;
	foreign.nxdn_marker = 0x11;
	foreign.mic_input = 4;
	boot_audio_record(&foreign, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.aprs_cp_freq == 0 && s.mic_input == HAL_MIC_INPUT_DEFAULT && s.agc_marker == SETTINGS_AGC_MARKER);
	nxdn_block_is_default(&s);

	// The new layout: both kept, across a save too
	settings_t now = d;
	now.aprs_cp_freq = 0x5A;
	now.mic_input = HAL_MIC_INPUT_MIN;
	boot_audio_record(&now, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.aprs_cp_freq == 0x5A && s.mic_input == HAL_MIC_INPUT_MIN);
	check_no_save_forced();
	settings_begin()->squelch = 2;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.squelch == 2 && s.aprs_cp_freq == 0x5A && s.mic_input == HAL_MIC_INPUT_MIN);
	now.mic_input = HAL_MIC_INPUT_MIN - 1;	// out of range: the board's level
	boot_audio_record(&now, CURRENT_SETTINGS_BYTES);
	settings_read(&s);
	CHECK(s.aprs_cp_freq == 0x5A && s.mic_input == HAL_MIC_INPUT_DEFAULT);
	CHECK(sim_flash_violations() == 0);
}

static void test_settings_legacy_audio_tail(void)
{
	// The layout-1 tail can be any AES value, even when its bytes look like valid AGC preferences.
	static const uint32_t tail[] = { 0, 0x01050403u, 0xfedcba98u, UINT32_MAX };
	for (unsigned i = 0; i < sizeof tail / sizeof tail[0]; i++) {
		settings_t old;
		settings_defaults(&old);
		old.squelch = 4;
		old.vfo2_rx_hz = 446006250u;
		old.aes_mi_res = tail[i];
		boot_audio_record(&old, LEGACY_SETTINGS_BYTES);
		old.aes_migration = tail[i] ? SETTINGS_AES_BLOCKED : SETTINGS_AES_READY;
		check_audio_record(&old, SETTINGS_UPGRADED, 2);
		old.squelch = 5;
		settings_begin()->squelch = old.squelch;
		settings_end(1);
		CHECK(settings_flush());
		boot();
		check_audio_record(&old, SETTINGS_LOADED, 4);
		CHECK(sim_flash_violations() == 0);
	}
}

static void test_settings_incomplete_aes_tail(void)
{
	settings_t record, expected;
	settings_defaults(&record);
	expected = record;
	expected.aes_migration = SETTINGS_AES_REKEY;
	// Even zero reservation bytes and the first bytes of a READY marker must fail closed when incomplete.
	for (unsigned i = 1; i < sizeof record.aes_mi_res; i++) {
		boot_audio_record(&record, PRE_AES_SETTINGS_BYTES + i);
		check_audio_record(&expected, SETTINGS_UPGRADED, 2);
	}
	expected.aes_migration = SETTINGS_AES_BLOCKED;
	for (unsigned i = 1; i < sizeof record.aes_migration; i++) {
		boot_audio_record(&record, UNMARKED_SETTINGS_BYTES + i);
		check_audio_record(&expected, SETTINGS_UPGRADED, 2);
	}
	record.aes_migration = 0;
	CHECK(!settings_aes_recover(&record, true) && record.aes_migration == 0);
	boot_audio_record(&record, CURRENT_SETTINGS_BYTES);
	check_audio_record(&expected, SETTINGS_LOADED, 2);
	record.aes_migration = SETTINGS_AES_BLOCKED;
	record.rx_agc[0] = 5;
	boot_audio_record(&record, CURRENT_SETTINGS_BYTES);
	check_audio_record(&record, SETTINGS_LOADED, 2);
}

static void test_settings_aes_rekey_only(void)
{
	settings_t old;
	settings_defaults(&old);
	old.aes_mi_res = 0xfedcba98u;
	boot_audio_record(&old, PRE_AES_SETTINGS_BYTES + 3);
	old.aes_mi_res = 0x00dcba98u;
	old.aes_migration = SETTINGS_AES_REKEY;
	check_audio_record(&old, SETTINGS_UPGRADED, 2);
	CHECK(!settings_aes_recover(settings_begin(), true));
	settings_end(1);
	check_audio_record(&old, SETTINGS_UPGRADED, 2);
	old.squelch = 5;
	settings_begin()->squelch = old.squelch;
	settings_end(2);
	CHECK(settings_flush());
	boot();
	check_audio_record(&old, SETTINGS_LOADED, 4);
	CHECK(!settings_aes_recover(settings_begin(), true));
	settings_end(3);
	check_audio_record(&old, SETTINGS_LOADED, 4);
	CHECK(settings_aes_recover(settings_begin(), false));
	settings_end(4);
	CHECK(settings_flush());
	boot();
	old.aes_mi_res = 0;
	old.aes_migration = SETTINGS_AES_READY;
	check_audio_record(&old, SETTINGS_LOADED, 6);
}

static void test_settings_aes_recovery_cut(void)
{
	settings_t old;
	settings_defaults(&old);
	old.squelch = 4;
	old.vfo2_rx_hz = 446006250u;
	old.aes_mi_res = 0x01050403u;
	boot_audio_record(&old, LEGACY_SETTINGS_BYTES);
	old.aes_migration = SETTINGS_AES_BLOCKED;
	check_audio_record(&old, SETTINGS_UPGRADED, 2);

	settings_t *w = settings_begin();
	w->squelch = 5;
	w->vfo2_rx_hz = 446012500u;
	CHECK(settings_aes_recover(w, true));
	settings_end(1);
	CHECK(!settings_u32_is_saved(offsetof(settings_t, aes_migration), SETTINGS_AES_READY));
	// Page 1 is committed, and page 0 has its header, payload and CRC. Cut at page 0's commit word.
	sim_flash_cut_after(CURRENT_SETTINGS_BYTES + 2u * STORAGE_SLOT_HDR + 12u);
	CHECK(!settings_flush() && sim_flash_is_cut());
	const uint8_t *page1 = &sim_flash_data[map.settings_addr + 2u * STORAGE_SLOT_SIZE];
	const uint8_t *page0 = page1 + STORAGE_SLOT_SIZE;
	const uint32_t committed = 0, erased = UINT32_MAX;
	CHECK(storage_slot_check(page1) == STORAGE_SLOT_VALID);
	CHECK(memcmp(page1 + STORAGE_SLOT_COMMIT, &committed, sizeof committed) == 0);
	CHECK(memcmp(page0, "OSET", 4) == 0);
	CHECK(memcmp(page0 + STORAGE_SLOT_COMMIT, &erased, sizeof erased) == 0);
	boot();
	check_audio_record(&old, SETTINGS_UPGRADED, 2);

	old.squelch = 5;
	old.vfo2_rx_hz = 446012500u;
	w = settings_begin();
	w->squelch = old.squelch;
	w->vfo2_rx_hz = old.vfo2_rx_hz;
	CHECK(settings_aes_recover(w, true));
	settings_end(2);
	CHECK(settings_flush());
	CHECK(settings_u32_is_saved(offsetof(settings_t, aes_migration), SETTINGS_AES_READY));
	boot();
	old.aes_migration = SETTINGS_AES_READY;
	check_audio_record(&old, SETTINGS_LOADED, 5);
	CHECK(sim_flash_violations() == 0);
}

static void test_settings_aes_recovery_clear(void)
{
	settings_t old;
	settings_defaults(&old);
	old.vfo2_rx_hz = 446006250u;
	old.aes_mi_res = UINT32_MAX;
	boot_audio_record(&old, LEGACY_SETTINGS_BYTES);
	old.aes_migration = SETTINGS_AES_BLOCKED;
	check_audio_record(&old, SETTINGS_UPGRADED, 2);
	CHECK(settings_aes_recover(settings_begin(), false));
	settings_end(1);
	CHECK(settings_flush());
	boot();
	old.aes_mi_res = 0;
	old.aes_migration = SETTINGS_AES_READY;
	check_audio_record(&old, SETTINGS_LOADED, 4);
}

#if CONFIG_PA_LEVEL_GUIDE
static void test_pa_presets(void)
{
	const uint32_t uhf = 446000000u, vhf = 146000000u;
	settings_pa_profile_t a = { .hz = uhf, .drive = { 650 } };
	settings_pa_profile_t b = { .hz = vhf, .drive = { 980 } };
	settings_pa_profile_t c = { .hz = 433000000u, .drive = { 625 } };
	settings_pa_profile_t d = { .hz = 435000000u, .drive = { 605 } };

	sim_flash_create(FLASH_SIZE, &map);
	boot();
	const uint16_t empty[SETTINGS_PA_LEVELS] = {0};
	settings_t *w = settings_begin();
	w->vfo_memory[0] = (radio_vfo_memory_t){ .mode = RADIO_MODE_M17 + 1u, .air.m17 = { .can = 5 } };
	w->vfo_memory[1] = (radio_vfo_memory_t){ .mode = RADIO_MODE_NXDN + 1u, .air.nxdn = { .settings.tx_ran = 8 } };
	settings_end(1);
	CHECK(settings_pa_store(&a, empty, 1));
	CHECK(settings_pa_store(&b, empty, 2));
	CHECK(settings_pa_store(&c, empty, 3));
	CHECK(!settings_pa_store(&d, empty, 4));
	CHECK(settings_pa_drive(uhf, 0) == 650 && settings_pa_drive(uhf, 1) == 0);
	CHECK(settings_pa_drive(vhf, 0) == 980);
	boot();
	CHECK(settings_pa_drive(uhf, 0) == 650 && settings_pa_drive(uhf, 1) == 0);
	CHECK(settings_pa_drive(vhf, 0) == 980 && settings_pa_drive(c.hz, 0) == 625);
	settings_t restored;
	settings_read(&restored);
	CHECK(restored.vfo_memory[0].air.m17.can == 5 && restored.vfo_memory[1].air.nxdn.settings.tx_ran == 8);
	settings_stats_t st;
	settings_get_stats(&st);
	const uint8_t *legacy = sim_flash_data + map.settings_addr + st.sector * STORAGE_SECTOR +
		(st.slot - 2u) * STORAGE_SLOT_SIZE;
	CHECK(st.slot >= 2 && legacy[9] >> 4 == 2 && legacy[10] == 40 && legacy[11] == 0);
	settings_pa_profile_t clear = { .hz = uhf };
	CHECK(!settings_pa_store(&clear, empty, 5));
	sim_flash_cut_after(30);
	CHECK(!settings_pa_store(&clear, a.drive, 5));
	CHECK(settings_pa_drive(uhf, 0) == 650);
	boot();
	CHECK(settings_pa_drive(uhf, 0) == 650);
	CHECK(settings_pa_store(&clear, a.drive, 6));
	CHECK(settings_pa_store(&d, empty, 7));
	boot();
	CHECK(settings_pa_drive(uhf, 0) == 0 && settings_pa_drive(d.hz, 0) == 605);
	CHECK(settings_pa_drive(vhf, 0) == 980);

	settings_pa_profile_t slots[SETTINGS_PA_PROFILES];
	CHECK(settings_pa_slots(slots));
	CHECK(slots[0].hz == d.hz && slots[1].hz == b.hz && slots[2].hz == c.hz);
	CHECK(!settings_pa_store_slot(SETTINGS_PA_PROFILES, &a, &d, 8));
	CHECK(!settings_pa_store_slot(0, &b, &d, 8));  // duplicate frequency, even with a valid prior value
	CHECK(!settings_pa_store_slot(0, &a, &b, 8));  // stale selection
	CHECK(!settings_pa_store_slot(0, &clear, &d, 8)); // clearing must name the selected frequency
	sim_flash_cut_after(30);
	CHECK(!settings_pa_store_slot(0, &a, &d, 8));
	CHECK(settings_pa_slots(slots) && slots[0].hz == d.hz);
	boot();
	CHECK(settings_pa_slots(slots) && slots[0].hz == d.hz);
	CHECK(settings_pa_store_slot(0, &a, &d, 9)); // replace atomically while all slots are full
	CHECK(!settings_pa_store_slot(0, &a, &d, 9)); // a second copy of the write is stale
	boot();
	CHECK(settings_pa_slots(slots) && slots[0].hz == a.hz && slots[0].drive[0] == 650);
	CHECK(slots[1].hz == b.hz && slots[1].drive[0] == 980 && slots[2].hz == c.hz && slots[2].drive[0] == 625);
	CHECK(settings_pa_store_slot(0, &d, &a, 10)); // restore the exact previous frequency and drives
	boot();
	CHECK(settings_pa_slots(slots) && slots[0].hz == d.hz && slots[0].drive[0] == 605);
	settings_read(&restored);
	CHECK(restored.vfo_memory[0].air.m17.can == 5 && restored.vfo_memory[1].air.nxdn.settings.tx_ran == 8);
}
#endif

static void test_lcd_clock_choice(void)
{
	settings_t s;
	sim_flash_create(FLASH_SIZE, &map);
	boot();
	settings_read(&s);
	CHECK(!settings_lcd_clock_slow(&s));
	settings_t *w = settings_begin();
	w->net_flags |= SETTINGS_NET_LCD_CLOCK_SLOW;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(settings_lcd_clock_slow(&s));
	// The Debug Link USB network operation changes only its two network bits.
	w = settings_begin();
	settings_usb_net_update(w, 7u, 0x010aa8c0u, true);
	settings_end(2);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(settings_lcd_clock_slow(&s));
	CHECK(s.usb_mode == 1 && s.net_link_ip == 0x010aa8c0u);
	CHECK((s.net_flags & SETTINGS_NET_USB_MASK) == SETTINGS_NET_USB_MASK);
	w = settings_begin();
	settings_usb_net_update(w, 0, 0, true);
	settings_end(3);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(settings_lcd_clock_slow(&s));
	CHECK(s.usb_mode == 0 && s.net_link_ip == 0 && !(s.net_flags & SETTINGS_NET_USB_MASK));
	settings_usb_net_update(&s, 7u, 1u, false);
	CHECK(s.usb_mode == 1 && s.net_link_ip == 1u && s.net_flags == SETTINGS_NET_LCD_CLOCK_SLOW);
	// A stray or future clock code must use the 18 MHz default.
	w = settings_begin();
	w->net_flags |= 0x10u;
	settings_end(4);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(!settings_lcd_clock_slow(&s));
	settings_defaults(&s);
	CHECK(!settings_lcd_clock_slow(&s));
	sim_flash_free();
}

int main(void)
{
	#if CONFIG_PA_LEVEL_GUIDE
	test_pa_presets();
	#endif
	test_lcd_clock_choice();
	test_p25_rx_smoothing_upgrade();
	test_settings_scan_display();
	test_journal_basic();
	test_journal_cuts();
	test_settings_basic();
	test_settings_receive_agc();
	test_settings_digital_agc();
	test_settings_tx_level_1db();
	test_settings_fw_build();
	test_settings_nxdn_default();
	test_settings_p25_default();
	test_settings_mdc();
	test_settings_fm_flags();
	test_settings_sql_floor();
	test_settings_ref_trim_vhf();
	test_settings_hold_updown();
	test_settings_click_suppress();
	test_settings_speaker();
	test_settings_fm_rx_level();
	test_settings_voice();
	test_settings_mic_auto();
	test_settings_knob();
	test_settings_mic_input_move();
	test_settings_legacy_audio_tail();
	test_settings_incomplete_aes_tail();
	test_settings_aes_rekey_only();
	test_settings_aes_recovery_cut();
	test_settings_aes_recovery_clear();
	test_settings_wear();
	test_settings_cuts();
	test_settings_versions();
	test_foreign();
	test_hold_claim();
	test_native_and_jobs();
	test_settings_layout();
	test_crash_bits();
	test_read_field();
	test_sound_flags();
	test_map_end();
	test_map_for();
	test_settings_pages();
	test_copied_vfo_pages();
	test_settings_gateway_upgrade();
	test_settings_power_levels();
	test_settings_radio_defaults();
	test_settings_caller_lookup();
	test_settings_bad_records();
	test_settings_worn_sector();
	test_write_across_sectors();
	sim_flash_free();
	printf("# %s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
	return failures ? 1 : 0;
}
