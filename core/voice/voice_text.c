// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Screen text for voice prompts (docs/spec/voice-prompts.md 2 and 10.2)
#include <string.h>
#include "voice/voice_text.h"

#define LOAD(x)		__atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v)	__atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

// A host test's look between the radio task's copy and its recheck, where a UI write would tear the copy
#ifndef VOICE_TEXT_MID_TAKE
#define VOICE_TEXT_MID_TAKE()
#endif

// The bytes of a text as it is said: the first (longest) of each group of text alternates (font.h), the rest left out
typedef struct {
	const uint8_t *s;
	bool alt, skip;
} said_iter_t;

static int said_next(said_iter_t *it)
{
	for (;;) {
		uint8_t c = *it->s;
		if (c == 0u) {
			return -1;
		}
		it->s++;
		if (c == 0x1Du) {		// TEXT_ALT_OPEN
			it->alt = true;
			it->skip = false;
		} else if (c == 0x1Fu) {	// TEXT_ALT_NEXT
			it->skip = it->alt;
		} else if (c == 0x1Eu) {	// TEXT_ALT_CLOSE
			it->alt = it->skip = false;
		} else if (!it->skip) {
			return c;
		}
	}
}

// A byte at the ends of a text that says nothing: a space, or one of font.h's glyphs (an ellipsis, a dot, an arrow,
// 0x80-0x88). At the end, such a byte that closes a three-byte UTF-8 character (a CJK catalog's text) is a letter
static bool edge_glyph(uint8_t c)
{
	return c == ' ' || (c >= 0x80u && c <= 0x88u);
}

uint32_t voice_text_hash(const char *shown)
{
	// Where the said text starts and ends, past the edge glyphs and spaces
	said_iter_t it = { (const uint8_t *)shown, false, false };
	int c, p1 = -1, p2 = -1;
	unsigned k = 0, first = ~0u, last = 0;
	while ((c = said_next(&it)) >= 0) {
		bool utf8_end = p2 >= 0xE0 && p2 <= 0xEF && p1 >= 0x80 && p1 <= 0xBF;
		if (first == ~0u && !edge_glyph((uint8_t)c)) {
			first = k;
		}
		if (first != ~0u && (!edge_glyph((uint8_t)c) || (c >= 0x80 && utf8_end))) {
			last = k + 1u;
		}
		p2 = p1;
		p1 = c;
		k++;
	}
	uint32_t h = 0x811C9DC5u;	// FNV-1a, as voice_key_hash
	it = (said_iter_t){ (const uint8_t *)shown, false, false };
	for (k = 0; (c = said_next(&it)) >= 0 && k < last; k++) {
		if (k < first) {
			continue;
		}
		if (c >= 'A' && c <= 'Z') {
			c += 'a' - 'A';
		}
		h ^= (uint8_t)c;
		h *= 0x01000193u;
	}
	return h;
}

size_t voice_text_number(const char *t, const char **unit)
{
	size_t n = (t[0] == '-' || t[0] == '+') ? 1u : 0u, digits = 0;
	while ((t[n] >= '0' && t[n] <= '9') || (t[n] == '.' && digits != 0u)) {
		digits += t[n] != '.';
		n++;
	}
	if (digits == 0u) {
		return 0u;
	}
	const char *u = t + n;
	while (*u == ' ') {
		u++;
	}
	*unit = u;
	return n;
}

const char *voice_text_unit_key(const char *unit)
{
	static const struct { char unit[4]; char key[18]; } units[] = {
		{ "%", "VOICE_PERCENT" },
		{ "W", "VOICE_WATTS" },
		{ "mW", "VOICE_MILLIWATTS" },
	};
	for (size_t i = 0; i < sizeof units / sizeof units[0]; i++) {
		if (strcmp(unit, units[i].unit) == 0) {
			return units[i].key;
		}
	}
	return NULL;
}

size_t voice_text_head(const char *t, size_t n)
{
	while (n > 0u && t[n - 1u] != ' ') {	// back over the last word
		n--;
	}
	while (n > 0u && t[n - 1u] == ' ') {
		n--;
	}
	return n;
}

// A seqlock with one writer: odd while the UI writes, even once published
static voice_text_t slot;
static uint32_t seq;
static uint8_t level;

voice_text_t *voice_text_begin(void)
{
	STORE(seq, seq + 1u);	// odd: a copy that overlaps this write fails its recheck
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	memset(&slot, 0, sizeof slot);
	return &slot;
}

uint32_t voice_text_commit(void)
{
	uint32_t s = seq + 1u;	// even
	STORE(seq, s);		// release: the text before the seq
	return s;
}

bool voice_text_take(uint32_t want, voice_text_t *out)
{
	if (LOAD(seq) != want) {
		return false;
	}
	memcpy(out, &slot, sizeof *out);
	VOICE_TEXT_MID_TAKE();
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	if (LOAD(seq) != want) {
		return false;	// begun again while copying: torn
	}
	for (unsigned p = 0; p < VOICE_TEXT_PARTS; p++) {
		out->text[p][VOICE_TEXT_LEN - 1u] = '\0';
	}
	return true;
}

void voice_text_set_level(uint8_t l)
{
	STORE(level, l);
}

uint8_t voice_text_level(void)
{
	return LOAD(level);
}
