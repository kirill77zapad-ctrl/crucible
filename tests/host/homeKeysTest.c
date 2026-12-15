// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Settings > Keys > Number keys (docs/spec/ui.md 3, CONFIG_HOME_KEYS), in the UI simulator:
// - on Search every digit and # on Home, pressed and held, does what it does in a firmware without the setting: the
//   same steps run here and in homeKeysTestOff (CONFIG_HOME_KEYS=0), and each must leave the same screen, pixel for
//   pixel;
// - on Shortcuts no digit, pressed or held, whatever it is set to, keys the radio or writes the codeplug.
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "sim/ui_sim.h"
#include "ui/gfx.h"
#include "ui/ui_app.h"
#include "ui/ui_nav.h"
#include "ui/ui_svc.h"

static const struct { const char *geom; sim_map_t map; } radios[] = {
	{ "160x128", SIM_MAP_K }, { "128x64", SIM_MAP_V }, { "240x320i10x5", SIM_MAP_K },
};

// Where Home can be when a key is pressed
static const char *const homes[] = {
	"",					// a DMR channel
	"call:9995678,3100,g",			// ... with a call just heard
	"rx:9995678,3100,g",			// ... and one on the air
	"msg:9991234,Hello",
	"dlmode:fm", "dlmode:fm fmrx",
	"dlmode:p25", "dlmode:nxdn", "dlmode:m17",
	"ysf dlmode:ysf", "ysf dlmode:ysf ysfrx:W1ABC,0 ysfend",
	"vfokey", "vfokey 1 4", "vfokey 1 4 6 5 2",
	"scankey", "quick 7", "long:quick",
	"down pttdown", "pttdown", "datatx", "autotx",
};
// ... and what is pressed there
static const char *const keys[] = {
	"0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "long:0", "long:1", "long:2", "long:3", "long:4", "long:5",
	"long:6", "long:7", "long:8", "long:9", "ctx", "long:ctx", "5 back", "5 back back", "1 2 ok", "6 2 down ok",
	"9 9 9 ctx", "ctx 1", "5 wait:3000",
};
#define COUNT(a)	(sizeof(a) / sizeof((a)[0]))

// Step n's outcome, one line; false past the last step
static bool step(unsigned n, char *out, size_t len)
{
	unsigned r = n / (COUNT(homes) * COUNT(keys)), h = n / COUNT(keys) % COUNT(homes), k = n % COUNT(keys);
	if (r >= COUNT(radios))
		return false;
	char err[200] = "", script[120];
	sim_reset(sim_geom_find(radios[r].geom), radios[r].map);
	snprintf(script, sizeof script, "%s %s", homes[h], keys[k]);
	bool ran = sim_run(script, err, sizeof err);
	ui_app_status_t st;
	ui_app_status(&st);
	uint32_t hash = 2166136261u;
	for (int y = 0; y < gfx_height(); y++)
		for (int x = 0; x < gfx_width(); x++)
			hash = (hash ^ gfx_get_pixel(x, y)) * 16777619u;
	snprintf(out, len, "%s [%s] [%s]: %s depth %u, %u on the air, %u writes, %u beeps, %u checks, %u alerts, pixels %08x%s%s\n",
		 radios[r].geom, homes[h], keys[k], st.screen, st.depth, (unsigned)sim_rec.tx_count,
		 (unsigned)sim_rec.codeplug_writes, (unsigned)sim_rec.beeps, (unsigned)sim_rec.radio_checks,
		 (unsigned)sim_rec.call_alerts, (unsigned)hash, ran ? "" : " FAILED: ", err);
	return true;
}

#if CONFIG_HOME_KEYS
static int fails;

static void search_is_as_before(void)
{
	FILE *off = popen("./homeKeysTestOff steps", "r");
	char mine[500], theirs[500];
	unsigned n = 0, ran = 0;
	for (; off != NULL && step(n, mine, sizeof mine); n++) {
		ran += strstr(mine, "FAILED") == NULL;
		if (fgets(theirs, sizeof theirs, off) != NULL && strcmp(mine, theirs) == 0)
			continue;
		printf("FAIL on Search, unlike a firmware without the setting:\n  %s  %s", mine, theirs);
		fails++;
		break;
	}
	if (off == NULL || pclose(off) != 0 || ran < n * 9 / 10) {
		printf("FAIL homeKeysTestOff: %u steps, %u ran\n", n, ran);
		fails++;
	}
	printf("# %u steps on Search\n", n);
}

// After setup, the key pressed and held leaves the transmitter alone and the codeplug as it was
static unsigned quiet(const char *geom, sim_map_t map, const char *setup, const char *key)
{
	char err[200], script[160];
	sim_reset(sim_geom_find(geom), map);
	snprintf(script, sizeof script, "numkeys:shortcuts %s", setup);
	if (!sim_run(script, err, sizeof err)) {
		printf("FAIL setup %s: %s\n", setup, err);
		fails++;
		return 1;
	}
	sim_record_t was = sim_rec;
	bool tx = sim_view()->state == RS_TX;
	snprintf(script, sizeof script, "%s wait:500", key);
	bool ran = sim_run(script, err, sizeof err);
	if (!ran || sim_rec.tx_count != was.tx_count || (sim_view()->state == RS_TX) != tx ||
	    sim_rec.radio_checks != was.radio_checks || sim_rec.call_alerts != was.call_alerts ||
	    sim_rec.messages_sent != was.messages_sent || sim_rec.codeplug_writes != was.codeplug_writes) {
		printf("FAIL %s [%s] [%s] keys the radio or writes: %s\n", geom, setup, key, ran ? "" : err);
		fails++;
	}
	return 1;
}

static void shortcuts_never_key(void)
{
	unsigned n = 0;
	for (unsigned r = 0; r < COUNT(radios); r++) {
		for (unsigned h = 0; h < COUNT(homes); h++) {
			if (strstr(homes[h], "tx") != NULL || strcmp(homes[h], "rx:9995678,3100,g") == 0)
				continue;	// keyed by the setup itself, and a call that ends by itself
			char setup[100], key[10];
			for (int d = 0; d <= 9; d++) {
				for (int held = 0; held < 2; held++) {
					snprintf(key, sizeof key, "%s%d", held ? "long:" : "", d);
					n += quiet(radios[r].geom, radios[r].map, homes[h], key);
				}
			}
			for (int fn = 0; fn < UI_HOME_FN_COUNT; fn++) {		// every function there is, on one key
				if (!ui_home_fn_built(fn))
					continue;
				snprintf(setup, sizeof setup, "numkey:1,%d %s", fn, homes[h]);
				n += quiet(radios[r].geom, radios[r].map, setup, "1");
				snprintf(setup, sizeof setup, "numhold:1,%d %s", fn, homes[h]);
				n += quiet(radios[r].geom, radios[r].map, setup, "long:1");
			}
			n += quiet(radios[r].geom, radios[r].map, homes[h], "ctx");
		}
	}
	// No more functions than the ones tried here, and no other value is taken
	for (int v = -1; v < 256; v++) {
		if (ui_svc_setting_set(UI_SET_HOME_FN, v) != ui_home_fn_built(v) ||
		    ui_svc_setting_set(UI_SET_HOME_HOLD, v) != ui_home_fn_built(v) || (v > 9 && ui_home_fn_built(v))) {
			printf("FAIL a number key takes the function %d\n", v);
			fails++;
		}
	}
	printf("# %u presses on Shortcuts\n", n);
}
#endif

int main(int argc, char **argv)
{
	char line[500];
	if (argc > 1 && strcmp(argv[1], "steps") == 0) {
		for (unsigned n = 0; step(n, line, sizeof line); n++)
			fputs(line, stdout);
		return 0;
	}
#if CONFIG_HOME_KEYS
	search_is_as_before();
	shortcuts_never_key();
	if (fails == 0)
		printf("# PASSED homeKeysTest\n");
	return fails != 0;
#else
	return 0;
#endif
}
