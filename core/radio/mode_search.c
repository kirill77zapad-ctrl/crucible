// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Mode search (mode_search.h)
#include "config.h"
#if CONFIG_MODE_SEARCH

#include "mode_search.h"

// How long each mode gets, in 10 ms (docs/crucible/mode-search.md: what its check code takes to come round, twice
// where a late entry can just miss it)
static const uint8_t dwell[MODE_SEARCH_MODES] = {
	[MODE_SEARCH_DMR] = 100,
	[MODE_SEARCH_YSF] = 50,
	[MODE_SEARCH_NXDN] = 100,
	[MODE_SEARCH_P25] = 90,
	[MODE_SEARCH_M17] = 70,
	[MODE_SEARCH_NXDN_9600] = 60,
	[MODE_SEARCH_DSTAR] = 100,
};

static mode_search_step_t end(mode_search_t *s, uint8_t phase)
{
	s->phase = phase;
	return MODE_SEARCH_DONE;
}

// The next mode to try after the last one
static mode_search_step_t next(mode_search_t *s)
{
	if (s->modes == 0) {
		return end(s, MODE_SEARCH_NONE);
	}
	do {
		s->trial = (uint8_t)((s->trial + 1u) % MODE_SEARCH_MODES);
	} while ((s->modes & (1u << s->trial)) == 0);
	return MODE_SEARCH_TRY;
}

mode_search_step_t mode_search_start(mode_search_t *s, uint8_t modes, uint32_t now_ms)
{
	*s = (mode_search_t){ 0 };
	s->modes = modes & ((1u << MODE_SEARCH_MODES) - 1u);
	s->start_ms = s->trial_ms = now_ms;
	s->phase = MODE_SEARCH_RUN;
	s->trial = MODE_SEARCH_MODES - 1u;	// the first is the next
	return next(s);
}

bool mode_search_cancel(mode_search_t *s)
{
	bool running = mode_search_running(s);
	s->phase = MODE_SEARCH_IDLE;
	return running;
}

mode_search_step_t mode_search_tuned(mode_search_t *s, uint32_t now_ms, bool ok)
{
	if (!mode_search_running(s)) {
		return MODE_SEARCH_STAY;
	}
	if (!ok) {
		s->modes &= (uint8_t)~(1u << s->trial);
		return next(s);
	}
	s->trial_ms = now_ms;
	return MODE_SEARCH_STAY;
}

mode_search_step_t mode_search_poll(mode_search_t *s, uint32_t now_ms, mode_search_evidence_t heard)
{
	if (!mode_search_running(s)) {
		return MODE_SEARCH_STAY;
	}
	if (heard == MODE_SEARCH_SURE) {
		return end(s, MODE_SEARCH_FOUND);
	}
	if (now_ms - s->start_ms >= MODE_SEARCH_LIMIT_MS) {
		return end(s, MODE_SEARCH_NONE);
	}
	uint32_t limit = dwell[s->trial] * 10u;
	if (heard == MODE_SEARCH_HEARD) {
		limit *= 2u;
	}
	return now_ms - s->trial_ms >= limit ? next(s) : MODE_SEARCH_STAY;
}

#endif
