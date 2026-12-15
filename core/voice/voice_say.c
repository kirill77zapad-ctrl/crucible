// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The sentence builder (voice_say.h). Keys are hashed as they are built (FNV-1a runs byte by byte, so a key's prefix
// is hashed once and each symbol extends it): no key strings in flash beyond the few prefixes
#include <stddef.h>
#include "voice/voice_pack.h"
#include "voice/voice_play.h"
#include "voice/voice_say.h"

#define FNV_PRIME	0x01000193u

static uint32_t fnv(uint32_t h, const char *s)
{
	while (*s != '\0') {
		h = (h ^ (uint8_t)*s++) * FNV_PRIME;
	}
	return h;
}

static uint32_t fnv_c(uint32_t h, char c)
{
	return (h ^ (uint8_t)c) * FNV_PRIME;
}

static char upper(char c)
{
	return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static bool is_letter(char c)
{
	return c >= 'A' && c <= 'Z';
}

static bool is_digit(char c)
{
	return c >= '0' && c <= '9';
}

static bool is_space(char c)
{
	return c == ' ' || (c >= '\t' && c <= '\r');
}

// One symbol: its place's clip, the medial clip, the plain key, for each base in turn (a phonetic letter, then the
// letter). A symbol none of them has is counted once, under its first key
static void say_symbol(char c, const char *pos, bool phonetic)
{
	static const char *const prefix[] = { "VOICE_NATO_", "VOICE_LETTER_", "VOICE_DIGIT_" };
	uint32_t first = 0;
	unsigned from = is_digit(c) ? 2u : phonetic ? 0u : 1u;
	unsigned to = is_digit(c) ? 3u : 2u;
	for (unsigned k = from; k < to; k++) {
		uint32_t base = fnv_c(fnv(voice_key_hash(""), prefix[k]), c);
		uint32_t at = fnv(fnv_c(base, '_'), pos);
		if (k == from) {
			first = at;
		}
		if (voice_say_try(at) || voice_say_try(fnv(base, "_MEDIAL")) || voice_say_try(base)) {
			return;
		}
	}
	voice_say_hash(first);
}

static bool is_symbol(char c)
{
	c = upper(c);
	return is_letter(c) || is_digit(c) || c == '.';
}

// Spell s[0..n): each symbol in its place among the part's symbols
static void spell_part(const char *s, size_t n, bool phonetic)
{
	size_t total = 0, k = 0;
	for (size_t i = 0; i < n; i++) {
		total += is_symbol(s[i]) ? 1u : 0u;
	}
	for (size_t i = 0; i < n; i++) {
		char c = upper(s[i]);
		if (!is_symbol(c)) {
			continue;
		}
		if (c == '.') {
			voice_say_key("VOICE_POINT");
		} else {
			say_symbol(c, k + 1u == total ? "FINAL" : k == 0u ? "INITIAL" : "MEDIAL", phonetic);
		}
		k++;
	}
}

// A name's word, s[0..n): VOICE_WORD_<letters>, punctuation dropped, if it holds letters only and not too many and
// the pack has it
static bool say_word(const char *s, size_t n)
{
	uint32_t h = voice_key_hash("VOICE_WORD_");
	size_t letters = 0;
	for (size_t i = 0; i < n; i++) {
		char c = upper(s[i]);
		if (is_digit(c)) {
			return false;
		}
		if (is_letter(c)) {
			h = fnv_c(h, c);
			letters++;
		}
	}
	return letters != 0u && letters <= VOICE_SAY_WORD_MAX && voice_say_try(h);
}

static void say_parts(const char *text, bool name, bool phonetic)
{
	const char *s = text;
	while (*s != '\0') {
		bool sep = is_space(*s) || (name && (*s == '-' || *s == '/' || *s == '_'));
		if (sep) {
			s++;
			continue;
		}
		size_t n = 0;
		while (s[n] != '\0' && !is_space(s[n]) && !(name && (s[n] == '-' || s[n] == '/' || s[n] == '_'))) {
			n++;
		}
		if (!name || !say_word(s, n)) {
			spell_part(s, n, phonetic);
		}
		s += n;
	}
}

void voice_say_spell(const char *text, bool phonetic)
{
	say_parts(text, false, phonetic);
}

void voice_say_name(const char *text, bool phonetic)
{
	say_parts(text, true, phonetic);
}

// The digits of v, most significant first, ending at out's end; returns where they start
static char *digits(char *end, uint32_t v)
{
	do {
		*--end = (char)('0' + v % 10u);
		v /= 10u;
	} while (v != 0u);
	return end;
}

void voice_say_number(int32_t n)
{
	char buf[11];
	uint32_t mag = n < 0 ? 0u - (uint32_t)n : (uint32_t)n;
	if (n < 0) {
		voice_say_key("VOICE_MINUS");
	}
	char *s = digits(buf + sizeof buf, mag);
	spell_part(s, (size_t)(buf + sizeof buf - s), false);
}

void voice_say_freq(uint32_t hz, bool unit)
{
	char buf[18];
	char *end = buf + sizeof buf;
	uint32_t frac = hz % 1000000u;
	unsigned places = 6;
	while (places > 1u && frac % 10u == 0u) {
		frac /= 10u;
		places--;
	}
	char *s = end;
	for (unsigned k = 0; k < places; k++) {
		*--s = (char)('0' + frac % 10u);
		frac /= 10u;
	}
	*--s = '.';
	s = digits(s, hz / 1000000u);
	spell_part(s, (size_t)(end - s), false);
	if (unit) {
		voice_say_key("VOICE_MEGAHERTZ");
	}
}

void voice_say_status(const char *name, uint32_t vfo_hz, const char *mode, int16_t battery_pct, bool phonetic)
{
	if (name != NULL && name[0] != '\0') {
		voice_say_name(name, phonetic);
	} else if (vfo_hz != 0u) {
		voice_say_freq(vfo_hz, true);
	}
	if (mode != NULL) {
		voice_say_spell(mode, false);	// "D M R", "M 1 7": a mode is said as its letters, never phonetic
	}
	if (battery_pct >= 0) {
		voice_say_hash(voice_key_hash("VOICE_BATTERY"));
		voice_say_number(battery_pct);
		voice_say_hash(voice_key_hash("VOICE_PERCENT"));
	}
}
