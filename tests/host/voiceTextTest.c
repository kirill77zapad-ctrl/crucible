// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Screen text for voice prompts (core/voice/voice_text.c): the shown text's clip hash against the tool's
// (tools/voice_pack.py tr-fixture), in English and in Spanish by the pack's alias, in an English-only build, where a
// tr_id_t is the text itself, and a translated one; and the slot's torn read
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "ui/i18n.h"
#include "ui/font.h"

// The radio task's copy, overlapped by a UI write when armed: the copy must be dropped
static int mid_take_writes;
static void mid_take(void);
#define VOICE_TEXT_MID_TAKE()	mid_take()
#include "../../core/voice/voice_text.c"

static void mid_take(void)
{
	if (mid_take_writes > 0) {
		mid_take_writes--;
		voice_text_t *t = voice_text_begin();
		strcpy(t->text[0], "Newer");
		(void)voice_text_commit();
	}
}

// voice_pack.c's CRC (the pack checks): not reached here, so not linked from the storage layer
uint32_t storage_crc32(uint32_t crc, const void *buf, uint32_t len) { (void)buf; (void)len; return crc; }

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static const struct {
	const char *key;
	tr_id_t id;
} phrases[] = {
	{ "SET_LABEL_VOICE_PROMPTS", TRN(SET_LABEL_VOICE_PROMPTS, "Voice prompts") },
	{ "VALUE_OFF", TRN(VALUE_OFF, "Off") },
	{ "SET_LABEL_CALLSIGNS", TRN(SET_LABEL_CALLSIGNS, "Callsigns") },
	{ "KEYFN_VALUE_SAY_STATUS", TRN(KEYFN_VALUE_SAY_STATUS, "Say status") },
	{ "APRS_LABEL_DISTANCE", TRN(APRS_LABEL_DISTANCE, TEXT_ALT_OPEN "Distance" TEXT_ALT_NEXT "Dist" TEXT_ALT_NEXT
		TEXT_ALT_CLOSE) },
	{ "SHARE_BANNER_CHANNEL_FROM", TRN(SHARE_BANNER_CHANNEL_FROM, GLYPH_DOWNLOAD " Channel from ") },
};

static void test_hash(void)
{
	// What is not said doesn't count: case, spaces and glyphs at the ends (an arrow, a dot, an ellipsis), the shorter
	// text alternates
	uint32_t off = voice_text_hash("off");
	CHECK(voice_text_hash("Off") == off);
	CHECK(voice_text_hash("  OFF ") == off);
	CHECK(voice_text_hash("Off " GLYPH_ARROW) == off);
	CHECK(voice_text_hash(GLYPH_DOT "Off" GLYPH_ELLIPSIS " ") == off);
	CHECK(voice_text_hash(TEXT_ALT_OPEN "Off" TEXT_ALT_NEXT "O" TEXT_ALT_NEXT TEXT_ALT_CLOSE) == off);
	CHECK(voice_text_hash("O" TEXT_ALT_OPEN "ff" TEXT_ALT_NEXT "f" TEXT_ALT_CLOSE " ") == off);
	CHECK(voice_text_hash("") == 0x811C9DC5u);
	CHECK(voice_text_hash(GLYPH_ELLIPSIS " " GLYPH_ARROW) == 0x811C9DC5u);
	// What is said does
	CHECK(voice_text_hash("Of f") != off);
	CHECK(voice_text_hash("O" GLYPH_DOT "ff") != off);			// a glyph inside
	CHECK(voice_text_hash("\xD1") != voice_text_hash("\xF1"));		// no fold past ASCII (Latin-1 Ñ ñ)
	CHECK(voice_text_hash("Off\x89") != off);				// not a glyph
	CHECK(voice_text_hash("\xE4\xB8\x80") != 0x811C9DC5u);		// a CJK character ending in 0x80
}

static void test_head(void)
{
	// Each start that ends at a word, longest first, the spaces before the next word left out
	const char *t = "Talk to  TG 91";
	size_t n = voice_text_head(t, strlen(t));
	CHECK(n == 11u);	// "Talk to  TG"
	n = voice_text_head(t, n);
	CHECK(n == 7u);		// "Talk to"
	n = voice_text_head(t, n);
	CHECK(n == 4u);		// "Talk"
	CHECK(voice_text_head(t, n) == 0u);
	CHECK(voice_text_head("Settings", 8) == 0u);
	CHECK(voice_text_head(" Settings", 9) == 0u);	// only spaces before the one word
	CHECK(voice_text_head("", 0) == 0u);
}

static void test_slot(void)
{
	voice_text_t got;
	voice_text_t *t = voice_text_begin();
	t->kind[0] = VOICE_PART_PHRASE;
	strcpy(t->text[0], "Settings");
	uint32_t a = voice_text_commit();
	CHECK((a & 1u) == 0u);
	CHECK(voice_text_take(a, &got) && got.kind[0] == VOICE_PART_PHRASE && strcmp(got.text[0], "Settings") == 0);
	CHECK(voice_text_take(a, &got));	// a request read twice reads the same
	// A newer sentence published before the radio task got to this one: this one is dropped
	t = voice_text_begin();
	strcpy(t->text[0], "Display");
	uint32_t b = voice_text_commit();
	CHECK(!voice_text_take(a, &got));
	CHECK(voice_text_take(b, &got) && strcmp(got.text[0], "Display") == 0 && got.kind[0] == VOICE_PART_NONE);
	// Begun but not published: no seq to take
	(void)voice_text_begin();
	CHECK(!voice_text_take(b, &got));
	uint32_t c = voice_text_commit();
	// The UI writes while the radio task copies: the copy is torn and dropped, the newer one taken
	mid_take_writes = 1;
	CHECK(!voice_text_take(c, &got));
	CHECK(mid_take_writes == 0);
	CHECK(voice_text_take(c + 2u, &got) && strcmp(got.text[0], "Newer") == 0);
	// A part filled to the end still ends in a NUL
	t = voice_text_begin();
	memset(t->text[1], 'x', VOICE_TEXT_LEN);
	uint32_t d = voice_text_commit();
	CHECK(voice_text_take(d, &got) && strlen(got.text[1]) == VOICE_TEXT_LEN - 1u);
	// The level mirror
	voice_text_set_level(2);
	CHECK(voice_text_level() == 2u);
	voice_text_set_level(0);
	CHECK(voice_text_level() == 0u);
}

static int lang_index(const char *code)
{
	for (uint8_t i = 0; i < lang_count(); i++) {
		if (strcmp(lang_code(i), code) == 0) {
			return i;
		}
	}
	return -1;
}

static void test_fixture(const char *path)
{
	unsigned n = sizeof phrases / sizeof phrases[0];
	FILE *f = fopen(path, "r");
	CHECK(f != NULL);
	char key[64];
	unsigned en, es, seen = 0;
	int es_lang = lang_index("es");
	while (f != NULL && fscanf(f, "%63s %x %x", key, &en, &es) == 3) {
		for (unsigned i = 0; i < n; i++) {
			if (strcmp(key, phrases[i].key) != 0) {
				continue;
			}
			// The English, as shown in an English radio
			CHECK(lang_set(0));
			CHECK(voice_text_hash(tr(phrases[i].id)) == (uint32_t)en);
			// The Spanish, as shown in a Spanish one, finds the pack's alias
			if (CONFIG_LANG_ANY && es_lang >= 0 && lang_set((uint8_t)es_lang) && es != 0u) {
				CHECK(voice_text_hash(tr(phrases[i].id)) == (uint32_t)es);
				CHECK(lang_set(0));
			}
			seen++;
		}
	}
	CHECK(seen == n);
	if (f != NULL) {
		fclose(f);
	}
}

int main(int argc, char **argv)
{
	test_hash();
	test_head();
	test_slot();
	if (argc > 1) {
		test_fixture(argv[1]);
	}
	printf("# voiceTextTest (%s): %d checks, %d failures%s\n", CONFIG_LANG_ANY ? "translated" : "English only", checks,
	       failures, argc > 1 ? " (with the tool's fixture)" : "");
	return failures != 0;
}
