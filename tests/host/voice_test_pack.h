// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// A voice pack built in memory for the host tests (docs/spec/voice-prompts.md 4): clip k is named keys[k] and holds
// k + 1 code bytes (all 0x77: the largest positive step) after a header of predictor -1000 + k, index k. Up to 16
// clips; p holds 4096 bytes. Returns the pack's size
#ifndef VOICE_TEST_PACK_H
#define VOICE_TEST_PACK_H
#include <stdint.h>
#include <string.h>
#include "voice/voice_pack.h"
#include "storage/storage.h"

static void vtp_put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void vtp_put32(uint8_t *p, uint32_t v) { vtp_put16(p, v); vtp_put16(p + 2, v >> 16); }

static uint32_t voice_test_pack(uint8_t *p, const char *const *keys, unsigned n)
{
	uint32_t hashes[16], sorted[16];
	memset(p, 0, 4096);
	for (unsigned k = 0; k < n; k++) {
		hashes[k] = sorted[k] = voice_key_hash(keys[k]);
	}
	for (unsigned a = 0; a < n; a++) {		// sort the hashes
		for (unsigned b = a + 1; b < n; b++) {
			if (sorted[b] < sorted[a]) {
				uint32_t t = sorted[a]; sorted[a] = sorted[b]; sorted[b] = t;
			}
		}
	}
	uint32_t data_at = VOICE_PACK_INDEX_AT + n * VOICE_PACK_ENTRY, off = 0;
	for (unsigned s = 0; s < n; s++) {
		unsigned k = 0;
		while (hashes[k] != sorted[s]) {
			k++;
		}
		uint32_t len = VOICE_CLIP_HEADER + k + 1u;
		uint8_t *e = p + VOICE_PACK_INDEX_AT + s * VOICE_PACK_ENTRY;
		vtp_put32(e, sorted[s]);
		vtp_put32(e + 4, off);
		vtp_put32(e + 8, len);		// u24 and flags 0
		uint8_t *c = p + data_at + off;
		vtp_put16(c, (uint16_t)(int16_t)(-1000 + (int)k));
		c[2] = (uint8_t)k;
		memset(c + VOICE_CLIP_HEADER, 0x77, k + 1u);
		off += len;
	}
	uint32_t total = data_at + off;
	memcpy(p, "CVP1", 4);
	p[4] = 1;
	p[5] = 1;
	vtp_put16(p + 6, 8000);
	memcpy(p + 8, "en", 2);
	vtp_put32(p + 16, 202612031u);
	vtp_put32(p + 20, n);
	vtp_put32(p + 24, VOICE_PACK_INDEX_AT);
	vtp_put32(p + 28, n * VOICE_PACK_ENTRY);
	vtp_put32(p + 32, data_at);
	vtp_put32(p + 36, off);
	vtp_put32(p + 40, total);
	vtp_put16(p + 44, 70);
	memcpy(p + VOICE_PACK_HEADER, "test voice", 10);
	vtp_put32(p + 48, storage_crc32(0, p + VOICE_PACK_HEADER, total - VOICE_PACK_HEADER));
	vtp_put32(p + 60, storage_crc32(0, p, 60));
	return total;
}
#endif
