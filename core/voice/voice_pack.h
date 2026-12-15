// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// A voice prompt pack (docs/spec/voice-prompts.md 4): a header, the voice's name, an index sorted by key hash, and the
// clips (IMA ADPCM 4-bit, core/voice/ima_adpcm.h). Read in place through a read callback: no RAM table, so the same
// code reads the radio's data flash and a host test's buffer. tools/voice_pack.py writes it.
//
// Layout, little-endian:
//   0   magic "CVP1"           4   format (1)            5   codec (1 = IMA 4-bit)   6   sample rate (u16, 8000)
//   8   language tag (BCP 47, 8 bytes, NUL padded)       16  pack version (u32, YYYYMMDDn)
//   20  clip count (u32)       24  index offset (u32)    28  index size (u32, 12 x clips)
//   32  data offset (u32)      36  data size (u32)       40  total size (u32)
//   44  gap between spelled symbols, ms (u16)            46  reserved (0)
//   48  CRC-32 of bytes 64 to the total size             52  reserved (0)
//   60  CRC-32 of bytes 0..59
//   64  name (32 bytes, NUL padded: the voice and its source)
//   96  index: key hash (u32), offset into the data (u32), length (u24), flags (u8), sorted by hash, no two alike
//       data: each clip a 4-byte header (predictor s16, step index u8, 0) and its codes, two a byte, low nibble first
#ifndef VOICE_PACK_H
#define VOICE_PACK_H
#include <stdint.h>
#include <stdbool.h>
#include "ima_adpcm.h"

#define VOICE_PACK_HEADER	64u
#define VOICE_PACK_NAME		32u
#define VOICE_PACK_INDEX_AT	(VOICE_PACK_HEADER + VOICE_PACK_NAME)
#define VOICE_PACK_ENTRY	12u
#define VOICE_PACK_FORMAT	1u
#define VOICE_CODEC_IMA4	1u
#define VOICE_RATE		8000u
#define VOICE_CLIP_HEADER	4u
#define VOICE_LANG_LEN		8u

typedef enum {
	VOICE_PACK_OK,
	VOICE_PACK_NONE,	// no magic: an erased area or no pack loaded
	VOICE_PACK_BAD_HEADER,	// the header's CRC fails
	VOICE_PACK_BAD_FORMAT,	// a format, codec or sample rate this firmware doesn't know
	VOICE_PACK_BAD_LAYOUT,	// the index or data out of place, or the pack bigger than its area
	VOICE_PACK_BAD_BODY,	// the CRC of the name, index and data fails (voice_pack_verify)
	VOICE_PACK_READ,	// the read callback failed
} voice_pack_err_t;

// Read n bytes at off (from the start of the pack's area); false on a read error
typedef bool (*voice_read_fn)(void *ctx, uint32_t off, void *buf, uint32_t n);

typedef struct {
	voice_read_fn read;
	void *ctx;
	uint32_t clips;
	uint32_t data_at, data_size;
	uint32_t total;
	uint32_t version;
	uint16_t gap_ms;
	char lang[VOICE_LANG_LEN + 1u];
} voice_pack_t;

typedef struct {
	uint32_t at;		// the clip's header, from the start of the area
	uint32_t len;		// bytes with its header
	uint8_t flags;
} voice_clip_t;

typedef struct {
	ima_state_t ima;
	uint32_t at, left;	// the next code byte, and the bytes still to decode
} voice_clip_reader_t;

// FNV-1a over the key's bytes (docs/spec/voice-prompts.md 2): how the firmware names a prompt
uint32_t voice_key_hash(const char *key);

// Check the header (magic, header CRC, format, layout against an area of area_size bytes). Not the body: a load
// checks that once (voice_pack_verify), a start needs only the header
voice_pack_err_t voice_pack_open(voice_pack_t *p, voice_read_fn read, void *ctx, uint32_t area_size);
// The CRC of everything after the header, read in small pieces
voice_pack_err_t voice_pack_verify(const voice_pack_t *p);
// The name field, NUL terminated (out holds VOICE_PACK_NAME + 1)
bool voice_pack_name(const voice_pack_t *p, char *out);
// Binary search of the index for a key hash, reading the index from the pack; false when the pack has no such clip or
// its entry points outside the data
bool voice_pack_find(const voice_pack_t *p, uint32_t hash, voice_clip_t *out);

// Decode a clip in blocks: begin reads its header, read gives up to max samples (even), 0 at its end
bool voice_clip_begin(const voice_pack_t *p, const voice_clip_t *c, voice_clip_reader_t *r);
uint32_t voice_clip_read(const voice_pack_t *p, voice_clip_reader_t *r, int16_t *pcm, uint32_t max);
// Samples a clip decodes to
static inline uint32_t voice_clip_samples(const voice_clip_t *c)
{
	return c->len > VOICE_CLIP_HEADER ? 2u * (c->len - VOICE_CLIP_HEADER) : 0u;
}

#endif
