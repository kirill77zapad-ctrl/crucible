// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
#include <string.h>
#include "voice_pack.h"
#include "storage/storage.h"

#define CHUNK	40u	// bytes a read takes at a time: 80 samples, a small stack

static uint32_t get16(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8; }
static uint32_t get24(const uint8_t *b) { return get16(b) | (uint32_t)b[2] << 16; }
static uint32_t get32(const uint8_t *b) { return get24(b) | (uint32_t)b[3] << 24; }

uint32_t voice_key_hash(const char *key)
{
	uint32_t h = 0x811C9DC5u;
	while (*key != '\0') {
		h ^= (uint8_t)*key++;
		h *= 0x01000193u;
	}
	return h;
}

// a + n within [lo, hi), with no overflow
static bool inside(uint32_t a, uint32_t n, uint32_t lo, uint32_t hi)
{
	return a >= lo && a <= hi && n <= hi - a;
}

voice_pack_err_t voice_pack_open(voice_pack_t *p, voice_read_fn read, void *ctx, uint32_t area_size)
{
	uint8_t h[VOICE_PACK_HEADER];
	memset(p, 0, sizeof *p);
	if (read == NULL || area_size < VOICE_PACK_INDEX_AT) {
		return VOICE_PACK_NONE;
	}
	if (!read(ctx, 0, h, sizeof h)) {
		return VOICE_PACK_READ;
	}
	if (memcmp(h, "CVP1", 4) != 0) {
		return VOICE_PACK_NONE;
	}
	if (storage_crc32(0, h, 60) != get32(&h[60])) {
		return VOICE_PACK_BAD_HEADER;
	}
	if (h[4] != VOICE_PACK_FORMAT || h[5] != VOICE_CODEC_IMA4 || get16(&h[6]) != VOICE_RATE) {
		return VOICE_PACK_BAD_FORMAT;
	}
	uint32_t clips = get32(&h[20]), idx_at = get32(&h[24]), idx_size = get32(&h[28]);
	uint32_t data_at = get32(&h[32]), data_size = get32(&h[36]), total = get32(&h[40]);
	if (total > area_size || total < VOICE_PACK_INDEX_AT || idx_at != VOICE_PACK_INDEX_AT ||
	    clips > (total - VOICE_PACK_INDEX_AT) / VOICE_PACK_ENTRY || idx_size != clips * VOICE_PACK_ENTRY ||
	    data_at != idx_at + idx_size || !inside(data_at, data_size, data_at, total) || data_at + data_size != total) {
		return VOICE_PACK_BAD_LAYOUT;
	}
	p->read = read;
	p->ctx = ctx;
	p->clips = clips;
	p->data_at = data_at;
	p->data_size = data_size;
	p->total = total;
	p->version = get32(&h[16]);
	p->gap_ms = (uint16_t)get16(&h[44]);
	memcpy(p->lang, &h[8], VOICE_LANG_LEN);
	p->lang[VOICE_LANG_LEN] = '\0';
	return VOICE_PACK_OK;
}

voice_pack_err_t voice_pack_verify(const voice_pack_t *p)
{
	uint8_t h[4], b[CHUNK];
	if (p->read == NULL) {
		return VOICE_PACK_NONE;
	}
	if (!p->read(p->ctx, 48, h, 4)) {
		return VOICE_PACK_READ;
	}
	uint32_t crc = 0;
	for (uint32_t at = VOICE_PACK_HEADER; at < p->total;) {
		uint32_t n = p->total - at < CHUNK ? p->total - at : CHUNK;
		if (!p->read(p->ctx, at, b, n)) {
			return VOICE_PACK_READ;
		}
		crc = storage_crc32(crc, b, n);
		at += n;
	}
	return crc == get32(h) ? VOICE_PACK_OK : VOICE_PACK_BAD_BODY;
}

bool voice_pack_name(const voice_pack_t *p, char *out)
{
	out[0] = '\0';
	if (p->read == NULL || !p->read(p->ctx, VOICE_PACK_HEADER, out, VOICE_PACK_NAME)) {
		return false;
	}
	out[VOICE_PACK_NAME] = '\0';
	return true;
}

bool voice_pack_find(const voice_pack_t *p, uint32_t hash, voice_clip_t *out)
{
	uint32_t lo = 0, hi = p->clips;
	uint8_t e[VOICE_PACK_ENTRY];
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2u;
		if (!p->read(p->ctx, VOICE_PACK_INDEX_AT + mid * VOICE_PACK_ENTRY, e, sizeof e)) {
			return false;
		}
		uint32_t h = get32(e);
		if (h < hash) {
			lo = mid + 1u;
		} else if (h > hash) {
			hi = mid;
		} else {
			uint32_t off = get32(&e[4]), len = get24(&e[8]);
			if (len < VOICE_CLIP_HEADER || !inside(off, len, 0, p->data_size)) {
				return false;
			}
			out->at = p->data_at + off;
			out->len = len;
			out->flags = e[11];
			return true;
		}
	}
	return false;
}

bool voice_clip_begin(const voice_pack_t *p, const voice_clip_t *c, voice_clip_reader_t *r)
{
	uint8_t h[VOICE_CLIP_HEADER];
	r->left = 0;
	if (p->read == NULL || c->len < VOICE_CLIP_HEADER || !p->read(p->ctx, c->at, h, sizeof h)) {
		return false;
	}
	ima_begin(&r->ima, (int16_t)get16(h), h[2]);
	r->at = c->at + VOICE_CLIP_HEADER;
	r->left = c->len - VOICE_CLIP_HEADER;
	return true;
}

uint32_t voice_clip_read(const voice_pack_t *p, voice_clip_reader_t *r, int16_t *pcm, uint32_t max)
{
	uint8_t b[CHUNK];
	uint32_t done = 0;
	while (r->left > 0 && max - done >= 2u) {
		uint32_t n = (max - done) / 2u;
		n = n < r->left ? n : r->left;
		n = n < CHUNK ? n : CHUNK;
		if (!p->read(p->ctx, r->at, b, n)) {
			r->left = 0;	// a read error ends the clip: silence, never stale samples
			break;
		}
		ima_decode_bytes(&r->ima, b, n, pcm + done);
		r->at += n;
		r->left -= n;
		done += 2u * n;
	}
	return done;
}
