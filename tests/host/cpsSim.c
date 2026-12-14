// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// The open-firmware CPS shim on a simulated 16 MB flash with the DM-1701 map, served on stdin / stdout, so host tools
// (tools/cps_client.py --exec) can be tested without a radio. The debug link's frames on the same stream get VERSION
// and the fast codeplug protocol (CODEPLUG, docs/spec/cps-fast.md; tools/cps_fast.py --exec):
//
//   cpsSim [--populate] [--image FILE] [--dump FILE] [--list] [--kinds] [--detail] [--iddb ID]... [--nxdn ID]... [--no-staging]
//          [--features LIST] [--release NAME]
//
// --populate stores a small codeplug first, --image loads a flash image (file offset = flash address), --dump
// writes the flash to FILE when stdin closes, --list prints the stored channels, contacts and zones and exits, --kinds
// prints the channel kinds this build runs and exits.
// --detail prints every record the radio reads, with all its fields, and the ID database's text for each --iddb ID
// (the NXDN ID directory's callsign for each --nxdn unit ID, nxdn-iddb.md, when a --nxdn is given)
// (the web codeplug editor's tests compare their decoder with it, site/tests/codeplug.test.mjs). With the channel
// tags it prints each tagged channel's mode as the radio reads it, the radio-wide mode records and another editor's
// signs: the codeplug regression check's dump (cpdump, docs/dev/cps-and-codeplug.md), whose twin is
// site/tests/cpdump.mjs. Built with modes off (make cpdump-off), the same image prints what such a build reads. A "reboot" (C 6 0 /
// 1) re-reads the settings and the codeplug, as the radio would after its restart. --no-staging takes the staging area
// out of the map (a radio whose fast protocol writes go through the journal block by block). --features sets the
// VERSION features list, so a host can be shown an older radio (without CPS_FAST or IDDB_COMPACT). --release adds
// VERSION's release= (a release build, as tools/kf8s_build.py stamps it); without it the radio runs no release.
//
// Built with SIM_RADIO_H (make sim-radio), it is one real radio instead: that board's name, flash map, power levels
// and features, from its sources (site/tests/fixtures.py sim_radios), and it answers GET_VIEW's power section with the
// firmware's own text (debuglink_view_power.c). --board-name reports another name (older firmware's alias) and
// --master N sets the radio's own default power level, the one a channel at Radio Default runs at.
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "cps/cps_openfw.h"
#include "cps/cps_fast.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "codeplug/codeplug.h"
#include "codeplug/dmr_iddb.h"
#include "ysf/ysf_codeplug.h"
#include "codeplug/codeplug_tag.h"
#include "codeplug/codeplug_records.h"
#if CONFIG_P25
#include "p25/p25_codeplug.h"
#endif
#if CONFIG_NXDN
#include "nxdn/nxdn_codeplug.h"
#endif
#if CONFIG_M17
#include "m17/m17_codeplug.h"
#endif
#include "settings/settings.h"
#include "storage/storage.h"
#include "sim/sim_flash.h"
#include "debuglink/debuglink.h"
#include "debuglink/dl_fmt.h"
#ifdef SIM_RADIO_H
#include SIM_RADIO_H
#endif

void storage_lock(void) {}
void storage_unlock(void) {}
void storage_quick_lock(void) {}
void storage_quick_unlock(void) {}

#define FLASH_SIZE	0x1000000u

#ifdef SIM_RADIO_H
static hal_flash_map_t map = { SIM_MAP };
#else
static hal_flash_map_t map = {
	.settings_addr = 0x011000u, .settings_size = 0x008000u, .journal_addr = 0x019000u,
	.openfw_eeprom = 0, .openfw_flash = 0x020000u, .openfw_end = 0xE00000u,
	.calibration_addr = 0x010000u, .calibration_size = 0x200u,
	.native_addr = 0xE00000u, .native_size = 0x100000u,
	.staging_addr = 0xF00000u, .staging_size = 0x040000u,
#if CONFIG_VOICE_PROMPTS
	.voice_addr = 0xF40000u, .voice_size = 0x0C0000u,	// the DM-1701's voice area (CPS-fast area 1)
#endif
};
#endif

// The simulated radio's air interface carries every mode its build has (codeplug_modes.h CODEPLUG_RUNS_*)
#if CONFIG_P25
bool radio_p25_fits(void) { return true; }
#endif
#if CONFIG_NXDN
bool radio_nxdn_fits(void) { return true; }
#endif
#if CONFIG_YSF
bool radio_ysf_fits(void) { return true; }
#endif
#if CONFIG_M17
bool radio_m17_fits(void) { return true; }
#endif
#if CONFIG_DSTAR
bool radio_dstar_fits(void) { return true; }
#endif

static uint32_t radio_type(void) { return 8; }
static const hal_cps_t cps_info = { .radio_type = radio_type };
static band_t bands[] = { { 136000000, 174000000, true }, { 400000000, 480000000, true } };
#ifdef SIM_RADIO_H
const board_t board = { .name = SIM_NAME, .bands = bands, .band_count = 2, .flash = &sim_flash, .cps = &cps_info,
			.power_count = SIM_POWER_COUNT, .power_names = sim_power_names, .power_bands = SIM_POWER_BANDS,
			.power_band_count = SIM_POWER_BAND_COUNT, .power_default = SIM_POWER_DEFAULT,
			.power_bytes = SIM_POWER_BYTES };
static const char *board_name = SIM_NAME;
#else
const board_t board = { .name = "sim", .bands = bands, .band_count = 2, .power_count = 9, .flash = &sim_flash,
			.cps = &cps_info };
static const char *board_name = "sim";
#endif

static uint32_t millis(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static void out(const uint8_t *buf, size_t len)
{
	while (len > 0) {
		ssize_t n = write(1, buf, len);
		if (n <= 0) {
			if (errno == EINTR) {
				continue;
			}
			exit(1);
		}
		buf += n;
		len -= (size_t)n;
	}
}

static void boot(void);

static void sim_reboot(bool save)
{
	fprintf(stderr, "cpsSim: %s\n", save ? "save and reboot" : "reboot");
	boot();
}

static const cps_io_t io = { .write = out, .reboot = sim_reboot };

static void boot(void)
{
	storage_init();
	cps_fast_resume();
	settings_init();
	codeplug_init();
	cps_init(&io);
}

static void populate(void)
{
	for (uint16_t n = 1; n <= 40; n++) {
		channel_t c;
		memset(&c, 0, sizeof(c));
		snprintf(c.name, sizeof(c.name), "Sim %u", n);
		c.rx_hz = c.tx_hz = 446000000u + n * 12500u;
		c.mode = n % 2 ? RADIO_MODE_FM : RADIO_MODE_DMR;
		c.power = CODEPLUG_POWER_DEFAULT;
		c.color_code = 1;
		c.timeslot = 1;
		codeplug_set_channel(n, &c);
	}
	zone_t z;
	memset(&z, 0, sizeof(z));
	strcpy(z.name, "Sim zone");
	z.count = 10;
	for (uint16_t i = 0; i < 10; i++) {
		z.channels[i] = (uint16_t)(1 + i * 3);
	}
	codeplug_set_zone(0, &z);
	codeplug_set_radio_name("Q0SIM");
#if CONFIG_DMR
	codeplug_set_dmr_id(9990001);
	contact_t ct = { "TG 91", 91, CONTACT_GROUP, 0 };
	codeplug_set_contact(1, &ct);
#endif
	for (unsigned i = 0; i < 20; i++) {
		sim_flash_data[0x7524 + i] = (uint8_t)(0x40 + i);	// quick keys
	}
}

// What the radio's codeplug holds, one line each, for a test to compare
static void list(void)
{
	printf("source %d channels %u\n", (int)codeplug_source(), (unsigned)codeplug_channel_count());
	for (uint16_t n = 1; n <= codeplug_channel_count(); n++) {
		channel_t c;
		if (codeplug_channel(n, &c)) {
			printf("channel %u \"%s\" rx %u tx %u mode %u bw %u cc %u ts %u contact %u\n", (unsigned)n, c.name,
			       (unsigned)c.rx_hz, (unsigned)c.tx_hz, c.mode, c.bw, c.color_code, c.timeslot, (unsigned)c.contact);
		}
	}
#if CONFIG_DMR
	for (uint16_t n = 1; n <= 4; n++) {
		contact_t ct;
		if (codeplug_contact(n, &ct)) {
			printf("contact %u \"%s\" id %u type %u\n", (unsigned)n, ct.name, (unsigned)ct.id, ct.type);
		}
	}
#endif
	for (uint16_t z = 0; z < 4; z++) {
		zone_t zn;
		if (codeplug_zone(z, &zn)) {
			printf("zone %u \"%s\" %u:", (unsigned)z, zn.name, (unsigned)zn.count);
			for (uint16_t i = 0; i < zn.count; i++) {
				printf(" %u", (unsigned)zn.channels[i]);
			}
			printf("\n");
		}
	}
}

static void print_tone(const char *label, const subtone_t *t)
{
	if (t->type == TONE_CTCSS) {
		printf(" %s %u.%u", label, t->value / 10u, t->value % 10u);
	} else if (t->type == TONE_DCS || t->type == TONE_DCS_INV) {
		printf(" %s D%03o%c", label, (unsigned)t->value, t->type == TONE_DCS_INV ? 'I' : 'N');
	} else {
		printf(" %s -", label);
	}
}

// A tagged channel's mode as the radio reads it: the kind (0xFE another editor's), whether this build runs it, its
// system, the tag's stored block in hex (its first 64 octets; "-" for another editor's), and the fields of a mode
// this build has
static void mode_line(uint16_t n, const channel_t *c)
{
	if (c->kind == CODEPLUG_KIND_NONE) {
		return;
	}
	uint8_t b[64 + CODEPLUG_TAG_HEAD_MAX];	// codeplug_tag_params reads the header into it too
	int len = codeplug_tag_params(n, c, b, 64);
	printf("mode %u kind %u runs %u sys %u rxonly %u block ", (unsigned)n, c->kind,
	       c->kind != CODEPLUG_KIND_OTHER && codeplug_kind_built(c->kind), c->system, c->rx_only);
	for (int i = 0; i < len && i < 64; i++) {
		printf("%02x", b[i]);
	}
	if (len <= 0) {
		printf("-");
	}
#if CONFIG_DMR_AES
	if (c->kind == CODEPLUG_KIND_DMR_AES) {
		printf(" ref %u", (unsigned)c->aes_ref);
	}
#endif
#if CONFIG_P25
	p25_conv_t p;
	if (c->kind == CODEPLUG_KIND_P25 && p25_conv_params(n, c, &p)) {
		printf(" rxnac %03x txnac %03x squelch %u encrypted %u", p.rx_nac, p.tx_nac, p.squelch,
		       p25_conv_encrypted(n, c));
	}
#endif
#if CONFIG_NXDN
	nxdn_conv_cfg_t x;
	if (c->kind == CODEPLUG_KIND_NXDN && nxdn_conv_load(n, c, &x)) {
		printf(" rate %u rxran %u txran %u squelch %u unit %u cipher %u key %u", x.conv.rate9600 ? 9600u : 4800u,
		       x.conv.rx_ran, x.conv.tx_ran, x.conv.squelch, x.unit_id, x.tx_cipher, x.tx_key_id);
	}
#endif
#if CONFIG_M17
	m17_chan_t m;
	if (c->kind == CODEPLUG_KIND_M17 && m17_chan_load(n, c, &m)) {
		printf(" can %u hearany %u dest \"%s\"", m.can, m.hear_any, m.dest);
	}
#endif
	printf("\n");
}

// The radio-wide mode records and another editor's signs (channel-modes.md 2.5)
static void mode_records(void)
{
	uint16_t tags = 0;
	bool other = codeplug_tag_other_layout(&tags);
	printf("modes other %u tags %u", other, (unsigned)tags);
#if CONFIG_P25
	printf(" p25unit %u", (unsigned)p25_radio_unit_id(codeplug_dmr_id()));
#endif
#if CONFIG_NXDN
	printf(" nxdnunit %u", (unsigned)nxdn_radio_unit_id());
#endif
#if CONFIG_M17
	uint8_t b[M17_CP_CALL_LEN + 8];	// the record's own callsign, without m17_callsign's fallbacks
	m17_radio_t r;
	m17_radio_decode(b, codeplug_mode_settings(CODEPLUG_KIND_M17, b, sizeof b), &r);
	printf(" m17call \"%s\"", r.callsign);
#endif
	printf("\n");
}

// The kinds this build runs (--kinds): what its dump's twin is told, so it prints the same fields
#define KIND_BUILT(id, token, name, built)	if (codeplug_kind_built(id)) printf(" %u", (unsigned)id);
static void kinds(void)
{
	printf("kinds");
	CODEPLUG_KINDS(KIND_BUILT)
	printf("\n");
}
#undef KIND_BUILT

// Every record with every field the radio reads, one line each (--detail)
static uint32_t units[64];
static unsigned unit_count;

static void detail(const uint32_t *ids, unsigned id_count)
{
	char name[CODEPLUG_NAME_LEN + 1], line2[CODEPLUG_NAME_LEN + 1];
	codeplug_radio_name(name);
	printf("general name \"%s\"", name);
#if CONFIG_DMR
	printf(" id %u", (unsigned)codeplug_dmr_id());
#endif
	codeplug_boot_text(name, line2);
	printf(" boot \"%s\" \"%s\"\n", name, line2);
	for (uint16_t n = 1; n <= CODEPLUG_CHANNELS_MAX; n++) {
		channel_t c;
		if (!codeplug_channel(n, &c)) {
			continue;
		}
		printf("channel %u \"%s\" rx %u tx %u mode %u bw %u power %u tot %u", (unsigned)n, c.name, (unsigned)c.rx_hz,
		       (unsigned)c.tx_hz, c.mode, c.bw, c.power, (unsigned)c.tot_s);
		print_tone("rxtone", &c.rx_tone);
		print_tone("txtone", &c.tx_tone);
		printf(" cc %u ts %u contact %u list %u id %u dmo %u rxonly %u skip %u vox %u nobeep %u noeco %u roam %u"
		       " burst %u alias %u badcrc %u\n", c.color_code, c.timeslot, (unsigned)c.contact, (unsigned)c.listen_list,
		       (unsigned)c.dmr_id, c.dmo, c.rx_only, c.scan_skip, c.vox, c.no_beep, c.no_eco, c.roam, c.tone_burst,
		       c.alias_tx, c.accept_bad_crc);
#if CONFIG_YSF
		ysf_chan_t y;
		if (ysf_chan_load(n, &c, &y)) {
			printf("ysf %u txdgid %u rxdgid %u voice %u narrow %u\n", (unsigned)n, y.tx_dgid, y.rx_dgid, y.voice,
			       y.narrow);
		}
#endif
		mode_line(n, &c);
	}
	mode_records();
	for (uint16_t z = 0; z < codeplug_zone_count(); z++) {
		zone_t zn;
		if (codeplug_zone(z, &zn)) {
			printf("zone %u \"%s\":", (unsigned)z, zn.name);
			for (uint16_t i = 0; i < zn.count; i++) {
				printf(" %u", (unsigned)zn.channels[i]);
			}
			printf("\n");
		}
	}
#if CONFIG_DMR
	for (uint16_t n = 1; n <= CODEPLUG_CONTACTS_MAX; n++) {
		contact_t ct;
		if (codeplug_contact(n, &ct)) {
			printf("contact %u \"%s\" id %u type %u ts %u\n", (unsigned)n, ct.name, (unsigned)ct.id, ct.type,
			       ct.timeslot);
		}
	}
	for (uint16_t n = 1; n <= CODEPLUG_LISTS_MAX; n++) {
		listen_list_t l;
		if (codeplug_listen_list(n, &l)) {
			printf("list %u \"%s\":", (unsigned)n, l.name);
			for (uint16_t i = 0; i < l.count; i++) {
				printf(" %u", (unsigned)l.contacts[i]);
			}
			printf("\n");
		}
	}
	dmr_iddb_init();
	printf("iddb count %u\n", (unsigned)dmr_iddb_count());
	for (unsigned i = 0; i < id_count; i++) {
		char text[DMR_IDDB_TEXT_MAX + 1];
		if (dmr_iddb_lookup(ids[i], text, sizeof(text))) {
			printf("iddb %u \"%s\"\n", (unsigned)ids[i], text);
		} else {
			printf("iddb %u -\n", (unsigned)ids[i]);
		}
	}
#if CONFIG_NXDN_ID_LOOKUP
	if (unit_count != 0u) {
		printf("nxdn count %u\n", (unsigned)nxdn_iddb_count());
	}
	for (unsigned i = 0; i < unit_count; i++) {
		char call[NXDN_IDDB_CALL_MAX + 1];
		if (nxdn_iddb_lookup(units[i], call, sizeof(call))) {
			printf("nxdn %u \"%s\"\n", (unsigned)units[i], call);
		} else {
			printf("nxdn %u -\n", (unsigned)units[i]);
		}
	}
#endif
#else
	(void)ids;
	(void)id_count;
#endif
}

// --- the debug link: VERSION, CODEPLUG and IDDB ---

static dl_parser_t dl;
static uint8_t dl_reply[DL_HDR + DL_REPLY_MAX + 2u];

#ifdef SIM_RADIO_H
static const char *features = SIM_FEATURES;
#else
static const char *features = "FM,DMR,CPS_FAST,"
#if CONFIG_IDDB_COMPACT
	"IDDB_COMPACT,"
#endif
#if CONFIG_NXDN_ID_LOOKUP
	"NXDN_ID_LOOKUP,"
#endif
#if CONFIG_VOICE_PROMPTS
	"VOICE_PACK,"
#endif
	"HOSTLINK,DEBUGLINK";
#endif

// GET_VIEW as the radio answers it: status, its clock, the next section, then the text. Only the power section has a
// body here (the firmware's own); the others name themselves so a host walks the sections as on the radio
static size_t get_view(const uint8_t *req, uint16_t len, uint8_t *o, size_t cap)
{
	if (len < 1 || req[0] >= DL_VIEW_COUNT) {
		o[0] = DL_ST_BAD_ARG;
		return 1;
	}
	uint8_t section = req[0];
	uint32_t now = millis();
	o[0] = DL_ST_OK;
	o[1] = (uint8_t)now;
	o[2] = (uint8_t)(now >> 8);
	o[3] = (uint8_t)(now >> 16);
	o[4] = (uint8_t)(now >> 24);
	o[5] = (uint8_t)(section + 1u < DL_VIEW_COUNT ? section + 1u : 0xFFu);
	dl_text_t t;
	dl_text_init(&t, (char *)o + 6, cap - 6);
	if (section == DL_VIEW_POWER) {
		dl_text(&t, "section=power\n");
		debuglink_view_power(&t);
	} else {
		dl_text(&t, "section=%u\n", (unsigned)section);
	}
	return 6 + t.len;
}

static const char *release_name;

static size_t dl_handle(uint8_t cmd, const uint8_t *req, uint16_t len, uint8_t *o, size_t cap)
{
	switch (cmd) {
	case DL_CMD_VERSION: {
		int n = snprintf((char *)o + 1, cap - 1, "proto=1\nboard=%s\nfeatures=%s\n%s%s%s", board_name, features,
			release_name ? "release=" : "", release_name ? release_name : "", release_name ? "\n" : "");
		o[0] = DL_ST_OK;
		return 1u + (size_t)(n < 0 ? 0 : n < (int)cap - 1 ? n : (int)cap - 2);
	}
	case DL_CMD_CODEPLUG:
		return cps_fast_cmd(req, len, o, cap, millis());
	case DL_CMD_IDDB:
		return debuglink_cmd_iddb(req, len, o, cap);
	case DL_CMD_GET_VIEW:
		return get_view(req, len, o, cap);
	default:
		o[0] = DL_ST_UNKNOWN_CMD;
		return 1;
	}
}

// A debug frame starts where a CPS request may: its first byte 0xA5 while the CPS engine holds no part of a request
// (the host link's rule, hostlink.h, without the 3 ms gap: the clients here wait for each reply)
static void feed(const uint8_t *buf, size_t len, uint32_t now)
{
	size_t i = 0;
	while (i < len) {
		if (dl_parser_in_frame(&dl, now) || (buf[i] == DL_SOF1 && !cps_mid_request())) {
			size_t n = dl_parser_feed(&dl, buf + i, len - i, now, dl_handle, out, dl_reply);
			if (n == 0) {
				cps_feed(buf + i, 1, now);	// 0xA5 not followed by 0x5A: the CPS's byte
				n = 1;
			}
			i += n;
			continue;
		}
		size_t j = i + 1;
		while (j < len && buf[j] != DL_SOF1) {
			j++;
		}
		cps_feed(buf + i, j - i, now);
		i = j;
	}
}

int main(int argc, char **argv)
{
	const char *image = NULL, *dump = NULL;
	bool demo = false, listing = false, details = false;
	static uint32_t ids[64];
	unsigned id_count = 0;
	int master = -1;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--populate") == 0) {
			demo = true;
		} else if (strcmp(argv[i], "--image") == 0 && i + 1 < argc) {
			image = argv[++i];
		} else if (strcmp(argv[i], "--list") == 0) {
			listing = true;
		} else if (strcmp(argv[i], "--kinds") == 0) {
			kinds();
			return 0;
		} else if (strcmp(argv[i], "--detail") == 0) {
			details = true;
		} else if (strcmp(argv[i], "--iddb") == 0 && i + 1 < argc && id_count < 64) {
			ids[id_count++] = (uint32_t)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--nxdn") == 0 && i + 1 < argc && unit_count < 64) {
			units[unit_count++] = (uint32_t)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--dump") == 0 && i + 1 < argc) {
			dump = argv[++i];
		} else if (strcmp(argv[i], "--no-staging") == 0) {
			map.staging_addr = map.staging_size = 0;
		} else if (strcmp(argv[i], "--features") == 0 && i + 1 < argc) {
			features = argv[++i];
		} else if (strcmp(argv[i], "--release") == 0 && i + 1 < argc) {
			release_name = argv[++i];
		} else if (strcmp(argv[i], "--board-name") == 0 && i + 1 < argc) {
			board_name = argv[++i];
		} else if (strcmp(argv[i], "--master") == 0 && i + 1 < argc) {
			master = atoi(argv[++i]);
		} else {
			fprintf(stderr, "usage: cpsSim [--populate] [--image FILE] [--dump FILE] [--list] [--kinds] [--detail] [--iddb ID]... [--nxdn ID]... "
				"[--no-staging] [--features LIST] [--release NAME] [--board-name NAME] [--master LEVEL]\n");
			return 2;
		}
	}
	sim_flash_create(FLASH_SIZE, &map);
	if (image != NULL) {
		FILE *f = fopen(image, "rb");
		if (f == NULL) {
			perror(image);
			return 1;
		}
		size_t n = fread(sim_flash_data, 1, FLASH_SIZE, f);
		(void)n;
		fclose(f);
	}
	boot();
	if (demo) {
		populate();
		boot();
	}
	if (master >= 0) {
		settings_t *s = settings_begin();
		s->master_power = (uint8_t)master;
		settings_end(millis());
		settings_flush();
	}

	if (listing || details) {
		if (listing) {
			list();
		}
		if (details) {
			detail(ids, id_count);
		}
		sim_flash_free();
		return 0;
	}
	uint8_t buf[512];
	dl_parser_init(&dl);
	for (;;) {
		struct pollfd p = { .fd = 0, .events = POLLIN };
		int r = poll(&p, 1, 2);
		if (r > 0) {
			ssize_t n = read(0, buf, sizeof(buf));
			if (n <= 0) {
				break;
			}
			feed(buf, (size_t)n, millis());
		} else {
			cps_feed(NULL, 0, millis());
		}
		cps_fast_tick(millis());
	}
	if (dump != NULL) {
		FILE *f = fopen(dump, "wb");
		if (f == NULL || fwrite(sim_flash_data, 1, FLASH_SIZE, f) != FLASH_SIZE) {
			perror(dump);
			return 1;
		}
		fclose(f);
	}
	sim_flash_free();
	return 0;
}
