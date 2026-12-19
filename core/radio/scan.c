// SPDX-License-Identifier: MIT AND GPL-3.0-or-later
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// Copyright (c) 2026 lyra XE1POC
// The scan engine (scan.h)
#include <string.h>
#include "radio/scan.h"
#include "config.h"

#if CONFIG_SCAN

static void phase(scan_t *s, uint8_t p, uint32_t now_ms)
{
	s->phase = p;
	s->phase_ms = now_ms;
}

void scan_begin(scan_t *s, uint8_t kind, const scan_cfg_t *cfg, uint32_t now_ms)
{
	uint16_t origin_pos = s->origin_pos;
	uint32_t origin_hz = s->origin_hz, origin_tx_hz = s->origin_tx_hz;
	uint32_t lo = s->lo_hz, hi = s->hi_hz;
	bool origin_vfo = s->origin_vfo;
	memset(s, 0, sizeof(*s));
	// The caller sets the origin and the VFO range before scan_begin
	s->origin_pos = origin_pos;
	s->origin_hz = origin_hz;
	s->origin_tx_hz = origin_tx_hz;
	s->origin_vfo = origin_vfo;
	s->lo_hz = lo;
	s->hi_hz = hi;
	s->sweep_pos = origin_pos;
	s->priority_pos = origin_pos;
	s->peek_from = SCAN_NO_PEEK;
	s->kind = kind;
	s->direction = 1;	// forward unless the caller asks for reverse
	s->cfg = *cfg;
	if (s->cfg.settle_ms == 0) {
		s->cfg.settle_ms = SCAN_SETTLE_MS;
	}
	s->tuned_ms = now_ms;
	phase(s, SCAN_PH_LISTEN, now_ms);
}

void scan_end(scan_t *s)
{
	s->kind = SCAN_OFF;
	s->phase = SCAN_PH_LISTEN;
	s->skipped = 0;
	memset(s->skip, 0, sizeof(s->skip));
	memset(s->skip_hz, 0, sizeof(s->skip_hz));
}

// The stop that ends now: an empty one goes in its kind's times
static void time_close(scan_t *s, uint32_t now_ms)
{
	if (s->t_open && s->phase == SCAN_PH_LISTEN && !s->heard) {
		scan_time_t *t = &s->times[s->t_kind];
		uint32_t stop = now_ms - s->tuned_ms;
		t->n++;
		t->tune_us_sum += s->t_tune_us;
		t->stop_ms_sum += stop;
		if (s->t_tune_us > t->tune_us_max) {
			t->tune_us_max = s->t_tune_us;
		}
		if (stop > t->stop_ms_max) {
			t->stop_ms_max = stop;
		}
	}
	s->t_open = false;
}

void scan_timed(scan_t *s, uint8_t kind, uint32_t tune_us)
{
	if (kind < SCAN_T_KINDS) {
		s->t_open = true;
		s->t_kind = kind;
		s->t_tune_us = tune_us;
	}
}

void scan_tuned(scan_t *s, uint32_t now_ms)
{
	time_close(s, now_ms);
	if (s->stop_min_ok) {
		s->floor_dbm[s->floor_at] = s->stop_min_dbm;
		s->floor_at = (uint8_t)((s->floor_at + 1u) % SCAN_FLOOR_STOPS);
		if (s->floor_n < SCAN_FLOOR_STOPS) {
			s->floor_n++;
		}
		s->stop_min_ok = false;
	}
	s->tuned_ms = now_ms;
	s->heard = false;
	s->synced = false;
	s->quiet = 0;
	s->early = 0;
	s->peek_back = false;
	s->steps++;
	phase(s, SCAN_PH_LISTEN, now_ms);
}

void scan_watch(scan_t *s, uint16_t pos)
{
	s->priority_pos = pos;
	s->watch = true;
	s->cfg.priority = true;
	s->since_priority = SCAN_PRIORITY_EVERY;	// the priority channel first
}

bool scan_peek_due(const scan_t *s, uint16_t at, uint32_t now_ms)
{
	return s->watch && s->kind == SCAN_ZONE && s->phase == SCAN_PH_HOLD && at != s->priority_pos &&
	       s->peek_from == SCAN_NO_PEEK && now_ms - s->tuned_ms >= SCAN_PEEK_MS &&
	       !scan_pos_skipped(s, s->priority_pos);
}

void scan_peek_begin(scan_t *s, uint16_t from)
{
	s->peek_from = from;
	s->peek_hold_ms = s->phase_ms;	// a hold a peek came back to carries the first one's (scan_peek_back)
	s->since_priority = 0;		// this look is the priority visit
	s->peeks++;
}

void scan_peek_back(scan_t *s)
{
	s->peek_from = SCAN_NO_PEEK;
	s->peek_back = true;
	s->phase = SCAN_PH_HOLD;
	s->phase_ms = s->peek_hold_ms;
}

void scan_quiet(scan_t *s, uint32_t now_ms, bool quiet)
{
	if (now_ms - s->tuned_ms < s->cfg.settle_ms) {
		return;
	}
	if (!quiet) {
		s->quiet = 0;
	} else if (s->quiet < UINT8_MAX) {
		s->quiet++;
	}
}

void scan_early(scan_t *s, bool quiet)
{
	if (s->early == 0) {
		s->early = quiet ? 1 : -1;
	}
}

void scan_level(scan_t *s, uint32_t now_ms, int16_t dbm)
{
	if (now_ms - s->tuned_ms < s->cfg.settle_ms) {
		return;
	}
	if (!s->stop_min_ok || dbm < s->stop_min_dbm) {
		s->stop_min_dbm = dbm;
		s->stop_min_ok = true;
	}
}

bool scan_floor(const scan_t *s, int16_t *dbm)
{
	if (s->floor_n == 0) {
		return false;
	}
	int16_t m = s->floor_dbm[0];
	for (uint8_t i = 1; i < s->floor_n; i++) {
		if (s->floor_dbm[i] < m) {
			m = s->floor_dbm[i];
		}
	}
	*dbm = m;
	return true;
}

void scan_pause(scan_t *s, bool paused, uint32_t now_ms)
{
	if (paused && s->phase != SCAN_PH_PAUSED) {
		s->t_open = false;	// not a stop's own time
		s->peek_from = SCAN_NO_PEEK;	// monitor on the priority channel: it is where the scan stays
		phase(s, SCAN_PH_PAUSED, now_ms);
	} else if (!paused && s->phase == SCAN_PH_PAUSED) {
		s->tuned_ms = now_ms;
		s->heard = false;
		s->synced = false;
		s->quiet = 0;
		s->early = 0;
		phase(s, SCAN_PH_LISTEN, now_ms);
	}
}

void scan_talked(scan_t *s, uint32_t now_ms)
{
	s->t_open = false;
	s->peek_from = SCAN_NO_PEEK;	// a transmission on the priority channel: the reply comes there
	s->tuned_ms = now_ms;	// the settle again: the receiver comes back from transmitting
	s->heard = false;
	s->synced = false;
	s->quiet = 0;
	s->early = 0;
	phase(s, SCAN_PH_RESUME, now_ms);
}

static scan_act_t hold(scan_t *s, uint32_t now_ms)
{
	s->holds++;
	s->peek_from = SCAN_NO_PEEK;	// a call on the priority channel during a peek: it stays there
	phase(s, SCAN_PH_HOLD, now_ms);
	return s->cfg.resume == SCAN_RESUME_STOP ? SCAN_ACT_STOP : SCAN_ACT_NONE;
}

scan_act_t scan_poll(scan_t *s, uint32_t now_ms, bool active, bool carrier, bool sync)
{
	if (s->kind == SCAN_OFF || s->phase == SCAN_PH_PAUSED) {
		return SCAN_ACT_NONE;
	}
	uint32_t since_tune = now_ms - s->tuned_ms;
	uint32_t in_phase = now_ms - s->phase_ms;
	if (since_tune < s->cfg.settle_ms) {
		return SCAN_ACT_NONE;
	}
	if (carrier || sync) {
		s->heard_ms = now_ms;
		s->heard = true;
	}
	if (sync && !s->synced) {
		s->synced = true;
		s->stats_synced++;
	}
	// A carrier now, or (carrier_hold_ms) a moment ago: a TDMA signal is off the air half the time
	bool heard = s->heard && now_ms - s->heard_ms <= s->cfg.carrier_hold_ms;
	switch (s->phase) {
	case SCAN_PH_LISTEN:
		if (active) {
			return hold(s, now_ms);
		}
		// Clearly empty: nothing heard on this stop since the settle, and the last polls all well below the lines
		if (!s->heard && s->cfg.quiet_polls != 0 && s->quiet >= s->cfg.quiet_polls && since_tune < s->cfg.dwell_ms) {
			s->quiet_exits++;
			return SCAN_ACT_NEXT;
		}
		if (since_tune >= s->cfg.dwell_ms) {
			if (heard && s->cfg.probe_ms != 0) {
				s->probes++;
				phase(s, SCAN_PH_PROBE, now_ms);
				return SCAN_ACT_NONE;
			}
			return SCAN_ACT_NEXT;
		}
		return SCAN_ACT_NONE;
	case SCAN_PH_PROBE: {
		if (active) {
			return hold(s, now_ms);
		}
		// Sync: a call of the channel's kind is on, give its late entry the time it needs
		uint32_t limit = s->synced && s->cfg.sync_ms > s->cfg.probe_ms ? s->cfg.sync_ms : s->cfg.probe_ms;
		return (!heard || in_phase >= limit) ? SCAN_ACT_NEXT : SCAN_ACT_NONE;
	}
	case SCAN_PH_HOLD:
		if (!active) {
			phase(s, SCAN_PH_RESUME, now_ms);
			return SCAN_ACT_NONE;
		}
		if (s->cfg.resume == SCAN_RESUME_TIME && s->cfg.hold_ms != 0 && in_phase >= s->cfg.hold_ms) {
			return SCAN_ACT_NEXT;
		}
		return SCAN_ACT_NONE;
	case SCAN_PH_RESUME:
		if (active) {
			phase(s, SCAN_PH_HOLD, now_ms);	// the same signal again (a pause between overs)
			if (s->peek_back) {
				s->phase_ms = s->peek_hold_ms;	// the gap was the peek's (a DMR late entry): the hold's time counts on
			}
			return SCAN_ACT_NONE;
		}
		return in_phase >= s->cfg.delay_ms ? SCAN_ACT_NEXT : SCAN_ACT_NONE;
	default:
		return SCAN_ACT_NONE;
	}
}

bool scan_pos_skipped(const scan_t *s, uint16_t pos)
{
	return pos < CODEPLUG_ZONE_MAX && (s->skip[pos / 8] & (1u << (pos % 8))) != 0;
}

bool scan_nuisance_pos(scan_t *s, uint16_t pos)
{
	if (pos >= CODEPLUG_ZONE_MAX || scan_pos_skipped(s, pos)) {
		return false;
	}
	s->skip[pos / 8] |= (uint8_t)(1u << (pos % 8));
	s->skipped++;
	return true;
}

bool scan_nuisance_hz(scan_t *s, uint32_t hz)
{
	for (uint8_t i = 0; i < SCAN_VFO_NUISANCE_MAX; i++) {
		if (s->skip_hz[i] == hz) {
			return false;
		}
		if (s->skip_hz[i] == 0) {
			s->skip_hz[i] = hz;
			s->skipped++;
			return true;
		}
	}
	return false;
}

static bool pos_ok(const scan_t *s, uint16_t pos, scan_usable_fn usable, void *ctx)
{
	return !scan_pos_skipped(s, pos) && usable(pos, ctx);
}

int scan_next_pos(scan_t *s, uint16_t count, scan_usable_fn usable, void *ctx)
{
	if (count == 0) {
		return -1;
	}
	// Only priority revisits its channel, so only then is it read here (a codeplug read on every step)
	bool prio_ok = s->cfg.priority && s->priority_pos < count && pos_ok(s, s->priority_pos, usable, ctx);
	if (prio_ok && s->since_priority >= SCAN_PRIORITY_EVERY) {
		s->since_priority = 0;
		return s->priority_pos;
	}
	for (uint16_t i = 1; i <= count; i++) {
		uint16_t p = s->direction < 0 ?
			(uint16_t)((s->sweep_pos + count - (i % count)) % count) :
			(uint16_t)((s->sweep_pos + i) % count);
		if (s->cfg.priority && p == s->priority_pos && count > 1) {
			continue;	// visited by the priority revisits
		}
		if (pos_ok(s, p, usable, ctx)) {
			s->sweep_pos = p;
			if (s->cfg.priority) {
				s->since_priority++;
			}
			return p;
		}
	}
	if (prio_ok) {
		s->since_priority = 0;
		return s->priority_pos;	// priority on and its channel is the only one left
	}
	return -1;
}

static bool hz_skipped(const scan_t *s, uint32_t hz, uint32_t step)
{
	for (uint8_t i = 0; i < SCAN_VFO_NUISANCE_MAX && s->skip_hz[i] != 0; i++) {
		uint32_t d = hz > s->skip_hz[i] ? hz - s->skip_hz[i] : s->skip_hz[i] - hz;
		if (d < step / 2 + 1) {
			return true;
		}
	}
	return false;
}

uint32_t scan_next_hz(const scan_t *s, uint32_t hz, uint32_t step)
{
	if (step == 0 || s->hi_hz < s->lo_hz) {
		return 0;
	}
	uint32_t n = (s->hi_hz - s->lo_hz) / step + 1;
	if (s->direction < 0) {
		uint32_t top = s->lo_hz + ((s->hi_hz - s->lo_hz) / step) * step;
		for (uint32_t i = 0; i < n; i++) {
			if (hz <= s->lo_hz || hz > s->hi_hz || hz - s->lo_hz < step) {
				hz = top;
			} else {
				hz -= step;
			}
			if (!hz_skipped(s, hz, step)) {
				return hz;
			}
		}
	} else {
		for (uint32_t i = 0; i < n; i++) {
			if (hz < s->lo_hz || hz > s->hi_hz || s->hi_hz - hz < step) {
				hz = s->lo_hz;
			} else {
				hz += step;
			}
			if (!hz_skipped(s, hz, step)) {
				return hz;
			}
		}
	}
	return 0;
}

#endif
