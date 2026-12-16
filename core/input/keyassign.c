// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// Side key assignment (keyassign.h, docs/spec/ui.md 3.1)
#include "config.h"
#if CONFIG_KEY_ASSIGN
#include <string.h>
#include "board.h"
#include "input/keyassign.h"

// The input action each function sends (Monitor, Monitor (hold) and Tone burst as raw edges, the rest as a press or
// long press)
static const uint8_t fn_action[KEYFN_COUNT] = {
	[KEYFN_DEFAULT] = ACT_NONE, [KEYFN_NONE] = ACT_NONE, [KEYFN_MONITOR] = ACT_MONITOR,
	[KEYFN_TALK_TARGET] = ACT_TALK_TARGET, [KEYFN_POWER] = ACT_POWER, [KEYFN_ZONE_UP] = ACT_ZONE_UP,
	[KEYFN_ZONE_DOWN] = ACT_ZONE_DOWN, [KEYFN_SCAN] = ACT_SCAN, [KEYFN_EMERGENCY] = ACT_EMERGENCY,
	[KEYFN_KEY_LOCK] = ACT_LOCK,
#if CONFIG_FM_TX_TONES
	[KEYFN_TONE_BURST] = ACT_TONE_BURST,
#endif
	[KEYFN_CALL_BACK] = ACT_CALL_BACK, [KEYFN_HOME_ZONE] = ACT_HOME_ZONE,
	[KEYFN_COPY_VFO] = ACT_COPY_VFO, [KEYFN_DUAL_WATCH] = ACT_DUAL_WATCH, [KEYFN_AB] = ACT_AB,
	[KEYFN_VFO_TOGGLE] = ACT_VFO_TOGGLE,
	[KEYFN_TALK_LABEL] = ACT_TALK_LABEL, [KEYFN_SCAN_SKIP] = ACT_SCAN_SKIP,
	[KEYFN_MONITOR_TOGGLE] = ACT_MONITOR_TOGGLE, [KEYFN_SPLIT] = ACT_SPLIT, [KEYFN_BACK] = ACT_BACK, [KEYFN_KNOB_ZONE] = ACT_KNOB_ZONE,
	[KEYFN_SELECTOR_TOGGLE] = ACT_SELECTOR_TOGGLE, [KEYFN_TG_NEXT] = ACT_TG_NEXT, [KEYFN_TG_PREV] = ACT_TG_PREV,
	[KEYFN_QUICK] = ACT_QUICK, [KEYFN_OK] = ACT_SELECT,
#if CONFIG_REPEATER_OPERATION
	[KEYFN_TALKAROUND] = ACT_TALKAROUND, [KEYFN_REPEATER_REVERSE] = ACT_REPEATER_REVERSE,
#endif
	[KEYFN_SAY_AGAIN] = ACT_SAY_AGAIN, [KEYFN_SAY_STATUS] = ACT_SAY_STATUS,
	[KEYFN_MONITOR_HOLD] = ACT_MONITOR_HOLD,
#if CONFIG_YSF
	[KEYFN_YSF_ROOMS] = ACT_YSF_ROOMS,
	[KEYFN_YSF_DGID_UP] = ACT_YSF_DGID_UP, [KEYFN_YSF_DGID_DOWN] = ACT_YSF_DGID_DOWN,
#endif
#if CONFIG_LCD_CLOCK
	[KEYFN_LCD_RESET] = ACT_LCD_RESET,
#endif
#if CONFIG_SATELLITE_TLE
	[KEYFN_SATELLITE] = ACT_SATELLITE,
#endif
};

bool keyassign_allowed(uint8_t fn, bool hold)
{
	if (fn >= KEYFN_COUNT) {
		return false;
	}
	if (fn == KEYFN_MONITOR_LATCH || fn == KEYFN_HEAR_ALL || fn == KEYFN_LCD_REDRAW) {
		return false;	// retired
	}
#if CONFIG_LCD_CLOCK
	if (fn == KEYFN_LCD_RESET && (board.display == NULL || board.display->request_reset == NULL))
		return false;
#else
	if (fn == KEYFN_LCD_RESET)
		return false;
#endif
#if !CONFIG_FM_TX_TONES
	if (fn == KEYFN_TONE_BURST) {
		return false;
	}
#endif
#if !CONFIG_YSF
	if (fn == KEYFN_YSF_ROOMS || fn == KEYFN_YSF_DGID_UP || fn == KEYFN_YSF_DGID_DOWN) {
		return false;
	}
#endif
#if !CONFIG_DMR
	if (fn == KEYFN_TG_NEXT || fn == KEYFN_TG_PREV) {
		return false;
	}
#endif
#if !CONFIG_SATELLITE_TLE
	if (fn == KEYFN_SATELLITE) {
		return false;	// not listed: a stored value reads as Default
	}
#endif
#if !CONFIG_REPEATER_OPERATION
	if (fn == KEYFN_TALKAROUND || fn == KEYFN_REPEATER_REVERSE) {
		return false;
	}
#endif
#if !CONFIG_VOICE_PROMPTS
	if (fn == KEYFN_SAY_AGAIN || fn == KEYFN_SAY_STATUS) {
		return false;
	}
#endif
	// Quick menu is a press only: a long QUICK is the key lock (Key lock is its own function). Monitor (hold) is a
	// press only too: it is held for as long as the key is
	return hold ? fn != KEYFN_MONITOR && fn != KEYFN_MONITOR_HOLD && fn != KEYFN_TONE_BURST && fn != KEYFN_QUICK :
		      fn != KEYFN_EMERGENCY;
}

bool keyassign_home_allowed(uint8_t fn, bool hold)
{
	// Monitor, Monitor (hold) and Tone burst need the key held down. Emergency needs the 1.5 s hold-to-activate, which
	// the input engine gives only a key whose long action is Emergency; a home key's long action is its home key action,
	// so its hold would fire at the ordinary long press and set off accidental emergencies
	return keyassign_allowed(fn, hold) && fn != KEYFN_MONITOR && fn != KEYFN_MONITOR_HOLD &&
	       fn != KEYFN_TONE_BURST && fn != KEYFN_EMERGENCY;
}

uint8_t keyassign_action(uint8_t fn)
{
	return fn < KEYFN_COUNT ? fn_action[fn] : (uint8_t)ACT_NONE;
}

#define V1_ROLES	3

uint8_t keyassign_get(const uint16_t slots[KEYASSIGN_SLOTS], uint8_t role, bool hold)
{
	uint16_t v;

	if (slots[0] == KEYASSIGN_MARKER && role < KEYASSIGN_ROLES) {
		v = hold ? slots[1u + role] >> 8 : slots[1u + role] & 0xFFu;
	} else if (slots[0] == KEYASSIGN_MARKER_V1 && role < V1_ROLES) {
		v = slots[1u + 2u * role + (hold ? 1u : 0u)];
	} else {
		return KEYFN_DEFAULT;
	}
	return v < KEYFN_COUNT && keyassign_allowed((uint8_t)v, hold) ? (uint8_t)v : KEYFN_DEFAULT;
}

void keyassign_set(uint16_t slots[KEYASSIGN_SLOTS], uint8_t role, bool hold, uint8_t fn)
{
	if (role >= KEYASSIGN_ROLES) {
		return;
	}
	if (slots[0] != KEYASSIGN_MARKER) {
		uint16_t v2[KEYASSIGN_SLOTS] = { KEYASSIGN_MARKER };

		for (uint8_t r = 0; r < V1_ROLES; r++) {	// layout 1's roles carried over; another firmware's: none
			v2[1u + r] = (uint16_t)(keyassign_get(slots, r, false) | (keyassign_get(slots, r, true) << 8));
		}
		memcpy(slots, v2, sizeof(v2));
	}
	uint8_t v = keyassign_allowed(fn, hold) ? fn : KEYFN_DEFAULT;

	slots[1u + role] = hold ? (uint16_t)((slots[1u + role] & 0xFFu) | (v << 8)) :
				  (uint16_t)((slots[1u + role] & 0xFF00u) | v);
}

// One side key's entry as its role's press and hold functions make it (keyassign_build)
static void build_entry(keymap_entry_t *m, uint8_t press, uint8_t hold)
{
#if CONFIG_FM_TX_TONES
	if (press == KEYFN_TONE_BURST) {
		m->short_action = m->long_action = ACT_TONE_BURST;
		m->raw_edges = true;
		m->repeat = false;
		return;
	}
#endif
	if (press == KEYFN_MONITOR_HOLD) {	// held for as long as the key is, the release included: no hold function
		m->short_action = m->long_action = ACT_MONITOR_HOLD;
		m->raw_edges = true;
		m->repeat = false;
		return;
	}
	if (press == KEYFN_MONITOR || (press == KEYFN_DEFAULT && m->raw_edges)) {
		m->short_action = press == KEYFN_MONITOR ? ACT_MONITOR : m->short_action;
		// Held for as long as the key is. A hold function of its own also runs (DMR channels: on FM the key is the
		// squelch break and the UI drops it, #19); none: no long press
		m->long_action = hold != KEYFN_DEFAULT ? fn_action[hold] : m->short_action;
		m->raw_edges = true;
		return;
	}
	if (m->raw_edges) {
		// A hold key (monitor) gets a press of its own: its long press is nothing unless set
		m->long_action = ACT_NONE;
		m->raw_edges = false;
	}
	if (press != KEYFN_DEFAULT) {
		m->short_action = fn_action[press];
	}
	if (hold != KEYFN_DEFAULT) {
		m->long_action = fn_action[hold];
	}
	m->repeat = false;
}

void keyassign_build(const keymap_entry_t *base, uint8_t base_len, const uint8_t *side_keys, uint8_t side_key_count,
		     const uint16_t slots[KEYASSIGN_SLOTS], keymap_entry_t *out)
{
	memcpy(out, base, base_len * sizeof(*base));
	for (uint8_t role = 0; role < side_key_count && role < KEYASSIGN_ROLES; role++) {
		uint8_t press = keyassign_get(slots, role, false), hold = keyassign_get(slots, role, true);
		if (press == KEYFN_DEFAULT && hold == KEYFN_DEFAULT) {
			continue;
		}
		for (uint8_t i = 0; i < base_len; i++) {
			if (out[i].bit == side_keys[role]) {
				build_entry(&out[i], press, hold);
				break;
			}
		}
	}
}

// A home key's role's function in a slot: Default for one not allowed on a home key
static uint8_t home_get(const uint16_t slots[KEYASSIGN_SLOTS], uint8_t role, bool hold)
{
	uint8_t fn = keyassign_get(slots, role, hold);
	return keyassign_home_allowed(fn, hold) ? fn : (uint8_t)KEYFN_DEFAULT;
}

// keyassign_sends, or with press_only its press alone
static bool sends(const keymap_entry_t *base, uint8_t base_len, const uint8_t *side_keys, uint8_t side_key_count,
		  const uint8_t *home_keys, uint8_t home_count, const uint16_t slots[KEYASSIGN_SLOTS], uint8_t action,
		  bool press_only)
{
	for (uint8_t i = 0; i < base_len; i++) {
		keymap_entry_t m = base[i];
		uint8_t role = KEYASSIGN_ROLES;
		for (uint8_t r = 0; r < side_key_count && r < KEYASSIGN_ROLES; r++) {
			if (side_keys[r] == m.bit) {
				role = r;
				break;
			}
		}
		for (uint8_t h = 0; role == KEYASSIGN_ROLES && h < home_count; h++) {
			if (home_keys[h] == m.bit && side_key_count + h < KEYASSIGN_ROLES) {
				role = (uint8_t)(side_key_count + h);
			}
		}
		if (role < side_key_count) {
			uint8_t press = keyassign_get(slots, role, false), hold = keyassign_get(slots, role, true);
			if (press != KEYFN_DEFAULT || hold != KEYFN_DEFAULT) {
				build_entry(&m, press, hold);	// both Default: the board's entry, as keyassign_build
			}
		} else if (role < KEYASSIGN_ROLES) {
			// A home key: on Home a slot's function, or the key's own action where the slot is Default
			// (keyassign_home_event)
			uint8_t press = home_get(slots, role, false), hold = home_get(slots, role, true);
			m.short_action = press != KEYFN_DEFAULT ? fn_action[press] : m.short_action;
			m.long_action = hold != KEYFN_DEFAULT ? fn_action[hold] : m.long_action;
		}
		if (m.short_action == action || (!press_only && m.long_action == action)) {
			return true;
		}
	}
	return false;
}

bool keyassign_sends(const keymap_entry_t *base, uint8_t base_len, const uint8_t *side_keys, uint8_t side_key_count,
		     const uint8_t *home_keys, uint8_t home_count, const uint16_t slots[KEYASSIGN_SLOTS], uint8_t action)
{
	return sends(base, base_len, side_keys, side_key_count, home_keys, home_count, slots, action, false);
}

bool keyassign_press_sends(const keymap_entry_t *base, uint8_t base_len, const uint8_t *side_keys,
			   uint8_t side_key_count, const uint8_t *home_keys, uint8_t home_count,
			   const uint16_t slots[KEYASSIGN_SLOTS], uint8_t action)
{
	return sends(base, base_len, side_keys, side_key_count, home_keys, home_count, slots, action, true);
}


void keyassign_build_home(keymap_entry_t *out, uint8_t base_len, const uint8_t *home_keys, uint8_t home_count,
			  uint8_t first_role, const uint16_t slots[KEYASSIGN_SLOTS])
{
	for (uint8_t i = 0; i < home_count && i < KEYASSIGN_HOME_KEYS && first_role + i < KEYASSIGN_ROLES; i++) {
		uint8_t role = (uint8_t)(first_role + i);
		if (home_get(slots, role, false) == KEYFN_DEFAULT && home_get(slots, role, true) == KEYFN_DEFAULT) {
			continue;	// the key map's own actions, everywhere
		}
		for (uint8_t k = 0; k < base_len; k++) {
			if (out[k].bit == home_keys[i] && !out[k].raw_edges) {
				out[k].short_action = out[k].long_action = (uint8_t)(ACT_HOME_KEY_1 + i);
				break;
			}
		}
	}
}

bool keyassign_home_moves(const keymap_entry_t *base, uint8_t base_len, const uint8_t *home_keys, uint8_t home_count,
			  uint8_t first_role, const uint16_t slots[KEYASSIGN_SLOTS], uint8_t action, bool hold)
{
	for (uint8_t i = 0; i < home_count && i < KEYASSIGN_HOME_KEYS && first_role + i < KEYASSIGN_ROLES; i++) {
		if (home_get(slots, (uint8_t)(first_role + i), hold) == KEYFN_DEFAULT) {
			continue;
		}
		for (uint8_t k = 0; k < base_len; k++) {
			if (base[k].bit == home_keys[i] && !base[k].raw_edges &&
			    (hold ? base[k].long_action : base[k].short_action) == action) {
				return true;
			}
		}
	}
	return false;
}

uint8_t keyassign_home_event(uint8_t action, uint8_t gesture, bool home, const keymap_entry_t *base, uint8_t base_len,
			     const uint8_t *home_keys, uint8_t home_count, uint8_t first_role,
			     const uint16_t slots[KEYASSIGN_SLOTS])
{
	uint8_t i = (uint8_t)(action - ACT_HOME_KEY_1);
	if (action < ACT_HOME_KEY_1 || i >= home_count || i >= KEYASSIGN_HOME_KEYS) {
		return action;
	}
	bool hold = gesture != GESTURE_PRESS;	// LONG, then REPEAT while held
	const keymap_entry_t *m = NULL;
	for (uint8_t k = 0; k < base_len; k++) {
		if (base[k].bit == home_keys[i]) {
			m = &base[k];
			break;
		}
	}
	uint8_t own = m == NULL ? (uint8_t)ACT_NONE : hold ? m->long_action : m->short_action;
	if (!home) {
		return own;
	}
	uint8_t fn = home_get(slots, (uint8_t)(first_role + i), hold);
	if (fn == KEYFN_DEFAULT) {
		return own;
	}
	if (gesture == GESTURE_REPEAT) {
		return ACT_NONE;	// a function runs once per long press
	}
	return keyassign_action(fn);
}
#endif
