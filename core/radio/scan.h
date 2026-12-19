// SPDX-License-Identifier: MIT AND GPL-3.0-or-later
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 lyra XE1POC
// Copyright (c) 2026 David Behnke
// The scan engine (docs/spec/radio-features.md 2): when to move on, where to go next, nuisance delete. No hardware and
// no channel reading here: the radio core (radio_sm.c) tunes, reads the codeplug and tells the engine what it hears.
//
// Phases on each stop: LISTEN (settle, then listen for the dwell time) -> PROBE (a carrier but nothing to stop for
// yet: waiting for the RX tone on FM or a call on DMR; longer while the signal is of the channel's own kind, "sync":
// DMR bursts with its color code) -> HOLD (stopped on a signal) -> RESUME (the signal ended: waiting the resume delay
// before moving on). Resume modes: TIME also moves on after the hold time while the signal
// lasts; CARRIER waits for the signal to end; STOP ends the scan on the first signal.
#ifndef RADIO_SCAN_H
#define RADIO_SCAN_H

#include <stdint.h>
#include <stdbool.h>
#include "codeplug/codeplug.h"

typedef enum { SCAN_OFF, SCAN_ZONE, SCAN_VFO, SCAN_DUAL } scan_kind_t;
typedef enum { SCAN_PH_LISTEN, SCAN_PH_PROBE, SCAN_PH_HOLD, SCAN_PH_RESUME, SCAN_PH_PAUSED } scan_phase_t;
typedef enum { SCAN_RESUME_TIME, SCAN_RESUME_CARRIER, SCAN_RESUME_STOP } scan_resume_t;
typedef enum { SCAN_ACT_NONE, SCAN_ACT_NEXT, SCAN_ACT_STOP } scan_act_t;

#ifndef SCAN_SETTLE_MS			// a board define overrides it (radio_sm.h, the scan timing)
#define SCAN_SETTLE_MS		50	// readings right after a retune belong to the last stop
#endif
#define SCAN_PRIORITY_EVERY	2	// with priority on: the priority channel again after this many others
#define SCAN_PEEK_MS		2000	// a zone's priority channel: checked this often while another channel holds
#define SCAN_NO_PEEK		0xFFFFu	// scan_t.peek_from: no peek under way
#define SCAN_VFO_NUISANCE_MAX	8	// frequencies a VFO scan can skip
#define SCAN_FLOOR_STOPS	8	// the signal strength floor: the lowest reading of the last this many stops
#define SCAN_QUIET_FLOOR_STOPS	4	// the early exit on strength needs a floor from at least this many stops

typedef struct {
	uint16_t settle_ms;	// readings this soon after a retune belong to the last stop (0 = SCAN_SETTLE_MS)
	uint16_t dwell_ms;	// listen time per stop with nothing heard (from the retune)
	uint16_t probe_ms;	// a carrier without a tone match (FM) or a call (DMR): wait this long for one
	uint16_t sync_ms;	// ... and this long (from the probe's start) once sync was heard on this stop (0 = probe_ms)
	uint16_t carrier_hold_ms;	// a carrier (or sync) heard this recently still counts: DMR direct mode is on air
				// 30 ms in every 60, and the noise reading follows the bursts (0 = only the reading now)
	uint16_t hold_ms;	// TIME: move on after this long on a signal, 0 = never
	uint16_t delay_ms;	// after the signal ends, move on after this long
	uint8_t resume;		// scan_resume_t
	bool priority;		// revisit the priority channel (zone scans): the start channel unless scan_watch
	uint8_t quiet_polls;	// early exit: leave an empty stop after this many quiet polls in a row past the settle
				// (scan_quiet), before the dwell; 0 = the full dwell
} scan_cfg_t;

// What empty stops cost (scan_timed): a stop left from LISTEN with nothing heard. tune: how long the retune held the
// radio task; stop: from this stop's retune to the next one's, the retune included
enum { SCAN_T_SAME, SCAN_T_CHANGE, SCAN_T_KINDS };	// the channel's mode as the stop before's, or another
typedef struct {
	uint32_t n;
	uint32_t tune_us_sum, tune_us_max;
	uint32_t stop_ms_sum, stop_ms_max;
} scan_time_t;

typedef struct {
	uint8_t kind;		// scan_kind_t
	int8_t direction;	// +1: up (default); -1: down
	uint8_t phase;		// scan_phase_t
	uint32_t phase_ms;	// when the phase began
	uint32_t tuned_ms;	// when the current stop was tuned
	uint32_t heard_ms;	// this stop: the last poll with a carrier or sync (heard: one since the settle)
	bool heard;
	bool synced;		// this stop: sync heard
	uint8_t quiet;		// this stop: quiet polls in a row since the settle (scan_quiet)
	int8_t early;		// this stop: the extra reading between polls (scan_early): 0 none, 1 quiet, -1 heard
	uint32_t quiet_exits;	// stops left early (debug link)
	scan_cfg_t cfg;
	// Where the scan started (CANCEL goes back there; priority revisits it). Dual watch keeps its two channels
	// in the radio core, which alternates between them on SCAN_ACT_NEXT
	uint16_t origin_pos;
	uint32_t origin_hz;
	uint32_t origin_tx_hz;
	bool origin_vfo;
	uint16_t sweep_pos;	// the zone sweep's last position (priority revisits don't move it)
	uint8_t since_priority;	// stops since the priority channel
	// The channel priority revisits: the start channel, or the zone's own priority channel (watch). With watch, a
	// hold elsewhere is left for a quick look at it every SCAN_PEEK_MS (scan_peek_due)
	uint16_t priority_pos;
	bool watch;
	uint16_t peek_from;	// a peek under way: the held position to go back to (SCAN_NO_PEEK: none)
	uint32_t peek_hold_ms;	// ... and when its hold began, kept through the peek (the hold time counts on)
	bool peek_back;		// this stop is the one a peek came back to: a pause in its signal keeps that time too
	uint32_t peeks;		// peeks made (debug link)
	// Nuisance delete: zone positions, or VFO frequencies, left out until the scan stops
	uint8_t skip[(CODEPLUG_ZONE_MAX + 7) / 8];
	uint32_t skip_hz[SCAN_VFO_NUISANCE_MAX];
	uint8_t skipped;
	// VFO range (inclusive)
	uint32_t lo_hz, hi_hz;
	// The signal strength floor (scan_level): each stop's lowest reading past the settle, for the last stops
	int16_t stop_min_dbm;
	bool stop_min_ok;
	int16_t floor_dbm[SCAN_FLOOR_STOPS];
	uint8_t floor_n, floor_at;
	// Statistics for the debug link
	uint32_t steps;
	uint32_t holds;
	uint32_t probes;	// stops probed
	uint32_t stats_synced;	// stops with sync heard
	scan_time_t times[SCAN_T_KINDS];
	bool t_open;		// this stop's retune was timed (scan_timed)
	uint8_t t_kind;
	uint32_t t_tune_us;
} scan_t;

// Whether a zone position can be scanned (readable, not scan_skip); supplied by the radio core
typedef bool (*scan_usable_fn)(uint16_t pos, void *ctx);

void scan_begin(scan_t *s, uint8_t kind, const scan_cfg_t *cfg, uint32_t now_ms);
void scan_end(scan_t *s);
static inline bool scan_on(const scan_t *s) { return s->kind != SCAN_OFF; }

// The radio core tuned a new stop. now_ms: the time read before the retune
void scan_tuned(scan_t *s, uint32_t now_ms);
// ... and that retune took tune_us, to the channel's mode as before (SCAN_T_SAME) or another: counted in times[] when
// the stop turns out empty, closed by the next scan_tuned
void scan_timed(scan_t *s, uint8_t kind, uint32_t tune_us);
// Every poll while scanning (not while paused). active: a signal worth stopping for (FM: the squelch is open with
// the right tone; DMR: a call that passes the filters is playing). carrier: something on the frequency. sync: a
// signal of the channel's own kind (DMR: bursts with its color code; it counts as a carrier too)
scan_act_t scan_poll(scan_t *s, uint32_t now_ms, bool active, bool carrier, bool sync);
// Every poll before scan_poll: whether the stop reads clearly empty (well past the carrier tests' lines). Past the
// settle, cfg.quiet_polls quiet polls in a row with no carrier heard on the stop end its listen early
void scan_quiet(scan_t *s, uint32_t now_ms, bool quiet);
// An extra reading between two polls, before the settle (a zone scan's DMR stop, radio-features.md 2): it only
// records whether it heard something. The first one of a stop counts
void scan_early(scan_t *s, bool quiet);
// A signal strength reading on this stop (every poll): past the settle, it counts toward the floor
void scan_level(scan_t *s, uint32_t now_ms, int16_t dbm);
// The lowest reading of the last SCAN_FLOOR_STOPS stops before this one (what the receiver reads on an empty
// channel, give or take a signal on every one of them). False before a stop has been read
bool scan_floor(const scan_t *s, int16_t *dbm);
// The number of stops scan_floor is taken from
static inline uint8_t scan_floor_stops(const scan_t *s) { return s->floor_n; }
// Monitor held, or anything else that stops the stepping for a while; resume restarts the current stop's listen
void scan_pause(scan_t *s, bool paused, uint32_t now_ms);
// Our own transmission on this stop (dual watch keeps going through PTT): every poll while it lasts. After it, the
// stop waits as after a signal (RESUME: the delay, or a reply holds it)
void scan_talked(scan_t *s, uint32_t now_ms);

// The zone's priority channel at pos watched (after scan_begin): priority revisits go there, not to the start channel,
// and a hold elsewhere looks at it every SCAN_PEEK_MS
void scan_watch(scan_t *s, uint16_t pos);
// A look at the priority channel is due: watching, held on another position at for SCAN_PEEK_MS, no peek under way
bool scan_peek_due(const scan_t *s, uint16_t at, uint32_t now_ms);
// The look begins (before the retune to the priority channel): from is the held position to come back to
void scan_peek_begin(scan_t *s, uint16_t from);
// Back on the held position (after its retune, scan_tuned): it holds again with its hold's time as it was. A signal
// gone by now ends the hold as usual (RESUME), and one back after a gap (a DMR late entry) holds with that time too
void scan_peek_back(scan_t *s);

// The next zone position of count, skipping nuisance-deleted and unusable ones, with priority revisits (SCAN_ZONE).
// -1 when nothing can be scanned
int scan_next_pos(scan_t *s, uint16_t count, scan_usable_fn usable, void *ctx);
// The next VFO frequency after hz by step inside [lo_hz, hi_hz], wrapping, skipping nuisance frequencies. 0 if none
uint32_t scan_next_hz(const scan_t *s, uint32_t hz, uint32_t step);

// Leave this stop out until the scan ends. False if it was already left out or the list is full
bool scan_nuisance_pos(scan_t *s, uint16_t pos);
bool scan_nuisance_hz(scan_t *s, uint32_t hz);
bool scan_pos_skipped(const scan_t *s, uint16_t pos);

#endif
