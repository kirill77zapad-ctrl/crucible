// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Crucible's audio defaults after a firmware change (CONFIG_AUDIO_AGC_ON_UPDATE; docs/crucible/adr/003-digital-agc.md,
// revision 1), through settings_init on a simulated NOR flash. Built with the switch on and RFOUNDRY_GIT_ID
// 0x12abcdef: fresh settings start with the three switches On and are saved with the build; the same build keeps a
// user's Off; a record last started by another build has them set On again; a build without a commit changes nothing
#include <stdio.h>
#include <string.h>
#include "storage/storage.h"
#include "settings/settings.h"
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
const board_t board = { .name = "test", .flash = &sim_flash, .power_count = 5 };

#define ALL_ON(s)	(((s).accent & SETTINGS_AUDIO_AGC) && ((s).agc_manual & (SETTINGS_AGC_RX_MANUAL | SETTINGS_AGC_TX_MANUAL)) == 0)
#define ALL_OFF(s)	(!((s).accent & SETTINGS_AUDIO_AGC) && \
			 ((s).agc_manual & (SETTINGS_AGC_RX_MANUAL | SETTINGS_AGC_TX_MANUAL)) == (SETTINGS_AGC_RX_MANUAL | SETTINGS_AGC_TX_MANUAL))
#define BUILT(s)	((s).fw_build[0] == 0xef && (s).fw_build[1] == 0xcd && (s).fw_build[2] == 0xab)

static void boot(void)
{
	sim_flash_power_on();
	CHECK(storage_init());
	settings_init();
}

#if CONFIG_AUDIO_AGC_ON_UPDATE
// The user turns all three Off and the record is saved
static void user_turns_off(void)
{
	settings_t *s = settings_begin();
	s->accent &= (uint8_t)~SETTINGS_AUDIO_AGC;
	s->agc_manual |= SETTINGS_AGC_RX_MANUAL | SETTINGS_AGC_TX_MANUAL;
	s->squelch = 4;
	settings_end(1);
	CHECK(settings_flush());
}
#endif

// What the record holds in ysf_vfo, stored as it is and started on
static bool ysf_pos_at_start(uint8_t ysf_vfo, uint8_t fw0)
{
	settings_t s, *w = settings_begin();
	w->ysf_vfo = ysf_vfo;
	w->fw_build[0] = fw0;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK((s.ysf_vfo & 7u) == (ysf_vfo & 7u) && BUILT(s));
	CHECK(settings_ysf_position(&s) || (s.ysf_vfo & SETTINGS_YSF_POSITION) == 0);
	return settings_ysf_position(&s);
}

// Our position in YSF calls (ysf.md 4.5): Off in new settings, kept by the same build, Off after any other, and no
// value of its byte but its own turns it on, nor the APRS mute next to the DMR switch
static void test_ysf_position(void)
{
	settings_t s, *w;

	sim_flash_create(FLASH_SIZE, &map);
	boot();
	settings_read(&s);
	CHECK(!settings_ysf_position(&s));
	settings_defaults(&s);
	CHECK(!settings_ysf_position(&s));	// what a factory reset stores
	settings_ysf_position_set(&s, true);
	s.ysf_vfo |= 6u;
	CHECK(settings_ysf_position(&s) && s.ysf_vfo == (SETTINGS_YSF_POSITION_ON | 6u));
	CHECK(ysf_pos_at_start(s.ysf_vfo, 0xef));
	CHECK(ysf_pos_at_start(s.ysf_vfo, 0xef));
	w = settings_begin();
	w->aprs_flags2 = 0xFF;
	settings_end(1);
	CHECK(!ysf_pos_at_start(s.ysf_vfo, 0x01));	// another build was the last to start
	settings_stats_t st;
	settings_get_stats(&st);
	CHECK(st.dirty);			// and it is saved so
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(!settings_ysf_position(&s) && s.aprs_flags2 == 0xFF);
	w = settings_begin();
	settings_ysf_position_set(w, true);
	w->nxdn_marker = 0;			// another firmware's record
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(!settings_ysf_position(&s));
	for (unsigned b = 0; b < 32; b++)
		CHECK(ysf_pos_at_start((uint8_t)(b << 3 | 5u), 0xef) == (b << 3 == SETTINGS_YSF_POSITION_ON));
	// A build without a commit can't tell an update: Off
	settings_defaults(&s);
	settings_ysf_position_set(&s, true);
	CHECK(!settings_fw_build_check(&s, 0) && !settings_ysf_position(&s));
}

int main(void)
{
#if CONFIG_AUDIO_AGC_ON_UPDATE
	settings_t s;
	settings_stats_t st;

	// Fresh settings: the defaults have Mic AGC Off and no build, so the first start sets the three On and saves
	sim_flash_create(FLASH_SIZE, &map);
	boot();
	settings_read(&s);
	CHECK(ALL_ON(s) && BUILT(s));
	settings_get_stats(&st);
	CHECK(st.dirty);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(ALL_ON(s) && BUILT(s));
	settings_get_stats(&st);
	CHECK(!st.dirty);	// the same build again: nothing to save

	// The same build: the user's Off stays, across starts
	user_turns_off();
	boot();
	settings_read(&s);
	CHECK(ALL_OFF(s) && s.squelch == 4 && BUILT(s));
	boot();
	settings_read(&s);
	CHECK(ALL_OFF(s));

	// A record last started by another build (an update): On again, the other settings kept
	settings_t *w = settings_begin();
	w->fw_build[0] = 0x01;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(ALL_ON(s) && s.squelch == 4 && BUILT(s));
	CHECK(settings_flush());
	user_turns_off();	// and the user can turn them Off once more
	boot();
	settings_read(&s);
	CHECK(ALL_OFF(s));

	// DMR basic privacy (ADR 009 6): kept across a restart of the same build, off once after an update
	w = settings_begin();
	w->privacy_active = 1;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.privacy_active == 1);
	w = settings_begin();
	w->fw_build[0] = 0x01;
	settings_end(1);
	CHECK(settings_flush());
	boot();
	settings_read(&s);
	CHECK(s.privacy_active == 0 && BUILT(s));

#endif
	test_ysf_position();
	CHECK(sim_flash_violations() == 0);
	sim_flash_free();
	printf("# %s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
	return failures ? 1 : 0;
}
