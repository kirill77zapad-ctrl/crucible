// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The NXDN ID directory (docs/spec/nxdn-iddb.md) as the radio reads it from synthetic flash: where it starts after each
// kind of DMR ID database, the same number in both namespaces, and every way a directory can be missing, cut short or
// corrupt (then none: the radio shows the number). Entries are made up; no registry data.
#include <stdio.h>
#include <string.h>
#include "codeplug/codeplug.h"
#include "codeplug/dmr_iddb.h"
#include "storage/storage.h"
#include "board.h"

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

void storage_lock(void) {}
void storage_unlock(void) {}

#define IMAGE_SIZE	0x400000u
#define FL		0x020000u
#define AREA1		(FL + 0x30000u)
#define AREA2		(FL + 0xB8000u)
#define AREA1_SIZE	0x40000u
#define PAGE		4096u

static uint8_t image[IMAGE_SIZE];
static uint32_t fail_at = ~0u;
static uint32_t flash_size = IMAGE_SIZE;

static bool fake_init(void) { return true; }
static bool fake_read(uint32_t addr, void *buf, uint32_t len)
{
	if (addr + len > flash_size || (fail_at >= addr && fail_at < addr + len))
		return false;
	memcpy(buf, &image[addr], len);
	return true;
}
static bool fake_write(uint32_t a, const void *b, uint32_t l) { (void)a; (void)b; (void)l; return false; }
static bool fake_erase(uint32_t a) { (void)a; return false; }
static hal_flash_t flash = { .init = fake_init, .size = IMAGE_SIZE, .erase_size = 4096,
			     .read = fake_read, .write = fake_write, .erase = fake_erase };
static band_t bands[] = { { 136000000, 174000000, true }, { 400000000, 480000000, true } };
const board_t board = { .name = "test", .bands = bands, .band_count = 2, .power_count = 9, .flash = &flash };

static uint8_t *at(uint32_t off) { return &image[off < AREA1_SIZE ? AREA1 + off : AREA2 + (off - AREA1_SIZE)]; }
static void put(uint8_t *p, uint32_t v, int n) { for (int i = 0; i < n; i++, v >>= 8) p[i] = (uint8_t)v; }

// Bytes at a database offset, across the area 1 / area 2 seam
static void put_bytes(uint32_t off, const uint8_t *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		*at(off + i) = b[i];
}

typedef struct { uint16_t id; const char *call; } unit_t;

// A directory at database offset start: its header page, then the records (width bytes of callsign each)
static void put_dir(uint32_t start, const unit_t *u, uint32_t n, uint8_t width)
{
	uint8_t rec[2 + NXDN_IDDB_CALL_MAX], h[16];
	uint32_t crc = 0, off = start + PAGE;
	for (uint32_t i = 0; i < n; i++) {
		memset(rec, 0, sizeof(rec));
		put(rec, u[i].id, 2);
		memcpy(rec + 2, u[i].call, strlen(u[i].call));
		put_bytes(off, rec, 2u + width);
		crc = storage_crc32(crc, rec, 2u + width);
		off += 2u + width;
	}
	memset(h, 0xFF, sizeof(h));
	h[0] = 'N';
	h[1] = 'X';
	h[2] = 1;
	h[3] = width;
	put(h + 4, n, 4);
	put(h + 8, crc, 4);
	put(h + 12, storage_crc32(0, h, 12), 4);
	for (uint32_t i = 0; i < PAGE; i++)
		*at(start + i) = 0xFF;
	put_bytes(start, h, sizeof(h));
}

// Format N (open-firmware-cps.md 7.5), 15-byte records: ID, then "K<id>" in the 6-bit alphabet
static uint8_t pack6(char c)
{
	if (c == ' ') return 0;
	if (c >= '0' && c <= '9') return (uint8_t)(1 + c - '0');
	if (c >= 'A' && c <= 'Z') return (uint8_t)(11 + c - 'A');
	if (c >= 'a' && c <= 'z') return (uint8_t)(37 + c - 'a');
	return 63;
}

static void put_dmr_n(char format, uint32_t count, uint32_t first, uint32_t step)
{
	uint8_t *h = at(0);
	memset(h, 0xFF, 12);
	h[0] = 'I';
	h[1] = 'd';
	h[2] = (uint8_t)format;
	h[3] = 15 + 0x4A;
	memcpy(h + 4, "001", 4);
	put(h + 8, count, 4);
	uint32_t per1 = (AREA1_SIZE - 12u) / 15u;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t off = i < per1 ? 12u + i * 15u : AREA1_SIZE + (i - per1) * 15u;
		uint8_t r[15];
		char t[17];
		uint32_t id = first + step * i;
		snprintf(t, sizeof(t), "D%-15u", (unsigned)id);
		put(r, id, 3);
		for (int k = 0; k < 4; k++) {
			uint32_t w = 0;
			for (int j = 0; j < 4; j++)
				w = (w << 6) | pack6(t[4 * k + j]);
			r[3 + 3 * k] = (uint8_t)(w >> 16);
			r[4 + 3 * k] = (uint8_t)(w >> 8);
			r[5 + 3 * k] = (uint8_t)w;
		}
		put_bytes(off, r, 15);
	}
}

// A format C database (iddb-compact.md) of 5 pages, one record: ID 4660, "W1AW". It ends at 0x5000
static void put_dmr_c(void)
{
	memset(at(0), 0xFF, 5 * PAGE);
	uint8_t *h = at(0);
	h[0] = 'I'; h[1] = 'd'; h[2] = 'C'; h[3] = 0; h[4] = 1; h[5] = 48;
	put(h + 6, 4, 2);
	put(h + 8, 1, 4);
	put(h + 12, 5 * PAGE, 4);
	put(h + 16, 1 * PAGE, 4);
	put(h + 20, 1, 2);
	put(h + 22, 0, 2);
	put(h + 24, 2 * PAGE, 4);
	put(h + 28, 3 * PAGE, 4);
	uint8_t *ix = at(PAGE);
	put(ix, 4660, 3);
	put(ix + 3, 4, 2);
	uint8_t *p = at(4 * PAGE);
	put(p, 1, 2);
	p[2] = 0xB4; p[3] = 0x24;	// LEB128 4660
	p[4] = 0xC4;			// a literal of 4 characters
	uint32_t w = (uint32_t)pack6('W') << 18 | (uint32_t)pack6('1') << 12 | (uint32_t)pack6('A') << 6 | pack6('W');
	p[5] = (uint8_t)(w >> 16); p[6] = (uint8_t)(w >> 8); p[7] = (uint8_t)w;
	p[8] = 0xC0; p[9] = 0xC0;
}

static void erase_space(void)
{
	memset(&image[AREA1], 0xFF, IMAGE_SIZE - AREA1);
	codeplug_reload();
}

static const unit_t units[] = {
	{ 1, "KD0AAA" }, { 100, "N0NXA" }, { 4660, "W0NXDN" }, { 30000, "VE3ZZZ/P" }, { 65519, "K9LAST" },
};
#define UNITS (sizeof(units) / sizeof(units[0]))

static bool named(uint32_t id, const char *call)
{
	char out[NXDN_IDDB_CALL_MAX + 1];
	return nxdn_iddb_lookup(id, out, sizeof(out)) && strcmp(out, call) == 0;
}

static bool missing(uint32_t id)
{
	char out[NXDN_IDDB_CALL_MAX + 1];
	return !nxdn_iddb_lookup(id, out, sizeof(out));
}

int main(void)
{
	char text[DMR_IDDB_TEXT_MAX + 1];

	CHECK(storage_crc32(0, "123456789", 9) == 0xCBF43926u);	// the CRC-32 the editor writes (bytes.js crc32)

	// Nothing stored: no directory
	erase_space();
	CHECK(nxdn_iddb_count() == 0 && missing(100));

	// No DMR database: the directory starts on page 1
	put_dir(PAGE, units, UNITS, 8);
	codeplug_reload();
	CHECK(nxdn_iddb_count() == UNITS);
	CHECK(named(1, "KD0AAA") && named(4660, "W0NXDN") && named(30000, "VE3ZZZ/P") && named(65519, "K9LAST"));
	CHECK(missing(2) && missing(65518) && missing(0) && missing(65520) && missing(0x10064));
	char small[4];
	CHECK(nxdn_iddb_lookup(100, small, sizeof(small)) && strcmp(small, "N0N") == 0);	// cut to the room given
	CHECK(dmr_iddb_count() == 0);

	// A small format N database: the directory follows on the next page (12 + 1000 x 15 = 15012 -> 16384)
	erase_space();
	put_dmr_n('N', 1000, 1000, 1);	// DMR IDs 1000-1999: 1000-1999 are NXDN unit IDs too
	static const unit_t same[] = { { 1500, "N0SAME" } };
	put_dir(4 * PAGE, same, 1, 6);
	codeplug_reload();
	CHECK(dmr_iddb_count() == 1000 && nxdn_iddb_count() == 1);
	CHECK(dmr_iddb_lookup(1500, text, sizeof(text)) && strcmp(text, "D1500") == 0);
	CHECK(named(1500, "N0SAME"));	// the same number, another station
	CHECK(missing(1501) && dmr_iddb_lookup(1501, text, sizeof(text)));
	// at the wrong page: not found (the radio looks only where the DMR database ends)
	put_dir(5 * PAGE, same, 1, 6);
	memset(at(4 * PAGE), 0xFF, PAGE);
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 0 && dmr_iddb_count() == 1000);

	// A format N database into area 2 (17500 records): the directory in area 2
	erase_space();
	put_dmr_n('N', 17500, 1000000, 7);
	uint32_t end = AREA1_SIZE + (17500u - 17475u) * 15u, start = (end + PAGE - 1u) / PAGE * PAGE;
	put_dir(start, units, UNITS, 8);
	codeplug_reload();
	CHECK(dmr_iddb_count() == 17500 && nxdn_iddb_count() == UNITS && named(65519, "K9LAST"));
	CHECK(dmr_iddb_lookup(1000000 + 7 * 17499, text, sizeof(text)));

	// A directory across the seam: area 1's last page, then area 2
	erase_space();
	put_dmr_n('N', 17000, 1000000, 7);	// 12 + 17000 x 15 = 255012 -> page 63 (0x3F000)
	static unit_t many[400];
	static char calls[400][8];
	for (unsigned i = 0; i < 400; i++) {
		snprintf(calls[i], sizeof(calls[i]), "U%u", 10u + 100u * i);
		many[i].id = (uint16_t)(10u + 100u * i);
		many[i].call = calls[i];
	}
	put_dir(0x3F000, many, 400, 7);	// records from 0x40000: area 2 only
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 400 && named(10, "U10") && named(39910, "U39910") && missing(11));
	erase_space();
	put_dmr_n('N', 16000, 1000000, 7);	// 12 + 16000 x 15 = 240012 -> page 59 (0x3B000): header there, records cross
	put_dir(0x3B000, many, 400, 7);
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 400);
	bool all = true;
	for (unsigned i = 0; i < 400; i++)
		all = all && named(many[i].id, many[i].call);
	CHECK(all);

	// After a format C database: at its size
#if CONFIG_IDDB_COMPACT
	erase_space();
	put_dmr_c();
	static const unit_t c_units[] = { { 4660, "KC0NX" } };
	put_dir(5 * PAGE, c_units, 1, 5);
	codeplug_reload();
	CHECK(dmr_iddb_count() == 1 && dmr_iddb_lookup(4660, text, sizeof(text)) && strcmp(text, "W1AW") == 0);
	CHECK(nxdn_iddb_count() == 1 && named(4660, "KC0NX"));
#endif

	// A DMR header the radio can't place the end of: no directory looked for, even with one at page 1
	erase_space();
	put_dir(PAGE, units, UNITS, 8);
	put_dmr_n('n', 10, 1000, 1);	// area 2 in the voice prompt area
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 0);
	put_dmr_n('N', 10, 1000, 1);
	put(at(0) + 8, 0x3FFFFF, 4);	// too big for the room
	codeplug_reload();
	CHECK(dmr_iddb_too_big() && nxdn_iddb_count() == 0);
	memset(at(0), 0xFF, 12);
	at(0)[0] = 'I'; at(0)[1] = 'd'; at(0)[2] = 'N'; at(0)[3] = 0x10;	// a header no build reads
	codeplug_reload();
	CHECK(dmr_iddb_count() == 0 && nxdn_iddb_count() == 0);
	memset(at(0), 0xFF, 12);	// the DMR header erased (a DMR write cut short): page 1 is looked at again
	codeplug_reload();
	CHECK(nxdn_iddb_count() == UNITS);

	// Missing, cut short or corrupt: none, and the DMR database stays readable
	erase_space();
	put_dmr_n('N', 1000, 1000, 1);
	put_dir(4 * PAGE, units, UNITS, 8);
	codeplug_reload();
	CHECK(nxdn_iddb_count() == UNITS);
	*at(4 * PAGE + PAGE + 3) ^= 0x01;	// one callsign byte
	CHECK(nxdn_iddb_count() == UNITS);	// not read again before the codeplug changes
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 0 && missing(100) && dmr_iddb_count() == 1000);
	*at(4 * PAGE + PAGE + 3) ^= 0x01;
	codeplug_reload();
	CHECK(nxdn_iddb_count() == UNITS);
	memset(at(4 * PAGE), 0xFF, PAGE);	// a write cut short: the header page erased first
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 0 && dmr_iddb_count() == 1000);
	put_dir(4 * PAGE, units, UNITS, 8);
	memset(at(4 * PAGE + PAGE + 20), 0xFF, 30);	// records half written under a whole header
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 0);
	put_dir(4 * PAGE, units, UNITS, 8);
	at(4 * PAGE)[4] ^= 0x02;	// count changed: the header's CRC fails
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 0);
	put_dir(4 * PAGE, units, UNITS, 8);
	at(4 * PAGE)[2] = 2;		// another version
	put(at(4 * PAGE) + 12, storage_crc32(0, at(4 * PAGE), 12), 4);
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 0);
	put_dir(4 * PAGE, units, UNITS, 8);
	at(4 * PAGE)[3] = NXDN_IDDB_CALL_MAX + 1;	// too wide
	put(at(4 * PAGE) + 12, storage_crc32(0, at(4 * PAGE), 12), 4);
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 0);
	put_dir(4 * PAGE, units, UNITS, 8);
	put(at(4 * PAGE) + 4, 65520, 4);	// more units than there are
	put(at(4 * PAGE) + 12, storage_crc32(0, at(4 * PAGE), 12), 4);
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 0);
	put_dir(4 * PAGE, units, UNITS, 8);
	fail_at = AREA1 + 5 * PAGE + 10;	// a read that fails while it is checked
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 0);
	fail_at = ~0u;
	codeplug_reload();
	CHECK(nxdn_iddb_count() == UNITS);

	// Past the room (the flash, or the board's openfw_end): none, and nothing read past it
	erase_space();
	put_dmr_n('N', 17500, 1000000, 7);
	put_dir(start, many, 400, 7);
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 400);
	flash.size = AREA2 + (start - AREA1_SIZE) + PAGE + 399u * 9u;	// one record short
	flash_size = flash.size;
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 0 && dmr_iddb_count() == 17500);
	flash.size = flash_size = AREA2 + (start - AREA1_SIZE) + PAGE + 400u * 9u;
	codeplug_reload();
	CHECK(nxdn_iddb_count() == 400);
	flash.size = flash_size = IMAGE_SIZE;

	printf("nxdnIddbTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
