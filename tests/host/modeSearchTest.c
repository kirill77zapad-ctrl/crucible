// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The mode search's state machine (core/radio/mode_search.c): the order, the dwell, a mode that can't start, a signal
// that goes away, and the end. Its glue in the radio core is radioCoreTest's
#include <stdio.h>
#include "radio/mode_search.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define BIT(m)	(1u << (m))
#define ALL	(BIT(MODE_SEARCH_MODES) - 1u)

static mode_search_t s;
static uint32_t now;

// Poll every 25 ms with the same evidence until a step that is not STAY; ms: how long it took
static mode_search_step_t wait_step(mode_search_evidence_t heard, uint32_t *ms)
{
	uint32_t t0 = now;
	for (;;) {
		mode_search_step_t st = mode_search_poll(&s, now, heard);
		if (st != MODE_SEARCH_STAY || now - t0 > 2 * MODE_SEARCH_LIMIT_MS) {
			*ms = now - t0;
			return st;
		}
		now += 25;
	}
}

static void test_order(void)
{
	uint32_t ms, sum = 0;
	CHECK(mode_search_start(&s, ALL, now) == MODE_SEARCH_TRY);
	for (unsigned i = 0; i < MODE_SEARCH_MODES; i++) {
		CHECK(mode_search_trial(&s) == i);
		CHECK(mode_search_tuned(&s, now, true) == MODE_SEARCH_STAY);
		CHECK(wait_step(MODE_SEARCH_NOTHING, &ms) == MODE_SEARCH_TRY);
		CHECK(ms >= 500 && ms <= 1000);
		sum += ms;
	}
	CHECK(mode_search_trial(&s) == 0);	// round again
	CHECK(sum == 5700);
	// Only the modes asked for
	CHECK(mode_search_start(&s, BIT(MODE_SEARCH_P25) | BIT(MODE_SEARCH_YSF), now) == MODE_SEARCH_TRY);
	CHECK(mode_search_trial(&s) == MODE_SEARCH_YSF);
	mode_search_tuned(&s, now, true);
	CHECK(wait_step(MODE_SEARCH_NOTHING, &ms) == MODE_SEARCH_TRY && mode_search_trial(&s) == MODE_SEARCH_P25);
	mode_search_tuned(&s, now, true);
	CHECK(wait_step(MODE_SEARCH_NOTHING, &ms) == MODE_SEARCH_TRY && mode_search_trial(&s) == MODE_SEARCH_YSF);
}

static void test_found(void)
{
	for (unsigned m = 0; m < MODE_SEARCH_MODES; m++) {
		uint32_t ms;
		mode_search_step_t st = mode_search_start(&s, ALL, now);
		while (st == MODE_SEARCH_TRY) {
			mode_search_tuned(&s, now, true);
			st = wait_step(mode_search_trial(&s) == m ? MODE_SEARCH_SURE : MODE_SEARCH_NOTHING, &ms);
		}
		CHECK(st == MODE_SEARCH_DONE && s.phase == MODE_SEARCH_FOUND && mode_search_trial(&s) == m);
		CHECK(!mode_search_running(&s));
		CHECK(mode_search_poll(&s, now, MODE_SEARCH_SURE) == MODE_SEARCH_STAY);	// over
		CHECK(!mode_search_cancel(&s) && s.phase == MODE_SEARCH_IDLE);		// the result is forgotten
	}
}

// Nothing sure: NONE after the limit, with or without syncs that never become a call
static void test_none(void)
{
	for (int heard = MODE_SEARCH_NOTHING; heard <= MODE_SEARCH_HEARD; heard++) {
		uint32_t ms, t0 = now;
		mode_search_step_t st = mode_search_start(&s, ALL, now);
		while (st == MODE_SEARCH_TRY) {
			mode_search_tuned(&s, now, true);
			st = wait_step((mode_search_evidence_t)heard, &ms);
		}
		CHECK(st == MODE_SEARCH_DONE && s.phase == MODE_SEARCH_NONE);
		CHECK(now - t0 == MODE_SEARCH_LIMIT_MS);
	}
}

static void test_lost(void)
{
	uint32_t ms;
	// A sync keeps the receiver there longer, not for ever
	mode_search_start(&s, ALL, now);
	mode_search_tuned(&s, now, true);
	CHECK(wait_step(MODE_SEARCH_HEARD, &ms) == MODE_SEARCH_TRY && ms == 2000);
	// The signal goes away in the extra time: on to the next mode at once
	mode_search_tuned(&s, now, true);
	uint32_t t0 = now;
	for (; now - t0 < 700; now += 25)
		CHECK(mode_search_poll(&s, now, MODE_SEARCH_HEARD) == MODE_SEARCH_STAY);
	CHECK(mode_search_poll(&s, now, MODE_SEARCH_NOTHING) == MODE_SEARCH_TRY);
	CHECK(mode_search_trial(&s) == MODE_SEARCH_NXDN);
	// ... and back a round later, it is found
	mode_search_step_t st = MODE_SEARCH_TRY;
	while (st == MODE_SEARCH_TRY) {
		mode_search_tuned(&s, now, true);
		st = wait_step(mode_search_trial(&s) == MODE_SEARCH_YSF ? MODE_SEARCH_SURE : MODE_SEARCH_NOTHING, &ms);
	}
	CHECK(s.phase == MODE_SEARCH_FOUND && mode_search_trial(&s) == MODE_SEARCH_YSF);
}

static void test_cant(void)
{
	CHECK(mode_search_start(&s, 0, now) == MODE_SEARCH_DONE && s.phase == MODE_SEARCH_NONE);
	// A mode that doesn't start is left out; when none does, the search ends
	CHECK(mode_search_start(&s, ALL, now) == MODE_SEARCH_TRY);
	unsigned tries = 1;
	while (mode_search_tuned(&s, now, false) == MODE_SEARCH_TRY)
		tries++;
	CHECK(tries == MODE_SEARCH_MODES && s.phase == MODE_SEARCH_NONE);
	mode_search_start(&s, ALL, now);
	CHECK(mode_search_cancel(&s) && s.phase == MODE_SEARCH_IDLE);
	CHECK(mode_search_tuned(&s, now, true) == MODE_SEARCH_STAY && s.phase == MODE_SEARCH_IDLE);
}

int main(void)
{
	for (int i = 0; i < 2; i++) {
		now = i == 0 ? 1000 : UINT32_MAX - 3000;	// and across the clock's wrap
		test_order();
		test_found();
		test_none();
		test_lost();
		test_cant();
	}
	printf("modeSearchTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
