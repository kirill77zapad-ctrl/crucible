// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// LCD reset remains optional, and a stored assignment works on either home key.
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "input/keyassign.h"

#ifdef NO_LCD
const board_t board = { 0 };
#else
static void reset(void) {}
static const hal_display_t display = { .request_reset = reset };
const board_t board = { .display = &display };
#endif

int main(void)
{
#ifndef NO_LCD
	const keymap_entry_t base[] = {
		{ 1, ACT_QUICK, ACT_QUICK, false, false, 0 },
		{ 2, ACT_CONTEXT, ACT_CONTEXT, false, false, 0 },
	};
	const uint8_t home[] = { 1, 2 };
	keymap_entry_t map[2];
#endif
	uint16_t slots[KEYASSIGN_SLOTS] = { KEYASSIGN_MARKER };
#ifdef NO_LCD
	if (keyassign_allowed(KEYFN_LCD_RESET, false)) return 1;
	keyassign_set(slots, 0, false, KEYFN_LCD_RESET);
	if (keyassign_get(slots, 0, false) != KEYFN_DEFAULT) return 2;
#else
	if (!keyassign_allowed(KEYFN_LCD_RESET, false) || !keyassign_home_allowed(KEYFN_LCD_RESET, true)) return 1;
	if (keyassign_allowed(KEYFN_LCD_REDRAW, false) || keyassign_home_allowed(KEYFN_LCD_REDRAW, true) ||
	    keyassign_action(KEYFN_LCD_REDRAW) != ACT_NONE) return 8;
	slots[1] = (uint16_t)(KEYFN_LCD_REDRAW | (KEYFN_LCD_RESET << 8));
	if (keyassign_get(slots, 0, false) != KEYFN_DEFAULT || keyassign_get(slots, 0, true) != KEYFN_LCD_RESET) return 9;
	keyassign_build(base, 2, home, 2, slots, map);
	if (map[0].short_action != ACT_QUICK || map[0].long_action != ACT_LCD_RESET) return 10;
	keyassign_set(slots, 1, false, KEYFN_LCD_REDRAW);
	if (slots[1] != (uint16_t)(KEYFN_LCD_REDRAW | (KEYFN_LCD_RESET << 8)) || slots[2] != KEYFN_DEFAULT) return 11;
	slots[1] = 0;
	keyassign_set(slots, 0, false, KEYFN_LCD_RESET);
	keyassign_build(base, 2, home, 2, slots, map);
	if (map[0].short_action != ACT_LCD_RESET || map[1].short_action != ACT_CONTEXT) return 2;
	keyassign_set(slots, 0, false, KEYFN_DEFAULT);
	keyassign_set(slots, 1, true, KEYFN_LCD_RESET);
	keyassign_build(base, 2, home, 2, slots, map);
	if (map[0].short_action != ACT_QUICK || map[1].long_action != ACT_LCD_RESET) return 3;
	if (keyassign_get(slots, 1, true) != KEYFN_LCD_RESET) return 4;
	keyassign_set(slots, 7, false, KEYFN_LCD_RESET);
	keyassign_set(slots, 8, true, KEYFN_LCD_RESET);
	memcpy(map, base, sizeof map);
	keyassign_build_home(map, 2, home, 2, 7, slots);
	if (map[0].short_action != ACT_HOME_KEY_1 || map[1].long_action != ACT_HOME_KEY_2) return 5;
	if (keyassign_home_event(ACT_HOME_KEY_1, GESTURE_PRESS, true, base, 2, home, 2, 7, slots) != ACT_LCD_RESET ||
	    keyassign_home_event(ACT_HOME_KEY_2, GESTURE_LONG, true, base, 2, home, 2, 7, slots) != ACT_LCD_RESET) return 6;
	if (keyassign_home_event(ACT_HOME_KEY_1, GESTURE_PRESS, false, base, 2, home, 2, 7, slots) != ACT_QUICK) return 7;
#endif
	puts("keyassignLcdTest: passed");
	return 0;
}
