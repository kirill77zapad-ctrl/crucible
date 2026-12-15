// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// A board's appended records in a sector of its own (record_sector.h). Pure: it works through the hal_flash_t
// operations, so the host tests run it on the SPI NOR model with power cuts (a board store test).
#include <string.h>
#include "record_sector.h"
#include "storage.h"

static uint32_t slots(const record_sector_t *s)
{
	return s->size / s->record_size;
}

static bool valid(const record_sector_t *s)
{
	return s->record_size > 8u && s->record_size <= RECORD_SECTOR_RECORD_MAX && slots(s) > 0u;
}

// The newest valid payload into out (zero when none) and the first blank slot (slots(s) when the sector is full)
static bool scan(const hal_flash_t *f, const record_sector_t *s, uint8_t *out, bool *found, uint32_t *free_slot)
{
	uint8_t r[RECORD_SECTOR_RECORD_MAX];
	uint32_t n = s->record_size, body = n - 4u;
	*found = false;
	*free_slot = slots(s);
	memset(out, 0, RECORD_SECTOR_PAYLOAD(s));
	for (uint32_t i = 0; i < slots(s); i++) {
		if (!f->read(s->addr + i * n, r, n)) {
			return false;
		}
		bool blank = true;
		for (uint32_t k = 0; k < n && blank; k++) {
			blank = r[k] == 0xFFu;
		}
		if (blank) {
			*free_slot = i;
			return true;
		}
		uint32_t crc = (uint32_t)r[body] | (uint32_t)r[body + 1u] << 8 | (uint32_t)r[body + 2u] << 16 |
			       (uint32_t)r[body + 3u] << 24;
		if (memcmp(r, s->magic, sizeof s->magic) == 0 && crc == storage_crc32(0, r, body)) {
			memcpy(out, r + 4, RECORD_SECTOR_PAYLOAD(s));
			*found = true;
		}
	}
	return true;
}

bool record_sector_load(const hal_flash_t *f, const record_sector_t *s, uint8_t *payload)
{
	bool found = false;
	uint32_t slot;
	if (!valid(s) || !scan(f, s, payload, &found, &slot)) {
		if (valid(s)) {
			memset(payload, 0, RECORD_SECTOR_PAYLOAD(s));
		}
		return false;
	}
	return found;
}

bool record_sector_save(const hal_flash_t *f, const record_sector_t *s, const uint8_t *payload)
{
	uint8_t cur[RECORD_SECTOR_RECORD_MAX], r[RECORD_SECTOR_RECORD_MAX];
	bool found;
	uint32_t slot, n = s->record_size, len = RECORD_SECTOR_PAYLOAD(s);
	if (!valid(s) || !scan(f, s, cur, &found, &slot)) {
		return false;
	}
	if (memcmp(cur, payload, len) == 0 && (found || slot == 0u)) {
		return true;	// the same payload, or all zero with nothing stored
	}
	if (slot == slots(s)) {
		if (!f->erase(s->addr)) {
			return false;
		}
		slot = 0;
	}
	memcpy(r, s->magic, sizeof s->magic);
	memcpy(r + 4, payload, len);
	uint32_t crc = storage_crc32(0, r, n - 4u);
	for (uint8_t i = 0; i < 4u; i++) {
		r[n - 4u + i] = (uint8_t)(crc >> (8 * i));
	}
	if (!f->write(s->addr + slot * n, r, n)) {
		return false;
	}
	return record_sector_load(f, s, cur) && memcmp(cur, payload, len) == 0;
}
