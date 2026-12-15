// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// D-STAR in the codeplug (core/dstar/dstar_codeplug.c, docs/spec/dstar.md 8) on a simulated NOR flash: the route
// block as the source fork's editor writes it, a channel's block from its tag, the radio record and the callsign
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_kv.h"
#include "codeplug/codeplug_tag.h"
#include "codeplug/codeplug_records.h"
#include "dstar/dstar_codeplug.h"
#include "storage/storage.h"
#include "sim/sim_flash.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

void storage_lock(void) {}
void storage_unlock(void) {}

// The board's air interface (core/radio/radio_dstar.c in the firmware): whether the radio runs kind 9 here
static bool fits = true;
bool radio_dstar_fits(void) { return fits; }
bool radio_p25_fits(void) { return true; }

#define FLASH_SIZE	0x200000u

static const hal_flash_map_t map = {
	.settings_addr = 0x11000u, .settings_size = 0x8000u, .journal_addr = 0x19000u,
	.openfw_eeprom = 0, .openfw_flash = 0x20000u, .openfw_end = FLASH_SIZE,
	.calibration_addr = 0x10000u, .calibration_size = 0x200u,
};

static band_t bands[] = { { 136000000, 174000000, true }, { 400000000, 900000000, true } };

const board_t board = { .name = "test", .bands = bands, .band_count = 2, .power_count = 9, .flash = &sim_flash };

static void fresh(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init());
	codeplug_init();
}

static channel_t make(const char *name, uint32_t rx, uint32_t tx)
{
	channel_t c;

	memset(&c, 0, sizeof c);
	strncpy(c.name, name, CODEPLUG_NAME_LEN);
	c.rx_hz = rx;
	c.tx_hz = tx;
	c.mode = RADIO_MODE_DMR;
	c.rx_only = true;
	c.power = CODEPLUG_POWER_DEFAULT;
	c.color_code = 1;
	c.timeslot = 1;
	c.system = CODEPLUG_SYSTEM_NONE;
	return c;
}


static void route(dstar_route_t *r, const char *ur, const char *rpt1, const char *rpt2)
{
	// A field fills its 9 bytes with no NUL when typed one too long, as a text entry can leave it
	memset(r, 0, sizeof *r);
	strncpy(r->call[DSTAR_UR], ur, sizeof r->call[0]);
	strncpy(r->call[DSTAR_RPT1], rpt1, sizeof r->call[0]);
	strncpy(r->call[DSTAR_RPT2], rpt2, sizeof r->call[0]);
}

static bool packs(const char *ur, const char *rpt1, const char *rpt2, const char *want)
{
	dstar_route_t r;
	uint8_t out[DSTAR_ROUTE_BYTES];

	route(&r, ur, rpt1, rpt2);
	if (!dstar_route_pack(&r, out))
		return want == NULL;
	return want != NULL && memcmp(out, want, DSTAR_ROUTE_BYTES) == 0;
}

static void test_block(void)
{
	dstar_route_t r;

	// The source fork's packing: a module in the last column, a one-letter UR command in the last column
	CHECK(packs("", "", "", "                        "));
	CHECK(packs("cqcqcq", "", "", "CQCQCQ                  "));
	CHECK(packs("E", "n0abc b", "N0ABC G", "       EN0ABC  BN0ABC  G"));
	CHECK(packs("REF001CL", "W1AWXYZB", "W1AWXYZG", "REF001CLW1AWXYZBW1AWXYZG"));
	CHECK(packs("", "N0ABC B", "", NULL));		// one repeater field alone
	CHECK(packs("", "N0ABC", "N0ABC G", NULL));	// no module
	CHECK(packs("", "N0 ABC B", "N0ABC G", NULL));	// a space inside the call
	CHECK(packs("TOOLONGUR", "", "", NULL));
	CHECK(packs("CQ&", "", "", NULL));
	// Decoded: trailing spaces dropped, leading kept (a UR command), a short block is simplex
	dstar_route_decode((const uint8_t *)"       EN0ABC  BN0ABC  G", DSTAR_ROUTE_BYTES, &r);
	CHECK(strcmp(r.call[DSTAR_UR], "       E") == 0 && strcmp(r.call[DSTAR_RPT1], "N0ABC  B") == 0 &&
	      strcmp(r.call[DSTAR_RPT2], "N0ABC  G") == 0);
	dstar_route_decode((const uint8_t *)"CQCQCQ  ", 8, &r);
	CHECK(strcmp(r.call[DSTAR_UR], "CQCQCQ") == 0 && r.call[DSTAR_RPT1][0] == '\0' && r.call[DSTAR_RPT2][0] == '\0');
	dstar_route_decode(NULL, 0, &r);
	CHECK(r.call[DSTAR_UR][0] == '\0');
	// A field the radio can't send reads blank
	dstar_route_decode((const uint8_t *)"CQ&     N0ABC  BN0ABC  G", DSTAR_ROUTE_BYTES, &r);
	CHECK(r.call[DSTAR_UR][0] == '\0' && strcmp(r.call[DSTAR_RPT1], "N0ABC  B") == 0);
	// What decodes packs to the same bytes
	{
		uint8_t out[DSTAR_ROUTE_BYTES];

		dstar_route_decode((const uint8_t *)"       UN0ABC  BN0ABC  G", DSTAR_ROUTE_BYTES, &r);
		CHECK(dstar_route_pack(&r, out) && memcmp(out, "       UN0ABC  BN0ABC  G", DSTAR_ROUTE_BYTES) == 0);
	}
}

static void test_load_and_save(void)
{
	dstar_route_t r, back;
	codeplug_tag_t t = { .kind = CODEPLUG_KIND_DSTAR, .system = CODEPLUG_SYSTEM_NONE, .flags = CODEPLUG_TAG_TX }, rt;
	channel_t c, rd;

	fresh();
	// A channel as the source fork's editor writes it
	c = make("DSTAR", 145670000, 145670000);
	CHECK(codeplug_set_channel(10, &c));
	CHECK(codeplug_tag_write(10, "DSTAR", &t, (const uint8_t *)"CQCQCQ  N0ABC  BN0ABC  G", DSTAR_ROUTE_BYTES));
	CHECK(codeplug_channel(10, &c) && c.kind == CODEPLUG_KIND_DSTAR && !c.rx_only);
	CHECK(strcmp(codeplug_kind_name(c.kind), "D-STAR") == 0);
	fits = false;
	CHECK(!codeplug_kind_built(CODEPLUG_KIND_DSTAR));
	fits = true;
	CHECK(codeplug_kind_built(CODEPLUG_KIND_DSTAR));
	CHECK(dstar_chan_load(10, &c, &back) && strcmp(back.call[DSTAR_UR], "CQCQCQ") == 0 &&
	      strcmp(back.call[DSTAR_RPT2], "N0ABC  G") == 0);
	// The fork's original form: no block, simplex
	c = make("Bare", 145675000, 145675000);
	CHECK(codeplug_set_channel(11, &c));
	t.flags = 0;
	CHECK(codeplug_tag_write(11, "Bare", &t, NULL, 0));
	CHECK(codeplug_channel(11, &c) && c.kind == CODEPLUG_KIND_DSTAR && c.rx_only);
	CHECK(dstar_chan_load(11, &c, &back) && back.call[DSTAR_UR][0] == '\0' && back.call[DSTAR_RPT1][0] == '\0');
	// A kind 9 tag is ours now: not the other editor's sign (channel-modes.md 2.5)
	uint16_t other = 0;
	CHECK(!codeplug_tag_other_layout(&other) && other == 0);
	// A plain channel is not D-STAR
	channel_t plain = make("Plain", 145680000, 145680000);
	CHECK(codeplug_set_channel(12, &plain) && codeplug_channel(12, &plain) && !dstar_chan_load(12, &plain, &back));
	// Saved as D-STAR: the stand-in record, the tag's transmit flag, the packed block
	c = make("Rpt B", 145690000, 145090000);
	c.rx_only = false;
	route(&r, "", "N0ABC B", "N0ABC G");
	CHECK(dstar_chan_save(30, &c, &r));
	CHECK(codeplug_channel(30, &rd) && rd.kind == CODEPLUG_KIND_DSTAR && !rd.rx_only && rd.mode == RADIO_MODE_DMR);
	CHECK(codeplug_tag_read(30, &rt) && rt.kind == CODEPLUG_KIND_DSTAR && (rt.flags & CODEPLUG_TAG_TX) != 0);
	CHECK(dstar_chan_load(30, &rd, &back) && back.call[DSTAR_UR][0] == '\0' && strcmp(back.call[DSTAR_RPT1], "N0ABC  B") == 0);
	// Saved again over it; a route that doesn't pack is refused and leaves it
	route(&r, "E", "", "");
	CHECK(dstar_chan_save(30, &rd, &r) && codeplug_channel(30, &rd) && dstar_chan_load(30, &rd, &back) &&
	      strcmp(back.call[DSTAR_UR], "       E") == 0 && back.call[DSTAR_RPT1][0] == '\0');
	route(&r, "", "N0ABC B", "");
	CHECK(!dstar_chan_save(30, &rd, &r));
	CHECK(codeplug_channel(30, &rd) && dstar_chan_load(30, &rd, &back) && strcmp(back.call[DSTAR_UR], "       E") == 0);
}

static void set_rec(uint8_t kind, const void *s, uint16_t n)
{
	CHECK(codeplug_kv_set((uint16_t)(CODEPLUG_KEY_MODE_SET + kind), (const uint8_t *)s, n));
}

static void test_record(void)
{
	uint8_t rec[DSTAR_REC_BYTES];
	dstar_radio_t r = { .my = "KF8S", .suffix = "ID52", .msg = "Hello from Crucible", .dprs = true }, back;
	char out[DSTAR_CALL_CHARS + 1];

	fresh();
	// Nothing stored: no callsign, D-PRS off
	dstar_radio_load(&back);
	CHECK(back.my[0] == '\0' && back.msg[0] == '\0' && !back.dprs);
	dstar_callsign(out);
	CHECK(out[0] == '\0');
	// The YSF record when it fits in eight
	set_rec(CODEPLUG_KIND_YSF, "KF8S\0\0\0\0\0\0", 10);
	dstar_callsign(out);
	CHECK(strcmp(out, "KF8S") == 0);
	set_rec(CODEPLUG_KIND_YSF, "AB1CDEFGH\0", 10);
	dstar_callsign(out);
	CHECK(out[0] == '\0');
	// Ours: space padded, the flags byte last
	dstar_radio_encode(&r, rec);
	CHECK(memcmp(rec, "KF8S    ID52Hello from Crucible \x01", DSTAR_REC_BYTES) == 0);
	set_rec(CODEPLUG_KIND_DSTAR, rec, sizeof rec);
	dstar_radio_load(&back);
	CHECK(strcmp(back.my, "KF8S") == 0 && strcmp(back.suffix, "ID52") == 0 &&
	      strcmp(back.msg, "Hello from Crucible") == 0 && back.dprs);
	dstar_callsign(out);
	CHECK(strcmp(out, "KF8S") == 0);
	// The source fork's record: the message alone, as typed
	dstar_radio_decode((const uint8_t *)"Hi there", 8, &back);
	CHECK(back.my[0] == '\0' && strcmp(back.msg, "Hi there") == 0 && !back.dprs);
	// Without the flags byte: D-PRS off; a MY with a character out of the set is unset
	dstar_radio_decode((const uint8_t *)"w1aw/p  ABCDmessage 1", 21, &back);
	CHECK(strcmp(back.my, "W1AW/P") == 0 && strcmp(back.suffix, "ABCD") == 0 && strcmp(back.msg, "message 1") == 0 &&
	      !back.dprs);
	dstar_radio_decode((const uint8_t *)"W1-AW       Twenty one characters!!", 33, &back);
	CHECK(back.my[0] == '\0' && strcmp(back.msg, "Twenty one character") == 0);
	// The checks the radio's text entry uses
	CHECK(dstar_my_ok("") && dstar_my_ok("KF8S/P") && dstar_my_ok("AB1CDEFG"));
	CHECK(!dstar_my_ok("AB1CDEFGH") && !dstar_my_ok("W1 AW") && !dstar_my_ok("w1aw") && !dstar_my_ok("W1-AW"));
	CHECK(dstar_suffix_ok("") && dstar_suffix_ok("ID52") && dstar_suffix_ok("A B") && !dstar_suffix_ok("ID520") &&
	      !dstar_suffix_ok("id"));
}

// The radio's own writes (My radio): the other flag bits kept, all blank removes the record
static void test_record_save(void)
{
	uint8_t raw[DSTAR_REC_BYTES + 8];
	dstar_radio_t r;

	fresh();
	memset(&r, 0, sizeof r);
	strcpy(r.my, "KF8S");
	CHECK(dstar_radio_save(&r));
	CHECK(codeplug_mode_settings(CODEPLUG_KIND_DSTAR, raw, sizeof raw) == (int)DSTAR_REC_BYTES);
	CHECK(memcmp(raw, "KF8S    ", 8) == 0 && raw[DSTAR_REC_FLAGS] == 0u);
	// A flag bit this firmware doesn't know, set by another writer, survives a D-PRS change
	raw[DSTAR_REC_FLAGS] = 0x84u;
	set_rec(CODEPLUG_KIND_DSTAR, raw, DSTAR_REC_BYTES);
	dstar_radio_load(&r);
	r.dprs = true;
	CHECK(dstar_radio_save(&r));
	CHECK(codeplug_mode_settings(CODEPLUG_KIND_DSTAR, raw, sizeof raw) == (int)DSTAR_REC_BYTES &&
	      raw[DSTAR_REC_FLAGS] == 0x85u);
	r.dprs = false;
	CHECK(dstar_radio_save(&r));
	CHECK(codeplug_mode_settings(CODEPLUG_KIND_DSTAR, raw, sizeof raw) == (int)DSTAR_REC_BYTES &&
	      raw[DSTAR_REC_FLAGS] == 0x84u);
	// Send D-PRS: its own bit, read back
	r.dprs_tx = true;
	CHECK(dstar_radio_save(&r));
	CHECK(codeplug_mode_settings(CODEPLUG_KIND_DSTAR, raw, sizeof raw) == (int)DSTAR_REC_BYTES &&
	      raw[DSTAR_REC_FLAGS] == 0x86u);
	dstar_radio_load(&r);
	CHECK(r.dprs_tx && !r.dprs);
	r.dprs_tx = false;
	CHECK(dstar_radio_save(&r));
	CHECK(codeplug_mode_settings(CODEPLUG_KIND_DSTAR, raw, sizeof raw) == (int)DSTAR_REC_BYTES &&
	      raw[DSTAR_REC_FLAGS] == 0x84u);
	// Blank text with a flag kept: still a record; blank and no flag: none
	r.my[0] = '\0';
	CHECK(dstar_radio_save(&r));
	CHECK(codeplug_mode_settings(CODEPLUG_KIND_DSTAR, raw, sizeof raw) == (int)DSTAR_REC_BYTES);
	raw[DSTAR_REC_FLAGS] = 0u;
	set_rec(CODEPLUG_KIND_DSTAR, raw, DSTAR_REC_BYTES);
	CHECK(dstar_radio_save(&r));
	CHECK(codeplug_mode_settings(CODEPLUG_KIND_DSTAR, raw, sizeof raw) <= 0);
}

int main(void)
{
	test_block();
	test_load_and_save();
	test_record();
	test_record_save();
	printf("# dstarCodeplugTest %s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
	return failures ? 1 : 0;
}
