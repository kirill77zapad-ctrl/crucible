// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// Side key assignment (core/input/keyassign.c, docs/spec/ui.md 3.1): the quick-key slots with and without our marker,
// what each slot may hold, and the key map built from them, run through the gesture engine
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "input/keyassign.h"
#include "input/input_engine.h"
#include "input/input_forward.h"

static unsigned ptt_downs, ptt_ups, burst_downs, burst_ups;
void radio_req_ptt(bool down) { if (down) ptt_downs++; else ptt_ups++; }
void radio_req_monitor(bool down) { (void)down; }
void radio_req_monitor_held_up(void) {}
void radio_req_tone_burst_key(bool down) { if (down) burst_downs++; else burst_ups++; }

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

enum { K_OK, K_SK1, K_SK2, K_TOP, K_PTT };

// Side keys as on a typical handheld: SK1 monitor (held), SK2 talk target / scan, top power / emergency
static const keymap_entry_t base[] = {
	{ K_OK, ACT_SELECT, ACT_SELECT, false, false, 0 },
	{ K_SK1, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
	{ K_SK2, ACT_TALK_TARGET, ACT_USER_2, false, false, 0 },
	{ K_TOP, ACT_USER_3, ACT_EMERGENCY, false, false, 0 },
	{ K_PTT, ACT_PTT, ACT_PTT, true, false, 0 },
};
#define N	(sizeof(base) / sizeof(base[0]))
static const uint8_t side[] = { K_SK1, K_SK2, K_TOP };

static keymap_entry_t map[N];

static const keymap_entry_t *entry(uint8_t bit)
{
	for (unsigned i = 0; i < N; i++) {
		if (map[i].bit == bit) {
			return &map[i];
		}
	}
	return NULL;
}

static void test_marker(void)
{
	uint16_t s[KEYASSIGN_SLOTS];
	// Another firmware's slots (no marker): every key as the board has it
	for (unsigned i = 0; i < KEYASSIGN_SLOTS; i++) {
		s[i] = (uint16_t)(0x0100u + i);
	}
	s[1] = KEYFN_POWER;
	CHECK(keyassign_get(s, 0, false) == KEYFN_DEFAULT);
	keyassign_build(base, N, side, 3, s, map);
	CHECK(memcmp(map, base, sizeof(map)) == 0);
	// The first change writes the marker and clears the foreign slots
	keyassign_set(s, 1, true, KEYFN_SCAN);
	CHECK(s[0] == KEYASSIGN_MARKER && s[2] == (uint16_t)(KEYFN_SCAN << 8));
	for (unsigned i = 1; i < KEYASSIGN_SLOTS; i++) {
		CHECK(i == 2 || s[i] == 0);
	}
	CHECK(keyassign_get(s, 1, true) == KEYFN_SCAN && keyassign_get(s, 0, false) == KEYFN_DEFAULT);
	// An unknown value reads as the default; a role past the last one is ignored
	s[1] = 999;
	CHECK(keyassign_get(s, 0, false) == KEYFN_DEFAULT);
	keyassign_set(s, KEYASSIGN_ROLES, false, KEYFN_POWER);
	CHECK(s[7] == 0 && keyassign_get(s, KEYASSIGN_ROLES, false) == KEYFN_DEFAULT);
}

static void test_layouts(void)
{
	uint16_t s[KEYASSIGN_SLOTS] = { KEYASSIGN_MARKER_V1, KEYFN_POWER, KEYFN_ZONE_UP, 0, 0, KEYFN_SCAN, 0 };
	// Layout 1 (three roles, a slot per press and per hold) reads as is
	CHECK(keyassign_get(s, 0, false) == KEYFN_POWER && keyassign_get(s, 0, true) == KEYFN_ZONE_UP);
	CHECK(keyassign_get(s, 2, false) == KEYFN_SCAN && keyassign_get(s, 3, false) == KEYFN_DEFAULT);
	// The first change converts it to layout 2 and keeps what was set
	keyassign_set(s, 8, true, KEYFN_ZONE_UP);
	CHECK(s[0] == KEYASSIGN_MARKER);
	CHECK(keyassign_get(s, 0, false) == KEYFN_POWER && keyassign_get(s, 0, true) == KEYFN_ZONE_UP);
	CHECK(keyassign_get(s, 2, false) == KEYFN_SCAN && keyassign_get(s, 1, false) == KEYFN_DEFAULT);
	CHECK(keyassign_get(s, 8, true) == KEYFN_ZONE_UP && keyassign_get(s, 8, false) == KEYFN_DEFAULT);
	// Every role has its own slot: press and hold don't disturb each other or a neighbor
	for (uint8_t r = 0; r < KEYASSIGN_ROLES; r++) {
		keyassign_set(s, r, false, KEYFN_SCAN);
		keyassign_set(s, r, true, KEYFN_POWER);
	}
	keyassign_set(s, 4, false, KEYFN_DEFAULT);
	for (uint8_t r = 0; r < KEYASSIGN_ROLES; r++) {
		CHECK(keyassign_get(s, r, false) == (r == 4 ? KEYFN_DEFAULT : KEYFN_SCAN));
		CHECK(keyassign_get(s, r, true) == KEYFN_POWER);
	}
}

static void test_allowed(void)
{
	uint16_t s[KEYASSIGN_SLOTS] = { 0 };
	CHECK(keyassign_allowed(KEYFN_MONITOR, false) && !keyassign_allowed(KEYFN_MONITOR, true));
	CHECK(!keyassign_allowed(KEYFN_EMERGENCY, false) && keyassign_allowed(KEYFN_EMERGENCY, true));
	CHECK(KEYFN_TONE_BURST == 18);
	CHECK(keyassign_allowed(KEYFN_TONE_BURST, false) && !keyassign_allowed(KEYFN_TONE_BURST, true));
	CHECK(!keyassign_allowed(KEYFN_COUNT, false));
	// Emergency on a press would go off by accident; monitor on a long press can't be held
	keyassign_set(s, 0, false, KEYFN_EMERGENCY);
	keyassign_set(s, 0, true, KEYFN_MONITOR);
	CHECK(s[1] == KEYFN_DEFAULT && s[2] == KEYFN_DEFAULT);
	s[1] = KEYFN_EMERGENCY;			// written by a tool: still refused
	CHECK(keyassign_get(s, 0, false) == KEYFN_DEFAULT);
}

static void test_build(void)
{
	uint16_t s[KEYASSIGN_SLOTS] = { 0 };
	// SK1 (a monitor key) gets a press: no longer held, its long press is nothing until set
	keyassign_set(s, 0, false, KEYFN_POWER);
	keyassign_build(base, N, side, 3, s, map);
	CHECK(!entry(K_SK1)->raw_edges && entry(K_SK1)->short_action == ACT_POWER &&
	      entry(K_SK1)->long_action == ACT_NONE);
	keyassign_set(s, 0, true, KEYFN_ZONE_UP);
	keyassign_build(base, N, side, 3, s, map);
	CHECK(entry(K_SK1)->long_action == ACT_ZONE_UP);
	// The monitor's hold ignores a long press set for it
	keyassign_set(s, 0, false, KEYFN_DEFAULT);
	keyassign_build(base, N, side, 3, s, map);
	CHECK(entry(K_SK1)->raw_edges && entry(K_SK1)->short_action == ACT_MONITOR);
	// SK2: only the long press changes, its press stays the board's
	keyassign_set(s, 1, true, KEYFN_ZONE_DOWN);
	keyassign_build(base, N, side, 3, s, map);
	CHECK(entry(K_SK2)->short_action == ACT_TALK_TARGET && entry(K_SK2)->long_action == ACT_ZONE_DOWN);
	// The top key becomes a monitor key; its long press goes with it
	keyassign_set(s, 2, false, KEYFN_MONITOR);
	keyassign_build(base, N, side, 3, s, map);
	CHECK(entry(K_TOP)->raw_edges && entry(K_TOP)->short_action == ACT_MONITOR &&
	      entry(K_TOP)->long_action == ACT_MONITOR);
	// Nothing: the key is silent
	keyassign_set(s, 2, false, KEYFN_NONE);
	keyassign_set(s, 2, true, KEYFN_NONE);
	keyassign_build(base, N, side, 3, s, map);
	CHECK(!entry(K_TOP)->raw_edges && entry(K_TOP)->short_action == ACT_NONE &&
	      entry(K_TOP)->long_action == ACT_NONE);
	// A board with two side keys: the top key's slots don't touch anything
	keyassign_build(base, N, side, 2, s, map);
	CHECK(memcmp(entry(K_TOP), &base[3], sizeof(base[3])) == 0);
	// The other keys are never changed
	CHECK(memcmp(entry(K_OK), &base[0], sizeof(base[0])) == 0 && memcmp(entry(K_PTT), &base[4], sizeof(base[4])) == 0);
}

// The functions of side key actions 11 (hear all, monitor latch, key lock, call back, home zone)
static void test_toggles(void)
{
	static const struct { uint8_t fn; uint8_t value; uint8_t action; } t[] = {
		{ KEYFN_KEY_LOCK, 11, ACT_LOCK }, { KEYFN_CALL_BACK, 12, ACT_CALL_BACK }, { KEYFN_HOME_ZONE, 13, ACT_HOME_ZONE },
		{ KEYFN_COPY_VFO, 14, ACT_COPY_VFO }, { KEYFN_DUAL_WATCH, 15, ACT_DUAL_WATCH }, { KEYFN_AB, 16, ACT_AB },
		{ KEYFN_VFO_TOGGLE, 17, ACT_VFO_TOGGLE }, { KEYFN_TALK_LABEL, 19, ACT_TALK_LABEL },
		{ KEYFN_SCAN_SKIP, 20, ACT_SCAN_SKIP }, { KEYFN_MONITOR_TOGGLE, 21, ACT_MONITOR_TOGGLE },
		{ KEYFN_BACK, 22, ACT_BACK }, { KEYFN_KNOB_ZONE, 24, ACT_KNOB_ZONE },
		{ KEYFN_SELECTOR_TOGGLE, 25, ACT_SELECTOR_TOGGLE },
#if CONFIG_REPEATER_OPERATION
		{ KEYFN_TALKAROUND, 31, ACT_TALKAROUND },
		{ KEYFN_REPEATER_REVERSE, 32, ACT_REPEATER_REVERSE },
#endif
#if CONFIG_SATELLITE_TLE
		{ KEYFN_SATELLITE, 26, ACT_SATELLITE },
#endif
		{ KEYFN_SPLIT, 36, ACT_SPLIT },
#if CONFIG_YSF
		{ KEYFN_YSF_DGID_UP, 37, ACT_YSF_DGID_UP }, { KEYFN_YSF_DGID_DOWN, 38, ACT_YSF_DGID_DOWN },
#endif
	};
	// Stored in the codeplug's slots: append only, so every value that shipped keeps its number
	CHECK(KEYFN_DEFAULT == 0 && KEYFN_NONE == 1 && KEYFN_MONITOR == 2 && KEYFN_TALK_TARGET == 3 &&
	      KEYFN_POWER == 4 && KEYFN_ZONE_UP == 5 && KEYFN_ZONE_DOWN == 6 && KEYFN_SCAN == 7 && KEYFN_EMERGENCY == 8);
	CHECK(KEYFN_HEAR_ALL == 9 && KEYFN_MONITOR_LATCH == 10 && KEYFN_SCAN_SKIP == 20 && KEYFN_MONITOR_TOGGLE == 21 &&
	      KEYFN_BACK == 22 && KEYFN_YSF_ROOMS == 23 && KEYFN_KNOB_ZONE == 24 &&
	      KEYFN_SELECTOR_TOGGLE == 25 && KEYFN_SATELLITE == 26 && KEYFN_QUICK == 27 && KEYFN_OK == 28 &&
	      KEYFN_TG_NEXT == 29 && KEYFN_TG_PREV == 30 && KEYFN_TALKAROUND == 31 &&
	      KEYFN_REPEATER_REVERSE == 32 && KEYFN_SAY_AGAIN == 33 && KEYFN_SAY_STATUS == 34 &&
	      KEYFN_MONITOR_HOLD == 35 && KEYFN_SPLIT == 36 && KEYFN_YSF_DGID_UP == 37 &&
	      KEYFN_YSF_DGID_DOWN == 38 && KEYFN_LCD_REDRAW == 39 && KEYFN_LCD_RESET == 40 && KEYFN_COUNT == 41);
	// Released numbers first (0.9.x: Talkaround, Repeater reverse), then 0.11.0's, then RadioFoundry's Talkaround/Rev
	CHECK(ACT_TG_PREV == 54 && ACT_TALKAROUND == 55 && ACT_REPEATER_REVERSE == 56 && ACT_SAY_AGAIN == 57 &&
	      ACT_SAY_STATUS == 58 && ACT_MONITOR_HOLD == 59 && ACT_SPLIT == 60 && ACT_YSF_DGID_UP == 61 &&
	      ACT_YSF_DGID_DOWN == 62 && ACT_LCD_REDRAW == 63 && ACT_LCD_RESET == 64);
	CHECK(!keyassign_allowed(KEYFN_LCD_REDRAW, false) && !keyassign_allowed(KEYFN_LCD_REDRAW, true));
	CHECK(keyassign_action(KEYFN_LCD_REDRAW) == ACT_NONE);
	uint16_t legacy_lcd[KEYASSIGN_SLOTS] = { KEYASSIGN_MARKER, (uint16_t)(39u | (40u << 8)) };
	CHECK(keyassign_get(legacy_lcd, 0, false) == KEYFN_DEFAULT);
	CHECK(keyassign_get(legacy_lcd, 0, true) == KEYFN_LCD_RESET || !CONFIG_LCD_CLOCK);
	keyassign_set(legacy_lcd, 1, false, KEYFN_LCD_REDRAW);
	CHECK(legacy_lcd[1] == (uint16_t)(39u | (40u << 8)) && legacy_lcd[2] == KEYFN_DEFAULT);
	// DG-ID up / down: refused in a build without YSF, so a codeplug can't give a key that does nothing
	CHECK(CONFIG_YSF || (!keyassign_allowed(KEYFN_YSF_DGID_UP, false) && !keyassign_allowed(KEYFN_YSF_DGID_DOWN, true)));
#if !CONFIG_REPEATER_OPERATION
	CHECK(!keyassign_allowed(KEYFN_TALKAROUND, false) && !keyassign_home_allowed(KEYFN_REPEATER_REVERSE, true));
#endif
	// Voice prompts' keys: refused in a build without them (this one), so a codeplug can't give a key that does nothing
	CHECK(CONFIG_VOICE_PROMPTS || (!keyassign_allowed(KEYFN_SAY_AGAIN, false) && !keyassign_allowed(KEYFN_SAY_STATUS, true)));
	for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
		uint16_t s[KEYASSIGN_SLOTS] = { 0 };
		CHECK(t[i].fn == t[i].value);
		// Allowed in a press and in a long press (only monitor is press only, only emergency long only)
		CHECK(keyassign_allowed(t[i].fn, false) && keyassign_allowed(t[i].fn, true));
		for (uint8_t role = 0; role < KEYASSIGN_ROLES; role++) {
			keyassign_set(s, role, false, t[i].fn);
			keyassign_set(s, role, true, t[i].fn);
			CHECK(keyassign_get(s, role, false) == t[i].fn && keyassign_get(s, role, true) == t[i].fn);
		}
		keyassign_build(base, N, side, 3, s, map);
		// Each role's key sends the function's own action on both gestures, and is not held, so a long press exists
		for (uint8_t role = 0; role < 3; role++) {
			const keymap_entry_t *m = entry(side[role]);
			CHECK(m->short_action == t[i].action && m->long_action == t[i].action && !m->raw_edges &&
			      !m->repeat);
		}
	}
#if !CONFIG_SATELLITE_TLE
	// Satellite in a build without tracking: not offered, and a CPS's stored value reads as the default
	CHECK(!keyassign_allowed(KEYFN_SATELLITE, false) && !keyassign_allowed(KEYFN_SATELLITE, true));
	CHECK(keyassign_action(KEYFN_SATELLITE) == ACT_NONE);
	uint16_t sat[KEYASSIGN_SLOTS] = { KEYASSIGN_MARKER, (uint16_t)(KEYFN_SATELLITE | (KEYFN_SATELLITE << 8)) };
	CHECK(keyassign_get(sat, 0, false) == KEYFN_DEFAULT && keyassign_get(sat, 0, true) == KEYFN_DEFAULT);
#endif
	// A value one past the last is not a function: it reads as the default
	uint16_t s[KEYASSIGN_SLOTS] = { KEYASSIGN_MARKER, KEYFN_COUNT, KEYFN_COUNT };
	CHECK(keyassign_get(s, 0, false) == KEYFN_DEFAULT && keyassign_get(s, 0, true) == KEYFN_DEFAULT);
	// The value is 21 and the retired 9 and 10 stay retired: Monitor toggle is a new function, not their return
	CHECK(KEYFN_MONITOR_TOGGLE == 21 && KEYFN_MONITOR_TOGGLE == KEYFN_SCAN_SKIP + 1);
	CHECK(!keyassign_allowed(KEYFN_HEAR_ALL, false) && !keyassign_allowed(KEYFN_MONITOR_LATCH, true));
	// The retired monitor latch reads as the default: the monitor key stays held
	uint16_t m[KEYASSIGN_SLOTS] = { 0 };
	keyassign_set(m, 0, false, KEYFN_MONITOR_LATCH);
	keyassign_build(base, N, side, 3, m, map);
	CHECK(entry(K_SK1)->raw_edges && entry(K_SK1)->short_action == ACT_MONITOR);
}

// The built map in the gesture engine
static input_event_t evs[32];
static int nev;
static void emit(const input_event_t *ev, void *ctx)
{
	(void)ctx;
	if (nev < 32) {
		evs[nev++] = *ev;
	}
}

static void hold(input_engine_t *e, uint32_t *now, uint32_t mask, uint32_t ms)
{
	for (uint32_t t = 0; t < ms; t += INPUT_SCAN_MS) {
		*now += INPUT_SCAN_MS;
		input_engine_step(e, mask, 0, *now, emit, NULL);
	}
	for (uint32_t t = 0; t < 30; t += INPUT_SCAN_MS) {
		*now += INPUT_SCAN_MS;
		input_engine_step(e, 0, 0, *now, emit, NULL);
	}
}

static void test_engine(void)
{
	uint16_t s[KEYASSIGN_SLOTS] = { 0 };
	input_engine_t e;
	uint32_t now = 1000;
	keyassign_set(s, 0, false, KEYFN_SCAN);
	keyassign_set(s, 0, true, KEYFN_EMERGENCY);
	keyassign_set(s, 2, false, KEYFN_MONITOR);
	keyassign_build(base, N, side, 3, s, map);
	input_engine_init(&e, map, N, now);
	input_engine_step(&e, 0, 0, now, emit, NULL);
	nev = 0;
	hold(&e, &now, 1u << K_SK1, 100);
	CHECK(nev == 1 && evs[0].action == ACT_SCAN && evs[0].gesture == GESTURE_PRESS);
	// Emergency on a long press still needs the hold time, whatever the long press time
	nev = 0;
	hold(&e, &now, 1u << K_SK1, 1000);
	CHECK(nev == 1 && evs[0].action == ACT_SCAN);
	nev = 0;
	hold(&e, &now, 1u << K_SK1, INPUT_HOLD_MS + 50);
	CHECK(nev == 1 && evs[0].action == ACT_EMERGENCY && evs[0].gesture == GESTURE_LONG);
	// The top key as monitor: down and up edges
	nev = 0;
	hold(&e, &now, 1u << K_TOP, 2000);
	CHECK(nev == 2 && evs[0].action == ACT_MONITOR && evs[0].gesture == GESTURE_DOWN &&
	      evs[1].gesture == GESTURE_UP);
	// The toggles (key lock, call back) go in either slot and send their own action
	keyassign_set(s, 1, false, KEYFN_KEY_LOCK);
	keyassign_set(s, 1, true, KEYFN_CALL_BACK);
	CHECK(keyassign_get(s, 1, false) == KEYFN_KEY_LOCK && keyassign_get(s, 1, true) == KEYFN_CALL_BACK);
	keyassign_build(base, N, side, 3, s, map);
	input_engine_init(&e, map, N, now);
	input_engine_step(&e, 0, 0, now, emit, NULL);
	nev = 0;
	hold(&e, &now, 1u << K_SK2, 100);
	CHECK(nev == 1 && evs[0].action == ACT_LOCK && evs[0].gesture == GESTURE_PRESS);
	nev = 0;
	hold(&e, &now, 1u << K_SK2, 2000);
	CHECK(nev == 1 && evs[0].action == ACT_CALL_BACK && evs[0].gesture == GESTURE_LONG);
	CHECK(!keyassign_allowed(KEYFN_MONITOR_LATCH, true) && !keyassign_allowed(KEYFN_HEAR_ALL, false) &&
	      keyassign_allowed(KEYFN_KEY_LOCK, false));
	// Monitor with a hold function (#19): DOWN and UP as before, plus the long press (value 1), and the UP says so
	keyassign_set(s, 2, false, KEYFN_MONITOR);
	keyassign_set(s, 2, true, KEYFN_POWER);
	keyassign_build(base, N, side, 3, s, map);
	input_engine_init(&e, map, N, now);
	input_engine_step(&e, 0, 0, now, emit, NULL);
	nev = 0;
	hold(&e, &now, 1u << K_TOP, 100);
	CHECK(nev == 2 && evs[0].action == ACT_MONITOR && evs[0].gesture == GESTURE_DOWN &&
	      evs[1].gesture == GESTURE_UP && evs[1].value == 0);
	nev = 0;
	hold(&e, &now, 1u << K_TOP, 2000);
	CHECK(nev == 3 && evs[0].gesture == GESTURE_DOWN && evs[1].action == ACT_POWER &&
	      evs[1].gesture == GESTURE_LONG && evs[1].value == 1 && evs[2].action == ACT_MONITOR &&
	      evs[2].gesture == GESTURE_UP && evs[2].value == 1);
}


static void test_burst_edges(void)
{
	uint16_t s[KEYASSIGN_SLOTS] = { 0 };
	input_engine_t e;
	uint32_t now = 1000;
	keyassign_set(s, 0, false, KEYFN_TONE_BURST);
	keyassign_set(s, 0, true, KEYFN_POWER);
	CHECK(keyassign_get(s, 0, false) == KEYFN_TONE_BURST);
	keyassign_build(base, N, side, 3, s, map);
	CHECK(map[1].raw_edges && map[1].short_action == ACT_TONE_BURST &&
	      map[1].long_action == ACT_TONE_BURST && !map[1].repeat);
	input_engine_init(&e, map, N, now);
	input_engine_step(&e, 0, 0, now, emit, NULL);
	for (unsigned ms = 100; ms <= 3000; ms += 2900) {
		nev = 0;
		hold(&e, &now, 1u << K_SK1, ms);
		CHECK(nev == 2 && evs[0].action == ACT_TONE_BURST && evs[0].gesture == GESTURE_DOWN &&
		      evs[1].action == ACT_TONE_BURST && evs[1].gesture == GESTURE_UP);
	}
}

// Monitor (hold): raw edges however long the key is held, with no hold function; a press only, never a home key
static void test_monitor_hold(void)
{
	uint16_t s[KEYASSIGN_SLOTS] = { 0 };
	input_engine_t e;
	uint32_t now = 1000;
	CHECK(keyassign_allowed(KEYFN_MONITOR_HOLD, false) && !keyassign_allowed(KEYFN_MONITOR_HOLD, true));
	CHECK(!keyassign_home_allowed(KEYFN_MONITOR_HOLD, false) && !keyassign_home_allowed(KEYFN_MONITOR_HOLD, true));
	CHECK(keyassign_action(KEYFN_MONITOR_HOLD) == ACT_MONITOR_HOLD);
	keyassign_set(s, 0, false, KEYFN_MONITOR_HOLD);
	keyassign_set(s, 0, true, KEYFN_POWER);
	keyassign_set(s, 1, true, KEYFN_MONITOR_HOLD);	// refused as a hold: Default
	CHECK(keyassign_get(s, 0, false) == KEYFN_MONITOR_HOLD && keyassign_get(s, 1, true) == KEYFN_DEFAULT);
	keyassign_build(base, N, side, 3, s, map);
	CHECK(map[1].raw_edges && map[1].short_action == ACT_MONITOR_HOLD &&
	      map[1].long_action == ACT_MONITOR_HOLD && !map[1].repeat);
	input_engine_init(&e, map, N, now);
	input_engine_step(&e, 0, 0, now, emit, NULL);
	for (unsigned ms = 100; ms <= 3000; ms += 2900) {
		nev = 0;
		hold(&e, &now, 1u << K_SK1, ms);
		CHECK(nev == 2 && evs[0].action == ACT_MONITOR_HOLD && evs[0].gesture == GESTURE_DOWN &&
		      evs[1].action == ACT_MONITOR_HOLD && evs[1].gesture == GESTURE_UP);
	}
	// Back to Default: the key's own entry again (the board's Monitor). A key with a press and a long press of its
	// own becomes a held key, its long press gone
	keyassign_set(s, 0, false, KEYFN_DEFAULT);
	keyassign_set(s, 1, false, KEYFN_MONITOR_HOLD);
	keyassign_build(base, N, side, 3, s, map);
	CHECK(map[1].raw_edges && map[1].short_action == ACT_MONITOR);
	CHECK(entry(K_SK2)->raw_edges && entry(K_SK2)->short_action == ACT_MONITOR_HOLD &&
	      entry(K_SK2)->long_action == ACT_MONITOR_HOLD);
}

static void test_burst_lock(void)
{
	input_event_t down = { .action = ACT_TONE_BURST, .gesture = GESTURE_DOWN };
	input_event_t up = { .action = ACT_TONE_BURST, .gesture = GESTURE_UP };
	input_forward(&down, true);
	CHECK(burst_downs == 0 && burst_ups == 0);
	input_forward(&up, true);
	CHECK(burst_downs == 0 && burst_ups == 1);
	input_forward(&down, false);
	CHECK(burst_downs == 1 && burst_ups == 1);
	input_forward(&up, true);
	CHECK(burst_downs == 1 && burst_ups == 2);

	down.action = up.action = ACT_PTT;
	input_forward(&down, true);
	CHECK(ptt_downs == 0 && ptt_ups == 0);
	input_forward(&up, true);
	CHECK(ptt_downs == 0 && ptt_ups == 1);
	input_forward(&down, false);
	input_forward(&up, false);
	CHECK(ptt_downs == 1 && ptt_ups == 2);
}

// Seven roles preserve the first three panel assignments and append optional microphone keys. Remapping a
// microphone key changes navigation only: its FM DTMF symbol and the dedicated contextual Select key survive.
static void test_microphone_roles(void)
{
	const uint8_t roles[] = { 0, 1, 2, 3, 4, 5, 6 };
	const keymap_entry_t mic[] = {
		{ 0, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
		{ 1, ACT_TALK_TARGET, ACT_USER_2, false, false, 0 },
		{ 2, ACT_USER_3, ACT_USER_3, false, false, 0 },
		{ 3, ACT_USER_1, ACT_USER_1, false, false, 'A' },
		{ 4, ACT_USER_4, ACT_USER_4, false, false, 'B' },
		{ 5, ACT_MONITOR, ACT_MONITOR, true, false, 'C' },
		{ 6, ACT_TALK_TARGET, ACT_TALK_TARGET, false, false, 'D' },
		{ 7, ACT_SELECT_AB, ACT_SELECT_AB, false, false, 0 },
	};
	keymap_entry_t out[8];
	uint16_t slots[KEYASSIGN_SLOTS] = { KEYASSIGN_MARKER_V1, KEYFN_POWER, KEYFN_SCAN,
		KEYFN_TALK_TARGET, KEYFN_EMERGENCY, KEYFN_NONE, KEYFN_BACK };
	keyassign_build(mic, 8, roles, 7, slots, out);
	CHECK(memcmp(out + 3, mic + 3, 5 * sizeof(*mic)) == 0);
	keyassign_set(slots, 3, false, KEYFN_BACK);
	keyassign_set(slots, 3, true, KEYFN_BACK);
	keyassign_set(slots, 6, false, KEYFN_SCAN_SKIP);
	CHECK(keyassign_get(slots, 0, false) == KEYFN_POWER && keyassign_get(slots, 0, true) == KEYFN_SCAN);
	CHECK(keyassign_get(slots, 1, true) == KEYFN_EMERGENCY && keyassign_get(slots, 2, true) == KEYFN_BACK);
	keyassign_build(mic, 8, roles, 7, slots, out);
	CHECK(out[3].short_action == ACT_BACK && out[3].long_action == ACT_BACK && out[3].dtmf == 'A');
	CHECK(out[6].short_action == ACT_SCAN_SKIP && out[6].dtmf == 'D');
	CHECK(memcmp(out + 7, mic + 7, sizeof(*mic)) == 0);
	input_engine_t e;
	uint32_t now = 1000;
	input_engine_init(&e, out, 8, now);
	input_engine_step(&e, 0, 0, now, emit, NULL);
	nev = 0;
	hold(&e, &now, 1u << 7, 100);
	CHECK(nev == 1 && evs[0].action == ACT_SELECT_AB && evs[0].gesture == GESTURE_PRESS);
	nev = 0;
	hold(&e, &now, 1u << 7, 2000);
	CHECK(nev == 1 && evs[0].action == ACT_SELECT_AB && evs[0].gesture == GESTURE_LONG);
}

// A board key map entry whose short press is the VFO / channel toggle (ACT_VFO_TOGGLE) has Copy to VFO on its long
// press (docs/ux/information-architecture.md 2). Read from the boards' sources: they don't build on the host
static void test_board_defaults(void)
{
	static const char *const boards[] = { BOARD_IDS };	// the Makefile lists boards/*/board.c
	int toggles = 0;
	for (unsigned b = 0; b < sizeof boards / sizeof boards[0]; b++) {
		char path[64];
		snprintf(path, sizeof path, "../../boards/%s/board.c", boards[b]);
		FILE *f = fopen(path, "r");
		CHECK(f != NULL);
		if (f == NULL) {
			continue;
		}
		char line[256];
		while (fgets(line, sizeof line, f) != NULL) {
			if (strstr(line, "{ KEY_") == NULL || strstr(line, "ACT_") == NULL) {
				continue;
			}
			const char *comma = strchr(line, ',');	// after the key; the short action follows
			if (comma != NULL && strncmp(comma + 2, "ACT_VFO_TOGGLE", 14) == 0) {
				toggles++;
				CHECK(strstr(comma + 2, ", ACT_COPY_VFO,") != NULL);
			}
			CHECK(strstr(line, "ACT_COPY_VFO") == NULL || strstr(line, "ACT_VFO_TOGGLE") != NULL);
		}
		fclose(f);
	}
	CHECK(toggles >= 1);	// at least one board has the key, so the check reads something
}

// Home keys (board.home_keys: arrows printed P1 and P2): unset, the key map's own actions everywhere; set, the key
// sends ACT_HOME_KEY_n, which is the function on Home and the arrow anywhere else. Monitor and Tone burst can't go
// there (no raw edges), nor Emergency (no 1.5 s hold on a home key's long press)
static void test_home_keys(void)
{
	enum { K_LEFT = 5, K_RIGHT = 6 };
	static const keymap_entry_t hb[] = {
		{ K_OK, ACT_SELECT, ACT_SELECT, false, false, 0 },
		{ K_SK1, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
		{ K_LEFT, ACT_NAV_LEFT, ACT_USER_1, false, true, 0 },
		{ K_RIGHT, ACT_NAV_RIGHT, ACT_USER_4, false, true, 0 },
	};
	enum { HN = sizeof(hb) / sizeof(hb[0]) };
	static const uint8_t hside[] = { K_SK1 }, home[] = { K_LEFT, K_RIGHT };
	keymap_entry_t hm[HN];
	uint16_t s[KEYASSIGN_SLOTS] = { 0 };

	keyassign_build(hb, HN, hside, 1, s, hm);
	keyassign_build_home(hm, HN, home, 2, 1, s);
	CHECK(memcmp(hm, hb, sizeof(hm)) == 0);
	CHECK(keyassign_home_allowed(KEYFN_SCAN, false) && !keyassign_home_allowed(KEYFN_MONITOR, false));
	CHECK(keyassign_home_allowed(KEYFN_SCAN_SKIP, false) && keyassign_home_allowed(KEYFN_SCAN_SKIP, true));
	// Monitor toggle is a plain press or long press function (it latches, it needs no held key), so a home key may have it
	CHECK(keyassign_home_allowed(KEYFN_MONITOR_TOGGLE, false) && keyassign_home_allowed(KEYFN_MONITOR_TOGGLE, true));
	CHECK(keyassign_home_allowed(KEYFN_SPLIT, false));
	CHECK(!CONFIG_YSF || (keyassign_home_allowed(KEYFN_YSF_DGID_UP, false) && keyassign_home_allowed(KEYFN_YSF_DGID_DOWN, true)));
	CHECK(!keyassign_home_allowed(KEYFN_TONE_BURST, false) && !keyassign_home_allowed(KEYFN_EMERGENCY, true));

	// P1 press: scan. P2 left alone
	keyassign_set(s, 1, false, KEYFN_SCAN);
	keyassign_build(hb, HN, hside, 1, s, hm);
	keyassign_build_home(hm, HN, home, 2, 1, s);
	CHECK(hm[2].short_action == ACT_HOME_KEY_1 && hm[2].long_action == ACT_HOME_KEY_1 && hm[2].repeat);
	CHECK(hm[3].short_action == ACT_NAV_RIGHT && hm[3].long_action == ACT_USER_4);
	CHECK(hm[1].short_action == ACT_MONITOR);	// the side key's role is its own
#define HE(a, g, h) keyassign_home_event(a, g, h, hb, HN, home, 2, 1, s)
	CHECK(HE(ACT_HOME_KEY_1, GESTURE_PRESS, true) == ACT_SCAN);
	CHECK(HE(ACT_HOME_KEY_1, GESTURE_LONG, true) == ACT_USER_1);	// the long press is still the board's
	CHECK(HE(ACT_HOME_KEY_1, GESTURE_REPEAT, true) == ACT_USER_1);
	CHECK(HE(ACT_HOME_KEY_1, GESTURE_PRESS, false) == ACT_NAV_LEFT);	// a menu: the arrow
	CHECK(HE(ACT_HOME_KEY_1, GESTURE_REPEAT, false) == ACT_USER_1);
	CHECK(HE(ACT_SELECT, GESTURE_PRESS, true) == ACT_SELECT);	// any other action as it is

	// P2 long press: power level, once per hold; Nothing on its press
	keyassign_set(s, 2, true, KEYFN_POWER);
	keyassign_set(s, 2, false, KEYFN_NONE);
	keyassign_build_home(hm, HN, home, 2, 1, s);
	CHECK(hm[3].short_action == ACT_HOME_KEY_2);
	CHECK(HE(ACT_HOME_KEY_2, GESTURE_LONG, true) == ACT_POWER);
	CHECK(HE(ACT_HOME_KEY_2, GESTURE_REPEAT, true) == ACT_NONE);
	CHECK(HE(ACT_HOME_KEY_2, GESTURE_PRESS, true) == ACT_NONE);
	CHECK(HE(ACT_HOME_KEY_2, GESTURE_PRESS, false) == ACT_NAV_RIGHT);

	// Monitor in a home key's slot (a CPS wrote it) reads as Default there
	keyassign_set(s, 1, false, KEYFN_MONITOR);
	keyassign_set(s, 1, true, KEYFN_DEFAULT);
	keyassign_build(hb, HN, hside, 1, s, hm);
	keyassign_build_home(hm, HN, home, 2, 1, s);
	CHECK(hm[2].short_action == ACT_NAV_LEFT && !hm[2].raw_edges);
#undef HE
}

// QUICK and CONTEXT as home keys (P1 / P2 on a panel without * and #): keyassign_home_moves says when one no longer
// sends its own action on Home, so the UI offers quick settings on a long OK (ui.md 3.1)
static void test_home_moves(void)
{
	enum { K_P1 = 5, K_P2 = 6 };
	static const keymap_entry_t qb[] = {
		{ K_OK, ACT_SELECT, ACT_SELECT, false, false, 0 },
		{ K_SK1, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
		{ K_P1, ACT_QUICK, ACT_QUICK, false, false, 0 },
		{ K_P2, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	};
	enum { QN = sizeof(qb) / sizeof(qb[0]) };
	static const uint8_t home[] = { K_P1, K_P2 };
	uint16_t s[KEYASSIGN_SLOTS] = { 0 };
#define HM(a, h) keyassign_home_moves(qb, QN, home, 2, 1, s, a, h)
	CHECK(!HM(ACT_QUICK, false) && !HM(ACT_QUICK, true) && !HM(ACT_CONTEXT, false));	// no marker: the key map's
	keyassign_set(s, 1, true, KEYFN_POWER);		// P1 hold: power level. Its press is still QUICK
	CHECK(!HM(ACT_QUICK, false) && HM(ACT_QUICK, true));
	keyassign_set(s, 1, false, KEYFN_NONE);		// Nothing counts: the press no longer opens quick settings
	CHECK(HM(ACT_QUICK, false) && !HM(ACT_CONTEXT, false));
	keyassign_set(s, 1, false, KEYFN_MONITOR);	// not allowed on a home key: read as Default
	CHECK(!HM(ACT_QUICK, false));
	keyassign_set(s, 2, false, KEYFN_SCAN);
	CHECK(HM(ACT_CONTEXT, false) && !HM(ACT_CONTEXT, true));
	CHECK(!HM(ACT_SELECT, false));			// OK is no home key
	CHECK(!keyassign_home_moves(qb, QN, home, 0, 1, s, ACT_CONTEXT, false));	// a board without home keys
#undef HM
}

// Quick menu and OK (u116): what each sends and where it may go, and keyassign_press_sends, which finds the Quick key
// a radio still has on Home. A second QUICK key (a mic's P6 as a home key) keeps quick settings on a press, so the
// long OK fallback stays off until it is moved too; a side key set to Quick menu does the same
static void test_quick_ok(void)
{
	enum { K_P1 = 5, K_P6 = 6, K_P7 = 7 };
	static const keymap_entry_t qb[] = {
		{ K_OK, ACT_SELECT, ACT_SELECT, false, false, 0 },
		{ K_SK1, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
		{ K_P1, ACT_QUICK, ACT_QUICK, false, false, 0 },
		{ K_P6, ACT_QUICK, ACT_QUICK, false, false, 0 },
		{ K_P7, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	};
	enum { QN = sizeof(qb) / sizeof(qb[0]) };
	static const uint8_t sk[] = { K_SK1 };
	static const uint8_t home[] = { K_P1, K_P6, K_P7 };
	uint16_t s[KEYASSIGN_SLOTS] = { 0 };

	CHECK(keyassign_action(KEYFN_QUICK) == ACT_QUICK && keyassign_action(KEYFN_OK) == ACT_SELECT);
	CHECK(keyassign_allowed(KEYFN_QUICK, false) && !keyassign_allowed(KEYFN_QUICK, true));	// a long QUICK locks
	CHECK(keyassign_allowed(KEYFN_OK, false) && keyassign_allowed(KEYFN_OK, true));
	CHECK(keyassign_home_allowed(KEYFN_QUICK, false) && keyassign_home_allowed(KEYFN_OK, true));
#define PS(a) keyassign_press_sends(qb, QN, sk, 1, home, 3, s, a)
	CHECK(PS(ACT_QUICK) && PS(ACT_CONTEXT) && PS(ACT_SELECT) && !PS(ACT_MONITOR_TOGGLE));	// no marker: the map's
	keyassign_set(s, 1, false, KEYFN_POWER);	// P1's press: P6 is still Quick
	CHECK(PS(ACT_QUICK) && keyassign_home_moves(qb, QN, home, 3, 1, s, ACT_QUICK, false));
	keyassign_set(s, 2, false, KEYFN_SCAN);		// P6's too: no Quick press is left
	CHECK(!PS(ACT_QUICK));
	keyassign_set(s, 2, true, KEYFN_QUICK);		// a hold of Quick menu doesn't count (not allowed: Default)
	CHECK(!PS(ACT_QUICK));
	keyassign_set(s, 0, false, KEYFN_QUICK);	// SK1 set to Quick menu
	CHECK(PS(ACT_QUICK));
	keyassign_set(s, 0, false, KEYFN_DEFAULT);
	keyassign_set(s, 0, true, KEYFN_QUICK);		// a hold doesn't
	CHECK(!PS(ACT_QUICK));
	keyassign_set(s, 3, false, KEYFN_QUICK);	// P7 (a Context key) set to Quick menu on Home
	CHECK(PS(ACT_QUICK) && !PS(ACT_CONTEXT));
	keyassign_set(s, 0, true, KEYFN_OK);		// SK1 held: OK, a press-only check leaves it out
	CHECK(PS(ACT_SELECT) && keyassign_sends(qb, QN, sk, 1, home, 3, s, ACT_SELECT));
	keymap_entry_t m[QN];
	keyassign_build(qb, QN, sk, 1, s, m);
	CHECK(m[1].long_action == ACT_SELECT);
#undef PS
}

// A side key added after the last one with its own default (a VOL key, u99: press Selector toggle, held Volume): a
// codeplug saved before the update leaves its slot at Default, so it gets the board's new default; the keys before it
// keep what was stored. A function set for it later is kept. keyassign_sends sees the default too
static void test_appended_default(void)
{
	enum { K_P3 = 5, K_TONE, K_P4, K_P5, K_VOL };
	static const keymap_entry_t b5[] = {
		{ K_OK, ACT_SELECT, ACT_SELECT, false, false, 0 },
		{ K_P3, ACT_MONITOR, ACT_MONITOR, true, false, 0 },
		{ K_TONE, ACT_AB, ACT_USER_2, false, false, 0 },
		{ K_VOL, ACT_SELECTOR_TOGGLE, ACT_VOLUME, false, false, 0 },
		{ K_P4, ACT_USER_1, ACT_USER_1, false, false, 0 },
		{ K_P5, ACT_USER_4, ACT_USER_4, false, false, 0 },
	};
	static const uint8_t old_side[] = { K_P3, K_TONE, K_P4, K_P5 }, new_side[] = { K_P3, K_TONE, K_P4, K_P5, K_VOL };
	keymap_entry_t m[6];
	uint16_t s[KEYASSIGN_SLOTS] = { 0 };
	// Before the update: four keys, each set to something
	keyassign_set(s, 0, false, KEYFN_POWER);
	keyassign_set(s, 1, true, KEYFN_ZONE_UP);
	keyassign_set(s, 2, false, KEYFN_SCAN);
	keyassign_set(s, 3, false, KEYFN_TALK_TARGET);
	keyassign_set(s, 3, true, KEYFN_ZONE_DOWN);
	CHECK(keyassign_get(s, 4, false) == KEYFN_DEFAULT && keyassign_get(s, 4, true) == KEYFN_DEFAULT);
	keyassign_build(b5, 6, new_side, 5, s, m);
	CHECK(m[1].short_action == ACT_POWER && !m[1].raw_edges);
	CHECK(m[2].short_action == ACT_AB && m[2].long_action == ACT_ZONE_UP);
	CHECK(m[3].short_action == ACT_SELECTOR_TOGGLE && m[3].long_action == ACT_VOLUME);	// VOL: the new default
	CHECK(m[4].short_action == ACT_SCAN && m[4].long_action == ACT_USER_1);
	CHECK(m[5].short_action == ACT_TALK_TARGET && m[5].long_action == ACT_ZONE_DOWN);
	CHECK(keyassign_sends(b5, 6, new_side, 5, NULL, 0, s, ACT_SELECTOR_TOGGLE));
	// Before VOL was a side key, its board entry still sent Selector toggle; with the old list no stored slot reaches it
	CHECK(keyassign_sends(b5, 6, old_side, 4, NULL, 0, s, ACT_SELECTOR_TOGGLE));
	// VOL set to another function keeps it; its hold left at Default is still the volume screen
	keyassign_set(s, 4, false, KEYFN_POWER);
	keyassign_build(b5, 6, new_side, 5, s, m);
	CHECK(m[3].short_action == ACT_POWER && m[3].long_action == ACT_VOLUME);
	CHECK(!keyassign_sends(b5, 6, new_side, 5, NULL, 0, s, ACT_SELECTOR_TOGGLE));
	// Another key set to Selector toggle counts as the board default does
	keyassign_set(s, 0, false, KEYFN_SELECTOR_TOGGLE);
	CHECK(keyassign_sends(b5, 6, new_side, 5, NULL, 0, s, ACT_SELECTOR_TOGGLE));
	// Then P2 and P1 as home keys (roles 5 and 6, after VOL): the same old record leaves them at Default, so they keep
	// CONTEXT and QUICK everywhere and nothing moves off Home
	{
		static const keymap_entry_t b7[] = {
			{ K_OK, ACT_SELECT, ACT_SELECT, false, false, 0 },
			{ K_SK1, ACT_QUICK, ACT_QUICK, false, false, 0 },	// P1
			{ K_SK2, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },	// P2
		};
		static const uint8_t home[] = { K_SK2, K_SK1 };
		uint16_t o[KEYASSIGN_SLOTS] = { 0 };
		keymap_entry_t h[3];
		keyassign_set(o, 0, false, KEYFN_POWER);	// an old record: P3 set, nothing past P5
		memcpy(h, b7, sizeof h);
		keyassign_build_home(h, 3, home, 2, 5, o);
		CHECK(memcmp(h, b7, sizeof h) == 0);
		CHECK(!keyassign_home_moves(b7, 3, home, 2, 5, o, ACT_QUICK, false));
		CHECK(!keyassign_home_moves(b7, 3, home, 2, 5, o, ACT_CONTEXT, false));
		CHECK(keyassign_home_event(ACT_HOME_KEY_1, GESTURE_PRESS, true, b7, 3, home, 2, 5, o) == ACT_CONTEXT);
		// P2's press set: it moves on Home, its hold stays Default
		keyassign_set(o, 5, false, KEYFN_SCAN);
		keyassign_build_home(h, 3, home, 2, 5, o);
		CHECK(h[2].short_action == ACT_HOME_KEY_1 && h[1].short_action == ACT_QUICK);
		CHECK(keyassign_home_moves(b7, 3, home, 2, 5, o, ACT_CONTEXT, false));
		CHECK(!keyassign_home_moves(b7, 3, home, 2, 5, o, ACT_CONTEXT, true));
		CHECK(keyassign_home_event(ACT_HOME_KEY_1, GESTURE_PRESS, true, b7, 3, home, 2, 5, o) == ACT_SCAN);
		CHECK(keyassign_home_event(ACT_HOME_KEY_1, GESTURE_LONG, true, b7, 3, home, 2, 5, o) == ACT_CONTEXT);
		CHECK(keyassign_home_event(ACT_HOME_KEY_1, GESTURE_PRESS, false, b7, 3, home, 2, 5, o) == ACT_CONTEXT);
		CHECK(keyassign_get(o, 0, false) == KEYFN_POWER);
	}
	// No slots of ours (another firmware's): the board's key map, VOL's default with it
	uint16_t none[KEYASSIGN_SLOTS] = { 0 };
	CHECK(keyassign_sends(b5, 6, new_side, 5, NULL, 0, none, ACT_SELECTOR_TOGGLE));
	// A key on Default keeps its own entry, not build_entry's: the monitor key's hold stays the board's
	CHECK(!keyassign_sends(base, N, side, 3, NULL, 0, none, ACT_SELECTOR_TOGGLE));
	CHECK(keyassign_sends(base, N, side, 3, NULL, 0, none, ACT_EMERGENCY));
}

int main(void)
{
	test_marker();
	test_layouts();
	test_allowed();
	test_build();
	test_toggles();
	test_engine();
	test_burst_edges();
	test_monitor_hold();
	test_burst_lock();
	test_microphone_roles();
	test_board_defaults();
	test_home_keys();
	test_home_moves();
	test_appended_default();
	test_quick_ok();
	printf("# keyassignTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
