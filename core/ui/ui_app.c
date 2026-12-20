// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// The UI's behavior (docs/ux/information-architecture.md, docs/spec/ui.md): the navigation stack, the keys with
// one meaning everywhere (P3), Home, quick settings, banners and interruptions, key lock, Recent. No RTOS: ui.c
// runs it in the UI task and the host simulator runs it on a PC.
//
// Global keys, before any screen sees them:
// - long BACK: Home, from anywhere (P4). Long QUICK: lock / unlock the keys. Long CONTEXT: the talk target picker.
//   A mobile with no key lock (board.no_key_lock) is the intended exception: its held QUICK is Quick and its held
//   CONTEXT off a DMR channel is Context, so a hand mic with Down and Up on * and # keeps both (ui.md, the key rule)
// - PTT and MONITOR go to the radio core from the input layer; the UI only keeps the focused row's talk target
//   current (ui_svc_focus_target) so a PTT press on a focused talkgroup or contact talks to it once.
// - TALK_TARGET: the talk target picker. EMERGENCY (held): start / cancel emergency.
// - CONTEXT while a banner is up: open what the banner is about.
// Boards without a QUICK key get long SELECT = QUICK on Home; without CONTEXT, the Hub starts with "Last caller"
// (information-architecture.md 7.5).
#include <string.h>
#include "board.h"
#include "ui_app.h"
#include "ui_grid.h"
#include "ui_nav.h"
#include "ui_svc.h"
#include "input/keyassign.h"
#include "ui_svc_aprs.h"
#include "ui_screens.h"		// ui_layout_init: a line of Chinese needs a taller font
#include "fmt.h"
#if CONFIG_VOICE_PROMPTS
#include "voice/voice_text.h"
#endif
#include "i18n.h"
#include "input/input.h"
#include "radio/scan.h"
#include "radio/tones.h"
#include "config.h"
#include "codeplug/codeplug_modes.h"	// CODEPLUG_KIND_NONE
#if CONFIG_HOTSPOT || (CONFIG_USB_NETWORK && CONFIG_HOSTLINK)
#include "hostlink/hostlink.h"
#endif
#if CONFIG_HOTSPOT
#include "hotspot/hotspot.h"
#endif

#define UI_STACK_MAX		6
#define TOAST_MS		1800
#define VOLUME_MS		3000	// the volume screen closes this long after the last key, the knob's bar after its last turn
#define ENTRY_TIMEOUT_MS	10000
#define BANNER_MS		8000
#define REFRESH_MS		1000
#define REFRESH_FAST_MS		250
#define UI_EVENTS		4
#define UI_FILTER_MAX		128
#define UI_FILTER_KEYS		10

// Critical section around the event queue (ui.c: the RTOS's; the simulator: nothing)
void ui_crit_enter(void);
void ui_crit_exit(void);

ui_state_t ui_st;
ui_target_t ui_target;
static const radio_view_t *view;
static const radio_view_t view_none;	// until the first tick (const: flash, not RAM)
#if CONFIG_DUAL_WATCH
static const radio_view_t *radio_view;	// the radio's view as the last tick had it (the UI task refreshes it in place)
#endif
// A discard question must not replace the pending editor even at the normal depth limit.
static ui_frame_t stack[UI_STACK_MAX + CONFIG_CHANNEL_EDIT];
static uint8_t sp;			// stack[sp] is on screen; stack[0] is Home
static uint32_t toast_until, entry_last, last_refresh, now;
#if CONFIG_VOLUME_BAR
static uint32_t volbar_until;
static int8_t knob_seen;		// the knob's last level (percent) the UI saw, -1 = none yet: no bar for the first
static int8_t knob_b_seen;		// the same for a second knob (side B's, radio_view_t.volume_b)
#endif
static bool dirty = true;
#if defined(MD9600_REVERSE_SCAN_KEYS) && CONFIG_SCAN
// The input engine sends repeats after a long press, but no release event for ordinary keys. Keep repeats
// consumed until the next short press of that same arrow, even if the scan stops while the key is held.
static uint8_t scan_long_keys;
#endif
static uint32_t draws;
static bool has_quick_key, has_context_key;
// Long QUICK or long Back unlocks the keys. A radio with neither (side keys only) is never locked by auto lock: only a
// side key set to key lock could unlock it
static bool has_unlock_key;
static int16_t knob_last = -1;	// the volume knob's position last seen, -1 = none since start-up
static char home_hint[32];
#if CONFIG_HOME_KEYS
static bool home_keys;		// Home's number keys run functions
#endif

// Quick settings on Home from a long OK: a radio without a QUICK key (a side key set to Quick menu changes nothing
// there), or one where no key's press opens them on Home any more, its QUICK keys given other functions there
// (Settings > Keys, board.home_keys; ui.md 3.1). A second QUICK key (a mic's) or a key set to Quick menu counts
static bool quick_on_long_ok(void)
{
	return !has_quick_key || !ui_svc_key_press_sends(ACT_QUICK);
}

// The Context actions on Home from a CONTEXT home key's hold: its press has a function there (Settings > Keys,
// board.home_keys; ui.md 3.1), its hold is still Default, and no other key's press is Context there. With the hold set
// too, Home has no Context key
bool ui_context_on_hold(void)
{
	return ui_svc_home_key_moves(ACT_CONTEXT, false) && !ui_svc_home_key_moves(ACT_CONTEXT, true) &&
	       !ui_svc_key_press_sends(ACT_CONTEXT);
}

// The hint's keys part, in the language in use: the quick settings key, or holding OK when no key opens them on Home
static const char *home_hint_keys(void)
{
	return !quick_on_long_ok() ? TR(HOME_HINT_MENU_QUICK, "OK Menu  * Quick") :
		TR(HOME_HINT_MENU_HOLD_QUICK, "OK Menu  Hold OK Quick");
}
#if CONFIG_HOTSPOT
static bool hs_diag;	// hotspot mode: the diagnostics page instead of the Hotspot screen
#endif
static uint32_t emerg_id;
static uint32_t last_key_ms;		// the last key press (auto lock)
#if CONFIG_VOICE_PROMPTS
static bool say_moved;			// a key since the last tick: say_screen looks at what it changed
static void say_screen(void);
static void say_target(const char *words, const char *name);
#endif
static bool lock_armed;			// last_key_ms holds a time (from the first tick)
static uint32_t last_use_ms;		// the last key press or call (auto power off)
static bool off_warned;			// the "switching off in 1 min" banner is up for this idle spell
static bool ptt_held;			// the PTT key is down (its DOWN came, its UP not yet)
static bool power_off_due;		// auto power off: the housekeeping task switches off (ui_app_power_off_due)
static bool batt_warned;		// the low battery banner was shown at this level (cleared 3 % above it)
static uint32_t batt_warned_ms;
#if CONFIG_DMR
static uint64_t hear_all_key;		// the channel hear all by default last latched on (mode, zone, channel)
static bool hear_all_scanned;		// hear all by default was asked for in this zone scan
static uint64_t hear_all_dual[2];	// dual watch: the channel each side (A, B) latched on in this watch, as hear_all_key
#endif
static char emerg_name[CODEPLUG_NAME_LEN + 1];

// --- small helpers ---

const radio_view_t *ui_view(void) { return view; }
ui_frame_t *ui_frame(void) { return &stack[sp]; }
uint8_t ui_depth(void) { return sp; }
void ui_dirty(void) { dirty = true; }
static void update_focus_target(void);
static void power_key(void);
void ui_focus_changed(void) { update_focus_target(); }

void ui_toast(const char *text)
{
	ui_st.toast = text;
	toast_until = now + TOAST_MS;
	dirty = true;
}

bool ui_has_action(uint8_t action)
{
	for (int i = 0; i < board.keymap_len; i++)
		if (board.keymap[i].short_action == action || board.keymap[i].long_action == action)
			return true;
	return false;
}

static void entry_cancel(void)
{
	ui_st.entry = false;
	ui_st.entry_len = 0;
	ui_st.entry_digits[0] = 0;
	dirty = true;
}

// Lock or unlock the keys; PTT goes with them when Settings > Key lock > PTT when locked is off
static void set_locked(bool locked)
{
	ui_st.locked = locked;
	if (locked) {
		ui_st.quick_edit = false;
		entry_cancel();
	}
	ui_svc_ptt_block(locked && !ui_st.ptt_locked);
	ui_svc_dtmf_block(locked);
	ui_svc_volume_hold(locked && ui_st.knob_lock);
	dirty = true;
}

// The talk target the radio uses if PTT is pressed now with this screen's focus
static void update_focus_target(void)
{
	const ui_scr_def_t *d = ui_scr[stack[sp].scr];
	ui_target_t t;
	if (d->target != NULL && d->count != NULL && stack[sp].focus < d->count() && d->target(stack[sp].focus, &t))
		ui_svc_focus_target(t.id, !t.group);
	else
		ui_svc_focus_target(0, false);
}

#if CONFIG_BACKLIGHT_TEST || CONFIG_SATELLITE_TLE || CONFIG_P25_PARROT || CONFIG_TONE_SEARCH || CONFIG_MODE_SEARCH || CONFIG_MIC_TEST
// Screens from the top down to stack level `from` leave the stack: each runs its leave hook (the backlight tests give
// the light back)
static void left(uint8_t from)
{
	for (uint8_t i = sp; i >= from && i > 0; i--) {
		if (ui_scr[stack[i].scr]->leave != NULL)
			ui_scr[stack[i].scr]->leave();
	}
}
#else
#define left(from)	((void)0)
#endif
#if CONFIG_BACKLIGHT_TEST
#define ON_BL_TEST()	(stack[sp].scr == SCR_BL_TEST)
#else
#define ON_BL_TEST()	false
#endif

void ui_push(uint8_t scr, uint16_t arg)
{
	if (sp + 1 >= UI_STACK_MAX
#if CONFIG_CHANNEL_EDIT
	    && !(scr == SCR_DISCARD && sp == UI_STACK_MAX - 1)
#endif
	) {
		left(UI_STACK_MAX - 1);
		sp = UI_STACK_MAX - 2;	// never deeper than the stack: the oldest levels stay, the newest is replaced
	}
	sp++;
	stack[sp].scr = scr;
	stack[sp].arg = arg;
	stack[sp].focus = 0;
	stack[sp].top = 0;
	ui_st.toast = NULL;
	if (ui_scr[scr]->flags & SF_FILTER) {
		ui_filter_reset();
	}
	if (ui_scr[scr]->enter != NULL)
		ui_scr[scr]->enter();	// may focus a row (the current zone in Channels)
	// Else the first row that is available, or failing that the first that can be focused: a dimmed row is still
	// reachable to explain itself, a text row never is
	const ui_scr_def_t *d = ui_scr[scr];
	if ((d->flags & SF_LIST) && d->count != NULL && d->item != NULL && stack[sp].focus == 0) {
		uint16_t n = d->count();
		uint16_t dim = n;
		while (stack[sp].focus < n) {
			ui_item_t it;
			it.flags = 0;
			it.label[0] = it.value[0] = 0;
			it.num = 0;
			d->item(stack[sp].focus, &it);
			if (!(it.flags & (UI_ITEM_INFO | UI_ITEM_DIM)))
				break;
			if (!(it.flags & UI_ITEM_INFO) && dim == n)
				dim = stack[sp].focus;
			stack[sp].focus++;
		}
		if (stack[sp].focus >= n)
			stack[sp].focus = dim < n ? dim : 0;
	}
	update_focus_target();
	dirty = true;
}

// The foreign codeplug question leaves the stack unanswered (BACK, Home): the write it holds is dropped. After an
// answer it fails harmlessly (nothing held, or the answer's job is pending)
static void cp_question_gone(uint8_t from)
{
	for (uint8_t i = from; i <= sp; i++) {
		if (stack[i].scr == SCR_CP_FOREIGN && ui_svc_codeplug_answer(UI_CP_CANCEL))
			ui_toast(TR(CPLUG_TOAST_NOT_SAVED, "Not saved"));
	}
}

void ui_pop(void)
{
	cp_question_gone(sp);
	left(sp);
	if (sp > 0)
		sp--;
	if (ui_scr[stack[sp].scr]->flags & SF_FILTER)
		ui_filter_rebuild();
#if CONFIG_ZONE_EDIT
	ui_menus_resume();
#endif
	ui_st.quick_edit = false;
	update_focus_target();
	dirty = true;
}

void ui_go_home(void)
{
	cp_question_gone(1);
	left(1);
	sp = 0;
	ui_st.quick_edit = false;
	entry_cancel();
	update_focus_target();
	dirty = true;
}

#if CONFIG_SATELLITE_TLE
// A key set to Satellite (KEYFN_SATELLITE, docs/spec/ui.md 3.1). Tracking runs only while the live screen is on the
// stack (satellite.md 5), so while it is there the key goes back down to it instead of opening a second one, whose Back
// would stop the session. Else Tools > Satellite's pass list. On a satellite screen the key goes Home, as Back would
// end there
static void satellite_key(void)
{
	if (stack[sp].scr == SCR_SATELLITE || stack[sp].scr == SCR_SATELLITE_PASSES) {
		ui_go_home();
		return;
	}
	for (uint8_t i = sp; i > 0; i--) {
		if (stack[i].scr == SCR_SATELLITE) {
			while (sp > i)
				ui_pop();
			return;
		}
	}
	ui_push(SCR_SATELLITE_PASSES, 0);
}
#endif

// --- filtered lists (SF_FILTER): the rows whose label matches the T9 keys typed ---

// With keys typed the list is the first UI_FILTER_MAX matches. With none it is every row, so a long list (1024
// contacts) scrolls to its end without the RAM for its index: the first UI_FILTER_MAX - 2 rows are in filter_idx, and
// in a longer list its last two slots are a cursor, row WALK_I at raw row WALK_RAW, moved by stepping raw rows.
// Scrolling and drawing move it a few rows at a time; a jump from the top to the end steps through every raw row once,
// as typing a key does. RAM is short (no static of its own), and the list's screen is the one on top (only it calls
// this)
static uint16_t filter_idx[UI_FILTER_MAX];
static uint16_t filter_n;		// the rows in the list
#define WALK_I		filter_idx[UI_FILTER_MAX - 2]	// past UI_FILTER_MAX: the cursor's row
#define WALK_RAW	filter_idx[UI_FILTER_MAX - 1]	// and its raw row
static char filter_keys[UI_FILTER_KEYS + 1];

uint16_t ui_filter_count(void) { return filter_n; }
const char *ui_filter_text(void) { return filter_keys; }

uint16_t ui_filter_raw(uint16_t i)
{
	if (i >= filter_n)
		return 0;
	if (filter_n <= UI_FILTER_MAX || i < UI_FILTER_MAX - 2u)
		return filter_idx[i];
	const ui_scr_def_t *d = ui_scr[stack[sp].scr];
	const ui_filter_def_t *f = d->filter;
	if (!(d->flags & SF_FILTER) || f == NULL)
		return 0;
	uint16_t n = f->raw_count();
	uint16_t raw = WALK_RAW;
	char label[40];
	while (WALK_I != i) {	// never below UI_FILTER_MAX - 2, one under where the cursor started
		bool up = i > WALK_I;
		do {
			if (up ? raw + 1u >= n : raw == 0)
				return 0;	// the rows changed under the list: the next rebuild puts it right
			raw = up ? (uint16_t)(raw + 1u) : (uint16_t)(raw - 1u);
		} while (f->raw_used != NULL ? !f->raw_used(raw) : !f->raw_label(raw, label, sizeof label));
		WALK_RAW = raw;
		WALK_I = up ? (uint16_t)(WALK_I + 1u) : (uint16_t)(WALK_I - 1u);
	}
	return raw;
}

static bool filter_row(uint16_t raw, const char *label, void *ctx)
{
	(void)ctx;
	if (label == NULL || (filter_keys[0] != 0 && !ui_t9_match(label, filter_keys)))
		return true;
	if (filter_n < UI_FILTER_MAX)
		filter_idx[filter_n] = raw;
	filter_n++;
	return filter_keys[0] == 0 || filter_n < UI_FILTER_MAX;	// typed: the first matches
}

// A row at a time, for a list without raw_each. Its own frame: the label stays off the stack of raw_each's pass
static void __attribute__((noinline)) filter_rows(const ui_filter_def_t *f)
{
	uint16_t n = f->raw_count();
	char label[40];
	for (uint16_t i = 0; i < n; i++) {
		if (!filter_row(i, f->raw_label(i, label, sizeof label) ? label : NULL, NULL))
			break;
	}
}

void ui_filter_rebuild(void)
{
	const ui_filter_def_t *f = ui_scr[stack[sp].scr]->filter;
	filter_n = 0;
	if (f == NULL)
		return;
	if (f->raw_each != NULL)
		f->raw_each(filter_row, NULL, filter_keys[0] != 0);
	else
		filter_rows(f);
	if (filter_n > UI_FILTER_MAX)
		WALK_I = UI_FILTER_MAX - 1u;	// the cursor starts on that row, its raw row already in WALK_RAW
}

void ui_filter_reset(void)
{
	filter_keys[0] = 0;
	ui_filter_rebuild();
}

static void filter_type(char key)
{
	size_t n = strlen(filter_keys);
	if (key == 0) {
		if (n > 0)
			filter_keys[n - 1] = 0;
	} else if (n < UI_FILTER_KEYS) {
		filter_keys[n] = key;
		filter_keys[n + 1] = 0;
	}
	ui_filter_rebuild();
	stack[sp].focus = 0;
	stack[sp].top = 0;
	update_focus_target();
	dirty = true;
}

// --- Recent: every call heard and made, newest first ---

static ui_recent_t recent[UI_RECENT_MAX];
static uint8_t recent_n;
#if CONFIG_DMR
static uint32_t recent_seen_ms;
static bool recent_tx;
#if CONFIG_YSF
static bool recent_ysf_in;	// the YSF call heard now is in the list
#endif
#endif

uint8_t ui_recent_count(void) { return recent_n; }
const ui_recent_t *ui_recent_get(uint8_t i) { return i < recent_n ? &recent[i] : NULL; }

#if CONFIG_DMR
static void recent_add(const ui_recent_t *r)
{
	// The same station and destination again: move it to the top instead of repeating it
	uint8_t i;
	for (i = 0; i < recent_n; i++)
		if (recent[i].src == r->src && recent[i].dst == r->dst && recent[i].out == r->out &&
		    ui_recent_ysf(&recent[i]) == ui_recent_ysf(r) && (!ui_recent_ysf(r) || strcmp(recent[i].name, r->name) == 0))
			break;
	if (i == recent_n && recent_n < UI_RECENT_MAX)
		recent_n++;
	if (i >= recent_n)
		i = recent_n - 1;
	memmove(&recent[1], &recent[0], i * sizeof recent[0]);
	recent[0] = *r;
	dirty = true;
}
#endif

void ui_recent_target(const ui_recent_t *r, ui_target_t *t)
{
	memset(t, 0, sizeof *t);
	if (r->out) {
		t->id = r->dst;
		t->group = r->group;
	} else {
		t->id = r->src;
		t->group = false;
		t->heard_tg = r->group ? r->dst : 0;
	}
	strcpy(t->name, r->name);
	t->saved = t->name[0] != 0;
}

#if CONFIG_DMR
// The caller's position (ETSI GPS Info) stays with its Recent entry; a later call without one keeps the last
static void recent_gps(ui_recent_t *r, const radio_dmr_call_t *c)
{
	if (!c->gps_valid || !c->gps_range)
		return;
	r->gps_range = true;
	r->gps_dist_m = c->gps_dist_m;
	r->gps_bearing = c->gps_bearing;
}

static void recent_update(const radio_view_t *v)
{
	const radio_dmr_view_t *d = &v->dmr;
	if (d->last_ms != 0 && d->last_ms != recent_seen_ms && d->last.src != 0 && d->last.src != d->own_id) {
		bool fresh = recent_n == 0 || recent[0].src != d->last.src || recent[0].dst != d->last.dst || recent[0].out;
		recent_seen_ms = d->last_ms;
		if (fresh) {
			ui_recent_t r;
			memset(&r, 0, sizeof r);
			r.src = d->last.src;
			r.dst = d->last.dst;
			r.group = d->last.group;
			r.to_us = d->last.to_us;
			r.ms = d->last_ms;
			strcpy(r.name, d->last.src_name);
			recent_gps(&r, &d->last);
			recent_add(&r);
		} else {
			recent[0].ms = d->last_ms;
			recent_gps(&recent[0], &d->last);
		}
	}
#if CONFIG_YSF
	// A YSF call: in once its callsign is known (from the header, or later from the DCH), then kept fresh
	const radio_ysf_view_t *y = &v->ysf;
	if ((y->flags & RADIO_YSF_RX) && y->src[0]) {
		char own[RADIO_YSF_CALL_LEN + 1];

		if (!recent_ysf_in)
			ui_svc_ysf_callsign(own);	// our own call coming back (a hotspot's echo) stays out, as DMR's own ID
		if (!recent_ysf_in && strcmp(own, y->src) == 0) {
			recent_ysf_in = true;
		} else if (!recent_ysf_in) {
			ui_recent_t r;
			memset(&r, 0, sizeof r);
			r.ysf = true;
			r.dgid = y->dgid;
			r.ms = now;
			str_copy(r.name, sizeof r.name, y->src);
			recent_add(&r);
			recent_ysf_in = true;
			str_copy(ui_st.ysf_last, sizeof ui_st.ysf_last, y->src);
			ui_st.ysf_last_dgid = y->dgid;
			ui_st.ysf_last_ms = now;
		} else if (recent_n && recent[0].ysf && strcmp(recent[0].name, y->src) == 0) {
			recent[0].ms = now;
			ui_st.ysf_last_ms = now;
		}
	} else if (!(y->flags & RADIO_YSF_RX)) {
		recent_ysf_in = false;
	}
#endif
	bool tx = v->state == RS_TX && d->active;
	if (tx && !recent_tx && d->target_id != 0) {
		ui_recent_t r;
		memset(&r, 0, sizeof r);
		r.src = d->own_id;
		r.dst = d->target_id;
		r.group = !d->target_private;
		r.out = true;
		r.ms = now;
		strcpy(r.name, d->target_name);
		recent_add(&r);
	}
	recent_tx = tx;
}
#endif

bool ui_contact_name(uint32_t id, bool group, char *out)
{
	out[0] = 0;
#if CONFIG_DMR
	contact_t c;
	if (codeplug_contact_find(id, group, &c)) {
		strcpy(out, c.name);
		return true;
	}
#else
	(void)id;
	(void)group;
#endif
	return false;
}

void ui_sb_target(char *buf, size_t len, const ui_target_t *t)
{
	sbuf_t b;
	sb_init(&b, buf, len);
	if (t->id == 0xFFFFFFu) {
		sb_str(&b, TR(VALUE_ALL_CALL, "All call"));
		return;
	}
	if (t->group) {
		sb_str(&b, "TG ");
		sb_u32(&b, t->id, 1);
		if (t->name[0]) {
			sb_chr(&b, ' ');
			sb_str(&b, t->name);
		}
	} else if (t->name[0]) {
		sb_str(&b, t->name);
	} else {
		sb_u32(&b, t->id, 1);
	}
}

void ui_sb_age(char *buf, size_t len, uint32_t ms)
{
	sbuf_t b;
	sb_init(&b, buf, len);
	sb_age(&b, ms);
}

// --- talking to a target ---

#if CONFIG_NXDN
// Why NXDN can't call t now, NULL if it can: a stored NXDN channel calls its own record's target, and NXDN has no call
// to 0 or past 65519
static const char *nxdn_talk_refused(const ui_target_t *t)
{
	uint16_t dst;
	if (ui_nxdn_stored_channel(view))
		return TR(TALK_TOAST_NXDN_SET_IN_CHANNEL, "NXDN: set in the channel");
	if (ui_nxdn_on_settings(view) && !ui_nxdn_talk_id(t->id, &dst))
		return TR(CHAN_TOAST_NXDN_ID_MAX, "NXDN IDs go up to 65519");
	return NULL;
}
#endif
#if CONFIG_P25
// The same for P25 (ADR 009 3.7): a talk group 1 to 65535, a unit 1 to 16777214
static const char *p25_talk_refused(const ui_target_t *t)
{
	uint32_t dst;
	if (ui_p25_stored_channel(view))
		return TR(TALK_TOAST_P25_SET_IN_CHANNEL, "P25: set in the channel");
	if (ui_p25_on_settings(view) && !ui_p25_talk_id(t->id, !t->group, &dst))
		return t->group ? TR(TALK_TOAST_P25_TG_MAX, "P25 talkgroups go up to 65535") :
			TR(TALK_TOAST_P25_UNIT_MAX, "P25 unit IDs go up to 16777214");
	return NULL;
}
#endif

void ui_talk(const ui_target_t *t, bool permanent)
{
	static char msg[48];
	char name[32];
#if CONFIG_NXDN
	const char *why = nxdn_talk_refused(t);
	if (why != NULL) {
		ui_toast(why);
		return;
	}
	if (ui_nxdn_on_settings(view) && !t->group)
		permanent = false;	// the NXDN radio default holds a talk group: a unit is a call for now
#endif
#if CONFIG_P25
	const char *why25 = p25_talk_refused(t);
	if (why25 != NULL) {
		ui_toast(why25);
		return;
	}
	if (ui_p25_on_settings(view) && !t->group)
		permanent = false;	// as NXDN: a unit is a call for now
#endif
	ui_sb_target(name, sizeof name, t);
	if (permanent && !ui_svc_talk_to(t->id, !t->group, UI_TALK_PERMANENT)) {
		// No codeplug writer yet: use it for now and say so
		if (ui_svc_talk_to(t->id, !t->group, UI_TALK_TEMPORARY)) {
			ui_go_home();
			ui_toast(TR(TALK_TOAST_FOR_NOW_ONLY, "For now only: save it in qdmr"));
#if CONFIG_VOICE_PROMPTS
			say_target(TR(TALK_TOAST_TALKING_TO, "Talking to "), name);
#endif
		} else {
			ui_toast(TR(WHY_TALK_TARGET_NOT_IN_BUILD, "Talk target: not in this build"));
		}
		return;
	}
	if (!permanent && !ui_svc_talk_to(t->id, !t->group, UI_TALK_TEMPORARY)) {
		ui_toast(TR(WHY_TALK_TARGET_NOT_IN_BUILD, "Talk target: not in this build"));
		return;
	}
	ui_go_home();
	sbuf_t b;
	sb_init(&b, msg, sizeof msg);
	const char *words = permanent ? TR(TALK_TOAST_DEFAULT_NOW, "Default now: ") : TR(TALK_TOAST_TALKING_TO, "Talking to ");
	sb_str(&b, words);
	sb_str(&b, name);
	ui_toast(msg);
#if CONFIG_VOICE_PROMPTS
	say_target(words, name);
#endif
}

void ui_open_actions(const ui_target_t *t)
{
	ui_target = *t;
	ui_push(SCR_ACTIONS, 0);
}

// The station Home's CONTEXT acts on: the current caller, else the last one heard
static bool caller_target(ui_target_t *t)
{
#if CONFIG_DMR
	const radio_dmr_view_t *d = &view->dmr;
	if (view->state == RS_RX && d->active && d->state != RDMR_IDLE && d->call.src != 0) {
		memset(t, 0, sizeof *t);
		t->id = d->call.src;
		t->heard_tg = d->call.group ? d->call.dst : 0;
		strcpy(t->name, d->call.src_name);
		t->saved = t->name[0] != 0;
		return true;
	}
#endif
	for (uint8_t i = 0; i < recent_n; i++) {
		if (!recent[i].out && !ui_recent_ysf(&recent[i])) {
			ui_recent_target(&recent[i], t);
			return true;
		}
	}
	return false;
}

static void open_caller_actions(void)
{
	ui_target_t t;
	if (caller_target(&t))
		ui_open_actions(&t);
	else
		ui_toast(TR(EMPTY_NO_CALLS_HEARD, "No calls heard yet"));
}

void ui_open_caller_actions(void)
{
	open_caller_actions();
}

// --- banners and events ---

static ui_event_t events[UI_EVENTS];
static volatile uint8_t ev_head, ev_tail;
static bool wake_req;		// a banner or the emergency screen came up: ui_app_take_wake

bool ui_notify(const ui_event_t *ev)
{
	bool ok = false;
	ui_crit_enter();
	uint8_t next = (uint8_t)((ev_head + 1u) % UI_EVENTS);
	if (next != ev_tail) {
		events[ev_head] = *ev;
		ev_head = next;
		ok = true;
	}
	ui_crit_exit();
	return ok;
}

// Where station() last put a name: the banner's title breaks there, not at a word that a name or a translation may
// also hold (" de " in Spanish)
static const char *name_mark;

static void banner(uint8_t kind, bool warn, uint32_t id, const char *title, const char *text)
{
	ui_banner_t *b = &ui_st.banner;
	uintptr_t at = (uintptr_t)name_mark - (uintptr_t)title;
	b->name_at = name_mark != NULL && at < strlen(title) ? (uint8_t)at : 0;
	name_mark = NULL;
	b->kind = kind;
	b->warn = warn;
	b->id = id;
	b->hold = kind == UI_BANNER_ZONE_OFFER;	// the offer is the user's to answer, not to miss
	b->until_ms = now + BANNER_MS;
	strncpy(b->title, title, sizeof b->title - 1);
	b->title[sizeof b->title - 1] = 0;
	strncpy(b->text, text != NULL ? text : "", sizeof b->text - 1);
	b->text[sizeof b->text - 1] = 0;
	ui_st.toast = NULL;	// the banner has the news now ("Checking Joe..." is answered)
	dirty = true;
	wake_req = true;
}

bool ui_app_take_wake(void)
{
	bool w = wake_req;
	wake_req = false;
	return w;
}

static void station(sbuf_t *b, const ui_event_t *ev)
{
	name_mark = b->p;
	if (ev->name[0])
		sb_str(b, ev->name);
	else if (!ui_sb_gw_caller(b, ev->id))
		sb_u32(b, ev->id, 1);
}

// The alerts that reach the user anyway (a banner, a screen, maybe a tone) also vibrate when Settings > Sound > Vibrate
// is on; on a radio without a motor the request does nothing
static void vibrate(uint8_t vibe)
{
	if (ui_st.vibrate)
		ui_svc_vibrate(vibe);
}

// The banner shows two lines of the message: more than the event carries, from the inbox. The message's copy sits
// in a frame of its own, off handle_event's, which is under the screens an event pushes
__attribute__((noinline)) static uint16_t banner_message(const ui_event_t *ev, const char *title)
{
	ui_msg_t m;
	uint16_t id = ui_svc_msg_get(ev->index, &m);	// the inbox ID: the banner's message, wherever newer ones put it
	banner(UI_BANNER_MESSAGE, false, ev->id, title, id ? m.text : ev->text);
	return id;
}

// Out of line, so its locals stay off ui_app_tick's frame and the screens it pushes
__attribute__((noinline)) static void handle_event(const ui_event_t *ev)
{
	char title[UI_BANNER_TEXT];
	sbuf_t b;
	sb_init(&b, title, sizeof title);
	name_mark = NULL;	// a mark from an earlier event would point into this same buffer
	switch (ev->kind) {
	case UI_EV_MESSAGE:
		sb_str(&b, TR(MSG_BANNER_FROM, "Message from "));
		station(&b, ev);
		ui_st.banner.msg = banner_message(ev, title);
		if (ui_st.message_tone)
			ui_svc_beep(UI_BEEP_MESSAGE);
		vibrate(UI_VIBE_MESSAGE);
		break;
	case UI_EV_MESSAGE_SENT:
		if (ev->ok) {
			sb_str(&b, ev->index == 1 ? TR(BANNER_SENT_TO, "Sent to ") :
				TR(MSG_BANNER_DELIVERED_TO, "Delivered to "));
			station(&b, ev);
			banner(UI_BANNER_RESULT, false, ev->id, title, NULL);
		} else if (ev->index == 2) {
			char why[UI_BANNER_TEXT];
			sb_str(&b, TR(SHARE_BANNER_NOT_SENT_TO, "Not sent to "));
			station(&b, ev);
			banner(UI_BANNER_RESULT, true, ev->id, title,
				ui_deny_text(view, TXDENY_DATA_ENCRYPTED, why, sizeof why));
		} else {
			sb_str(&b, TR(BANNER_NO_ANSWER_FROM, "No answer from "));
			station(&b, ev);
			banner(UI_BANNER_RESULT, true, ev->id, title,
				TR(MSG_BANNER_NOT_DELIVERED, "Not delivered: send again"));
		}
		break;
	case UI_EV_CALL_ALERT:
		sb_str(&b, TR(ALERT_BANNER_FROM, "Call alert from "));
		station(&b, ev);
		banner(UI_BANNER_CALL_ALERT, false, ev->id, title, TR(HINT_PTT_REPLIES, "PTT replies"));
		ui_svc_beep(UI_BEEP_CALL_ALERT);	// always: a page that rings nowhere is missed (no setting of its own)
		vibrate(UI_VIBE_CALL);
		break;
	case UI_EV_PRIVATE_CALL:
		sb_str(&b, TR(CALL_BANNER_PRIVATE_FROM, "Private call from "));
		station(&b, ev);
		banner(UI_BANNER_PRIVATE, false, ev->id, title, TR(HINT_PTT_REPLIES, "PTT replies"));
		vibrate(UI_VIBE_CALL);
		break;
	case UI_EV_RADIO_CHECK:
		station(&b, ev);
		if (ev->ok) {
			char t[24];
			sbuf_t tb;
			sb_init(&tb, t, sizeof t);
			sb_str(&tb, TR(CHECK_BANNER_ANSWERED, "answered ("));
			sb_u32(&tb, ev->ms / 1000u, 1);
			sb_chr(&tb, '.');
			sb_u32(&tb, (ev->ms % 1000u) / 100u, 1);
			sb_str(&tb, " s)");
			banner(UI_BANNER_RESULT, false, ev->id, title, t);
		} else {
			sb_init(&b, title, sizeof title);
			sb_str(&b, TR(BANNER_NO_ANSWER_FROM, "No answer from "));
			station(&b, ev);
			banner(UI_BANNER_RESULT, true, ev->id, title,
				TR(BANNER_OFF_OR_OUT_OF_RANGE, "Off or out of range: try later"));
		}
		break;
	case UI_EV_EMERGENCY:
		emerg_id = ev->id;
		strcpy(emerg_name, ev->name);
		if (stack[sp].scr != SCR_EMERGENCY)
			ui_push(SCR_EMERGENCY, 0);
		wake_req = true;
		vibrate(UI_VIBE_EMERGENCY);
		break;
	case UI_EV_HOTSPOT_STARTED:
		banner(UI_BANNER_INFO, false, 0, TR(HOTSPOT_BANNER_STARTED_BY_HOST, "Hotspot started by host"),
			TR(HOTSPOT_BANNER_OK_STOPS, "OK stops it"));
		break;
#if CONFIG_APRS_RX
	case UI_EV_APRS_MESSAGE:
		sb_str(&b, TR(APRS_BANNER_MSG_FROM, "APRS message from "));
		sb_str(&b, ev->name);
		banner(UI_BANNER_APRS_MESSAGE, false, 0, title, ev->text);
		if (ui_st.message_tone)
			ui_svc_beep(UI_BEEP_MESSAGE);
		vibrate(UI_VIBE_MESSAGE);
		break;
#endif
	case UI_EV_SAVE_FAILED: {
		ui_toast(ev->why != TR_NONE ? tr(ev->why) : TR(TOAST_SAVE_FAILED, "Couldn't save: try again"));
		ui_menus_save_failed();
		break;
	}
	case UI_EV_SAVE_NOTE:
		if (ev->why != TR_NONE)
			ui_toast(tr(ev->why));	// in place of "Saved": what the save didn't put in effect
		break;
	case UI_EV_CODEPLUG_FOREIGN:
		ui_st.toast = NULL;	// the screen that asked may have said "Saved": the question says what happens
		if (stack[sp].scr != SCR_CP_FOREIGN)
			ui_push(SCR_CP_FOREIGN, 0);
		wake_req = true;
		break;
	case UI_EV_CALL_ALERT_RESULT:
		if (ev->ok) {
			station(&b, ev);
			sb_str(&b, TR(ALERT_BANNER_ANSWERED, " answered the alert"));
			banner(UI_BANNER_RESULT, false, ev->id, title, NULL);
		} else {
			sb_str(&b, TR(BANNER_NO_ANSWER_FROM, "No answer from "));
			station(&b, ev);
			banner(UI_BANNER_RESULT, true, ev->id, title,
				TR(BANNER_OFF_OR_OUT_OF_RANGE, "Off or out of range: try later"));
		}
		break;
	case UI_EV_POWER_OFF_FAILED:
		// The latch dropped but the knob keeps the radio on: say so, and wait a whole period again
		power_off_due = false;
		off_warned = false;
		last_use_ms = now;
		banner(UI_BANNER_INFO, true, 0, TR(AUTOOFF_BANNER_FAILED, "Couldn't switch off"),
			TR(AUTOOFF_BANNER_TURN_KNOB_OFF, "Turn the knob off"));
		break;
	case UI_EV_SCAN_STOPPED:
		break;
	case UI_EV_ZONE_OFFER:
		sb_str(&b, ev->index ? TR(SHARE_BANNER_CHANNEL_FROM, GLYPH_DOWNLOAD " Channel from ") :
			TR(SHARE_BANNER_ZONE_FROM, GLYPH_DOWNLOAD " Zone from "));
		station(&b, ev);
		banner(UI_BANNER_ZONE_OFFER, false, ev->id, title, ev->text);
		if (ui_st.message_tone)
			ui_svc_beep(UI_BEEP_MESSAGE);
		vibrate(UI_VIBE_MESSAGE);
		break;
	case UI_EV_ZONE_SENT:
		sb_str(&b, ev->ok ? TR(BANNER_SENT_TO, "Sent to ") : TR(SHARE_BANNER_NOT_SENT_TO, "Not sent to "));
		if (ev->index && !ev->name[0])
			sb_str(&b, "TG ");
		station(&b, ev);
		banner(UI_BANNER_RESULT, !ev->ok, ev->id, title, ev->ok ? NULL :
			TR(SHARE_BANNER_TRY_ON_DMR, "Try again on a DMR channel"));
		break;
	case UI_EV_ZONE_IMPORTED:
		if (ev->ok) {
			char text[48];
			sbuf_t tb;
			sb_init(&tb, text, sizeof text);
			sb_str(&b, ev->id ? TR(SHARE_BANNER_UPDATED, "Updated ") :
				TR(SHARE_BANNER_IMPORTED, "Imported "));
			sb_str(&b, ev->name);
			if (ev->ms != 0) {
				// Channels whose system isn't set up came in locked out (zone-share.md 5.5)
				sb_u32(&tb, ev->ms, 1);
				sb_str(&tb, TR(SHARE_BANNER_SYSTEM_MISSING, " trunked: system not set up"));
			} else {
				sb_u32(&tb, ev->index, 1);
				sb_str(&tb, ev->index == 1 ? TR(SHARE_BANNER_CHANNEL_RX_ONLY, " channel, receive only") :
					TR(SHARE_BANNER_CHANNELS_RX_ONLY, " channels, receive only"));
			}
			banner(UI_BANNER_RESULT, ev->ms != 0, 0, title, text);
		} else {
			banner(UI_BANNER_RESULT, true, 0, TR(SHARE_BANNER_NOT_IMPORTED, "Zone not imported"),
				tr(ev->why));
		}
		break;
	default:
		break;
	}
	dirty = true;
}

__attribute__((noinline)) static void banner_open(void)	// its target stays off ui_app_key's frame
{
	ui_banner_t *b = &ui_st.banner;
	ui_target_t t;
	memset(&t, 0, sizeof t);
	t.id = b->id;
	t.saved = ui_contact_name(b->id, false, t.name);
	uint8_t kind = b->kind;
	uint16_t msg = b->msg;
	b->kind = UI_BANNER_NONE;
	if (kind == UI_BANNER_MESSAGE)
		ui_push(SCR_MESSAGE, msg);
#if CONFIG_ZONE_SHARE
	else if (kind == UI_BANNER_ZONE_OFFER)
		ui_push(SCR_OFFER, 0);
#endif
#if CONFIG_APRS_RX
	else if (kind == UI_BANNER_APRS_MESSAGE)
		ui_push(SCR_MESSAGES, 0);
#endif
	else
		ui_open_actions(&t);
}

// --- VFO frequency entry (digits on Home in the VFO; task-flows.md 12) ---

static void entry_range(const char *digits, int len, uint32_t *lo, uint32_t *hi)
{
	// Digits are positional from 100 MHz down to 10 Hz: the prefix spans [lo, hi]
	uint32_t v = 0, unit = 10;
	for (int i = 0; i < UI_ENTRY_MAX; i++)
		v = v * 10u + (uint32_t)(i < len ? digits[i] - '0' : 0);
	uint32_t span = unit;
	for (int i = len; i < UI_ENTRY_MAX; i++)
		span *= 10u;
	*lo = v * unit;
	*hi = *lo + span - unit;
}

bool ui_freq_entry_digit(char *digits, uint8_t *len, char d)
{
	static char hint[40];
	if (*len >= UI_ENTRY_MAX)
		return false;
	digits[*len] = d;
	uint32_t lo, hi;
	entry_range(digits, *len + 1, &lo, &hi);
	for (int i = 0; i < board_band_count(); i++) {
		if (lo <= board.bands[i].hi_hz && hi >= board.bands[i].lo_hz) {
			digits[++*len] = 0;
			return true;
		}
	}
	digits[*len] = 0;
	char bands[32];
	ui_bands_text(bands, sizeof bands, false);
	sbuf_t b;
	sb_init(&b, hint, sizeof hint);
	sb_str(&b, TR(FREQ_TOAST_BANDS, "Bands: "));
	sb_str(&b, bands);
	ui_toast(hint);
	return false;
}

uint32_t ui_freq_parse(const char *digits, uint8_t len)
{
	if (len < UI_ENTRY_MHZ || len > UI_ENTRY_MAX)
		return 0;
	uint32_t lo, hi;
	entry_range(digits, len, &lo, &hi);
	return board_in_band(lo, false) ? lo : 0;
}

uint32_t ui_freq_entry_hz(const char *digits, uint8_t len)
{
	if (len < UI_ENTRY_MHZ) {
		ui_toast(TR(FREQ_TOAST_TYPE_MHZ_DIGITS, "Type at least the MHz digits"));
		return 0;
	}
	uint32_t hz = ui_freq_parse(digits, len);
	if (hz == 0)
		ui_toast(TR(FREQ_TOAST_NOT_IN_BAND, "Not in a band: type more digits"));
	return hz;
}

static void entry_digit(char d)
{
	if (!ui_st.entry)
		ui_st.entry_len = 0;	// digits Split left behind (quick settings type into the same buffer)
	if (ui_st.entry_len >= UI_ENTRY_MAX) {
		ui_toast(TR(FREQ_TOAST_ALL_DIGITS_TYPED, "All digits typed: OK or # tunes"));
		return;
	}
	if (!ui_freq_entry_digit(ui_st.entry_digits, &ui_st.entry_len, d))
		return;
	ui_st.entry = true;
	dirty = true;
}

static void entry_commit(void)
{
	uint32_t hz = ui_freq_entry_hz(ui_st.entry_digits, ui_st.entry_len);
	if (hz != 0) {
		radio_req_vfo_set(hz);
		entry_cancel();
	}
}

// --- input helpers ---

#if CONFIG_DMR
static bool dmon_at_press;	// the hear all latch when the monitor key went down (ui_app_key)

// Digital monitor (the DMR hear all latch: every talkgroup on the slot and color code)
static inline const char *dmon_text(bool on)
{
	return on ? TR(DMON_TOAST_ON, "Digital monitor on") : TR(DMON_TOAST_OFF, "Digital monitor off");
}
#endif

#if CONFIG_KEY_ASSIGN
// A side key set to Monitor (hold) (keyassign.h): on FM the squelch is open while it is held, as Monitor; on a
// channel with digital monitor (radio_dmon_mode) digital monitor is on while it is held, unless it was on already:
// then the key does nothing. A call heard at the release plays to its end, and digital monitor goes off after it
// (monitor_hold_tick). No toast: the key is let go too soon to read one, and Home shows the state
enum { MON_HOLD_NONE, MON_HOLD_FM, MON_HOLD_DMON, MON_HOLD_DMON_UP };
static uint8_t mon_hold;	// what the key's press turned on (MON_HOLD_*)
static uint16_t mon_hold_ch;	// the channel it did that on (the latch goes with the channel, radio.h)
static bool mon_hold_vfo;

static void monitor_hold_key(const input_event_t *ev)
{
	if (ev->gesture == GESTURE_DOWN) {
		mon_hold = MON_HOLD_NONE;
		mon_hold_ch = view->channel_number;
		mon_hold_vfo = view->vfo;
#if CONFIG_DMR
		if (radio_dmon_mode(&view->ch)) {
			if (!view->dmr.hear_all_latch && !ui_st.hear_all && ui_svc_hear_all(true)) {
				ui_st.hear_all = true;
				mon_hold = MON_HOLD_DMON;
			}
			return;
		}
#endif
		radio_req_monitor(true);
		mon_hold = MON_HOLD_FM;
	} else if (ev->gesture == GESTURE_UP) {
		if (mon_hold == MON_HOLD_FM) {
			radio_req_monitor_held_up();	// the squelch closes; a channel changed to DMR isn't toggled
			mon_hold = MON_HOLD_NONE;
		} else if (mon_hold == MON_HOLD_DMON) {
			mon_hold = MON_HOLD_DMON_UP;
		}
	}
}

#if CONFIG_DMR
// After the release: digital monitor off once no call is heard, on the channel the press turned it on. Elsewhere
// the change of channel already dropped it, and a latch there (Hear all by default) isn't the key's
static bool monitor_hold_tick(const radio_view_t *v)
{
	if (mon_hold != MON_HOLD_DMON_UP || v->state == RS_RX)
		return false;
	mon_hold = MON_HOLD_NONE;
	// Not tested against ui_st.hear_all: a quick tap can be let go before the view shows the latch on
	if (view->channel_number == mon_hold_ch && view->vfo == mon_hold_vfo && ui_svc_hear_all(false))
		ui_st.hear_all = false;
	return true;
}
#endif
#endif

// The key lock toasts, with a shorter form for the narrow displays (text alternates, font.h)
static inline const char *locked_text(bool star)
{
	return star ?
		TR(LOCK_HINT_HOLD_STAR, TEXT_ALT_OPEN "Keys locked: hold * to unlock"
			TEXT_ALT_NEXT "Locked: hold * to unlock" TEXT_ALT_CLOSE) :
		TR(LOCK_HINT_HOLD_BACK, TEXT_ALT_OPEN "Keys locked: hold Back to unlock"
			TEXT_ALT_NEXT "Locked: hold Back to unlock" TEXT_ALT_CLOSE);
}

static int8_t nav_dir(const input_event_t *ev)
{
	switch (ev->action) {
	case ACT_NAV_UP: return 1;
	case ACT_NAV_DOWN: return -1;
	case ACT_ENC_STEP: return ev->value > 0 ? 1 : ev->value < 0 ? -1 : 0;
	default: return 0;
	}
}

// Moving focus through a list or the quick tiles: NAV_UP goes up (toward the first row), and the encoder's forward
// direction (the one that steps to the next channel on Home) goes down to the next row, like a scroll wheel. Values
// (quick tile editors, Settings numbers) and Home keep nav_dir: forward = up = more
static int8_t focus_dir(const input_event_t *ev)
{
	return ev->action == ACT_ENC_STEP ? (int8_t)-nav_dir(ev) : nav_dir(ev);
}

static bool is_nav(const input_event_t *ev)
{
	return nav_dir(ev) != 0 && (ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_REPEAT ||
		ev->gesture == GESTURE_LONG || ev->action == ACT_ENC_STEP);
}

static int steps(const input_event_t *ev)
{
	if (ev->action != ACT_ENC_STEP)
		return 1;
	int n = ev->value < 0 ? -ev->value : ev->value;
	return n > 8 ? 8 : n;
}

static int digit_of(const input_event_t *ev)
{
	return ev->action >= ACT_DIGIT_0 && ev->action <= ACT_DIGIT_9 ? ev->action - ACT_DIGIT_0 : -1;
}

bool ui_try_save_channel(void)
{
	if (view->vfo) {
		ui_toast(TR(CHAN_TOAST_VFO_SAVES_ITSELF, "VFO settings save automatically"));
	} else if (view->hotspot) {
		ui_toast(TR(CHAN_TOAST_STOP_HOTSPOT_TO_SAVE, "Stop hotspot to save"));
	} else if (view->temp == 0) {	// talkaround and reverse are never saved
		ui_toast(TR(CHAN_TOAST_NOTHING_TO_SAVE, "Nothing to save"));
	} else if (view->channel_number == 0) {
		ui_toast(TR(CHAN_TOAST_PICK_SAVED_CHANNEL, "Pick a saved channel"));
	} else if (!(ui_svc_features() & UI_FEAT_SAVE_CHANNEL)) {
		ui_toast(TR(CHAN_TOAST_SAVING_UNAVAILABLE, "Channel saving unavailable"));
	} else if (ui_svc_save_channel()) {
		ui_toast(TR(CHAN_TOAST_SAVED_TO_CHANNEL, "Saved to channel"));
		return true;
	} else {
		ui_toast(TR(CHAN_TOAST_SAVE_BUSY, "Save busy: try again"));
	}
	return false;
}

// --- Home (information-architecture.md 3) ---

static bool target_manual(void)
{
#if CONFIG_NXDN
	if (view->ch.mode == RADIO_MODE_NXDN)
		return ui_nxdn_talk_temporary(view);
#endif
#if CONFIG_DMR
	return view->dmr.target_manual;
#else
	return false;
#endif
}

// Go to zone zi (leaving the VFO) and say so: "Zone: <name>", or "Home zone: <name>" for the Home zone side key
static void zone_go(uint16_t zi, bool home)
{
	static zone_t z;	// large (80 channels): not on the task's stack
	static char msg[CODEPLUG_NAME_LEN + 12];
	if (view->vfo)
		radio_req_vfo(false);
	radio_req_zone(zi);
	sbuf_t b;
	sb_init(&b, msg, sizeof msg);
	sb_str(&b, home ? TR(ZONE_TOAST_HOME_ZONE, "Home zone: ") : TR(ZONE_TOAST_ZONE, "Zone: "));
	if (codeplug_zone(zi, &z))
		sb_str(&b, z.all ? TR(ZONE_NAME_ALL_CHANNELS, "All channels") : z.name);
	ui_toast(msg);
}

static void zone_step(int dir)
{
#if CONFIG_DUAL_WATCH
	if (ui_dual_zone_step(dir))	// dual watch: the selected channel's zone, and the watch goes on
		return;
#endif
	// The stops are the rows of the Zones list: VFO, All channels (when there is a channel), zone 1 ... zone n, and
	// around again. Going into the VFO keeps the zone, so the VFO/Channel key goes back to it
	const uint16_t vfo = (CONFIG_VFO_FM || CONFIG_VFO_DMR) ? 1u : 0u;
	const uint16_t all = codeplug_all_count() > 0 ? 1u : 0u;
	uint16_t stops = (uint16_t)(vfo + all + codeplug_zone_count());
	if (stops < 2) {
		ui_toast(TR(ZONE_TOAST_ONLY_ONE, "Only one zone"));
		return;
	}
	uint16_t at = view->vfo ? 0u : view->zone_index == CODEPLUG_ZONE_ALL ? vfo :
		(uint16_t)(vfo + all + view->zone_index);
	uint16_t to = (uint16_t)((at + stops + dir) % stops);
	if (to < vfo) {
		radio_req_vfo(true);
		ui_toast("VFO");
		return;
	}
	zone_go(to < vfo + all ? CODEPLUG_ZONE_ALL : (uint16_t)(to - vfo - all), false);
}

// Copy to VFO (quick tile 4 on a channel, the Copy to VFO key): what is in effect on the channel becomes the VFO's
// own settings and the VFO opens on Home. A channel the VFO can't hold is refused with the reason, nothing changes
static void copy_to_vfo(void)
{
	switch (ui_svc_vfo_copy(view)) {
	case VFO_COPY_OK:
		ui_go_home();
		ui_toast(TR(VFO_TOAST_COPIED, "Copied to VFO"));
		break;
	case VFO_COPY_ALREADY:
		ui_toast(TR(VFO_TOAST_ALREADY_IN_VFO, "Already in VFO"));
		break;
	case VFO_COPY_NO_MODE:
		ui_toast(view->ch.kind == CODEPLUG_KIND_NONE && view->ch.mode == RADIO_MODE_DMR && !CONFIG_VFO_DMR ?
			 TR(WHY_VFO_NO_DMR_IN_BUILD, "VFO: no DMR in this build") :
			 view->ch.kind == CODEPLUG_KIND_NONE && view->ch.mode == RADIO_MODE_FM && !CONFIG_VFO_FM ?
			 TR(WHY_VFO_NO_FM_IN_BUILD, "VFO: no FM in this build") :
			 TR(VFO_WHY_MODE_UNAVAILABLE, "Mode unavailable"));
		break;
	case VFO_COPY_CHANNEL_TYPE:
		ui_toast(TR(VFO_WHY_TRUNKED_CHANNEL, "Trunked channel"));
		break;
	case VFO_COPY_NO_RATE:
		ui_toast(TR(VFO_WHY_NXDN_RATE_UNAVAILABLE, "NXDN rate unsupported"));
		break;
	case VFO_COPY_OUT_OF_BAND:
		ui_toast(TR(VFO_WHY_OUTSIDE_BANDS, "VFO: frequency outside its bands"));
		break;
	default:
		ui_toast(TR(WHY_VFO_NOT_IN_BUILD, "VFO: not in this build"));
		break;
	}
}

// The VFO/MR key: between the channel and the VFO
static void vfo_key(void)
{
	if (!CONFIG_VFO_FM && !CONFIG_VFO_DMR) {
		ui_toast(TR(WHY_VFO_NOT_IN_BUILD, "VFO: not in this build"));
		return;
	}
#if CONFIG_DUAL_WATCH
	if (ui_dual_vfo_key())
		return;
#endif
	bool was = view->vfo;	// the view may change at once (the host simulator)
	radio_req_vfo(!was);
	ui_toast(was ? TR(VFO_TOAST_BACK_TO_CHANNELS, "Back to channels") : "VFO");
}

bool ui_scan_refused(void)
{
	if (view->vfo || view->zone_index != CODEPLUG_ZONE_ALL)
		return false;
	// Every channel is no list to scan (ui.md): a zone holds the channels worth a scan
	ui_toast(TR(SCAN_TOAST_NOT_IN_ALL_CHANNELS, "No scan in All channels"));
	return true;
}

void ui_scan_toggle(void)
{
	if (!ui_st.scanning && ui_scan_refused())
		return;
#if CONFIG_DUAL_WATCH
	if (ui_st.dual.on)	// dual watch is a kind of scan to the radio: a zone scan takes its place
		ui_dual_stop();
#endif
	bool on = !ui_st.scanning;
	if (!ui_svc_scan(on)) {
		ui_toast(TR(WHY_SCAN_NOT_IN_BUILD, "Scan: not in this build"));
		return;
	}
	ui_st.scanning = on;
	ui_toast(!on ? TR(SCAN_TOAST_STOPPED, "Scan stopped") : view->vfo ?
		TR(SCAN_TOAST_SCANNING_BAND, "Scanning the band") : TR(SCAN_TOAST_SCANNING_ZONE, "Scanning this zone"));
}

#if defined(MD9600_REVERSE_SCAN_KEYS) && CONFIG_SCAN
static void ui_scan_direction(int direction)
{
	if (!ui_st.scanning && ui_scan_refused())
		return;
	if (!ui_svc_scan_direction(direction)) {
		ui_toast(TR(WHY_SCAN_NOT_IN_BUILD, "Scan: not in this build"));
		return;
	}
	if (!ui_st.scanning) {
		ui_st.scanning = true;
		ui_toast(view->vfo ? TR(SCAN_TOAST_SCANNING_BAND, "Scanning the band") :
			 TR(SCAN_TOAST_SCANNING_ZONE, "Scanning this zone"));
	}
}
#endif

// A side key set to Scan skip: what the scan action's "Skip channel for now" does, without the menu. Nothing happens
// (a toast says so) when no scan is running, so the key can't skip a channel of a radio that isn't scanning
void ui_scan_skip(void)
{
	if (!ui_st.scanning) {
		ui_toast(TR(SCAN_TOAST_NOT_SCANNING, "Not scanning"));
		return;
	}
	ui_toast(ui_svc_scan_skip() ? TR(SCAN_TOAST_SKIPPED_UNTIL_STOP, "Skipped until the scan stops") :
		TR(SCAN_TOAST_NOTHING_TO_SKIP, "Nothing to skip yet"));
}

#if CONFIG_DMR
// Up / Down on Home set to "Talk target" (Settings > Keys): the channel's default talkgroup, then its listen list,
// each a temporary talk target (the default ends it). False when there is nothing to step through. In dual watch the
// view and the request are the selected channel's (ui_dual_view, RQ_SELECTED), so the dual watch Home uses it too
bool ui_talk_step(int dir)
{
	static listen_list_t l;		// static: not on the task's stack
	static uint16_t idx[CODEPLUG_LIST_LEN + 1];
	static char msg[48];
	contact_t c;
	uint8_t n = 0;
	uint16_t def = codeplug_channel_talk_contact(&view->ch);
	if (def)
		idx[n++] = def;
	if (view->ch.listen_list && codeplug_listen_list(view->ch.listen_list, &l)) {
		for (uint8_t i = 0; i < l.count && n < CODEPLUG_LIST_LEN + 1; i++)
			if (l.contacts[i] != def)
				idx[n++] = l.contacts[i];
	}
	if (n < 2)
		return false;
	uint8_t cur = 0;
	if (target_manual()) {
		for (uint8_t i = 1; i < n; i++)
			if (codeplug_contact(idx[i], &c) && c.id == view->dmr.target_id &&
					(c.type == CONTACT_PRIVATE) == view->dmr.target_private)
				cur = i;
	}
	uint8_t next = (uint8_t)((cur + n + dir) % n);
	if (!codeplug_contact(idx[next], &c))
		return false;
	ui_target_t t;
	memset(&t, 0, sizeof t);
	t.id = c.id;
	t.group = c.type != CONTACT_PRIVATE;
	strcpy(t.name, c.name);
	ui_svc_talk_to(next == 0 ? 0 : t.id, !t.group, next == 0 ? UI_TALK_DEFAULT : UI_TALK_TEMPORARY);
	char name[32];
	ui_sb_target(name, sizeof name, &t);
	sbuf_t b;
	sb_init(&b, msg, sizeof msg);
	// the channel's own talkgroup again, or a listen list one
	const char *words = next == 0 ? TR(TALK_TOAST_DEFAULT, "Default: ") : TR(TALK_TOAST_TALKING_TO, "Talking to ");
	sb_str(&b, words);
	sb_str(&b, name);
	ui_toast(msg);
#if CONFIG_VOICE_PROMPTS
	say_target(words, name);
#endif
	return true;
}

// Next / Previous talkgroup keys and the knob on Talkgroup (ADR 010 D1): ui_talk_step's list, wrapping. A channel
// without a list (no RX group list, or only its own talkgroup) and the VFO, which has none, say so
static void talkgroup_step(int dir)
{
	if (view->ch.mode != RADIO_MODE_DMR)
		ui_toast(TR(TALK_WHY_TG_DMR_ONLY, "Talkgroups: DMR only"));
	else if (view->vfo || !ui_talk_step(dir))
		ui_toast(TR(TALK_TOAST_NO_TG_LIST, "No talkgroup list"));
}
#endif

// The encoder's job on Home (docs/spec/ui.md, Knob): ui_st.knob, Settings > Keys > Knob until Selector toggle (or Knob
// zones) chose another. With Knob sticky off that choice lasts until Back on Home or a power-off; on, it stays and is
// saved. Before dual watch takes the event, so the job is the same on both Homes

// Whether a key of this radio sends action, set so in Settings > Keys or left on a board default that is: the key
// map in use, as keyassign_build makes it
bool ui_key_sends(uint8_t action)
{
#if CONFIG_KEY_ASSIGN
	uint16_t slots[KEYASSIGN_SLOTS] = { KEYASSIGN_MARKER };
	for (uint8_t r = 0; r < KEYASSIGN_ROLES; r++) {
		keyassign_set(slots, r, false, (uint8_t)ui_svc_setting_get((uint8_t)(UI_SET_KEY_FIRST + 2u * r)));
		keyassign_set(slots, r, true, (uint8_t)ui_svc_setting_get((uint8_t)(UI_SET_KEY_FIRST + 2u * r + 1u)));
	}
	return keyassign_sends(board.keymap, board.keymap_len, board.side_keys, board.side_key_count, board.home_keys,
			       board.home_key_count, slots, action);
#else
	return ui_has_action(action);
#endif
}

// Whether a key sends Selector toggle: Knob sticky is for its choice, so it shows and works only then
bool ui_knob_key_set(void)
{
	return ui_key_sends(ACT_SELECTOR_TOGGLE);
}

// Whether the selector has something to step: the knob, or Up/Down while a key is set to Selector toggle
static bool knob_selector(void)
{
	return (board.caps & CAP_ENCODER) || ui_knob_key_set();
}

// Knob sticky in force
static bool knob_sticky(void)
{
	return ui_st.knob_sticky && ui_knob_key_set();
}

// Whether this radio's knob can do a job: Volume only where the radio sets its volume (no volume knob), Talkgroup
// only with DMR
static bool knob_offered(uint8_t job)
{
	if (job == UI_KNOB_TALKGROUP)
		return CONFIG_DMR != 0;
	return job != UI_KNOB_VOLUME || (ui_svc_features() & UI_FEAT_VOLUME);
}

// The job in force: one the radio can't do steps the channel
static uint8_t knob_job(void)
{
	return knob_offered(ui_st.knob) ? ui_st.knob : (uint8_t)UI_KNOB_CHANNEL;
}

// Knob is Volume and in force, and VOL hasn't lent the knob to the channels
static bool knob_volume(void)
{
	return knob_job() == UI_KNOB_VOLUME && !ui_st.knob_channels;
}

static const char *knob_toast(uint8_t job)
{
	return job == UI_KNOB_ZONE ? TR(HOME_TOAST_KNOB_ZONES, "Knob: Zones") :
	       job == UI_KNOB_TALKGROUP ? TR(HOME_TOAST_KNOB_TALKGROUPS, "Knob: Talkgroups") :
	       job == UI_KNOB_VOLUME ? TR(HOME_TOAST_KNOB_VOLUME, "Knob: Volume") :
	       TR(HOME_TOAST_KNOB_CHANNELS, "Knob: Channels");
}

// The knob takes a job, says so, and keeps it over a power-off when sticky. VOL's lend ends
static void knob_set_job(uint8_t job)
{
	ui_st.knob = job;
	ui_st.knob_channels = false;
	if (knob_sticky())
		ui_svc_setting_set(UI_SET_KNOB_JOB, job);
	ui_toast(knob_toast(knob_job()));
	dirty = true;
}

// Power on: the saved job when sticky, else the default
static void knob_power_on(void)
{
	ui_st.knob_home = (uint8_t)ui_svc_setting_get(UI_SET_KNOB_HOME);
	ui_st.knob_sticky = ui_svc_setting_get(UI_SET_KNOB_STICKY) != 0;
	ui_st.knob = knob_sticky() ? (uint8_t)ui_svc_setting_get(UI_SET_KNOB_JOB) : ui_st.knob_home;
	ui_st.knob_channels = false;
}

#if CONFIG_SCAN
// Settings > Keys > Hold Up/Down (Crucible), for Up and Down on Home: with Scan a tap steps (on its release, as
// always) and a hold starts the scan, or stops it while one runs; with Nothing a hold does nothing; Fast step leaves
// the repeats to the step. True: the hold and its repeats are used up
static bool hold_updown_key(const input_event_t *ev)
{
	if (ui_st.hold_updown == UI_HOLD_UPDOWN_FAST || (ev->gesture != GESTURE_LONG && ev->gesture != GESTURE_REPEAT))
		return false;
	if (ev->gesture == GESTURE_LONG && ui_st.hold_updown == UI_HOLD_UPDOWN_SCAN)
		ui_scan_toggle();
	return true;
}
#endif

static bool knob_home_key(const input_event_t *ev)
{
	if (ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS && sp == 0) {
		if (ui_st.knob_channels) {	// VOL's lend ends first, and Back does only that
			ui_st.knob_channels = false;
			ui_toast(knob_toast(UI_KNOB_VOLUME));
			return true;
		}
		if (ui_st.knob != ui_st.knob_home && !knob_sticky()) {
			// Sticky off: back to the default job. Back goes on to do its own job on Home too
			ui_st.knob = ui_st.knob_home;
			ui_toast(knob_toast(knob_job()));
			dirty = true;
		}
		return false;
	}
	if (sp != 0 || ui_st.entry)
		return false;
	if (ev->action == ACT_NAV_UP || ev->action == ACT_NAV_DOWN) {
		// On a radio without a knob, Up/Down on Home carry the selector while a key is set to Selector toggle and
		// Settings > Keys > Up/Down on Home is Channel (its other values keep their own job): one knob detent a press,
		// and a repeat with Hold Up/Down Fast step. On the channel they are the arrows as ever. A hold keeps its own
		// job on every knob job: a radio whose only arrows are a hand mic's (u118) has no other key to hold for a
		// scan. A radio with a knob keeps Up/Down on the channels: the knob alone does the job (u142, a hand mic's
		// arrows changed the volume)
		bool zones = knob_job() == UI_KNOB_ZONE, tgs = knob_job() == UI_KNOB_TALKGROUP;
		if (ui_st.updown != 0 || (board.caps & CAP_ENCODER) || (!zones && !tgs && !knob_volume()) || !ui_knob_key_set())
			return false;
#if CONFIG_SCAN
#if CONFIG_DUAL_WATCH
		if (!ui_st.dual.on && hold_updown_key(ev))
#else
		if (hold_updown_key(ev))
#endif
			return true;
#endif
		if (ev->gesture == GESTURE_PRESS ||
		    (ev->gesture == GESTURE_REPEAT && ui_st.hold_updown == UI_HOLD_UPDOWN_FAST)) {
			if (zones)
				zone_step(nav_dir(ev));
#if CONFIG_DMR
			else if (tgs)
				talkgroup_step(nav_dir(ev));
#endif
			else {
				ui_push(SCR_VOLUME, 0);
				ui_volume_key(ev);
			}
		}
		return true;
	}
	if (ev->action != ACT_ENC_STEP)
		return false;
	if (knob_job() == UI_KNOB_ZONE) {
		for (int i = steps(ev); i > 0; i--)
			zone_step(nav_dir(ev));
		return true;
	}
#if CONFIG_DMR
	if (knob_job() == UI_KNOB_TALKGROUP) {
		// one step a detent; the first says why when there is no list, and the rest of the turn stops there
		talkgroup_step(nav_dir(ev));
		for (int i = steps(ev) - 1; i > 0 && view->ch.mode == RADIO_MODE_DMR && !view->vfo; i--)
			if (!ui_talk_step(nav_dir(ev)))
				break;
		return true;
	}
#endif
	if (knob_volume()) {
		ui_push(SCR_VOLUME, 0);
		ui_volume_key(ev);
		return true;
	}
	return false;
}

// Selector toggle: the knob's next job this radio offers, in UI_KNOB_* order and round again (Channel, Volume,
// Zone, Talkgroup)
static void selector_toggle_key(void)
{
	if (!knob_selector()) {
		ui_toast(TR(HOME_TOAST_KNOB_NONE, "No knob on this radio"));
		return;
	}
	uint8_t next = knob_job();
	do
		next = (uint8_t)((next + 1u) % UI_KNOB_JOBS);
	while (!knob_offered(next));
	knob_set_job(next);
}

#if CONFIG_HOME_KEYS
static bool talk_picker_ok(void);

// None of these may key the radio: a press in a pocket runs them (UI_HOME_FN_*)
void ui_home_fn(uint8_t fn)
{
	switch (fn) {
	case UI_HOME_FN_SCAN:
		ui_scan_toggle();
		break;
	case UI_HOME_FN_POWER:
		power_key();
		break;
	case UI_HOME_FN_TALK:
		if (talk_picker_ok())
			ui_push(SCR_PICKER, 0);
		break;
	case UI_HOME_FN_ZONES:
		ui_push(SCR_ZONES, 0);
		break;
#if CONFIG_CHANNEL_LIST
	case UI_HOME_FN_CHANNELS:
		ui_push(SCR_CHANNELS, 0);
		break;
#endif
	case UI_HOME_FN_CONTACTS:
		ui_push(SCR_CONTACTS, 0);
		break;
#if CONFIG_DUAL_WATCH
	case UI_HOME_FN_DUAL:
		ui_dual_key();
		break;
#endif
	case UI_HOME_FN_MONITOR:
		ui_monitor_toggle();
		break;
#if CONFIG_SATELLITE_TLE
	case UI_HOME_FN_SATELLITE:
		satellite_key();
		break;
#endif
	default:
		ui_toast(TR(HOME_TOAST_KEY_NOT_USED, "Not used here"));
		break;
	}
}
#endif

bool ui_home_key(const input_event_t *ev)
{
	if (knob_home_key(ev))
		return true;
#if CONFIG_DUAL_WATCH
	if (ui_dual_home_key(ev))
		return true;
#endif
	bool press = ev->gesture == GESTURE_PRESS;
	int d = digit_of(ev);
	if (is_nav(ev)) {
		bool arrows = ev->action != ACT_ENC_STEP;
#if CONFIG_SCAN
#if defined(MD9600_REVERSE_SCAN_KEYS)
		// MD-9600: long Up/Down starts or reverses the scan; a short press stops it while scanning.
		// The input engine's repeats after LONG are consumed too, so they cannot step a channel.
		if (arrows && sp == 0 && !ui_st.entry) {
			uint8_t key = ev->action == ACT_NAV_UP ? 1u : ev->action == ACT_NAV_DOWN ? 2u : 0u;
			if (ev->gesture == GESTURE_LONG) {
				if (key)
					scan_long_keys |= key;
				ui_scan_direction(nav_dir(ev));
				return true;
			}
			if (ev->gesture == GESTURE_REPEAT &&
			    (ui_st.scanning || (key && (scan_long_keys & key))))
				return true;
			if (press) {
				if (key)
					scan_long_keys &= (uint8_t)~key;
				if (ui_st.scanning) {
					ui_svc_scan(false);
					ui_st.scanning = false;
					ui_toast(TR(SCAN_TOAST_STOPPED, "Scan stopped"));
					return true;
				}
			}
		}
#else
		// Home only (the bottom of the stack, no frequency being typed), the arrows only: the knob always steps.
		// Dual watch took its arrows above (ui_dual_home_key) and keeps stepping: a scan would end the watch
		if (arrows && sp == 0 && !ui_st.entry && hold_updown_key(ev))
			return true;
#endif
#endif
		if (ui_st.entry)
			entry_cancel();
		// Settings > Keys > Up/Down on Home: the channel (default), the zone, or the talk target (DMR channels). The
		// arrow keys only: the channel knob always steps the channel, so the two can do different jobs (#25)
		// In the VFO too: the VFO is one of the stops, and the knob still tunes it
		if (arrows && ui_st.updown == 1) {
			zone_step(nav_dir(ev));
			return true;
		}
#if CONFIG_DMR
		if (arrows && !view->vfo && ui_st.updown == 2 && view->ch.mode == RADIO_MODE_DMR && ui_talk_step(nav_dir(ev)))
			return true;
#endif
		for (int i = steps(ev); i > 0; i--) {
			if (view->vfo)
				radio_req_vfo_step(nav_dir(ev));
			else
				radio_req_channel_step(nav_dir(ev));
		}
		return true;
	}
#if CONFIG_HOME_KEYS
	// In the VFO a digit still types the frequency
	if (home_keys && sp == 0 && d >= 0 && (press || ev->gesture == GESTURE_LONG) && !view->vfo && !ui_st.entry) {
		if (d == 0)
			ui_push(SCR_HOME_KEYS, press ? 0 : 1);
		else
			ui_home_fn((uint8_t)ui_svc_setting_get((uint8_t)((press ? UI_SET_HOME_FN : UI_SET_HOME_HOLD) + d - 1)));
		return true;
	}
#endif
	if (d >= 0 && ev->gesture == GESTURE_LONG && !view->vfo) {
		static char msg[48];
		sbuf_t b;
		sb_init(&b, msg, sizeof msg);
		sb_str(&b, TR(DIAL_TOAST_SPEED_DIAL, "Speed dial "));
		sb_u32(&b, (uint32_t)d, 1);
		sb_str(&b, TR(DIAL_TOAST_IS_EMPTY, " is empty: set it in qdmr"));
		ui_toast(msg);
		return true;
	}
	if (d >= 0 && (press || ev->gesture == GESTURE_LONG)) {
		if (view->vfo) {
			entry_last = now;
			entry_digit((char)('0' + d));
		} else {
			char q[2] = { (char)('0' + d), 0 };
			ui_push(SCR_FIND, 0);
			ui_find_set(q);
		}
		return true;
	}
	if (ev->gesture == GESTURE_LONG) {
		if (ev->action == ACT_SELECT) {
			if (quick_on_long_ok())
				ui_push(SCR_QUICK, 0);	// few-key boards, or QUICK moved off Home: long SELECT is QUICK
			else
				ui_try_save_channel();
			return true;
		}
		return false;
	}
	if (!press)
		return false;
	switch (ev->action) {
	case ACT_SELECT:
		if (ui_st.entry)
			entry_commit();
		else
			ui_push(SCR_HUB, 0);
		return true;
	case ACT_BACK:
		// Clear temporary state, one thing per press, never anything harmful (P4)
		if (ui_st.entry) {
			entry_last = now;
			if (--ui_st.entry_len == 0)
				entry_cancel();
			else
				ui_st.entry_digits[ui_st.entry_len] = 0;
		} else if (ui_st.banner.kind != UI_BANNER_NONE) {
			ui_st.banner.kind = UI_BANNER_NONE;
		} else if (ui_st.scanning) {
			ui_svc_scan(false);
			ui_st.scanning = false;
			ui_toast(TR(SCAN_TOAST_STOPPED, "Scan stopped"));
#if CONFIG_DMR
		} else if (view->ch.mode == RADIO_MODE_DMR && view->dmr.reply_active) {
			radio_req_reply_cancel();
			ui_toast(TR(HOME_TOAST_REPLY_ENDED, "Reply ended"));
		} else if (ui_st.hear_all) {
			ui_svc_hear_all(false);
			ui_st.hear_all = false;
			ui_toast(dmon_text(false));
#endif
		} else if (view->temporary || (CONFIG_DMR && target_manual())) {
			// Privacy is a setting (ADR 009 6): Back leaves it as it is
			radio_req_clear_temporary();
			ui_svc_talk_to(0, false, UI_TALK_DEFAULT);
			ui_toast(TR(HOME_TOAST_CHANGES_UNDONE, "Changes undone"));
#if CONFIG_DUAL_WATCH
		} else if (ui_st.dual.on) {
			ui_dual_back();
#endif
		}
		dirty = true;
		return true;
	case ACT_QUICK:
		ui_push(SCR_QUICK, 0);
		return true;
	case ACT_CONTEXT:
		if (ui_st.entry)
			entry_commit();		// # tunes the typed frequency, like OK
		else if (ui_st.scanning)
			ui_push(SCR_SCAN, 0);	// skip / stay / always skip (task-flows.md 11)
#if CONFIG_HOME_KEYS
		else if (home_keys && sp == 0)
			ui_push(SCR_HOME_DIAL, 0);
#endif
#if CONFIG_YSF
		else if (ui_view()->ch.mode == RADIO_MODE_YSF)
			ui_rooms_open();	// beside * (quick settings): a YSF call has no caller's actions
#endif
		else
			open_caller_actions();
		return true;
	case ACT_USER_1:
	case ACT_USER_4:
		zone_step(ev->action == ACT_USER_4 ? 1 : -1);	// "Zone picker" side keys
		return true;
	case ACT_NAV_LEFT:
	case ACT_NAV_RIGHT:
		zone_step(ev->action == ACT_NAV_RIGHT ? 1 : -1);	// the arrow keys left of the menus: Home steps the zone
		return true;
	case ACT_USER_3:
		power_key();	// power cycle (information-architecture.md 7.1), with the same toast as a mapped Power key
		return true;
	default:
		return false;
	}
}

void ui_home_draw(void)
{
	ui_st.call_back_key = CONFIG_DMR && ui_key_sends(ACT_CALL_BACK);	// the call screen's hint offers it (ADR 010 D3)
	ui_draw_home(view, &ui_st);
}

// --- Quick settings (information-architecture.md 5) ---

void ui_quick_enter(void)
{
	ui_st.quick_focus = 0;
	ui_st.quick_edit = false;
	entry_cancel();
}

// The usual repeater offsets of rx's band, most common first (ARRL, IARU Region 1, RSGB, WIA and NZART band plans):
// 2 m 600 kHz, then 1 MHz (some DMR repeaters, QST 2026-10); 1.25 m 1.6 MHz; 70 cm 5 MHz (the Americas, Japan,
// Oceania, GMRS, land mobile), then 7.6 and 1.6 MHz (Europe). Others are typed as a TX frequency
static uint8_t split_offsets(uint32_t rx, uint32_t *off)
{
	if (rx < 200000000u) {
		off[0] = 600000u;
		off[1] = 1000000u;
		return 2;
	}
	if (rx < 300000000u) {
		off[0] = 1600000u;
		return 1;
	}
	off[0] = 5000000u;
	off[1] = 7600000u;
	off[2] = 1600000u;
	return 3;
}

// The VFO's split (quick tile TX freq): Up / Down walk a line out from Off, the usual offsets most common first:
// ... -7.6M, -5M, Off, +5M, +7.6M ..., stopping at the ends and skipping a TX outside RX's transmit band. A split not
// on the line (typed) goes to the first offset its way. Digits type a TX frequency into Home's entry digits (free
// while quick settings are open), OK sets it
static void split_step(int8_t dir)
{
	uint32_t rx = view->ch.rx_hz, tx = view->ch.tx_hz;
	uint32_t off[3];
	int n = split_offsets(rx, off);
	int at = 0;			// Off; +k for +off[k - 1], -k for -off[k - 1]
	if (tx != rx) {
		uint32_t cur = tx > rx ? tx - rx : rx - tx;
		for (int k = 0; k < n; k++) {
			if (off[k] == cur)
				at = tx > rx ? k + 1 : -(k + 1);
		}
	}
	for (at += dir; at >= -n && at <= n; at += dir) {
		uint32_t hz = at == 0 ? rx : at > 0 ? rx + off[at - 1] : rx - off[-at - 1];
		if (at == 0 || (board_tx_band(rx) >= 0 && board_tx_band(hz) == board_tx_band(rx))) {
			radio_req_vfo_tx(at == 0 ? 0 : hz);
			break;
		}
	}
	entry_cancel();
}

static bool split_commit(void)
{
	if (ui_st.entry_len == 0)
		return true;	// nothing typed: as Up / Down left it
	uint32_t hz = ui_freq_entry_hz(ui_st.entry_digits, ui_st.entry_len);
	if (hz == 0)
		return false;
	if (!board_in_band(hz, true)) {
		ui_toast(TR(QUICK_TOAST_CANT_TX_THERE, "Can't transmit there"));
		return false;
	}
	radio_req_vfo_tx(hz);
	entry_cancel();
	return true;
}

// The NAC editor (quick tile 3 on P25, ADR 009 3.5): three hex digits in Home's entry digits, the cursor in
// entry_len (both free while quick settings are open). Up / Down step the digit under the cursor through 0 to F; a
// typed digit 0 to 9 takes its place and moves the cursor on, wrapping
static const char hexd[] = "0123456789ABCDEF";

#if CONFIG_P25
static void nac_open(uint16_t nac)
{
	for (int i = 0; i < 3; i++)
		ui_st.entry_digits[i] = hexd[(nac >> (8 - 4 * i)) & 0xFu];
	ui_st.entry_digits[3] = 0;
	ui_st.entry_len = 0;
}
#endif

static uint8_t nac_digit(char c)
{
	return (uint8_t)(c >= 'A' ? c - 'A' + 10 : c - '0');
}

static void nac_step(int8_t dir)
{
	char *d = &ui_st.entry_digits[ui_st.entry_len % 3u];
	*d = hexd[(nac_digit(*d) + 16 + dir) & 0xFu];
}

static void nac_type(int digit)
{
	ui_st.entry_digits[ui_st.entry_len % 3u] = (char)('0' + digit);
	ui_st.entry_len = (uint8_t)((ui_st.entry_len + 1u) % 3u);
}

#if CONFIG_P25
static uint16_t nac_value(void)
{
	return (uint16_t)(nac_digit(ui_st.entry_digits[0]) << 8 | nac_digit(ui_st.entry_digits[1]) << 4 |
		nac_digit(ui_st.entry_digits[2]));
}
#endif

static void quick_change(uint8_t kind, int8_t dir)
{
	switch (kind) {
	case QT_POWER:
		radio_req_power(dir);
		break;
	case QT_SQUELCH:
		if ((dir > 0 && view->squelch < 9) || (dir < 0 && view->squelch > 0))
			radio_req_squelch(dir);
		break;
	case QT_TONE:
		ui_st.tone_edit = tones_step(&ui_st.tone_edit, dir);
		radio_req_tone(ui_st.tone_target, ui_st.tone_edit);
		break;
	case QT_SPLIT:
		split_step(dir);
		break;
	case QT_CC:
	case QT_M17_CAN: {	// both 0 to 15
		int c = ui_st.cc_edit + dir;
		ui_st.cc_edit = (uint8_t)(c < 0 ? 15 : c > 15 ? 0 : c);
		break;
	}
	case QT_P25_NAC:
		nac_step(dir);
		break;
#if CONFIG_YSF
	case QT_DGID: {
		int g = ui_st.dgid_edit + dir;
		ui_st.dgid_edit = (uint8_t)(g < 0 ? 99 : g > 99 ? 0 : g);
		break;
	}
#endif
	case QT_BRIGHTNESS: {
		int b = ui_st.brightness + dir * 10;
		ui_st.brightness = (uint8_t)(b < 10 ? 10 : b > 100 ? 100 : b);
		break;
	}
	default:
		break;
	}
	dirty = true;
}

static void quick_close_editor(void)
{
	uint8_t kind = ui_quick_kind(ui_st.quick_focus, view);
	if (kind == QT_SPLIT && ui_st.quick_edit && !split_commit())
		return;		// the editor stays open on what was typed
	if (kind == QT_CC && ui_st.quick_edit && !ui_svc_dmr_color_code(ui_st.cc_edit))
		ui_toast(TR(WHY_COLOR_CODE_NOT_IN_BUILD, "Color code: not in this build"));
	if (kind == QT_BRIGHTNESS)
		ui_svc_setting_set(UI_SET_BRIGHTNESS, ui_st.brightness);
#if CONFIG_YSF
	if (kind == QT_DGID && ui_st.quick_edit)
		(void)ui_svc_ysf_dgid(ui_st.dgid_edit, view->vfo ? 0 : view->channel_number);
#endif
#if CONFIG_P25
	if (kind == QT_P25_NAC && ui_st.quick_edit) {
		(void)ui_svc_setting_set(UI_SET_P25_NAC, nac_value());
		entry_cancel();
	}
#endif
#if CONFIG_M17
	if (kind == QT_M17_CAN && ui_st.quick_edit)
		(void)ui_svc_setting_set(UI_SET_M17_CAN, ui_st.cc_edit);
#endif
	ui_st.quick_edit = false;
}

static void quick_unavailable(uint8_t kind)
{
	switch (kind) {
	case QT_TONE:
	case QT_BANDWIDTH:
		ui_toast(view->ch.mode == RADIO_MODE_DMR ?
			TR(QUICK_WHY_FM_ONLY_DMR_CHANNEL, "FM only: this is a DMR channel") :
			view->ch.mode == RADIO_MODE_P25 ? TR(QUICK_WHY_FM_ONLY_P25_CHANNEL, "FM only: this is a P25 channel") :
			view->ch.mode == RADIO_MODE_NXDN ? TR(QUICK_WHY_FM_ONLY_NXDN_CHANNEL, "FM only: this is NXDN") :
			view->ch.mode == RADIO_MODE_YSF ? TR(QUICK_WHY_FM_ONLY_YSF_CHANNEL, "FM only: this is YSF") :
			view->ch.mode == RADIO_MODE_M17 ? TR(QUICK_WHY_FM_ONLY_M17_CHANNEL, "FM only: this is M17") :
			view->ch.mode == RADIO_MODE_DSTAR ? TR(QUICK_WHY_FM_ONLY_DSTAR_CHANNEL, "FM only: this is D-STAR") :
			TR(WHY_NOT_IN_BUILD, "Not in this build"));
		break;
	case QT_PRIVACY: ui_toast(TR(WHY_PRIVACY_NOT_IN_BUILD, "Privacy: not in this build")); break;
	case QT_SCAN: ui_toast(TR(WHY_SCAN_NOT_IN_BUILD, "Scan: not in this build")); break;
	case QT_MODE: ui_toast(TR(WHY_VFO_ONE_MODE_IN_BUILD, "VFO: one mode in this build")); break;
	case QT_TO_VFO: ui_toast(TR(WHY_VFO_NOT_IN_BUILD, "VFO: not in this build")); break;
	case QT_VOX: ui_toast(TR(WHY_VOX_NOT_ON_RADIO_YET, "VOX: not on this radio yet")); break;
#if CONFIG_YSF
	case QT_YSF_VOICE: ui_toast(TR(QUICK_WHY_YSF_VW_NOT_IN_BUILD, "VW: not in this build")); break;
#endif
#if CONFIG_NXDN
	case QT_NXDN_RATE:
		ui_toast(ui_nxdn_stored_channel(view) ? TR(TALK_TOAST_NXDN_SET_IN_CHANNEL, "NXDN: set in the channel") :
			 TR(QUICK_WHY_NXDN_RATE_NOT_ON_RADIO, "This rate: not on this radio"));
		break;
#endif
	case QT_SPLIT:
		ui_toast(view->vfo ? TR(WHY_VFO_NOT_IN_BUILD, "VFO: not in this build") :
			TR(QUICK_TOAST_TX_FREQ_IN_CHANNEL, "TX freq: set in the channel"));
		break;
	case QT_TALKGROUP:	// a stored channel's own target (the picker needs DMR's contacts: always so in Crucible)
		ui_toast(view->ch.mode == RADIO_MODE_P25 ? TR(TALK_TOAST_P25_SET_IN_CHANNEL, "P25: set in the channel") :
			TR(TALK_TOAST_NXDN_SET_IN_CHANNEL, "NXDN: set in the channel"));
		break;
	case QT_P25_NAC: ui_toast(TR(TALK_TOAST_P25_SET_IN_CHANNEL, "P25: set in the channel")); break;
	case QT_M17_CAN:
	case QT_M17_TARGET: ui_toast(TR(QUICK_TOAST_M17_SET_IN_CHANNEL, "M17: set in the channel")); break;
	default: ui_toast(TR(WHY_NOT_IN_BUILD, "Not in this build")); break;
	}
}

// Quick tile 5's action, on its own so a side key set to Monitor toggle runs the very same code: FM latches
// the squelch open (or closes it again), DMR, NXDN and P25 turn digital monitor on or off. kind is QT_MONITOR or
// QT_HEAR_ALL
static void quick_monitor(uint8_t kind)
{
#if CONFIG_DMR
	if (kind == QT_HEAR_ALL) {
		if (ui_svc_hear_all(!ui_st.hear_all)) {
			ui_st.hear_all = !ui_st.hear_all;
			ui_toast(dmon_text(ui_st.hear_all));
		} else {
			quick_unavailable(kind);
		}
		return;
	}
#endif
	if (!ui_svc_monitor(!view->monitor))
		quick_unavailable(kind);
}

// A side key set to Monitor toggle: tile 5 of the quick settings, kept to the channel's mode (also in the VFO, where
// the tile is TX freq and the monitor stays on its key)
void ui_monitor_toggle(void)
{
	quick_monitor(radio_dmon_mode(&view->ch) ? QT_HEAR_ALL : QT_MONITOR);
}

// A side key set to Talkaround/Rev: a duplex channel's repeat, talkaround and reverse in turn, no reverse on DMR
// (radio-features.md 6.3), with a toast of the status strip's word for the one now in effect
void ui_split_key(void)
{
	if (!view->split_ok) {
		ui_toast(TR(HOME_TOAST_KEY_NOT_USED, "Not used here"));
		return;
	}
	if (view->state == RS_TX)
		return;
	uint8_t next = (uint8_t)((view->split + 1) % RADIO_SPLIT_COUNT);
	if (next == RADIO_SPLIT_REVERSE && view->ch.mode == RADIO_MODE_DMR)
		next = RADIO_SPLIT_OFF;
	radio_req_split(next);
	ui_toast(ui_split_word(next));
}

#if CONFIG_YSF
// A side key set to DG-ID up or DG-ID down (KEYFN_YSF_DGID_UP / _DOWN): the DG-ID one step, 0 to 99 and round, through
// the request quick settings' DG-ID tile sends, from the DG-ID it starts its editor on. Off a YSF channel nothing
// changes. After lyra XE1POC's fork's DG-ID side keys (60da789c, CREDITS.md)
static void ysf_dgid_step(int dir)
{
	if (view->ch.mode != RADIO_MODE_YSF) {
		ui_toast(TR(KEYFN_TOAST_YSF_DGID_ONLY, "DG-ID needs a YSF channel"));
		return;
	}
	int g = view->ysf.tx_dgid + dir;
	uint8_t next = (uint8_t)(g < 0 ? RADIO_YSF_DGID_MAX : g > RADIO_YSF_DGID_MAX ? 0 : g);
	if (!ui_svc_ysf_dgid(next, view->vfo ? 0 : view->channel_number))
		return;
	static char msg[12];	// the toast keeps the pointer
	sbuf_t b;
	sb_init(&b, msg, sizeof msg);
	sb_str(&b, "DG-ID ");	// the term itself is never translated (QUICK_LABEL_DGID)
	sb_u32(&b, next, 2);
	ui_toast(msg);
}
#endif

static void quick_activate(int tile)
{
	char label[20], value[12];
	ui_st.quick_focus = (uint8_t)tile;
	uint8_t kind = ui_quick_kind(tile, view);
	if (!ui_quick_tile(tile, view, &ui_st, label, sizeof label, value, sizeof value)) {
		quick_unavailable(kind);
		return;
	}
	switch (kind) {
	case QT_BANDWIDTH: {
		bool wide = view->ch.bw != RADIO_BW_25K;
		radio_req_bandwidth(wide ? RADIO_BW_25K : RADIO_BW_12K5);
		ui_toast(wide ? TR(QUICK_TOAST_BANDWIDTH_25_KHZ, "Bandwidth 25 kHz") :
			TR(QUICK_TOAST_BANDWIDTH_12_5_KHZ, "Bandwidth 12.5 kHz"));
		break;
	}
	case QT_TONE: {
		bool same = view->ch.tx_tone.type == view->ch.rx_tone.type &&
			(view->ch.tx_tone.type == TONE_NONE || view->ch.tx_tone.value == view->ch.rx_tone.value);
		ui_st.tone_target = same ? RADIO_TONE_BOTH : RADIO_TONE_TX;
		ui_st.tone_edit = view->ch.tx_tone;
		ui_st.quick_edit = true;
		ui_toast(TR(QUICK_TOAST_TONE_KEYS, "Up/Dn tone  # TX/RX"));
		break;
	}
	case QT_TO_VFO:
		copy_to_vfo();
		break;
#if CONFIG_YSF
	case QT_YSF_ROOMS:
		ui_rooms_open();
		break;
#endif
	case QT_SPLIT:
		entry_cancel();
		ui_st.quick_edit = true;	// the hint row says what Up / Down and the digits do
		break;
	case QT_MODE: {
		// FM, DMR, P25, NXDN, YSF, M17, D-STAR in turn: the air modes where the board runs them (the view may change at
		// once: the host simulator)
		uint32_t feat = ui_svc_features();
		bool p25 = (feat & UI_FEAT_P25) != 0, nxdn = (feat & UI_FEAT_NXDN) != 0, ysf = (feat & UI_FEAT_YSF) != 0;
		bool m17 = (feat & UI_FEAT_M17) != 0, dstar = (feat & UI_FEAT_DSTAR) != 0;
		uint8_t m = view->ch.mode;
		uint8_t to = m == RADIO_MODE_FM ? RADIO_MODE_DMR :
			m == RADIO_MODE_DMR && p25 ? RADIO_MODE_P25 :
			(m == RADIO_MODE_DMR || m == RADIO_MODE_P25) && nxdn ? RADIO_MODE_NXDN :
			(m == RADIO_MODE_DMR || m == RADIO_MODE_P25 || m == RADIO_MODE_NXDN) && ysf ? RADIO_MODE_YSF :
			m != RADIO_MODE_FM && m != RADIO_MODE_M17 && m != RADIO_MODE_DSTAR && m17 ? RADIO_MODE_M17 :
			m != RADIO_MODE_FM && m != RADIO_MODE_DSTAR && dstar ? RADIO_MODE_DSTAR :
			RADIO_MODE_FM;
		static char msg[12];	// the toast keeps the pointer
		sbuf_t b;
		if (to != RADIO_MODE_FM && (view->am || view->bcast)) {
			ui_toast(view->am ? TR(QUICK_WHY_AM_ONLY_AIR_BAND, "AM only in the air band") :
				TR(QUICK_WHY_FM_ONLY_BROADCAST, "FM only in the broadcast band"));
			break;
		}
		if (!ui_svc_mode(to)) {
			quick_unavailable(kind);
			break;
		}
		sb_init(&b, msg, sizeof msg);
		sb_str(&b, "VFO: ");	// the VFO keeps its mode; a mode's name is never translated
		sb_str(&b, ui_mode_name(to));
		ui_toast(msg);
		break;
	}
	case QT_MONITOR:
		quick_monitor(kind);
		break;
	case QT_VOX:
		if (ui_svc_vox(!view->vox_on))
			ui_toast(view->vox_on ? TR(QUICK_TOAST_VOX_OFF, "VOX off") :
				TR(QUICK_TOAST_VOX_ON, "VOX on: speak to transmit"));
		else
			quick_unavailable(kind);
		break;
	case QT_SCAN:
#if CONFIG_DUAL_WATCH
		ui_dual_key();		// tile 7 is Dual watch; a zone scan is in Tools > Scan
#else
		ui_scan_toggle();
#endif
		break;
#if CONFIG_DMR
	case QT_TIMESLOT: {
		uint8_t ts = view->dmr.ts ? view->dmr.ts : view->ch.timeslot;
		if (ui_svc_dmr_timeslot(ts == 2 ? 1 : 2))
			ui_toast(view->vfo ? (ts == 2 ? TR(QUICK_TOAST_TIMESLOT_1, "Timeslot 1") :
				TR(QUICK_TOAST_TIMESLOT_2, "Timeslot 2")) :
				ts == 2 ? TR(QUICK_TOAST_TIMESLOT_1_FOR_NOW, "Timeslot 1 for now") :
					TR(QUICK_TOAST_TIMESLOT_2_FOR_NOW, "Timeslot 2 for now"));
		else
			quick_unavailable(kind);
		break;
	}
	case QT_CC:
		ui_st.cc_edit = view->dmr.active ? view->dmr.cc : view->ch.color_code;
		ui_st.quick_edit = true;
		break;
#if CONFIG_YSF
	case QT_DGID:
		ui_st.dgid_edit = view->ysf.tx_dgid;
		ui_st.quick_edit = true;
		break;
	case QT_YSF_VOICE: {
		// VW goes to DN, anything else to VW: DN stays the default, V/D mode 1 is set in Settings or the channel.
		// The VFO's is stored; a channel's lasts until another channel (radio_ysf params)
		bool vw = view->ysf.voice != YSF_CP_VOICE_VW;
		bool chan = !view->vfo;
		if (!ui_svc_ysf_voice(vw ? YSF_CP_VOICE_VW : YSF_CP_VOICE_DN, chan ? view->channel_number : 0))
			quick_unavailable(kind);
		else if (vw)
			ui_toast(chan ? TR(QUICK_TOAST_YSF_VW_CHANNEL, "VW on this channel for now") :
				TR(QUICK_TOAST_YSF_VW, "YSF voice: VW"));
		else
			ui_toast(TR(QUICK_TOAST_YSF_DN, "YSF voice: DN"));
		break;
	}
#endif
#if CONFIG_NXDN
	case QT_NXDN_RATE: {
		// The radio default's rate, stored: the VFO and channels in NXDN for now run on it (ui_quick_tile refused
		// a stored NXDN channel and a rate the board can't run)
		// From the rate shown (RAM), which can differ from the stored one after debug link op 43: the tile flips what runs
		bool fast = (view->nxdn.flags & RADIO_NXDN_9600) == 0;
		if (ui_svc_setting_set(UI_SET_NXDN_RATE, fast))
			ui_toast(fast ? TR(QUICK_TOAST_NXDN_9600, "NXDN 9600 bit/s") : TR(QUICK_TOAST_NXDN_4800, "NXDN 4800 bit/s"));
		else
			quick_unavailable(kind);
		break;
	}
#endif
	case QT_HEAR_ALL:
		quick_monitor(kind);
		break;
#if CONFIG_P25
	case QT_P25_NAC:
		nac_open(view->p25.tx_nac);
		ui_st.quick_edit = true;
		break;
#endif
#if CONFIG_NXDN || CONFIG_P25
	case QT_TALKGROUP:
		ui_push(SCR_PICKER, 0);
		break;
#endif
#if CONFIG_M17
	case QT_M17_CAN:
		ui_st.cc_edit = (uint8_t)ui_svc_setting_get(UI_SET_M17_CAN);
		ui_st.quick_edit = true;
		break;
	case QT_M17_TARGET:
#if CONFIG_UI_SETTINGS
		ui_push(SCR_M17_TARGET, 0);
#else
		ui_toast(TR(WHY_NOT_IN_BUILD, "Not in this build"));	// no Settings, no typing
#endif
		break;
#endif
	case QT_PRIVACY:
		if (ui_svc_privacy(!ui_st.privacy)) {
			ui_st.privacy = !ui_st.privacy;
			ui_toast(ui_st.privacy ? TR(QUICK_TOAST_PRIVACY_ON_FOR_NOW, "Privacy on for now") :
				TR(QUICK_TOAST_PRIVACY_OFF, "Privacy off"));
		} else {
			ui_toast(TR(QUICK_WHY_NO_PRIVACY_KEY, "No privacy key: set one in Settings > Privacy"));
		}
		break;
	case QT_TALK_TO:
		ui_push(SCR_PICKER, 0);
		break;
#endif
#if CONFIG_TX_POWER_MENU
	case QT_POWER:
		ui_push(SCR_POWER, 0);
		break;
#else
	case QT_POWER: {
		// Use the second level as the middle stop when the factory default is already an endpoint.
		uint8_t hi = board.power_count ? (uint8_t)(board.power_count - 1u) : 0;
		uint8_t mid = board.power_default;
		if (board.power_count >= 3u && (mid == 0 || mid >= hi))
			mid = 1u;
		uint8_t next = view->power < mid ? mid : view->power < hi ? hi : 0;
		for (int n = next - view->power; n != 0; n += n > 0 ? -1 : 1)
			radio_req_power(n > 0 ? 1 : -1);
		static char msg[16];
		sbuf_t b;
		sb_init(&b, msg, sizeof msg);
		sb_str(&b, TR(QUICK_TOAST_POWER, "Power "));
		sb_str(&b, ui_power_name(next, view->ch.tx_hz));
		ui_toast(msg);
		break;
	}
#endif
	default:	// value tiles: squelch, brightness
		ui_st.quick_edit = true;
		break;
	}
	dirty = true;
}

bool ui_quick_key(const input_event_t *ev)
{
	bool press = ev->gesture == GESTURE_PRESS;
	int d = digit_of(ev);
	uint8_t kind = ui_quick_kind(ui_st.quick_focus, view);
	if (is_nav(ev)) {
		for (int i = steps(ev); i > 0; i--) {
			if (ui_st.quick_edit)
				quick_change(kind, nav_dir(ev));
			else
				ui_st.quick_focus = (uint8_t)((ui_st.quick_focus + UI_QUICK_TILES - focus_dir(ev)) % UI_QUICK_TILES);
		}
		dirty = true;
		return true;
	}
	if (d >= 0 && (press || ev->gesture == GESTURE_LONG)) {
		if (ui_st.quick_edit && kind == QT_SQUELCH) {
			for (int n = d - view->squelch; n != 0; n += n > 0 ? -1 : 1)
				radio_req_squelch(n > 0 ? 1 : -1);
			ui_st.quick_edit = false;
		} else if (ui_st.quick_edit && kind == QT_SPLIT) {
			if (ui_st.entry_len >= UI_ENTRY_MAX)
				ui_toast(TR(QUICK_TOAST_ALL_DIGITS_TYPED, "All digits typed: OK sets TX"));
			else
				(void)ui_freq_entry_digit(ui_st.entry_digits, &ui_st.entry_len, (char)('0' + d));
		} else if (ui_st.quick_edit && kind == QT_P25_NAC) {
			nac_type(d);
		} else if (ui_st.quick_edit && (kind == QT_CC || kind == QT_M17_CAN)) {
			int c = ui_st.cc_edit * 10 + d;
			ui_st.cc_edit = (uint8_t)(ui_st.cc_edit < 2 && c <= 15 && ui_st.cc_edit != 0 ? c : d);
#if CONFIG_YSF
		} else if (ui_st.quick_edit && kind == QT_DGID) {
			int g = ui_st.dgid_edit * 10 + d;	// two digits; a third starts again
			ui_st.dgid_edit = (uint8_t)(ui_st.dgid_edit != 0 && ui_st.dgid_edit < 10 && g <= 99 ? g : d);
#endif
		} else if (ui_st.quick_edit && kind == QT_BRIGHTNESS) {
			ui_st.brightness = (uint8_t)(d == 0 ? 100 : d * 10);
			quick_close_editor();
		} else if (d == 0) {
			ui_st.quick_edit = false;
			ui_push(SCR_SETTINGS, 0);
		} else {
			ui_st.quick_edit = false;
			quick_activate(d - 1);
		}
		dirty = true;
		return true;
	}
	switch (ev->action) {
	case ACT_CONTEXT:
		if (press && ui_st.quick_edit && kind == QT_TONE) {
			// Tone (both) -> TX -> RX -> both; the editor starts from that direction's tone
			ui_st.tone_target = ui_st.tone_target == RADIO_TONE_BOTH ? RADIO_TONE_TX :
				ui_st.tone_target == RADIO_TONE_TX ? RADIO_TONE_RX : RADIO_TONE_BOTH;
			ui_st.tone_edit = ui_st.tone_target == RADIO_TONE_RX ? view->ch.rx_tone : view->ch.tx_tone;
			ui_toast(ui_st.tone_target == RADIO_TONE_BOTH ?
				TR(QUICK_TOAST_TONE_RX_AND_TX, "Tone for RX and TX") :
				ui_st.tone_target == RADIO_TONE_TX ? TR(QUICK_TOAST_TONE_TX_ONLY, "Tone for TX only") :
					TR(QUICK_TOAST_TONE_RX_ONLY, "Tone for RX only"));
		} else if (press) {
			ui_toast(TR(TOAST_NO_ACTIONS_HERE, "No actions here"));
		}
		return true;
	case ACT_SELECT:
		if (ev->gesture == GESTURE_LONG) {
			if (ui_st.quick_edit)
				quick_close_editor();
			if (!ui_st.quick_edit)	// a value the editor refused (Split's TX) keeps it open, unsaved
				ui_try_save_channel();
		} else if (press && ui_st.quick_edit) {
			quick_close_editor();
		} else if (press) {
			quick_activate(ui_st.quick_focus);
		}
		return true;
	case ACT_BACK:
		// BACK closes quick settings, an open editor included (its value is already in effect); in Split it first
		// takes back the TX digits typed
		if (press && ui_st.quick_edit && kind == QT_SPLIT && ui_st.entry_len > 0) {
			ui_st.entry_digits[--ui_st.entry_len] = 0;
			dirty = true;
		} else if (press) {
			if (ui_st.quick_edit)
				quick_close_editor();
			ui_pop();
		}
		return true;
	case ACT_QUICK:
		if (press) {
			if (ui_st.quick_edit)
				quick_close_editor();
			else
				ui_pop();
		}
		return true;
	default:
		return false;
	}
}

void ui_quick_draw(void)
{
	ui_draw_quick(view, &ui_st);
}

// --- Diagnostics and emergency ---

void ui_diag_draw(void)
{
#if CONFIG_DIAG
	ui_draw_diag(view, input_raw_keys(), input_encoder_total(), ui_st.diag_first);
#endif
}

bool ui_diag_key(const input_event_t *ev)
{
#if CONFIG_DIAG
	if (ev->action == ACT_QUICK && ev->gesture == GESTURE_PRESS) {
		ui_st.diag_first = ui_diag_next_page(ui_st.diag_first);	// * pages through the board's lines
		return true;
	}
	if (ev->action == ACT_BACK || ev->action == ACT_SELECT)
		return false;
	if (ev->action >= ACT_DIGIT_0 && ev->action <= ACT_DIGIT_9 && !view->vfo)
		return false;	// no Find from here
	return ui_home_key(ev);	// channel, VFO digits and side keys still work underneath (bench checks)
#else
	(void)ev;
	return false;
#endif
}

void ui_volume_draw(void)
{
	ui_draw_volume(view, &ui_st);
}

// Up / Down, the encoder: one step. Back and OK close it (so does a pause, ui_app_tick)
bool ui_volume_key(const input_event_t *ev)
{
	int dir = 0;
	if (ev->action == ACT_ENC_STEP) {
		dir = ev->value > 0 ? 1 : ev->value < 0 ? -1 : 0;
	} else if (ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_REPEAT) {
		if (ev->action == ACT_NAV_UP || ev->action == ACT_NAV_RIGHT)
			dir = 1;
		else if (ev->action == ACT_NAV_DOWN || ev->action == ACT_NAV_LEFT)
			dir = -1;
	}
	if (dir != 0) {
		int v = ui_st.volume + dir;
		v = v < 0 ? 0 : v > RADIO_VOLUME_MAX ? RADIO_VOLUME_MAX : v;
		if (v != ui_st.volume) {
			ui_st.volume = (uint8_t)v;
			ui_svc_setting_set(UI_SET_VOLUME, v);
		}
		return true;
	}
	if (ev->gesture == GESTURE_PRESS && (ev->action == ACT_SELECT || ev->action == ACT_BACK)) {
		ui_pop();
		return true;
	}
	return false;
}

#if CONFIG_DMR_TRUNK
void ui_incoming_call_draw(void)
{
	static char name[CODEPLUG_NAME_LEN + 1];
	(void)ui_contact_name(view->t3.ring_src, false, name);
	ui_draw_incoming_call(view, &ui_st, name);
}

bool ui_incoming_call_key(const input_event_t *ev)
{
	if (ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS)
		ui_svc_t3_reject();
	return true;
}
#endif

void ui_emergency_draw(void)
{
	ui_draw_emergency(view, &ui_st, emerg_id, emerg_name);
}

bool ui_emergency_key(const input_event_t *ev)
{
	if (ev->gesture != GESTURE_PRESS)
		return false;
	if (ev->action == ACT_SELECT) {
		ui_svc_emergency_dismiss();
		ui_pop();
		ui_toast(TR(EMERG_TOAST_ACKNOWLEDGED, "Emergency acknowledged"));
		return true;
	}
	if (ev->action == ACT_CONTEXT) {
		ui_target_t t;
		memset(&t, 0, sizeof t);
		t.id = emerg_id;
		strcpy(t.name, emerg_name);
		ui_svc_emergency_dismiss();
		ui_pop();
		ui_open_actions(&t);
		return true;
	}
	return false;
}

// --- hotspot mode (the host link drives the radio; a screen of its own replaces the others) ---
#if CONFIG_HOTSPOT
static hotspot_view_t hs_view;
static ui_hs_calls_t hs_calls;	// kept across sessions: the core keeps its last call too, so it is never new again
static uint32_t hs_stop_until;	// OK pressed once: a second OK before this stops the hotspot

static bool in_hotspot(void)
{
	return hostlink_mode() == HOSTLINK_HOTSPOT || view->hotspot;
}

static void hs_stop(void)
{
	hostlink_hotspot_exit();
	hs_diag = false;
	hs_stop_until = 0;
	ui_toast(TR(HOTSPOT_TOAST_STOPPED, "Hotspot stopped"));
}

// One OK asks, a second one stops: the network loses the hotspot at once, and OK is the key pressed most. A long BACK
// is held on purpose and stops at once
static void hotspot_key(const input_event_t *ev)
{
	bool press = ev->gesture == GESTURE_PRESS;
	bool armed = hs_stop_until != 0 && (int32_t)(hs_stop_until - now) > 0;
	hs_stop_until = 0;
	if (ev->action == ACT_BACK && ev->gesture == GESTURE_LONG) {
		hs_stop();
	} else if (ev->action == ACT_SELECT && press) {
		if (armed) {
			hs_stop();
		} else {
			hs_stop_until = now + TOAST_MS;		// as long as the question shows
			ui_toast(TR(HOTSPOT_TOAST_OK_AGAIN_STOPS, "OK again to stop"));
		}
	} else if (ev->action == ACT_QUICK && press) {
		hs_diag = !hs_diag;
	} else if (press && !(hs_diag && ev->action == ACT_BACK)) {
		ui_toast(TR(HOTSPOT_TOAST_ON_OK_STOPS, "Hotspot on: OK stops it"));
	}
}
#endif

// --- the generic list screen ---

static void list_item(const ui_scr_def_t *d, uint16_t i, ui_item_t *it)
{
	it->label[0] = it->value[0] = 0;
	it->num = 0;
	it->flags = 0;
	d->item(i, it);
}

static void list_move(const ui_scr_def_t *d, int8_t dir)
{
	ui_frame_t *f = &stack[sp];
	uint16_t n = d->count();
	if (n == 0)
		return;
	// Down the list = NAV_DOWN (dir -1); skip text rows, wrap around
	for (uint16_t tries = 0; tries < n; tries++) {
		f->focus = (uint16_t)(dir < 0 ? (f->focus + 1u) % n : (f->focus + n - 1u) % n);
		ui_item_t it;
		list_item(d, f->focus, &it);
		if (!(it.flags & UI_ITEM_INFO))
			break;
	}
	update_focus_target();
	dirty = true;
}

#if MENU_GRID_ICONS
// Moving about a grid. A radio with left and right keys: they step through the tiles, and up and down change the row.
// Without them, as a knob does anywhere, up and down step through the tiles (list_move)
static bool grid_key(const ui_scr_def_t *d, const input_event_t *ev)
{
	if (!(d->flags & SF_GRID) || !ui_grid_on() || (ev->gesture != GESTURE_PRESS && ev->gesture != GESTURE_REPEAT &&
						       ev->gesture != GESTURE_LONG))
		return false;
	ui_frame_t *f = &stack[sp];
	uint16_t n = d->count();
	if (ev->action == ACT_NAV_LEFT || ev->action == ACT_NAV_RIGHT) {
		list_move(d, ev->action == ACT_NAV_RIGHT ? -1 : 1);
		return true;
	}
	if ((ev->action != ACT_NAV_UP && ev->action != ACT_NAV_DOWN) || !ui_has_action(ACT_NAV_LEFT) || n == 0)
		return false;
	// By where the tiles are: a key no entry has leaves a gap, stepped over
	uint8_t at[UI_GRID_TILES];
	memset(at, 0xFF, sizeof at);
	uint8_t here = 0;
	for (uint16_t i = 0; i < n; i++) {
		ui_item_t it;
		list_item(d, i, &it);
		if (it.num >= '1' && it.num <= '9') {
			at[it.num - '1'] = (uint8_t)i;
			if (i == f->focus)
				here = (uint8_t)(it.num - '1');
		}
	}
	for (unsigned row = 0; row < UI_GRID_TILES / UI_GRID_COLUMNS; row++) {
		here = (uint8_t)((here + (ev->action == ACT_NAV_DOWN ? UI_GRID_COLUMNS : UI_GRID_TILES - UI_GRID_COLUMNS)) % UI_GRID_TILES);
		if (at[here] != 0xFF) {
			f->focus = at[here];
			break;
		}
	}
	update_focus_target();
	dirty = true;
	return true;
}
#endif

// Inlined into its one caller: as a call of its own its frame stacked under a list row's select (Tools > APRS, down
// to a crash report) and set the ui task's deepest chain (stack-check.md)
static inline __attribute__((always_inline)) bool list_key(const ui_scr_def_t *d, const input_event_t *ev)
{
	ui_frame_t *f = &stack[sp];
	bool press = ev->gesture == GESTURE_PRESS;
	int dg = digit_of(ev);
	uint16_t n = d->count != NULL ? d->count() : 0;
	if (f->focus >= n && n > 0)
		f->focus = (uint16_t)(n - 1);
	if (is_nav(ev)) {
		for (int i = steps(ev); i > 0; i--)
			list_move(d, focus_dir(ev));
		return true;
	}
	if (dg >= 0 && (press || ev->gesture == GESTURE_LONG)) {
		if (d->flags & SF_FILTER) {
			filter_type((char)('0' + dg));
			return true;
		}
		if (d->flags & SF_NUMBERED) {
			for (uint16_t i = 0; i < n; i++) {
				ui_item_t it;
				list_item(d, i, &it);
				if (it.num == '0' + dg) {
					f->focus = i;
					update_focus_target();
					if (it.flags & UI_ITEM_DIM)
						d->select(i, false);	// explains why it isn't available
					else
						d->select(i, false);
					return true;
				}
			}
		}
		ui_toast(TR(LIST_TOAST_NO_ITEM_NUMBER, "No item with that number"));
		return true;
	}
	switch (ev->action) {
	case ACT_SELECT:
		if (n == 0 || d->select == NULL) {
			if (press || ev->gesture == GESTURE_LONG)
				ui_toast(ev->gesture == GESTURE_LONG ?
					TR(LIST_TOAST_NOTHING_TO_SAVE, "Nothing to save here") :
					TR(LIST_TOAST_NOTHING_TO_OPEN, "Nothing to open"));
			return true;
		}
		if (press || ev->gesture == GESTURE_LONG)
			d->select(f->focus, ev->gesture == GESTURE_LONG);
		return true;
	case ACT_CONTEXT:
		if (!press)
			return false;
		if (d->context != NULL && n > 0)
			d->context(f->focus);
		else
			ui_toast(TR(TOAST_NO_ACTIONS_HERE, "No actions here"));
		return true;
	case ACT_BACK:
		if (!press)
			return false;
		if ((d->flags & SF_FILTER) && filter_keys[0]) {
			filter_type(0);	// BACK deletes the last key typed first
			return true;
		}
		ui_pop();
		return true;
	default:
		return false;
	}
}

static const char *list_title_name(const ui_scr_def_t *d)
{
	return d->title != NULL ? d->title() : NULL;
}

// Out of line, as ui_app_key below: inlined into the UI task, their locals sat under every chain the task runs
__attribute__((noinline)) static void list_draw(const ui_scr_def_t *d)
{
	ui_frame_t *f = &stack[sp];
	static char header[24];
	ui_list_t l;
	memset(&l, 0, sizeof l);
	l.prefix = tr(d->prefix);	// a screen definition's text is a key (TRN): translated here
	l.name = list_title_name(d);
	l.count = d->count();
	l.focus = f->focus;
	l.top = &f->top;
	l.item = d->item;
	l.empty = tr(d->empty);
	l.hint = (d->flags & SF_HINT_FN) ? d->hint_fn() : tr(d->hint);
	l.body = d->body != NULL ? d->body() : NULL;
	if ((d->flags & SF_FILTER) && filter_keys[0]) {
		sbuf_t b;
		sb_init(&b, header, sizeof header);
		sb_str(&b, TR(LIST_TITLE_FIND, "Find: "));
		sb_str(&b, filter_keys);
		sb_chr(&b, '_');
		l.header = header;
		if (l.count == 0)
			l.empty = TR(LIST_EMPTY_NO_MATCH, "No match: Back deletes a key");
	}
	if (d->flags & SF_FIND) {
#if CONFIG_HOME_KEYS
		if (home_keys && ui_find_query()[0] == '\0')	// opened from Home's # menu
			l.empty = TR(HOMEKEYS_HINT_TYPE, "Type a name or number");
#endif
		sbuf_t b;
		sb_init(&b, header, sizeof header);
		sb_str(&b, TR(LIST_TITLE_FIND, "Find: "));
		sb_str(&b, ui_find_query());
		sb_chr(&b, '_');
		l.header = header;
	}
#if MENU_GRID_ICONS
	if ((d->flags & SF_GRID) && ui_grid_on()) {
		ui_draw_grid(view, &ui_st, &l);
		return;
	}
#endif
	ui_draw_list(view, &ui_st, &l);
}

// --- the app ---

#if CONFIG_DMR_ROAMING
static uint32_t roams_seen;	// radio_view_t.roam.roams last tick (a change: "Moved to")
static bool roams_known;
#endif

#if CONFIG_REPEATER_OPERATION
static uint8_t repeater_reply_seen;
#endif

void ui_app_init(void)
{
#if CONFIG_REPEATER_OPERATION
	repeater_reply_seen = 0;
#endif
#if CONFIG_UI_SETTINGS && CONFIG_KEY_ASSIGN
	ui_menus_keys_reset();
#endif
#if CONFIG_DMR_ROAMING
	roams_known = false;
#endif
	view = &view_none;
#if CONFIG_DUAL_WATCH
	radio_view = NULL;
#endif
	memset(&ui_st, 0, sizeof ui_st);
#if CONFIG_HOTSPOT
	memset(&hs_calls, 0, sizeof hs_calls);
	hs_stop_until = 0;
#endif
	ui_st.volbar = -1;
	ui_st.volbar_b = -1;
#if CONFIG_VOLUME_BAR
	knob_seen = -1;
	knob_b_seen = -1;
#endif
	wake_req = false;
#if CONFIG_DUAL_WATCH
	ui_dual_reset();
#endif
	recent_n = 0;
#if CONFIG_HEARD_LIST
	ui_heard_clear();
#endif
#if CONFIG_DMR
	recent_seen_ms = 0;
	recent_tx = false;
#endif
	ev_head = ev_tail = 0;
	sp = 0;
	stack[0].scr = SCR_HOME;
#if CONFIG_RSSI_GRAPH
	ui_rssi_reset();
#endif
	for (uint8_t id = 0; id < UI_SET_COUNT; id++)
		ui_svc_apply(id, ui_svc_setting_get(id));
	static const uint8_t ui_ids[] = { UI_SET_HINTS, UI_SET_LARGE_TEXT, UI_SET_AUTO_LOCK_S, UI_SET_BRIGHTNESS,
					  UI_SET_ALIAS_SHOW, UI_SET_PTT_LOCKED, UI_SET_HEAR_ALL_DEFAULT, UI_SET_MESSAGE_TONE,
					  UI_SET_UPDOWN_HOME, UI_SET_HOLD_UPDOWN, UI_SET_LABEL_FIRST, UI_SET_LOW_BATTERY, UI_SET_AUTO_OFF_MIN, UI_SET_THEME, UI_SET_ACCENT,
					  UI_SET_STRIP, UI_SET_VIBRATE, UI_SET_VOLUME, UI_SET_LANGUAGE,
					  UI_SET_KNOB_WHEN_LOCKED,
#if CONFIG_HOME_KEYS
					  UI_SET_HOME_KEYS,
#endif
#if MENU_GRID_ICONS
					  UI_SET_MENU_LIST,
#endif
#if CONFIG_SCAN
					  UI_SET_SCAN_DISPLAY,
#endif
#if CONFIG_DUAL_WATCH
					  UI_SET_DUAL_TALK_BACK,
#endif
	};
	for (uint8_t i = 0; i < sizeof ui_ids; i++)
		ui_apply_setting(ui_ids[i], ui_svc_setting_get(ui_ids[i]));
	knob_power_on();
	lock_armed = false;
	knob_last = -1;
	ptt_held = false;
	off_warned = power_off_due = batt_warned = false;
#if CONFIG_DMR
	hear_all_key = 0;
	hear_all_scanned = false;
	hear_all_dual[0] = hear_all_dual[1] = 0;
#endif
	has_quick_key = ui_has_action(ACT_QUICK);
	has_unlock_key = has_quick_key || ui_has_action(ACT_BACK);
	has_context_key = ui_has_action(ACT_CONTEXT);
	// ui_app_tick builds it again each tick, in the language in use then
	str_copy(home_hint, sizeof home_hint, home_hint_keys());
	ui_st.home_hint = home_hint;
#if CONFIG_CRASH_SCREEN
	ui_crash_reset();
#endif
	dirty = true;
}

uint8_t ui_app_brightness(void) { return ui_st.brightness; }

#if CONFIG_BACKLIGHT_TEST
// The backlight tests hold the light: the UI task's dim and off times and key wake-ups leave it alone while held
static int16_t backlight_hold = -1;
static bool backlight_reapply;

void ui_backlight_hold(int16_t percent)
{
	if (percent < 0 && backlight_hold >= 0)
		backlight_reapply = true;	// the tests wrote the board behind the task's back: it writes its level again
	backlight_hold = percent;
}

int16_t ui_app_backlight_hold(void) { return backlight_hold; }

bool ui_app_take_backlight_reapply(void)
{
	bool r = backlight_reapply;
	backlight_reapply = false;
	return r;
}
#endif
bool ui_app_power_off_due(void) { return power_off_due; }

#if CONFIG_RSSI_GRAPH
bool ui_app_rssi_graph_open(void)
{
	return stack[sp].scr == SCR_RSSI_GRAPH && !view->hotspot;
}
#endif

static uint16_t clamp_u16(int32_t v) { return (uint16_t)(v < 0 ? 0 : v > 0xFFFF ? 0xFFFF : v); }

// The settings the UI acts on itself (at start-up and on each change in Settings)
void ui_apply_setting(uint8_t id, int32_t v)
{
	switch (id) {
#if CONFIG_RX_EXT
	case UI_SET_RX_EXT:
		if (v != 0)
			ui_toast(TR(SET_TOAST_RX_PAST_BANDS, "Receive only. Sensitivity not rated"));
		break;
#endif
	case UI_SET_BRIGHTNESS: ui_st.brightness = (uint8_t)(v >= 10 && v <= 100 ? v : 100); break;
	case UI_SET_HINTS: ui_st.hints = v != 0; break;
#if CONFIG_SCAN
	case UI_SET_SCAN_DISPLAY: ui_st.scan_last_caller = v == 1; break;
#endif
	case UI_SET_LARGE_TEXT: ui_st.large_text = v != 0; break;
	case UI_SET_AUTO_LOCK_S: ui_st.auto_lock_s = clamp_u16(v); break;
	case UI_SET_ALIAS_SHOW: ui_st.alias_show = v != 0; break;
	case UI_SET_HEAR_ALL_DEFAULT:
		ui_st.hear_all_default = v != 0;
#if CONFIG_DMR
		hear_all_key = 0;
		hear_all_scanned = false;	// turned on during a zone scan: on from now for the rest of it
		hear_all_dual[0] = hear_all_dual[1] = 0;	// ... or a dual watch: each side at its next look
#endif
		break;
	case UI_SET_MESSAGE_TONE: ui_st.message_tone = v != 0; break;
	case UI_SET_VIBRATE: ui_st.vibrate = v != 0; break;
#if CONFIG_DUAL_WATCH
	case UI_SET_DUAL_TALK_BACK: ui_st.dual.talk_back = v != 0; break;
#endif
	case UI_SET_VOLUME: ui_st.volume = (uint8_t)(v >= 0 && v <= RADIO_VOLUME_MAX ? v : RADIO_VOLUME_DEFAULT); break;
	case UI_SET_KNOB_WHEN_LOCKED:
		ui_st.knob_lock = v == 0;	// Off: the knob does nothing while the keys are locked
		ui_svc_volume_hold(ui_st.locked && ui_st.knob_lock);
		break;
	case UI_SET_UPDOWN_HOME: ui_st.updown = (uint8_t)(v >= 0 && v <= 2 ? v : 0); break;
	case UI_SET_KNOB_HOME:
		ui_st.knob_home = (uint8_t)v;
		if (!knob_sticky()) {	// the new default is the job now; sticky keeps the chosen one
			ui_st.knob = ui_st.knob_home;
			ui_st.knob_channels = false;
		}
		break;
	case UI_SET_KNOB_STICKY:
		if (v && !ui_st.knob_sticky)	// turned on: the job now is the one kept
			ui_svc_setting_set(UI_SET_KNOB_JOB, ui_st.knob);
		ui_st.knob_sticky = v != 0;
		break;
	case UI_SET_HOLD_UPDOWN:
		ui_st.hold_updown = (uint8_t)(v >= 0 && v <= (int32_t)UI_HOLD_UPDOWN_NOTHING ? v : UI_HOLD_UPDOWN_SCAN);
		break;
#if CONFIG_HOME_KEYS
	case UI_SET_HOME_KEYS: home_keys = v != 0; break;
#endif
#if MENU_GRID_ICONS
	case UI_SET_MENU_LIST: ui_grid_set(v == 0); break;
#endif
	case UI_SET_LABEL_FIRST: ui_st.label_first = v != 0; break;
	case UI_SET_LOW_BATTERY: ui_st.low_batt_pct = (uint8_t)(v >= 0 && v <= 50 ? v : 15); batt_warned = false; break;
	case UI_SET_AUTO_OFF_MIN: ui_st.auto_off_min = clamp_u16(v); off_warned = false; break;
	case UI_SET_PTT_LOCKED:
		ui_st.ptt_locked = v != 0;
		ui_svc_ptt_block(ui_st.locked && !ui_st.ptt_locked);
		break;
	case UI_SET_THEME:
		ui_theme_set((uint8_t)v);
		break;
	case UI_SET_ACCENT:
		ui_accent_set((uint8_t)v);
		break;
	case UI_SET_STRIP:
		ui_strip_set(v != 0);
		break;
	case UI_SET_LANGUAGE:
		if (!lang_set(lang_find(v)))
			lang_set(LANG_ENGLISH);	// a language this image was built without
#if CONFIG_LANG_ZH
		ui_layout_init();		// a line of Chinese needs the 16 px font (ui_screens.c)
#endif
		break;
	default:
		return;
	}
	dirty = true;
}

bool ui_app_key_while_dark(const input_event_t *ev)
{
	// PTT and Monitor are live keys; Emergency sends only its long press, so a dark screen must not eat it
	return ev->action == ACT_PTT || ev->action == ACT_MONITOR || ev->action == ACT_MONITOR_HOLD ||
	       ev->action == ACT_EMERGENCY;
}

static bool emergency_key(const input_event_t *ev)
{
	if (ev->action != ACT_EMERGENCY || ev->gesture != GESTURE_LONG)
		return false;
	bool on = ui_svc_emergency_active();	// the radio core's state: a cancel over the debug link counts too
	if (!(ui_svc_features() & UI_FEAT_EMERGENCY)) {
		ui_toast(TR(WHY_EMERGENCY_NOT_IN_BUILD, "Emergency: not in this build"));
	} else if (!ui_svc_emergency(!on)) {
		ui_toast(TR(EMERG_WHY_NEEDS_DMR_AND_ID, "Emergency needs a DMR channel and ID"));
	} else {
		ui_toast(!on ? TR(EMERG_TOAST_SENT, "EMERGENCY sent: hold again to cancel") :
			TR(EMERG_TOAST_CANCELED, "Emergency canceled"));
	}
	return true;
}

// A key mapped to the power level (Settings > Keys): the next level, wrapping, and a toast with it on any screen, so a
// screen without a power chip (the satellite screen) still says what the radio now transmits at (Regula u68)
static void power_key(void)
{
	if (board.power_count == 0u)
		return;
	const radio_view_t *rv = ui_view();
	uint8_t next = (uint8_t)((rv->power + 1u) % board.power_count);
	radio_req_power(1);
	static char msg[24];
	sbuf_t b;
	sb_init(&b, msg, sizeof msg);
	sb_str(&b, TR(QUICK_TOAST_POWER, "Power "));
	sb_str(&b, ui_power_name(next, rv->ch.tx_hz));
	ui_toast(msg);
}

#if CONFIG_DMR
// Back to the channel's own talkgroup (Back on Home's talk target part) with a toast naming it, "Default: TG 51 ..."
// as a talkgroup step to it says: its TX contact, else its RX group list's first talkgroup, else TG 9 (dmr-voice.md 2)
__attribute__((noinline)) static void talk_default(void)	// its target stays off ui_app_key's frame
{
	static char msg[48];
	char name[32];
	contact_t c;
	ui_target_t t;
	memset(&t, 0, sizeof t);
	t.id = 9u;
	t.group = true;
	uint16_t def = codeplug_channel_talk_contact(&view->ch);
	if (def && codeplug_contact(def, &c)) {
		t.id = c.id;
		t.group = c.type != CONTACT_PRIVATE;
		strcpy(t.name, c.name);
	}
	ui_svc_talk_to(0, false, UI_TALK_DEFAULT);
	ui_sb_target(name, sizeof name, &t);
	sbuf_t b;
	sb_init(&b, msg, sizeof msg);
	const char *words = TR(TALK_TOAST_DEFAULT, "Default: ");
	sb_str(&b, words);
	sb_str(&b, name);
	ui_toast(msg);
#if CONFIG_VOICE_PROMPTS
	say_target(words, name);
#endif
}

#endif


// A side key set to call back (keyassign.h): talk for now to the last call heard, its talkgroup for a group call and
// its caller for a private one; during a call, the call playing (dmr-voice.md 2, "call back"). Pressed again while
// the talk target is that call's, it goes back to the channel's own talkgroup (ADR 010 D4)
__attribute__((noinline)) static void call_back_key(void)	// its target stays off ui_app_key's frame
{
	ui_target_t t;
	memset(&t, 0, sizeof t);
	bool found = false;
#if CONFIG_DMR
	const radio_dmr_view_t *d = &view->dmr;
	if (view->ch.mode == RADIO_MODE_DMR && view->state == RS_RX && (d->state == RDMR_RX || d->state == RDMR_RX_OTHER)) {
		t.group = d->call.group;
		t.id = t.group ? d->call.dst : d->call.src;
		if (!ui_contact_name(t.id, t.group, t.name) && !t.group)
			strcpy(t.name, d->call.src_name);
		found = true;
	}
#endif
	for (uint8_t i = 0; !found && i < ui_recent_count(); i++) {
		const ui_recent_t *r = ui_recent_get(i);
		if (r->out || ui_recent_ysf(r))
			continue;
		if (!CONFIG_DMR || view->ch.mode != RADIO_MODE_DMR) {
			ui_toast(TR(HOME_WHY_CALL_BACK_DMR_ONLY, "Call back: DMR only"));
			return;
		}
		t.group = r->group;
		t.id = r->group ? r->dst : r->src;
		if (!ui_contact_name(t.id, t.group, t.name) && !r->group)
			strcpy(t.name, r->name);
		found = true;
	}
	if (!found) {
		ui_toast(TR(EMPTY_NO_CALLS_HEARD, "No calls heard yet"));
		return;
	}
	t.saved = t.name[0] != 0;
#if CONFIG_DMR
	if (target_manual() && d->target_id == t.id && d->target_private == !t.group) {
		talk_default();
		return;
	}
#endif
	ui_talk(&t, false);
}

// The talk target picker opens on DMR, and on NXDN and P25 where the radio default runs (ADR 009 3.7); else a toast
// says why
static bool talk_picker_ok(void)
{
	uint8_t m = view->ch.mode;
	if (CONFIG_DMR && m == RADIO_MODE_DMR)
		return true;
#if CONFIG_DMR && CONFIG_NXDN
	if (m == RADIO_MODE_NXDN) {
		if (ui_nxdn_on_settings(view))
			return true;
		ui_toast(TR(TALK_TOAST_NXDN_SET_IN_CHANNEL, "NXDN: set in the channel"));
		return false;
	}
#endif
#if CONFIG_DMR && CONFIG_P25
	if (m == RADIO_MODE_P25) {
		if (ui_p25_on_settings(view))
			return true;
		ui_toast(TR(TALK_TOAST_P25_SET_IN_CHANNEL, "P25: set in the channel"));
		return false;
	}
#endif
	ui_toast(TR(TALK_WHY_DMR_NXDN_P25_ONLY, "Talk target: DMR, NXDN and P25 only"));
	return false;
}

__attribute__((noinline)) void ui_app_key(const input_event_t *ev)
{
	// A contextual Select key keeps every screen's normal OK behavior. Only an idle Home hold selects A/B.
	bool select_ab = ev->action == ACT_SELECT_AB;
	input_event_t select_ev;
	if (select_ab) {
		select_ev = *ev;
		select_ev.action = ACT_SELECT;
		ev = &select_ev;
	}
#if CONFIG_DUAL_WATCH
	// The UI task refreshes the radio's view before a key, in place: where the last tick left the view on it (the
	// receiver was on the selected channel), the receiver may be on the other one now. The selected channel's
	// settings again, so VFO digits typed on B don't open Find while the receiver is on A's channel (#1013)
	if (radio_view != NULL)
		view = ui_dual_view(radio_view);
#endif
	// A programmed home key (P1, P2: board.home_keys): its function on Home, its own action everywhere else. Home is
	// the bottom of the stack, not while a frequency is typed there, and not while the keys are locked: the key's own
	// long press still unlocks (a long QUICK), whatever its long press does on Home
	input_event_t home_ev;
	if (ev->action >= ACT_HOME_KEY_1 && ev->action <= ACT_HOME_KEY_4) {
		bool home = sp == 0 && !ui_st.entry && !ui_st.locked;
		home_ev = *ev;
		home_ev.action = ui_svc_home_key(ev->action, ev->gesture, home);
		if (home && home_ev.action == ACT_CONTEXT && ev->gesture != GESTURE_PRESS && ui_context_on_hold()) {
			// The CONTEXT key's press does another function on Home and its hold is left at Default: the hold is
			// the Context actions there, so Home keeps them (the talk target is a key function of its own)
			if (ev->gesture == GESTURE_REPEAT)
				return;
			home_ev.gesture = GESTURE_PRESS;
		}
		if (home_ev.action == ACT_NONE)
			return;
		ev = &home_ev;
	}
	dirty = true;
	last_key_ms = now;
	last_use_ms = now;
	off_warned = false;
#if CONFIG_VOICE_PROMPTS
	// A new key stops the prompt playing (voice-prompts.md 10). Not PTT (the radio stops it itself), not Monitor or
	// Monitor (hold) (listening isn't a new command), not the keys that ask for a prompt, not the release or the repeat
	// of a key already down
	if (ev->gesture != GESTURE_UP && ev->gesture != GESTURE_REPEAT && ev->action != ACT_PTT &&
	    ev->action != ACT_MONITOR && ev->action != ACT_MONITOR_HOLD && ev->action != ACT_SAY_AGAIN &&
	    ev->action != ACT_SAY_STATUS)
		ui_svc_say_stop();
	if (ev->gesture != GESTURE_UP && ev->action != ACT_PTT)
		say_moved = true;	// the next tick says what the key changed (say_screen)
#endif
#if CONFIG_KEY_ASSIGN
	// A live key as Monitor: also while the keys are locked, and before the screens that hold radio actions back, so
	// its release always gets through
	if (ev->action == ACT_MONITOR_HOLD) {
		monitor_hold_key(ev);
		return;
	}
#endif
	if (ev->action == ACT_PTT && ev->gesture == GESTURE_DOWN && ui_st.locked && !ui_st.ptt_locked) {
		// The input layer kept this press from the radio (Settings > Key lock > PTT when locked)
		ui_svc_beep(UI_BEEP_ERROR);
		ui_toast(has_quick_key ? TR(LOCK_TOAST_PTT_OFF_HOLD_STAR, "PTT is off while locked: hold * to unlock") :
			TR(LOCK_TOAST_PTT_OFF_HOLD_BACK, "PTT is off while locked: hold Back to unlock"));
		return;
	}
	bool lock_key = has_quick_key ? (ev->action == ACT_QUICK && ev->gesture == GESTURE_LONG && (sp == 0 || ui_st.locked)) :
		(ev->action == ACT_BACK && ev->gesture == GESTURE_LONG && ui_st.locked);
	// A board whose OK hold is held OK locks with long BACK from Home instead (board.lock_on_back)
	if (board.lock_on_back && ev->action == ACT_BACK && ev->gesture == GESTURE_LONG && (sp == 0 || ui_st.locked))
		lock_key = true;
	// A radio with no key lock (board.no_key_lock, a mobile): no hold locks, and those holds reach the screen as presses
	// below. A side key set to key lock still does, and then a held QUICK unlocks, as the lock toast says
	if (board_no_key_lock())
		lock_key = lock_key && ui_st.locked;
	// A side key set to key lock (keyassign.h) locks and unlocks on a press or a long press, as long QUICK does
	if (ev->action == ACT_LOCK && (ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_LONG))
		lock_key = true;
#if CONFIG_MIC_TEST
	// The tester holds the receiver: radio actions (Emergency, the monitor, a mode or channel key) wait until it
	// closes. PTT goes to the radio core, which ignores it meanwhile
	if (stack[sp].scr == SCR_MIC_TEST && ev->action != ACT_BACK && ev->action != ACT_SELECT &&
	    ev->action != ACT_PTT && ev->action != ACT_ENC_STEP && !is_nav(ev) && !lock_key)
		return;
#endif
#if CONFIG_P25_PARROT
	// Keep the diagnostic on screen and skip radio actions, including Emergency. PTT still tracks the key state.
	if (stack[sp].scr == SCR_P25_PARROT && ev->action != ACT_BACK && ev->action != ACT_SELECT &&
	    ev->action != ACT_PTT && !is_nav(ev) && !lock_key)
		return;
#endif
	// The monitor key on DMR, NXDN and P25 (radio_dmon_mode): a short press toggles digital monitor (the radio core
	// does it on the release; the view follows). Its hold function (value 1 on the long press) runs there only: on FM
	// holding the key is the squelch break (#19). The radio task outranks this one and gets the edge first, so the
	// view at the release may already be toggled: the toast inverts the latch as it was at the press, when the core
	// leaves it alone
#if CONFIG_DMR
	if (ev->action == ACT_MONITOR && ev->gesture == GESTURE_DOWN)
		dmon_at_press = view->dmr.hear_all_latch;
	if (ev->action == ACT_MONITOR && ev->gesture == GESTURE_UP && ev->value == 0 &&
	    radio_dmon_mode(&view->ch) && !view->monitor)
		ui_toast(dmon_text(!dmon_at_press));
#endif
	if (ev->gesture == GESTURE_LONG && ev->value != 0 && !radio_dmon_mode(&view->ch))
		return;
	if (ev->action == ACT_PTT)
		ptt_held = ev->gesture == GESTURE_DOWN;	// PTT sends only DOWN and UP (raw edges)
	if (ev->action == ACT_PTT || ev->action == ACT_MONITOR || ev->action == ACT_TONE_BURST)
		return;		// the input layer already sent these to the radio
	// While PTT keys the radio the digit keys do nothing: no Find, channel entry or speed dial under the TX screen.
	// On FM with DTMF the input task gives them (and * and #) to the radio core instead and they never get here
	// (radio-features.md 3.7). A transmission the radio starts by itself (an APRS beacon) leaves them alone: the user
	// may be typing a frequency or a filter
	if (ptt_held && view->state == RS_TX && ev->action >= ACT_DIGIT_0 && ev->action <= ACT_DIGIT_9)
		return;
	// A/B in dual watch retunes both receivers: its beep goes after the switch (the radio task takes requests in
	// order), as a retune inside a beep can let the receiver's noise through the speaker
	bool ab = CONFIG_DUAL_WATCH && ev->action == ACT_AB && ev->gesture == GESTURE_PRESS && !ui_st.locked;
	if ((ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_LONG) && !ab)
		ui_svc_beep(UI_BEEP_KEY);
	if (emergency_key(ev))
		return;
	// Key lock: only long QUICK (and PTT, MONITOR, emergency) get through
	// Long * locks only from Home (principles 3): in a menu it would lock the keys mid-task, and in text entry a slow *
	// is a delete. It unlocks from anywhere (auto lock can lock with a menu open)
	bool typing = stack[sp].scr == SCR_TEXT || stack[sp].scr == SCR_APRS_TO ||
		stack[sp].scr == SCR_MESSAGE_TEXT;
#if UI_GRID_ENTRY
	typing = typing || stack[sp].scr == SCR_GRID_TEXT;
#endif
	if (ui_st.locked) {
		if (lock_key) {
			set_locked(false);
			ui_toast(TR(LOCK_TOAST_UNLOCKED, "Keys unlocked"));
		} else if (ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_LONG || ev->action == ACT_ENC_STEP) {
			ui_toast(locked_text(has_quick_key));
		}
		return;
	}
	if (lock_key && (has_quick_key || board.lock_on_back || ev->action == ACT_LOCK)) {
		set_locked(true);
		ui_toast(locked_text(true));
		return;
	}
	// A radio with no key lock: a held QUICK is a QUICK press, and a held CONTEXT off a DMR channel a CONTEXT press, so
	// a keypad with Down and Up on * and # (a mobile's hand mic) reaches Quick and Context from their holds. On a DMR
	// channel a held CONTEXT stays the talk target picker, as everywhere. Not while typing, where a held * deletes
	input_event_t held;
	if (board_no_key_lock() && ev->gesture == GESTURE_LONG && !typing &&
			(ev->action == ACT_QUICK || (ev->action == ACT_CONTEXT && !(CONFIG_DMR && view->ch.mode == RADIO_MODE_DMR)))) {
		held = *ev;
		held.gesture = GESTURE_PRESS;
		ev = &held;
	}
#if CONFIG_HOTSPOT
	if (in_hotspot()) {
		if (ab)
			ui_svc_beep(UI_BEEP_KEY);	// no switch here: the beep held back above goes now
		hotspot_key(ev);
		return;
	}
#endif
#if CONFIG_DMR_TRUNK
	if (stack[sp].scr == SCR_INCOMING_CALL) {
		if (ab)
			ui_svc_beep(UI_BEEP_KEY);	// no switch from here either
		(void)ui_scr[SCR_INCOMING_CALL]->key(ev);
		return;
	}
#endif
	if (select_ab && ev->gesture == GESTURE_LONG && sp == 0 && !ui_st.entry) {
		if (ptt_held || view->state == RS_TX)
			return;
#if CONFIG_DUAL_WATCH
		if (ui_st.dual.on) {
			ui_dual_ab_key();
			return;
		}
#if CONFIG_VFO
		if (view->vfo) {
			radio_req_vfo_swap();
			return;
		}
#endif
#endif
		ui_toast(TR(HOME_WHY_AB_NEEDS_VFO_OR_DUAL, "A/B: use VFO or dual watch"));
		return;
	}
	// Long BACK = Home from anywhere; long CONTEXT = the talk target picker (P3; as the keycap and the AnyTone radios)
	if (ev->action == ACT_BACK && ev->gesture == GESTURE_LONG) {
		if (stack[sp].scr == SCR_DISCARD)
			return;
		bool text_open = false;
		for (uint8_t i = sp; i > 0; i--)
			text_open |= stack[i].scr == SCR_TEXT;
		for (uint8_t i = sp; i > 0; i--) {
			if (ui_menus_home_leave(stack[i].scr, text_open)) {
				ui_push(SCR_DISCARD, 0);
				return;
			}
		}
		ui_go_home();
		return;
	}
	if (ev->action == ACT_CONTEXT && ev->gesture == GESTURE_LONG) {
		if (talk_picker_ok() && stack[sp].scr != SCR_PICKER)
			ui_push(SCR_PICKER, 0);
		return;
	}
	if (ev->action == ACT_TALK_TARGET && (ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_LONG)) {
		if (talk_picker_ok())
			ui_push(SCR_PICKER, 0);
		return;
	}
	// A reassigned side key (core/input/keyassign.h): the same on a press and a long press, on any screen
	if (ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_LONG) {
		switch (ev->action) {
#if CONFIG_REPEATER_OPERATION
		case ACT_TALKAROUND:
		case ACT_REPEATER_REVERSE: {
			uint8_t operation = ev->action == ACT_TALKAROUND ? RADIO_REPEATER_TALKAROUND : RADIO_REPEATER_REVERSE;
			radio_req_repeater_operation(view->repeater_operation == operation ? RADIO_REPEATER_NORMAL : operation);
			return;
		}
#endif
		case ACT_POWER:
			power_key();
			return;
		case ACT_ZONE_UP:
		case ACT_ZONE_DOWN:
			zone_step(ev->action == ACT_ZONE_UP ? 1 : -1);
			return;
		case ACT_SCAN:
			ui_scan_toggle();
			return;
		case ACT_SCAN_SKIP:
			ui_scan_skip();
			return;
		case ACT_LCD_REDRAW:
			return;	// retired diagnostic action; never turn it into an LCD reset
#if CONFIG_LCD_CLOCK
		case ACT_LCD_RESET:
			if (board.display != NULL && board.display->request_reset != NULL) {
				board.display->request_reset();
				gfx_invalidate();
			}
			return;
#endif
		case ACT_MONITOR_TOGGLE:
			ui_monitor_toggle();
			return;
		case ACT_SPLIT:
			ui_split_key();
			return;
#if CONFIG_DUAL_WATCH
		case ACT_DUAL_WATCH:
			ui_dual_key();
			return;
		case ACT_AB:
			ui_dual_ab_key();
			if (ab)
				ui_svc_beep(UI_BEEP_KEY);
			return;
#endif
		case ACT_CALL_BACK:
			call_back_key();
			return;
		case ACT_KNOB_ZONE:
			// A Selector toggle straight to Zone (kept for the key mappings that have it)
			if (!knob_selector()) {
				ui_toast(TR(HOME_TOAST_KNOB_NONE, "No knob on this radio"));
				return;
			}
			knob_set_job(UI_KNOB_ZONE);
			return;
		case ACT_SELECTOR_TOGGLE:
			selector_toggle_key();
			return;
#if CONFIG_DMR
		case ACT_TG_NEXT:
		case ACT_TG_PREV:
			talkgroup_step(ev->action == ACT_TG_NEXT ? 1 : -1);
			return;
#endif
#if CONFIG_YSF
		case ACT_YSF_ROOMS:
			ui_rooms_open();
			return;
		case ACT_YSF_DGID_UP:
		case ACT_YSF_DGID_DOWN:
			ysf_dgid_step(ev->action == ACT_YSF_DGID_UP ? 1 : -1);
			return;
#endif
#if CONFIG_SATELLITE_TLE
		case ACT_SATELLITE:
			satellite_key();
			return;
#endif
#if CONFIG_VOICE_PROMPTS
		case ACT_SAY_AGAIN:
		case ACT_SAY_STATUS:
			ui_svc_say(ev->action == ACT_SAY_AGAIN ? RADIO_SAY_AGAIN : RADIO_SAY_STATUS);
			return;
#endif
#if CONFIG_DMR
		case ACT_TALK_LABEL:
			// Saved like Settings > Display > Talkgroup name first, so the choice survives a power cycle
			ui_svc_setting_set(UI_SET_LABEL_FIRST, !ui_st.label_first);
			ui_apply_setting(UI_SET_LABEL_FIRST, !ui_st.label_first);
			ui_toast(ui_st.label_first ? TR(SET_LABEL_TG_NAME_FIRST, "Talkgroup name first") :
				TR(HOME_TOAST_TG_NUMBER_FIRST, "Talkgroup number first"));
			return;
#endif
		case ACT_VOLUME:
			if (!(ui_svc_features() & UI_FEAT_VOLUME))
				ui_toast(TR(HOME_TOAST_VOLUME_USE_KNOB, "Volume: use the knob"));
			else if (knob_job() == UI_KNOB_VOLUME && sp == 0) {
				// Knob is Volume: VOL does the knob's other job, the channel, until a pause or Back
				ui_st.knob_channels = !ui_st.knob_channels;
				ui_toast(ui_st.knob_channels ? TR(HOME_TOAST_KNOB_CHANNELS, "Knob: Channels") :
					 TR(HOME_TOAST_KNOB_VOLUME, "Knob: Volume"));
			} else if (stack[sp].scr == SCR_VOLUME)
				ui_pop();
			else
				ui_push(SCR_VOLUME, 0);
			return;
		case ACT_COPY_VFO:
			copy_to_vfo();
			return;
		case ACT_HOME_ZONE:
			// The codeplug's first zone: the CPS's zone order picks it (no setting; the settings record is full).
			// With no zone stored, All channels
#if CONFIG_DUAL_WATCH
			if (ui_dual_zone_home())
				return;
#endif
			zone_go(codeplug_zone_count() > 0 ? 0u : CODEPLUG_ZONE_ALL, true);
			return;
		default:
			break;
		}
	}
	// A VFO/MR key (its long press is COPY_VFO) or a side key set to VFO/Channel, on either slot
	if (ev->action == ACT_VFO_TOGGLE && (ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_LONG)) {
		vfo_key();
		return;
	}
	if (ev->action == ACT_USER_2 && ev->gesture == GESTURE_LONG) {
#if CONFIG_DUAL_WATCH
		ui_dual_key();		// long SK2: dual watch on / off
#else
		ui_scan_toggle();	// long SK2: scan on / off
#endif
		return;
	}
	if (ev->action == ACT_USER_2 && ev->gesture == GESTURE_PRESS) {
		ui_scan_toggle();
		return;
	}
	if (ev->action == ACT_USER_3 && ev->gesture == GESTURE_LONG) {
#if CONFIG_VOICE_PROMPTS
		ui_svc_say(RADIO_SAY_STATUS);	// long SK3: Say status
#else
		ui_toast(TR(WHY_VOICE_PROMPTS_NOT_IN_BUILD, "Voice prompts: not in this build"));
#endif
		return;
	}
	// In text entry * and # are the typewriter's keys, not quick settings or a banner's
	// A banner up: CONTEXT opens what it is about (not while a VFO frequency is typed: # tunes it, as OK)
	if (!typing && !ui_st.entry && ui_st.banner.kind != UI_BANNER_NONE && ev->action == ACT_CONTEXT && ev->gesture == GESTURE_PRESS &&
			ui_st.banner.kind != UI_BANNER_RESULT && ui_st.banner.kind != UI_BANNER_INFO) {
		banner_open();
		return;
	}
#if CONFIG_DMR_TRUNK
	if (!typing && view->t3.alerting && ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS) {
		ui_svc_t3_cancel();
		return;
	}
#endif
	// A banner that waits for the user is over every screen, not just Home: BACK hides it first, wherever it is
	if (!typing && ui_st.banner.kind != UI_BANNER_NONE && ui_st.banner.hold && ev->action == ACT_BACK &&
			ev->gesture == GESTURE_PRESS) {
		ui_st.banner.kind = UI_BANNER_NONE;
		dirty = true;
		return;
	}
	// QUICK opens quick settings from any screen; BACK returns to where the user was
	const ui_scr_def_t *d = ui_scr[stack[sp].scr];
	if (ev->action == ACT_QUICK && ev->gesture == GESTURE_PRESS && stack[sp].scr != SCR_QUICK &&
			stack[sp].scr != SCR_DIAG && stack[sp].scr != SCR_HOME && !typing &&
			!ON_BL_TEST()) {	// * steps the rate in the backlight tests
		ui_push(SCR_QUICK, 0);
		return;
	}
	if (d->key != NULL && d->key(ev))
		return;
	if (d->flags & SF_LIST) {
#if MENU_GRID_ICONS
		if (grid_key(d, ev))
			return;
#endif
		if (list_key(d, ev))
			return;
	} else if (ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS && sp > 0) {
		ui_pop();
		return;
	}
	if (ev->gesture == GESTURE_PRESS && ev->action != ACT_ENC_STEP)
		ui_toast(TR(HOME_TOAST_KEY_NOT_USED, "Not used here"));
}

// Auto power off (Settings > Power saving): after auto_off_min without a key press, a call, a scan or the hotspot, a
// banner a minute before, then the housekeeping task switches off (ui_app_power_off_due)
static void use_tick(const radio_view_t *v)
{
	if (v->state != RS_IDLE || v->scan != 0 || v->hotspot) {
		last_use_ms = now;
		off_warned = false;
	}
	if (ui_st.auto_off_min == 0 || power_off_due)
		return;
	uint32_t idle = now - last_use_ms, limit = (uint32_t)ui_st.auto_off_min * 60000u;
	if (!off_warned && idle + 60000u >= limit) {
		off_warned = true;
		banner(UI_BANNER_INFO, true, 0, TR(AUTOOFF_BANNER_IN_1_MIN, "Switching off in 1 min"),
			TR(AUTOOFF_BANNER_ANY_KEY_KEEPS_ON, "Any key keeps it on"));
		ui_svc_beep(UI_BEEP_ERROR);
	}
	if (idle >= limit)
		power_off_due = true;
}

// Low battery warning (Settings > Power saving): a banner when the battery falls to the level, again every 5 min while
// it stays there, with the low battery tone unless the radio core's own voltage warning has sounded (view.battery)
static void battery_tick(const radio_view_t *v)
{
	static char text[UI_BANNER_TEXT];
	uint8_t pct = ui_st.battery_pct;
	if (ui_st.low_batt_pct == 0 || pct == 0)
		return;
	if (pct >= ui_st.low_batt_pct + 3u) {
		batt_warned = false;	// charged again
		return;
	}
	if (pct > ui_st.low_batt_pct || (batt_warned && now - batt_warned_ms < 300000u))
		return;
	batt_warned = true;
	batt_warned_ms = now;
	sbuf_t b;
	sb_init(&b, text, sizeof text);
	sb_str(&b, TR(BATT_BANNER_BATTERY, "Battery "));
	sb_u32(&b, pct, 1);
	sb_str(&b, TR(BATT_PART_CHARGE_SOON, "%: charge soon"));
	banner(UI_BANNER_INFO, true, 0, text, NULL);
	if (v->battery == RADIO_BATT_OK)
		ui_svc_beep(UI_BEEP_BATTERY_LOW);
}

#if CONFIG_DMR
// Hear all by default (Settings > Talk & listen): latched on each time a channel with digital monitor is selected
// (radio_dmon_mode: DMR, conventional NXDN and P25, M17), and again when a temporary mode change makes it one. A zone
// scan asks for it once, so every digital stop hears all (the radio core carries it through the scan, #595), from
// wherever the scan started. Dual watch latches each side once per watch, at the receiver's first look at it (the core
// keeps each side's latch across hops, dual_keep), so BACK on a side keeps that side off for the rest of the watch and
// a side changed during the watch gets it. BACK on Home still turns it off: until the next channel, or for the rest of
// the scan. Not in the VFO (dmr-voice.md) or the hotspot, and not by a VFO scan passing through
static uint64_t hear_all_key_of(const radio_view_t *v)
{
	return ((uint64_t)(v->ch.mode + 1u) << 32) | ((uint32_t)v->zone_index << 16) | v->channel_number;
}

static void hear_all_tick(const radio_view_t *v)
{
	if (v->scan != SCAN_ZONE)
		hear_all_scanned = false;
	if (!ui_st.hear_all_default || !(ui_svc_features() & UI_FEAT_HEAR_ALL))
		return;
	if (v->scan == SCAN_ZONE) {
		if (!hear_all_scanned) {
			hear_all_scanned = true;
			if (!v->dmr.hear_all_latch)
				ui_svc_hear_all(true);	// the view's latch follows at the next digital stop
		}
		return;
	}
	bool here = !v->vfo && !v->hotspot && radio_dmon_mode(&v->ch);
	uint64_t key = here ? hear_all_key_of(v) : 0;
	if (v->scan == SCAN_DUAL) {
		uint8_t i = v->dual_at & 1u;	// the side the view shows now
		if (!here || key == hear_all_dual[i]) {
			if (!here)
				hear_all_dual[i] = 0;	// back on such a channel later in the watch: on again
			return;
		}
		// Latched already (before the watch, or by this side's request once the core took it), or the channel
		// the watch started on with its latch left as it was (on, or BACK before the watch): done for this watch
		if (v->dmr.hear_all_latch || key == hear_all_key) {
			hear_all_dual[i] = key;
			return;
		}
		// The core latches only while the receiver is still on side i, so a hop since this view latches nothing; the
		// next look at the side asks again. The latch then shows in the view, and the side counts as done
		ui_svc_hear_all_side(i);
		return;
	}
	if (v->scan != SCAN_OFF) {
		hear_all_dual[0] = hear_all_dual[1] = 0;
		return;
	}
	if (key != 0 && (key == hear_all_dual[0] || key == hear_all_dual[1]))
		hear_all_key = key;	// a dual watch stopped here: its latch, or BACK in it, stands
	hear_all_dual[0] = hear_all_dual[1] = 0;
	if (!here) {
		hear_all_key = 0;	// back on such a channel later: on again
		return;
	}
	if (key == hear_all_key)
		return;
	hear_all_key = key;
	if (!v->dmr.hear_all_latch && ui_svc_hear_all(true))
		ui_st.hear_all = true;
}
#endif

#define DMR_OFF_SHOW_MS	1500u	// "DMR modem off" after the modem has been off this long

// What the status strip says about USB (UI_USB_NET_*): IP while the network adapter waits for the computer, and
// the link arrows beside it once the computer has brought it up (hal_netif_t.up, the debug link's usb.net_up). Both change without a key press
// (a cable plugged in or out, an adapter the PC never set up going back to serial, usb-network.md 1)
#if CONFIG_USB_NETWORK && CONFIG_HOSTLINK
static uint8_t usb_net_state(void)
{
	if (!hostlink_network_mode())
		return UI_USB_NET_OFF;
	return board.netif->up() ? UI_USB_NET_UP : UI_USB_NET_WAIT;	// network mode implies board.netif
}
#endif

// The volume knob turned (the radio core's view.volume_knob, filtered there) while the keys are locked with Settings >
// Key lock > Knob when locked Off: the unlock hint, as for a key. The first reading after start-up only sets the reference
static void knob_moved(const radio_view_t *v)
{
	int16_t k = v->volume_knob;
	if (k < 0 || k == knob_last) {
		return;
	}
	bool first = knob_last < 0;
	knob_last = k;
	// Turning the knob while locked shows how to unlock, because the radio is ignoring the knob. A radio that can only
	// watch its knob can't ignore it (the volume still changes), so it shows nothing
	if (!first && ui_st.locked && ui_st.knob_lock && (ui_svc_features() & UI_FEAT_VOLUME_KNOB)) {
		ui_toast(locked_text(has_quick_key));
	}
}

// Shows the volume bar after the knob is turned (#354). The level is the one the radio core applied from the knob; on a
// radio that can't set the level (RVOL_NONE) it is the knob's position, or -1 if the knob isn't read. The level is taken
// from the radio's own view, not dual watch's per-side one. No bar for the first level after power-up, or when the debug
// link takes over the volume or gives it back. The bar also turns the backlight on, since the user is using the radio
//
// A radio with a second knob (side B's, view.volume_b >= 0) shows both bars stacked whichever knob turns; the side
// whose knob moved is marked. Side A's row shows the level in force (the debug link's too). A radio with one knob
// never gets there
#if CONFIG_VOLUME_BAR
__attribute__((noinline)) static void knob_tick(const radio_view_t *v)
{
	int8_t lvl = v->volume_src == RVOL_KNOB ? v->volume : v->volume_src == RVOL_NONE ? v->volume_knob : -1;
	int8_t lb = RFOUNDRY_VOLUME_B ? v->volume_b : -1;	// -1: no board in this build has one (hal_traits.h)
	bool moved_b = lb >= 0 && knob_b_seen >= 0 && lb != knob_b_seen;
	if ((lvl >= 0 && knob_seen >= 0 && lvl != knob_seen) || moved_b) {
		if (lb >= 0) {
			ui_st.volbar_b = (int8_t)radio_volume_step_of((uint8_t)lb);
			ui_st.volbar_side = moved_b ? 1u : 0u;
		}
		ui_st.volbar = (int8_t)(lvl >= 0 ? radio_volume_step_of((uint8_t)lvl) :
					v->volume >= 0 ? radio_volume_step_of((uint8_t)v->volume) : 0);
		volbar_until = now + VOLUME_MS;
		wake_req = true;
		dirty = true;
	}
	// The debug link took over (or the knob is gone): side A's old level is wrong. A two-knob radio keeps a bar side B
	// moved, with the debug link's level for A, as a turn of B then shows it
	if (lvl < 0 && ui_st.volbar >= 0) {
		int8_t a = !RFOUNDRY_VOLUME_B || ui_st.volbar_b < 0 || ui_st.volbar_side == 0 ? -1 :
			   (int8_t)(v->volume >= 0 ? radio_volume_step_of((uint8_t)v->volume) : 0);
		if (a != ui_st.volbar) {
			ui_st.volbar = a;
			dirty = true;
		}
	}
	knob_seen = lvl;
	knob_b_seen = lb;
}
#endif

// ui_app_tick's helpers below hold their locals in frames of their own: inlined, they all sat on the tick's frame,
// under every screen the tick pushes (the UI task's deepest chains)
__attribute__((noinline)) static void drain_events(void)
{
	while (ev_tail != ev_head) {
		ui_event_t ev = events[ev_tail];
		ev_tail = (uint8_t)((ev_tail + 1u) % UI_EVENTS);
		handle_event(&ev);
	}
}

__attribute__((noinline)) static void unread_tick(void)
{
	uint16_t unread = ui_svc_msg_unread();
	aprs_view_t aprs_view;
	if (ui_svc_aprs_view(&aprs_view))
		unread += aprs_view.unread;
	if (unread != ui_st.unread) {
		ui_st.unread = unread;
		dirty = true;
	}
}

// The hint names the last caller: "OK Menu  * Quick  # Joe"
__attribute__((noinline)) static void home_hint_tick(void)
{
	ui_target_t t;
	char name[12];
	sbuf_t b;
	sb_init(&b, home_hint, sizeof home_hint);
	sb_str(&b, home_hint_keys());
#if CONFIG_HOME_KEYS
	if (home_keys) {
		if (has_context_key) {
			sb_str(&b, "  # ");
			sb_str(&b, TR(HOMEKEYS_TITLE_DIAL, "Dial"));
		}
		return;
	}
#endif
	if (has_context_key && recent_n && caller_target(&t)) {
		sb_str(&b, "  # ");
		if (t.name[0]) {
			memcpy(name, t.name, sizeof name - 1);
			name[sizeof name - 1] = 0;
			char *sp_ = strchr(name, ' ');
			if (sp_ != NULL)
				*sp_ = 0;	// first word of the name
			sb_str(&b, name);
		} else {
			sb_u32(&b, t.id, 1);
		}
	}
}

void ui_app_set_view(const radio_view_t *v)
{
#if CONFIG_DUAL_WATCH
	radio_view = v;
	view = ui_dual_view(v);	// in dual watch, the selected channel's settings wherever the receiver is
#else
	view = v;
#endif
}

// Keep tick-only dual-pane scratch frames off the key-handling call chain under LTO (noinline: inlined, its frame,
// the events' banner text and buffers, sits under every key path as well)
__attribute__((noinline)) bool ui_app_tick(const radio_view_t *v, uint32_t now_ms)
{
	static uint32_t serial_seen;
	static uint8_t battery_seen;
	ui_app_set_view(v);
	now = now_ms;
	ui_st.now_ms = now_ms;
#if CONFIG_REPEATER_OPERATION
	if (repeater_reply_seen != v->repeater_reply_seq) {
		repeater_reply_seen = v->repeater_reply_seq;
		if (v->repeater_reply == RADIO_REPEATER_REFUSED) {
			ui_toast(TR(REPEATER_TOAST_UNAVAILABLE, "Repeater operation unavailable"));
		} else if (v->repeater_reply == view->repeater_operation) {
			ui_toast(v->repeater_reply == RADIO_REPEATER_REVERSE ? TR(KEYFN_VALUE_REPEATER_REVERSE, "Repeater reverse") :
				 v->repeater_reply == RADIO_REPEATER_TALKAROUND ? TR(KEYFN_VALUE_TALKAROUND, "Talkaround") :
				 TR(REPEATER_TOAST_NORMAL, "Repeater frequencies restored"));
		}
	}
#endif
#if CONFIG_SIGNAL_METER
	static bool signal_valid_seen;
	bool signal_valid = v->display_rssi_dbm != 0 && v->display_rssi_hz == v->ch.rx_hz &&
		now_ms - v->display_rssi_ms < 2000u;
	if (signal_valid != signal_valid_seen) {
		signal_valid_seen = signal_valid;
		dirty = true;
	}
#endif
#if CONFIG_MIC_TEST
	static uint32_t mic_test_draw_ms;
	if (stack[sp].scr == SCR_MIC_TEST) {
		if (ui_svc_mic_test_state() == MIC_TEST_REFUSED) {
			ui_pop();
			ui_toast(TR(MIC_TEST_UNAVAILABLE, "Not now: the radio is busy"));
		} else if (now_ms - mic_test_draw_ms >= 100u) {
			mic_test_draw_ms = now_ms;
			ui_dirty();
		}
	}
#endif
#if CONFIG_RSSI_GRAPH
	if (ui_app_rssi_graph_open())
		ui_rssi_tick(v, now_ms);	// the receiver's own view: in dual watch, the side it is on
#endif
#if CONFIG_YSF
	if (stack[sp].scr == SCR_ROOMS || stack[sp].scr == SCR_ROOM_LIST)
		ui_rooms_tick();
#endif
#if CONFIG_P25_PARROT
	static uint32_t parrot_draw_ms;
	if (stack[sp].scr == SCR_P25_PARROT) {
		if (ui_svc_p25_parrot_state() == P25_PARROT_REFUSED) {
			ui_pop();
			ui_toast(TR(P25_PARROT_UNAVAILABLE, "Unavailable"));
		} else if (now_ms - parrot_draw_ms >= 200u) {
			parrot_draw_ms = now_ms;
			ui_dirty();
		}
	}
#endif
#if CONFIG_VOLUME_BAR
	knob_tick(v);
#endif
#if CONFIG_VOICE_PROMPTS
	say_screen();
#endif
	ui_svc_poll();
	ui_svc_keys_poll();
#if CONFIG_HOME_KEYS
	ui_svc_home_keys_poll();
#endif
#if CONFIG_CALLER_DETAILS || CONFIG_P25_ID_LOOKUP || CONFIG_NXDN_ID_LOOKUP
	if (ui_svc_caller_poll(v))
		dirty = true;
#endif
#if CONFIG_ZONE_EDIT
	ui_svc_zone_poll();
#endif
#if CONFIG_SATELLITE_TLE
	ui_svc_satellite_poll();
	ui_satellite_passes_tick();
	ui_satellite_notice_tick();
#endif
#if CONFIG_CLOCK
	ui_clock_tick(now_ms);
#endif
#if CONFIG_CRASH_SCREEN
	ui_crash_tick(now_ms);
#endif
#if CONFIG_DMR_TRUNK
	if (stack[sp].scr == SCR_INCOMING_CALL) {
		if (v->t3.ring_src == 0)
			ui_pop();
	} else if (v->t3.ring_src != 0 && stack[sp].scr != SCR_EMERGENCY) {
		ui_push(SCR_INCOMING_CALL, 0);
		wake_req = true;
	}
	// Back on the trunked system from its fallback channel (dmr-trunking.md 12.5): the radio beeped, the toast names it
	static uint32_t backs_seen;
	if (v->t3.backs != backs_seen) {
		bool back = v->t3.backs > backs_seen && v->t3.sys != 0;
		backs_seen = v->t3.backs;
		char name[CODEPLUG_NAME_LEN + 1];
		if (back && ui_svc_t3_name((uint8_t)(v->t3.sys - 1u), name)) {
			static char msg[CODEPLUG_NAME_LEN + 32];	// the toast keeps the pointer
			sbuf_t b;
			sb_init(&b, msg, sizeof msg);
			sb_str(&b, TR(TRUNK_TOAST_BACK_ON, "Back on "));
			sb_str(&b, name);
			ui_toast(msg);
		}
	}
	// A short data poll from the menus that got no answer (dmr-trunking.md 7.6); an answer shows as a message
	static uint16_t poll_fails_seen;
	if (v->t3.poll_fails != poll_fails_seen) {
		if ((uint16_t)(v->t3.poll_fails - poll_fails_seen) < 0x8000u)
			ui_toast(TR(TRUNK_TOAST_POLL_NO_DATA, "Poll: no short data"));
		poll_fails_seen = v->t3.poll_fails;
	}
#endif

#if CONFIG_USB_NETWORK && CONFIG_HOSTLINK
	uint8_t usb_net = usb_net_state();
	if (usb_net != ui_st.usb_net) {
		ui_st.usb_net = usb_net;
		dirty = true;
	}
#endif

	drain_events();
#if CONFIG_ZONE_WRITE
	// The codeplug changed (a zone edit's job, an import, a CPS write): the screens holding a zone index follow it when
	// zones moved (zone_edit.h), a filtered list reads its rows again, so the zone editor's lists show the change, and
	// the editor's screens read their zone again once our queued changes are written (or one was refused). Not while a
	// zone write is under way: codeplug_serial() first, then zone_edit_busy(), as the radio core does
	static uint32_t codeplug_seen, shifts_seen;
	static bool zone_queued;
#if CONFIG_ZONE_EDIT
	bool queued = ui_svc_zone_pending();
#else
	bool queued = false;	// no editor queue: only imports and CPS writes
#endif
	if ((codeplug_serial() != codeplug_seen || zone_edit_shifts() != shifts_seen || (zone_queued && !queued)) &&
	    !zone_edit_busy()) {
		codeplug_seen = codeplug_serial();
		uint32_t to = zone_edit_shifts();
		if (to != shifts_seen) {
			uint8_t top = ui_menus_zones_moved(stack, sp, shifts_seen, to);
			shifts_seen = to;
			if (top < sp) {
				sp = (uint8_t)(top + 1u);
				ui_pop();	// down to the screen below the first one whose zone was deleted
				ui_toast(TR(ZONE_TOAST_WAS_DELETED, "That zone was deleted"));
			}
		}
		ui_frame_t *f = &stack[sp];
		if (ui_scr[f->scr]->flags & SF_FILTER) {
			ui_filter_rebuild();
			if (f->focus >= ui_filter_count())
				f->focus = ui_filter_count() > 0 ? (uint16_t)(ui_filter_count() - 1u) : 0;
#if CONFIG_ZONE_EDIT
			ui_menus_resume();
#endif
		}
#if CONFIG_ZONE_EDIT
		if (!queued)
			ui_menus_codeplug();
#endif
		dirty = true;
	}
	zone_queued = queued;
#endif
#if CONFIG_DMR
	recent_update(v);
#if CONFIG_HEARD_LIST
	ui_heard_update(v, now);
#endif
	// "DMR modem off" only once it's been off a while: a channel or mode change (APRS on FM and back, a retune)
	// turns the modem off for a moment, and a warning that flashes up for a few frames only worries
	static uint32_t dmr_off_since;
	// an SFR repeater has the modem; a channel of another kind never starts it
	if (v->ch.mode == RADIO_MODE_DMR && v->ch.kind == CODEPLUG_KIND_NONE && !v->dmr.active && !v->dmr.sfr_rpt) {
		if (dmr_off_since == 0)
			dmr_off_since = now != 0 ? now : 1;
	} else {
		dmr_off_since = 0;
	}
	bool dmr_off = dmr_off_since != 0 && now - dmr_off_since >= DMR_OFF_SHOW_MS;
	if (dmr_off != ui_st.dmr_off) {
		ui_st.dmr_off = dmr_off;
		dirty = true;
	}
#endif
	if (ui_st.toast != NULL && (int32_t)(now - toast_until) >= 0) {
		ui_st.toast = NULL;
		dirty = true;
	}
	knob_moved(v);
#if CONFIG_VOLUME_BAR
	if (ui_st.volbar >= 0 && (int32_t)(now - volbar_until) >= 0) {
		ui_st.volbar = -1;
		ui_st.volbar_b = -1;
		dirty = true;
	}
#endif
	if (stack[sp].scr == SCR_VOLUME && now - last_key_ms >= VOLUME_MS) {
		ui_pop();
	}
	if (ui_st.knob_channels && now - last_key_ms >= VOLUME_MS) {
		ui_st.knob_channels = false;	// VOL's channel window (Knob is Volume) closes after the same pause
		dirty = true;
	}
	if (ui_st.banner.kind != UI_BANNER_NONE && !ui_st.banner.hold && (int32_t)(now - ui_st.banner.until_ms) >= 0) {
		ui_st.banner.kind = UI_BANNER_NONE;
		dirty = true;
	}
#if CONFIG_ZONE_SHARE
	// An offer's banner goes with the offer: expired, or answered from Tools > Zones/Chs Received
	if (ui_st.banner.kind == UI_BANNER_ZONE_OFFER && !ui_svc_zone_offer_pending()) {
		ui_st.banner.kind = UI_BANNER_NONE;
		dirty = true;
	}
#endif
	if (ui_st.entry && (now - entry_last >= ENTRY_TIMEOUT_MS || !view->vfo))
		entry_cancel();
	unread_tick();
#if CONFIG_GPS
	// The GPS icon, once a second: fitted (a module is detected after start-up), off or on as the position service
	// was last told (the menu, the debug link), then a fix or not (a fix counts for a minute: position.md)
	static uint32_t gps_checked;
	if (now - gps_checked >= 1000u) {
		gps_checked = now;
		ui_position_t p;
		uint8_t pw = ui_svc_gps_power();
		uint8_t gps = pw == UI_GPS_POWER_NONE ? UI_GPS_NONE : pw == UI_GPS_POWER_OFF ? UI_GPS_OFF :
			      ui_svc_position(&p) && p.fix ? UI_GPS_FIX : UI_GPS_SEARCH;
		if (gps != ui_st.gps) {
			ui_st.gps = gps;
			dirty = true;
		}
	}
#endif
	bool scanning = v->scan != 0 && v->scan != 3;	// 3: dual watch, which Home shows on its own (ui_dual.c)
#if CONFIG_DUAL_WATCH
	if (ui_dual_tick(v, now_ms))
		dirty = true;
#endif
	if (scanning != ui_st.scanning && (ui_svc_features() & UI_FEAT_SCAN)) {
		ui_st.scanning = scanning;
		dirty = true;
	}
#if CONFIG_DMR_ROAMING
	// An automatic move to another site (dmr-roaming.md 6.2)
	if (roams_known && v->roam.roams != roams_seen && v->roam.state != RROAM_STATE_SEARCH) {
		static char moved[12 + CODEPLUG_NAME_LEN];
		sbuf_t b;
		sb_init(&b, moved, sizeof moved);
		sb_str(&b, TR(ROAM_TOAST_MOVED_TO, "Moved to "));
		sb_str(&b, v->ch.name);
		ui_toast(moved);
	}
	roams_seen = v->roam.roams;
	roams_known = true;
#endif
#if CONFIG_DMR
	// The latches the radio keeps (it may drop them itself: hear all ends with the channel)
	if ((ui_svc_features() & UI_FEAT_HEAR_ALL) && view->dmr.hear_all_latch != ui_st.hear_all) {
		ui_st.hear_all = view->dmr.hear_all_latch;
		dirty = true;
	}
#if CONFIG_KEY_ASSIGN
	if (monitor_hold_tick(v))
		dirty = true;
#endif
	if ((ui_svc_features() & UI_FEAT_PRIVACY) && v->dmr.privacy != ui_st.privacy) {
		ui_st.privacy = v->dmr.privacy;
		dirty = true;
	}
#endif
	// Auto lock (Settings > Keys): after so long without a key press, not while transmitting
	if (!lock_armed) {
		lock_armed = true;
		last_key_ms = now;
		last_use_ms = now;
	}
	if (ui_st.auto_lock_s != 0 && has_unlock_key && !board_no_key_lock() && !ui_st.locked && v->state != RS_TX &&
			now - last_key_ms >= (uint32_t)ui_st.auto_lock_s * 1000u) {
		set_locked(true);
	}
	use_tick(v);
	ui_svc_mic_auto_poll(v->state == RS_TX);	// a step Mic input Auto learned, saved after the transmission
#if CONFIG_DMR
	hear_all_tick(v);
#endif
	home_hint_tick();
	uint32_t serial = radio_view_serial();
	if (serial != serial_seen) {
		serial_seen = serial;
		dirty = true;
	}
	bool has_batt = board_has_battery();
	// The radio core's reading (radio_view_t.battery_pct), never the board's own: the core takes none while the radio
	// transmits or for RADIO_BATT_TX_QUIET_MS after, so the transmitter's load doesn't count the percentage down
	uint8_t bat = has_batt ? v->battery_pct : 0;
	ui_st.no_battery = !has_batt;
	if (bat != battery_seen) {
		battery_seen = bat;
		dirty = true;
	}
	ui_st.battery_pct = bat;
	battery_tick(v);
	// A banner's countdown ticks; one that waits for the user has none
	bool fast = v->state == RS_TX || stack[sp].scr == SCR_DIAG || (ui_st.banner.kind != UI_BANNER_NONE && !ui_st.banner.hold);
#if CONFIG_RX_AGC
	fast = fast || (v->state == RS_RX && ui_svc_setting_get(UI_SET_RX_AUDIO_LEVELS) != 0);
#endif
#if CONFIG_SUPPORT_INFO
	fast = fast || (stack[sp].scr == SCR_ABOUT && ui_about_busy());	// each redraw hashes a step of the image
#endif
#if CONFIG_HOTSPOT
	fast = fast || in_hotspot();
	if (in_hotspot()) {
		hotspot_get_view(&hs_view);	// each tick, so a call's age and the calls before it miss none
		ui_hotspot_note(&hs_calls, &hs_view, now);
	} else {
		hs_diag = false;
	}
#endif
	if (now - last_refresh >= (fast ? REFRESH_FAST_MS : REFRESH_MS)) {
		last_refresh = now;
		dirty = true;
	}
	bool d = dirty;
	return d;
}

static bool strip_ok, volbar_top;

static void draw_screen(void);

void ui_app_draw(void)
{
	uint32_t before = ui_strip_draws;
	dirty = false;
	draws++;
#if CONFIG_VOLUME_BAR
	uint32_t hints = ui_hint_draws;
#endif
	draw_screen();
#if CONFIG_VOLUME_BAR
	volbar_top = ui_hint_draws == hints;
	if (ui_st.volbar >= 0 && stack[sp].scr != SCR_VOLUME)
		ui_draw_volume_bar(&ui_st, volbar_top);
#endif
	strip_ok = ui_strip_draws != before;
}

static void draw_screen(void)
{
#if CONFIG_HOTSPOT
	if (in_hotspot() && !(CONFIG_DIAG && hs_diag)) {
		hotspot_get_view(&hs_view);
		ui_draw_hotspot(view, &hs_view, &hs_calls, &ui_st);
		return;
	}
	if (in_hotspot()) {
		ui_diag_draw();
		return;
	}
#endif
	const ui_scr_def_t *d = ui_scr[stack[sp].scr];
	if (d->draw != NULL)
		d->draw();
	else
		list_draw(d);
}

#if CONFIG_VOICE_PROMPTS
// One part of the sentence in the slot
static void say_put(voice_text_t *t, unsigned *p, voice_part_t kind, const char *text)
{
	if (*p >= VOICE_TEXT_PARTS || text == NULL || text[0] == '\0')
		return;
	t->kind[*p] = (uint8_t)kind;
	str_copy(t->text[*p], VOICE_TEXT_LEN, text);
	(*p)++;
}

// The text the key typed into, on the screen shown: the text editor's, Find's or a filter's keys, the VFO entry's
// digits. NULL: none. title: the text editor's field name, else left as it was
static const char *say_typed_text(const ui_frame_t *f, const ui_scr_def_t *d, const char **title)
{
	const char *q = ui_menus_typed(f->scr, title);
	if (q == NULL && (d->flags & (SF_FILTER | SF_FIND)))
		q = f->scr == SCR_FIND ? ui_find_query() : filter_keys;
	if (q == NULL && sp == 0 && ui_st.entry)
		q = ui_st.entry_digits;
	return q;
}

// What a key typed (voice-prompts.md 10.3): one more character, or the last one changed (the keypad's next letter,
// Up / Down), says it; one fewer says the one deleted. Into echo, "" when nothing is said. A character with no clip
// (a space, a sign, a Chinese one) says nothing
static bool say_typed(const ui_frame_t *f, const char *q, char *echo)
{
	static struct { uint8_t scr, sp, last; uint16_t len; } typed = { 0xFFu, 0, 0, 0 };
	bool same = f->scr == typed.scr && sp == typed.sp;
	uint16_t n = q != NULL ? (uint16_t)strlen(q) : 0u;
	uint8_t last = n != 0u ? (uint8_t)q[n - 1u] : 0u;
	uint8_t c = 0;
	if (same && n == typed.len + 1u)
		c = last;
	else if (same && n == typed.len && n != 0u && last != typed.last)
		c = last;
	else if (same && n + 1u == typed.len)
		c = typed.last;
	typed.scr = f->scr;
	typed.sp = (uint8_t)sp;
	typed.len = n;
	typed.last = last;
	echo[0] = c > ' ' && c < 0x80u ? (char)c : '\0';
	echo[1] = '\0';
	return same;
}

// After a key, what it changed (voice-prompts.md 10.2, 10.3): the character typed; a new screen's title and its
// focused row, a new row's label and value, or a changed value; the text editor's field name and text on opening.
// The text is the item's as stored, hashed by the radio task (voice_text_hash); a data list's rows (one with a filter
// or a talk target) are names. Static item, echo and slot: off the UI task's stack. noinline: its frame stays off
// ui_app_tick's deepest path
static __attribute__((noinline)) void say_screen(void)
{
	static ui_item_t it;
	static char echo[2];
	static struct { uint8_t scr, sp; uint16_t focus; uint32_t label, value; } said = { 0xFFu, 0, 0, 0, 0 };
	if (!say_moved)
		return;
	say_moved = false;
	if (voice_text_level() == 0u)
		return;
	const ui_frame_t *f = &stack[sp];
	const ui_scr_def_t *d = ui_scr[f->scr];
	const char *title = NULL;
	const char *q = say_typed_text(f, d, &title);
	bool stayed = say_typed(f, q, echo);
	voice_text_t *t = voice_text_begin();
	unsigned p = 0;
	say_put(t, &p, VOICE_PART_SPELL, echo);
	if (title != NULL && !stayed) {
		say_put(t, &p, VOICE_PART_PHRASE, title);	// the text editor opened: its field, then the text in it
		say_put(t, &p, VOICE_PART_NAME, q);
	}
	if (!(d->flags & SF_LIST) || d->draw != NULL || d->count == NULL || d->item == NULL) {
		said.scr = 0xFFu;	// off a list: the next list is new
	} else {
		bool new_scr = f->scr != said.scr || sp != said.sp;
		bool have = f->focus < d->count();
		uint32_t lh = 0, vh = 0;
		if (have) {
			list_item(d, f->focus, &it);
			lh = voice_text_hash(it.label);
			vh = voice_text_hash(it.value);
		}
		bool new_row = new_scr || f->focus != said.focus || lh != said.label;
		if (new_row || vh != said.value) {
			said.scr = f->scr;
			said.sp = sp;
			said.focus = f->focus;
			said.label = lh;
			said.value = vh;
			if (new_scr) {
				if (d->prefix != TR_NONE)
					say_put(t, &p, VOICE_PART_PHRASE, tr(d->prefix));
				if (d->title != NULL)
					say_put(t, &p, VOICE_PART_NAME, d->title());
			}
			if (have) {
				// A data list's row is a name (a channel, a contact, a zone, a message, a call): said alone, its
				// details on the screen. Such a list filters or finds by name, or has a talk target and no numbered
				// rows (a menu does)
				bool data = (d->flags & (SF_FILTER | SF_FIND)) != 0 ||
					    (d->target != NULL && !(d->flags & SF_NUMBERED));
				if (new_row)
					say_put(t, &p, data ? VOICE_PART_NAME : VOICE_PART_PHRASE, it.label);
				if (!data)
					say_put(t, &p, VOICE_PART_VALUE, it.value);
			}
		}
	}
	uint32_t seq = voice_text_commit();	// even again, said or not
	if (p != 0u)
		ui_svc_say_text(seq);
}

// The talk target set (voice-prompts.md 10.3), at level 2 and up: the toast's words ("Talking to "), then the
// target as a name
static __attribute__((noinline)) void say_target(const char *words, const char *name)
{
	if (voice_text_level() < 2u)
		return;
	voice_text_t *t = voice_text_begin();
	unsigned p = 0;
	say_put(t, &p, VOICE_PART_PHRASE, words);
	say_put(t, &p, VOICE_PART_NAME, name);
	ui_svc_say_text(voice_text_commit());
}
#endif

static const char *focus_label(void)
{
	static ui_item_t it;
	const ui_scr_def_t *d = ui_scr[stack[sp].scr];
	if (!(d->flags & SF_LIST) || d->count == NULL || stack[sp].focus >= d->count())
		return "";
	list_item(d, stack[sp].focus, &it);
	return it.label;
}

const char *ui_app_focus_label(void)
{
	return focus_label();
}

void ui_app_status(ui_app_status_t *s)
{
	const ui_scr_def_t *d = ui_scr[stack[sp].scr];
	s->screen = d->name;
#if CONFIG_HOTSPOT
	if (in_hotspot())
		s->screen = "hotspot";
#endif
	s->depth = sp;
	s->focus = stack[sp].scr == SCR_QUICK ? ui_st.quick_focus : stack[sp].focus;
	s->count = (d->flags & SF_LIST) && d->count != NULL ? d->count() : 0;
	s->locked = ui_st.locked;
	s->gps = ui_st.gps;
	s->battery_pct = ui_st.battery_pct;
	s->unlock_key = board_no_key_lock() ? "none" : has_quick_key ? "quick" : has_unlock_key ? "back" : "none";
	s->field_use = (d->flags & SF_FIELD) != 0;
	s->banner = ui_st.banner.kind != UI_BANNER_NONE ? ui_st.banner.title : "";
	s->toast = ui_st.toast != NULL ? ui_st.toast : "";
	if (strchr(s->toast, TEXT_ALT_OPEN[0]) != NULL) {
		// The long form of a toast with text alternates, as words (the debug link, scripted checks)
		static char toast_text[64];
		bool more;
		gfx_text_alt(s->toast, 0, toast_text, sizeof toast_text, &more);
		s->toast = toast_text;
	}
	s->query = stack[sp].scr == SCR_FIND ? ui_find_query() : (d->flags & SF_FILTER) ? filter_keys : "";
	s->row = focus_label();
	s->draws = draws;
	s->strip_drawn = strip_ok;
#if CONFIG_DUAL_WATCH
	s->dual = ui_st.dual.on;
#else
	s->dual = false;
#endif
	s->volbar = ui_st.volbar;
	s->volbar_b = ui_st.volbar_b;
	s->volbar_side = ui_st.volbar_side;
	s->volbar_top = volbar_top;
	s->knob = knob_job() == UI_KNOB_ZONE ? "zone" : knob_job() == UI_KNOB_TALKGROUP ? "talkgroup" :
		  knob_volume() ? "volume" : "channel";
}
