// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Mode search (CONFIG_MODE_SEARCH; docs/spec/radio-features.md 2.4): which digital mode is on this frequency? It tries
// one mode at a time, round after round, until one is sure or the time is up.
//
// A plain state machine: no hardware, no RTOS. The radio core sets the receiver to mode_search_trial() when a step says
// MODE_SEARCH_TRY, tells mode_search_tuned() whether that worked, and polls with what the mode's engine has heard.
#ifndef RADIO_MODE_SEARCH_H
#define RADIO_MODE_SEARCH_H

#include <stdint.h>
#include <stdbool.h>

// The modes tried, in this order
typedef enum {
	MODE_SEARCH_DMR,
	MODE_SEARCH_YSF,
	MODE_SEARCH_NXDN,	// 4800 bit/s
	MODE_SEARCH_P25,
	MODE_SEARCH_M17,
	MODE_SEARCH_NXDN_9600,
	MODE_SEARCH_DSTAR,
	MODE_SEARCH_MODES
} mode_search_mode_t;

// What a search does now (radio_view_t.mode_search)
typedef enum {
	MODE_SEARCH_IDLE,	// not searching
	MODE_SEARCH_RUN,	// searching
	MODE_SEARCH_FOUND,	// done: mode_search_trial() is the mode heard
	MODE_SEARCH_NONE,	// done: no mode was sure in time
} mode_search_phase_t;

// What the caller does after a call
typedef enum {
	MODE_SEARCH_STAY,	// nothing
	MODE_SEARCH_TRY,	// set the receiver to mode_search_trial(), then call mode_search_tuned()
	MODE_SEARCH_DONE,	// the search ended (FOUND or NONE): put the radio back as it was
} mode_search_step_t;

// What the mode tried has heard
typedef enum {
	MODE_SEARCH_NOTHING,
	MODE_SEARCH_HEARD,	// something like it (a sync), not sure: keeps the receiver there up to twice as long
	MODE_SEARCH_SURE,	// its own check code passed
} mode_search_evidence_t;

#define MODE_SEARCH_LIMIT_MS	30000u		// the whole search

typedef struct {
	uint8_t phase;		// mode_search_phase_t
	uint8_t trial;		// mode_search_mode_t
	uint8_t modes;		// 1 << mode_search_mode_t: the ones still to try, round after round
	uint32_t start_ms, trial_ms;
} mode_search_t;

// Start a search over modes (1 << mode_search_mode_t each): TRY, or DONE (NONE) when there are none
mode_search_step_t mode_search_start(mode_search_t *s, uint8_t modes, uint32_t now_ms);
// End it, and forget its result (IDLE). Returns whether a search was running, so the caller puts the radio back
bool mode_search_cancel(mode_search_t *s);
static inline bool mode_search_running(const mode_search_t *s)
{
	return s->phase == MODE_SEARCH_RUN;
}
// The mode a TRY step asks for, or the one FOUND
static inline mode_search_mode_t mode_search_trial(const mode_search_t *s)
{
	return (mode_search_mode_t)s->trial;
}
// The receiver runs the mode now (ok), or can't (the mode is left out from here on)
mode_search_step_t mode_search_tuned(mode_search_t *s, uint32_t now_ms, bool ok);
// One poll: what the mode tried has heard since it was tuned
mode_search_step_t mode_search_poll(mode_search_t *s, uint32_t now_ms, mode_search_evidence_t heard);

#endif
