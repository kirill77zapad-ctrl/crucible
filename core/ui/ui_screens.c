// SPDX-License-Identifier: MIT AND GPL-3.0-or-later
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 lyra XE1POC
// Copyright (c) 2026 David Behnke
// Copyright (c) 2026 Henri Lavikainen OH6HL (changes)
// Home, quick settings and the boot splash, laid out from the display size (docs/ux/information-architecture.md 3, 5;
// docs/ux/wireframes). Regions top to bottom: status strip, place, talk target, activity, hint row.
#include <string.h>
#include "board.h"
#include "ui_screens.h"
#include "ui_grid.h"
#include "fmt.h"
#include "i18n.h"
#include "ui_svc.h"
#include "ui_svc_aprs.h"
#include "cjk_font.h"	// CJK_FONT_H: the line height a CJK language needs (CONFIG_LANG_ZH)
#include "config.h"
#include "product.h"	// the wordmark and the mark (Crucible)
#include "audio/rx_agc.h"
#include "radio/digital_agc.h"	// the RX AGC choice in force (Digital AGC)
#include "radio/scan.h"
#include "ui_signal.h"
#include "codeplug/codeplug_modes.h"	// channel kinds: the mode word
#if CONFIG_DMR_TRUNK
#include "dmr/trunk/t3_ms.h"	// the engine's states, for the trunked status words
#endif
#if CONFIG_M17
#include "m17/m17_engine.h"	// why a call is not played (M17_DENY_*)
#endif
#if CONFIG_DSTAR && CONFIG_APRS && CONFIG_POSITION
#include "position/maidenhead.h"	// a D-STAR caller's D-PRS position as a grid square
#endif

ui_layout_t ui_layout;
static const font_t *font_largest;	// the large text setting's font (large_font)

// Colors carry meaning only (P5); every color cue also has a word. On 1 bpp panels everything is ink on paper
// and pills are inverse video
ui_colors_t ui_col;
static uint8_t ui_theme;

static uint8_t ui_accent;	// UI_ACCENT_*
static bool ui_strip_fill;

// The highlight color over the theme's own (Settings > Display), one shade per color for both the filled status strip
// (reverse video: the color as background, text and icons black) and the focus highlight (black text), so the two
// match; also Home's channel number. All are light shades: black on each is at least 7.5:1 after RGB565 rounding.
// The red is lighter and pinker than TX's (the TX pill also says TX); there is no green, which would hide the RX
// pill. Default keeps the theme's blue focus; its filled strip is light gray (white in high contrast). Built without CONFIG_UI_COLOR (radios
// with only a monochrome screen) the theme's own colors stay. Night keeps its brightest red for all of them whatever the
// highlight color, so nothing but red reaches the eye
static void accent_apply(void)
{
	ui_col.focus_fg = ui_col.fg;
	ui_col.chnum = ui_col.dim;
	if (!CONFIG_UI_COLOR)
		return;
	if (ui_theme == UI_THEME_NIGHT) {
		ui_col.strip_bg = ui_col.focus = ui_col.chnum = ui_col.fg;
		ui_col.strip_warn = ui_col.focus_fg = ui_col.bg;
		return;
	}
	static const color_t acc[UI_ACCENT_COUNT] = {
		[UI_ACCENT_DEFAULT] = RGB565(216, 216, 216),
		[UI_ACCENT_RED] = RGB565(240, 112, 112),
		[UI_ACCENT_ORANGE] = RGB565(255, 160, 64),
		[UI_ACCENT_YELLOW] = RGB565(255, 208, 0),
		[UI_ACCENT_TEAL] = RGB565(72, 210, 210),
		[UI_ACCENT_BLUE] = RGB565(104, 176, 255),
		[UI_ACCENT_PURPLE] = RGB565(184, 150, 255),
		[UI_ACCENT_PINK] = RGB565(255, 136, 200),
	};
	// Warnings on the filled strip (SCAN, MON, ROAM, unread, the lock, a low battery): dark amber where it reads, dark
	// blue on the warm strips where amber can't; at least 5:1 on its strip after RGB565 rounding
	static const color_t warn[UI_ACCENT_COUNT] = {
		[UI_ACCENT_DEFAULT] = RGB565(136, 68, 0),
		[UI_ACCENT_RED] = RGB565(0, 32, 120),
		[UI_ACCENT_ORANGE] = RGB565(0, 48, 168),
		[UI_ACCENT_YELLOW] = RGB565(128, 64, 0),
		[UI_ACCENT_TEAL] = RGB565(112, 56, 0),
		[UI_ACCENT_BLUE] = RGB565(88, 44, 0),
		[UI_ACCENT_PURPLE] = RGB565(80, 40, 0),
		[UI_ACCENT_PINK] = RGB565(0, 40, 152),
	};
	uint8_t a = ui_accent < UI_ACCENT_COUNT ? ui_accent : UI_ACCENT_DEFAULT;
	color_t c = acc[a];
	if (a == UI_ACCENT_DEFAULT && ui_theme == UI_THEME_HIGH_CONTRAST)
		c = RGB565(255, 255, 255);	// high contrast has no gray: its default strip is white
	ui_col.strip_bg = c;
	ui_col.strip_warn = warn[a];
	if (a != UI_ACCENT_DEFAULT) {
		ui_col.focus = c;
		ui_col.focus_fg = RGB565(0, 0, 0);
		ui_col.chnum = ui_theme == UI_THEME_LIGHT ? ui_col.fg : c;	// light shades don't read as digits on white
	}
}

// Night's four reds, brightest first (red only: green and blue are 0, black is the background). Text is only ever the
// two brightest; the darkest is a background under the brightest (the idle pill, the hint row), never a text color.
// Pure red on black reaches 5.2:1 at most, so what must be read at a glance is the brightest on black or black on it
#define NIGHT_R4	RGB565(255, 0, 0)
#define NIGHT_R3	RGB565(176, 0, 0)
#define NIGHT_R2	RGB565(112, 0, 0)
#define NIGHT_R1	RGB565(56, 0, 0)

static void theme_colors(uint8_t theme);
static void keep_colors(void);

void ui_theme_set(uint8_t theme)
{
	theme_colors(theme);
	keep_colors();
}

static void theme_colors(uint8_t theme)
{
	if (!CONFIG_UI_COLOR || theme >= UI_THEME_COUNT)
		theme = UI_THEME_DARK;	// without color settings: the dark theme only
	ui_theme = theme;
	if (gfx_bpp() == 1)
		return;		// ink on paper whatever the theme
	ui_col.pill_fg = RGB565(255, 255, 255);
	ui_col.pill_dark_fg = RGB565(0, 0, 0);
	if (theme == UI_THEME_NIGHT) {
		// Night: the meanings that were hues become brightness and the word (P5): TX and warnings brightest, RX
		// and privacy one step down, the idle pill dark with a bright word. The highlight is its brightest red too
		// (accent_apply)
		ui_col.bg = RGB565(0, 0, 0);
		ui_col.fg = ui_col.tx = ui_col.warn = NIGHT_R4;
		ui_col.dim = ui_col.rx = ui_col.priv = NIGHT_R3;
		ui_col.line = NIGHT_R2;
		ui_col.idle = ui_col.hint_bg = NIGHT_R1;
		ui_col.pill_fg = RGB565(0, 0, 0);	// on the brightest red
		ui_col.idle_fg = NIGHT_R4;
		accent_apply();
		return;
	}
	if (theme == UI_THEME_LIGHT) {
		// Light: dark text on white; the meaning colors darker so they read on white
		ui_col.bg = RGB565(255, 255, 255);
		ui_col.fg = RGB565(0, 0, 0);
		ui_col.dim = RGB565(88, 88, 88);
		ui_col.line = RGB565(176, 176, 176);
		ui_col.tx = RGB565(200, 0, 0);
		ui_col.rx = RGB565(0, 136, 40);
		ui_col.warn = RGB565(176, 96, 0);
		ui_col.idle = RGB565(128, 128, 128);
		ui_col.focus = RGB565(64, 128, 232);
		ui_col.hint_bg = RGB565(224, 224, 224);
		ui_col.priv = RGB565(0, 72, 200);
	} else if (theme == UI_THEME_HIGH_CONTRAST) {
		// High contrast: pure black and white, saturated meaning colors, nothing gray
		ui_col.bg = RGB565(0, 0, 0);
		ui_col.fg = ui_col.dim = RGB565(255, 255, 255);
		ui_col.line = RGB565(255, 255, 255);
		ui_col.tx = RGB565(255, 0, 0);
		ui_col.rx = RGB565(0, 255, 0);
		ui_col.warn = RGB565(255, 255, 0);
		ui_col.idle = RGB565(255, 255, 255);
		ui_col.focus = RGB565(0, 0, 255);
		ui_col.hint_bg = RGB565(0, 0, 0);
		ui_col.priv = RGB565(0, 255, 255);
	} else {
		ui_col.bg = RGB565(0, 0, 0);
		ui_col.fg = RGB565(255, 255, 255);
		ui_col.dim = RGB565(168, 168, 168);
		ui_col.line = RGB565(72, 72, 72);
		ui_col.tx = RGB565(224, 32, 32);
		ui_col.rx = RGB565(40, 184, 72);
		ui_col.warn = RGB565(240, 168, 0);
		ui_col.idle = RGB565(96, 96, 96);
		ui_col.focus = RGB565(32, 96, 200);
		ui_col.hint_bg = RGB565(32, 32, 32);
		ui_col.priv = RGB565(64, 140, 255);
	}
	ui_col.idle_fg = ui_col.pill_fg;
	accent_apply();
}

uint8_t ui_theme_get(void)
{
	return ui_theme;
}

void ui_accent_set(uint8_t accent)
{
	ui_accent = accent;
	ui_theme_set(ui_theme);
}

void ui_strip_set(bool filled)
{
	ui_strip_fill = filled;
	ui_theme_set(ui_theme);
}

void ui_layout_init(void)
{
	int w = gfx_width(), h = gfx_height();
	ui_layout_t *L = &ui_layout;

	if (gfx_bpp() == 1) {
		ui_col.bg = 0; ui_col.fg = ui_col.dim = ui_col.line = ui_col.tx = ui_col.rx = ui_col.warn = ui_col.idle = ui_col.focus = ui_col.priv = 1;
		ui_col.pill_fg = ui_col.pill_dark_fg = ui_col.idle_fg = 0;
		ui_col.hint_bg = 0;
	}

	ui_theme_set(ui_theme);

	// Display classes (P10): about 128 px wide, about 160 px wide, 240 px and wider. A narrow portrait panel (120x160)
	// keeps the narrow class's small font, so lists and labels keep their 24 characters a line, and has the rows for
	// the larger channel and talk target fonts of the 160 px class. The 240 px class also needs UI_TALL_PX rows: a
	// wide but short panel (220x176) has large pixels and the rows of the 160 px class, so it takes that class's fonts
	// Anti-aliased fonts on color panels (CONFIG_FONT_AA, font.h); a mono panel keeps the bitmap ones
	bool aa = gfx_bpp() != 1;
#if CONFIG_FONT_AA && defined(FONT_BOTH)
	aa = aa && font_aa_on;
#endif
	const font_t *f6 = aa ? &font_aa_6x12 : &font_6x12, *f8 = aa ? &font_aa_8x16 : &font_8x16;
	const font_t *f12 = aa ? &font_aa_12x24 : &font_12x24;
	font_largest = aa ? FONT_AA_LARGEST : FONT_LARGEST;
	bool wide = w >= 220 && h >= UI_TALL_PX;
	if (wide) {
		L->tiny = f6; L->small = f8; L->medium = f12; L->large = font_largest;
#if CONFIG_FONT_BIG
		// One size up for lists, labels and the status strip (CONFIG_FONT_BIG): 9 px characters instead of 8
		bool big = aa;
#ifdef FONT_BOTH
		big = big && font_big_on;
#endif
		if (big) {
			L->tiny = f8; L->small = &font_aa_9x18;
		}
#endif
	} else if (w >= 150) {
		L->tiny = &font_5x8; L->small = f6; L->medium = f8; L->large = f12;
	} else if (h >= 150) {
		L->tiny = &font_5x8; L->small = &font_5x8; L->medium = f8; L->large = f12;
	} else {
		L->tiny = &font_5x8; L->small = &font_5x8; L->medium = f6; L->large = f8;
	}

#if CONFIG_LANG_ZH
	// A CJK character is 16 px tall (core/ui/cjk_font.h), so a line that may hold Chinese needs a 16 px font, and only
	// while the language in use is a wide one: English and Spanish keep the tighter layout in the same build. Where the
	// layout already draws its words in one (the 240 px class), only the smallest font, which text pages use, moves up to
	// it. Where it draws them in the 6x12 font (the 160 px class), those words move up to the 8x16 one, which costs Home
	// its zone line and a list two rows on a 160x120 panel (docs/spec/ui.md 2.5). A 128x64 panel has no room for a 16 px
	// line at all: its layout stays as it is and the board must not build the language in (BOARD_UNSUPPORTED,
	// docs/build-config.md)
	if (lang_wide(lang_current())) {
		if (L->small->h >= CJK_FONT_H) {
			if (L->tiny->h < CJK_FONT_H)
				L->tiny = L->small;
		} else if (w >= 150) {		// the 160 px class: 8x16 for lists, labels, the strip and the hints
			L->small = f8;
			L->tiny = f8;
		}
	}
#endif

	// A pixel between the status strip and what is below it, and a pixel between list rows on displays 100 px and
	// higher (3 on tall ones, 6 in the 240 px class): easy to read comes before one more row
	bool tall = h >= UI_TALL_PX;
	L->strip_h = L->small->h + 1;
	L->hint_y = h - L->small->h;
	int y = L->strip_h;
	// Rows that are dropped when the display is short: the zone line, then the separator
	int need = L->small->h + L->large->h + L->medium->h + L->small->h + 2 + L->small->h;
	bool zone = L->strip_h + need + L->small->h <= h;
	L->zone_y = zone ? y : -1;
	if (zone)
		y += L->small->h;
	L->channel_y = y;
	y += L->large->h;
	L->talk_y = y;
	y += L->medium->h;
	L->chips_y = y;
	y += L->small->h;
	if (L->hint_y - y >= L->small->h + 2) {
		L->sep_y = y;
		y += 2;
	} else {
		L->sep_y = -1;
	}
	L->activity_y = y;
	L->activity_h = L->hint_y - y;
	L->row_h = L->small->h + (wide ? 6 : tall ? 3 : h >= 100 ? 1 : 0);
}

#if CONFIG_CALLER_BIG && CONFIG_CALLER_DETAILS && CONFIG_DMR
static bool dmr_call_screen(const radio_view_t *v);
// A private call's banner over that call's own screen, on a display so low its box would cover the caller: the screen
// says as much (who calls, that the call is to us), so the banner waits for the end of the call
static bool call_says_banner(const radio_view_t *v, const ui_state_t *s)
{
	return s->banner.kind == UI_BANNER_PRIVATE && gfx_height() < UI_TALL_PX && v->state == RS_RX && dmr_call_screen(v) &&
	       !v->dmr.call.group && v->dmr.call.src == s->banner.id;
}
#else
#define call_says_banner(v, s)	false
#endif

#if CONFIG_SIGNAL_METER
#if CONFIG_SIGNAL_SLOPE
// A tall display gives the hill of a call more than the hint row: the rows above stop short of it
#define HILL_MIN_H	300
#define HILL_EXTRA	30
static bool hill_tall(const radio_view_t *v, const ui_state_t *s)
{
	return gfx_height() >= HILL_MIN_H && v->state == RS_RX && !s->large_text && s->toast == NULL &&
	       s->banner.kind == UI_BANNER_NONE && !s->locked && !s->entry;
}
#endif
// Only Home calls this: a menu, modal, or emergency screen owns its own bottom row.
static void draw_receive_signal(const radio_view_t *v, const ui_state_t *s)
{
	if (s->large_text || s->toast != NULL || (s->banner.kind != UI_BANNER_NONE && !call_says_banner(v, s)) ||
	    s->locked || s->entry ||
	    v->state == RS_TX || v->state == RS_TX_DENIED)
		return;
	int16_t raw = v->display_rssi_dbm;
	uint32_t hz = v->ch.rx_hz;
	bool valid = v->display_rssi_hz == hz && raw != 0 && (uint32_t)(s->now_ms - v->display_rssi_ms) < 2000u;
	char prefix[8] = "";
#if CONFIG_DUAL_WATCH
	if (s->dual.on) {
		if (s->dual.rx == UI_DUAL_NONE)
			return;
		const ui_dual_pane_t *p = &s->dual.pane[s->dual.rx];
		if (!p->rx)
			return;
		raw = p->rssi_dbm;
		valid = p->rssi_valid;
		hz = p->rx_hz;
		strcpy(prefix, s->dual.rx ? "B " : "A ");
		if (s->dual.pane[0].rx && s->dual.pane[1].rx)
			strcpy(prefix, s->dual.rx ? "B* " : "A* ");
	} else
#endif
	if (v->state != RS_RX && !(v->state == RS_IDLE && v->monitor && v->ch.mode == RADIO_MODE_FM))
		return;
	int dbm = ui_signal_correct(raw, ui_svc_setting_get(hz < 300000000u ? UI_SET_RSSI_VHF : UI_SET_RSSI_UHF));
	uint8_t n = valid ? ui_signal_segments(dbm) : 0;
	char strength[16], value[16];
	sbuf_t b;
	sb_init(&b, strength, sizeof strength);
	sb_str(&b, prefix);
	if (!valid)
		sb_str(&b, "--");
	else if (dbm > -93) {
		sb_chr(&b, '+');
		sb_u32(&b, (uint32_t)(dbm + 93), 1);
	} else {
		sb_chr(&b, 'S');
		sb_u32(&b, n, 1);
	}
	sb_init(&b, value, sizeof value);
	if (valid)
		sb_i32(&b, dbm);
	else
		sb_str(&b, "--");
	const font_t *f = ui_layout.tiny;
	int y = ui_layout.hint_y;
	int left = 6 * f->w;
	int right = gfx_width() - gfx_text_width(f, value);
	int pitch = (right - f->w - left) / 13;
	if (pitch < 2)
		return;
	gfx_fill(0, y, gfx_width(), gfx_height() - y, ui_col.bg);
	int ty = CONFIG_SIGNAL_SLOPE && gfx_height() >= 100 ? gfx_height() - f->h : y;
	gfx_text(f, 0, ty, strength, ui_col.fg);
	gfx_text(f, right, ty, value, ui_col.fg);
	int h = f->h >= 12 ? 9 : 7, cy = y + (f->h - h) / 2;
#if CONFIG_SIGNAL_SLOPE
	// A hill: each step higher than the one before, all on one ground line. A short display has no room for one
	bool hill = gfx_height() >= 100;
	const int low = 4, ground = gfx_height() - 1, top = gfx_height() - y - 2;
#endif
	for (uint8_t i = 0; i < 13; i++) {
#if CONFIG_SIGNAL_SLOPE
		if (hill) {
			h = low + (top - low) * i / 12;
			cy = ground - h;
		}
#endif
		int x = left + i * pitch, cw = pitch - 1;
		color_t c = gfx_bpp() == 1 ? ui_col.fg : i < 9 ? ui_col.rx : i < 11 ? ui_col.warn : ui_col.tx;
		if (i < n) {
			if (gfx_bpp() == 1 && i < 9)
				gfx_rect(x, cy, cw, h, c);
			else
				gfx_fill(x, cy, cw, h, c);
		} else if (gfx_bpp() == 1)
			gfx_hline(x, cy + h - 1, cw, ui_col.line);
		else
			gfx_rect(x, cy, cw, h, ui_col.line);
	}
}
#else
#define draw_receive_signal(v, s) ((void)0)
#endif

// --- shared pieces ---

const char *ui_power_name(uint8_t p, uint32_t tx_hz)
{
	return board_power_name(p, tx_hz);
}

uint8_t ui_default_power(void)
{
	int32_t p = ui_svc_setting_get(UI_SET_MASTER_POWER);
	if (p >= 0 && p < board.power_count)
		return (uint8_t)p;
	return board.power_default < board.power_count ? board.power_default : board.power_count ? board.power_count - 1u : 0;
}

static uint8_t channel_power(const radio_view_t *v)
{
	return v->ch.power >= board.power_count ? ui_default_power() : v->ch.power;
}

bool ui_power_temporary(const radio_view_t *v)
{
	return v->power != channel_power(v);
}

void ui_bands_text(char *out, size_t len, bool tx)
{
	sbuf_t b;
	sb_init(&b, out, len);
	for (int i = 0; i < board_band_count(); i++) {
		if (tx && !board.bands[i].tx)
			continue;	// a TX refusal lists only where it can transmit, not the receive-only ranges
		if (b.p != out)
			sb_chr(&b, ' ');
		sb_u32(&b, board.bands[i].lo_hz / 1000000u, 1);
		sb_chr(&b, '-');
		sb_u32(&b, board.bands[i].hi_hz / 1000000u, 1);
	}
}

static uint8_t rssi_bars(int16_t dbm)
{
	if (dbm >= -88) return 4;
	if (dbm >= -98) return 3;
	if (dbm >= -108) return 2;
	if (dbm >= -118) return 1;
	return 0;
}

// The mode word: AM where an FM channel or the VFO is received in AM (the air band); a channel of another kind
// (docs/spec/channel-modes.md) its kind's short name
static const char *mode_word(const radio_view_t *v)
{
	if (v->ch.kind != CODEPLUG_KIND_NONE) {
		return codeplug_kind_name(v->ch.kind);
	}
	return v->ch.mode == RADIO_MODE_FM && v->am ? "AM" : ui_mode_name(v->ch.mode);
}

#if CONFIG_DUAL_WATCH
// The same for a dual watch pane, from the channel picked for it (the receiver may be on the other one)
static const char *dual_mode_word(const ui_dual_pane_t *p)
{
	return p->am ? "AM" : ui_mode_name(p->mode);
}
#endif

// Status strip (P2): state pill, mode, monitor, lock, unread messages, signal, battery.
// A titled screen (prefix and / or name) on a display under UI_TALL_PX high merges its title into the strip
// (wireframes 160x128 and 128x64): the pill shows only while not idle, the signal bars and the battery give way to the
// title (Home shows the battery; the low battery banner warns on any screen). The prefix ("Quick") is kept whole; only
// the name is shortened, from the middle. On tall displays the strip stays whole and the title gets its own row below
// it. Either way the title is centered. Returns the y where content starts.
uint32_t ui_strip_draws;
uint32_t ui_hint_draws;

// The GPS icon: a satellite dish, its rim up and to the right. Hollow while the GPS is off, solid while it searches;
// with a fix the feed arm and two waves join it. The shape, not a color, tells them apart on every panel. Drawn by
// hand at the heights of the strip's signal bars, since a dish drawn from lines muddies below 13 pixels. The width
// keeps the waves' room, so the strip doesn't move when a fix comes
#if CONFIG_GPS
// The rows, bit x of a row is pixel x: each dish's bowl (h rows), then its feed arm and waves from the top row down,
// only as many rows as they reach
static const uint32_t gps_rows[] = {
	// 6 px: bowl, feed, waves
	0x0, 0x1, 0x3, 0x7, 0xf, 0x1e,
	0x20, 0x10, 0x8,
	0x280, 0x500, 0x500, 0x280,
	// 8 px: bowl, feed, waves
	0x0, 0x3, 0x7, 0xf, 0x1f, 0x3f, 0x7e, 0x3c,
	0xc0, 0x20, 0x10,
	0xa00, 0x500, 0xa00, 0xa00, 0x500,
	// 11 px: bowl, feed, waves
	0x0, 0x0, 0x2, 0x7, 0xf, 0x1f, 0x3f, 0x7f, 0xfe, 0xfc, 0x30,
	0x600, 0x300, 0x80, 0x40, 0x20,
	0x9000, 0x12000, 0x12000, 0x12000, 0x9000,
	// 13 px: bowl, feed, waves
	0x0, 0x0, 0x0, 0x2, 0x7, 0xf, 0x1f, 0x3f, 0x7f, 0xff, 0x1ff, 0x3fe, 0x1fc,
	0x0, 0xc00, 0xe00, 0x300, 0x80, 0x40, 0x20,
	0x0, 0x12000, 0x24000, 0x24000, 0x48000, 0x24000, 0x24000, 0x12000,
};
typedef struct {
	uint8_t h, w;		// height; width, the waves' room kept
	uint8_t feed, waves;	// rows of each in gps_rows after the bowl
	uint8_t at;		// the bowl's first row in gps_rows
} gps_glyph_t;
static const gps_glyph_t gps_glyphs[] = {
	{ 6, 11, 3, 4, 0 },
	{ 8, 12, 3, 5, 13 },
	{ 11, 17, 5, 5, 29 },
	{ 13, 19, 7, 8, 50 },
};

// The tallest dish no taller than h, the bars' height, so it keeps the strip's top margin (the smallest below that)
static const gps_glyph_t *gps_glyph(int h)
{
	const gps_glyph_t *g = &gps_glyphs[0];
	for (size_t i = 1; i < sizeof gps_glyphs / sizeof gps_glyphs[0]; i++)
		if (gps_glyphs[i].h <= h)
			g = &gps_glyphs[i];
	return g;
}

// Hollow: only the bowl's edge, the pixels with a side open
static void gps_icon(int x, int y, const gps_glyph_t *g, uint8_t state, color_t fg)
{
	const uint32_t *bowl = &gps_rows[g->at], *feed = bowl + g->h, *waves = feed + g->feed;
	for (int r = 0; r < g->h; r++) {
		uint32_t row = bowl[r];
		if (state == UI_GPS_OFF) {
			uint32_t up = r > 0 ? bowl[r - 1] : 0, down = r + 1 < g->h ? bowl[r + 1] : 0;
			row &= ~(up & down & (row << 1) & (row >> 1));
		}
		if (state == UI_GPS_FIX)
			row |= (r < g->feed ? feed[r] : 0) | (r < g->waves ? waves[r] : 0);
		for (int c = 0; c < g->w; c++)
			if (row & (1u << c))
				gfx_pixel(x + c, y + r, fg);
	}
}
#endif

// Repeat, talkaround (direct) or reverse, as the status strip and the key's toast show them
const char *ui_split_word(uint8_t split)
{
	static const tr_id_t words[RADIO_SPLIT_COUNT] = { TRN(TOP_CHIP_REPEAT, "RPT"), TRN(TOP_CHIP_TALKAROUND, "DIR"),
							  TRN(TOP_CHIP_REVERSE, "RVS") };
	return tr(words[split < RADIO_SPLIT_COUNT ? split : 0]);
}

// A word after the mode, with a space either side, where the strip has room for it: measured, since a translation may
// be longer than the English
static bool strip_fits(const font_t *f, int lx, int rx, const char *word)
{
	return lx + gfx_text_width(f, word) + 2 * f->w <= rx;
}

// The pill shows st instead of v->state: the hotspot screen shows what the hotspot does without a copy of the whole
// view on the UI task's stack (the UI task's deepest path, stack check). mode, when not NULL, is the mode word instead
// of the channel's (the hotspot's M17 mode, while the radio core still has the board in DMR). The zone scan summary
// hides the changing mode and signal bars. Its title serves as the scan indicator.
static int draw_top_as(const radio_view_t *v, radio_state_t st, const ui_state_t *s, const char *prefix, const char *name,
		       const char *mode, bool scan_summary)
{
	ui_strip_draws++;
	const ui_layout_t *L = &ui_layout;
	const font_t *f = L->small;
	int w = gfx_width();
	int ph = f->h;		// the pill: one text cell high
	bool titled = prefix != NULL || name != NULL;
	bool merged = titled && gfx_height() < UI_TALL_PX;
	const char *word = TR(TOP_STATE_IDLE, "IDLE");
	color_t pbg = ui_col.idle, pfg = ui_col.idle_fg;
	// FM with the monitor holding the squelch open shows RX, as the green LED does (radio_sm.c outputs()); MON stays
	// beside the mode
	if (st == RS_IDLE && v->monitor && v->ch.mode != RADIO_MODE_DMR)
		st = RS_RX;
#if CONFIG_DUAL_WATCH
	if (st == RS_IDLE && s->dual.on && s->dual.rx != UI_DUAL_NONE)
		st = RS_RX;	// a channel's own receiver (two receivers) hears a call the view's one doesn't show
#endif
	switch (st) {
	case RS_RX: word = "RX"; pbg = ui_col.rx; pfg = ui_col.pill_dark_fg; break;
	case RS_TX: word = v->aprs_tx ? "TX APRS" : "TX"; pbg = ui_col.tx; break;
	case RS_TX_DENIED: word = TR(TOP_STATE_NO_TX, "NO TX"); pbg = ui_col.warn; pfg = ui_col.pill_dark_fg; break;
	default: break;
	}
	if (gfx_bpp() == 1)
		pfg = ui_col.pill_fg;
	else if (pfg == pbg)	// high contrast: the idle pill is white, so its word is black
		pfg = ui_col.pill_dark_fg;
	// A filled strip (Settings > Display) draws on its own background in black, warnings in a dark shade that reads on
	// it (accent_apply); the idle pill turns inverse on it, RX / TX / NO TX keep their colors and words (P5)
	bool filled = CONFIG_UI_COLOR && ui_strip_fill && gfx_bpp() != 1;
	color_t sbg = filled ? ui_col.strip_bg : ui_col.bg, sfg = filled ? ui_col.pill_dark_fg : ui_col.fg;
	color_t swarn = filled ? ui_col.strip_warn : ui_col.warn;
	if (filled && st == RS_IDLE) {
		pbg = sfg;
		pfg = sbg;
	}
	gfx_fill(0, 0, w, L->strip_h, sbg);
	int x = 0;
	if (!merged || st != RS_IDLE) {
		if (filled) {
			// On the filled strip the pill is the strip's full height (a one-cell pill leaves a line of the
			// strip's color under it) against the bezel, its corners rounded by two pixels. Left of its middle the
			// strip is the screen's background, so no strip color shows beside the left end. On the right a black
			// edge follows the curve: RX, TX and NO TX are close in lightness to every strip color (NO TX on orange
			// nearly equal)
			int pad = f->w >= 8 ? 4 : 3, h = L->strip_h;
			int pw = gfx_text_width(f, word) + 2 * pad;
			gfx_fill(0, 0, pw / 2, h, ui_col.bg);
			gfx_fill(2, 0, pw - 4, h, pbg);
			for (int e = 0; e < 2; e++) {	// the rounded ends, and the edge: the two corner steps and the end
				gfx_vline(1 - e, 1 + e, h - 2 - 2 * e, pbg);
				gfx_vline(pw - 2 + e, 1 + e, h - 2 - 2 * e, pbg);
				gfx_pixel(pw - 2 + e, e, sfg);
				gfx_pixel(pw - 2 + e, h - 1 - e, sfg);
			}
			gfx_vline(pw, 2, h - 4, sfg);
			gfx_text(f, pad, (ph - f->h + 1) / 2, word, pfg);
			x = pw + 1 + f->w / 2;
		} else {
			x = gfx_pill(f, 0, 0, ph, word, pfg, pbg) + f->w / 2;
		}
	}
	int ty = (ph - f->h + 1) / 2;

	// Right side, right to left: battery %, battery icon, signal bars, unread messages, lock
	sbuf_t b;
	int rx = w;
	if (!merged) {
		color_t bc = sfg;
		if (!s->no_battery) {
			char pct[6];
			sb_init(&b, pct, sizeof pct);
			sb_u32(&b, s->battery_pct, 1);
			sb_chr(&b, '%');
			rx -= gfx_text_width(f, pct);
			// Settings > Power saving > Low battery warning
			uint8_t low = s->low_batt_pct ? s->low_batt_pct : 15;
			bc = s->battery_pct <= low ? swarn : sfg;
			gfx_text(f, rx, ty, pct, bc);
		}
		int bh = f->ascent - 2 < 5 ? 5 : f->ascent - 2;
		int bw = bh * 2;
		if (!s->no_battery) {
			rx -= bw + 2;
			gfx_icon_battery(rx, ty + f->ascent - bh, bw, bh, s->battery_pct, sfg, bc);
		}
		if (!scan_summary) {
			int sw = bh + 4;
			rx -= sw + f->w / 2;
			gfx_icon_bars(rx, ty + f->ascent - bh - 1, sw, bh + 1, 4, rssi_bars(v->rssi_dbm),
				sfg, filled ? ui_col.idle : ui_col.line);
		}
#if CONFIG_GPS
		if (s->gps != UI_GPS_NONE) {
			const gps_glyph_t *g = gps_glyph(bh + 1);
			rx -= g->w + f->w / 2;
			gps_icon(rx, ty + f->ascent - g->h, g, s->gps, sfg);
		}
#endif
	}
	// Icons one cell high, drawn from lines: an envelope with the unread count, a padlock while the keys are locked
	int ih = f->ascent - 2 < 5 ? 5 : f->ascent - 2, iy = ty + f->ascent - ih;
	if (s->unread) {
		char m[4];
		sb_init(&b, m, sizeof m);
		sb_u32(&b, s->unread > 9 ? 9 : s->unread, 1);
		rx -= gfx_text_width(f, m) + f->w / 2;
		gfx_text(f, rx, ty, m, swarn);
		int ew = ih * 3 / 2;
		rx -= ew + 1;
		gfx_rect(rx, iy, ew, ih, swarn);
		for (int i = 1; i <= ew / 2; i++) {	// the flap: two diagonals meeting in the middle
			gfx_pixel(rx + i, iy + i * (ih - 2) / (ew / 2), swarn);
			gfx_pixel(rx + ew - 1 - i, iy + i * (ih - 2) / (ew / 2), swarn);
		}
	}
	if (s->locked) {
		int lw = ih - ih / 4;
		rx -= lw + f->w / 2;
		gfx_fill(rx, iy + ih / 2, lw, ih - ih / 2, swarn);		// body
		gfx_rect(rx + 1, iy, lw - 2, ih / 2 + 1, swarn);		// shackle
	}

	if (merged) {
		color_t dim = ui_col.dim;
		if (filled)
			ui_col.dim = sfg;	// the title's prefix, normally dim, in the strip's one text color
		ui_draw_title(f, x, ty, (rx < w ? rx - f->w / 2 : w) - x, prefix, name, sfg);
		ui_col.dim = dim;
		return L->strip_h;
	}
	// Left side: the mode, and one mode word when there is room for it with a space either side. In dual watch the
	// mode is the selected channel's (the tuned one alternates) and the word is DUAL
	const char *mw = scan_summary ? "" : mode != NULL ? mode : mode_word(v);
#if CONFIG_DUAL_WATCH
	if (s->dual.on && !v->aprs_tx)
		mw = dual_mode_word(&s->dual.pane[s->dual.sel]);
#endif
	if (v->aprs_tx)
		mw = "FM";
#if CONFIG_REPEATER_OPERATION
	const char *repeater_word = v->repeater_operation == RADIO_REPEATER_REVERSE ? TR(TOP_CHIP_REPEATER_REVERSE, "RVS") :
				    TR(TOP_CHIP_TALKAROUND, "DIR");
#endif
	color_t mode_c = sfg;
#if CONFIG_HOME_COLORS
	if (gfx_bpp() != 1 && ui_theme != UI_THEME_NIGHT && ui_theme != UI_THEME_HIGH_CONTRAST)
		mode_c = filled || ui_theme == UI_THEME_LIGHT ? RGB565(104, 48, 200) : RGB565(184, 150, 255);
#endif
	int lx = gfx_text(f, x, ty, mw, mode_c);
	// The knob steps zones (its job now: Settings > Keys > Knob, Selector toggle or Knob zones): first, so it shows
	// beside any other word
	if (s->knob == UI_KNOB_ZONE && strip_fits(f, lx, rx, TR(TOP_CHIP_ZONE, "ZONE")))
		lx = gfx_text(f, lx + f->w, ty, TR(TOP_CHIP_ZONE, "ZONE"), swarn);
	else if (CONFIG_DMR && s->knob == UI_KNOB_TALKGROUP && strip_fits(f, lx, rx, "TG"))
		lx = gfx_text(f, lx + f->w, ty, "TG", swarn);
#if CONFIG_DUAL_WATCH
	if (s->dual.on && !v->aprs_tx && strip_fits(f, lx, rx, TR(TOP_CHIP_DUAL, "DUAL")))
		lx = gfx_text(f, lx + f->w, ty, TR(TOP_CHIP_DUAL, "DUAL"), swarn);
	else
#endif
	if (s->scanning && !scan_summary && strip_fits(f, lx, rx, TR(TOP_CHIP_SCAN, "SCAN")))
		lx = gfx_text(f, lx + f->w, ty, TR(TOP_CHIP_SCAN, "SCAN"), swarn);
#if CONFIG_DMR_ROAMING
	else if (v->roam.state == RROAM_STATE_SEARCH && strip_fits(f, lx, rx, TR(TOP_CHIP_ROAM, "ROAM")))
		lx = gfx_text(f, lx + f->w, ty, TR(TOP_CHIP_ROAM, "ROAM"), swarn);	// searching the zone's sites
#endif
#if CONFIG_REPEATER_OPERATION
	else if (!v->aprs_tx && v->repeater_operation != RADIO_REPEATER_NORMAL &&
		 strip_fits(f, lx, rx, repeater_word))
		lx = gfx_text(f, lx + f->w, ty, repeater_word, swarn);
#endif
	// Talkaround and reverse: the frequencies aren't the channel's (radio-features.md 6.3)
	else if (v->split != RADIO_SPLIT_OFF && !v->aprs_tx && strip_fits(f, lx, rx, ui_split_word(v->split)))
		lx = gfx_text(f, lx + f->w, ty, ui_split_word(v->split), swarn);
	else if (v->monitor && !v->aprs_tx && strip_fits(f, lx, rx, "MON"))
		lx = gfx_text(f, lx + f->w, ty, "MON", swarn);
#if CONFIG_USB_NETWORK && CONFIG_HOSTLINK
	// USB as a network adapter (Tools > USB network): the serial tools are off. IP, and once the PC has the link up an
	// up and a down arrow right after it, as a phone shows its data link. The arrows stand close, each head beside the
	// other's shaft, so the shafts stop short of the other arrow's head: 3 * hw + 3 columns, at least 6 rows (on the
	// smallest font a shorter shaft reads as a cross). Room as for the other words, a space either side
	else if (s->usb_net != UI_USB_NET_OFF) {
		int hw = f->w >= 8 ? f->w / 4 : 1;	// a barb's width
		int aw = s->usb_net == UI_USB_NET_UP ? 3 * hw + 3 : 0;	// the arrows; the glyph cell's own margin before them
		if (lx + gfx_text_width(f, "IP") + aw + 2 * f->w <= rx) {
			lx = gfx_text(f, lx + f->w, ty, "IP", swarn);
			if (aw) {
				int ah = ih < 6 ? 6 : ih, ay = iy + ih - ah;	// the arrows' height and top, on the icons' baseline
				int ax = lx + hw, bx = ax + hw + 2, sh = ah - hw - 1;	// the shafts, up and down; shaft length
				gfx_vline(ax, ay, sh, swarn);
				gfx_vline(bx, ay + ah - sh, sh, swarn);
				for (int i = 1; i <= hw; i++) {
					gfx_pixel(ax - i, ay + i, swarn);
					gfx_pixel(ax + i, ay + i, swarn);
					gfx_pixel(bx - i, ay + ah - 1 - i, swarn);
					gfx_pixel(bx + i, ay + ah - 1 - i, swarn);
				}
				lx += aw;
			}
		}
	}
#endif
	if (!titled)
		return L->strip_h;
	// Tall display: the title on its own row, underlined
	int y = L->strip_h;
	gfx_fill(0, y, w, f->h + 2, ui_col.bg);
	ui_draw_title(f, 0, y + 1, w, prefix, name, ui_col.fg);
	gfx_hline(0, y + f->h + 1, w, ui_col.line);
	return y + f->h + 2;
}

int ui_draw_top(const radio_view_t *v, const ui_state_t *s, const char *prefix, const char *name)
{
	return draw_top_as(v, v->state, s, prefix, name, NULL, false);
}

// The prefix (dim when a name follows) and the name, centered on the screen and moved as little as needed to stay
// within x .. x + max_w (the pill, the lock and the unread count share the merged strip). Both are fitted first, so a
// shortened title fills its space
void ui_draw_title(const font_t *f, int x, int y, int max_w, const char *prefix, const char *name, color_t c)
{
	char pfit[48] = "", nfit[48] = "";
	int pw = 0, gap = 0, nw = 0, room = max_w;
	if (prefix != NULL) {
		gfx_text_fit(f, prefix, room, pfit, sizeof pfit);
		pw = gfx_text_width(f, pfit);
		room -= pw + f->w;
		if (room < 3 * f->w)
			name = NULL;	// no room for the name after the prefix
		else if (name != NULL)
			gap = f->w;
	}
	if (name != NULL) {
		gfx_text_fit(f, name, room, nfit, sizeof nfit);
		nw = gfx_text_width(f, nfit);
	}
	int tw = pw + gap + nw;
	int tx = (gfx_width() - tw) / 2;
	if (tx + tw > x + max_w)
		tx = x + max_w - tw;
	if (tx < x)
		tx = x;
	if (prefix != NULL)
		tx = gfx_text(f, tx, y, pfit, name != NULL ? ui_col.dim : c) + gap;
	if (name != NULL)
		gfx_text(f, tx, y, nfit, c);
}

static const char *wrap_line(const font_t *f, const char *t, int max_w, char *line, size_t cap);
static int wrap_lines(const font_t *f, const char *t, int max_w, int max, char lines[][64], bool preview);

// An overlay's top edge (banner, two-line toast) moved up to a gap between lines of what is under it, so it never
// cuts a line of text in half: the first row at or above y whose row above is all one color (background, or the
// edge of a focus bar), at most one line up
static int overlay_top(int y)
{
	int w = gfx_width();
	for (int t = y; t > 0 && t > y - ui_layout.large->h - 2; t--) {
		color_t c = gfx_get_pixel(0, t - 1);
		int x = 1;
		while (x < w && gfx_get_pixel(x, t - 1) == c)
			x++;
		if (x == w)
			return t;
	}
	return y;
}

// Split a hint into the Back group (it starts with the Back key's name, "Back" or its translation) and the rest,
// joined by two spaces
static void hint_split(const char *text, char *left, size_t lcap, char *right, size_t rcap)
{
	size_t ln = 0, rn = 0;
	const char *back = TR(HINT_BACK, "Back");
	size_t bn = strlen(back);
	right[0] = 0;
	for (const char *g = text; *g;) {
		const char *end = strstr(g, "  ");
		size_t n = end != NULL ? (size_t)(end - g) : strlen(g);
		if (rn == 0 && n >= bn && strncmp(g, back, bn) == 0 && n < rcap) {
			memcpy(right, g, n);
			right[n] = 0;
			rn = n;
		} else if (ln + n + 3 < lcap) {
			if (ln) {
				left[ln++] = ' ';
				left[ln++] = ' ';
			}
			memcpy(left + ln, g, n);
			ln += n;
		}
		g += n;
		while (*g == ' ')
			g++;
	}
	left[ln] = 0;
}

static bool alt_mark(char c)
{
	return c == TEXT_ALT_OPEN[0] || c == TEXT_ALT_NEXT[0] || c == TEXT_ALT_CLOSE[0];
}

static bool board_has_digits(void)
{
	for (uint8_t i = 0; board.keymap != NULL && i < board.keymap_len; i++) {
		if (board.keymap[i].short_action >= ACT_DIGIT_0 && board.keymap[i].short_action <= ACT_DIGIT_9)
			return true;
	}
	return false;
}

// Hints and toasts are written for a keypad: "*" and "#" name the QUICK and CONTEXT keys, and a hint group may start
// with a digit ("0-9 find"). On a radio without them (ui.md 1) a "*" or "#" standing alone becomes the board's own
// key name (board.quick_label / context_label: "P1 Quick"; "hold *" is the key lock, board.lock_label when set), and in a hint (not a toast, whose numbers are values) a
// group that starts with a digit goes, so no hint names a key the radio doesn't have. Text for a keypad radio comes
// back unchanged
static const char *key_names(const char *text, char *out, size_t cap, bool hint)
{
	bool digits = board_has_digits() || !hint;
	if (text == NULL || cap == 0 || (digits && board.quick_label == NULL && board.context_label == NULL))
		return text;
	size_t n = 0;
	for (const char *p = text; *p && n + 1 < cap; p++) {
		bool start = p == text || alt_mark(p[-1]) || (p - text >= 2 && p[-1] == ' ' && p[-2] == ' ');
		if (start && !digits && *p >= '0' && *p <= '9' && (p[1] == ' ' || p[1] == 0)) {
			// Drop the group and one of the two-space separators around it
			while (p[1] && !alt_mark(p[1]) && !(p[1] == ' ' && p[2] == ' '))
				p++;
			if (n >= 2 && out[n - 1] == ' ' && out[n - 2] == ' ')
				n -= 2;
			else if (p[1] == ' ' && p[2] == ' ')
				p += 2;
			continue;
		}
		bool alone = (p == text || p[-1] == ' ' || alt_mark(p[-1])) && (p[1] == 0 || p[1] == ' ' || alt_mark(p[1]));
		bool held = p - text >= 5 && memcmp(p - 5, "hold ", 5) == 0 && board.lock_label != NULL;
		const char *sub = !alone ? NULL : *p == '*' ? (held ? board.lock_label : board.quick_label) :
			*p == '#' ? board.context_label : NULL;
		if (sub == NULL) {
			out[n++] = *p;
			continue;
		}
		while (*sub && n + 1 < cap)
			out[n++] = *sub++;
	}
	out[n] = 0;
	return out;
}

// The hint row. Hints are groups separated by two spaces ("OK open  # more  Back"); the group for the Back key
// ("Back", "Back keeps", ...) is pinned to the right edge, under the key, and the others run from the left. A hint may
// hold text alternates (font.h): the longest form that fits is used. A toast is centered; one too long for the row
// takes a second line above it, so it is never shortened
void ui_draw_hint(const char *text, bool toast)
{
#if CONFIG_VOLUME_BAR
	ui_hint_draws++;
#endif
	// The key names go into each alternate once it is picked, in buffers this function has anyway: no static (RAM is
	// tight on some radios) and no more stack (the UI task's deepest chain runs through here, docs/dev/stack-check.md)
	const ui_layout_t *L = &ui_layout;
	const font_t *f = L->small;
	int w = gfx_width();
	char fit[64];
	color_t bg = toast ? ui_col.fg : ui_col.hint_bg;
	color_t fg = toast ? ui_col.bg : ui_col.dim;
	if (gfx_bpp() == 1 && !toast)
		fg = ui_col.fg;
	if (toast) {
		char first[64], second[64];	// second holds the raw alternate until the key names are in first
		const char *line = first;	// the alternate with the key names: first, or second when there were none
		bool more = true;
		// One line in the longest alternate that fits it, else two lines of the first
		for (int level = 0; more; level++) {
			gfx_text_alt(text, level, second, sizeof second, &more);
			line = key_names(second, first, sizeof first, false);
			if (gfx_text_width(f, line) <= w - 2)
				break;
		}
		if (gfx_text_width(f, line) > w - 2) {
			gfx_text_alt(text, 0, second, sizeof second, &more);
			line = key_names(second, first, sizeof first, false);
		}
		if (line != first) {
			memcpy(first, second, sizeof first);	// the rest below may point into it, and second is reused
		}
		const char *rest = wrap_line(f, first, w - 2, fit, sizeof fit);
		int y = L->hint_y, top = y;
		second[0] = 0;
		if (*rest) {
			// Two lines: the first ends at a word, the rest goes below it
			size_t n = strlen(rest);
			n = n < sizeof second - 1 ? n : sizeof second - 1;
			memcpy(second, rest, n);
			second[n] = 0;
			y -= f->h;
			top = overlay_top(y);
		}
		gfx_fill(0, top, w, gfx_height() - top, bg);
		gfx_text(f, (w - gfx_text_width(f, fit)) / 2, y, fit, fg);
		if (second[0]) {
			gfx_text_fit(f, second, w - 2, fit, sizeof fit);
			gfx_text(f, (w - gfx_text_width(f, fit)) / 2, y + f->h, fit, fg);
		}
		return;
	}
	gfx_fill(0, L->hint_y, w, gfx_height() - L->hint_y, bg);
	if (gfx_bpp() == 1)
		gfx_hline(0, L->hint_y, w, ui_col.line);
	// The longest alternate whose groups fit side by side (or the shortest there is)
	char form[64], left[64], right[24];
	bool more = true;
	int lw = 0, rw = 0;
	for (int level = 0; more; level++) {
		gfx_text_alt(text, level, form, sizeof form, &more);
		hint_split(key_names(form, fit, sizeof fit, true), left, sizeof left, right, sizeof right);
		lw = gfx_text_width(f, left);
		rw = gfx_text_width(f, right);
		if (lw + (rw && lw ? f->w : 0) + rw <= w)
			break;
	}
	// Still too wide: the last groups on the left go, whole, before anything is shortened
	while (lw + (rw && lw ? f->w : 0) + rw > w) {
		char *cut = NULL;
		for (char *p = strstr(left, "  "); p != NULL; p = strstr(p + 1, "  "))
			cut = p;
		if (cut == NULL)
			break;
		*cut = 0;
		lw = gfx_text_width(f, left);
	}
	int margin = lw + (rw && lw ? f->w : 0) + rw <= w - 2 ? 1 : 0;
	if (rw > w - 2 * margin)
		rw = w - 2 * margin;
	if (right[0]) {
		gfx_text_fit(f, right, rw, fit, sizeof fit);
		gfx_text(f, w - margin - gfx_text_width(f, fit), L->hint_y, fit, fg);
	}
	if (left[0]) {
		gfx_text_fit(f, left, w - 2 * margin - (right[0] ? rw + f->w : 0), fit, sizeof fit);
		gfx_text(f, margin, L->hint_y, fit, fg);
	}
}

// --- boot splash ---

// The mark: a hexagon with a skyline behind a handheld radio, signal arcs either side of its antenna. It is drawn
// per pixel from shapes laid out on a 1024 grid (hex radius 482, center 512,512), so it scales to every display class
// with no bitmap. Six flat colors fit the 16-entry palette of a 4 bpp panel. On a 1 bpp panel the hexagon is solid ink
// with the radio and arcs cut out of it, and a small mark has one arc a side, so the strokes stay a pixel or more

static const color_t ORANGE = RGB565(242, 96, 31), SKY = RGB565(203, 74, 24), CREAM = RGB565(255, 243, 220),
	BROWN = RGB565(59, 23, 9), AMBER = RGB565(255, 179, 71), PEACH = RGB565(255, 217, 168);

#if RFOUNDRY_PRODUCT_MARK
#include "product_mark.h"
#endif

static bool in_rrect(int px, int py, int x, int y, int w, int h, int r)
{
	if (px < x || px >= x + w || py < y || py >= y + h)
		return false;
	int cx = px < x + r ? x + r : px >= x + w - r ? x + w - r - 1 : px;
	int cy = py < y + r ? y + r : py >= y + h - r ? y + h - r - 1 : py;
	return (px - cx) * (px - cx) + (py - cy) * (py - cy) <= r * r;
}

// The color at one point of the 1024 grid, or -1 outside the hexagon
static int mark_color(int X, int Y, bool mono, bool small)
{
	color_t ink = ui_col.fg, paper = ui_col.bg;
#if RFOUNDRY_PRODUCT_MARK
	(void)paper;
	(void)small;
	return product_mark_color(X, Y, mono, ink);
#endif
	int ax = X > 512 ? X - 512 : 512 - X, ay = Y > 512 ? Y - 512 : 512 - Y;
	if (ay * 1000 + ax * 577 > 482000 || ax > 417)
		return -1;
	// Radio: antenna and side knob, body, display, speaker slits and the key
	color_t body = mono ? paper : CREAM, det = mono ? ink : BROWN, scr = mono ? ink : AMBER;
	if (in_rrect(X, Y, 434, 193, 37, 311, 18) || in_rrect(X, Y, 553, 441, 46, 74, 14) || in_rrect(X, Y, 397, 482, 230, 370, 46)) {
		if (in_rrect(X, Y, 448, 532, 129, 63, 7))
			return scr;
		if (in_rrect(X, Y, 436, 519, 152, 89, 11))
			return det;
		for (int i = 0; i < 3; i++)
			if (in_rrect(X, Y, 436, 652 + 37 * i, 152, 15, 7))
				return det;
		if ((X - 512) * (X - 512) + (Y - 800) * (Y - 800) <= 23 * 23)
			return det;
		return body;
	}
	// Signal arcs, within 42 degrees of horizontal either side of the antenna, centered 452,286
	static const short ring[2][3][2] = { { { 76, 22 }, { 122, 20 }, { 168, 18 } }, { { 120, 60 }, { 0, 0 }, { 0, 0 } } };
	int dx = X - 452, dy = Y - 286, d2 = dx * dx + dy * dy, ady = dy < 0 ? -dy : dy, adx = dx < 0 ? -dx : dx;
	if (ady * 100 <= adx * 90) {
		for (int i = 0; i < 3; i++) {
			int r = ring[small][i][0], hw = ring[small][i][1] / 2;
			if (r && d2 >= (r - hw) * (r - hw) && d2 <= (r + hw) * (r + hw))
				return mono ? paper : PEACH;
		}
	}
	if (mono)
		return ink;
	// Skyline: a sawtooth roof, two chimneys, in a darker orange than the hexagon
	if (X >= 30 && X < 994) {
		int roof = 490 - 120 * ((X - 30) % 241) / 241;
		if (Y >= roof || (X >= 678 && X < 762 && Y >= 230 && Y < 260) || (X >= 690 && X < 750 && Y >= 250) ||
		    (X >= 223 && X < 267 && Y >= 270))
			return SKY;
	}
	return ORANGE;
}

// r = the hexagon's radius in pixels (the mark is 1.73 r wide and 2 r tall), centered on cx, cy
static void draw_mark(int cx, int cy, int r)
{
	bool mono = gfx_bpp() == 1, small = mono && r < 26;
	for (int dy = -r; dy < r; dy++) {
		for (int dx = -r; dx < r; dx++) {
			int c = mark_color(512 + (2 * dx + 1) * 241 / r, 512 + (2 * dy + 1) * 241 / r, mono, small);
			if (c >= 0)
				gfx_pixel(cx + dx, cy + dy, (color_t)c);
		}
	}
}

// The wordmark (product.h): the accent part in the accent color, the rest in the text color, at x; returns its width
static int wordmark_at(const font_t *f, int x, int y)
{
	int w1 = gfx_text_width(f, RFOUNDRY_WORDMARK_ACCENT) + (RFOUNDRY_WORDMARK_REST[0] != '\0');
	gfx_text(f, x, y, RFOUNDRY_WORDMARK_ACCENT, gfx_bpp() == 1 ? ui_col.fg : AMBER);
	gfx_text(f, x + w1, y, RFOUNDRY_WORDMARK_REST, ui_col.fg);
	return w1 + gfx_text_width(f, RFOUNDRY_WORDMARK_REST);
}

// The wordmark centered; returns its height
static int draw_wordmark(const font_t *f, int y)
{
	wordmark_at(f, (gfx_width() - gfx_text_width(f, RFOUNDRY_WORDMARK_ACCENT RFOUNDRY_WORDMARK_REST)) / 2, y);
	return f->h;
}

void ui_draw_splash(const char *board_name, const char *version, const char *line1, const char *line2)
{
	int w = gfx_width(), h = gfx_height();
	const ui_layout_t *L = &ui_layout;
	gfx_clear(ui_col.bg);

	const char *word = RFOUNDRY_WORDMARK_ACCENT RFOUNDRY_WORDMARK_REST;
	const font_t *wf = gfx_text_width(L->large, word) <= w - 4 ? L->large :
		gfx_text_width(L->medium, word) <= w - 4 ? L->medium : L->small;
	// The owner's lines (the CPS boot text): as large as fits, never dropped
	const char *lines[2] = { line1 != NULL ? line1 : "", line2 != NULL ? line2 : "" };
	int n_lines = (lines[0][0] != '\0') + (lines[1][0] != '\0');
	const font_t *lf = L->medium;
	for (int i = 0; i < 2; i++)
		if (gfx_text_width(lf, lines[i]) > w - 2)
			lf = L->small;

	// Footer: board and version, small and dim along the bottom. Too wide (a beta's name on a 128 px display): one
	// space between them, then the version alone
	const font_t *ff = L->tiny;
	char foot[48];
	static const char *const seps[] = { "  ", " ", NULL };
	for (int i = 0; i < 3; i++) {
		sbuf_t b;
		sb_init(&b, foot, sizeof foot);
		if (seps[i] != NULL) {
			sb_str(&b, board_name);
			sb_str(&b, seps[i]);
		}
		sb_str(&b, version);
		if (gfx_text_width(ff, foot) <= w)
			break;
	}
	int foot_y = h - ff->h;

	// Stack: mark, wordmark, rule, lines; centered in the space above the footer. The mark takes what is left
	int gap = h >= 200 ? 8 : h >= 100 ? 4 : 2;
	int text_h = wf->h + gap + (n_lines > 0 ? gap + n_lines * lf->h : 0);
	int avail = foot_y - gap - text_h - gap;
	int r = avail / 2;				// the mark is 2 r tall
	if (r > w * 3 / 10)
		r = w * 3 / 10;
	if (r > h * 3 / 10)
		r = h * 3 / 10;
	bool mark = r >= 20;		// smaller than this the radio is a smudge
	// Too short for the mark above the name (128x64): the mark left of the name instead, at the smallest size that
	// stays clear, with the name in the largest font that leaves it room. The owner's lines keep their size
	int side_r = 0, side_w = 0;
	if (!mark) {
		// The largest mark (14 px radius down to 10) whose row, with the name beside it, fits above the footer
		for (int sr = 14; sr >= 10 && side_r == 0; sr--) {
			int sw = sr * 173 / 100 + 4;
			const font_t *sf = gfx_text_width(L->medium, word) <= w - 4 - sw ? L->medium :
				gfx_text_width(L->small, word) <= w - 4 - sw ? L->small : NULL;
			int row_h = 2 * sr > (sf != NULL ? sf->h : 0) ? 2 * sr : (sf != NULL ? sf->h : 0);
			if (sf != NULL && text_h - wf->h + row_h <= foot_y - gap) {
				text_h += row_h - wf->h;
				side_r = sr;
				side_w = sw;
				wf = sf;
			}
		}
	}
	int mark_h = mark ? 2 * r : 0;
	int total = mark_h + (mark ? gap : 0) + text_h;
	int y = (foot_y - total) / 2;
	if (y < 0)
		y = 0;
	if (mark) {
		draw_mark(w / 2, y + r, r);
		y += mark_h + gap;
	}
	if (side_r > 0) {
		int sw = side_w, ww = gfx_text_width(wf, word);
		int x0 = (w - sw - ww) / 2, row_h = 2 * side_r > wf->h ? 2 * side_r : wf->h;
		draw_mark(x0 + (sw - 4) / 2, y + row_h / 2, side_r);
		wordmark_at(wf, x0 + sw, y + (row_h - wf->h) / 2);
		y += row_h;
	} else
		y += draw_wordmark(wf, y);
	gfx_hline(w / 2 - w / 6, y + gap / 2, w / 3, gfx_bpp() == 1 ? ui_col.fg : ORANGE);
	y += gap;
	if (n_lines > 0) {
		y += gap;
		for (int i = 0; i < 2; i++) {
			if (lines[i][0] == '\0')
				continue;
			gfx_text(lf, (w - gfx_text_width(lf, lines[i])) / 2, y, lines[i], ui_col.fg);
			y += lf->h;
		}
	}
	gfx_text(ff, (w - gfx_text_width(ff, foot)) / 2, foot_y, foot, ui_col.dim);
}

// --- Home ---

// The frequency being typed on Home: MHz digits, then decimals, with blanks for the next digits.
static void home_entry_text(const ui_state_t *s, char *buf, size_t len)
{
	sbuf_t b;
	sb_init(&b, buf, len);
	int dec = s->entry_len > UI_ENTRY_MHZ ? s->entry_len - UI_ENTRY_MHZ : 0;
	int show = dec < 3 ? 3 : dec;
	for (int i = 0; i < UI_ENTRY_MHZ + show; i++) {
		if (i == UI_ENTRY_MHZ)
			sb_chr(&b, '.');
		sb_chr(&b, i < s->entry_len ? s->entry_digits[i] : '_');
	}
}

#if CONFIG_DMR
static void draw_talk_dmr(const radio_view_t *v, bool label_first);
static void draw_chips_dmr(const radio_view_t *v, const ui_state_t *s);
#endif
#if CONFIG_P25 || CONFIG_NXDN
static void sb_talk_alts(sbuf_t *b, uint32_t id, bool private_call, const char *name, const char *tail, size_t room,
			 bool label_first);
#endif

#if CONFIG_HOME_COLORS
// Home's details each in a color of their own, to find by eye: where a transmission goes (the frequency, the talk
// target), how (the chips, the mode) and who was heard. Plain on a mono display, at night and in high contrast
static bool detail_plain(void)
{
	return gfx_bpp() == 1 || ui_theme == UI_THEME_NIGHT || ui_theme == UI_THEME_HIGH_CONTRAST;
}
static color_t where_color(void)
{
	return detail_plain() ? ui_col.fg : ui_theme == UI_THEME_LIGHT ? RGB565(0, 112, 112) : RGB565(72, 210, 210);
}
static color_t how_color(void)
{
	return detail_plain() ? ui_col.fg : ui_theme == UI_THEME_LIGHT ? RGB565(104, 48, 200) : RGB565(184, 150, 255);
}
static color_t who_color(void)
{
	return detail_plain() ? ui_col.fg : ui_theme == UI_THEME_LIGHT ? ui_col.priv : RGB565(255, 232, 64);
}
#else
#define where_color()	(ui_col.fg)
#define how_color()	(ui_col.fg)
#define who_color()	(ui_col.fg)
#endif

// The colors that mean something are drawn as they are on every screen, on a display with sixteen too
static void keep_colors(void)
{
	color_t c[GFX_KEEP_MAX];
	uint8_t n = 0;
	c[n++] = ui_col.warn;
	c[n++] = ui_col.tx;
	c[n++] = ui_col.rx;
	c[n++] = ui_col.priv;
	c[n++] = ui_col.fg;
	c[n++] = ui_col.dim;
	c[n++] = ui_col.focus;
	if (ui_strip_fill) {
		c[n++] = ui_col.strip_bg;
		c[n++] = ui_col.strip_warn;
	}
#if CONFIG_HOME_COLORS
	c[n++] = where_color();
	c[n++] = how_color();
	c[n++] = who_color();
#endif
	gfx_palette_keep(c, n);
}

static void draw_place(const radio_view_t *v, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	int w = gfx_width();
	char buf[40], fit[40];
	sbuf_t b;

	if (L->zone_y >= 0) {
		// Zone (or VFO and its step) left, position in the zone right
		char right[16];
		sb_init(&b, right, sizeof right);
		if (v->vfo) {
			sb_str(&b, TR(HOME_LABEL_STEP, "Step "));
			uint32_t st = v->vfo_step_hz;
			sb_u32(&b, st / 1000u, 1);
			if (st % 1000u) {
				sb_chr(&b, '.');
				sb_u32(&b, (st % 1000u) / 10u, 2);
				// trim a trailing zero: 12.50 -> 12.5
				if (b.p[-1] == '0') { b.p[-1] = 0; b.p--; }
			}
			sb_chr(&b, 'k');
		} else if (v->zone_size) {
			sb_u32(&b, v->zone_pos + 1u, 1);
			sb_chr(&b, '/');
			sb_u32(&b, v->zone_size, 1);
		}
		int rw = gfx_text_width(L->small, right);
		const char *left = v->vfo ? "VFO" : v->zone_name;
		if (v->vfo && v->ch.mode == RADIO_MODE_DMR && !v->ch.rx_only && v->ch.tx_hz != v->ch.rx_hz) {
			// A split VFO on DMR: the talk row names the target, so the TX frequency goes here (FM's talk row
			// already shows it). A frequency is never cut short: the step gives way, then "VFO"
			sb_init(&b, buf, sizeof buf);
			sb_str(&b, "VFO  TX ");
			sb_freq(&b, v->ch.tx_hz);
			left = buf;
			if (gfx_text_width(L->small, buf) + L->small->w + rw > w)
				rw = 0;
			if (gfx_text_width(L->small, buf) > w)
				left = buf + 5;	// "TX 433.5375"
		}
		if (rw)
			gfx_text(L->small, w - rw, L->zone_y, right, ui_col.dim);
		gfx_text_fit(L->small, left, w - rw - L->small->w, fit, sizeof fit);
		gfx_text(L->small, 0, L->zone_y, fit, v->vfo ? ui_col.warn : ui_col.fg);
	}

	int y = L->channel_y;
	int base = y + L->large->ascent;
	if (v->vfo || s->entry) {
		// The frequency large, the TX frequency in red while transmitting; while typing, the digits so far and
		// blanks for the rest
		bool tx = v->state == RS_TX && v->vfo;
		sb_init(&b, buf, sizeof buf);
		if (s->entry)
			home_entry_text(s, buf, sizeof buf);
		else
			sb_freq(&b, tx ? v->ch.tx_hz : v->ch.rx_hz);
		int x = gfx_text(L->large, 0, y, buf, s->entry ? ui_col.warn : tx ? ui_col.tx : where_color());
		if (x + L->small->w / 2 + gfx_text_width(L->small, "MHz") <= w)	// 5 decimals leave no room on 120 px
			gfx_text(L->small, x + L->small->w / 2, base - L->small->ascent, "MHz", ui_col.dim);
		if (L->zone_y < 0 && !s->entry)
			gfx_text(L->small, w - 3 * L->small->w, base - L->small->ascent, "VFO", ui_col.dim);
		return;
	}

	// Channel number (medium, dim) and name, baselines aligned. The name uses the largest font it fits in; only a name
	// too long even for the small font is shortened from the middle
	sb_init(&b, buf, sizeof buf);
	sb_u32(&b, v->channel_number, 1);
	int x = gfx_text(L->medium, 0, base - L->medium->ascent, buf, gfx_bpp() == 1 ? ui_col.dim : ui_col.chnum) +
		L->medium->w / 2;
	int avail = w - x;
	if (v->temporary)
		avail -= L->medium->w;
	const font_t *nf = L->large;
	const char *name = ui_channel_name(v);
	if (gfx_text_width(nf, name) > avail)
		nf = L->medium;
	if (gfx_text_width(nf, name) > avail)
		nf = L->small;
	gfx_text_fit(nf, name, avail, fit, sizeof fit);
	x = gfx_text(nf, x, nf == L->large ? y : base - nf->ascent, fit, ui_col.fg);
	if (v->temporary)
		gfx_text(L->medium, x, base - L->medium->ascent, GLYPH_DOT, ui_col.warn);
}

// Where a channel's TX goes, after its RX frequency: a repeater's offset ("+600k"), or in a satellite session the
// uplink itself after the arrow PTT shows ("\x82" 435.0036): a 290 MHz "offset" read as a fault (u128)
static void sb_tx_after_rx(sbuf_t *b, const radio_view_t *v)
{
	if (v->sat_session) {
		sb_str(b, GLYPH_ARROW);
		sb_freq(b, v->ch.tx_hz);
		return;
	}
	sb_split(b, v->ch.rx_hz, v->ch.tx_hz);
}

static void draw_talk(const radio_view_t *v, bool label_first)
{
#if CONFIG_DMR
	if (v->ch.mode == RADIO_MODE_DMR) {
		draw_talk_dmr(v, label_first);
		return;
	}
#else
	(void)label_first;
#endif
	const ui_layout_t *L = &ui_layout;
	const font_t *f = L->medium;
	char buf[96];	// a channel's three forms: up to 57 bytes ("1296.94375 MHz +300.125M" ...); a named talk group's four
	sbuf_t b;
	sb_init(&b, buf, sizeof buf);
	color_t c = ui_col.fg;
	bool arrow = true;
#if CONFIG_P25 || CONFIG_NXDN
	// the cells after the arrow: where a talk group's name is cut, as on DMR's talk line
	int cells = (gfx_width() - gfx_text_width(f, GLYPH_ARROW)) / f->w;
	size_t room = cells > 0 ? (size_t)cells : 0u;
#endif
	if (v->ch.mode == RADIO_MODE_DMR) {
		sb_str(&b, TR(WHY_DMR_NOT_IN_BUILD, "DMR: not in this build"));
		c = ui_col.warn;
#if CONFIG_P25_TRUNK
	} else if (v->ch.mode == RADIO_MODE_P25 && v->ch.kind == CODEPLUG_KIND_P25_TRUNK &&
		   v->p25.trunk != RADIO_P25_TRUNK_OFF) {
		// What the follower does, and with the transmit side on, how far it is from talking: registering, the
		// talk group once PTT can ask for it, a request's state
		// A blocked system is listen only whatever the flag says: it reads as one, never as "Registering". Idle on
		// the control channel, a system that can't transmit (blocked, or set to listen only) says "RX only", as a
		// conventional RX-only channel does; a call still reads "Following TG n"
		bool txs = (v->p25.flags & RADIO_P25_TRUNK_TX) != 0 && v->p25.treg != P25_REG_BLOCKED;
		if (v->p25.trunk == RADIO_P25_TRUNK_HUNT) {
			sb_str(&b, TR(HOME_STATE_P25T_HUNT, "Finding system"));
			c = ui_col.dim;
		} else if (v->p25.trunk == RADIO_P25_TRUNK_CONTROL && txs && v->p25.treq == P25_REQ_WAIT) {
			sb_str(&b, TR(HOME_STATE_P25T_WAIT, "Wait"));
		} else if (v->p25.trunk == RADIO_P25_TRUNK_CONTROL && txs && v->p25.treq == P25_REQ_QUEUED) {
			sb_str(&b, TR(HOME_STATE_P25T_QUEUED, "Queued"));
		} else if (v->p25.trunk == RADIO_P25_TRUNK_CONTROL && txs && v->p25.treq == P25_REQ_DENIED) {
			sb_str(&b, TR(HOME_STATE_P25T_DENIED, "Denied"));
			c = ui_col.warn;
		} else if (v->p25.trunk == RADIO_P25_TRUNK_CONTROL && txs && v->p25.treg == P25_REG_DENIED) {
			sb_str(&b, TR(HOME_STATE_P25T_REG_DENIED, "Reg. denied"));
			c = ui_col.warn;
		} else if (v->p25.trunk == RADIO_P25_TRUNK_CONTROL && txs && v->p25.treg != P25_REG_READY &&
			   v->p25.treg != P25_REG_OFF && v->p25.treg != P25_REG_NO_TX) {
			sb_str(&b, TR(HOME_STATE_P25T_REG, "Registering"));
			c = ui_col.dim;
		} else if (v->p25.trunk == RADIO_P25_TRUNK_CONTROL && v->p25.p2 == RADIO_P25_P2_NO_CODEC) {
			// A call we want on a TDMA voice channel, which this radio follows but can't play: as DMR says it
			sb_str(&b, TR(WHY_NO_CODEC, "No codec: voice off"));
			c = ui_col.warn;
		} else if (v->p25.trunk == RADIO_P25_TRUNK_CONTROL && RADIO_P25_P2_SKIPPED(v->p25.p2)) {
			// A call we want on a TDMA voice channel this build or radio doesn't receive: say why none plays. The
			// long form is cut on the narrower layouts (the arrow takes a column)
			sb_str(&b, TR(HOME_STATE_P25T_PHASE2, TEXT_ALT_OPEN "Phase 2 call skipped" TEXT_ALT_NEXT "Phase 2 skipped"
				      TEXT_ALT_CLOSE));
			c = ui_col.warn;
		} else if (v->p25.trunk == RADIO_P25_TRUNK_CONTROL && txs && v->p25.treg != P25_REG_NO_TX) {
			sb_str(&b, "TG ");
			sb_u32(&b, v->p25.talk, 1);
		} else if (v->p25.trunk == RADIO_P25_TRUNK_CONTROL && !txs) {
			sb_str(&b, TR(WORD_RX_ONLY, "RX only"));
			c = ui_col.warn;
		} else if (v->p25.trunk == RADIO_P25_TRUNK_CONTROL) {
			// the transmit side is on but this control channel has no inbound frequency
			sb_str(&b, TR(HOME_STATE_P25T_CONTROL, "Control channel"));
		} else if (v->p25.treq == P25_REQ_TALK) {
			sb_str(&b, "TG ");
			sb_u32(&b, v->p25.talk, 1);
		} else {
			sb_str(&b, TR(HOME_STATE_P25T_FOLLOW, "Following"));
			sb_str(&b, (v->p25.flags & RADIO_P25_UNIT) != 0 ? " ID " : " TG ");
			sb_u32(&b, v->p25.dst, 1);
		}
#endif
	} else if (v->ch.rx_only) {
		sb_str(&b, TR(WORD_RX_ONLY, "RX only"));
		c = ui_col.warn;
	} else if (v->ch.tx_hz == 0) {
		sb_str(&b, TR(HOME_STATE_NO_TX_FREQ, "No TX frequency"));
		c = ui_col.warn;
#if CONFIG_P25
	} else if (v->ch.mode == RADIO_MODE_P25) {
		// What PTT calls, as on DMR's talk line and from the same contacts: "TG 1 Ops" ("Ops TG 1" with the name
		// first), "Joe 3101234" for a unit, cut to fit; the number alone without a contact
		sb_talk_alts(&b, v->p25.talk, (v->p25.flags & RADIO_P25_TALK_UNIT) != 0, v->air_talk_name, "", room,
			     label_first);
#endif
#if CONFIG_NXDN
	} else if (v->ch.mode == RADIO_MODE_NXDN) {
		// The same for NXDN: the group, or the unit's ID; 0xFFFF calls all of them, 0 is a channel with no contact
		if (ui_nxdn_ran_only(v)) {
			sb_str(&b, TR(VALUE_RAN_ONLY, "RAN only"));
		} else if (v->nxdn.talk == UI_NXDN_ID_ALL) {
			sb_str(&b, TR(QUICK_VALUE_ALL, "All"));
		} else {
			sb_talk_alts(&b, v->nxdn.talk, (v->nxdn.flags & RADIO_NXDN_TALK_UNIT) != 0, v->air_talk_name, "",
				     room, label_first);
		}
#endif
#if CONFIG_YSF
	} else if (v->ch.mode == RADIO_MODE_YSF && (v->ysf.flags & RADIO_YSF_NO_CALL) != 0) {
		sb_str(&b, TR(HOME_STATE_NO_CALLSIGN, "No callsign"));	// PTT refused until the codeplug has one
		c = ui_col.warn;
	} else if (v->ch.mode == RADIO_MODE_YSF) {
		// What PTT sends to: the DG-ID (YSF has no talk groups)
		sb_str(&b, "DG-ID ");
		sb_u32(&b, v->ysf.tx_dgid, 2);
#endif
#if CONFIG_DSTAR
	} else if (v->ch.mode == RADIO_MODE_DSTAR && (v->dstar.flags & RADIO_DSTAR_RX) != 0 && v->dstar.msg[0] != '\0') {
		sb_str(&b, v->dstar.msg);	// the call's slow-data message (dstar.md 4.3) while it is heard
		c = ui_col.rx;
#if CONFIG_DSTAR_TX
	} else if (v->ch.mode == RADIO_MODE_DSTAR && (v->dstar.flags & RADIO_DSTAR_NO_CALL) != 0) {
		sb_str(&b, TR(HOME_STATE_NO_CALLSIGN, "No callsign"));	// PTT is refused (dstar.md 11.2), as M17's
		c = ui_col.warn;
#endif
#endif
#if CONFIG_M17
	} else if (v->ch.mode == RADIO_MODE_M17 && (v->m17.flags & RADIO_M17_RX) != 0 && v->m17.text[0] != '\0') {
		sb_str(&b, v->m17.text);	// the call's META text (m17.md 6.1) while it is heard
		c = ui_col.rx;
	} else if (v->ch.mode == RADIO_MODE_M17 && (v->m17.flags & RADIO_M17_NO_CALL) != 0) {
		sb_str(&b, TR(HOME_STATE_NO_CALLSIGN, "No callsign"));
		c = ui_col.warn;
	} else if (v->ch.mode == RADIO_MODE_M17) {
		// Where PTT sends: the destination, or BROADCAST as M17 names it
		sb_str(&b, v->m17.run_dst[0] != '\0' ? v->m17.run_dst : "@ALL");
#endif
	} else {
		// A channel shows the frequency it listens on, as dual watch does, and a repeater's offset after it: no
		// other row has either (#1031). Where PTT goes, with the arrow, only while PTT is held (transmitting, or
		// refused: an out-of-band refusal needs the TX frequency in view) and in the VFO, whose receive frequency
		// is the large one above. " MHz", then the offset, go before the frequency is cut (font.h alternates)
		arrow = v->vfo || v->state == RS_TX || v->state == RS_TX_DENIED;
		uint32_t hz = arrow ? v->ch.tx_hz : v->ch.rx_hz;
		sb_str(&b, TEXT_ALT_OPEN);
		sb_freq(&b, hz);
		sb_str(&b, " MHz");
		if (!arrow && v->ch.tx_hz != v->ch.rx_hz) {
			sb_chr(&b, ' ');
			sb_tx_after_rx(&b, v);
			sb_str(&b, TEXT_ALT_NEXT);
			sb_freq(&b, hz);
			sb_chr(&b, ' ');
			sb_tx_after_rx(&b, v);
		}
		sb_str(&b, TEXT_ALT_NEXT);
		sb_freq(&b, hz);
		sb_str(&b, TEXT_ALT_CLOSE);
	}
	// Too wide: shorter text, never a smaller font
	int x = arrow ? gfx_text(f, 0, L->talk_y, GLYPH_ARROW, ui_col.dim) : 0;	// no space, on purpose: as on DMR's talk line
	char fit[48];
	gfx_text_fit(f, buf, gfx_width() - x, fit, sizeof fit);
	gfx_text(f, x, L->talk_y, fit, c == ui_col.fg ? where_color() : c);
}

// Chips: tone, bandwidth, power, squelch. A dot marks a temporary change
#if CONFIG_DMR_TRUNK
static void draw_chips_t3(const radio_view_t *v);
#endif

#if CONFIG_DMR
// The digital monitor chip (FM's is "Mon") at x where it fits: DMR, NXDN and P25. Measured, not counted: a translation
// may be longer
static int draw_dmon_chip(const font_t *f, int x, int y, bool on)
{
	const char *dmon = TR(HOME_CHIP_DMON, "DMon");
	if (on && x + gfx_text_width(f, dmon) <= gfx_width())
		x = gfx_text(f, x, y, dmon, ui_col.warn) + f->w;
	return x;
}
#endif

static void draw_chips(const radio_view_t *v, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *f = L->small;
	int w = gfx_width();
	char buf[48];
	sbuf_t b;
	int x = 0, y = L->chips_y;

#if CONFIG_DMR_TRUNK
	if (v->t3.sys != 0) {
		draw_chips_t3(v);
		return;
	}
#endif
#if CONFIG_DMR
	if (v->ch.mode == RADIO_MODE_DMR) {
		draw_chips_dmr(v, s);
		return;
	}
#endif
	if (v->am || v->bcast) {
		// No tone, width or power here: the receiver is fixed. The air band squelch is real, the broadcast one isn't used
		x = gfx_text(f, x, y, v->am ? TR(HOME_CHIP_AIR_BAND_AM, "Air Band AM") :
			TR(HOME_CHIP_BROADCAST_FM, "Broadcast FM"), ui_col.fg) + f->w;
		if (v->am) {
			sb_init(&b, buf, sizeof buf);
			sb_str(&b, "SQ");
			sb_u32(&b, v->squelch, 1);
			if (x + gfx_text_width(f, buf) <= w)
				gfx_text(f, x, y, buf, ui_col.fg);
		}
		return;
	}
	bool pw_temp = (v->temp & RADIO_TEMP_POWER) != 0;
	if (v->ch.mode == RADIO_MODE_P25) {
		// No sub-audio tone, always 12.5 kHz, no FM squelch: the power, then the NAC heard ("NAC any": every NAC)
		if (pw_temp)
			x = gfx_text(f, x, y, GLYPH_DOT, ui_col.warn);
		x = gfx_text(f, x, y, ui_power_name(v->power, v->ch.tx_hz), pw_temp ? ui_col.warn : ui_col.fg) + f->w;
#if CONFIG_P25
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, "NAC ");
		ui_sb_nac(&b, v->p25.rx_nac);
		if (x + gfx_text_width(f, buf) <= w)
			x = gfx_text(f, x, y, buf, ui_col.fg) + f->w;
		draw_dmon_chip(f, x, y, v->dmr.hear_all_latch);
#endif
		return;
	}
	if (v->ch.mode == RADIO_MODE_YSF) {
		// The same for YSF: the power and the DG-ID heard (00: every one)
		if (pw_temp)
			x = gfx_text(f, x, y, GLYPH_DOT, ui_col.warn);
		x = gfx_text(f, x, y, ui_power_name(v->power, v->ch.tx_hz), pw_temp ? ui_col.warn : ui_col.fg) + f->w;
#if CONFIG_YSF
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, "RX DG-ID ");
		sb_u32(&b, v->ysf.rx_dgid, 2);
		if (x + gfx_text_width(f, buf) <= w)
			gfx_text(f, x, y, buf, ui_col.fg);
#endif
		return;
	}
#if CONFIG_DSTAR
	if (v->ch.mode == RADIO_MODE_DSTAR) {
		// The power; without D-STAR transmit (dstar.md 9), that the radio only listens
		if (pw_temp)
			x = gfx_text(f, x, y, GLYPH_DOT, ui_col.warn);
		x = gfx_text(f, x, y, ui_power_name(v->power, v->ch.tx_hz), pw_temp ? ui_col.warn : ui_col.fg) + f->w;
#if !CONFIG_DSTAR_TX
		if (x + gfx_text_width(f, TR(WORD_RX_ONLY, "RX only")) <= w)
			gfx_text(f, x, y, TR(WORD_RX_ONLY, "RX only"), ui_col.dim);
#else
		(void)w;
#endif
		return;
	}
#endif
#if CONFIG_M17
	if (v->ch.mode == RADIO_MODE_M17) {
		// The same for M17: the power and the CAN heard (*: every CAN)
		if (pw_temp)
			x = gfx_text(f, x, y, GLYPH_DOT, ui_col.warn);
		x = gfx_text(f, x, y, ui_power_name(v->power, v->ch.tx_hz), pw_temp ? ui_col.warn : ui_col.fg) + f->w;
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, "CAN ");
		// While a call is heard, its CAN, in the receive color: an "Other CAN" call then says which (m17.md 6.4)
		bool heard = (v->m17.flags & RADIO_M17_RX) != 0 && v->m17.src[0] != '\0';
		if (heard)
			sb_u32(&b, v->m17.can, 1);
		else if ((v->m17.flags & RADIO_M17_ANY) != 0)
			sb_chr(&b, '*');
		else
			sb_u32(&b, v->m17.run_can, 1);
		if (x + gfx_text_width(f, buf) <= w)
			gfx_text(f, x, y, buf, heard ? ui_col.rx : ui_col.fg);
		return;
	}
#endif
	if (v->ch.mode == RADIO_MODE_NXDN) {
		// The same for NXDN: the power, the RAN sent and the rate
		if (pw_temp)
			x = gfx_text(f, x, y, GLYPH_DOT, ui_col.warn);
		x = gfx_text(f, x, y, ui_power_name(v->power, v->ch.tx_hz), pw_temp ? ui_col.warn : ui_col.fg) + f->w;
#if CONFIG_NXDN
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, "RAN ");
		sb_u32(&b, v->nxdn.tx_ran, 1);
		sb_str(&b, (v->nxdn.flags & RADIO_NXDN_9600) != 0 ? " 9600" : " 4800");
		if (x + gfx_text_width(f, buf) <= w)
			x = gfx_text(f, x, y, buf, ui_col.fg) + f->w;
		draw_dmon_chip(f, x, y, v->dmr.hear_all_latch);
#endif
		return;
	}
	sb_init(&b, buf, sizeof buf);
	bool tone_temp = (v->temp & (RADIO_TEMP_TX_TONE | RADIO_TEMP_RX_TONE)) != 0;
	if (tone_temp)
		x = gfx_text(f, x, y, GLYPH_DOT, ui_col.warn);
	if (v->ch.tx_tone.type == TONE_NONE && v->ch.rx_tone.type == TONE_NONE) {
		sb_str(&b, TR(CHIP_NO_TONE, "No tone"));
	} else {
		if (v->ch.tx_tone.type != TONE_NONE) {
			if (v->ch.tx_tone.type == TONE_CTCSS)
				sb_chr(&b, 'T');
			sb_tone(&b, &v->ch.tx_tone);
		}
		bool differ = v->ch.rx_tone.type != v->ch.tx_tone.type || v->ch.rx_tone.value != v->ch.tx_tone.value;
		if (v->ch.rx_tone.type != TONE_NONE && differ) {
			if (v->ch.tx_tone.type != TONE_NONE)
				sb_chr(&b, ' ');
			sb_chr(&b, 'R');
			sb_tone(&b, &v->ch.rx_tone);
		}
	}
	x = gfx_text(f, x, y, buf, tone_temp ? ui_col.warn : ui_col.fg) + f->w;
	bool bw_temp = (v->temp & RADIO_TEMP_BW) != 0;
	if (bw_temp)
		x = gfx_text(f, x, y, GLYPH_DOT, ui_col.warn);
	x = gfx_text(f, x, y, v->ch.bw == RADIO_BW_25K ? "25k" : "12.5k", bw_temp ? ui_col.warn : ui_col.fg) + f->w;
	if (pw_temp)
		x = gfx_text(f, x, y, GLYPH_DOT, ui_col.warn);
	x = gfx_text(f, x, y, ui_power_name(v->power, v->ch.tx_hz), pw_temp ? ui_col.warn : ui_col.fg) + f->w;
	// The level in force: a satellite session's (the pass squelch, or the wait for AOS, marked with the AOS arrow)
	bool sq_forced = v->sq_force != RADIO_SAT_SQUELCH_NONE;
	sb_init(&b, buf, sizeof buf);
	sb_str(&b, "SQ");
	sb_u32(&b, sq_forced ? v->sq_force : v->squelch, 1);
	if (v->sq_wait)
		sb_str(&b, GLYPH_UP);
	if (x + gfx_text_width(f, buf) <= w)
		gfx_text(f, x, y, buf, sq_forced ? ui_col.warn : ui_col.fg);
}

// RX signal meter: segments for -120 .. -60 dBm
static void draw_meter(int x, int y, int w, int h, int16_t dbm)
{
	int seg = 10;
	int pitch = w / seg;
	int lit = (dbm + 120) * seg / 60;
	if (lit < 0) lit = 0;
	if (lit > seg) lit = seg;
	if (dbm > -120 && lit == 0)
		lit = 1;
	for (int i = 0; i < seg; i++) {
		if (i < lit)
			gfx_fill(x + i * pitch, y, pitch - 1, h, ui_col.rx);
		else if (gfx_bpp() == 1)
			gfx_rect(x + i * pitch, y, pitch - 1, h, ui_col.line);
		else
			gfx_fill(x + i * pitch, y, pitch - 1, h, ui_col.line);
	}
}

// A hardware option the radio still needs from a person (board_hwopt_pending, hal_hwopt.h): what to do, on the home
// screen and when PTT is refused
static void hwopt_needed(sbuf_t *b)
{
	const hal_hwopt_t *o = board_hwopt_pending();
	if (o == NULL) {
		return;
	}
	if (hwopt_state(o) == HWOPT_ST_RESTART) {
		sb_str(b, TR(HW_BODY_RESTART_TO_APPLY, "Restart to apply"));
		return;
	}
	sb_str(b, TR(HW_BODY_SET, "Set: "));
	sb_str(b, o->name);
}

static const char *hwopt_action(void)
{
	const hal_hwopt_t *o = board_hwopt_pending();
	if (o != NULL && hwopt_state(o) == HWOPT_ST_RESTART) {
		return TR(HW_FIX_POWER_CYCLE, "Turn the radio off and on");
	}
	return TR(HW_FIX_SETTINGS_PATH, "Settings>Advanced>Hardware");
}

#if CONFIG_P25_TRUNK || CONFIG_DMR_TRUNK
// RADIO_TRUNK_WHY_* of a refused trunked PTT: the P25 follower's or the Tier III system's
static uint8_t trunk_why(const radio_view_t *v)
{
#if CONFIG_DMR_TRUNK
	if (v->t3.on)
		return v->t3.why;
#endif
#if CONFIG_P25_TRUNK
	return v->p25.twhy;
#else
	return RADIO_TRUNK_WHY_NONE;
#endif
}
#endif

const char *ui_deny_text(const radio_view_t *v, uint8_t why, char *buf, size_t len)
{
	sbuf_t b;
	sb_init(&b, buf, len);
	switch (why) {
	case TXDENY_RX_ONLY: sb_str(&b, TR(DENY_WHY_RX_ONLY, "This channel is RX only")); break;
	case TXDENY_BAND: {
		char bands[32];
		ui_bands_text(bands, sizeof bands, true);
		sb_str(&b, TR(DENY_WHY_BANDS, "Bands "));
		sb_str(&b, bands);
		break;
	}
	case TXDENY_TIMEOUT: sb_str(&b, TR(DENY_WHY_TIMEOUT, "TX time-out reached")); break;
	case TXDENY_CEASED: sb_str(&b, TR(DENY_WHY_SYSTEM_STOPPED, "System stopped TX")); break;
	case TXDENY_NO_FREQ: sb_str(&b, TR(DENY_WHY_NO_TX_FREQ, "No TX frequency set")); break;
	case TXDENY_AES_KEY: sb_str(&b, TR(WHY_AES_KEY, "AES key or TX disabled")); break;
	case TXDENY_AES_WAIT: sb_str(&b, TR(WHY_AES_WAIT, "AES: saving, try again")); break;
#if CONFIG_DMR_AES
	case TXDENY_AES_MIGRATION: sb_str(&b, TR(WHY_AES_MIGRATION, "AES recovery required")); break;
#endif
	case TXDENY_ENCRYPTED: sb_str(&b, TR(DENY_WHY_ENCRYPTED, "Encrypted: receive only")); break;
	case TXDENY_MODE: sb_str(&b, TR(WHY_MODE_NOT_IN_BUILD, "Mode: not in this build")); break;
	case TXDENY_NO_CODEC: sb_str(&b, TR(WHY_NO_CODEC, "No codec: voice off")); break;
	case TXDENY_NO_DMR: sb_str(&b, TR(DENY_WHY_MODEM_NOT_RUNNING, "DMR modem not running")); break;
	case TXDENY_BUSY: sb_str(&b, TR(DENY_WHY_CHANNEL_BUSY, "Channel busy")); break;
	case TXDENY_NO_REPEATER: sb_str(&b, TR(DENY_WHY_NO_REPEATER, "No repeater answered")); break;
	case TXDENY_REJECTED: sb_str(&b, TR(DENY_WHY_MODEM_REFUSED, "Modem refused to send")); break;
	case TXDENY_MODEM_FAULT: sb_str(&b, TR(DENY_WHY_MODEM_RESTARTING, "DMR modem is restarting")); break;
	case TXDENY_MODEM_VERSION: sb_str(&b, TR(DENY_WHY_BASEBAND_VERSION, "Unsupported baseband version")); break;
	case TXDENY_HOTSPOT: sb_str(&b, TR(DENY_WHY_HOTSPOT_MODE, "Hotspot mode: PTT off")); break;
	case TXDENY_NO_ID: sb_str(&b, TR(DENY_WHY_NO_DMR_ID, "No DMR ID in codeplug")); break;
	case TXDENY_AM: sb_str(&b, TR(WHY_AIR_BAND_RX_ONLY, "Air band: receive only")); break;
	case TXDENY_BCAST: sb_str(&b, TR(WHY_BROADCAST_RX_ONLY, "Broadcast: receive only")); break;
	case TXDENY_SFR_RPT: sb_str(&b, TR(DENY_WHY_REPEATER_CHANNEL, "Repeater channel: PTT off")); break;
	case TXDENY_HWOPT: hwopt_needed(&b); break;
	case TXDENY_REFUSED: sb_str(&b, TR(DENY_WHY_RADIO_REFUSED, "Radio refused to send")); break;
	case TXDENY_NO_PA_CAL: sb_str(&b, TR(DENY_WHY_POWER_NOT_CALIBRATED, "Power level not calibrated")); break;
	case TXDENY_BENCH: sb_str(&b, TR(DENY_WHY_AIR_BENCH, "Air bench: PTT off")); break;
	case TXDENY_AIR_NO_TX: sb_str(&b, TR(DENY_WHY_AIR_NO_TX, "This mode: receive only")); break;
	case TXDENY_NOT_DMR: sb_str(&b, TR(SHARE_BANNER_TRY_ON_DMR, "Try again on a DMR channel")); break;
	case TXDENY_DATA_ENCRYPTED:
		sb_str(&b, TR(DENY_WHY_DATA_ENCRYPTED, "Encrypted channels can't send text"));
		break;
#if CONFIG_P25_TRUNK || CONFIG_DMR_TRUNK
	case TXDENY_TRUNK:
		switch (trunk_why(v)) {
		case RADIO_TRUNK_WHY_NO_CC: sb_str(&b, TR(DENY_WHY_P25T_NO_CC, "No control channel")); break;
		case RADIO_TRUNK_WHY_NOT_REG: sb_str(&b, TR(DENY_WHY_P25T_NOT_REG, "Not registered yet")); break;
		case RADIO_TRUNK_WHY_DENIED: sb_str(&b, TR(DENY_WHY_P25T_DENIED, "System denied the call")); break;
		case RADIO_TRUNK_WHY_NO_ANSWER: sb_str(&b, TR(DENY_WHY_P25T_NO_ANSWER, "No answer from system")); break;
		case RADIO_TRUNK_WHY_NO_CHAN: sb_str(&b, TR(DENY_WHY_P25T_NO_CHAN, "Voice channel unusable")); break;
		case RADIO_TRUNK_WHY_BLOCKED: sb_str(&b, TR(DENY_WHY_P25T_WACN_BLOCKED, "RX-only system: no TX")); break;
		case RADIO_TRUNK_WHY_OTHER_SYS: sb_str(&b, TR(DENY_WHY_TRUNK_OTHER_SYS, "Another system heard")); break;
		case RADIO_TRUNK_WHY_OTHER_KIND: sb_str(&b, TR(DENY_WHY_TRUNK_OTHER_KIND, "Incompatible system")); break;
		case RADIO_TRUNK_WHY_REG_REFUSED: sb_str(&b, TR(DENY_WHY_TRUNK_REG_REFUSED, "Registration refused")); break;
#if CONFIG_DMR_TRUNK
		case RADIO_TRUNK_WHY_UNMAPPED:
			// The channel number the grant named, as the codeplug's System channels table needs it
			sb_str(&b, TR(DENY_WHY_TRUNK_UNMAPPED, "Unknown channel "));
			sb_u32(&b, v->t3.unmapped, 1);
			break;
#endif
		default: sb_str(&b, TR(DENY_WHY_RX_ONLY, "This channel is RX only")); break;
		}
		break;
#endif
	default: sb_str(&b, TR(DENY_WHY_NOT_ALLOWED, "Not allowed here")); break;
	}
	return buf;
}

static const char *deny_action(const radio_view_t *v)
{
	switch (v->tx_deny) {
	case TXDENY_BAND: return v->vfo ? TR(DENY_FIX_TUNE_INTO_BAND, "Tune into a band, then PTT") :
		TR(DENY_FIX_PICK_ANOTHER_CHANNEL, "Pick another channel");
	case TXDENY_TIMEOUT:
	case TXDENY_CEASED: return TR(DENY_FIX_RELEASE_PTT, "Release PTT to talk again");
	case TXDENY_NO_CODEC: return TR(DENY_FIX_ADD_CODEC, "Add codec with rfoundry");
	case TXDENY_BUSY: return TR(DENY_FIX_WAIT_FOR_CALL_END, "Wait for the call to end");
	case TXDENY_NO_REPEATER: return TR(DENY_FIX_CHECK_CC_AND_RANGE, "Check CC and range");
	case TXDENY_REJECTED:
	case TXDENY_MODEM_FAULT:
	case TXDENY_NO_DMR: return TR(DENY_FIX_RELEASE_AND_RETRY, "Release PTT, try again");
	case TXDENY_HOTSPOT: return TR(HOTSPOT_HINT_OK_STOPS, "OK stop hotspot");
	case TXDENY_NO_ID: return TR(DENY_FIX_SET_DMR_ID, "Set your DMR ID in qdmr");
#if CONFIG_UI_SETTINGS && CONFIG_DMR_AES
	case TXDENY_AES_MIGRATION: return TR(DENY_FIX_AES_RECOVERY, "Settings > Advanced");
#endif
	case TXDENY_AM:
	case TXDENY_BCAST: return v->vfo ? TR(DENY_FIX_TUNE_OUT_OF_BAND, "Tune out of the band") :
		TR(DENY_FIX_PICK_ANOTHER_CHANNEL, "Pick another channel");
	case TXDENY_SFR_RPT: return TR(DENY_FIX_PICK_USER_CHANNEL, "Pick a user channel to talk");
	case TXDENY_HWOPT: return hwopt_action();
	case TXDENY_REFUSED: return TR(DENY_FIX_RELEASE_AND_RETRY, "Release PTT, try again");
	case TXDENY_NO_PA_CAL: return TR(DENY_FIX_PICK_ANOTHER_POWER, "Pick another power level");
	case TXDENY_BENCH: return TR(DENY_FIX_END_BENCH_ON_PC, "End the bench on the PC");
	case TXDENY_MODEM_VERSION: return TR(DENY_FIX_REPORT_BASEBAND, "Report the baseband version");
#if CONFIG_P25_TRUNK || CONFIG_DMR_TRUNK
	case TXDENY_TRUNK:
		if (trunk_why(v) == RADIO_TRUNK_WHY_OTHER_SYS || trunk_why(v) == RADIO_TRUNK_WHY_UNMAPPED)
			return TR(DENY_FIX_CHECK_SYSTEM, "Check system settings");
		if (trunk_why(v) == RADIO_TRUNK_WHY_REG_REFUSED)
			return TR(DENY_FIX_ASK_TO_ADD_ID, "Ask to add your ID");	// the system doesn't know it
		if (trunk_why(v) == RADIO_TRUNK_WHY_OTHER_KIND || trunk_why(v) == RADIO_TRUNK_WHY_BLOCKED)
			return TR(DENY_FIX_PICK_ANOTHER_CHANNEL, "Pick another channel");	// no setting helps, nor a retry
		return TR(DENY_FIX_RELEASE_AND_RETRY, "Release PTT, try again");
#endif
	default: return TR(DENY_FIX_PICK_ANOTHER_CHANNEL, "Pick another channel");
	}
}

// On the air without PTT: the DMR stack sends a data burst list (ARS, SMS, a position, the IP gateway, a roaming probe)
static bool sending_data(const radio_view_t *v)
{
#if CONFIG_DMR
	return v->state == RS_TX && v->ch.mode == RADIO_MODE_DMR && v->dmr.state == RDMR_TX_DATA;
#else
	(void)v;
	return false;
#endif
}

// Outside the DMR block: the event banners call it in every build
#if CONFIG_P25
void ui_sb_nac(sbuf_t *b, uint16_t nac)
{
	if (nac == P25_NAC_ANY)
		sb_str(b, TR(P25_VALUE_NAC_ANY, "any"));
	else
		sb_hex(b, nac, 3);
}
#endif

bool ui_sb_gw_caller(sbuf_t *b, uint32_t src)
{
#if CONFIG_DMR_TRUNK_GW
	char num[24];
	if (ui_svc_t3_cli(src, num, sizeof num)) {
		sb_str(b, num[0] != '\0' ? num : TR(TRUNK_WORD_PHONE_LINE, "Phone line"));
		return true;
	}
#else
	(void)b;
	(void)src;
#endif
	return false;
}

// --- DMR (docs/ux/wireframes: Home DMR, Receiving, Transmitting) ---
// The talk target's forms serve P25 and NXDN as well: their talk groups and units are named from the same contacts
#if CONFIG_DMR || CONFIG_P25 || CONFIG_NXDN
// "TG 123 Main Ops", "Joe 9991234", "All call"; a private call without a name shows the ID only
// A contact name that only repeats the ID ("TG 123", "TG123", "123" for talkgroup 123; "9996543" for that radio):
// codeplugs often name talkgroups that way, and Home would read "TG 123 TG 123"
bool ui_name_is_id(const char *name, uint32_t id, bool private_call)
{
	const char *p = name;
	while (*p == ' ')
		p++;
	if (!private_call && (p[0] == 'T' || p[0] == 't') && (p[1] == 'G' || p[1] == 'g'))
		p += 2;
	while (*p == ' ')
		p++;
	if (*p < '0' || *p > '9')
		return false;
	uint32_t v = 0;
	for (; *p >= '0' && *p <= '9'; p++) {
		if (v > 0xFFFFFFu)
			return false;
		v = v * 10u + (uint32_t)(*p - '0');
	}
	while (*p == ' ')
		p++;
	return *p == '\0' && v == id;
}

static void sb_target(sbuf_t *b, uint32_t id, bool private_call, const char *name)
{
	if (ui_name_is_id(name, id, private_call))
		name = "";
	if (id == 0xFFFFFFu) {
		sb_str(b, TR(VALUE_ALL_CALL, "All call"));
		return;
	}
	if (private_call) {
		if (name[0] != '\0') {
			sb_str(b, name);
			sb_chr(b, ' ');
		}
		sb_u32(b, id, 1);
		return;
	}
	sb_str(b, "TG ");
	sb_u32(b, id, 1);
	if (name[0] != '\0') {
		sb_chr(b, ' ');
		sb_str(b, name);
	}
}

// The target's short form, for when the whole doesn't fit: a talkgroup keeps its number ("TG 123"), a private contact
// its name ("Joe"), since the name is what the user picked and the ID alone says nothing at a glance
static void sb_target_short(sbuf_t *b, uint32_t id, bool private_call, const char *name)
{
	if (private_call && id != 0xFFFFFFu && name[0] != '\0' && !ui_name_is_id(name, id, private_call))
		sb_str(b, name);
	else
		sb_target(b, id, private_call, "");
}

// The target and its short form as text alternates (font.h), each followed by tail ("TG 91 World (9s)",
// "TG 91 (9s)"), and when tail isn't empty last the short form without it. Without a name, the one form
static void sb_target_alts(sbuf_t *b, uint32_t id, bool private_call, const char *name, const char *tail)
{
	bool named = name[0] != '\0' && id != 0xFFFFFFu && !ui_name_is_id(name, id, private_call);
	if (named || tail[0])
		sb_str(b, TEXT_ALT_OPEN);
	sb_target(b, id, private_call, name);
	sb_str(b, tail);
	if (named) {
		sb_str(b, TEXT_ALT_NEXT);
		sb_target_short(b, id, private_call, name);
		sb_str(b, tail);
	}
	if (tail[0]) {
		sb_str(b, TEXT_ALT_NEXT);
		sb_target_short(b, id, private_call, name);
	}
	if (named || tail[0])
		sb_str(b, TEXT_ALT_CLOSE);
}

// For the talk line: a named talkgroup as text alternates, longest first ("TG 201 Main Ops (8s)", "TG 201 Main Ops",
// "TG 201 Main O…" cut to room cells, "TG 201"), so the reply seconds go before the label and the label is cut before
// it goes. The cut form only when two letters of the label fit. label_first (Settings > Display, a side key) puts the
// name first and drops the number before the name. Anything else: sb_target_alts
static void sb_talk_alts(sbuf_t *b, uint32_t id, bool private_call, const char *name, const char *tail, size_t room,
			 bool label_first)
{
	bool named = name[0] != '\0' && id != 0xFFFFFFu && !ui_name_is_id(name, id, private_call);
	if (private_call || !named) {
		sb_target_alts(b, id, private_call, name, tail);
		return;
	}
	char num[16];
	sbuf_t nb;
	sb_init(&nb, num, sizeof num);
	sb_target(&nb, id, false, "");
	size_t cells = ui_text_cells(name);
	sb_str(b, TEXT_ALT_OPEN);
	if (label_first) {
		// "Main Ops TG 201 (9s)", "Main Ops TG 201", "Main Ops", "Main O…": the name is what the user reads
		if (tail[0]) {
			sb_str(b, name);
			sb_chr(b, ' ');
			sb_str(b, num);
			sb_str(b, tail);
			sb_str(b, TEXT_ALT_NEXT);
		}
		sb_str(b, name);
		sb_chr(b, ' ');
		sb_str(b, num);
		sb_str(b, TEXT_ALT_NEXT);
		sb_str(b, name);
		if (room >= 2 && cells > room - 1) {
			sb_str(b, TEXT_ALT_NEXT);
			sb_cut_text(b, name, room - 1);
			sb_str(b, GLYPH_ELLIPSIS);
		}
		sb_str(b, TEXT_ALT_CLOSE);
		return;
	}
	size_t lead = strlen(num) + 1;	// "TG 201 "
	if (tail[0]) {
		sb_target(b, id, false, name);
		sb_str(b, tail);
		sb_str(b, TEXT_ALT_NEXT);
	}
	sb_target(b, id, false, name);
	if (room >= lead + 3 && cells > room - lead - 1) {
		sb_str(b, TEXT_ALT_NEXT);
		sb_str(b, num);
		sb_chr(b, ' ');
		sb_cut_text(b, name, room - lead - 1);
		sb_str(b, GLYPH_ELLIPSIS);
	}
	sb_str(b, TEXT_ALT_NEXT);
	sb_str(b, num);
	sb_str(b, TEXT_ALT_CLOSE);
}

#endif

#if CONFIG_DMR || CONFIG_AIR || CONFIG_SCAN
// One text line above the hint row, if it fits. Returns the next y.
static int call_line(const font_t *f, int y, const char *text, color_t c)
{
	char fit[48];
	if (y + f->h > ui_layout.hint_y)
		return y;
	gfx_text_fit(f, text, gfx_width(), fit, sizeof fit);
	gfx_text(f, 0, y, fit, c);
	return y + f->h;
}
#endif

#if CONFIG_DMR
// The caller as the big line: the contact name, else the ID
static void sb_caller(sbuf_t *b, const radio_dmr_call_t *c)
{
	if (c->src_name[0] == '\0' && ui_sb_gw_caller(b, c->src))
		return;
	if (c->src_name[0] != '\0')
		sb_str(b, c->src_name);
	else
		sb_u32(b, c->src, 1);
}

// Where the call went: "TG 123 Main Ops", "Private to you", "Private to 9991234"
static void sb_call_dst(sbuf_t *b, const radio_dmr_call_t *c)
{
	if (c->group) {
		sb_target(b, c->dst, false, c->dst_name);
	} else if (c->to_us) {
		sb_str(b, TR(CALL_VALUE_PRIVATE_TO_YOU, "Private to you"));
	} else {
		sb_str(b, TR(CALL_VALUE_PRIVATE_TO, "Private to "));
		if (c->dst_name[0] != '\0')
			sb_str(b, c->dst_name);
		else
			sb_u32(b, c->dst, 1);
	}
}

static bool dmr_call_screen(const radio_view_t *v)
{
	if (v->aprs_tx || v->ch.mode != RADIO_MODE_DMR || !v->dmr.active || v->hotspot)
		return false;
	if (v->state == RS_TX)
		return !sending_data(v);	// data has no talk target to show: Home stays, its activity line says so
	return v->state == RS_RX && (v->dmr.state == RDMR_RX || v->dmr.state == RDMR_RX_OTHER);
}

// Talk target line on Home: an arrow and "TG 201 Main Ops", or an inverted return arrow and "TG 9 (8s)" in warn color
// during the reply window. A talk target chosen for now (target_manual: a talkgroup step, a contact, call back) has the
// arrow inverted and the name as ever (ADR 010 D2). Icons, not words, so a small display keeps room for the label (#336)
static bool ui_st_dmr_off;		// ui_state_t.dmr_off of the frame being drawn

static void draw_talk_dmr(const radio_view_t *v, bool label_first)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *f = L->medium;
	const radio_dmr_view_t *d = &v->dmr;
	char buf[88], fit[48];
	sbuf_t b;
	color_t c = ui_col.fg;

	int w = gfx_width();
	// the reply window's icon inverted, so it stands out on a monochrome display as well. No space after either icon,
	// on purpose: the glyph's own blank column (or the inverted cell) sets it apart, and the space is one more
	// character of the label on a small display
	int x = d->reply_active ? gfx_text_bg(f, 0, L->talk_y, GLYPH_REPLY, ui_col.bg, ui_col.warn)
		: d->target_manual ? gfx_text_bg(f, 0, L->talk_y, GLYPH_ARROW, ui_col.bg, ui_col.fg)
		: gfx_text(f, 0, L->talk_y, GLYPH_ARROW, ui_col.dim);
	size_t room = x < w ? (size_t)((w - x) / f->w) : 0;
	sb_init(&b, buf, sizeof buf);
	if (v->ch.kind != CODEPLUG_KIND_NONE && !codeplug_kind_built(v->ch.kind)) {
		// a mode this build doesn't run: its record's DMR fields are only a safe stand-in
		sb_str(&b, TR(WHY_MODE_NOT_IN_BUILD, "Mode: not in this build"));
		c = ui_col.warn;
	} else if (v->ch.rx_only) {
		sb_str(&b, TR(WORD_RX_ONLY, "RX only"));
		c = ui_col.warn;
	} else if (d->sfr_rpt) {
		// the channel's repeater role has the modem
		sb_str(&b, d->sfr_cw ? TR(HOME_STATE_SFR_SENDING_ID, "Sending ID") : d->sfr_busy ?
			TR(HOME_STATE_SFR_REPEATING, "Repeating") : TR(HOME_STATE_SFR_REPEATER, "SFR repeater"));
	} else if (!d->active && ui_st_dmr_off) {
		sb_str(&b, TR(HOME_STATE_DMR_MODEM_OFF, "DMR modem off"));
		c = ui_col.warn;
	} else {
		// The target and its shorter forms: "TG 91 World (9s)", "TG 91 World", "TG 91 Wo…", "TG 91"; "Joe 3101234", "Joe"
		char secs[8] = "";
		if (d->reply_active) {
			sbuf_t sb;
			sb_init(&sb, secs, sizeof secs);
			sb_str(&sb, " (");
			sb_u32(&sb, d->reply_s, 1);
			sb_str(&sb, "s)");
			c = ui_col.warn;
		}
		// and last without the reply seconds (the hint still says the reply is on)
		sb_talk_alts(&b, d->target_id, d->target_private, d->target_name, secs, room, label_first);
	}
	// Too wide: the shorter alternate (a talkgroup's label cut, then dropped; a contact its ID), never a smaller font
	gfx_text_fit(f, buf, w - x, fit, sizeof fit);
	gfx_text(f, x, L->talk_y, fit, c == ui_col.fg ? where_color() : c);
}

#if CONFIG_DMR_TRUNK
void ui_draw_incoming_call(const radio_view_t *v, const ui_state_t *s, const char *name)
{
	const ui_layout_t *L = &ui_layout;
	int w = gfx_width();
	char id[12], prompt[2][64];
	static char fit[CODEPLUG_NAME_LEN + 1];
	bool named = name[0] != 0;
	sbuf_t b;
	sb_init(&b, id, sizeof id);
	sb_u32(&b, v->t3.ring_src, 1);
	const char *title = TR(TRUNK_TITLE_INCOMING_CALL, "Incoming private call");
	const font_t *title_font = gfx_text_width(L->medium, title) <= w - 4 ? L->medium : L->small;
	int lines = wrap_lines(L->small, TR(TRUNK_HINT_PTT_ANSWER, "Press PTT to answer"),
			       w - 4, 2, prompt, false);

	gfx_clear(ui_col.bg);
	int top = ui_draw_top(v, s, NULL, NULL);
	int labels = (lines + named) * L->small->h;
	int height = title_font->h + L->large->h + labels;
	const font_t *id_font = height + 4 <= gfx_height() - top ? L->large : L->medium;
	height = title_font->h + id_font->h + labels;
	int gap = (gfx_height() - top - height) / 4;
	int y = top + gap;
	ui_draw_title(title_font, 2, y, w - 4, title, NULL, ui_col.fg);
	y += title_font->h + gap;
	if (named) {
		gfx_text_fit(L->small, name, w - 4, fit, sizeof fit);
		gfx_text(L->small, (w - gfx_text_width(L->small, fit)) / 2, y, fit, ui_col.fg);
		y += L->small->h;
	}
	gfx_text(id_font, (w - gfx_text_width(id_font, id)) / 2, y, id, ui_col.fg);
	y += id_font->h + gap;
	for (int i = 0; i < lines; i++, y += L->small->h)
		gfx_text(L->small, (w - gfx_text_width(L->small, prompt[i])) / 2, y, prompt[i], ui_col.fg);
}

// What the radio is doing on the trunked channel's system (dmr-trunking.md 12.4); *warn: something the user should see
static const char *t3_state_word(const radio_view_t *v, bool *warn)
{
	*warn = true;
	if (v->t3.unavail)
		return TR(TRUNK_WHY_SYSTEM_NOT_SET_UP, "System not set up");
	if (v->t3.fallback != 0)	// on the system's fallback channel, or looking for the system from it
		return TR(TRUNK_STATE_FALLBACK, "Fallback");
	if (v->t3.on && v->t3.state == T3_HUNT && (v->t3.other != 0 || v->t3.other_fid != 0))
		return TR(TRUNK_STATE_OTHER_SYSTEM, "Other system");	// Home's activity says which (draw_t3_other)
	if (v->t3.on && v->t3.refused)	// hunting for another TSCC, or registering again where it was refused
		return TR(TRUNK_STATE_REG_REFUSED, "Reg. refused");
	if (!v->t3.on || v->t3.state == T3_HUNT)
		return TR(TRUNK_STATE_SEARCHING, "Searching");
	if (v->t3.ringing)
		return TR(ACT_ROW_PRIVATE_CALL, "Private call");
	if (v->t3.state == T3_FOLLOW) {
		*warn = false;
		return TR(TRUNK_STATE_IN_CALL, "In call");
	}
	if (v->t3.alerting) {
		*warn = false;
		return TR(TRUNK_STATE_CALLING, "Calling");
	}
	if (v->t3.reg == T3_REG_DENIED)
		return TR(TRUNK_STATE_REFUSED, "Refused");
	if (v->t3.reg == T3_REG_NEEDED || v->t3.reg == T3_REG_UNKNOWN)
		return TR(TRUNK_STATE_REGISTERING, "Registering");
	*warn = false;
	return TR(TRUNK_STATE_READY, "Ready");
}

// Chips on a trunked channel: the system's name, what the radio does on it, power. Slot and color code are the
// site's, not the channel's. On the fallback channel the name and frequency rows are that channel's
static void draw_chips_t3(const radio_view_t *v)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *f = L->small;
	static char name[CODEPLUG_NAME_LEN + 1];
	static uint8_t named;		// the system name holds (n + 1; 0 none): read once, not every frame
	if (named != v->t3.sys) {
		named = v->t3.sys;
		if (!ui_svc_t3_name((uint8_t)(v->t3.sys - 1u), name) || name[0] == '\0')
			str_copy(name, sizeof name, TR(TRUNK_WORD_SYSTEM, "System"));
	}
	bool warn;
	const char *st = t3_state_word(v, &warn);
	const char *pw = ui_power_name(v->power, v->ch.tx_hz);
	int room = gfx_width() - gfx_text_width(f, st) - gfx_text_width(f, pw) - 2 * f->w;
	char fit[CODEPLUG_NAME_LEN + 4];
	int x = 0;
	if (room > 0) {
		gfx_text_fit(f, name, room, fit, sizeof fit);
		x = gfx_text(f, x, L->chips_y, fit, ui_col.fg) + f->w;
	}
	x = gfx_text(f, x, L->chips_y, st, warn ? ui_col.warn : ui_col.fg) + f->w;
	if (x + gfx_text_width(f, pw) <= gfx_width())
		gfx_text(f, x, L->chips_y, pw, ui_col.fg);
}
#endif

// Chips: timeslot, color code, repeater / direct, roaming, power, hear all
static void draw_chips_dmr(const radio_view_t *v, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *f = L->small;
	char buf[40];
	sbuf_t b;
	// Timeslot and color code, each with the dot when it is a temporary change
	int x = 0;
	for (int k = 0; k < 2; k++) {
		bool temp = (v->temp & (k ? RADIO_TEMP_CC : RADIO_TEMP_TS)) != 0;
		sb_init(&b, buf, sizeof buf);
		if (temp)
			sb_str(&b, GLYPH_DOT);
		sb_str(&b, k ? "CC" : "TS");
		sb_u32(&b, k ? (v->dmr.active ? v->dmr.cc : v->ch.color_code) : (v->dmr.ts ? v->dmr.ts : v->ch.timeslot), 1);
		x = gfx_text(f, x, L->chips_y, buf, temp ? ui_col.warn : ui_col.fg) + f->w;
	}
	if (v->dmr.rmo)
		x = gfx_text(f, x, L->chips_y, "Rpt", ui_col.fg) + f->w;	// a repeater channel; the signal bars show it heard
#if CONFIG_DMR_ROAMING
	// Roaming here: Roam, Lock when locked to the site, amber Roam? when the site is weak (dmr-roaming.md 6.2)
	if (v->roam.state != RROAM_STATE_OFF) {
		bool lock = v->roam.state == RROAM_STATE_LOCKED;
		x = gfx_text(f, x, L->chips_y, lock ? TR(HOME_CHIP_ROAM_LOCK, "Lock") : v->roam.weak ?
			TR(HOME_CHIP_ROAM_WEAK, "Roam?") : TR(HOME_CHIP_ROAM, "Roam"),
			     v->roam.weak ? ui_col.warn : ui_col.fg) + f->w;
	}
#endif
	bool pw_temp = (v->temp & RADIO_TEMP_POWER) != 0;
	if (pw_temp)
		x = gfx_text(f, x, L->chips_y, GLYPH_DOT, ui_col.warn);
	x = gfx_text(f, x, L->chips_y, ui_power_name(v->power, v->ch.tx_hz), pw_temp ? ui_col.warn : ui_col.fg) + f->w;
	if (L->zone_y < 0 && v->vfo && !v->ch.rx_only && v->ch.tx_hz != v->ch.rx_hz) {
		// A split VFO with no top row for its TX frequency: the offset here ("+600k")
		sb_init(&b, buf, sizeof buf);
		sb_split(&b, v->ch.rx_hz, v->ch.tx_hz);
		if (x + gfx_text_width(f, buf) <= gfx_width())
			x = gfx_text(f, x, L->chips_y, buf, ui_col.warn) + f->w;
	}
	// Measured, not counted: a translation may be longer
	const char *priv = TR(HOME_CHIP_PRIVACY, "Priv");
	x = draw_dmon_chip(f, x, L->chips_y, v->dmr.hear_all || s->hear_all);
	if ((s->privacy || v->dmr.privacy) && x + gfx_text_width(f, priv) <= gfx_width())
		gfx_text(f, x, L->chips_y, priv, ui_col.priv);
}

#if CONFIG_DMR_TRUNK
// Activity on Home while the radio searches a trunked system and hears only another one: what it heard, to compare
// with the system's settings (dmr-trunking.md 12.4): "Heard: Huge, net 0" / "site 83" (and the category when the
// site takes one only), or the first line alone where there is room for one. A system of another kind (no C_SYScode):
// "Incompatible system" / "Cannot join"
static __attribute__((noinline)) void draw_t3_other(const radio_view_t *v, int y)
{
	const font_t *sm = ui_layout.small;
	int w = gfx_width();
	char a[48], c[40], fit[48];
	sbuf_t b;
	t3_syscode_t sc;
	if (v->t3.other == 0) {
		// Only a trunking system of another kind heard (its own FID, no ETSI Aloha): no setting helps
		gfx_text_fit(sm, TR(TRUNK_OTHER_KIND, "Incompatible system"), w, fit, sizeof fit);
		if (ui_layout.activity_h >= 2 * sm->h) {
			gfx_text(sm, 0, y, fit, ui_col.warn);
			gfx_text_fit(sm, TR(TRUNK_OTHER_KIND_NOTE, "Cannot join"), w, fit, sizeof fit);
			gfx_text(sm, 0, y + sm->h, fit, ui_col.fg);
		} else {
			gfx_text(sm, 0, y + (ui_layout.activity_h - sm->h) / 2, fit, ui_col.warn);
		}
		return;
	}
	t3_syscode_split(v->t3.other, &sc);
	static const tr_id_t model[4] = {	// the editor's network model names
		TRN(TRUNK_MODEL_TINY, "Tiny"), TRN(TRUNK_MODEL_SMALL, "Small"), TRN(TRUNK_MODEL_LARGE, "Large"),
		TRN(TRUNK_MODEL_HUGE, "Huge"),
	};
	sb_init(&b, a, sizeof a);
	sb_str(&b, TR(TRUNK_OTHER_HEARD, "Heard: "));
	sb_str(&b, tr(model[sc.model & 3u]));
	sb_str(&b, TR(TRUNK_OTHER_NET, ", net "));
	sb_u32(&b, sc.net, 1);
	sb_init(&b, c, sizeof c);
	sb_str(&b, TR(TRUNK_OTHER_SITE, "site "));
	sb_u32(&b, sc.site, 1);
	if (sc.par == T3_PAR_A)
		sb_str(&b, TR(TRUNK_OTHER_CAT_A, ", category A only"));
	else if (sc.par == T3_PAR_B)
		sb_str(&b, TR(TRUNK_OTHER_CAT_B, ", category B only"));
	if (ui_layout.activity_h >= 2 * sm->h) {
		gfx_text_fit(sm, a, w, fit, sizeof fit);
		gfx_text(sm, 0, y, fit, ui_col.warn);
		gfx_text_fit(sm, c, w, fit, sizeof fit);
		gfx_text(sm, 0, y + sm->h, fit, ui_col.fg);
		return;
	}
	// One line: the model and network, what a wrong setting usually is
	gfx_text_fit(sm, a, w, fit, sizeof fit);
	gfx_text(sm, 0, y + (ui_layout.activity_h - sm->h) / 2, fit, ui_col.warn);
}
#endif

#if (CONFIG_CALLER_BIG && CONFIG_CALLER_DETAILS && CONFIG_DMR) || CONFIG_HEARD_LIST
// A callsign: letters and a digit, capitals, 3 to 10 of them with what follows a slash
static bool is_callsign(const char *s, const char *end)
{
	bool letter = false, digit = false;
	if (end - s < 3 || end - s > 10)
		return false;
	for (; s < end; s++) {
		if (*s >= 'A' && *s <= 'Z')
			letter = true;
		else if (*s >= '0' && *s <= '9')
			digit = true;
		else if (*s != '/')
			return false;
	}
	return letter && digit;
}
#endif

#if CONFIG_CALLER_DETAILS && CONFIG_DMR
// UI-owned scratch: a full database label must not enlarge the deepest drawing stack on small tasks.
static char caller_label[49], caller_fit[49];
static void fit_end(const font_t *f, const char *s, int max_w, char *out, size_t len);

// The radio's src_name holds a database record cut to CODEPLUG_NAME_LEN characters ("W8ABC Dave Detro") until the
// UI's caller cache has the whole record: a name that fills it ends at its last whole word instead
static void caller_whole_words(char *name)
{
	char *space = strlen(name) >= CODEPLUG_NAME_LEN ? strrchr(name, ' ') : NULL;
	if (space != NULL && space > name)
		*space = 0;
}
#endif

// The caller on one line: a name with the details off is cut in the middle as other names are; with them on, the
// record is cut at its end (its callsign and name come first)
static void caller_fit_line(const font_t *f, const char *caller, int w, char *out, size_t len)
{
#if CONFIG_CALLER_DETAILS && CONFIG_DMR
	fit_end(f, caller, w, out, len);
#else
	gfx_text_fit(f, caller, w, out, len);
#endif
}

// Activity on Home, DMR idle: the last call heard. Two lines where they fit (the caller, then where and when), else
// one line where the caller's name gives way first: "Joe Smith" / "TG 91, 11s ago", or "Joe Smith  TG 91 11s ago"
static __attribute__((noinline)) void draw_last_heard(const radio_view_t *v, const ui_state_t *s, int y)
{
	const font_t *sm = ui_layout.small;
	const radio_dmr_view_t *d = &v->dmr;
	int w = gfx_width();
	char who[24], where[48], fit[48];
	sbuf_t b;
	if (d->last_ms == 0) {
		gfx_text(sm, 0, y + (ui_layout.activity_h - sm->h) / 2, TR(EMPTY_NO_CALLS_HEARD, "No calls heard yet"),
			ui_col.dim);	// centered
		return;
	}
	sb_init(&b, who, sizeof who);
	sb_caller(&b, &d->last);
	const char *caller = who;
#if CONFIG_CALLER_DETAILS && CONFIG_DMR
	// The whole database record once the caller cache has it, else src_name to its last whole word; either is cut
	// at its end, never inside a word
	bool database;
	caller = ui_svc_caller_text(RADIO_MODE_DMR, d->last.src, &database);
	if (!caller[0] || !d->last.src_name[0]) {
		caller_whole_words(who);
		caller = who;
	}
#endif
	sb_init(&b, where, sizeof where);
	if (d->last.group) {
		sb_str(&b, "TG ");
		sb_u32(&b, d->last.dst, 1);
	} else {
		sb_str(&b, d->last.to_us ? TR(CALL_VALUE_TO_YOU, "To you") : TR(VALUE_PRIVATE, "Private"));
	}
	sb_chr(&b, ' ');
	sb_age(&b, s->now_ms - d->last_ms);
	if (ui_layout.activity_h >= 2 * sm->h) {
		caller_fit_line(sm, caller, w, fit, sizeof fit);
		gfx_text(sm, 0, y, fit, who_color());
		gfx_text_fit(sm, where, w, fit, sizeof fit);
		gfx_text(sm, 0, y + sm->h, fit, ui_col.dim);
		return;
	}
	// One line: where and when on the right as the longest form that leaves the name 6 characters, the name before it
	y += (ui_layout.activity_h - sm->h) / 2;
	gfx_text_fit(sm, where, w - 7 * sm->w, fit, sizeof fit);
	int ww = gfx_text_width(sm, fit);
	gfx_text(sm, w - ww, y, fit, ui_col.dim);
	caller_fit_line(sm, caller, w - ww - sm->w, fit, sizeof fit);
	gfx_text(sm, 0, y, fit, who_color());
}

#if CONFIG_YSF
// Activity on Home, YSF idle: the last YSF call heard (ui_state_t.ysf_last), as DMR's: "N1ABC" / "DG-ID 12 11s ago"
static void draw_last_heard_ysf(const ui_state_t *s, int y)
{
	const font_t *sm = ui_layout.small;
	int w = gfx_width();
	char where[32], fit[48];
	sbuf_t b;

	if (s->ysf_last_ms == 0) {
		gfx_text(sm, 0, y + (ui_layout.activity_h - sm->h) / 2, TR(EMPTY_NO_CALLS_HEARD, "No calls heard yet"),
			ui_col.dim);
		return;
	}
	sb_init(&b, where, sizeof where);
	sb_str(&b, "DG-ID ");
	sb_u32(&b, s->ysf_last_dgid, 2);
	sb_chr(&b, ' ');
	sb_age(&b, s->now_ms - s->ysf_last_ms);
	if (ui_layout.activity_h >= 2 * sm->h) {
		gfx_text_fit(sm, s->ysf_last, w, fit, sizeof fit);
		gfx_text(sm, 0, y, fit, who_color());
		gfx_text_fit(sm, where, w, fit, sizeof fit);
		gfx_text(sm, 0, y + sm->h, fit, ui_col.dim);
		return;
	}
	// One line: the callsign whole (10 at most), where and when in what is left
	y += (ui_layout.activity_h - sm->h) / 2;
	gfx_text_fit(sm, s->ysf_last, w, fit, sizeof fit);
	int cw = gfx_text_width(sm, fit);
	gfx_text(sm, 0, y, fit, who_color());
	gfx_text_fit(sm, where, w - cw - sm->w, fit, sizeof fit);
	gfx_text(sm, w - gfx_text_width(sm, fit), y, fit, ui_col.dim);
}
#endif

#if CONFIG_RX_AGC
static bool rx_audio_levels(void)
{
	return ui_svc_setting_get(UI_SET_RX_AUDIO_LEVELS) != 0;
}

// The mode's RX AGC choice in force, 0 = Off: with Digital AGC RX On it is the radio's default, not the stored row
static uint8_t rx_agc_in_force(rx_agc_mode_t mode)
{
	int32_t stored = ui_svc_setting_get(ui_set_rx_agc(mode));
	return dagc_rx(ui_svc_setting_get(UI_SET_AGC_RX_AUTO) == 0, (uint8_t)(stored < 0 ? 0 : stored),
		       board.rx_agc_default_db);
}

static void rx_audio_text(rx_agc_mode_t mode, char *buf, size_t len)
{
	rx_agc_view_t a;
	rx_agc_view(mode, &a);
	sbuf_t b;
	sb_init(&b, buf, len);
	sb_str(&b, TR(AGC_LABEL_PREFIX, "AGC "));
	if (rx_agc_in_force(mode) == 0) {
		sb_str(&b, TR(VALUE_OFF, "Off"));
		return;
	}
	if (a.valid) {
		sb_i32(&b, a.input_dbfs);
		sb_str(&b, " > ");
		sb_i32(&b, a.output_dbfs);
	} else {
		sb_str(&b, "-- > --");
	}
	sb_str(&b, " dBFS");
}
bool ui_svc_rx_audio_text(uint8_t mode, char *out, size_t len)
{
	rx_agc_mode_t agc;
	switch (mode) {
	case RADIO_MODE_DMR: agc = RX_AGC_DMR; break;
	case RADIO_MODE_P25: agc = RX_AGC_P25; break;
	case RADIO_MODE_NXDN: agc = RX_AGC_NXDN; break;
	case RADIO_MODE_YSF: agc = RX_AGC_YSF; break;
	case RADIO_MODE_M17: agc = RX_AGC_M17; break;
	default: if (len) out[0] = 0; return false;
	}
	if (!rx_audio_levels() || rx_agc_in_force(agc) == 0) {
		if (len) out[0] = 0;
		return false;
	}
	rx_audio_text(agc, out, len);
	return true;
}
#endif


#if CONFIG_CALLER_BIG && CONFIG_CALLER_DETAILS && CONFIG_DMR
// ---- who is talking, to be read at a glance (u208): the callsign at twice a font's size, in a color of its own

// The caller's color: the highlight color, or the theme's own. Not a color that means something (RX, TX, warning)
static color_t caller_color(void)
{
	if (gfx_bpp() == 1 || ui_theme == UI_THEME_NIGHT)
		return ui_col.fg;
	if (ui_theme == UI_THEME_LIGHT)
		return ui_col.priv;
	return ui_accent != UI_ACCENT_DEFAULT && ui_accent < UI_ACCENT_COUNT ? ui_col.focus : RGB565(255, 232, 64);
}

// A pixel of a glyph, 0 to 3
static int glyph_cover(const font_t *f, const uint8_t *g, int top, int rows, int px, int py)
{
	py -= top;
	if (g == NULL || px < 0 || px >= f->w || py < 0 || py >= rows)
		return 0;
	const uint8_t *row = g + py * ((f->w * f->bpp + 7) / 8);
	if (f->bpp == 1)
		return (row[px / 8] >> (7 - px % 8) & 1) * 3;
	return row[px / 4] >> (6 - 2 * (px % 4)) & 3;
}

// Text at twice the font's size, from row `first` of its cell, `rows` of them: the shape is smoothed, so it has
// round corners and no steps of two pixels, in the one color
static void text_twice(const font_t *f, int x, int y, int first, int rows, const char *text, color_t c)
{
	const int limit = f->bpp == 1 ? 21 : 22;	// of 48: half, and the inside of a step filled
	for (const char *s = text; *s; s++, x += 2 * f->w) {
		int top = 0, n = 0;
		const uint8_t *g = font_glyph(f, (uint8_t)*s, &top, &n);
		for (int dy = 0; dy < 2 * rows; dy++) {
			int py = first + dy / 2, ny = py + (dy % 2 ? 1 : -1), from = -1;
			for (int dx = 0; dx <= 2 * f->w; dx++) {
				int px = dx / 2, nx = px + (dx % 2 ? 1 : -1);
				bool on = dx < 2 * f->w && 9 * glyph_cover(f, g, top, n, px, py) +
					3 * glyph_cover(f, g, top, n, nx, py) + 3 * glyph_cover(f, g, top, n, px, ny) +
					glyph_cover(f, g, top, n, nx, ny) >= limit;
				if (on && from < 0)
					from = dx;
				if (!on && from >= 0) {
					gfx_fill(x + from, y + dy, dx - from, 1, c);
					from = -1;
				}
			}
		}
	}
#ifdef GFX_FIT_TRACE
	gfx_trace_text(x - 2 * gfx_text_width(f, text), y, 2 * gfx_text_width(f, text), 2 * rows, text);
#endif
}

// The rows of the font's cell that t draws on, [*first, *end): those of a capital at least, so one callsign sits as
// another does, and what stands above it (an accent) or hangs below it. False: a letter the font can't draw twice
static bool twice_rows(const font_t *f, const char *t, int *first, int *end)
{
	int top = 0, n = 0;
#if CONFIG_LANG_ZH
	for (const char *p = t; *p; ) {
		int seq;
		if (gfx_utf8_next(p, &seq) > 0xFF)
			return false;
		p += seq;
	}
#endif
	if (font_glyph(f, 'H', &top, &n) == NULL)
		return false;
	*first = top;
	*end = top + n + 1;
	for (; *t; t++) {
		if (font_glyph(f, (uint8_t)*t, &top, &n) == NULL || n == 0)
			continue;
		if (top < *first)
			*first = top;
		if (top + n > *end)
			*end = top + n;
	}
	return true;
}

// The caller as large as it fits in w by room; returns the row under it
static int draw_big_caller(const char *t, int x, int y, int w, int room, color_t c)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *fonts[] = { font_largest, L->large, L->medium };
	for (unsigned i = 0; i < sizeof fonts / sizeof fonts[0]; i++) {
		const font_t *f = fonts[i];
		int top, end;
		if (!twice_rows(f, t, &top, &end))
			continue;
		int rows = end - top;
		if (2 * gfx_text_width(f, t) > w || 2 * rows + 3 > room)
			continue;
		text_twice(f, x, y + 1, top, rows, t, c);
		return y + 2 * rows + 3;
	}
	const font_t *f = gfx_text_width(L->large, t) <= w ? L->large : L->medium;
	if (f->h > room)
		f = L->small;
	char fit[49];
	gfx_text_fit(f, t, w, fit, sizeof fit);
	gfx_text(f, x, y, fit, c);
	return y + f->h;
}

// As draw_caller_identity below, the callsign big. On a small display the ID line goes when there is a name, unless
// it has more to say than the timeslot (ENC, an emergency)
static int draw_caller_big(uint8_t mode, uint32_t id, const char *fallback, int x, int y, int bottom,
	const char *destination, color_t color)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *sm = L->small;
	int w = gfx_width() - 2 * x;	// x in from both sides (the dual watch pane's outline)
	bool database;
	const char *text = ui_svc_caller_text(mode, id, &database);
	color_t hero = color == ui_col.fg ? caller_color() : color;
	sbuf_t b;
	if (!text[0]) {
		text = fallback;
		database = false;
	}
	while (destination && *destination == ' ')
		destination++;
	if (!text[0]) {	// nobody we know: the number
		sb_init(&b, caller_label, sizeof caller_label);
		sb_u32(&b, id, 1);
		y = draw_big_caller(caller_label, x, y, w, bottom - y - sm->h, hero);
		if (destination && *destination && y + sm->h <= bottom) {
			fit_end(sm, destination, w, caller_fit, sizeof caller_fit);
			gfx_text(sm, x, y, caller_fit, ui_col.dim);
			y += sm->h;
		}
		return y;
	}
	str_copy(caller_label, sizeof caller_label, text);
	if (text == fallback)
		caller_whole_words(caller_label);
	char *rest = strchr(caller_label, ' ');
	if (rest != NULL && (database || is_callsign(caller_label, rest)))
		*rest++ = 0;
	else
		rest = NULL;
	bool tall = gfx_height() > 64;
	y = draw_big_caller(caller_label, x, y, w, bottom - y - (rest ? sm->h : 0) - (tall ? sm->h : 0), hero);
	bool shown = false, medium = tall && bottom - y >= L->medium->h + 2 * sm->h;
	for (int n = medium ? 3 : tall ? 2 : 1; rest && *rest && n > 0; n--) {
		const font_t *f = medium ? L->medium : sm;
		medium = false;
		if (y + f->h + (tall && shown ? sm->h : 0) > bottom)
			break;	// the name before the ID, the ID before the rest
		shown = true;
		// No row below this one, so no ID line: what it says past the ID sits at the right of the name. A timeslot
		// alone only where the name leaves it room
		int dw = destination && *destination && y + f->h + sm->h > bottom ? gfx_text_width(sm, destination) : 0;
		if (dw > w * 2 / 3 || (dw && strchr(destination, ' ') == NULL && gfx_text_width(f, rest) > w - dw - sm->w))
			dw = 0;
		int nw = dw ? w - dw - sm->w : w;
		const char *next = wrap_line(f, rest, nw, caller_fit, sizeof caller_fit);
		if (*next && (n == 1 || y + f->h + (tall ? 2 : 1) * sm->h > bottom))
			fit_end(f, rest, nw, caller_fit, sizeof caller_fit);
		gfx_text(f, x, y, caller_fit, color);
		if (dw)
			gfx_text(sm, x + w - dw, y + f->h - sm->h, destination, color == ui_col.fg ? ui_col.dim : color);
		y += f->h;
		rest = (char *)next;
	}
	if (y + sm->h > bottom)
		return y;
	sb_init(&b, caller_label, sizeof caller_label);
	if (tall || !destination || strchr(destination, ' ') == NULL) {
		sb_str(&b, "ID ");
		sb_u32(&b, id, 1);
		sb_str(&b, "  ");
	}
	if (destination)
		sb_str(&b, destination);
	// Too wide with more to say than the timeslot: without the ID
	bool wide = destination && strchr(destination, ' ') != NULL && gfx_text_width(sm, caller_label) > w;
	fit_end(sm, wide ? destination : caller_label, w, caller_fit, sizeof caller_fit);
	gfx_text(sm, x, y, caller_fit, color == ui_col.fg ? ui_col.dim : color);
	return y + sm->h;
}
#endif

#if CONFIG_CALLER_DETAILS && CONFIG_DMR
// A database record starts with a callsign; private contact names are free text. Keep the numeric ID independent
// of either label. A record shows as callsign, second word, then the rest (the name or where the caller is) where the
// room allows: rows up to bottom (the caller's lines below it stay), the rest word-wrapped on up to 2 rows. Without
// the room for a row of the rest, "callsign second" share a small row and the rest takes the next, so a small display
// still shows where the caller is. The ID line is last, with destination after it ("ID 9991234  TS1")
static int draw_caller_identity(uint8_t mode, uint32_t id, const char *fallback, int x, int y, int bottom,
	const char *destination, color_t color)
{
#if CONFIG_CALLER_BIG
	return draw_caller_big(mode, id, fallback, x, y, bottom, destination, color);
#endif
	const ui_layout_t *L = &ui_layout;
	const font_t *sm = L->small;
	int w = gfx_width() - 2 * x;	// x in from both sides (the dual watch pane's outline)
	bool database;
	const char *text = ui_svc_caller_text(mode, id, &database);
	if (!text[0]) {
		text = fallback;
		database = false;
	}
	int room = bottom - y - sm->h;	// the ID line stays
	if (text[0]) {
		str_copy(caller_label, sizeof caller_label, text);
		if (text == fallback)
			caller_whole_words(caller_label);
		char *second = database ? strchr(caller_label, ' ') : NULL, *rest = NULL;
		if (second) {
			*second++ = 0;
			rest = strchr(second, ' ');
			if (rest)
				*rest++ = 0;
		}
		if (room >= L->large->h + (second ? L->medium->h : 0) + (rest ? sm->h : 0)) {
			const font_t *f = gfx_text_width(L->large, caller_label) <= w ? L->large : L->medium;
			gfx_text_fit(f, caller_label, w, caller_fit, sizeof caller_fit);
			gfx_text(f, x, y, caller_fit, color);
			y += f->h;
			room -= f->h;
			if (second && *second) {
				gfx_text_fit(L->medium, second, w, caller_fit, sizeof caller_fit);
				gfx_text(L->medium, x, y, caller_fit, color);
				y += L->medium->h;
				room -= L->medium->h;
			}
			// The rest word-wrapped, the last row cut at its end
			for (int n = 2; rest && *rest && n > 0 && room >= sm->h; n--) {
				const char *next = wrap_line(sm, rest, w, caller_fit, sizeof caller_fit);
				if (*next && (n == 1 || room < 2 * sm->h))
					fit_end(sm, rest, w, caller_fit, sizeof caller_fit);
				gfx_text(sm, x, y, caller_fit, color);
				y += sm->h;
				room -= sm->h;
				rest = (char *)next;
			}
		} else {
			if (second)
				second[-1] = ' ';	// one row: "callsign second"
			fit_end(sm, caller_label, w, caller_fit, sizeof caller_fit);
			gfx_text(sm, x, y, caller_fit, color);
			y += sm->h;
			if (rest && *rest && room >= 2 * sm->h) {
				fit_end(sm, rest, w, caller_fit, sizeof caller_fit);
				gfx_text(sm, x, y, caller_fit, color);
				y += sm->h;
			}
		}
	}
	sbuf_t b;
	sb_init(&b, caller_label, sizeof caller_label);
	sb_str(&b, "ID ");
	sb_u32(&b, id, 1);
	if (destination)
		sb_str(&b, destination);
	fit_end(sm, caller_label, w, caller_fit, sizeof caller_fit);
	gfx_text(sm, x, y, caller_fit, text[0] && color == ui_col.fg ? ui_col.dim : color);
	return y + sm->h;
}
#endif

// Why a DMR call isn't heard, NULL when it is: the call screen and dual watch's expanded pane say it
static const char *dmr_why(const radio_dmr_view_t *d)
{
	return d->state == RDMR_RX_OTHER ? (d->call.encrypted ? TR(CALL_WHY_ENCRYPTED, "Encrypted: not played") :
		TR(CALL_WHY_OTHER_TG, "Other TG: not played")) : !d->codec ? TR(WHY_NO_CODEC, "No codec: voice off") : NULL;
}

// Receiving and Transmitting: the call takes the screen below the status strip
// A DMR group call playing that PTT does not send to (ADR 010 D3): not an all call, and not to the talk target. Its
// talkgroup line is drawn inverted, and Call back takes it
static bool dmr_call_elsewhere(const radio_view_t *v)
{
	const radio_dmr_view_t *d = &v->dmr;
	return d->call.group && d->call.dst != 0xFFFFFFu && (d->target_private || d->target_id != d->call.dst);
}

// The call screen's hint (ADR 010 D3): digital monitor's found call says so; a call PTT does not answer offers Call
// back when a key has it; with no reply window, where PTT goes ("PTT: TG 51 ...", shorter forms as alternates), since
// PTT does not reply then; else "PTT replies"
static const char *dmr_call_hint(const radio_view_t *v, const ui_state_t *s, char *buf, size_t n)
{
	const radio_dmr_view_t *d = &v->dmr;
	if (d->state == RDMR_RX_OTHER)
		return TR(CALL_HINT_MON_DMON, "MON: digital monitor");
	if (s->call_back_key && dmr_call_elsewhere(v))
		return TR(CALL_HINT_CALL_BACK_THIS_TG, "Call back: this TG");
	if (ui_svc_setting_get(UI_SET_REPLY_S) != 0)
		return TR(HINT_PTT_REPLIES, "PTT replies");
	sbuf_t b;
	sb_init(&b, buf, n);
	sb_str(&b, TR(CALL_HINT_PTT_TO, "PTT: "));
	sb_target_alts(&b, d->target_id, d->target_private, d->target_name, "");
	return buf;
}

#if CONFIG_CALLER_DETAILS
// That hint says something the call screen doesn't say otherwise: a row is kept for it
static bool dmr_hint_matters(const radio_view_t *v, const ui_state_t *s)
{
	return v->dmr.state == RDMR_RX_OTHER || (s->call_back_key && dmr_call_elsewhere(v)) ||
	       ui_svc_setting_get(UI_SET_REPLY_S) == 0;
}
#endif

// The receive meter takes the hint row during a call (draw_receive_signal), so the hint goes in the row above it
// when that row is free; with none free, the meter wins (ADR 010 D3), and this returns false for the caller to draw
// the hint in its usual row. Not inlined: its buffers would sit in the Home draw's frame (the stack check)
static bool __attribute__((noinline)) draw_call_hint(const char *hint, const ui_state_t *s, int y)
{
	const ui_layout_t *L = &ui_layout;
	int hy = L->hint_y - L->small->h;
	if (!CONFIG_SIGNAL_METER || s->large_text || !s->hints || y > hy)
		return false;
	char form[64], fit[64];
	bool more = true;
	for (int level = 0; more; level++) {
		gfx_text_alt(hint, level, form, sizeof form, &more);
		if (gfx_text_width(L->small, key_names(form, fit, sizeof fit, true)) <= gfx_width())
			break;
	}
	call_line(L->small, hy, key_names(form, fit, sizeof fit, true), gfx_bpp() == 1 ? ui_col.fg : ui_col.dim);
	return true;
}

// Not inlined: its frame would sit in the Home draw's, under the deepest UI path (draw_activity; the stack check)
static void __attribute__((noinline)) draw_dmr_call(const radio_view_t *v, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	const radio_dmr_view_t *d = &v->dmr;
	int w = gfx_width();
	char buf[48], title[40];
	sbuf_t b;

	sb_init(&b, title, sizeof title);
	if (v->state == RS_TX && d->target_private && d->target_id != 0xFFFFFFu) {
		// A private call says so where a group call has its "TG": "Private 9991234", else "Private"
		sb_str(&b, TEXT_ALT_OPEN);
		sb_str(&b, TR(CALL_BODY_PRIVATE_ID, "Private "));
		sb_u32(&b, d->target_id, 1);
		sb_str(&b, TEXT_ALT_NEXT);
		sb_str(&b, TR(VALUE_PRIVATE, "Private"));
		sb_str(&b, TEXT_ALT_CLOSE);
	} else if (v->state == RS_TX) {
		sb_target(&b, d->target_id, d->target_private, "");
	} else {
		sb_call_dst(&b, &d->call);
	}
	gfx_clear(ui_col.bg);
	int y = ui_draw_top(v, s, NULL, title) + 1;

	if (v->state == RS_TX) {
		const char *word = TR(STATE_TALKING, "TALKING");
		switch (d->state) {
		case RDMR_TX_WAIT: word = d->rmo && !d->repeater_up ? TR(CALL_STATE_WAKING_RPT, "WAKING RPT") :
			TR(CALL_STATE_WAITING, "WAITING"); break;
		// the channel is ours: the talk permit sounds now
		case RDMR_TX_PERMIT: word = TR(CALL_STATE_ADMITTED, "ADMITTED"); break;
		case RDMR_TX_ENDING: word = TR(CALL_STATE_ENDING, "ENDING"); break;
		default: break;
		}
		const font_t *big = gfx_text_width(L->large, word) <= w ? L->large : L->medium;
		gfx_text_fit(big, word, w, buf, sizeof buf);	// a translation too wide even for the medium font
		gfx_text(big, 0, y, buf, ui_col.tx);
		y += big->h + 2;
		// The target with its name, else its short form: a talkgroup's number, a private contact's name
		sb_init(&b, buf, sizeof buf);
		sb_target_alts(&b, d->target_id, d->target_private, d->target_name, "");
		y = call_line(L->medium, y, buf, ui_col.fg);
		if (v->vfo) {	// a channel has its name in the codeplug; the VFO has only its TX frequency
			sb_init(&b, buf, sizeof buf);
			sb_str(&b, "TX ");
			sb_freq(&b, v->ch.tx_hz);
			sb_str(&b, " MHz");
			y = call_line(L->small, y, buf, ui_col.tx);
		}
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, "TS");
		sb_u32(&b, d->ts, 1);
		sb_str(&b, " CC");
		sb_u32(&b, d->cc, 1);
		sb_str(&b, d->target_private ? TR(CALL_BODY_TO_PRIVATE, " Private") : TR(CALL_BODY_TO_GROUP, " Group"));
		if (d->rmo)
			sb_str(&b, " RPT");
		if (d->privacy)
			sb_str(&b, " ENC");
		y = call_line(L->small, y, buf, ui_col.dim);
		sb_init(&b, buf, sizeof buf);
		sb_mmss(&b, v->tx_elapsed_ms / 1000u);
		if (v->tot_s) {
			sb_str(&b, TR(PART_OF, " of "));	// the time-out
			sb_mmss(&b, v->tot_s);
		}
		call_line(L->small, y, buf, ui_col.fg);
		ui_draw_hint(d->state == RDMR_TX_ENDING ? TR(CALL_HINT_FINISHING, "Finishing the call") :
			TR(CALL_HINT_RELEASE_PTT, "Release PTT to stop"), false);
		return;
	}

	bool emergency = CONFIG_DMR_EMERGENCY && d->call.emergency;

#if CONFIG_RX_AGC && !CONFIG_CALLER_DETAILS
	bool levels = rx_audio_levels() && d->state == RDMR_RX && d->codec;
	bool compact_levels = levels && gfx_height() <= 64;
#endif
#if CONFIG_CALLER_DETAILS
	bool caller_levels = d->state == RDMR_RX && d->codec &&
		ui_svc_rx_audio_text(RADIO_MODE_DMR, buf, sizeof buf);
#endif

#if CONFIG_CALLER_DETAILS
	sb_init(&b, buf, sizeof buf);
	bool gateway = !d->call.src_name[0] && ui_sb_gw_caller(&b, d->call.src);
	if (gateway)
		y = call_line(L->medium, y, buf, ui_col.fg);
	sb_init(&b, buf, sizeof buf);
	if (!gateway)
		sb_str(&b, "  ");	// the slot goes on the ID line, a row more for the caller
#else
	// Receiving: the caller large, then ID, alias, talkgroup, signal
	sb_init(&b, buf, sizeof buf);
	sb_caller(&b, &d->call);
	const font_t *big = gfx_text_width(L->large, buf) <= w ? L->large : L->medium;
	char fit[40];
	gfx_text_fit(big, buf, w, fit, sizeof fit);
	gfx_text(big, 0, y, fit, emergency ? ui_col.warn : (d->state == RDMR_RX ? ui_col.fg : ui_col.dim));
	y += big->h;
	sb_init(&b, buf, sizeof buf);
	if (d->call.src_name[0] != '\0') {
		sb_u32(&b, d->call.src, 1);
		sb_chr(&b, ' ');
	}
#endif
	sb_str(&b, "TS");
	sb_u32(&b, d->rx_ts ? d->rx_ts : d->ts, 1);
	if (d->hear_all && d->rx_cc != d->cc) {	// found by digital monitor: the code to set to talk to them
		sb_str(&b, " CC");
		sb_u32(&b, d->rx_cc, 1);
	}
	if (d->late_entry)
		sb_str(&b, TR(CALL_CHIP_LATE, " late"));
	if (d->call.encrypted)
		sb_str(&b, " ENC");	// privacy marker (played only with the key, never after a PI header)
	if (emergency)
		sb_str(&b, TR(CALL_CHIP_EMERGENCY, " EMERGENCY"));
#if CONFIG_CALLER_DETAILS
	// The rows under the caller come first, and the caller takes the size they leave: why it isn't heard or where it
	// goes, the levels, and a hint that says more than that PTT replies (the meter has the hint row). An alias comes
	// before the caller's size too, but never takes one of those rows, nor the callsign's size on the smallest display
	bool hint_row = CONFIG_SIGNAL_METER && !s->large_text && s->hints && dmr_hint_matters(v, s);
	int below = 1 + caller_levels + hint_row;
	bool alias = d->alias[0] != '\0' && s->alias_show && (!caller_levels || gfx_height() > 64);
	if (!gateway)
		y = draw_caller_identity(RADIO_MODE_DMR, d->call.src, d->call.src_name, 0, y,
			L->hint_y - (below + (alias && !(hint_row && gfx_height() <= 64))) * L->small->h, buf,
			emergency ? ui_col.warn : ui_col.fg);
	else
#endif
	y = call_line(L->small, y, buf, emergency ? ui_col.warn : ui_col.dim);
#if CONFIG_CALLER_DETAILS
	int rows = (L->hint_y - y) / L->small->h - below;	// for the alias and the position
	if (alias && rows > 0) {
#else
	if (d->alias[0] != '\0' && s->alias_show
#if CONFIG_RX_AGC
	    && !compact_levels
#endif
	) {
#endif
		// The talker alias in quotes, on two lines when it needs them and they fit above the signal line
		char lines[2][64];
		sb_init(&b, buf, sizeof buf);
		sb_chr(&b, '"');
		sb_str(&b, d->alias);
		sb_chr(&b, '"');
#if CONFIG_CALLER_DETAILS
		int room = rows;
#else
		int room = (L->hint_y - y) / L->small->h - 2;
#if CONFIG_RX_AGC
		if (levels)
			room--;
#endif	// the talkgroup and signal lines stay
#endif
		int n = wrap_lines(L->small, buf, w, room >= 2 ? 2 : 1, lines, false);
		for (int i = 0; i < n; i++)
			y = call_line(L->small, y, lines[i], ui_col.fg);
	}
	if (d->call.gps_valid
#if CONFIG_CALLER_DETAILS
	    && y + (below + 1) * L->small->h <= L->hint_y
#elif CONFIG_RX_AGC
	    && !compact_levels
#endif
	) {	// the caller's ETSI GPS Info: how far and which way, else where
		sb_init(&b, buf, sizeof buf);
		if (d->call.gps_range) {
			sb_range(&b, d->call.gps_dist_m, d->call.gps_bearing);
		} else {
			sb_degrees(&b, d->call.gps_lat);
			sb_chr(&b, ' ');
			sb_degrees(&b, d->call.gps_lon);
		}
		y = call_line(L->small, y, buf, ui_col.fg);
	}
	// Then why it isn't heard, or where the call goes ("TG 91 World")
	const char *why = dmr_why(d);
	if (why != NULL && d->state == RDMR_RX_OTHER && dmr_call_elsewhere(v) && y + L->small->h <= L->hint_y) {
		// a call on another talkgroup, not played: its line stands for the talkgroup line, inverted too (ADR 010 D3)
		gfx_text_fit(L->small, why, w, title, sizeof title);
		gfx_text_bg(L->small, 0, y, title, ui_col.bg, ui_col.warn);
		y += L->small->h;
	} else if (why != NULL) {
		y = call_line(L->small, y, why, ui_col.warn);
	} else {
		sb_init(&b, buf, sizeof buf);
		sb_call_dst(&b, &d->call);
		if (dmr_call_elsewhere(v) && y + L->small->h <= L->hint_y) {
			// a talkgroup PTT does not send to: inverted, so it shows on a monochrome display too (ADR 010 D3)
			gfx_text_fit(L->small, buf, w, title, sizeof title);
			gfx_text_bg(L->small, 0, y, title, ui_col.bg, where_color());
			y += L->small->h;
		} else {
			y = call_line(L->small, y, buf, where_color());
		}
	}
#if CONFIG_CALLER_DETAILS
	if (caller_levels && ui_svc_rx_audio_text(RADIO_MODE_DMR, buf, sizeof buf))
		y = call_line(L->small, y, buf, ui_col.rx);
#elif CONFIG_RX_AGC
	if (levels && y + 2 * L->small->h > L->hint_y) {
		rx_audio_text(RX_AGC_DMR, buf, sizeof buf);
		y = call_line(L->small, y, buf, ui_col.dim);
		levels = false;
	}
#endif
	if ((!CONFIG_SIGNAL_METER || s->large_text) && y + L->small->h <= L->hint_y) {
		int16_t dbm = d->rssi_dbm != 0 ? d->rssi_dbm : v->rssi_dbm;
		sb_init(&b, buf, sizeof buf);
		sb_i32(&b, dbm);
		sb_str(&b, " dBm");
		int tw = gfx_text_width(L->small, buf);
		gfx_text(L->small, w - tw, y, buf, ui_col.fg);
		draw_meter(0, y + L->small->h / 4, w - tw - L->small->w, L->small->h / 2, dbm);
	}
#if CONFIG_RX_AGC && !CONFIG_CALLER_DETAILS
	if (levels) {
		rx_audio_text(RX_AGC_DMR, buf, sizeof buf);
		y = call_line(L->small, y + L->small->h, buf, ui_col.dim);
	}
#endif
	const char *hint = dmr_call_hint(v, s, buf, sizeof buf);
	if (!draw_call_hint(hint, s, y))
		ui_draw_hint(hint, false);
}
#endif

#if CONFIG_AIR
// A P25, NXDN, YSF or M17 call coming in (air_call): whether one is heard now, and its fields. YSF names its caller
// by callsign (call, "" until heard) and its target by DG-ID: dgid >= 0. M17 names both by callsign (m17_src)
typedef struct {
	bool played, enc, unit;
	bool ran_only;		// NXDN: a group call to the Null Group ID 0, the RAN alone choosing who hears it
	uint32_t src, dst;
	const char *name;
	const char *dst_name;	// P25 and NXDN: the target's contact name (radio_view_t air_dst_name); "" for none
#if CONFIG_M17
	const char *m17_src, *m17_dst;
	uint8_t m17_can, m17_deny;	// M17_DENY_*
#endif
#if CONFIG_DSTAR
	const char *ds_my, *ds_ur;	// D-STAR names both by callsign; ds_ur "CQCQCQ" when the header isn't known
#endif
#if CONFIG_YSF
	bool not_dn, data;
	const char *call;
	int16_t dgid;
	uint8_t dt;		// YSF's data type (YSF_DT_*): the voice mode shown
#endif
} air_call_t;

static bool air_call(const radio_view_t *v, air_call_t *c)
{
	memset(c, 0, sizeof *c);
	c->name = c->dst_name = "";
#if CONFIG_DSTAR
	if (v->ch.mode == RADIO_MODE_DSTAR && (v->dstar.flags & RADIO_DSTAR_RX) != 0) {
		c->played = (v->dstar.flags & RADIO_DSTAR_PLAYED) != 0;
		c->ds_my = v->dstar.my;
		c->ds_ur = v->dstar.ur[0] != '\0' ? v->dstar.ur : "CQCQCQ";
#if CONFIG_YSF
		c->dgid = -1;
#endif
		return true;
	}
#endif
#if CONFIG_M17
	if (v->ch.mode == RADIO_MODE_M17 && (v->m17.flags & RADIO_M17_RX) != 0) {
		c->played = (v->m17.flags & RADIO_M17_PLAYED) != 0;
		c->m17_deny = v->m17.deny;
		c->enc = c->m17_deny == M17_DENY_ENC;
		c->m17_src = v->m17.src;
		c->m17_dst = v->m17.dst;
		c->m17_can = v->m17.can;
#if CONFIG_YSF
		c->dgid = -1;
#endif
		return true;
	}
#endif
#if CONFIG_YSF
	c->dgid = -1;
	if (v->ch.mode == RADIO_MODE_YSF && (v->ysf.flags & RADIO_YSF_RX) != 0) {
		c->played = (v->ysf.flags & RADIO_YSF_PLAYED) != 0;
		c->not_dn = (v->ysf.flags & RADIO_YSF_NOT_DN) != 0;
		c->data = (v->ysf.flags & RADIO_YSF_DATA) != 0;
		c->call = v->ysf.src;
		c->dgid = v->ysf.dgid;
		c->dt = v->ysf.dt;
		return true;
	}
#endif
#if CONFIG_P25
	if (v->ch.mode == RADIO_MODE_P25 && (v->p25.flags & RADIO_P25_RX) != 0) {
		const radio_p25_view_t *p = &v->p25;
		c->played = (p->flags & RADIO_P25_PLAYED) != 0;
		c->enc = (p->flags & RADIO_P25_ENC) != 0;
		c->unit = (p->flags & RADIO_P25_UNIT) != 0;
		c->name = ui_svc_p25_name(p->src);
		c->dst_name = v->air_dst_name;
		c->src = p->src;
		c->dst = p->dst;
		return true;
	}
#endif
#if CONFIG_NXDN
	if (v->ch.mode == RADIO_MODE_NXDN && (v->nxdn.flags & RADIO_NXDN_RX) != 0) {
		const radio_nxdn_view_t *n = &v->nxdn;
		c->played = (n->flags & RADIO_NXDN_PLAYED) != 0;
		c->enc = (n->flags & RADIO_NXDN_ENC) != 0;
		c->unit = (n->flags & RADIO_NXDN_UNIT) != 0;
		c->dst_name = v->air_dst_name;
		c->src = n->src;
		c->dst = n->dst;
#if CONFIG_NXDN_ID_LOOKUP
		bool database;	// the cached callsign (a contact or the NXDN ID directory), "" until the lookup answers
		c->name = ui_svc_caller_text(RADIO_MODE_NXDN, n->src, &database);
#endif
		c->ran_only = !c->unit && n->dst == 0u;	// the Null Group ID (TS 1-B 8.1.1.1)
		return true;
	}
#endif
	(void)v;
	(void)c;
	return false;
}
#endif

#if CONFIG_APRS_RX
// The last APRS message, when nothing was heard since it came: Home's line for it ("APRS: N1ABC 5s ago")
static bool sb_aprs_last(sbuf_t *b, const radio_view_t *v, const ui_state_t *s)
{
	aprs_view_t a;
	if (!ui_svc_aprs_view(&a) || a.last_msg_ms == 0 || (v->last_rx_ms != 0 && a.last_msg_ms + 2000u < v->last_rx_ms))
		return false;
	sb_str(b, TR(APRS_ACTIVITY_LAST_MSG, "APRS: "));
	sb_str(b, a.last_msg_from);
	sb_str(b, " ");
	sb_age(b, s->now_ms - a.last_msg_ms);
	return true;
}
#endif

#if CONFIG_HEARD_LIST
// ---- the last stations heard on a digital channel, newest first, each once (until the radio is turned off)
static void fit_end(const font_t *f, const char *s, int max_w, char *out, size_t len);

#define HEARD_MAX	5
#define HEARD_NXDN	0x80000000u	// an NXDN ID is another number than the same DMR or P25 ID
typedef struct {
	char who[24];		// "N1ABC Joe", or the ID
	uint32_t id, ms;	// id: 0 for a mode that names its callers by callsign
	uint32_t to;		// where the call went, its kind in the top byte (HEARD_TO_*)
} heard_t;
#define HEARD_TO_NONE		0u	// a mode without one, or not known
#define HEARD_TO_GROUP		1u	// the talkgroup below it
#define HEARD_TO_DGID		2u
#define HEARD_TO_US		3u	// a private call to us
#define HEARD_TO_PRIVATE	4u	// another's
#define HEARD_TO(kind, id)	((kind) << 24 | ((id) & 0xFFFFFFu))
static heard_t heard[HEARD_MAX];
static uint8_t heard_n;
static uint32_t heard_dmr_ms;	// radio_dmr_view_t last_ms of the call noted last

// By ID, or by callsign: the same station in a mode that sends no ID, or a person's other ID. Not by another name's
// first word: two contacts may share it
static bool heard_same(const heard_t *h, const char *who, uint32_t id)
{
	if (id != 0 && h->id == id)
		return true;
	if ((id == 0 || h->id == 0) && who[0] != '\0' && strcmp(h->who, who) == 0)
		return true;	// "N1ABC-7", "PARROT"
	size_t n = strcspn(who, " ");
	return is_callsign(who, who + n) && strcspn(h->who, " ") == n && memcmp(h->who, who, n) == 0;
}

static void heard_add(const char *who, uint32_t id, uint32_t to, uint32_t ms)
{
	if (id == 0 && who[0] == '\0')
		return;		// not known yet
	heard_t e = { .id = id, .ms = ms, .to = to };
	str_copy(e.who, sizeof e.who, who);
	uint8_t n = 0;
	for (uint8_t i = 0; i < heard_n; i++) {
		const heard_t *h = &heard[i];
		if (!heard_same(h, e.who, e.id)) {
			heard[n++] = *h;
			continue;
		}
		// The station's last row goes, but for what this call doesn't say
		size_t call = strcspn(e.who, " ");
		if (e.who[0] == '\0' || (strlen(h->who) > strlen(e.who) && strncmp(h->who, e.who, call) == 0))
			str_copy(e.who, sizeof e.who, h->who);
		if (e.id == 0)
			e.id = h->id;
	}
	heard_n = n;
	if (e.who[0] == '\0') {
		sbuf_t b;
		sb_init(&b, e.who, sizeof e.who);
		sb_u32(&b, e.id & ~HEARD_NXDN, 1);
	}
	if (heard_n < HEARD_MAX)
		heard_n++;
	memmove(&heard[1], &heard[0], (heard_n - 1u) * sizeof heard[0]);
	heard[0] = e;
}

void ui_heard_clear(void)
{
	heard_n = 0;
	heard_dmr_ms = 0;
}

#if CONFIG_AIR
static uint32_t heard_own_key;	// the call heard now is our own: its ID, or its callsign's hash; 0 for none

static uint32_t heard_key(const char *s)
{
	uint32_t h = 2166136261u;
	while (*s)
		h = (h ^ (uint8_t)*s++) * 16777619u;
	return h | 1u;
}

// Our own call, come back through a hotspot or a node. Asked only of a station that isn't on top of the list already:
// the codeplug is read for it
static bool heard_own(const radio_view_t *v, const air_call_t *c, const char *who)
{
	char own[24] = "";
	switch (v->ch.mode) {
#if CONFIG_M17
	case RADIO_MODE_M17: ui_svc_m17_callsign(own); break;
#endif
#if CONFIG_DSTAR
	case RADIO_MODE_DSTAR: ui_svc_dstar_callsign(own); break;
#endif
#if CONFIG_YSF
	case RADIO_MODE_YSF: ui_svc_ysf_callsign(own); break;
#endif
#if CONFIG_P25
	case RADIO_MODE_P25: {
		uint32_t id = ui_svc_p25_unit_id();
		return c->src == (id != 0 ? id : codeplug_dmr_id());
	}
#endif
#if CONFIG_NXDN
	case RADIO_MODE_NXDN: {
		uint32_t id = ui_svc_nxdn_unit_id();
		return c->src == (id != 0 ? id : codeplug_dmr_id());
	}
#endif
	default: return false;
	}
	(void)c;
	return own[0] != '\0' && strcmp(own, who) == 0;
}
#endif

void ui_heard_update(const radio_view_t *v, uint32_t now)
{
#if CONFIG_DMR
	const radio_dmr_view_t *d = &v->dmr;
	if (d->last_ms != 0 && d->last_ms != heard_dmr_ms) {
		heard_dmr_ms = d->last_ms;
		if (d->last.src != d->own_id)
			heard_add(d->last.src_name, d->last.src, d->last.group ? HEARD_TO(HEARD_TO_GROUP, d->last.dst) :
				  HEARD_TO(d->last.to_us ? HEARD_TO_US : HEARD_TO_PRIVATE, 0u), d->last_ms);
	}
#endif
#if CONFIG_AIR
	air_call_t c;
	if (!air_call(v, &c))
		heard_own_key = 0;
	if (!air_call(v, &c) || !c.played)
		return;		// heard: not a call for others, an encrypted one, or a node's data
	const char *who = c.name;
#if CONFIG_M17
	if (c.m17_src != NULL)
		who = c.m17_src;
#endif
#if CONFIG_DSTAR
	if (c.ds_my != NULL)
		who = c.ds_my;
#endif
#if CONFIG_YSF
	if (c.call != NULL)
		who = c.call;
#endif
	uint32_t id = c.src != 0 && v->ch.mode == RADIO_MODE_NXDN ? c.src | HEARD_NXDN : c.src;
	uint32_t to = c.unit ? HEARD_TO(HEARD_TO_PRIVATE, 0u) : c.dst != 0 ? HEARD_TO(HEARD_TO_GROUP, c.dst) : HEARD_TO_NONE;
#if CONFIG_YSF
	if (c.call != NULL)
		to = c.dgid >= 0 ? HEARD_TO(HEARD_TO_DGID, (uint32_t)c.dgid) : HEARD_TO_NONE;
#endif
	if (id == 0 && who[0] == '\0')
		return;
	if (!(heard_n > 0 && heard_same(&heard[0], who, id))) {
		// Our own call asked once, not at each pass while it is heard: it reads the codeplug
		uint32_t key = id != 0 ? id : heard_key(who);
		if (key == heard_own_key)
			return;
		if (heard_own(v, &c, who)) {
			heard_own_key = key;
			return;
		}
	}
	heard_own_key = 0;
	heard_add(who, id, to, now);
#endif
	(void)now;
}

// Where a station's last call went, as Home says it. Only the newest row has room for a group; a private call says so on
// every row, so one that was missed stands out
static void heard_to(const heard_t *h, bool newest, char *out, size_t len)
{
	sbuf_t b;
	sb_init(&b, out, len);
	switch (h->to >> 24) {
	case HEARD_TO_US: sb_str(&b, TR(CALL_VALUE_TO_YOU, "To you")); break;
	case HEARD_TO_PRIVATE: sb_str(&b, TR(VALUE_PRIVATE, "Private")); break;
	case HEARD_TO_GROUP:
	case HEARD_TO_DGID:
		if (!newest)
			break;
		sb_str(&b, h->to >> 24 == HEARD_TO_DGID ? "DG-ID " : "TG ");
		sb_u32(&b, h->to & 0xFFFFFFu, h->to >> 24 == HEARD_TO_DGID ? 2 : 1);
		break;
	default: break;
	}
}

// As many as fit from y down; false: nobody yet, or a display with room for one line only (Home's own line says more)
static bool __attribute__((noinline)) draw_heard(const radio_view_t *v, const ui_state_t *s, int y)
{
	const font_t *sm = ui_layout.small;
	int rows = ui_layout.activity_h / sm->h, w = gfx_width();
	char age[24], fit[24];
	if (heard_n == 0 || rows < 2)
		return false;
#if CONFIG_APRS_RX
	// A mode whose idle line named the last APRS message keeps it, above the stations
	if (v->ch.mode != RADIO_MODE_DMR && v->ch.mode != RADIO_MODE_YSF) {
		char line[48];
		sbuf_t b;
		sb_init(&b, line, sizeof line);
		if (sb_aprs_last(&b, v, s)) {
			char cut[48];
			gfx_text_fit(sm, line, w, cut, sizeof cut);
			gfx_text(sm, 0, y, cut, ui_col.dim);
			y += sm->h;
			rows--;
		}
	}
#else
	(void)v;
#endif
	for (uint8_t i = 0; i < heard_n && i < rows; i++, y += sm->h) {
		sbuf_t b;
		sb_init(&b, age, sizeof age);
		sb_age(&b, s->now_ms - heard[i].ms);
		gfx_text_fit(sm, age, w / 3, fit, sizeof fit);
		int aw = gfx_text_width(sm, fit);
		gfx_text(sm, w - aw, y, fit, ui_col.dim);
		// The callsign, where its call went, then the name in what is left. A name without a callsign stays whole
		size_t n = strcspn(heard[i].who, " ");
		if (!is_callsign(heard[i].who, heard[i].who + n))
			n = strlen(heard[i].who);
		char call[24], to[24];
		memcpy(call, heard[i].who, n);
		call[n] = '\0';
		int room = w - aw - sm->w;
		heard_to(&heard[i], i == 0, to, sizeof to);
		int tw = gfx_text_width(sm, to);
		// A private call always says so, however long the caller's name
		if (tw > 0 && (heard[i].to >> 24 >= HEARD_TO_US || gfx_text_width(sm, call) + sm->w + tw <= room)) {
			gfx_text(sm, room - tw, y, to, heard[i].to >> 24 >= HEARD_TO_US ? ui_col.priv : ui_col.dim);
			room -= tw + sm->w;
		}
		gfx_text_fit(sm, call, room, fit, sizeof fit);
		int x = gfx_text(sm, 0, y, fit, who_color()) + sm->w;
		if (heard[i].who[n] == '\0' || room - x < 3 * sm->w)
			continue;
		char name[24];
		str_copy(name, sizeof name, heard[i].who + n + 1);
		name[strcspn(name, " ")] = '\0';	// the first name
		fit_end(sm, name, room - x, fit, sizeof fit);
		gfx_text(sm, x, y, fit, ui_col.fg);
	}
	return true;
}
#endif

#if CONFIG_AIR
#if CONFIG_YSF
// A YSF call's voice mode by its data type (YSF_DT_*; ysf.md 3.5), after the DG-ID
static const char *const ysf_voice_mode[4] = { " V/D1", "", " DN", " VW" };
#endif

// Why the call isn't played, else who calls and where ("ID 1234 > TG 1", "ID 1234 > Private to 5678"; the ID is
// missing until the call's link control is read)
// Why an air call isn't played, NULL when it is (a YSF data transmission is shown, never played: NULL too). Home's
// call line and dual watch's expanded pane say it
static const char *air_why(const air_call_t *c)
{
#if CONFIG_DSTAR
	if (c->ds_my != NULL)
		return NULL;	// every D-STAR voice call plays; the caller shows while its first frames prime
#endif
#if CONFIG_M17
	if (c->m17_src != NULL) {
		// The reason (m17.md 6): encrypted, voice and data (Codec 2 1600), a stream without voice, another CAN
		return c->played ? NULL : c->m17_deny == M17_DENY_ENC ? TR(CALL_WHY_ENCRYPTED, "Encrypted: not played") :
			c->m17_deny == M17_DENY_1600 ? TR(CALL_WHY_M17_1600, "Voice+data: not played") :
			c->m17_deny == M17_DENY_DATA ? TR(CALL_WHY_NO_VOICE, "No voice: not played") :
			TR(CALL_WHY_OTHER_CAN, "Other CAN: not played");
	}
#endif
#if CONFIG_YSF
	if (c->played || c->data)
		return NULL;
	return c->enc ? TR(CALL_WHY_ENCRYPTED, "Encrypted: not played") :
		c->not_dn ? TR(CALL_WHY_NOT_DN, "Not DN voice: not played") :
		c->dgid >= 0 ? TR(CALL_WHY_OTHER_DGID, "Other DG-ID: not played") :
		TR(CALL_WHY_OTHER_TG, "Other TG: not played");
#else
	if (c->played)
		return NULL;
	return c->enc ? TR(CALL_WHY_ENCRYPTED, "Encrypted: not played") : TR(CALL_WHY_OTHER_TG, "Other TG: not played");
#endif
}

// Where a P25 or NXDN call goes: "TG 7", with a stored contact "TG 7 Ops" ("Ops" where Settings > Display puts the
// talkgroup's name first), "Private to 5678" or "Private to Joe". brief: the short form a talk group takes when the
// whole leaves the caller no room, its number ("TG 7"), or with the name first the name
static void sb_air_dst(sbuf_t *b, const air_call_t *c, bool name_first, bool brief)
{
#if CONFIG_P25 || CONFIG_NXDN
	bool named = c->dst_name[0] != '\0' && !ui_name_is_id(c->dst_name, c->dst, c->unit);
#else
	bool named = false;	// (YSF and M17 only: no numbered target to name)
#endif
	if (c->unit) {
		sb_str(b, TR(CALL_VALUE_PRIVATE_TO, "Private to "));
		if (named)
			sb_str(b, c->dst_name);
		else
			sb_u32(b, c->dst, 1);
		return;
	}
	if (c->ran_only) {
		sb_str(b, TR(VALUE_RAN_ONLY, "RAN only"));
		return;
	}
	if (named && name_first) {
		sb_str(b, c->dst_name);
		return;
	}
	sb_str(b, "TG ");
	sb_u32(b, c->dst, 1);
	if (named && !brief) {
		sb_chr(b, ' ');
		sb_str(b, c->dst_name);
	}
}

static void air_call_line(const air_call_t *c, const font_t *f, int y, bool name_first)
{
	char buf[64], fit[48];
	sbuf_t b;

	const char *why = air_why(c);
	if (why != NULL) {
		gfx_text_fit(f, why, gfx_width(), fit, sizeof fit);
		gfx_text(f, 0, y, fit, ui_col.warn);
		return;
	}
#if CONFIG_DSTAR
	if (c->ds_my != NULL) {
		// "N0CALL > CQCQCQ", the callsign alone where both don't fit
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, c->ds_my[0] ? c->ds_my : "?");
		sb_str(&b, " " GLYPH_ARROW " ");
		sb_str(&b, c->ds_ur);
		if (gfx_text_width(f, buf) > gfx_width()) {
			sb_init(&b, buf, sizeof buf);
			sb_str(&b, c->ds_my[0] ? c->ds_my : "?");
		}
		gfx_text_fit(f, buf, gfx_width(), fit, sizeof fit);
		gfx_text(f, 0, y, fit, ui_col.rx);
		return;
	}
#endif
#if CONFIG_M17
	if (c->m17_src != NULL) {
		// "N0CALL > @ALL CAN 5", shorter as it must: the CAN goes first, the callsign is kept longest
		for (int keep = 2; keep >= 0; keep--) {
			sb_init(&b, buf, sizeof buf);
			sb_str(&b, c->m17_src[0] ? c->m17_src : "?");
			if (keep) {
				sb_str(&b, " " GLYPH_ARROW " ");
				sb_str(&b, c->m17_dst);
			}
			if (keep == 2) {
				sb_str(&b, " CAN ");
				sb_u32(&b, c->m17_can, 1);
			}
			if (gfx_text_width(f, buf) <= gfx_width())
				break;
		}
		gfx_text_fit(f, buf, gfx_width(), fit, sizeof fit);
		gfx_text(f, 0, y, fit, ui_col.rx);
		return;
	}
#endif
#if CONFIG_YSF
	if (c->call != NULL) {
		// YSF: "N0CALL > DG-ID 12 VW" with the voice mode (ysf.md 3.5: DN, VW, V/D1), or "N0RPT > Data" for a data
		// transmission (room data); the mode goes first, the callsign is kept longest

		for (int keep = 2; keep >= 0; keep--) {
			sb_init(&b, buf, sizeof buf);
			sb_str(&b, c->call[0] ? c->call : "?");
			if (keep && c->data) {
				sb_str(&b, " " GLYPH_ARROW " ");
				sb_str(&b, TR(CALL_VALUE_DATA, "Data"));
			} else if (keep) {
				sb_str(&b, " " GLYPH_ARROW " DG-ID ");
				sb_u32(&b, (uint32_t)c->dgid, 2);
				if (keep == 2)
					sb_str(&b, ysf_voice_mode[c->dt & 3u]);
			}
			if (gfx_text_width(f, buf) <= gfx_width())
				break;
		}
		gfx_text_fit(f, buf, gfx_width(), fit, sizeof fit);
		gfx_text(f, 0, y, fit, ui_col.rx);
		return;
	}
#endif
	// Fit the caller to the space left by the destination; a long database name must not disappear entirely.
	// A talk group's name goes before the caller does: the target shortens to its number (or its name, name first)
	char destination[48], caller[32];
	sb_init(&b, destination, sizeof destination);
	sb_air_dst(&b, c, name_first, false);
	sb_init(&b, buf, sizeof buf);
	if (c->enc)
		sb_str(&b, "ENC ");
	if (c->src != 0) {
		sbuf_t cb;
		sb_init(&cb, caller, sizeof caller);
		if (c->name[0])
			sb_str(&cb, c->name);
		else {
			sb_str(&cb, "ID ");
			sb_u32(&cb, c->src, 1);
		}
		int fixed = gfx_text_width(f, " " GLYPH_ARROW " ") + gfx_text_width(f, buf);
		int room = gfx_width() - gfx_text_width(f, destination) - fixed;
		if (room < 4 * f->w || (!c->name[0] && gfx_text_width(f, caller) > room)) {
			sb_init(&cb, destination, sizeof destination);
			sb_air_dst(&cb, c, name_first, true);
			room = gfx_width() - gfx_text_width(f, destination) - fixed;
		}
		if (room >= 4 * f->w && c->name[0]) {
			gfx_text_fit(f, caller, room, fit, sizeof fit);
			sb_str(&b, fit);
			sb_str(&b, " " GLYPH_ARROW " ");
		} else if (gfx_text_width(f, caller) <= room) {
			sb_str(&b, caller);
			sb_str(&b, " " GLYPH_ARROW " ");
		}
	}
	sb_str(&b, destination);
	gfx_text_fit(f, buf, gfx_width(), fit, sizeof fit);
	gfx_text(f, 0, y, fit, ui_col.rx);
}
#endif

#if CONFIG_YSF_POSITION && (CONFIG_RX_AGC || CONFIG_CALLER_DETAILS)
// A YSF caller's position, as a DMR caller's: how far and which way, else where. False: none heard
static bool ysf_caller_pos(const radio_view_t *v, const air_call_t *c, char *buf, size_t cap)
{
	sbuf_t b;

	if (c->call == NULL || !v->ysf.pos)
		return false;
	sb_init(&b, buf, cap);
	if (v->ysf.range) {
		sb_range(&b, v->ysf.dist_m, v->ysf.bearing);
	} else {
		sb_degrees(&b, v->ysf.lat);
		sb_chr(&b, ' ');
		sb_degrees(&b, v->ysf.lon);
	}
	return true;
}
#endif

#if CONFIG_RX_AGC && CONFIG_AIR
static bool draw_air_audio(const radio_view_t *v, const ui_state_t *s)
{
	air_call_t c;
	if (!rx_audio_levels() || s->large_text || !air_call(v, &c) || !c.played)
		return false;
	const ui_layout_t *L = &ui_layout;
	gfx_clear(ui_col.bg);
	int y = ui_draw_top(v, s, NULL, NULL) + 1;
	char buf[64];
	sbuf_t b;
	sb_init(&b, buf, sizeof buf);
	// YSF, M17 and D-STAR name the caller by callsign and carry no numeric ID ("?" until the callsign is heard)
#if CONFIG_DSTAR
	if (c.ds_my != NULL)
		sb_str(&b, c.ds_my[0] ? c.ds_my : "?");
	else
#endif
#if CONFIG_M17
	if (c.m17_src != NULL)
		sb_str(&b, c.m17_src[0] ? c.m17_src : "?");
	else
#endif
#if CONFIG_YSF
	if (c.call != NULL)
		sb_str(&b, c.call[0] ? c.call : "?");
	else
#endif
	{
		sb_str(&b, "ID ");
		sb_u32(&b, c.src, 1);
	}
	y = call_line(L->medium, y, buf, ui_col.fg);
	air_call_line(&c, L->small, y, s->label_first);
	y += L->small->h;
#if CONFIG_YSF_POSITION
	if (y + (CONFIG_SIGNAL_METER ? 2 : 3) * L->small->h <= L->hint_y && ysf_caller_pos(v, &c, buf, sizeof buf))
		y = call_line(L->small, y, buf, ui_col.fg);
#endif
	sb_init(&b, buf, sizeof buf);
	if (!CONFIG_SIGNAL_METER) {
		sb_i32(&b, v->rssi_dbm);
		sb_str(&b, " dBm");
		y = call_line(L->small, y, buf, ui_col.fg);
	}
	rx_audio_text(v->ch.mode == RADIO_MODE_P25 ? RX_AGC_P25 : v->ch.mode == RADIO_MODE_YSF ? RX_AGC_YSF :
		      v->ch.mode == RADIO_MODE_M17 ? RX_AGC_M17 : RX_AGC_NXDN, buf, sizeof buf);
	call_line(L->small, y, buf, ui_col.dim);
	ui_draw_hint(TR(HINT_PTT_REPLIES, "PTT replies"), false);
	return true;
}
#endif

#if CONFIG_MDC1200_RX
// An FM channel that decodes MDC-1200 IDs (radio-features.md 3.8): the view's mdc fields hold the IDs heard
static bool mdc_channel(const radio_view_t *v)
{
	return v->ch.mode == RADIO_MODE_FM && v->ch.ani_type == CODEPLUG_ANI_MDC1200 &&
	       (v->ch.ani_opts & CODEPLUG_ANI_DECODE) != 0;
}

// An MDC-1200 unit ID as it is written: 4 hex digits
static void sb_mdc_id(sbuf_t *b, uint32_t id)
{
	for (int sh = 12; sh >= 0; sh -= 4)
		sb_chr(b, "0123456789ABCDEF"[(id >> sh) & 0xFu]);
}

// The receive line with the caller's MDC-1200 ID once its burst is heard: "ID 0644" in place of "Receiving"
static bool mdc_rx_line(const radio_view_t *v, const font_t *f, int y)
{
	if (!mdc_channel(v) || v->mdc.source == 0)
		return false;
	char buf[12];
	sbuf_t b;
	sb_init(&b, buf, sizeof buf);
	sb_str(&b, "ID ");
	sb_mdc_id(&b, v->mdc.source);
	gfx_text(f, 0, y, buf, ui_col.rx);
	return true;
}
#endif

// Receiving, or the monitor open: in a frame of its own, without the other states' buffers under the call line's text
// (the UI task's deepest chain)
static __attribute__((noinline)) void activity_rx(const radio_view_t *v, const ui_state_t *s, const font_t *big,
	const font_t *sm, int y, int y2, bool two)
{
	int w = gfx_width();
	char buf[24];	// "-120 dBm"
	sbuf_t b;
	sb_init(&b, buf, sizeof buf);
#if CONFIG_AIR
	air_call_t ac;
	bool air_rx = air_call(v, &ac);
	if (!two && air_rx) {
		air_call_line(&ac, sm, y, s->label_first);	// one line: who calls says more than the meter
		return;
	}
#endif
	if (CONFIG_SIGNAL_METER && !s->large_text) {
#if CONFIG_AIR
		if (air_rx)
			air_call_line(&ac, sm, y, s->label_first);
		else
#endif
#if CONFIG_MDC1200_RX
		if (!mdc_rx_line(v, sm, y))
#endif
			gfx_text(sm, 0, y, TR(STATE_RECEIVING, "Receiving"), ui_col.rx);
		return;
	}
	sb_i32(&b, v->rssi_dbm);
	sb_str(&b, " dBm");
	int tw = gfx_text_width(big, buf);
	gfx_text(big, w - tw, y, buf, ui_col.fg);
	draw_meter(0, y + big->h / 4, w - tw - big->w, big->h / 2, v->rssi_dbm);
	if (!two)
		return;
#if CONFIG_AIR
	if (air_rx) {
		air_call_line(&ac, sm, y2, s->label_first);
		return;
	}
#endif
#if CONFIG_MDC1200_RX
	if (mdc_rx_line(v, sm, y2))
		return;
#endif
	gfx_text(sm, 0, y2, v->monitor ? TR(ACTIVITY_STATE_SQUELCH_OPEN, "Squelch open") :
		TR(STATE_RECEIVING, "Receiving"), ui_col.rx);
}

// Transmitting, refused or idle: draw_activity's other states, with their buffers in a frame of their own
static __attribute__((noinline)) void activity_other(const radio_view_t *v, const ui_state_t *s, const font_t *big,
	const font_t *sm, int y, int y2, bool two)
{
	const ui_layout_t *L = &ui_layout;
	int w = gfx_width();
	char buf[96], fit[48];
	sbuf_t b;
	sb_init(&b, buf, sizeof buf);

	switch (v->state) {
	case RS_TX: {
		if (v->aprs_tx) {
			gfx_text(big, 0, y, TR(STATE_SENDING, "SENDING"), ui_col.tx);
			break;
		}
		sb_mmss(&b, v->tx_elapsed_ms / 1000u);
		int tw = gfx_text_width(big, buf);
		gfx_text(big, w - tw, y, buf, ui_col.fg);
		gfx_text(big, 0, y, sending_data(v) ? TR(STATE_SENDING, "SENDING") : TR(STATE_TALKING, "TALKING"),
			ui_col.tx);
		if (two) {
			sb_init(&b, buf, sizeof buf);
			if (v->dtmf_digits[0] != 0) {
				// DTMF sent in this transmission (radio-features.md 3.7): what the other end got, newest last
				sb_str(&b, "DTMF ");
				sb_str(&b, v->dtmf_digits);
				gfx_text(sm, 0, y2, buf, ui_col.fg);
				break;
			}
			if (v->tot_s) {
				uint32_t el = v->tx_elapsed_ms / 1000u;
				sb_mmss(&b, el < v->tot_s ? v->tot_s - el : 0);
				sb_str(&b, TR(ACTIVITY_BODY_LEFT_OF, " left of "));	// the time-out
				sb_mmss(&b, v->tot_s);
			} else {
				sb_str(&b, TR(ACTIVITY_BODY_NO_TIME_LIMIT, "No time limit"));
			}
			gfx_text(sm, 0, y2, buf, ui_col.dim);
		}
		break;
	}
	case RS_TX_DENIED:
		// One line only: the pill already says NO TX, so the line gives the reason
		gfx_text_fit(sm, ui_deny_text(v, v->tx_deny, buf, sizeof buf), w, fit, sizeof fit);
		if (two) {
			gfx_text(big, 0, y, TR(ACTIVITY_STATE_CANT_TRANSMIT, "Can't transmit"), ui_col.warn);
			gfx_text(sm, 0, y2, fit, ui_col.fg);
		} else {
			gfx_text(sm, 0, y, fit, ui_col.warn);
		}
		break;
	default:
		if (board_hwopt_pending() != NULL) {
			// Something only a person can tell the radio, and transmit waits for it: said where the eye
			// goes, before the last call heard
			hwopt_needed(&b);
			gfx_text_fit(sm, buf, w, fit, sizeof fit);
			bool two_sm = L->activity_h >= 2 * sm->h;
			y += (L->activity_h - (two_sm ? 2 : 1) * sm->h) / 2;
			gfx_text(sm, 0, y, fit, ui_col.warn);
			if (two_sm) {
				gfx_text_fit(sm, TR(ACTIVITY_BODY_TX_WAITS, "Transmit waits for it"), w, fit,
					sizeof fit);
				gfx_text(sm, 0, y + sm->h, fit, ui_col.fg);
			}
			break;
		}
#if CONFIG_DMR_TRUNK
		if (v->t3.on && v->t3.state == T3_HUNT && (v->t3.other != 0 || v->t3.other_fid != 0)) {
			draw_t3_other(v, y);
			break;
		}
#endif
#if CONFIG_HEARD_LIST
		if (v->ch.mode != RADIO_MODE_FM && !v->am && !v->bcast && draw_heard(v, s, y))
			break;
#endif
#if CONFIG_DMR
		if (v->ch.mode == RADIO_MODE_DMR && v->dmr.active) {
			draw_last_heard(v, s, y);	// hear all shows as "All" in the chips and in the hint
			break;
		}
#endif
#if CONFIG_YSF
		if (v->ch.mode == RADIO_MODE_YSF) {
			draw_last_heard_ysf(s, y);
			break;
		}
#endif
#if CONFIG_MDC1200_RX
		if (mdc_channel(v) && v->mdc.last_ms != 0) {
			sb_str(&b, TR(ACTIVITY_BODY_LAST_ID, "Last ID "));
			sb_mdc_id(&b, v->mdc.last_source);	// "Last ID 0644 2s ago"
			sb_chr(&b, ' ');
			sb_age(&b, s->now_ms - v->mdc.last_ms);
			y += (L->activity_h - sm->h) / 2;
			gfx_text_fit(sm, buf, gfx_width(), fit, sizeof fit);
			gfx_text(sm, 0, y, fit, ui_col.dim);
			break;
		}
#endif
#if CONFIG_APRS_RX
		{
			if (sb_aprs_last(&b, v, s)) {
			} else if (v->last_rx_ms) {
				sb_str(&b, TR(ACTIVITY_BODY_LAST, "Last activity "));
				sb_age(&b, s->now_ms - v->last_rx_ms);
			} else {
				sb_str(&b, TR(ACTIVITY_EMPTY, "No activity yet"));
			}
		}
#else
		if (v->last_rx_ms) {
			sb_str(&b, TR(ACTIVITY_BODY_LAST, "Last activity "));
			sb_age(&b, s->now_ms - v->last_rx_ms);
		} else {
			sb_str(&b, TR(ACTIVITY_EMPTY, "No activity yet"));
		}
#endif
		bool mon = v->monitor && L->activity_h >= 2 * sm->h;
		y += (L->activity_h - (mon ? 2 : 1) * sm->h) / 2;	// centered in the activity area
		gfx_text_fit(sm, buf, gfx_width(), fit, sizeof fit);
		gfx_text(sm, 0, y, fit, ui_col.dim);
		if (mon)
			gfx_text(sm, 0, y + sm->h, TR(ACTIVITY_STATE_SQUELCH_OPEN, "Squelch open"), ui_col.warn);
		break;
	}
}

static void draw_activity(const radio_view_t *v, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *big = L->medium, *sm = L->small;
	int y = L->activity_y;
	bool two = L->activity_h >= big->h + sm->h;
	if (!two)
		big = sm;
	int y2 = y + big->h;
	// The monitor open on a quiet channel shows the meter too: what the receiver hears with nothing to open the squelch
	if (v->state == RS_RX || (v->state == RS_IDLE && v->monitor && v->ch.mode != RADIO_MODE_DMR))
		activity_rx(v, s, big, sm, y, y2, two);
	else
		activity_other(v, s, big, sm, y, y2, two);
}

#if CONFIG_DMR
// An NXDN talk target set for now on the radio default (Back undoes it, as DMR's target_manual). Guarded as its one
// caller in home_hint(), so a build without DMR has no unused function
static bool nxdn_talk_temporary(const radio_view_t *v)
{
#if CONFIG_NXDN
	return ui_nxdn_talk_temporary(v);
#else
	(void)v;
	return false;
#endif
}
#endif

static const char *home_hint(const radio_view_t *v, const ui_state_t *s)
{
	if (v->state == RS_TX_DENIED)
		return deny_action(v);
	if (s->entry)
		return TR(FREQ_HINT_ENTRY, "OK tune  Back delete");
	if (s->locked)
		return TR(LOCK_HINT_HOLD_STAR, TEXT_ALT_OPEN "Keys locked: hold * to unlock"
			TEXT_ALT_NEXT "Locked: hold * to unlock" TEXT_ALT_CLOSE);
	if (s->scanning)
		return TR(HOME_HINT_SCANNING, "# skip  Back stop scan");
	if (board_hwopt_pending() != NULL)
		return hwopt_action();
#if CONFIG_DMR
	if (v->ch.mode == RADIO_MODE_DMR) {
		if (v->dmr.reply_active)
			return TR(HOME_HINT_REPLY, "# caller  Back end reply");
		if (!v->dmr.codec)
			return TR(WHY_NO_CODEC, "No codec: voice off");
		if (v->dmr.hear_all)
			return TR(HOME_HINT_DMON, "Digital monitor  Back off");
	}
#endif
	if (v->temp != 0)	// talkaround and reverse alone: nothing to save (radio-features.md 6.3)
		return TR(HOME_HINT_UNSAVED, "Back undo  Hold OK save");
#if CONFIG_REPEATER_OPERATION
	if (v->repeater_operation != RADIO_REPEATER_NORMAL)
		return TR(HOME_HINT_REPEATER_UNDO, "Back undo");
#endif
#if CONFIG_DMR
	if ((v->ch.mode == RADIO_MODE_DMR && v->dmr.target_manual) || nxdn_talk_temporary(v))
		return v->vfo ?
			TR(HOME_HINT_TALK_TARGET_VFO, TEXT_ALT_OPEN "Back: VFO's talk target"
				TEXT_ALT_NEXT "Back default target" TEXT_ALT_CLOSE) :
			TR(HOME_HINT_TALK_TARGET_CHANNEL, TEXT_ALT_OPEN "Back: channel's talkgroup"
				TEXT_ALT_NEXT "Back default target" TEXT_ALT_CLOSE);
#endif
	if (v->vfo)
		return TR(HOME_HINT_VFO, "0-9 freq  * Quick  Up/Dn");
	return s->home_hint != NULL ? s->home_hint : TR(HOME_HINT_MENU_QUICK, "OK Menu  * Quick");
}

// The largest font no taller than room in which text fits the width (at least the medium font), trying each of the
// text's alternates (font.h) from the longest; out gets the form chosen
static const font_t *large_font(const char *text, int room, char *out, size_t cap)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *fonts[] = { font_largest, L->large, L->medium };
	bool more = true;
	for (int level = 0; more; level++) {
		gfx_text_alt(text, level, out, cap, &more);
		for (unsigned i = 0; i < sizeof fonts / sizeof fonts[0]; i++)
			if (fonts[i]->h <= room && gfx_text_width(fonts[i], out) <= gfx_width())
				return fonts[i];
	}
	return L->medium;	// out: the shortest form, shortened when drawn
}

// Large-text Home (accessibility): the status strip, the channel and the talk target, each as large as fits
#if CONFIG_P25 || CONFIG_NXDN
// Large-text Home's second line during a P25 or NXDN call: where the call goes, in the call line's forms, the whole
// ("TG 8501 Law 1") and the short form when that doesn't fit even the medium font ("TG 8501"; with the name first,
// the name)
static bool large_air_dst(sbuf_t *b, const radio_view_t *v, bool name_first)
{
	air_call_t c;
	if ((v->ch.mode != RADIO_MODE_P25 && v->ch.mode != RADIO_MODE_NXDN) || !air_call(v, &c) || (c.dst == 0 && !c.ran_only))
		return false;
	bool named = c.dst_name[0] != '\0' && !ui_name_is_id(c.dst_name, c.dst, c.unit);
	if (named && !c.unit && !name_first) {
		sb_str(b, TEXT_ALT_OPEN);
		sb_air_dst(b, &c, false, false);
		sb_str(b, TEXT_ALT_NEXT);
		sb_air_dst(b, &c, false, true);
		sb_str(b, TEXT_ALT_CLOSE);
	} else {
		sb_air_dst(b, &c, name_first, false);
	}
	return true;
}
#endif

static void draw_home_large(const radio_view_t *v, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	int w = gfx_width();
	char buf[48], fit[48];
	sbuf_t b;
	int y = L->strip_h + 2;
	int room = (L->hint_y - y) / 2;
	char form[48];
	sb_init(&b, buf, sizeof buf);
	bool tx = v->state == RS_TX && v->vfo;
	if (v->vfo)
		sb_freq(&b, tx ? v->ch.tx_hz : v->ch.rx_hz);
	else
		sb_str(&b, ui_channel_name(v));
	const font_t *f = large_font(buf, room, form, sizeof form);
	gfx_text_fit(f, form, w, fit, sizeof fit);
	gfx_text(f, 0, y, fit, tx ? ui_col.tx : ui_col.fg);
	y += room;
	sb_init(&b, buf, sizeof buf);
#if CONFIG_DMR
	if (v->ch.mode == RADIO_MODE_DMR && v->dmr.active) {
		// The target with its name, or its short form when the whole doesn't fit even the medium font
		bool named = v->dmr.target_name[0] != '\0' && v->dmr.target_id != 0xFFFFFFu;
		if (named)
			sb_str(&b, TEXT_ALT_OPEN);
		sb_str(&b, GLYPH_ARROW);
		sb_target(&b, v->dmr.target_id, v->dmr.target_private, v->dmr.target_name);
		if (named) {
			sb_str(&b, TEXT_ALT_NEXT GLYPH_ARROW);
			sb_target_short(&b, v->dmr.target_id, v->dmr.target_private, v->dmr.target_name);
			sb_str(&b, TEXT_ALT_CLOSE);
		}
	} else
#endif
#if CONFIG_P25 || CONFIG_NXDN
	if (large_air_dst(&b, v, s->label_first)) {
		// (a P25 or NXDN call heard takes the line, as DMR's target does)
	} else
#endif
#if CONFIG_M17
	if (v->ch.mode == RADIO_MODE_M17 && (v->m17.flags & RADIO_M17_PLAYED) != 0 && v->m17.src[0] != '\0') {
		// An M17 call played takes it too: the caller, and where it calls unless that is everyone; the caller alone
		// when both don't fit (m17.md 6.4)
		bool dst = v->m17.dst[0] != '\0' && strcmp(v->m17.dst, "@ALL") != 0;
		if (dst) {
			sb_str(&b, TEXT_ALT_OPEN);
			sb_str(&b, v->m17.src);
			sb_str(&b, GLYPH_ARROW);
			sb_str(&b, v->m17.dst);
			sb_str(&b, TEXT_ALT_NEXT);
		}
		sb_str(&b, v->m17.src);
		if (dst)
			sb_str(&b, TEXT_ALT_CLOSE);
	} else
#endif
	{
		sb_str(&b, mode_word(v));
		sb_chr(&b, ' ');
		sb_str(&b, ui_power_name(v->power, v->ch.tx_hz));
	}
	f = large_font(buf, room, form, sizeof form);
	gfx_text_fit(f, form, w, fit, sizeof fit);
	gfx_text(f, 0, y, fit, v->state == RS_TX ? ui_col.tx : v->state == RS_RX ? ui_col.rx : ui_col.fg);
}

#if CONFIG_CALLER_DETAILS && CONFIG_DMR && (CONFIG_P25 || CONFIG_YSF || CONFIG_M17)
#define AIR_CALL_SCREEN	1
// A P25, YSF or M17 call received and played takes Home below the status strip (not in large text or dual watch, whose
// panes keep their line): the caller large, then the call's details, the receive levels and the meter. P25 names the
// caller by ID (draw_caller_identity), YSF and M17 by callsign
static bool air_call_screen(const radio_view_t *v, const ui_state_t *s, air_call_t *c)
{
	if (s->large_text || !air_call(v, c) || !c->played)
		return false;
#if CONFIG_DSTAR
	if (c->ds_my != NULL)
		return true;
#endif
#if CONFIG_M17
	if (c->m17_src != NULL)
		return true;
#endif
#if CONFIG_YSF
	if (c->call != NULL)
		return !c->data;	// room data keeps the levels screen or Home
#endif
#if CONFIG_CALLER_BIG && CONFIG_NXDN
	if (v->ch.mode == RADIO_MODE_NXDN)
		return c->src != 0;
#endif
	return v->ch.mode == RADIO_MODE_P25 && c->src != 0;
}

#if CONFIG_YSF || CONFIG_M17 || CONFIG_DSTAR
// A callsign as large as it fits ("?" until it is heard, as the call line); no numeric ID goes below it. below: the
// small rows under it that stay
static int draw_callsign(const char *call, int y, int rows, int below)
{
	const ui_layout_t *L = &ui_layout;
	const char *text = call[0] ? call : "?";
#if CONFIG_CALLER_BIG
	return draw_big_caller(text, 0, y, gfx_width(), L->hint_y - y - below * L->small->h, caller_color());
#endif
	(void)below;
	const font_t *f = rows >= 3 ? L->large : L->medium;
	char fit[24];

	if (f != L->medium && gfx_text_width(f, text) > gfx_width())
		f = L->medium;
	gfx_text_fit(f, text, gfx_width(), fit, sizeof fit);
	gfx_text(f, 0, y, fit, ui_col.fg);
	return y + f->h;
}
#endif

// What PTT does during an NXDN call, as Home says it: the RAN sent and whom it calls ("RAN 1 PTT: TG 3100 USA")
static void __attribute__((noinline)) sb_nxdn_ptt(const radio_view_t *v, const ui_state_t *s, char *buf, size_t n)
{
	sbuf_t b;
	sb_init(&b, buf, n);
#if CONFIG_NXDN
	sb_str(&b, "RAN ");
	sb_u32(&b, v->nxdn.tx_ran, 1);
	sb_chr(&b, ' ');
	sb_str(&b, TR(CALL_HINT_PTT_TO, "PTT: "));
	if (v->ch.rx_only || v->ch.tx_hz == 0)
		sb_str(&b, TR(WORD_RX_ONLY, "RX only"));
	else if (ui_nxdn_ran_only(v))
		sb_str(&b, TR(VALUE_RAN_ONLY, "RAN only"));
	else if (v->nxdn.talk == UI_NXDN_ID_ALL)
		sb_str(&b, TR(QUICK_VALUE_ALL, "All"));
	else
		sb_talk_alts(&b, v->nxdn.talk, (v->nxdn.flags & RADIO_NXDN_TALK_UNIT) != 0, v->air_talk_name, "",
			     (size_t)(gfx_width() - gfx_text_width(ui_layout.small, buf)) / ui_layout.small->w, s->label_first);
#else
	(void)v;
	(void)s;
#endif
}

static void draw_air_call(const radio_view_t *v, const ui_state_t *s, const air_call_t *c)
{
	const ui_layout_t *L = &ui_layout;
#if CONFIG_M17 || CONFIG_YSF || CONFIG_DSTAR
	int rows = gfx_height() > 64 ? 3 : 2;
#endif
	char buf[48], dst[CODEPLUG_NAME_LEN + 16];
	sbuf_t b;

	// Where the call goes, the title; the details line below says it again with what else the call carries
	sb_init(&b, dst, sizeof dst);
#if CONFIG_DSTAR
	if (c->ds_my != NULL)
		sb_str(&b, c->ds_ur);
	else
#endif
#if CONFIG_M17
	if (c->m17_src != NULL)
		sb_str(&b, c->m17_dst);
	else
#endif
#if CONFIG_YSF
	if (c->call != NULL) {
		sb_str(&b, "DG-ID ");
		sb_u32(&b, (uint32_t)(c->dgid >= 0 ? c->dgid : 0), 2);
	} else
#endif
	{
		sb_air_dst(&b, c, s->label_first, false);	// "TG 7 Ops", with a stored contact
	}
	gfx_clear(ui_col.bg);
	int y = ui_draw_top(v, s, NULL, dst) + 1;
	sb_init(&b, buf, sizeof buf);
#if CONFIG_DSTAR
	if (c->ds_my != NULL) {
		// The callsign large, its suffix and the route below: "/ID51 via N0ABC B", "/ID51 Direct". The repeater's module
		// sits in its last column ("N0ABC  B"): one space before it here
		y = draw_callsign(c->ds_my, y, rows, 2);
		if (v->dstar.suffix[0] != '\0') {
			sb_chr(&b, '/');
			sb_str(&b, v->dstar.suffix);
			sb_chr(&b, ' ');
		}
		if ((v->dstar.flags & RADIO_DSTAR_RPT) != 0 && v->dstar.rpt1[0] != '\0') {
			sb_str(&b, TR(CALL_DSTAR_VIA, "via"));
			sb_chr(&b, ' ');
			for (const char *p = v->dstar.rpt1; *p != '\0'; p++) {
				if (*p != ' ' || p[1] != ' ')
					sb_chr(&b, *p);
			}
		} else if ((v->dstar.flags & RADIO_DSTAR_HDR) != 0) {
			sb_str(&b, TR(CALL_DSTAR_DIRECT, "Direct"));
		}
	} else
#endif
#if CONFIG_M17
	if (c->m17_src != NULL) {
		y = draw_callsign(c->m17_src, y, rows, 2);
		sb_str(&b, "CAN ");	// "CAN 5 > @ALL"
		sb_u32(&b, c->m17_can, 1);
		sb_str(&b, " " GLYPH_ARROW " ");
		sb_str(&b, c->m17_dst);
	} else
#endif
#if CONFIG_YSF
	if (c->call != NULL) {
		int below = 2;
#if CONFIG_YSF_POSITION
		if (v->ysf.pos)
			below = 3;
#endif
		y = draw_callsign(c->call, y, rows, below);
		sb_str(&b, dst);	// "DG-ID 12 VW"
		sb_str(&b, ysf_voice_mode[c->dt & 3u]);
	} else
#endif
	if (CONFIG_CALLER_BIG && CONFIG_NXDN && v->ch.mode == RADIO_MODE_NXDN) {
		if (c->enc)
			sb_str(&b, "ENC");
		y = draw_caller_identity(RADIO_MODE_NXDN, c->src, c->name ? c->name : "", 0, y, L->hint_y - 2 * L->small->h, buf,
					 ui_col.fg);
		sb_nxdn_ptt(v, s, buf, sizeof buf);
	} else
	{
#if CONFIG_P25
		// an NXDN call drawn here (without the big callsign) has no NAC, and its caller is an NXDN unit, not a P25 ID
		bool nxdn = CONFIG_NXDN && v->ch.mode == RADIO_MODE_NXDN;
		if (!nxdn && (!CONFIG_CALLER_BIG || gfx_height() > 64)) {	// no room there under the big callsign
			sb_str(&b, "  NAC ");	// on the ID line, a row more for the caller
			ui_sb_nac(&b, v->p25.nac);
		}
		if (c->enc)
			sb_str(&b, " ENC");
		y = draw_caller_identity(nxdn ? RADIO_MODE_NXDN : RADIO_MODE_P25, c->src, "", 0, y,
					 L->hint_y - 2 * L->small->h, buf, ui_col.fg);
		buf[0] = 0;
#endif
	}
	if (buf[0])
		y = call_line(L->small, y, buf, ui_col.dim);
#if CONFIG_M17
	if (c->m17_src != NULL && v->m17.text[0] != '\0')
		y = call_line(L->small, y, v->m17.text, ui_col.rx);	// the call's META text (m17.md 6.1), as Home's line
#endif
#if CONFIG_DSTAR
	if (c->ds_my != NULL && v->dstar.msg[0] != '\0')
		y = call_line(L->small, y, v->dstar.msg, ui_col.rx);	// the slow-data message, as Home's line
#if CONFIG_APRS && CONFIG_POSITION
	if (c->ds_my != NULL && (v->dstar.flags & RADIO_DSTAR_POS) != 0) {
		char grid[7];
		maidenhead_format(v->dstar.lat_e7, v->dstar.lon_e7, 6, grid);	// the caller's D-PRS position
		y = call_line(L->small, y, grid, ui_col.dim);
	}
#endif
#endif
#if CONFIG_YSF_POSITION
	if (y + 2 * L->small->h <= L->hint_y && ysf_caller_pos(v, c, buf, sizeof buf))	// the levels below it
		y = call_line(L->small, y, buf, ui_col.fg);
#endif
	if (ui_svc_rx_audio_text(v->ch.mode, buf, sizeof buf))
		y = call_line(L->small, y, buf, ui_col.rx);
	if (!CONFIG_SIGNAL_METER && y + L->small->h <= L->hint_y) {
		sb_init(&b, buf, sizeof buf);
		sb_i32(&b, v->rssi_dbm);
		sb_str(&b, " dBm");
		call_line(L->small, y, buf, ui_col.dim);
	}
	ui_draw_banner(s);
	ui_draw_bottom(s, home_hint(v, s));
}
#endif

#if CONFIG_SCAN
static __attribute__((noinline)) void draw_scan_last_caller(const radio_view_t *v, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	gfx_clear(ui_col.bg);
	int y = draw_top_as(v, RS_IDLE, s, NULL, TR(HUB_VALUE_SCANNING, "Scanning"), NULL, true) + 2;
	if (v->scan_heard.number != 0) {
		y = call_line(L->small, y, TR(SCAN_LABEL_LAST_HEARD, "Last heard"), ui_col.dim);
		y = call_line(L->medium, y, v->scan_heard.channel, ui_col.fg);
		const char *caller = v->scan_heard.caller;
#if CONFIG_P25
		if (v->scan_heard.mode == RADIO_MODE_P25 && v->scan_heard.caller_id != 0)
			caller = ui_svc_p25_name(v->scan_heard.caller_id);
#endif
		char id[16];
		if (!*caller && v->scan_heard.caller_id != 0) {
			sbuf_t b;
			sb_init(&b, id, sizeof id);
			sb_u32(&b, v->scan_heard.caller_id, 1);
			caller = id;
		}
		if (*caller)
			call_line(L->small, y, caller, ui_col.fg);
	}
	ui_draw_banner(s);
	const char *hint = TR(DUAL_HINT_OPTIONS, "# options  Back stop");
	if (v->scan_heard.number != 0)
		hint = board.context_label == NULL && board_has_digits() ? TR(SCAN_HINT_LAST_HEARD, "# 4 Last heard") :
			TR(SCAN_HINT_LAST_HEARD_MENU, "# Last heard");
	ui_draw_bottom(s, s->locked ? home_hint(v, s) : hint);
}
#endif

// The Home draw without dual watch. A function of its own, not inlined, so its frame and the dual-watch draw's are
// never on the stack together (ui_draw_home; the stack check)
#if CONFIG_SIGNAL_METER && CONFIG_SIGNAL_SLOPE
static void draw_home_rows(const radio_view_t *v, const ui_state_t *s);
static void draw_home_single(const radio_view_t *v, const ui_state_t *s)
{
	int extra = hill_tall(v, s) ? HILL_EXTRA : 0;
	ui_layout.hint_y -= extra;
	ui_layout.activity_h -= extra;
	draw_home_rows(v, s);
	ui_layout.hint_y += extra;
	ui_layout.activity_h += extra;
}
#else
#define draw_home_rows	draw_home_single
#endif

static void __attribute__((noinline)) draw_home_rows(const radio_view_t *v, const ui_state_t *s)
{
#if CONFIG_SCAN
	if (s->scan_last_caller && v->scan == SCAN_ZONE && v->scan_phase != SCAN_PH_PAUSED &&
	    (v->state == RS_IDLE || (v->state == RS_RX && v->scan_phase != SCAN_PH_HOLD))) {
		draw_scan_last_caller(v, s);
		return;
	}
#endif
#ifdef AIR_CALL_SCREEN
	air_call_t ac;
	if (air_call_screen(v, s, &ac)) {
		draw_air_call(v, s, &ac);
		draw_receive_signal(v, s);
		return;
	}
#endif
#if CONFIG_DMR
	ui_st_dmr_off = s->dmr_off;
	if (dmr_call_screen(v)) {
		draw_dmr_call(v, s);
		if (!call_says_banner(v, s))
			ui_draw_banner(s);
		if (s->toast != NULL)
			ui_draw_hint(s->toast, true);
		draw_receive_signal(v, s);
		return;
	}
#endif
#if CONFIG_RX_AGC && CONFIG_AIR
	if (draw_air_audio(v, s)) {
		ui_draw_banner(s);
		if (s->toast != NULL)
			ui_draw_hint(s->toast, true);
		draw_receive_signal(v, s);
		return;
	}
#endif
	gfx_clear(ui_col.bg);
	ui_draw_top(v, s, NULL, NULL);
	if (s->large_text) {
		draw_home_large(v, s);
	} else {
		draw_place(v, s);
		draw_talk(v, s->label_first);
		color_t fg = ui_col.fg;
		ui_col.fg = how_color();	// the whole row
		draw_chips(v, s);
		ui_col.fg = fg;
		if (ui_layout.sep_y >= 0)
			gfx_hline(0, ui_layout.sep_y, gfx_width(), ui_col.line);
		draw_activity(v, s);
	}
	ui_draw_banner(s);
	ui_draw_bottom(s, home_hint(v, s));
	draw_receive_signal(v, s);
}

void ui_draw_home(const radio_view_t *v, const ui_state_t *s)
{
#if CONFIG_DUAL_WATCH
	if (s->dual.on) {
		ui_draw_home_dual(v, s);
		return;
	}
#endif
	draw_home_single(v, s);
}

#if CONFIG_DUAL_WATCH
// --- Dual watch Home (docs/ux/dual-watch.md 3) ---
// Two panes, A over B, the same size: neither channel is second class. Each pane has a letter tag, the channel's
// number and name (the VFO: its frequency), then what PTT talks to there (DMR) or its frequency (FM), and its
// frequency and chips where there is room. The selected pane's tag is filled and says PTT; the pane a call is coming
// in on is green and says RX, with the caller; the pane the last call came in on says how long ago. Every color has
// its word (P5)

typedef struct {
	const font_t *name, *target, *detail;	// detail NULL: no third row
	bool zone;				// a fourth row for the zone (else it shares the third when it fits)
	int act;				// activity lines under the panes
} dual_fit_t;

static const font_t *dual_nf;	// the channel names' font: one for both panes, the largest both fit

static int dual_pane_h(const dual_fit_t *ft)
{
	int h = ft->name->h + ft->target->h;
	if (ft->detail != NULL)
		h += ft->detail->h * (ft->zone ? 2 : 1);
	return h;
}

// Text right-aligned at x_end on a row of font rf that starts at y with height row_h, whole (or one of its
// alternates) or not at all: returns its left edge, or x_end when it doesn't fit right of min_x
static int dual_right(const font_t *rf, int x_end, int y, int row_h, int min_x, const char *text, color_t c)
{
	char fit[48];
	int room = x_end - min_x;
	bool more = true;
	int tw = 0;
	for (int level = 0; more; level++) {	// the longest alternate that fits
		gfx_text_alt(text, level, fit, sizeof fit, &more);
		tw = gfx_text_width(rf, fit);	// pixels: a CJK character is not one cell wide
		if (tw <= room)
			break;
	}
	if (tw > room || fit[0] == 0)
		return x_end;
	gfx_text(rf, x_end - tw, y + (row_h - rf->h + 1) / 2, fit, c);
	return x_end - tw;
}

// Where a pane's text starts: right of its tag, which is sized from the layout's name font
static int dual_tag_w(const font_t *nf) { return nf->w + (nf->w >= 12 ? 10 : nf->w >= 8 ? 6 : 4); }
static int dual_x0(const font_t *nf) { return dual_tag_w(nf) + (ui_layout.small->w + 1) / 2; }
static int dual_pill_w(const char *word)
{
	const font_t *sm = ui_layout.small;
	return gfx_text_width(sm, word) + 2 * (sm->w >= 8 ? 4 : 3);
}
// The channel number's font next to a name in f: medium beside the large font, else the name's
static const font_t *dual_num_font(const font_t *f) { return f == ui_layout.large ? ui_layout.medium : f; }

// The pane's first-row text: the channel name, the VFO's frequency, or the selected VFO's typed digits. A satellite
// session pauses the watch on the selected pane's channel: that pane names the satellite (ui_channel_name)
static void dual_name(const radio_view_t *v, const ui_state_t *s, int i, char *buf, size_t len)
{
	const ui_dual_pane_t *p = &s->dual.pane[i];
	if (p->vfo && s->entry && s->dual.sel == i) {
		home_entry_text(s, buf, len);
		return;
	}
	sbuf_t b;
	sb_init(&b, buf, len);
	if (p->vfo)
		sb_freq(&b, p->rx_hz);
	else
		sb_str(&b, v->sat_session && s->dual.sel == i ? ui_channel_name(v) : p->name);
}

// The largest font up to the layout's name font in which pane i's name fits whole next to its number and the
// widest pill (PTT)
static const font_t *dual_name_font(const radio_view_t *v, const ui_state_t *s, int i, const font_t *nf)
{
	const ui_layout_t *L = &ui_layout;
	const ui_dual_pane_t *p = &s->dual.pane[i];
	const font_t *order[] = { L->large, L->medium, L->small };
	char buf[40], num[8];
	sbuf_t nb;
	sb_init(&nb, num, sizeof num);
	sb_u32(&nb, p->number, 1);
	dual_name(v, s, i, buf, sizeof buf);
	int room = gfx_width() - dual_x0(nf) - dual_pill_w("PTT") - L->small->w / 2 - 1;
	for (unsigned k = 0; k < 3; k++) {
		const font_t *f = order[k];
		if (f->h > nf->h)
			continue;
		const font_t *mf = dual_num_font(f);
		int need = gfx_text_width(f, buf) + (p->vfo ? 0 : gfx_text_width(mf, num) + mf->w / 2);
		if (need <= room || f == L->small)
			return f;
	}
	return L->small;
}

// Row 3's text: a DMR channel's frequency then its chips, else the chips. At their widest (440.6125, CC12) they
// overflow the narrowest row they share (240 px less a bezel inset, the big font), so the shorter forms give up the
// gap, then the unit, never a digit: the end was cut there before ("CC1", #837)
static char dual_r3[112];	// its three forms: static, the ui task's stack is tight

static void dual_row3(const ui_dual_pane_t *p, char *buf, size_t len)
{
	sbuf_t b;
	sb_init(&b, buf, len);
#if CONFIG_SIGNAL_METER
	if (p->mode == RADIO_MODE_DMR) {
		sb_str(&b, TEXT_ALT_OPEN "DMR ");
		sb_str(&b, p->detail);
		sb_chr(&b, ' ');
		sb_str(&b, ui_power_name(p->power, p->tx_hz));
		sb_str(&b, TEXT_ALT_NEXT "DMR ");
		// The timeslot is the first component of detail; CC is the optional component.
		for (const char *c = p->detail; *c && *c != ' '; c++)
			sb_chr(&b, *c);
		sb_chr(&b, ' ');
		sb_str(&b, ui_power_name(p->power, p->tx_hz));
		sb_str(&b, TEXT_ALT_CLOSE);
		return;
	}
	// The whole row where it fits, else without the squelch, else without the power too: the PTT pill may need the
	// room (dual_pane's pill3), and a channel's tone and bandwidth say more than either
	const char *what = p->mode == RADIO_MODE_P25 || p->mode == RADIO_MODE_NXDN ? ui_mode_name(p->mode) :
		p->no_tone && !p->am ? (p->bw == RADIO_BW_25K ? "25k" : "12.5k") : p->detail;
	bool sq = p->mode == RADIO_MODE_FM && !p->am;
	sb_str(&b, TEXT_ALT_OPEN);
	for (unsigned k = sq ? 0 : 1; k < 3; k++) {
		if (k > (sq ? 0u : 1u))
			sb_str(&b, TEXT_ALT_NEXT);
		sb_str(&b, what);
		if (k < 2) {
			sb_chr(&b, ' ');
			sb_str(&b, ui_power_name(p->power, p->tx_hz));
		}
		if (k == 0) {
			sb_str(&b, " SQ");
			sb_u32(&b, p->squelch, 1);
		}
	}
	sb_str(&b, TEXT_ALT_CLOSE);
	return;
#endif
	if (p->mode != RADIO_MODE_DMR || p->vfo) {
		sb_str(&b, p->detail);
		return;
	}
	static const char *const sep[] = { " MHz  ", " MHz ", " " };
	sb_str(&b, TEXT_ALT_OPEN);
	for (unsigned k = 0; k < sizeof sep / sizeof sep[0]; k++) {
		if (k)
			sb_str(&b, TEXT_ALT_NEXT);
		sb_freq(&b, p->rx_hz);
		sb_str(&b, sep[k]);
		sb_str(&b, p->detail);
	}
	sb_str(&b, TEXT_ALT_CLOSE);
}

// The name row of the pane a call is heard on, or of the pane transmitting, is filled: green for RX, red for TX, its
// text in the color the status strip's RX and TX pills write on them (P5: the pill on the row keeps the word). Night
// fills RX with its darkest red under its brightest text instead: black on its RX red is under 3:1. A mono display
// has one ink: the row is inverse for both, and the word tells them apart
static void dual_band(bool tx, color_t *bg, color_t *fg)
{
	*bg = tx ? ui_col.tx : ui_col.rx;
	*fg = tx ? ui_col.pill_fg : ui_col.pill_dark_fg;
	if (gfx_bpp() == 1)
		return;
	if (ui_theme == UI_THEME_NIGHT && !tx) {
		*bg = NIGHT_R1;
		*fg = NIGHT_R4;
	} else if (ui_theme == UI_THEME_HIGH_CONTRAST && tx) {
		*fg = ui_col.pill_dark_fg;	// white on pure red is 4.0:1, black 5.3:1
	}
}

// The outline of the pane a call is heard on or the one transmitting: the RX green or TX red; night's second red for
// both, so its brightest stays for text and the TX row; a mono display's ink
static color_t dual_outline(bool tx)
{
	if (gfx_bpp() == 1)
		return ui_col.fg;
	if (ui_theme == UI_THEME_NIGHT)
		return NIGHT_R3;
	return tx ? ui_col.tx : ui_col.rx;
}

// The pane a call or a transmission puts first: the pane transmitting, else the one whose audio plays (d->rx), else
// the one receiving. UI_DUAL_NONE when neither is
static uint8_t dual_active(const radio_view_t *v, const ui_dual_t *d)
{
	uint8_t a = v->state == RS_TX ? d->sel : d->rx;
	if (a == UI_DUAL_NONE)
		a = d->pane[0].rx ? 0 : d->pane[1].rx ? 1 : UI_DUAL_NONE;
	return a;
}

// A right-pointing triangle ah high (odd) and aw wide at x, y: the selected channel's mark
static void dual_arrow(int x, int y, int ah, int aw, color_t c)
{
	int mid = ah / 2;
	for (int r = 0; r < ah; r++) {
		int d = r < mid ? mid - r : r - mid;
		int len = mid ? (aw * (mid - d) + mid - 1) / mid : aw;
		gfx_hline(x, y + r, len > 0 ? len : 1, c);
	}
}

static void dual_pane(const radio_view_t *v, const ui_state_t *s, int i, int y, int h, int pad, const dual_fit_t *ft)
{
	const ui_layout_t *L = &ui_layout;
	const ui_dual_t *d = &s->dual;
	const ui_dual_pane_t *p = &d->pane[i];
	const font_t *nf = ft->name, *sm = L->small;
	int w = gfx_width();
	bool tx = v->state == RS_TX && d->sel == i, rx = !tx && p->rx, sel = d->sel == i;
	bool entry = s->entry && sel && p->vfo;
	bool quiet = !rx && d->pane[!i].rx;	// the other pane has a call: this one steps back
	color_t fg = quiet ? ui_col.dim : ui_col.fg;
	char buf[48], fit[48];
	sbuf_t b;

	// The tag: the pane's letter in a box as tall as the pane's text. Filled for the selected pane (red while it
	// transmits), green while a call comes in on it, an outline otherwise (green while it is busy: p->busy)
	int ty = y + pad, th = h - 2 * pad;
	int tw = dual_tag_w(nf);
	const char *letter = i ? "B" : "A";
	color_t tbg = ui_col.bg, tfg = ui_col.dim;
	if (tx) {
		tbg = ui_col.tx;
		tfg = ui_col.pill_fg;
	} else if (rx) {
		tbg = ui_col.rx;
		tfg = ui_col.pill_dark_fg;
	} else if (sel) {
		tbg = ui_col.fg;
		tfg = ui_col.bg;
	}
	bool busy = p->busy && !rx && !tx;
	if (tbg != ui_col.bg)
		gfx_round_fill(0, ty, tw, th, tbg);
	else
		gfx_rect(0, ty, tw, th, busy ? ui_col.rx : ui_col.line);
	// The letter, and under it on the selected pane an arrow pointing at its channel (none on the other). Both
	// letters sit at the same height; a font smaller where the tag is too short for the letter and the arrow
	int ah = nf->h / 3 < 5 ? 5 : nf->h / 3 | 1;		// the arrow's height, odd
	const font_t *lf = nf;
	if (lf->h + 2 + ah > th)
		lf = nf == L->large ? L->medium : L->small;
	if (lf->h + 2 + ah > th)
		lf = L->small;
	if (lf->h + 1 + ah > th)
		ah = 0;					// no room even so: the filled tag says it alone
	else if (ah < lf->h * 2 / 3 && lf->h + 2 + lf->h * 2 / 3 <= th)
		ah = lf->h * 2 / 3 | 1;			// tall tags: an arrow in proportion to the letter
	int ly = ty + (th - lf->h - (ah ? ah + 2 : 0) + 1) / 2;
	gfx_text(lf, (tw - gfx_text_width(lf, letter) + 1) / 2, ly, letter, tfg);
	if (sel && ah) {
		dual_arrow((tw - (ah + 1) / 2) / 2, ly + lf->h + 2, ah, (ah + 1) / 2, tfg);
	}

	int x0 = dual_x0(nf);
	int rx_end = w;

	// Row 1, right: PTT on the selected pane, always (TX while transmitting), so where PTT goes stays plain with
	// calls on both; RX is on row 2. A name that doesn't fit whole beside it keeps the row: the pill goes to the
	// right of row 3, where there is one
	int y1 = ty, pill_h = sm->h;
	const font_t *f = dual_nf != NULL ? dual_nf : nf;
	const char *word = tx ? "TX" : "PTT";
	bool pill3 = false;
	if ((tx || sel) && ft->detail != NULL) {
		dual_name(v, s, i, buf, sizeof buf);
		int need = gfx_text_width(f, buf);
		if (!p->vfo) {
			sb_init(&b, fit, sizeof fit);
			sb_u32(&b, p->number, 1);
			need += gfx_text_width(dual_num_font(f), fit) + dual_num_font(f)->w / 2;
		}
		// Row 3 has room for it after the frequency and chips
		dual_row3(p, dual_r3, sizeof dual_r3);
		int room3 = w - x0 - gfx_text_width_min(ft->detail, dual_r3) - 2 * ft->detail->w;
		pill3 = x0 + need > w - dual_pill_w(word) - sm->w / 2 - 1 && room3 >= dual_pill_w(word);
	}
	if ((tx || sel) && !pill3) {
		rx_end -= dual_pill_w(word);
		gfx_pill(sm, rx_end, y1 + (nf->h - pill_h + 1) / 2, pill_h, word, tx ? ui_col.pill_fg : ui_col.bg,
			 tx ? ui_col.tx : ui_col.fg);
		rx_end -= sm->w / 2 + 1;
	}

	// Row 1, left: the channel number (medium, the channel number's color) and name in the names' font; the VFO: its
	// frequency
	int base = y1 + nf->ascent;
	int x = x0;
	if (!p->vfo) {
		char num[8];
		sbuf_t nb;
		sb_init(&nb, num, sizeof num);
		sb_u32(&nb, p->number, 1);
		const font_t *mf = dual_num_font(f);
		x = gfx_text(mf, x, base - mf->ascent, num, quiet || gfx_bpp() == 1 ? ui_col.dim : ui_col.chnum) +
			mf->w / 2;
	}
	dual_name(v, s, i, buf, sizeof buf);
	if (tx && p->vfo && !entry) {	// the VFO transmitting: its TX frequency (the view's channel is the selected pane's)
		sb_init(&b, buf, sizeof buf);
		sb_freq(&b, v->ch.tx_hz);
	}
	gfx_text_fit(f, buf, rx_end - x, fit, sizeof fit);
	x = gfx_text(f, x, base - f->ascent, fit, entry ? ui_col.warn : tx && p->vfo ? ui_col.tx : rx ? ui_col.rx : fg);
	if (p->vfo && x + sm->w / 2 + gfx_text_width(sm, "MHz") <= rx_end) {
		gfx_text(sm, x + sm->w / 2, base - sm->ascent, "MHz", ui_col.dim);
		x += sm->w / 2 + gfx_text_width(sm, "MHz");
	}
	// Then how long ago a call last came in on this pane, where it fits whole: both panes, the newest call's in amber
	bool aged = false;
	uint32_t ago = s->now_ms - d->ended_ms[i];
	color_t agec = d->last == i ? ui_col.warn : ui_col.dim;
	if (d->ended[i] && !rx && !tx && !busy) {
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, TEXT_ALT_OPEN);
		sb_str(&b, TR(DUAL_BODY_HEARD, "Heard "));
		sb_age_long(&b, ago);
		sb_str(&b, TEXT_ALT_NEXT);
		sb_age_long(&b, ago);
		sb_str(&b, TEXT_ALT_CLOSE);
		aged = dual_right(sm, rx_end, y1, nf->h, x + sm->w, buf, agec) < rx_end;
	}

	// Row 2: the caller while a call comes in here; else what PTT talks to (DMR) or the frequency (FM). Right: the
	// frequency (DMR) or the chips (FM) when there is no third row, the signal while receiving, Busy while the watch
	// waits for a reply on the other pane and a look found a signal here
	const font_t *tf = ft->target;
	int y2 = y1 + nf->h;
	char right[32];
	sbuf_t rb;
	sb_init(&rb, right, sizeof right);
	sb_init(&b, buf, sizeof buf);
	color_t c2 = fg;
	if (rx) {
		sb_str(&b, p->caller[0] ? p->caller : TR(STATE_RECEIVING, "Receiving"));
		c2 = ui_col.rx;
	} else if (p->mode == RADIO_MODE_DMR) {
		sb_str(&b, p->target[0] ? p->target : "DMR");
		if ((!p->vfo && ft->detail == NULL) || (CONFIG_SIGNAL_METER && ft->detail != NULL))
			sb_freq(&rb, p->rx_hz);
		else if (ft->detail == NULL)
			sb_str(&rb, p->detail);
	} else if (p->vfo) {
		sb_str(&b, "VFO ");
		sb_str(&b, dual_mode_word(p));
		if (ft->detail == NULL)
			sb_str(&rb, p->detail);
	} else {
		sb_freq(&b, p->rx_hz);
		sb_str(&b, " MHz");
		if (ft->detail == NULL)
			sb_str(&rb, p->detail);
	}
	// No list of calls under the panes (the smallest displays): the last call's pane says how long ago instead
	color_t rc = rx ? ui_col.fg : ui_col.dim;
	if (ft->act == 0 && d->last == i && !rx && !tx && !aged) {
		sb_init(&rb, right, sizeof right);
		sb_str(&rb, TEXT_ALT_OPEN);
		sb_str(&rb, TR(DUAL_BODY_HEARD, "Heard "));
		sb_age_long(&rb, ago);
		sb_str(&rb, TEXT_ALT_NEXT);
		sb_age_long(&rb, ago);
		sb_str(&rb, TEXT_ALT_CLOSE);
		rc = ui_col.warn;
	}
	if (busy) {
		sb_init(&rb, right, sizeof right);
		sb_str(&rb, TR(DUAL_STATE_BUSY, "Busy"));
		rc = ui_col.rx;
	}
	int r2 = w;
	if (rx) {	// the RX pill at the right of the caller
		r2 -= dual_pill_w("RX");
		gfx_pill(sm, r2, y2 + (tf->h - pill_h + 1) / 2, pill_h, "RX", ui_col.pill_dark_fg, ui_col.rx);
		r2 -= sm->w / 2 + 1;
	} else if (right[0]) {
		int need = gfx_text_width(tf, buf) + sm->w;	// the name or target whole first: the right side yields
		int nx = dual_right(sm, w, y2, tf->h, x0 + need, right, rc);
		if (nx < w)
			r2 = nx - sm->w;
	}
	gfx_text_fit(tf, buf, r2 - x0, fit, sizeof fit);
	gfx_text(tf, x0, y2, fit, !rx && c2 == ui_col.fg ? where_color() : c2);

	// Row 3: the frequency and the chips, the zone at the right (B may be in another zone than A)
	if (ft->detail != NULL) {
		const font_t *df = ft->detail;
		int y3 = y2 + tf->h;
		int r3 = w;
		if (pill3) {
			r3 -= dual_pill_w(word);
			gfx_pill(sm, r3, y3 + (df->h - pill_h + 1) / 2, pill_h, word, tx ? ui_col.pill_fg : ui_col.bg,
				 tx ? ui_col.tx : ui_col.fg);
			r3 -= sm->w / 2 + 1;
		}
		dual_row3(p, dual_r3, sizeof dual_r3);
		gfx_text_fit(df, dual_r3, r3 - x0, buf, sizeof buf);
		bool colored = fg == ui_col.fg && how_color() != ui_col.fg;	// not the pane that is quiet
		int lx = gfx_text(df, x0, y3, buf, colored ? how_color() : ui_col.dim);
		if (ft->zone)
			gfx_text(df, x0, y3 + df->h, p->zone, ui_col.dim);
		else
			dual_right(df, r3, y3, df->h, lx + 2 * df->w, p->zone, ui_col.dim);
	}
}

// Large text (Settings > Display): the two channels only, each as large as fits. The selected one has the arrow;
// the one a call comes in on is green and says RX (a word, for mono displays)
static void dual_large(const radio_view_t *v, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	const ui_dual_t *d = &s->dual;
	int w = gfx_width();
	int y = L->strip_h + 2;
	int room = (L->hint_y - y) / 2;
	uint8_t a = dual_active(v, d);
	for (int i = 0; i < 2; i++) {
		const ui_dual_pane_t *p = &d->pane[i];
		char buf[48], form[48], fit[48];
		sbuf_t b;
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, i ? "B " : "A ");
		if (p->vfo) {
			char name[24];
			dual_name(v, s, i, name, sizeof name);
			sb_str(&b, name);
		} else
			sb_str(&b, p->name);
		bool tx = v->state == RS_TX && d->sel == i, rx = !tx && p->rx;
		// A call coming in keeps its caller (the name or ID and the group, as the pane says it on the normal Home)
		// on a small line under the channel, only where the channel's name keeps its size: large text is for it
		bool caller = rx && (p->src != 0 || p->src_name[0] != '\0') && p->caller[0] != '\0';
		const font_t *f = NULL;
		for (int pass = caller ? 0 : 1; pass < 2; pass++) {
			int fit_room = room - (pass == 0 ? L->small->h : 0);
			f = large_font(buf, fit_room, form, sizeof form);
			if (gfx_text_width(f, form) + (d->sel == i ? f->w / 3 + 2 : 0) > w) {
				const font_t *smaller[] = { L->large, L->medium, L->small };
				for (unsigned k = 0; k < sizeof smaller / sizeof smaller[0]; k++) {
					f = smaller[k];
					if (f->h <= fit_room &&
					    gfx_text_width(f, form) + (d->sel == i ? f->w / 3 + 2 : 0) <= w)
						break;
				}
			}
			if (pass == 0) {
				const font_t *whole = large_font(buf, room, fit, sizeof fit);
				if (f->h >= whole->h && f->h <= fit_room)
					break;	// the caller fits without shrinking the name
				caller = false;
			}
		}
		color_t c = s->entry && d->sel == i && p->vfo ? ui_col.warn :
			    tx ? ui_col.tx : rx ? ui_col.rx : d->sel == i ? ui_col.fg : ui_col.dim;
		// The arrow in the room a selection bar would take: f->w / 3 wide, half the letter high, a 2 px gap; the
		// other line starts at 0
		int aw = d->sel == i ? f->w / 3 + 2 : 0, ah = (f->h / 2) | 1;
		// The line a call or a transmission puts first (dual_active) filled as the name row on Home (dual_band; the
		// strip has the word), the text a small inset from its left end where the whole line still fits; a second
		// call keeps its green text and caller line
		color_t tc = c;
		int inset = 0;
		if (i == a) {
			color_t band;
			dual_band(tx, &band, &tc);
			gfx_fill(0, y, w, f->h, band);
			if (aw == 0 && gfx_text_width(f, form) + 2 * (L->small->w / 3 + 1) <= w)
				inset = L->small->w / 3 + 1;
		}
		if (aw)
			dual_arrow(0, y + (f->h - ah) / 2, ah, aw - 2, tc);
		gfx_text_fit(f, form, w - aw - inset, fit, sizeof fit);
		gfx_text(f, aw + inset, y, fit, tc);
		if (caller) {	// right under the name it belongs to, not at the foot of the pane's room
			gfx_text_fit(L->small, p->caller, w - aw, fit, sizeof fit);
			gfx_text(L->small, aw, y + f->h, fit, ui_col.rx);	// in line with the name, not the arrow
		}
		y += room;
	}
}

// One call of the list: its pane's letter in an outline tag, the caller, how long ago at the right
static void dual_call(int y, uint8_t pane, const char *caller, uint32_t age_ms, color_t c)
{
	const font_t *sm = ui_layout.small;
	int w = gfx_width();
	char age[16], fit[48];
	sbuf_t ab;
	int tw = sm->w + 4;
	gfx_rect(0, y, tw, sm->h, ui_col.line);
	gfx_text(sm, 2, y, pane ? "B" : "A", c);
	sb_init(&ab, age, sizeof age);
	sb_age(&ab, age_ms);
	int ax = dual_right(sm, w, y, sm->h, tw + 8 * sm->w, age, ui_col.dim);
	gfx_text_fit(sm, caller, ax - sm->w - tw - sm->w / 2, fit, sizeof fit);
	gfx_text(sm, tw + sm->w / 2, y, fit, c);
}

// The lines under the panes: what is happening, then the last calls, each with its pane
static void dual_activity(const radio_view_t *v, const ui_state_t *s, int y, int lines)
{
	const ui_layout_t *L = &ui_layout;
	const ui_dual_t *d = &s->dual;
	const font_t *sm = L->small;
	int w = gfx_width();
	char buf[64];
	sbuf_t b;
	if (lines <= 0)
		return;
	// A transmission or a call coming in takes the first line
	sb_init(&b, buf, sizeof buf);
	if (v->state == RS_TX) {
		if (v->aprs_tx)
			sb_str(&b, TR(STATE_SENDING, "SENDING"));
		else {
			sb_str(&b, sending_data(v) ? TR(DUAL_STATE_SENDING_ON, "SENDING on ") :
				TR(DUAL_STATE_TALKING_ON, "TALKING on "));
			sb_str(&b, d->sel ? "B" : "A");
		}
		gfx_text(sm, 0, y, buf, ui_col.tx);
		if (!v->aprs_tx) {
			sb_init(&b, buf, sizeof buf);
			sb_mmss(&b, v->tx_elapsed_ms / 1000u);
			gfx_text(sm, w - gfx_text_width(sm, buf), y, buf, ui_col.fg);
		}
		y += sm->h;
		lines--;
	} else if (d->pane[0].rx && d->pane[1].rx && lines == 1) {
		// two receivers, a call on each
		gfx_text(sm, 0, y, TR(DUAL_STATE_RECEIVING_ON_BOTH, "Receiving on A and B"), ui_col.rx);
		y += sm->h;
		lines--;
	} else if (d->rx != UI_DUAL_NONE) {
		// A line per pane receiving, the one heard first; the other (two receivers) says it is muted
		for (int k = 0; k < 2 && lines > 0; k++) {
			uint8_t i = (uint8_t)(k ? !d->rx : d->rx);
			if (!d->pane[i].rx)
				continue;
			sb_init(&b, buf, sizeof buf);
			sb_str(&b, TR(DUAL_STATE_RECEIVING_ON, "Receiving on "));
			sb_str(&b, i ? "B" : "A");
			if (k)
				sb_str(&b, TR(DUAL_STATE_MUTED, ", muted"));
			int x = gfx_text(sm, 0, y, buf, ui_col.rx) + sm->w;
			if (!CONFIG_SIGNAL_METER && w - x >= 4 * sm->w)
				draw_meter(x, y + sm->h / 4, w - x, sm->h / 2, d->pane[i].rssi_dbm);
			y += sm->h;
			lines--;
		}
	}
	// Then the calls heard, newest first, as many as fit
	if (lines > 0 && d->calls == 0)
		gfx_text(sm, 0, y, TR(EMPTY_NO_CALLS_HEARD, "No calls heard yet"), ui_col.dim);
	for (int k = 0; k < d->calls && k < lines; k++, y += sm->h)
		dual_call(y, d->hist[k].pane, d->hist[k].caller, s->now_ms - d->hist[k].ms, k ? ui_col.dim : who_color());
}

static const char *dual_hint(const radio_view_t *v, const ui_state_t *s, bool power_fallback)
{
	(void)power_fallback;
	const ui_dual_t *d = &s->dual;
	if (v->state == RS_TX_DENIED)
		return deny_action(v);
	if (s->entry)
		return TR(FREQ_HINT_ENTRY, "OK tune  Back delete");
	if (s->locked)
		return TR(LOCK_HINT_HOLD_STAR, TEXT_ALT_OPEN "Keys locked: hold * to unlock"
			TEXT_ALT_NEXT "Locked: hold * to unlock" TEXT_ALT_CLOSE);
	// Talk back on the channel a call came in on: the way back now
	if (d->back_to != UI_DUAL_NONE)
		return d->back_to ?
			TR(DUAL_HINT_BACK_TO_B, TEXT_ALT_OPEN "# 1 back to B  Back stop"
				TEXT_ALT_NEXT "# 1 back to B" TEXT_ALT_CLOSE) :
			TR(DUAL_HINT_BACK_TO_A, TEXT_ALT_OPEN "# 1 back to A  Back stop"
				TEXT_ALT_NEXT "# 1 back to A" TEXT_ALT_CLOSE);
	// A call just came in on the other channel: the way to answer it there
	if (d->last != UI_DUAL_NONE && d->last != d->sel && s->now_ms - d->last_ms < 10000u)
		return d->last ?
			TR(DUAL_HINT_TALK_ON_B, TEXT_ALT_OPEN "# 1 talk on B  Back stop"
				TEXT_ALT_NEXT "# 1 talk on B" TEXT_ALT_CLOSE) :
			TR(DUAL_HINT_TALK_ON_A, TEXT_ALT_OPEN "# 1 talk on A  Back stop"
				TEXT_ALT_NEXT "# 1 talk on A" TEXT_ALT_CLOSE);
#if CONFIG_SIGNAL_METER
	if (!s->large_text && power_fallback && d->rx == UI_DUAL_NONE && v->state == RS_IDLE) {
		static char hint[64];
		sbuf_t b;
		sb_init(&b, hint, sizeof hint);
		const ui_dual_pane_t *p = &d->pane[d->sel];
		sb_str(&b, ui_power_name(p->power, p->tx_hz));
		sb_str(&b, "  ");
		sb_str(&b, TR(DUAL_HINT_OPTIONS, "# options  Back stop"));
		return hint;
	}
#endif
	return TR(DUAL_HINT_OPTIONS, "# options  Back stop");
}

// The richest layout that fits avail rows: names in the large font first, then fewer rows, never a smaller font for a
// row than the single-channel Home uses for it (P5). noinline: inlined, the table sits in the frame every pane is
// drawn from, on the UI task's deepest path
static void __attribute__((noinline)) dual_choose(int avail, int gap, dual_fit_t *out, int *pad)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *lg = L->large, *md = L->medium, *sm = L->small;
	const dual_fit_t fits[] = {
		{ lg, md, sm, true, 2 }, { lg, md, sm, false, 2 }, { lg, md, sm, false, 1 },
		{ lg, md, NULL, false, 1 }, { lg, sm, NULL, false, 1 }, { md, sm, NULL, false, 1 },
		{ md, sm, NULL, false, 0 }, { sm, sm, NULL, false, 0 },
	};
	bool tall = gfx_height() >= UI_TALL_PX;
	const dual_fit_t *ft = &fits[sizeof fits / sizeof fits[0] - 1];
	int used = 0;
	for (unsigned k = 0; k < sizeof fits / sizeof fits[0]; k++) {
		used = 2 * dual_pane_h(&fits[k]) + gap + fits[k].act * sm->h + (fits[k].act ? 2 : 0);
		if (used <= avail) {
			ft = &fits[k];
			break;
		}
	}
	int extra = avail - used;
	*pad = extra / 4 < (tall ? 5 : 1) ? extra / 4 : (tall ? 5 : 1);
	if (*pad < 0)
		*pad = 0;
	*out = *ft;
}

static void fit_end(const font_t *f, const char *s, int max_w, char *out, size_t len);

// The expanded pane's body, from row to bottom: who or what (large), the rest of the call (medium, or why it isn't
// played), then a dim small line, in the single-watch call screen's order. own: the radio view is this pane's (one
// receiver, or the transmission), so the call's own fields are read from it. Static buffers: the UI's deepest path
// Where pane p's P25 or NXDN call goes, after "TG 7" or "Private to ": the stored contact's name when the radio view
// reports that call (its air_dst_name is the call the receiver hears), else the number
static void sb_dual_dst(sbuf_t *b, const radio_view_t *v, const ui_dual_pane_t *p)
{
	const char *name = "";
#if CONFIG_P25
	if (p->mode == RADIO_MODE_P25 && (v->p25.flags & RADIO_P25_RX) != 0 && v->p25.dst == p->dst)
		name = v->air_dst_name;
#endif
#if CONFIG_NXDN
	if (p->mode == RADIO_MODE_NXDN && (v->nxdn.flags & RADIO_NXDN_RX) != 0 && v->nxdn.dst == p->dst)
		name = v->air_dst_name;
#endif
#if CONFIG_P25 || CONFIG_NXDN
	bool named = name[0] != '\0' && !ui_name_is_id(name, p->dst, !p->group);
#else
	(void)v;
	bool named = false;
#endif
	if (named && !p->group) {
		sb_str(b, name);
		return;
	}
	sb_u32(b, p->dst, 1);
	if (named) {
		sb_chr(b, ' ');
		sb_str(b, name);
	}
}

// The expanded pane's text inset from the screen's sides, inside its outline (dual_expanded), and its width
static int dual_bx;
static int dual_bw(void) { return gfx_width() - 2 * dual_bx; }

// The outer edge's inset at row yy of a shape h high with corners of radius r
static int dual_corner(int r, int yy, int h)
{
	int dy;
	if (yy < r)
		dy = 2 * (r - yy) - 1;
	else if (yy >= h - r)
		dy = 2 * (yy - (h - r)) + 1;
	else
		return 0;
	for (int dx = 0; dx < r; dx++) {
		int ex = 2 * (r - dx) - 1;
		if (ex * ex + dy * dy <= 4 * r * r)
			return dx;
	}
	return r;
}

// A rectangle the screen's width with corners of radius r: filled (t 0), or an outline t thick. bottom false: the
// bottom corners square, for the name row inside the outline
static void dual_round(int y, int h, int r, int t, bool bottom, color_t c)
{
	int w = gfx_width();
	for (int yy = 0; yy < h; yy++) {
		int in = dual_corner(r, yy, bottom ? h : h + 2 * r);
		if (t == 0 || yy < t || yy >= h - t) {
			gfx_hline(in, y + yy, w - 2 * in, c);
			continue;
		}
		int ii = t + (r > t ? dual_corner(r - t, yy - t, h - 2 * t) : 0);
		gfx_hline(in, y + yy, ii - in, c);
		gfx_hline(w - ii, y + yy, ii - in, c);
	}
}

static __attribute__((noinline)) void dual_body(const radio_view_t *v, const ui_dual_pane_t *p, bool tx, bool own,
	int row, int bottom, color_t color)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *sm = L->small;
	bool tiny = gfx_height() <= 64;
	static char big[48], mid[48], low[64], fit[48];
	const char *why = NULL;
	sbuf_t bb, mb, lb;
	sb_init(&bb, big, sizeof big);
	sb_init(&mb, mid, sizeof mid);
	sb_init(&lb, low, sizeof low);
	bool audio = !tx && p->heard && ui_svc_rx_audio_text(p->mode, low, sizeof low);
	if (tx) {
		// "TALKING", what PTT talks to, the time on air and the time-out
		sb_str(&bb, TR(STATE_TALKING, "TALKING"));
		sb_str(&mb, p->target[0] ? p->target : p->detail);
		sb_mmss(&lb, v->tx_elapsed_ms / 1000u);
		if (v->tot_s) {
			sb_str(&lb, TR(PART_OF, " of "));
			sb_mmss(&lb, v->tot_s);
		}
	} else {
#if CONFIG_DMR
		if (own && p->mode == RADIO_MODE_DMR)
			why = dmr_why(&v->dmr);
#endif
#if CONFIG_AIR
		air_call_t c;
		if (own && p->mode != RADIO_MODE_DMR && p->mode != RADIO_MODE_FM && air_call(v, &c))
			why = air_why(&c);
#endif
		if (!why && !p->heard && p->mode != RADIO_MODE_FM)
			why = TR(DUAL_WHY_NOT_PLAYED, "Not played");
#if CONFIG_CALLER_DETAILS && CONFIG_DMR
		if (!why && p->src && (p->mode == RADIO_MODE_DMR || p->mode == RADIO_MODE_P25)) {
			// The caller's identity as the call screen draws it (u13); the talkgroup line and the levels stay
			static char destination[CODEPLUG_NAME_LEN + 16];
			int audio_h = audio ? sm->h : 0;
			sb_init(&mb, destination, sizeof destination);
			sb_str(&mb, p->group ? "  TG " : "  " GLYPH_ARROW " ");
			sb_dual_dst(&mb, v, p);
			// Where the call goes: a row of its own on a tall display, else on the ID's row, which then leaves the
			// callsign its size. The ID and the number stay when the name is too long for the row
			bool own_row = CONFIG_CALLER_BIG ? gfx_height() >= UI_TALL_PX : !tiny;
			sb_init(&lb, fit, sizeof fit);
			sb_str(&lb, "ID ");
			sb_u32(&lb, p->src, 1);
			sb_str(&lb, destination);
			if (!tiny && !own_row && gfx_text_width(sm, fit) > dual_bw()) {
				sb_init(&mb, destination, sizeof destination);
				sb_str(&mb, p->group ? "  TG " : "  " GLYPH_ARROW " ");
				sb_u32(&mb, p->dst, 1);
			}
			row = draw_caller_identity(p->mode, p->src, p->src_name, dual_bx, row, bottom - audio_h - (own_row ? sm->h : 0),
				own_row ? NULL : destination, ui_col.fg);
			if (audio && row + sm->h <= bottom) {
				gfx_text_fit(sm, low, dual_bw(), fit, sizeof fit);
				gfx_text(sm, dual_bx, row, fit, color);
				row += sm->h;
			}
			if (own_row && row + sm->h <= bottom) {
				sb_init(&lb, low, sizeof low);
				sb_str(&lb, p->group ? "TG " : TR(CALL_VALUE_PRIVATE_TO, "Private to "));
				sb_dual_dst(&lb, v, p);
				gfx_text_fit(sm, low, dual_bw(), fit, sizeof fit);
				gfx_text(sm, dual_bx, row, fit, where_color() != ui_col.fg ? where_color() : ui_col.dim);
			}
			return;
		}
#endif
		if (p->mode == RADIO_MODE_FM) {
			// What is heard large, then the frequency (a VFO's is the pane's name already) and the tone
			sb_str(&bb, p->am ? TR(DUAL_VALUE_AM_SIGNAL, "AM signal") : TR(DUAL_VALUE_FM_SIGNAL, "FM signal"));
			if (p->vfo) {
				sb_str(&mb, p->detail);
			} else {
				sb_freq(&mb, p->rx_hz);
				sb_str(&mb, " MHz");
			}
		} else if ((p->mode == RADIO_MODE_YSF || p->mode == RADIO_MODE_M17) && p->src_name[0]) {
			sb_str(&bb, p->src_name);	// the callsign
			if (p->mode == RADIO_MODE_YSF) {
				sb_str(&mb, "DG-ID ");
				sb_u32(&mb, p->dst, 2);
			} else {
				sb_str(&mb, "CAN ");
				sb_u32(&mb, p->dst, 1);
#if CONFIG_M17
				if (own && v->m17.dst[0]) {
					sb_str(&mb, " " GLYPH_ARROW " ");
					sb_str(&mb, v->m17.dst);
				}
#endif
			}
		} else if ((p->mode == RADIO_MODE_NXDN || p->mode == RADIO_MODE_P25 || p->mode == RADIO_MODE_DMR) && p->src) {
			sb_str(&bb, "ID ");	// the unit or radio ID: no name lookup here
			sb_u32(&bb, p->src, 1);
			if (p->mode == RADIO_MODE_NXDN && p->group && p->dst == 0u) {
				sb_str(&mb, TR(VALUE_RAN_ONLY, "RAN only"));	// the Null Group ID (TS 1-B 8.1.1.1)
			} else {
				sb_str(&mb, p->group ? "TG " : TR(CALL_VALUE_PRIVATE_TO, "Private to "));
				sb_dual_dst(&mb, v, p);
			}
		} else {
			sb_str(&bb, p->caller);	// "DMR call", "NXDN call": no caller known yet
		}
		if (!audio) {
			// The channel's details, dim: "No tone 25k", "DMR TS1 CC1"
			sb_init(&lb, low, sizeof low);
			if (p->mode == RADIO_MODE_FM) {
				if (!p->vfo)
					sb_str(&lb, p->detail);
			} else {
				sb_str(&lb, ui_mode_name(p->mode));
				sb_chr(&lb, ' ');
				sb_str(&lb, p->detail);
			}
		}
	}
	const font_t *bf = tiny ? sm : gfx_text_width(L->large, big) <= dual_bw() ? L->large : L->medium;
	const char *second = why ? why : mid;
	const font_t *mf = tiny || gfx_text_width(L->medium, second) > dual_bw() ? sm : L->medium;	// whole, smaller
	int top = row;
	if (big[0]) {
		gfx_text_fit(bf, big, dual_bw(), fit, sizeof fit);
		gfx_text(bf, dual_bx, row, fit, tx ? ui_col.tx : ui_col.fg);
		row += bf->h;
	}
	if (second[0] && row + mf->h <= bottom) {
		gfx_text_fit(mf, second, dual_bw(), fit, sizeof fit);
		gfx_text(mf, dual_bx, row, fit, why ? ui_col.warn : ui_col.fg);
		row += mf->h;
	}
	if (low[0] && row + sm->h <= bottom) {
		gfx_text_fit(sm, low, dual_bw(), fit, sizeof fit);
		gfx_text(sm, dual_bx, row, fit, audio ? color : tx ? ui_col.fg : ui_col.dim);
	} else if (tx) {
		// No row left for the time on air: it goes at the end of TALKING's, without the time-out if need be
		int room = dual_bw() - gfx_text_width(bf, big) - sm->w;
		if (gfx_text_width(sm, low) > room) {
			sb_init(&lb, low, sizeof low);
			sb_mmss(&lb, v->tx_elapsed_ms / 1000u);
		}
		if (gfx_text_width(sm, low) <= room)
			gfx_text(sm, dual_bx + dual_bw() - gfx_text_width(sm, low), top + bf->h - sm->h, low, ui_col.fg);
	}
}

// Dual watch with a call or a transmission (docs/ux/dual-watch.md 3): only one pane can be heard at a time, so the
// active one takes the screen and the other collapses to its name and one dim row. Active: the pane transmitting,
// else the one whose audio plays (d->rx), else the one receiving. False when neither is: two equal panes then
static __attribute__((noinline)) bool dual_expanded(const radio_view_t *v, const ui_state_t *s)
{
	const ui_dual_t *d = &s->dual;
	bool tx = v->state == RS_TX;
	uint8_t a = dual_active(v, d);
	if (a == UI_DUAL_NONE)
		return false;
	const ui_layout_t *L = &ui_layout;
	bool tiny = gfx_height() <= 64;
	const font_t *sm = L->small, *ch = tiny ? sm : L->medium;
	int gap = gfx_height() >= UI_TALL_PX ? 2 : 0;	// short displays: the outline parts the panes, its rows go to the call
	int idle_h = tiny ? sm->h : ch->h + sm->h, active_h = L->hint_y - L->strip_h - idle_h - gap;
	int y = L->strip_h;
	static char buf[64], fit[48];
	for (int i = 0; i < 2; i++) {
		const ui_dual_pane_t *pane = &d->pane[i];
		bool active = i == a;
		int h = active ? active_h : idle_h;
		color_t color = active ? (tx ? ui_col.tx : ui_col.rx) : ui_col.dim;
		// The active pane's name row filled (dual_band), its text and pill a small inset from the row's ends. On a
		// color display its top line or two (as the font has room above its capitals) stay the background, so a
		// filled strip of the same red (night) keeps its edge; a 64-pixel display's strip ends in a blank line
		// already, and its row's font has no line to spare
		// Around the whole pane a rounded outline in the same green or red (1 px on a 64-pixel display, where the
		// rows have no pixel to spare); the row's top corners follow it, the pane's text keeps inside it (dual_bx)
		color_t band = ui_col.bg, text = color;
		int inset = 0, top = 0, ot = tiny ? 1 : 2, orad = tiny ? 3 : gfx_height() >= UI_TALL_PX ? 6 : 4;
		int end = y + h - (tiny && i == 1 ? 1 : 0);	// a 64-pixel display: a blank row before the meter or the hint row
		if (active) {
			top = tiny ? 0 : ch->h >= 20 ? 2 : 1;
			dual_band(tx, &band, &text);
			dual_round(y + top, ch->h - top, orad, 0, false, band);
			dual_round(y + top, end - y - top, orad, ot, true, dual_outline(tx));	// before the text: the letters on top
			inset = ot + 2;
			dual_bx = ot + (tiny ? 1 : 2);
		}
		sbuf_t b;
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, i ? "B " : "A ");
		dual_name(v, s, i, fit, sizeof fit);
		sb_str(&b, fit);
		// The collapsed pane's one row: its caller while a call comes in there too (two receivers), else its target
		const char *row1 = pane->rx ? (pane->caller[0] ? pane->caller : TR(STATE_RECEIVING, "Receiving")) :
			pane->target[0] ? pane->target : pane->detail;
		if (!active && tiny && row1[0]) {
			sb_chr(&b, ' ');
			sb_str(&b, row1);
		}
		// The pill: TX on the pane transmitting, RX on a pane receiving that PTT doesn't talk on, else PTT
		const char *word = active && tx ? "TX" : pane->rx && d->sel != i ? "RX" : "PTT";
		bool pill = active || d->sel == i || pane->rx;
		int pill_w = pill ? dual_pill_w(word) : 0;
		fit_end(ch, buf, gfx_width() - 2 * inset - pill_w - (pill_w ? sm->w / (active ? 2 : 1) : 0), fit, sizeof fit);
		gfx_text(ch, inset, y, fit, text);
		if (pill && active)	// on the filled row: the row's colors swapped, centered in it (at the end on a tiny one)
			gfx_pill(sm, gfx_width() - (tiny ? ot : inset) - pill_w, y + top + (ch->h - top - sm->h + 1) / 2, sm->h, word,
				 band, text);
		else if (pill)
			gfx_pill(sm, gfx_width() - pill_w, y, sm->h, word, ui_col.bg, pane->rx ? ui_col.rx : ui_col.fg);
		int row = y + ch->h;
		if (active) {
			gfx_clip(dual_bx, row, dual_bw(), end - ot - row);
			dual_body(v, pane, tx, tx || !d->both, row, end - ot, color);
			gfx_clip_off();
			dual_bx = 0;
		} else if (row + sm->h <= y + h) {
			gfx_text_fit(sm, row1, gfx_width(), fit, sizeof fit);
			gfx_text(sm, 0, row, fit, pane->rx ? ui_col.rx : color);
		}
		y += h + gap;	// no line between the panes: the outline parts them
	}
	return true;
}

// Not inlined into ui_draw_home, for the same reason as draw_home_single
__attribute__((noinline)) void ui_draw_home_dual(const radio_view_t *v, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	int w = gfx_width();
	gfx_clear(ui_col.bg);
	ui_draw_top(v, s, NULL, NULL);
	bool power_fallback = false, expanded = false;
	if (s->large_text) {
		dual_large(v, s);
	} else
	if ((expanded = dual_expanded(v, s))) {
		// A call or a transmission: the active pane took the screen
	} else
	{
		int top = L->strip_h, gap = gfx_height() >= UI_TALL_PX ? 6 : 2, pad;
		dual_fit_t fit;
		dual_choose(L->hint_y - top, gap, &fit, &pad);
		const dual_fit_t *ft = &fit;
		const font_t *sm = L->small;
		const font_t *f0 = dual_name_font(v, s, 0, ft->name), *f1 = dual_name_font(v, s, 1, ft->name);
		dual_nf = f0->h < f1->h ? f0 : f1;
		if (dual_nf->h < ft->target->h)
			dual_nf = ft->target;	// never smaller than the row under it: a long name is shortened instead
#if CONFIG_SIGNAL_METER
		// Reclaim only space the existing name fitting already left unused. Short names keep their large font.
		dual_fit_t detail = fit;
		detail.name = dual_nf;
		detail.detail = L->tiny;
		detail.zone = false;
		detail.act = 0;
		int used = 2 * dual_pane_h(&detail) + gap;
		if (fit.detail == NULL && gfx_height() > 64 && used <= L->hint_y - top) {
			fit = detail;
			pad = (L->hint_y - top - used) / 4;
			if (pad > 1) pad = 1;
		}
		power_fallback = fit.detail == NULL;
#endif
		int ph = dual_pane_h(ft) + 2 * pad;
		dual_pane(v, s, 0, top, ph, pad, ft);
		gfx_hline(0, top + ph + gap / 2, w, ui_col.line);
		dual_pane(v, s, 1, top + ph + gap, ph, pad, ft);
		int ay = top + 2 * ph + gap + 2, bottom = L->hint_y;
#if CONFIG_VOLUME_BAR
		// The two volume bars on the bottom reach above the hint row: a line less, not a line cut
		if (RFOUNDRY_VOLUME_B && s->volbar_b >= 0 && ui_volume_bars_y() < bottom)
			bottom = ui_volume_bars_y();
#endif
		dual_activity(v, s, ay, ft->act ? (bottom - ay) / sm->h : 0);
	}
	if (!expanded || !call_says_banner(v, s))
		ui_draw_banner(s);
	ui_draw_bottom(s, dual_hint(v, s, power_fallback));
	draw_receive_signal(v, s);
}
#endif

void ui_draw_bottom(const ui_state_t *s, const char *hint)
{
	if (s->toast != NULL)
		ui_draw_hint(s->toast, true);
	else if (s->hints && hint != NULL)
		ui_draw_hint(hint, false);
}

static void fit_end(const font_t *f, const char *s, int max_w, char *out, size_t len);

// Up to max lines of t wrapped to max_w: lines[] filled, the count returned. Text left after the last line shortens
// it (at the end for a preview, else from the middle), so nothing is silently dropped
static int wrap_lines(const font_t *f, const char *t, int max_w, int max, char lines[][64], bool preview)
{
	int n = 0;
	while (*t && n < max) {
		const char *next = wrap_line(f, t, max_w, lines[n], sizeof lines[0]);
		if (n == max - 1 && *next) {
			if (preview)
				fit_end(f, t, max_w, lines[n], sizeof lines[0]);
			else
				gfx_text_fit(f, t, max_w, lines[n], sizeof lines[0]);
		}
		t = next;
		n++;
	}
	return n;
}

// Banner: a framed box above the hint row with the title, the text and how to act on it. Title and text take a second
// line each when they need it, so they are shown whole
void ui_draw_banner(const ui_state_t *s)
{
	const ui_banner_t *bn = &s->banner;
	if (bn->kind == UI_BANNER_NONE)
		return;
	const ui_layout_t *L = &ui_layout;
	const font_t *f = L->small;
	int w = gfx_width();
	char title[2][64], text[2][64];
	int nt;
	if (gfx_text_width(f, bn->title) > w - 4 && bn->name_at > 0 && bn->name_at < sizeof title[0]) {
		// "Call alert from" / "Jodi Ruiz": the station's name together on the second line
		size_t n = bn->name_at;
		while (n > 0 && bn->title[n - 1] == ' ')
			n--;
		memcpy(title[0], bn->title, n);
		title[0][n] = 0;
		nt = 1 + wrap_lines(f, bn->title + bn->name_at, w - 4, 1, &title[1], false);
	} else {
		nt = wrap_lines(f, bn->title, w - 4, 2, title, false);
	}
	int nx = bn->text[0] ? wrap_lines(f, bn->text, w - 4, 2, text, bn->kind == UI_BANNER_MESSAGE) : 0;
	int pad = gfx_height() >= UI_TALL_PX ? 2 : 1;
	int h = (nt + nx + 1) * f->h + 2 * pad;
	int y = L->hint_y - h;
	int top = overlay_top(y);	// the box grows up to a gap between lines; its text stays at the bottom
	color_t edge = bn->warn ? ui_col.warn : ui_col.focus;
	if (gfx_bpp() == 1) {
		// inverse video box (wireframe 128x64)
		gfx_fill(0, top, w, L->hint_y - top, ui_col.fg);
	} else {
		gfx_fill(0, top, w, L->hint_y - top, ui_col.hint_bg);
		gfx_rect(0, top, w, L->hint_y - top, edge);
	}
	color_t fg = gfx_bpp() == 1 ? ui_col.bg : ui_col.fg;
	int ty = y + pad;
	for (int i = 0; i < nt; i++, ty += f->h)
		gfx_text(f, 2, ty, title[i], gfx_bpp() == 1 ? fg : bn->warn ? ui_col.warn : ui_col.fg);
	for (int i = 0; i < nx; i++, ty += f->h)
		gfx_text(f, 2, ty, text[i], fg);
	const char *act = (bn->kind == UI_BANNER_MESSAGE || bn->kind == UI_BANNER_ZONE_OFFER || bn->kind == UI_BANNER_APRS_MESSAGE) ?
		TR(BANNER_HINT_OPEN, "# Open") :
		(bn->kind == UI_BANNER_CALL_ALERT || bn->kind == UI_BANNER_PRIVATE) ?
			TR(BANNER_HINT_ACTIONS, "# Actions") : TR(BANNER_HINT_HIDE, "Back hide");
	gfx_text(f, 2, ty, act, gfx_bpp() == 1 ? fg : ui_col.dim);
	if (bn->hold)
		return;	// no countdown: it waits for the user
	char sec[8];
	sbuf_t b;
	sb_init(&b, sec, sizeof sec);
	uint32_t left = (int32_t)(bn->until_ms - s->now_ms) > 0 ? bn->until_ms - s->now_ms : 0;
	sb_u32(&b, (left + 999u) / 1000u, 1);
	sb_chr(&b, 's');
	gfx_text(f, w - 2 - gfx_text_width(f, sec), ty, sec, gfx_bpp() == 1 ? fg : ui_col.dim);
}

// --- List screens (Hub, Contacts, Find, Settings, ...): title, optional header and body, rows, hint ---

static int list_top(const radio_view_t *v, const ui_state_t *s, const ui_list_t *l, bool draw)
{
	int y = draw ? ui_draw_top(v, s, l->prefix, l->name) : ui_layout.strip_h +
		((l->prefix || l->name) && gfx_height() >= UI_TALL_PX ? ui_layout.small->h + 2 : 0);
	if (l->header != NULL) {
		if (draw) {
			char fit[48];
			gfx_text_fit(ui_layout.small, l->header, gfx_width(), fit, sizeof fit);
			gfx_text(ui_layout.small, 0, y, fit, ui_col.warn);
		}
		y += ui_layout.small->h;
	}
	return y;
}

static int list_bottom(const ui_state_t *s)
{
	return s == NULL || s->hints || s->toast ? ui_layout.hint_y : gfx_height();
}

// One line of word-wrapped text: copies into line what fits in max_w pixels (breaking at the last space, or inside a
// word longer than the line, never shortening), returns where the next line starts
static const char *wrap_line(const font_t *f, const char *t, int max_w, char *line, size_t cap)
{
#if CONFIG_LANG_ZH
	// A character at a time: a CJK character may end a line as well as a space, and the width is measured on whole
	// characters, so a line never holds half of one
	int n = 0, cut = 0;
	while (t[n] && t[n] != '\n') {
		int seq;
		uint32_t cp = gfx_utf8_next(t + n, &seq);
		if (n + seq > (int)cap - 1)
			break;
		memcpy(line + n, t + n, (size_t)seq);
		n += seq;
		line[n] = 0;
		if (gfx_text_width(f, line) > max_w) {
			n -= seq;
			line[n] = 0;
			break;
		}
		if (t[n - seq] == ' ' || cp > 0xFF)
			cut = n;
	}
	bool fits_all = t[n] == 0 || t[n] == '\n';
	if (!fits_all && cut > 0)
		n = cut;
	if (n == 0 && t[0] && t[0] != '\n') {
		int seq;
		gfx_utf8_next(t, &seq);		// narrower than one character: still move on
		n = seq < (int)cap ? seq : (int)cap - 1;
	}
	line[n] = 0;
	t += n;
	if (*t == '\n')
		t++;		// an empty line ("\n\n") stays one line
	else
		while (*t == ' ')
			t++;
	return t;
#else
	int n = 0, cut = 0;
	while (t[n] && t[n] != '\n' && n < (int)cap - 1) {
		line[n] = t[n];
		line[n + 1] = 0;
		if (gfx_text_width(f, line) > max_w)
			break;
		if (t[n] == ' ')
			cut = n;
		n++;
	}
	bool fits_all = t[n] == 0 || t[n] == '\n';
	if (!fits_all && cut > 0)
		n = cut;
	if (n == 0 && t[0] && t[0] != '\n')
		n = 1;		// narrower than one glyph: still move on
	line[n] = 0;
	t += n;
	if (*t == '\n')
		t++;		// an empty line ("\n\n") stays one line
	else
		while (*t == ' ')
			t++;
	return t;
#endif
}

// Word wrap into lines of the screen's width; draws them (when draw) and returns the y after the last line
static int wrap_text(const font_t *f, const char *t, int y, int y_end, bool draw, color_t c)
{
	char line[64];
	while (*t && y + f->h <= y_end) {
		const char *next = wrap_line(f, t, gfx_width(), line, sizeof line);
		if (*next && y + 2 * f->h > y_end)
			fit_end(f, t, gfx_width(), line, sizeof line);	// the last line that fits: never drop text silently
		t = next;
		if (draw)
			gfx_text(f, 0, y, line, c);
		y += f->h;
	}
	return y;
}

// The length of a text line's "Label:" (colon included) when the line starts with one: a colon within its first 20
// bytes followed by a space or the line's end. 0 when it has none. A CJK catalog ends its labels with the fullwidth
// colon (U+FF1A, three bytes of UTF-8), under the same rule
static size_t label_len(const char *t)
{
	for (size_t n = 0; n < 20 && t[n] != 0 && t[n] != '\n'; n++) {
		// byte by byte, so a line that ends early is never read past
		size_t c = t[n] == ':' ? 1 : (t[n] == '\xEF' && t[n + 1] == '\xBC' && t[n + 2] == '\x9A') ? 3 : 0;
		if (c != 0)
			return t[n + c] == ' ' || t[n + c] == '\n' || t[n + c] == 0 ? n + c : 0;
	}
	return 0;
}

int ui_draw_text_page(const radio_view_t *v, const ui_state_t *s, const char *title, const char *text,
	uint16_t *first, bool labels)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *f = L->tiny;
	int w = gfx_width();
	char line[64];
	gfx_clear(ui_col.bg);
	// No status strip while idle: the page gets the whole height. A call or a transmission brings it back (P2: the
	// TX / RX pill is never hidden)
	int y = v->state != RS_IDLE ? ui_draw_top(v, s, NULL, title) : 0;
	int y_end = list_bottom(s);
	int rows = (y_end - y) / f->h;
	if (rows < 1)
		rows = 1;
	int total = 0;
	for (const char *t = text; *t; total++)
		t = wrap_line(f, t, w, line, sizeof line);
	int max_first = total > rows ? total - rows : 0;
	if (*first > max_first)
		*first = (uint16_t)max_first;
	const char *t = text;
	for (int i = 0; *t; i++) {
		// a label only where a line of the text starts, never on a wrapped value's next line
		bool starts = t == text || t[-1] == '\n';
		size_t lab = starts && labels ? label_len(t) : 0;
		t = wrap_line(f, t, w, line, sizeof line);
		int r = i - *first;
		if (r < 0)
			continue;
		if (r >= rows)
			break;
		// "Label: value" shows the label dim, and so does a line that is only "Label:" (a list follows). The label is
		// found in the text, not the wrapped line: a wrap right after the colon drops the space
		size_t len = strlen(line);
		color_t dim = gfx_bpp() == 1 ? ui_col.fg : ui_col.dim;
		if (lab > 0 && lab < len) {
			char label[24];
			memcpy(label, line, lab);
			label[lab] = 0;
			int x = gfx_text(f, 0, y + r * f->h, label, dim);
			gfx_text(f, x, y + r * f->h, line + lab, ui_col.fg);
		} else if (lab > 0 && lab == len) {
			gfx_text(f, 0, y + r * f->h, line, dim);
		} else {
			gfx_text(f, 0, y + r * f->h, line, ui_col.fg);
		}
	}
	if (*first > 0)
		gfx_fill(w - 3, y, 3, 2, ui_col.dim);
	if (*first < max_first)
		gfx_fill(w - 3, y + rows * f->h - 2, 3, 2, ui_col.dim);
	ui_draw_banner(s);
	ui_draw_bottom(s, max_first > 0 ? TR(PAGE_HINT_MORE, "Up/Dn more  Back") : TR(HINT_BACK, "Back"));
	return max_first;
}

// s shortened at the end, at a word if one ends late enough, with an ellipsis: for a preview of longer text (a
// message), where the start is what matters
static void fit_end(const font_t *f, const char *s, int max_w, char *out, size_t len)
{
#if CONFIG_LANG_ZH
	// Chinese has no spaces to break at, and a character is not one byte: a line with a wide character is cut by whole
	// characters at the end; Latin text keeps the word cut below
	gfx_text_fit_end(f, s, max_w, out, len);
#else
	size_t n = strlen(s), fit = max_w <= 0 ? 0 : (size_t)(max_w / f->w);
	if (fit >= len)
		fit = len - 1;
	if (n <= fit) {
		memcpy(out, s, n + 1);
		return;
	}
	if (fit == 0) {
		out[0] = 0;
		return;
	}
	size_t keep = fit - 1;
	size_t cut = keep;
	while (cut > 0 && s[cut] != ' ')
		cut--;
	if (cut >= keep / 2)
		keep = cut;		// end at a word unless that throws away more than half
	while (keep > 0 && s[keep - 1] == ' ')
		keep--;
	memcpy(out, s, keep);
	out[keep] = GLYPH_ELLIPSIS[0];
	out[keep + 1] = 0;
#ifdef GFX_FIT_TRACE
	gfx_fit_trace(s, out);
#endif
#endif	// CONFIG_LANG_ZH
}

// A row's label (left) and value (right, may hold text alternates). The label says what the row is, so it is kept
// whole whenever it can be: the value gets the room that is left, as the longest of its alternates that fits (an
// alternate may be empty: the value is left out). Only a label too long even next to the shortest value is shortened:
// at the end for a preview, else from the middle (gfx_text_fit). Margins shrink to nothing before anything is cut
static void row_text(const font_t *f, int x, int y, int w, const char *label, const char *value, color_t fg,
	color_t vfg, bool preview)
{
	char lab[48], val[48];
	bool more = true;
	int gap = f->w / 2 + 1;
	int lw = gfx_text_width(f, label);
	int vw = 0;
	val[0] = 0;
	// The longest value alternate that fits next to the whole label (or the shortest one there is)
	for (int level = 0; value[0] && more; level++) {
		gfx_text_alt(value, level, val, sizeof val, &more);
		vw = gfx_text_width(f, val);
		if (x + lw + (vw ? gap + vw : 0) <= w)
			break;
	}
	int room = w - x - (vw ? vw + gap : 0);
	if (lw <= room) {
		gfx_text(f, x, y, label, fg);
	} else {
		if (preview && !strchr(label, TEXT_ALT_OPEN[0]))
			fit_end(f, label, room, lab, sizeof lab);
		else
			gfx_text_fit(f, label, room, lab, sizeof lab);
		gfx_text(f, x, y, lab, fg);
	}
	if (vw) {
		int right = x + (lw < room ? lw : room) + gap + vw < w ? 1 : 0;	// a pixel of margin if it is free
		gfx_text(f, w - vw - right, y, val, vfg);
	}
}

// Where a list's body ends: half the room below y (a message keeps its replies in view), all of it without rows
static int list_body_end(const ui_list_t *l, int y, int y_end)
{
	return l->count ? y + (y_end - y) / 2 + ui_layout.small->h : y_end;
}

bool ui_list_body_fits(const ui_state_t *s, const ui_list_t *l)
{
	const font_t *f = ui_layout.small;
	int y = list_top(NULL, NULL, l, false);
	int y_end = list_body_end(l, y, list_bottom(s));
	char line[64];
	// as wrap_text: a line that doesn't fit is where ui_draw_list shortens the text
	for (const char *t = l->body; t != NULL && *t; y += f->h) {
		if (y + f->h > y_end)
			return false;
		t = wrap_line(f, t, gfx_width(), line, sizeof line);
	}
	return true;
}

int ui_list_rows(const ui_list_t *l)
{
	int y = list_top(NULL, NULL, l, false);
	if (l->body != NULL)
		y = wrap_text(ui_layout.small, l->body, y, y + (ui_layout.hint_y - y) / 2 + ui_layout.small->h, false, 0) + 2;
	int n = (ui_layout.hint_y - y) / ui_layout.row_h;
	return n < 1 ? 1 : n;
}

void ui_draw_list(const radio_view_t *v, const ui_state_t *s, const ui_list_t *l)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *f = L->small;
	int w = gfx_width();
	gfx_clear(ui_col.bg);
	int y = list_top(v, s, l, true);
	int y_end = list_bottom(s);
	if (l->body != NULL) {
		y = wrap_text(f, l->body, y, list_body_end(l, y, y_end), true, ui_col.fg);
		if (l->count) {
			gfx_hline(0, y, w, ui_col.line);
			y += 2;
		}
	}
	int rows = (y_end - y) / L->row_h;
	if (rows < 1)
		rows = 1;
	uint16_t top = l->top != NULL ? *l->top : 0;
	if (l->focus < top)
		top = l->focus;
	if (l->focus >= top + rows)
		top = (uint16_t)(l->focus - rows + 1);
	if (top + rows > l->count)
		top = (uint16_t)(l->count > rows ? l->count - rows : 0);
	if (l->top != NULL)
		*l->top = top;
	if (l->count == 0 && l->empty != NULL)
		wrap_text(f, l->empty, y + 1, y_end, true, ui_col.dim);
	int pad = (L->row_h - f->h) / 2;
	for (int r = 0; r < rows && top + r < l->count; r++) {
		uint16_t i = (uint16_t)(top + r);
		ui_item_t it;
		it.label[0] = it.value[0] = 0;
		it.num = 0;
		it.flags = 0;
		l->item(i, &it);
		int ry = y + r * L->row_h;
		bool focus = i == l->focus && !(it.flags & UI_ITEM_INFO);
		color_t fg = (it.flags & UI_ITEM_DIM) ? ui_col.line : (it.flags & UI_ITEM_WARN) ? ui_col.warn : ui_col.fg;
		if (gfx_bpp() == 1)
			fg = ui_col.fg;
		if ((it.flags & UI_ITEM_INFO) && gfx_bpp() != 1)
			fg = ui_col.dim;
		color_t vfg = (it.flags & UI_ITEM_DIM) && gfx_bpp() != 1 ? ui_col.line : ui_col.dim;
		if (it.flags & UI_ITEM_TEMP)
			vfg = ui_col.warn;
		if (focus) {
			color_t bg = (it.flags & UI_ITEM_EDIT) ? ui_col.warn : ui_col.focus;
			gfx_fill(0, ry, w, L->row_h, bg);
			fg = gfx_bpp() == 1 ? ui_col.bg : (it.flags & UI_ITEM_EDIT) ? ui_col.pill_dark_fg : ui_col.focus_fg;
			vfg = fg;
		}
		int x = 1;
		if (gfx_bpp() == 1 && !focus)
			x = gfx_text(f, 0, ry + pad, " ", fg);
		if (it.num) {
			char n[3] = { it.num, ' ', 0 };
			x = gfx_text(f, x, ry + pad, n, focus ? fg : (gfx_bpp() == 1 ? fg : ui_col.dim));
		}
		char val[48];
		if (it.flags & UI_ITEM_EDIT) {
			sbuf_t b;
			sb_init(&b, val, sizeof val);
			sb_chr(&b, '<');
			sb_str(&b, it.value);
			sb_chr(&b, '>');
		} else {
			str_copy(val, sizeof val, it.value);
		}
		row_text(f, x, ry + pad, w, it.label, val, fg, vfg, (it.flags & UI_ITEM_PREVIEW) != 0);
	}
	// Scroll marks: more above / below
	if (top > 0)
		gfx_fill(w - 3, y, 3, 2, ui_col.dim);
	if (top + rows < l->count)
		gfx_fill(w - 3, y + rows * L->row_h - 2, 3, 2, ui_col.dim);
	ui_draw_banner(s);
	ui_draw_bottom(s, l->hint);
}

// Received emergency: the whole screen, a word label and the caller (P5: never color alone)
void ui_draw_emergency(const radio_view_t *v, const ui_state_t *s, uint32_t id, const char *name)
{
	const ui_layout_t *L = &ui_layout;
	int w = gfx_width();
	char buf[32];
	sbuf_t b;
	gfx_clear(gfx_bpp() == 1 ? ui_col.bg : ui_col.tx);
	color_t fg = gfx_bpp() == 1 ? ui_col.fg : ui_col.pill_fg;	// the words on the TX color, as on the TX pill
	int y = ui_draw_top(v, s, TR(TITLE_EMERGENCY, "Emergency"), NULL) + 2;
	const char *word = TR(EMERG_STATE_EMERGENCY, "EMERGENCY");
	const font_t *big = gfx_text_width(L->large, word) <= w ? L->large : L->medium;
	if (gfx_bpp() == 1) {
		gfx_fill(0, y, w, big->h, ui_col.fg);
		gfx_text(big, (w - gfx_text_width(big, word)) / 2, y, word, ui_col.bg);
	} else {
		gfx_text(big, (w - gfx_text_width(big, word)) / 2, y, word, fg);
	}
	y += big->h + 2;
	sb_init(&b, buf, sizeof buf);
	if (name != NULL && name[0])
		sb_str(&b, name);
	else
		sb_u32(&b, id, 1);
	char fit[40];
	gfx_text_fit(L->medium, buf, w, fit, sizeof fit);
	gfx_text(L->medium, (w - gfx_text_width(L->medium, fit)) / 2, y, fit, fg);
	y += L->medium->h;
	if (name != NULL && name[0] && y + L->small->h <= L->hint_y) {
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, "ID ");
		sb_u32(&b, id, 1);
		gfx_text(L->small, (w - gfx_text_width(L->small, buf)) / 2, y, buf, fg);
	}
	ui_draw_hint(s->toast != NULL ? s->toast : TR(EMERG_HINT, "OK acknowledge  Back hide"), s->toast != NULL);
}

// Under this pitch a segment is 2 px or less, too narrow for an outline to show hollow (on a one-color display a
// filled and an empty segment look the same): a solid bar instead
#define VOLUME_PITCH_MIN	4

// The volume step as RADIO_VOLUME_MAX segments in w px, filled up to step: the volume screen and the knob's bar. Where
// the segments would be too thin (a narrow screen), an outlined bar filled to step's share of it
static void volume_segments(int x, int y, int w, int h, int step)
{
	int pitch = w / RADIO_VOLUME_MAX, gap = pitch >= 6 ? 2 : 1;
	if (pitch < VOLUME_PITCH_MIN) {
		int fill = step <= 0 ? 0 : step >= RADIO_VOLUME_MAX ? w - 2 : (w - 2) * step / RADIO_VOLUME_MAX;
		gfx_rect(x, y, w, h, ui_col.line);
		if (fill > 0)
			gfx_fill(x + 1, y + 1, fill < 1 ? 1 : fill, h - 2, ui_col.fg);
		return;
	}
	x += (w - pitch * RADIO_VOLUME_MAX) / 2;
	for (int i = 0; i < RADIO_VOLUME_MAX; i++) {
		if (i < step)
			gfx_fill(x + i * pitch, y, pitch - gap, h, ui_col.fg);
		else
			gfx_rect(x + i * pitch, y, pitch - gap, h, ui_col.line);
	}
}

#if CONFIG_VOLUME_BAR
int ui_volume_bars_y(void)
{
	return gfx_height() - 2 * (ui_layout.tiny->h + 1);
}

// noinline: inlined into the frame code, its locals land in ui_task's deepest path, which has 8 bytes to spare on
// the boards with the tightest UI stack (make stack-check)
__attribute__((noinline)) void ui_draw_volume_bar(const ui_state_t *s, bool top)
{
	const ui_layout_t *L = &ui_layout;
	// Two knobs (s->volbar_b): two rows in the smallest font, so on the bottom they fit under the last line Home lays
	// out on every display class
	bool two = RFOUNDRY_VOLUME_B && s->volbar_b >= 0;
	const font_t *f = two ? L->tiny : L->small;
	int w = gfx_width(), pitch = f->h + 1;
	// Rows no screen lays its content in, so nothing is cut on any display class: the hint row (its keys and toasts
	// come back with it), or on a screen that fills the bottom (Quick's tiles, a list with hints off) the status strip
	int y = top ? 0 : two ? ui_volume_bars_y() + 1 : L->hint_y, y0 = top ? 0 : y - 1;
	int bh = top ? (two ? 2 * pitch : L->strip_h) : gfx_height() - y0;
	const char *label = TR(VOL_LABEL_SHORT, "Vol");
	int lw = gfx_text_width(f, label) + (two ? gfx_text_width(f, " A") : 0), nw = gfx_text_width(f, "16");
	gfx_fill(0, y0, w, bh, ui_col.bg);
	gfx_hline(0, top ? y0 + bh - 1 : y0, w, ui_col.line);
	for (int i = 0; i <= two; i++, y += pitch) {
		int step = i == 0 ? s->volbar : s->volbar_b;
		color_t c = ui_col.fg;
		if (two && i == s->volbar_side) {
			// The side the last turn moved, in the focus highlight (inverse video on a 1 bpp panel)
			gfx_fill(0, y, lw + 4, f->h, ui_col.focus);
			c = gfx_bpp() == 1 ? ui_col.bg : ui_col.focus_fg;
		}
		int x = gfx_text(f, 2, y, label, c);
		if (two)
			gfx_text(f, x, y, i == 0 ? " A" : " B", c);
		char num[4];
		sbuf_t b;
		sb_init(&b, num, sizeof num);
		sb_u32(&b, (uint32_t)step, 1);
		gfx_text(f, w - 2 - gfx_text_width(f, num), y, num, ui_col.fg);
		volume_segments(lw + 6, y + 1, w - lw - nw - 12, f->h - 2, step);
	}
}
#endif

// The volume screen: the step as a number (a word at 0) over a bar of RADIO_VOLUME_MAX segments.
// Large type, no scale to read
void ui_draw_volume(const radio_view_t *v, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	int w = gfx_width();
	char buf[16];
	sbuf_t b;
	gfx_clear(ui_col.bg);
	int y = ui_draw_top(v, s, TR(TITLE_VOLUME, "Volume"), NULL) + 4;
	sb_init(&b, buf, sizeof buf);
	if (s->volume == 0)
		sb_str(&b, TR(VOL_VALUE_MUTED, "Muted"));
	else
		sb_u32(&b, s->volume, 1);
	const font_t *big = L->large;
	if (gfx_text_width(big, buf) > w)
		big = L->medium;
	gfx_text(big, (w - gfx_text_width(big, buf)) / 2, y, buf, ui_col.fg);
	y += big->h + 6;
	volume_segments(4, y, w - 8, L->row_h > 10 ? L->row_h : 10, s->volume);
	ui_draw_bottom(s, TR(VOL_HINT, "Up Down change  OK done"));
}

// --- Hotspot ---
#if CONFIG_HOTSPOT
// The view's last call as the screen names it; false before the first
static bool hs_call_of(const hotspot_view_t *h, ui_hs_call_t *c)
{
	sbuf_t b;

	memset(c, 0, sizeof *c);
#if CONFIG_HOTSPOT_AIR
	if (h->air) {
		if (!h->air_call)
			return false;
		c->from_net = h->air_from_net;
		str_copy(c->src, sizeof c->src, h->air_src[0] != '\0' ? h->air_src : "?");
		sb_init(&b, c->dst, sizeof c->dst);
		if (h->air_dst[0] != '\0') {
			if (h->air_group)
				sb_str(&b, "TG ");	// as the DMR call
			sb_str(&b, h->air_dst);
		}
		return true;
	}
#endif
	if (h->src == 0)
		return false;
	c->from_net = h->from_net;
	sb_init(&b, c->src, sizeof c->src);
	sb_u32(&b, h->src, 1);
	sb_init(&b, c->dst, sizeof c->dst);
	if (h->group)
		sb_str(&b, "TG ");
	sb_u32(&b, h->dst, 1);
	return true;
}

static bool hs_same(const ui_hs_call_t *a, const ui_hs_call_t *b)
{
	return a->from_net == b->from_net && strcmp(a->src, b->src) == 0 && strcmp(a->dst, b->dst) == 0;
}

static uint32_t hs_hash(const ui_hs_call_t *c)
{
	uint32_t x = c->from_net ? 0x9E3779B9u : 2166136261u;
	for (const char *p = c->src; *p != '\0'; p++)
		x = (x ^ (uint8_t)*p) * 16777619u;
	x = (x ^ '>') * 16777619u;
	for (const char *p = c->dst; *p != '\0'; p++)
		x = (x ^ (uint8_t)*p) * 16777619u;
	return x;
}

void ui_hotspot_note(ui_hs_calls_t *c, const hotspot_view_t *h, uint32_t now_ms)
{
	ui_hs_call_t n;
	if (!hs_call_of(h, &n))
		return;
	n.ms = now_ms;
	bool on_air = h->transmitting || h->receiving;
#if CONFIG_HOTSPOT_AIR
	uint8_t side = h->air ? 1 : 0;
#else
	uint8_t side = 0;
#endif
	uint32_t id = hs_hash(&n);
	bool fresh = !c->seen_set[side] || c->seen[side] != id;
	if (!fresh && !on_air)
		return;		// the same last call, over: its age runs
	c->seen[side] = id;
	c->seen_set[side] = true;
	// A new call, or the same one still on the air: to the top, with the time
	uint8_t i = 0;
	while (i < c->n && !hs_same(&c->call[i], &n))
		i++;
	if (i == c->n) {
		if (c->n < UI_HS_CALLS)
			c->n++;
		i = (uint8_t)(c->n - 1u);	// the oldest goes when the list is full
	}
	memmove(&c->call[1], &c->call[0], (size_t)i * sizeof c->call[0]);
	c->call[0] = n;
}

// "Net JA1DST → CQCQCQ", then without the direction, then the caller alone (text alternates: the longest that fits).
// The Earlier rows leave the direction out, so their call signs line up
static void hs_call_text(sbuf_t *b, const ui_hs_call_t *c, bool dir_on)
{
	const char *dir = c->from_net ? TR(HOTSPOT_BODY_FROM_NET, "Net ") : "RF ";
	sb_str(b, TEXT_ALT_OPEN);
	for (int level = dir_on ? 0 : 1; level < 3; level++) {
		if (level > (dir_on ? 0 : 1))
			sb_str(b, TEXT_ALT_NEXT);
		if (level == 0)
			sb_str(b, dir);
		sb_str(b, c->src);
		if (level < 2 && c->dst[0] != '\0') {
			sb_str(b, " " GLYPH_ARROW " ");
			sb_str(b, c->dst);
		}
	}
	sb_str(b, TEXT_ALT_CLOSE);
}

void ui_draw_hotspot(const radio_view_t *v, const hotspot_view_t *h, const ui_hs_calls_t *c, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	int w = gfx_width();
	char buf[96], fit[48];
	sbuf_t b;
#if CONFIG_HOTSPOT_AIR
	bool air = h->air;	// a raw air mode holds the radio: its mode word, code and last call, nothing of DMR's
	const char *air_word = air ? h->air_name : NULL;
#else
	const bool air = false;
	const char *air_word = NULL;
#endif

	gfx_clear(ui_col.bg);
	// the strip's pill shows what the hotspot does
	int y = draw_top_as(v, h->transmitting ? RS_TX : h->receiving ? RS_RX : RS_IDLE, s,
		TR(TITLE_HOTSPOT, "Hotspot"), NULL, air_word, false) + 1;
	// COOLING: the transmit guard's cool-down (mmdvm-protocol.md 2.15): it still receives, but keys nothing
	const char *word = !h->running ? TR(HOTSPOT_STATE_STARTING, "STARTING") : h->transmitting ?
		TR(HOTSPOT_STATE_TX_NET, "TX NET") : h->cooling ? TR(HOTSPOT_STATE_COOLING, "COOLING") :
		h->receiving ? TR(HOTSPOT_STATE_RX_RF, "RX RF") : TR(HOTSPOT_STATE_READY, "READY");
	const font_t *big = gfx_text_width(L->large, word) <= w ? L->large : L->medium;
	gfx_text_fit(big, word, w, fit, sizeof fit);	// a translation too wide even for the medium font
	gfx_text(big, 0, y, fit, h->transmitting ? ui_col.tx : h->cooling ? ui_col.warn : h->receiving ? ui_col.rx : ui_col.fg);
	int word_w = gfx_text_width(big, fit);

	ui_hs_call_t now;
	bool have = hs_call_of(h, &now);
	const ui_hs_call_t *shown = NULL;
	for (uint8_t i = 0; have && i < c->n && shown == NULL; i++)
		if (hs_same(&c->call[i], &now))
			shown = &c->call[i];
	// How long ago the last call was heard, while nothing is on the air: on the state's row, right-aligned on its
	// baseline, where the state word leaves room ("12s ago", then "12s")
	if (shown != NULL && !h->transmitting && !h->receiving) {
		char age[24];
		sbuf_t a;
		sb_init(&a, age, sizeof age);
		sb_age(&a, s->now_ms - shown->ms);
		int room = w - word_w - L->small->w - 2;
		if (room >= gfx_text_width_min(L->small, age)) {
			gfx_text_fit(L->small, age, room, fit, sizeof fit);
			gfx_text(L->small, w - 2 - gfx_text_width(L->small, fit), y + big->ascent - L->small->ascent, fit,
				 ui_col.dim);
		}
	}
	y += big->h + 1;

	// Who: the line a glance looks for, so the larger font
	sb_init(&b, buf, sizeof buf);
	if (have)
		hs_call_text(&b, &now, true);
	else
		sb_str(&b, TR(HOTSPOT_EMPTY_NO_CALLS, "No calls yet"));
	y = call_line(L->medium, y, buf, have ? ui_col.fg : ui_col.dim) + 1;

	// Where and how: set by the host, so quieter. The frequency, then the code (or the mode word where there is none)
	// and the power the hotspot keys (the radio's own until the radio core has entered hotspot mode)
	char freq[2][28], tail[32];
	sbuf_t t;
	sb_init(&t, tail, sizeof tail);
	if (!air) {
		sb_str(&t, "CC");
		sb_u32(&t, h->cc, 1);
		sb_str(&t, "  ");
	}
#if CONFIG_HOTSPOT_AIR
	else if (h->air_call && (h->air_code_name != NULL)) {
		// The host never tells the modem the call's code (M17's CAN): this is the last call's, as heard
		sb_str(&t, h->air_code_name);
		sb_str(&t, " ");
		sb_u32(&t, h->air_code, 1);
		sb_str(&t, "  ");
	} else if (air_word != NULL) {
		// No code to show (before the first call, or a mode without one): the mode word, which the small
		// screens' title bar has no room for
		sb_str(&t, air_word);
		sb_str(&t, "  ");
	}
#endif
	sb_str(&t, ui_power_name(v->hotspot ? v->hs_power : v->power, h->tx_hz != 0 ? h->tx_hz : v->ch.tx_hz));
	for (int i = 0; i < 2; i++) {
		sb_init(&t, freq[i], sizeof freq[i]);
		if (h->rx_hz == 0) {
			sb_str(&t, TR(HOTSPOT_BODY_NO_FREQUENCY, "No frequency yet"));
		} else if (h->rx_hz == h->tx_hz) {
			sb_freq(&t, h->rx_hz);
			if (i == 0)
				sb_str(&t, " MHz");
		} else {
			if (i == 0)
				sb_str(&t, "RX ");
			sb_freq(&t, h->rx_hz);
			sb_str(&t, i == 0 ? " TX " : "/");
			sb_freq(&t, h->tx_hz);
		}
	}
	sb_init(&b, buf, sizeof buf);
	sb_str(&b, TEXT_ALT_OPEN);
	sb_str(&b, freq[0]);
	sb_str(&b, "  ");
	sb_str(&b, tail);
	sb_str(&b, TEXT_ALT_NEXT);
	sb_str(&b, freq[1]);
	sb_str(&b, " ");
	sb_str(&b, tail);
	sb_str(&b, TEXT_ALT_CLOSE);
	y = call_line(L->small, y, buf, ui_col.dim);

	// The calls before, newest first, as many as the screen holds below a heading
	uint8_t earlier = 0;
	for (uint8_t i = 0; i < c->n; i++)
		earlier += &c->call[i] != shown;
	int gap = 1 + L->small->h / 2;
	if (earlier > 0 && y + gap + 2 * L->small->h <= L->hint_y) {	// the heading and at least one row
		y += gap;
		y = call_line(L->small, y, TR(HOTSPOT_LABEL_EARLIER, "Earlier"), ui_col.dim);
		for (uint8_t i = 0; i < c->n && y + L->small->h <= L->hint_y; i++) {
			const ui_hs_call_t *e = &c->call[i];
			if (e == shown)
				continue;
			char age[16];
			sb_init(&t, age, sizeof age);
			sb_age_short(&t, s->now_ms - e->ms);	// the heading says these are past: "57s", "3m"
			int aw = gfx_text_width(L->small, age);
			gfx_text(L->small, w - 2 - aw, y, age, ui_col.dim);
			sb_init(&b, buf, sizeof buf);
			hs_call_text(&b, e, false);
			gfx_text_fit(L->small, buf, w - 2 - aw - L->small->w, fit, sizeof fit);
			gfx_text(L->small, 0, y, fit, ui_col.fg);
			y += L->small->h;
		}
	}
	ui_draw_hint(s->toast != NULL ? s->toast : TR(HOTSPOT_HINT_OK_STOPS, "OK stop hotspot"), s->toast != NULL);
}
#endif

const char *ui_channel_name(const radio_view_t *v)
{
#if CONFIG_SATELLITE_TLE
	// A session runs the channel as the satellite's FM for the pass: its name is what the screen is about, and a
	// channel named for another mode ("Club P25") read as that mode still running. Read once per satellite and
	// element set, not per draw
	static uint8_t index = 0xFFu;
	static uint32_t generation;
	static satellite_record_brief_t brief;
	if (v->sat_session) {
		uint32_t g = ui_svc_satellite_generation();
		if (index != v->sat_index || generation != g) {
			index = v->sat_index;
			generation = g;
			if (!ui_svc_satellite_summary(index, &brief))
				brief.name[0] = '\0';
			brief.name[SATELLITE_RECORD_BRIEF_NAME_MAX] = '\0';
		}
		if (brief.name[0] != '\0')
			return brief.name;
	}
#endif
	return v->ch.name;
}

// --- Quick settings (3x3 grid, positions match the keypad; a numbered list on 128x64) ---

uint8_t ui_quick_kind(int pos, const radio_view_t *v)
{
	// One layout across modes (ADR 009 3): tiles 1, 2, 4, 7 and 9 are the same everywhere (Timeslot for Squelch on
	// DMR), tile 3 is the mode's access code or setting, 5 the TX frequency, 6 the monitor (YSF: the voice mode), 8
	// whom PTT calls. Only tiles 2, 3, 6 and 8 differ: the rows by radio_mode_t
	static const uint8_t mode_tiles[][4] = {
		[RADIO_MODE_FM] = { QT_SQUELCH, QT_TONE, QT_MONITOR, QT_BANDWIDTH },
		[RADIO_MODE_DMR] = { QT_TIMESLOT, QT_CC, QT_HEAR_ALL, QT_TALK_TO },
		[RADIO_MODE_P25] = { QT_SQUELCH, QT_P25_NAC, QT_HEAR_ALL, QT_TALKGROUP },
		[RADIO_MODE_NXDN] = { QT_SQUELCH, QT_NXDN_RATE, QT_HEAR_ALL, QT_TALKGROUP },
		[RADIO_MODE_YSF] = { QT_SQUELCH, QT_YSF_ROOMS, QT_YSF_VOICE, QT_DGID },
		[RADIO_MODE_M17] = { QT_SQUELCH, QT_M17_CAN, QT_HEAR_ALL, QT_M17_TARGET },
		// D-STAR receives only and has no access code (dstar.md 9): FM's tiles, which say "FM only" there
		[RADIO_MODE_DSTAR] = { QT_SQUELCH, QT_TONE, QT_MONITOR, QT_BANDWIDTH },
	};
	static const uint8_t fixed[UI_QUICK_TILES] = {
		QT_POWER, 0, 0, QT_MODE, QT_SPLIT, 0, QT_SCAN, 0, QT_BRIGHTNESS,
	};
	static const int8_t col[UI_QUICK_TILES] = { -1, 0, 1, -1, -1, 2, -1, 3, -1 };
	if (pos < 0 || pos >= UI_QUICK_TILES)
		return QT_POWER;
	if (!v->vfo && pos == 3)
		return QT_TO_VFO;	// a channel's tile 4 copies it to the VFO; the VFO's stays Mode
	if (col[pos] < 0)
		return fixed[pos];
	uint8_t m = v->ch.mode < sizeof mode_tiles / sizeof mode_tiles[0] ? v->ch.mode : RADIO_MODE_FM;
	uint8_t kind = mode_tiles[m][col[pos]];
	if (kind == QT_HEAR_ALL && !radio_dmon_mode(&v->ch))
		kind = QT_MONITOR;	// no digital monitor here (trunked P25, M17 without DMR): the squelch latch
	return kind;
}

static bool feat(uint32_t f)
{
	return (ui_svc_features() & f) != 0;
}

bool ui_quick_tile(int tile, const radio_view_t *v, const ui_state_t *s, char *label, size_t label_len,
	char *value, size_t value_len)
{
	// The whole word, and an abbreviation of 6 characters at most for a tile (font.h alternates), so a tile's name
	// never runs into the next tile's digit in the label font. Written out (no macro): tools/i18n.py reads the marks
	static const tr_id_t names[] = {
		[QT_POWER] = TRN(QUICK_LABEL_POWER, TEXT_ALT_OPEN "Power" TEXT_ALT_NEXT "Pwr" TEXT_ALT_CLOSE),
		[QT_SQUELCH] = TRN(QUICK_LABEL_SQUELCH, TEXT_ALT_OPEN "Squelch" TEXT_ALT_NEXT "SQL" TEXT_ALT_CLOSE),
		[QT_TONE] = TRN(QUICK_LABEL_TONE, "Tone"), [QT_MODE] = TRN(LABEL_MODE, "Mode"),
		[QT_MONITOR] = TRN(QUICK_LABEL_MONITOR, TEXT_ALT_OPEN "Monitor" TEXT_ALT_NEXT "MON" TEXT_ALT_CLOSE),
		[QT_VOX] = TRX(WORD_VOX, "VOX"),
#if CONFIG_DUAL_WATCH
		// tile 7 is Dual watch; a zone scan is in Tools > Scan
		[QT_SCAN] = TRN(QUICK_LABEL_DUAL_WATCH, TEXT_ALT_OPEN "Dual watch" TEXT_ALT_NEXT "Dual" TEXT_ALT_CLOSE),
#else
		[QT_SCAN] = TRN(WORD_SCAN, "Scan"),
#endif
		[QT_BANDWIDTH] = TRN(QUICK_LABEL_WIDTH, "Width"), [QT_BRIGHTNESS] = TRN(QUICK_LABEL_BRIGHT, "Bright"),
		[QT_TIMESLOT] = TRN(QUICK_LABEL_TIMESLOT, TEXT_ALT_OPEN "Timeslot" TEXT_ALT_NEXT "Slot" TEXT_ALT_CLOSE),
		[QT_CC] = TRN(QUICK_LABEL_COLOR, "Color"),
		[QT_HEAR_ALL] = TRN(QUICK_LABEL_DMON, TEXT_ALT_OPEN "Digital monitor"
			TEXT_ALT_NEXT "DMon" TEXT_ALT_CLOSE),
		[QT_PRIVACY] = TRN(QUICK_LABEL_PRIVACY, TEXT_ALT_OPEN "Privacy" TEXT_ALT_NEXT "Priv" TEXT_ALT_CLOSE),
		[QT_TALK_TO] = TRN(QUICK_LABEL_TALK_TO, TEXT_ALT_OPEN "Talk to" TEXT_ALT_NEXT "Talk" TEXT_ALT_CLOSE),
		[QT_TO_VFO] = TRN(QUICK_LABEL_COPY_TO_VFO, TEXT_ALT_OPEN "Copy to VFO"
			TEXT_ALT_NEXT "To VFO" TEXT_ALT_CLOSE),
		[QT_SPLIT] = TRN(QUICK_LABEL_TX_FREQ, TEXT_ALT_OPEN "TX freq" TEXT_ALT_NEXT "TXFreq" TEXT_ALT_CLOSE),
		[QT_YSF_ROOMS] = TRN(QUICK_LABEL_ROOMS, "Rooms"),
		[QT_DGID] = TRX(QUICK_LABEL_DGID, "DG-ID"),
		[QT_NXDN_RATE] = TRN(CHAN_LABEL_RATE, "Rate"),
		[QT_YSF_VOICE] = TRN(QUICK_LABEL_VOICE, "Voice"),
		[QT_P25_NAC] = TRX(CHAN_LABEL_NAC, "NAC"),
		[QT_M17_CAN] = TRN(CHAN_LABEL_CAN, "CAN"),
		[QT_TALKGROUP] = TRN(QUICK_LABEL_TALKGROUP, TEXT_ALT_OPEN "Talkgroup" TEXT_ALT_NEXT "TG" TEXT_ALT_CLOSE),
		[QT_M17_TARGET] = TRN(QUICK_LABEL_TARGET, "Target"),
	};
	uint8_t kind = ui_quick_kind(tile, v);
	bool editing = s->quick_edit && s->quick_focus == tile;
	sbuf_t b;
	sb_init(&b, label, label_len);
	sb_chr(&b, (char)('1' + tile));
	sb_str(&b, tr(names[kind]));
	sb_init(&b, value, value_len);
	switch (kind) {
	case QT_POWER:
		if (v->temp & RADIO_TEMP_POWER)
			sb_str(&b, GLYPH_DOT);
		sb_str(&b, ui_power_name(v->power, v->ch.tx_hz));
		return true;
	case QT_SQUELCH:
		if (v->temp & RADIO_TEMP_SQUELCH)
			sb_str(&b, GLYPH_DOT);
		sb_u32(&b, v->sq_force != RADIO_SAT_SQUELCH_NONE ? v->sq_force : v->squelch, 1);
		if (v->sq_wait)
			sb_str(&b, GLYPH_UP);	// until AOS
		return true;
	case QT_TONE: {
		if (!CONFIG_SUBTONE)
			return false;
		if (editing && s->tone_target != RADIO_TONE_BOTH) {
			sbuf_t lb;
			sb_init(&lb, label, label_len);
			sb_chr(&lb, (char)('1' + tile));
			sb_str(&lb, s->tone_target == RADIO_TONE_TX ? TR(QUICK_LABEL_TONE_TX, "Tone TX") :
				TR(QUICK_LABEL_TONE_RX, "Tone RX"));
		}
		if (!editing && (v->temp & (RADIO_TEMP_TX_TONE | RADIO_TEMP_RX_TONE)))
			sb_str(&b, GLYPH_DOT);
		const subtone_t *t = &v->ch.tx_tone;
		bool same = v->ch.tx_tone.type == v->ch.rx_tone.type &&
			(v->ch.tx_tone.type == TONE_NONE || v->ch.tx_tone.value == v->ch.rx_tone.value);
		if (editing) {
			t = &s->tone_edit;
		} else if (!same && v->ch.tx_tone.type != TONE_NONE) {
			sb_chr(&b, 'T');	// TX only, or TX and RX differ: the TX tone, marked
		} else if (!same) {
			sb_chr(&b, 'R');
			t = &v->ch.rx_tone;
		}
		if (t->type == TONE_NONE)
			sb_str(&b, TR(VALUE_NONE, "None"));
		else
			sb_tone(&b, t);
		return v->ch.mode == RADIO_MODE_FM;
	}
	case QT_MODE:
		sb_str(&b, mode_word(v));	// what it is, as every other tile
		// Only in the VFO (a channel's tile 4 is QT_TO_VFO), in a build with both VFO kinds; it keeps the mode like
		// its other settings
		return feat(UI_FEAT_MODE) && v->vfo && CONFIG_VFO_FM && CONFIG_VFO_DMR;
	case QT_TO_VFO:
		sb_str(&b, TR(QUICK_VALUE_COPY, "Copy"));
		return CONFIG_VFO_FM || CONFIG_VFO_DMR;	// a channel the VFO can't hold is refused on the press, with the reason
	case QT_SPLIT:
		if (editing && s->entry_len > 0) {
			sb_str(&b, "TX");	// the typed frequency is too wide for a tile: the hint row has it whole
		} else if (v->sat_session) {
			// The uplink itself, under "TX freq" (u128), to the kHz: its 10 Hz digits don't fit a tile, and Home's
			// talk line has them
			sb_freq(&b, (v->ch.tx_hz + 500u) / 1000u * 1000u);
		} else {
			sb_split(&b, v->ch.rx_hz, v->ch.tx_hz);
		}
		return v->vfo && (CONFIG_VFO_FM || CONFIG_VFO_DMR);
	case QT_MONITOR:
		sb_str(&b, v->monitor ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		return feat(UI_FEAT_MONITOR_LATCH);
	case QT_VOX:
		sb_str(&b, v->vox_on ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		return feat(UI_FEAT_VOX) && v->ch.mode == RADIO_MODE_FM;
	case QT_SCAN:
#if CONFIG_DUAL_WATCH
		sb_str(&b, s->dual.on ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
#else
		sb_str(&b, s->scanning ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
#endif
		return feat(UI_FEAT_SCAN);
	case QT_BANDWIDTH:
		if (v->temp & RADIO_TEMP_BW)
			sb_str(&b, GLYPH_DOT);
		sb_str(&b, v->ch.bw == RADIO_BW_25K ? "25k" : "12.5k");
		return v->ch.mode == RADIO_MODE_FM;
	case QT_BRIGHTNESS:
		sb_u32(&b, s->brightness, 1);
		sb_chr(&b, '%');
		return true;
	case QT_YSF_ROOMS:
		sb_str(&b, TR(QUICK_VALUE_OPEN, "Open"));
		return CONFIG_YSF;
#if CONFIG_YSF
	case QT_DGID:
		sb_u32(&b, editing ? s->dgid_edit : v->ysf.tx_dgid, 2);
		return true;
	case QT_YSF_VOICE:
		// The mode in force (a channel's quick one included); dimmed in a build that sends only DN
		sb_str(&b, v->ysf.voice == YSF_CP_VOICE_VW ? "VW" : v->ysf.voice == YSF_CP_VOICE_VD1 ? "V/D 1" : "DN");
		return CONFIG_YSF_VW;
#endif
#if CONFIG_NXDN
	case QT_NXDN_RATE:
		// The rate in force; a stored NXDN channel's own is shown dimmed (OK says to set it in the channel)
		sb_str(&b, (v->nxdn.flags & RADIO_NXDN_9600) != 0 ? "9600" : "4800");
		return ui_nxdn_on_settings(v);
#endif
#if CONFIG_P25
	case QT_P25_NAC:
		// The NAC sent, also while digital monitor hears every NAC (ADR 009 3.5). The editor keeps its three hex
		// digits in Home's entry digits (free while quick settings are open), the one under the cursor bracketed
		if (editing) {
			for (uint8_t i = 0; i < 3; i++) {
				if (i == s->entry_len)
					sb_chr(&b, '[');
				sb_chr(&b, s->entry_digits[i]);
				if (i == s->entry_len)
					sb_chr(&b, ']');
			}
		} else {
			ui_sb_nac(&b, v->p25.tx_nac);
		}
		return ui_p25_on_settings(v);
#endif
#if CONFIG_NXDN || CONFIG_P25
	case QT_TALKGROUP: {
		// Whom PTT calls in NXDN or P25: the radio default's target, or a stored channel's own, dimmed
		uint32_t talk = 0;
		bool unit = false, live = false, ran_only = false;
#if CONFIG_NXDN
		if (v->ch.mode == RADIO_MODE_NXDN) {
			ran_only = ui_nxdn_ran_only(v);
			talk = v->nxdn.talk;
			unit = (v->nxdn.flags & RADIO_NXDN_TALK_UNIT) != 0;
			live = ui_nxdn_on_settings(v);
		}
#endif
#if CONFIG_P25
		if (v->ch.mode == RADIO_MODE_P25) {
			talk = v->p25.talk;
			unit = (v->p25.flags & RADIO_P25_TALK_UNIT) != 0;
			live = ui_p25_on_settings(v);
		}
#endif
		if (ran_only)
			sb_str(&b, TR(VALUE_RAN_ONLY, "RAN only"));
		else if (!unit && talk == 0xFFFFu)
			sb_str(&b, TR(QUICK_VALUE_ALL, "All"));
		else
			sb_u32(&b, talk, 1);
		return live && CONFIG_DMR;	// the picker lists the DMR contacts
	}
#endif
#if CONFIG_M17
	case QT_M17_CAN: {
		// The radio default's CAN where it runs, else the stored channel's, dimmed (ADR 009 3.6)
		bool live = ui_m17_on_settings(v);
		sb_u32(&b, editing ? s->cc_edit : live ? (uint32_t)ui_svc_setting_get(UI_SET_M17_CAN) : v->m17.run_can, 1);
		return live;
	}
	case QT_M17_TARGET: {
		char d[M17_CP_DEST_LEN + 1];
		bool live = ui_m17_on_settings(v);
		if (live)
			ui_svc_m17_dest(d);
		else
			str_copy(d, sizeof d, v->m17.run_dst);
		sb_str(&b, d[0] != '\0' ? d : "@ALL");	// BROADCAST, as the M17 address names it
		return live;
	}
#endif
#if CONFIG_DMR
	case QT_TIMESLOT:
		sb_str(&b, "TS");
		sb_u32(&b, v->dmr.ts ? v->dmr.ts : v->ch.timeslot, 1);
		return feat(UI_FEAT_TIMESLOT);
	case QT_CC:
		sb_str(&b, "CC");
		sb_u32(&b, editing ? s->cc_edit : v->dmr.active ? v->dmr.cc : v->ch.color_code, 1);
		return feat(UI_FEAT_COLOR_CODE);
	case QT_HEAR_ALL:
		sb_str(&b, s->hear_all ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		return feat(UI_FEAT_HEAR_ALL);
	case QT_PRIVACY:
		sb_str(&b, s->privacy ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		return feat(UI_FEAT_PRIVACY) && CONFIG_DMR_PRIVACY;
	case QT_TALK_TO:
		if (v->dmr.target_private)
			sb_u32(&b, v->dmr.target_id, 1);
		else if (v->dmr.target_id == 0xFFFFFFu)
			sb_str(&b, TR(QUICK_VALUE_ALL, "All"));
		else
			sb_u32(&b, v->dmr.target_id, 1);
		return true;
#endif
	default:
		return false;
	}
}

static uint16_t quick_list_focus;
static const radio_view_t *quick_v;
static const ui_state_t *quick_s;

static void quick_list_item(uint16_t i, ui_item_t *it)
{
	char label[24];
	bool ok = ui_quick_tile(i, quick_v, quick_s, label, sizeof label, it->value, sizeof it->value);
	it->num = label[0];
	str_copy(it->label, sizeof it->label, label + 1);	// the whole word: a list row has room for it
	if (!ok)
		it->flags |= UI_ITEM_DIM;
	if (quick_s->quick_edit && quick_s->quick_focus == i)
		it->flags |= UI_ITEM_EDIT;
}

// The hint while the TX freq tile edits: what Up / Down and the digits do, or the TX frequency typed so far, whole
// (blanks for the digits to come); NULL when that tile isn't editing
static const char *quick_split_hint(const radio_view_t *v, const ui_state_t *s, char *buf, size_t len)
{
	if (!s->quick_edit || ui_quick_kind(s->quick_focus, v) != QT_SPLIT)
		return NULL;
	if (s->entry_len == 0)
		return TR(QUICK_HINT_SPLIT, TEXT_ALT_OPEN "Up/Dn: +/- offset  Type: TX freq"
			TEXT_ALT_NEXT "Up/Dn +/- offset  0-9 TX freq"
			TEXT_ALT_NEXT "Up/Dn offset  0-9 TX freq" TEXT_ALT_NEXT "Up/Dn +/-  0-9 TX freq" TEXT_ALT_CLOSE);
	sbuf_t b;
	sb_init(&b, buf, len);
	sb_str(&b, "TX ");
	for (uint8_t i = 0; i < UI_ENTRY_MAX; i++) {
		if (i == UI_ENTRY_MHZ)
			sb_chr(&b, '.');
		sb_chr(&b, i < s->entry_len ? s->entry_digits[i] : '_');
	}
	sb_str(&b, TR(QUICK_HINT_OK_SETS, "  OK sets"));
	return buf;
}

// 128x64: a numbered list with the same numbers (wireframe 128x64). The list and the tiles each have their own
// frame, so the list's deep draw doesn't sit on the tiles' (the ui task's stack is tight)
static void __attribute__((noinline)) draw_quick_list(const radio_view_t *v, const ui_state_t *s)
{
	static uint16_t top;
	char hint[24];
	const char *split_hint = quick_split_hint(v, s, hint, sizeof hint);
	quick_v = v;
	quick_s = s;
	quick_list_focus = s->quick_focus;
	ui_list_t l = { TR(QUICK_TITLE, "Quick"), v->vfo ? "VFO" : ui_channel_name(v), NULL, NULL, UI_QUICK_TILES,
		quick_list_focus, &top,
			quick_list_item, NULL, split_hint != NULL ? split_hint :
				TR(QUICK_HINT, "1-9 change  Hold OK save") };
	ui_draw_list(v, s, &l);
}

#if MENU_GRID_ICONS
// A quick tile's icon, MENU_ICON_COUNT for none
static uint8_t quick_icon(uint8_t kind)
{
	static const uint8_t icon[] = {
		[QT_POWER] = MENU_ICON_Q_POWER,
		[QT_SQUELCH] = MENU_ICON_Q_SQUELCH,
		[QT_TONE] = MENU_ICON_Q_TONE,
		[QT_MODE] = MENU_ICON_Q_MODE,
		[QT_MONITOR] = MENU_ICON_Q_MONITOR,
		[QT_VOX] = MENU_ICON_TALK,
		[QT_BANDWIDTH] = MENU_ICON_Q_WIDTH,
		[QT_BRIGHTNESS] = MENU_ICON_DISPLAY,
		[QT_TIMESLOT] = MENU_ICON_Q_TIMESLOT,
		[QT_CC] = MENU_ICON_Q_COLOR,
		[QT_HEAR_ALL] = MENU_ICON_Q_DMON,
		[QT_PRIVACY] = MENU_ICON_PRIVACY,
		[QT_TALK_TO] = MENU_ICON_Q_TALK_TO,
		[QT_TO_VFO] = MENU_ICON_Q_TO_VFO,
		[QT_SPLIT] = MENU_ICON_Q_SPLIT,
		[QT_YSF_ROOMS] = MENU_ICON_ROOMS,
		[QT_DGID] = MENU_ICON_Q_GROUP,
		[QT_NXDN_RATE] = MENU_ICON_Q_RATE,
		[QT_YSF_VOICE] = MENU_ICON_Q_VOICE,
		[QT_P25_NAC] = MENU_ICON_Q_CODE,
		[QT_M17_CAN] = MENU_ICON_Q_CODE,
		[QT_TALKGROUP] = MENU_ICON_Q_GROUP,
		[QT_M17_TARGET] = MENU_ICON_Q_TALK_TO,
		[QT_SCAN] = CONFIG_DUAL_WATCH ? MENU_ICON_Q_DUAL : MENU_ICON_SCAN,
	};
	return kind < sizeof icon ? icon[kind] : MENU_ICON_COUNT;
}

// A quick tile's value in a color that says how it stands: on, off, or changed for now
static color_t quick_value_color(uint8_t kind, const radio_view_t *v, const ui_state_t *s)
{
	bool on;
	switch (kind) {
	case QT_POWER: return v->temp & RADIO_TEMP_POWER ? ui_color_temp() : ui_col.fg;
	case QT_SQUELCH: return v->temp & RADIO_TEMP_SQUELCH ? ui_color_temp() : ui_col.fg;
	case QT_TONE: return v->temp & (RADIO_TEMP_TX_TONE | RADIO_TEMP_RX_TONE) ? ui_color_temp() : ui_col.fg;
	case QT_BANDWIDTH: return v->temp & RADIO_TEMP_BW ? ui_color_temp() : ui_col.fg;
	case QT_TIMESLOT: return v->temp & RADIO_TEMP_TS ? ui_color_temp() : ui_col.fg;
	case QT_CC: return v->temp & RADIO_TEMP_CC ? ui_color_temp() : ui_col.fg;
	case QT_MODE: return v->temp & RADIO_TEMP_MODE ? ui_color_temp() : ui_col.fg;
	case QT_MONITOR: on = v->monitor; break;
	case QT_VOX: on = v->vox_on; break;
#if CONFIG_DUAL_WATCH
	case QT_SCAN: on = s->dual.on; break;
#else
	case QT_SCAN: on = s->scanning; break;
#endif
	case QT_HEAR_ALL: on = s->hear_all; break;
	case QT_PRIVACY: on = s->privacy; break;
	case QT_SPLIT: on = v->ch.rx_hz != v->ch.tx_hz; break;
	default: return ui_col.fg;
	}
	return on ? ui_color_on() : ui_col.dim;
}
#endif

static void __attribute__((noinline)) draw_quick_tiles(const radio_view_t *v, const ui_state_t *s)
{
	const ui_layout_t *L = &ui_layout;
	int w = gfx_width(), h = gfx_height();
	const char *name = v->vfo ? "VFO" : ui_channel_name(v);
	char label[24];	// a tile's label, and the hint's text after the tiles (one buffer: the ui task's stack is tight)
	const char *split_hint = quick_split_hint(v, s, label, sizeof label);

	gfx_clear(ui_col.bg);
#if MENU_GRID_ICONS
	ui_icon_colors_first();
#endif
	// Title row keeps the state pill (P2)
	int top = ui_draw_top(v, s, TR(QUICK_TITLE, "Quick"), name);
	int bottom = h;
	if (s->toast != NULL || split_hint != NULL || h >= UI_TALL_PX)
		bottom = L->hint_y;
	int gh = bottom - top;
	const font_t *lf = L->small;
	const font_t *vf = L->medium;
	if (gh / 3 < lf->h + vf->h + 2)
		vf = lf;
	if (gh / 3 < lf->h + vf->h)
		lf = L->tiny;
	for (int i = 0; i < UI_QUICK_TILES; i++) {
		int cx = i % 3, cy = i / 3;
		int x0 = w * cx / 3, x1 = w * (cx + 1) / 3 - (cx == 2 ? 1 : 0);
		int y0 = top + gh * cy / 3, y1 = top + gh * (cy + 1) / 3 - (cy == 2 ? 1 : 0);
		char value[12], fit[12];	// label: "5" and the name's alternates
		bool ok = ui_quick_tile(i, v, s, label, sizeof label, value, sizeof value);
		bool focus = i == s->quick_focus;
		color_t fg = ok ? ui_col.fg : ui_col.line, bg = ui_col.bg;
		if (gfx_bpp() == 1 && !ok)
			fg = ui_col.fg;
		if (focus) {
			bg = s->quick_edit ? ui_col.warn : ui_col.focus;
			fg = gfx_bpp() == 1 ? ui_col.bg : s->quick_edit ? ui_col.pill_dark_fg : ui_col.focus_fg;
			gfx_fill(x0 + 1, y0 + 1, x1 - x0 - 1, y1 - y0 - 1, bg);
		}
		color_t vc = fg;
#if MENU_GRID_ICONS
		uint8_t kind = ui_quick_kind(i, v);
		bool room = UI_QUICK_ICONS && y1 - y0 >= lf->h + UI_ICON_PX + vf->h + 8;
		if (ok && !focus && gfx_bpp() != 1)
			vc = quick_value_color(kind, v, s);
		if (room && quick_icon(kind) != MENU_ICON_COUNT)
			ui_icon_draw(quick_icon(kind), x0 + (x1 - x0 + 1 - UI_ICON_PX) / 2, y0 + lf->h + 5,
				     ok && !focus ? ui_icon_color(quick_icon(kind)) : fg, ok && !focus);
#endif
		gfx_rect(x0, y0, x1 - x0 + 1, y1 - y0 + 1, ui_col.line);
		gfx_clip(x0 + 1, y0 + 1, x1 - x0 - 1, y1 - y0 - 1);
		// The key's digit, half a character, then the name (it ends before the next tile's digit)
		char key[2] = { label[0], 0 };
		int nx = gfx_text(lf, x0 + 2, y0 + 1, key, fg) + lf->w / 2;
		gfx_text_fit(lf, label + 1, x1 - nx - (cx < 2 ? lf->w / 2 : 1), fit, sizeof fit);	// a gap before the next tile
		gfx_text(lf, nx, y0 + 1, fit, focus ? fg : ok ? ui_col.dim : fg);
		if (focus && s->quick_edit) {
			// Editing: arrows around the value say Up/Dn changes it
			sbuf_t vb;
			char tmp[16];
			sb_init(&vb, tmp, sizeof tmp);
			sb_chr(&vb, '<');
			sb_str(&vb, value);
			sb_chr(&vb, '>');
			memcpy(value, tmp, sizeof value - 1);
			value[sizeof value - 1] = 0;
		}
		const font_t *tf = vf;	// a value too wide for the tile ("<D023N>") drops to the label font
		if (gfx_text_width(tf, value) > x1 - x0 - 3)
			tf = lf;
		gfx_text_fit(tf, value, x1 - x0 - 3, fit, sizeof fit);
		int vx = x0 + (x1 - x0 + 1 - gfx_text_width(tf, fit)) / 2;
		int vy = y0 + 1 + lf->h + (y1 - y0 - 1 - lf->h - tf->h) / 2;
#if MENU_GRID_ICONS
		if (room)
			vy = y1 - tf->h - 2;	// under the icon, on every tile alike
#endif
		gfx_text(tf, vx, vy, fit, vc);
		gfx_clip_off();
	}
	ui_draw_banner(s);
	if (s->toast != NULL)
		ui_draw_hint(s->toast, true);
	else if (split_hint != NULL)
		ui_draw_hint(quick_split_hint(v, s, label, sizeof label), false);	// the tiles used label
	else if (h >= UI_TALL_PX)
		ui_draw_hint(TR(QUICK_HINT_ALL_SETTINGS, "0 All settings  Hold OK save"), false);
}

void ui_draw_quick(const radio_view_t *v, const ui_state_t *s)
{
	if (gfx_width() < 150)
		draw_quick_list(v, s);
	else
		draw_quick_tiles(v, s);
}

#if CONFIG_DIAG
static uint8_t diag_lines_per_page;

uint8_t ui_diag_next_page(uint8_t first_line)
{
	char buf[40];
	uint8_t next = (uint8_t)(first_line + (diag_lines_per_page ? diag_lines_per_page : 1));
	if (board.diag_line == NULL || !board.diag_line(next, buf, sizeof buf))
		return 0;
	return next;
}

void ui_draw_diag(const radio_view_t *v, uint32_t keys, int32_t enc_total, uint8_t first_line)
{
	const ui_layout_t *L = &ui_layout;
	const font_t *f = L->tiny != NULL ? L->tiny : L->small;	// small print: as many lines as fit
	char buf[40];
	sbuf_t b;
	int y = 0;

	gfx_clear(ui_col.bg);
	gfx_text(f, 0, y, TR(TITLE_DIAGNOSTICS, "Diagnostics"), ui_col.warn);
	y += f->h;
	// On every page, at most two lines: a translation may be longer than one
	if (board_variant_mismatch())
		y = wrap_text(f, TR(DIAG_VARIANT_MISMATCH, "This firmware may be for another version of this radio"), y,
			y + 2 * f->h, true, ui_col.warn);

	sb_init(&b, buf, sizeof buf);
	sb_str(&b, "keys ");
	for (int i = 5; i >= 0; i--)
		sb_chr(&b, "0123456789ABCDEF"[(keys >> (4 * i)) & 0xF]);
	sb_str(&b, " enc ");
	if (enc_total < 0) {
		sb_chr(&b, '-');
		enc_total = -enc_total;
	}
	sb_u32(&b, (uint32_t)enc_total, 1);
	gfx_text(f, 0, y, buf, ui_col.fg);
	y += f->h;

	sb_init(&b, buf, sizeof buf);
	sb_str(&b, "rx ");
	if (v->rssi_dbm < 0) {
		sb_chr(&b, '-');
		sb_u32(&b, (uint32_t)-v->rssi_dbm, 1);
	} else {
		sb_u32(&b, (uint32_t)v->rssi_dbm, 1);
	}
	sb_str(&b, "dBm nz ");
	sb_u32(&b, v->noise, 1);
	sb_str(&b, v->state == RS_RX ? " open" : v->state == RS_TX ? " TX" : " closed");
	if (v->ch.rx_tone.type != TONE_NONE)
		sb_str(&b, v->tone_ok ? " tone" : " -tone");
	gfx_text(f, 0, y, buf, ui_col.fg);
	y += f->h;

	// The measured voltage to a tenth of a volt (lyra XE1POC's fork, CREDITS.md): the battery with its percentage, or the
	// DC input of a radio without one; no line on a radio that measures neither
	board_volts_t volts = board_volts();
	uint16_t mv = volts == BOARD_VOLTS_BATTERY ? v->battery_mv : v->supply_mv;
	if (volts != BOARD_VOLTS_NONE && mv != 0) {
		sb_init(&b, buf, sizeof buf);
		sb_str(&b, volts == BOARD_VOLTS_BATTERY ? "batt " : "supply ");
		uint32_t dv = (mv + 50u) / 100u;
		sb_u32(&b, dv / 10u, 1);
		sb_chr(&b, '.');
		sb_u32(&b, dv % 10u, 1);
		sb_str(&b, " V");
		if (volts == BOARD_VOLTS_BATTERY && v->battery_pct != 0) {
			sb_chr(&b, ' ');
			sb_u32(&b, v->battery_pct, 1);
			sb_chr(&b, '%');
		}
		gfx_text(f, 0, y, buf, ui_col.fg);
		y += f->h;
	}

	diag_lines_per_page = 0;
	for (uint8_t i = first_line; board.diag_line != NULL && y + f->h <= gfx_height() - f->h; i++) {
		diag_lines_per_page++;
		if (!board.diag_line(i, buf, sizeof buf))
			break;
		gfx_text(f, 0, y, buf, ui_col.dim);
		y += f->h;
	}
	char named[32];
	gfx_text(f, 0, gfx_height() - f->h, key_names(TR(DIAG_HINT, "* more  Back"), named, sizeof named, true),
		ui_col.idle);
}
#endif
