// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The menus as a grid of nine icons, positions matching the keypad (CONFIG_MENU_GRID, Settings > Display > Menu style).
// A menu with more than nine entries keeps the less used ones on a second page, behind a More tile on the 9. The key
// numbers are the same in the lists of a display without the grid (MENU_GRID_ICONS, config.h)
#ifndef UI_GRID_H
#define UI_GRID_H

#include "ui/ui_screens.h"

#define UI_GRID_COLUMNS	3u
#define UI_GRID_TILES	9u

#if CONFIG_MENU_GRID
// tools/menu_icons.py has the same names
enum {
	MENU_ICON_LAST_CALLER, MENU_ICON_CONTACTS, MENU_ICON_MESSAGES, MENU_ICON_RECENT, MENU_ICON_ZONES,
	MENU_ICON_CHANNELS, MENU_ICON_TOOLS, MENU_ICON_SETTINGS, MENU_ICON_SCAN, MENU_ICON_IDENTIFY,
	MENU_ICON_TONE_SEARCH, MENU_ICON_APRS, MENU_ICON_POSITION, MENU_ICON_SATELLITE, MENU_ICON_ROAM,
	MENU_ICON_RSSI_GRAPH, MENU_ICON_ROOMS, MENU_ICON_DSTAR, MENU_ICON_USB_NET, MENU_ICON_DIAG,
	MENU_ICON_HOTSPOT, MENU_ICON_SFR, MENU_ICON_SOUND, MENU_ICON_DISPLAY, MENU_ICON_TALK,
	MENU_ICON_KEYS, MENU_ICON_POWER, MENU_ICON_LOCATION, MENU_ICON_CONNECT, MENU_ICON_MY_RADIO,
	MENU_ICON_LOCK, MENU_ICON_PRIVACY, MENU_ICON_SIG_TONES, MENU_ICON_ADVANCED, MENU_ICON_MORE,
	MENU_ICON_MENUS,	// the menus' end here; then quick settings', which have no large size
	MENU_ICON_Q_POWER = MENU_ICON_MENUS, MENU_ICON_Q_SQUELCH, MENU_ICON_Q_TONE, MENU_ICON_Q_MODE, MENU_ICON_Q_MONITOR, MENU_ICON_Q_DUAL,
	MENU_ICON_Q_WIDTH, MENU_ICON_Q_TIMESLOT, MENU_ICON_Q_COLOR, MENU_ICON_Q_DMON, MENU_ICON_Q_TO_VFO,
	MENU_ICON_Q_SPLIT, MENU_ICON_Q_VOICE, MENU_ICON_Q_RATE, MENU_ICON_Q_CODE, MENU_ICON_Q_TALK_TO,
	MENU_ICON_Q_GROUP,
	MENU_ICON_COUNT
};
#endif

#if MENU_GRID_ICONS
// Draws the menus as a grid (the default) or as numbered lists. A display too narrow for three tiles always has the list
void ui_grid_set(bool on);
bool ui_grid_on(void);
bool ui_grid_fits(void);	// the display has room for one
// An icon's color on this theme, and the icon itself, 24x24 in two tones
color_t ui_icon_color(uint8_t icon);
void ui_icon_draw(uint8_t icon, int x, int y, color_t c, bool filled);
#define UI_ICON_PX	24
// Quick settings' icons: out of the image of a radio whose display is too low for three rows of an icon, a label and a
// value
#define UI_QUICK_ICONS	(GFX_MAX_ROWS > 3 * (UI_ICON_PX + 2 * 8 + 8))
// The icons' colors, claimed on a 16-color display before the rest of the screen is drawn: the ones drawn last get the
// nearest there is, and the edges of anti-aliased letters can best afford that
void ui_icon_colors_first(void);
// Quick settings' values: what is on, and what is changed for now
color_t ui_color_on(void);
color_t ui_color_temp(void);
// The list's rows as tiles (ui_item_t.icon), nine at most
void ui_draw_grid(const radio_view_t *v, const ui_state_t *s, const ui_list_t *l);

#endif

#endif
