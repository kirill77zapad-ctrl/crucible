// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The key assignment slots against tests/vectors/key-assign.txt, which the Codeplug Editor's tests read too
// (site/tests/keys.test.mjs): the rules for each function, reading both layouts, and writing. Built with every key
// switch on, as the vectors are
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "input/keyassign.h"

static void lcd_reset(void) {}
static const hal_display_t display = { .request_reset = lcd_reset };
const board_t board = { .display = &display };

static int checks, failures;
#define CHECK(c, line) do { checks++; if (!(c)) { failures++; printf("FAIL line %d: %s\n", line, #c); } } while (0)

// "4B02,0207,...": ten slots; false when the field isn't
static bool slots(const char *s, uint16_t out[KEYASSIGN_SLOTS])
{
	for (unsigned i = 0; i < KEYASSIGN_SLOTS; i++) {
		char *end;
		unsigned long v = strtoul(s, &end, 16);
		if (end == s || v > 0xFFFFu || (*end != (i + 1u < KEYASSIGN_SLOTS ? ',' : '\0'))) {
			return false;
		}
		out[i] = (uint16_t)v;
		s = end + 1;
	}
	return true;
}

int main(void)
{
	FILE *f = fopen("../vectors/key-assign.txt", "r");
	char line[512];
	int n = 0, allows = 0, gets = 0, sets = 0;

	if (f == NULL) {
		printf("FAIL: ../vectors/key-assign.txt\n");
		return 1;
	}
	while (fgets(line, sizeof(line), f) != NULL) {
		char kind[8], a[80], b[80], hold;
		int fn, p, h, hp, hh, role, got;

		n++;
		if (line[0] == '#' || line[0] == '\n') {
			continue;
		}
		if (sscanf(line, "allow %d %d %d %d %d", &fn, &p, &h, &hp, &hh) == 5) {
			allows++;
			CHECK(keyassign_allowed((uint8_t)fn, false) == (p != 0), n);
			CHECK(keyassign_allowed((uint8_t)fn, true) == (h != 0), n);
			CHECK(keyassign_home_allowed((uint8_t)fn, false) == (hp != 0), n);
			CHECK(keyassign_home_allowed((uint8_t)fn, true) == (hh != 0), n);
		} else if (sscanf(line, "%7s %79s %d %c %d %79s", kind, a, &role, &hold, &fn, b) >= 5 &&
			   (strcmp(kind, "get") == 0 || strcmp(kind, "set") == 0)) {
			uint16_t s[KEYASSIGN_SLOTS], want[KEYASSIGN_SLOTS];

			CHECK(slots(a, s) && (hold == 'p' || hold == 'h'), n);
			if (kind[0] == 'g') {
				gets++;
				got = keyassign_get(s, (uint8_t)role, hold == 'h');
				CHECK(got == fn, n);
			} else {
				sets++;
				CHECK(slots(b, want), n);
				keyassign_set(s, (uint8_t)role, hold == 'h', (uint8_t)fn);
				CHECK(memcmp(s, want, sizeof(s)) == 0, n);
			}
		} else {
			CHECK(!"a vector line this test reads", n);
		}
	}
	fclose(f);
	// every function up to two past the last, and both layouts
	CHECK(allows == KEYFN_COUNT + 2, 0);
	CHECK(gets > 0 && sets > 0, 0);
	printf("# %s keyassignVectorTest (%d checks, %d failures; %d allow, %d get, %d set)\n",
	       failures ? "FAILED" : "PASSED", checks, failures, allows, gets, sets);
	return failures != 0;
}
