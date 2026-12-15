// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The web emulator: the UI host simulator (tests/host/sim/ui_sim.c, the real core/ui on a simulated radio) with a
// face a web page can call. tools/crucible_emulator.py builds one of these per radio as WebAssembly, with the radio's
// own feature switches. The page sends the simulator's script tokens for keys and calls and reads the screen back.
#include <stdio.h>
#include <string.h>
// The simulator's board is writable (ui_sim.c): the declaration in board.h is not
#define board board_as_declared
#include "board.h"
#undef board
#include "ui_sim.h"
#include "ui/gfx.h"
#include "ui/ui_app.h"
#include "ui/ui_grid.h"
#include "ui/ui_nav.h"
extern board_t board;

#include "emu_board.h"	// the radio's key map, power levels and names (tools/crucible_emulator.py)

static char text[1024];		// a script in, an error out
static uint8_t rgba[320 * 320 * 4];
static int panel_w, panel_h;	// the whole panel: gfx_width() is its visible part where a bezel hides the rest

__attribute__((export_name("emu_text"))) char *emu_text(void) { return text; }
__attribute__((export_name("emu_text_size"))) uint32_t emu_text_size(void) { return sizeof text; }
__attribute__((export_name("emu_width"))) int emu_width(void) { return panel_w; }
__attribute__((export_name("emu_height"))) int emu_height(void) { return panel_h; }
__attribute__((export_name("emu_now"))) uint32_t emu_now(void) { return sim_now(); }

// Menu style: a grid (1) or lists (0). Returns whether this display shows a grid
__attribute__((export_name("emu_grid"))) int emu_grid(int on)
{
#if MENU_GRID_ICONS
	ui_svc_setting_set(UI_SET_MENU_LIST, on == 0);
	ui_apply_setting(UI_SET_MENU_LIST, on == 0);
	ui_dirty();
	return ui_grid_on();
#else
	(void)on;
	return 0;
#endif
}

// Home's number keys run functions (1) or dial (0)
__attribute__((export_name("emu_keys"))) void emu_keys(int on)
{
	ui_svc_setting_set(UI_SET_HOME_KEYS, on != 0);
	ui_apply_setting(UI_SET_HOME_KEYS, on != 0);
}

// Runs the script in text: 1 when it ran, else 0 with the reason in text
__attribute__((export_name("emu_run"))) int emu_run(void)
{
	char script[sizeof text], err[256] = "";
	memcpy(script, text, sizeof script);
	script[sizeof script - 1] = 0;
	if (sim_run(script, err, sizeof err))
		return 1;
	snprintf(text, sizeof text, "%s", err);
	return 0;
}

// Power on. 0: the radio's display is not one the simulator knows
__attribute__((export_name("emu_start"))) int emu_start(void)
{
	const sim_geom_t *g = sim_geom_find(EMU_GEOM);
	if (g == NULL)
		return 0;
	panel_w = g->w;
	panel_h = g->h;
	sim_reset(g, EMU_MAP);
	board.name = EMU_NAME;
	board.caps = EMU_CAPS;
	board.power_names = power_names;
	board.power_count = sizeof power_names / sizeof power_names[0];
	board.power_default = 1;
	board.keymap = keymap;
	board.keymap_len = sizeof keymap / sizeof keymap[0];
	board.quick_label = EMU_QUICK;
	board.context_label = EMU_CONTEXT;
#if EMU_SIDE
	board.side_keys = side_keys;
	board.side_key_names = side_key_names;
	board.side_key_count = sizeof side_keys;
#else
	board.side_key_count = 0;
#endif
#if EMU_HOME
	board.home_keys = home_keys;
	board.home_key_names = home_key_names;
	board.home_key_count = sizeof home_keys;
#else
	board.home_key_count = 0;
#endif
	snprintf(text, sizeof text, "%s", EMU_START);
	return emu_run();
}

// The whole panel as RGBA. A 1 bpp panel: its paper and ink
__attribute__((export_name("emu_screen"))) const uint8_t *emu_screen(void)
{
	int w = panel_w, h = panel_h;
	uint8_t *o = rgba;
	for (int y = 0; y < h; y++) {
		uint8_t row[320 * 2];
		if (gfx_bpp() != 1)
			gfx_read_rgb565((uint32_t)y * (uint32_t)w * 2u, row, (size_t)w * 2u);
		for (int x = 0; x < w; x++) {
			color_t c = gfx_bpp() == 1 ? (gfx_get_pixel(x, y) ? GFX_INK : GFX_PAPER) :
				    (color_t)(row[2 * x] | row[2 * x + 1] << 8);
			unsigned r = c >> 11, gr = (c >> 5) & 63u, b = c & 31u;
			*o++ = (uint8_t)(r << 3 | r >> 2);
			*o++ = (uint8_t)(gr << 2 | gr >> 4);
			*o++ = (uint8_t)(b << 3 | b >> 2);
			*o++ = 255;
		}
	}
	return rgba;
}

// The simulator's pictures on disk: none here
bool sim_save_png(const char *path, int scale) { (void)path; (void)scale; return false; }
void sim_sheet_begin(int count, int scale) { (void)count; (void)scale; }
bool sim_sheet_add(const char *label) { (void)label; return false; }
bool sim_sheet_save(const char *path) { (void)path; return false; }
