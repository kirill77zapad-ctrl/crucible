// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Screen text for voice prompts (docs/spec/voice-prompts.md 2 and 10.2): the hash a shown text's clip is stored
// under, and the one slot the UI task hands the radio task a sentence's text in
#ifndef VOICE_TEXT_H
#define VOICE_TEXT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The clip of a text the screen shows: FNV-1a of the text as stored (an item's label or value, a title) as it is said:
// the first of each group of text alternates (font.h), without the spaces and glyphs (an ellipsis, an arrow, a dot)
// at its ends, ASCII letters in lower case. tools/voice_pack.py text_hash does the same to each English and
// translation, as the radio stores them. A text in another language finds its clip by the pack's alias for it
uint32_t voice_text_hash(const char *shown);

// A value as a number and a unit ("-30 dBFS", "5 s", "750mW", "100%"): the length of the number at its start (a sign,
// digits, a point), 0 if it has none; then the unit after it, past spaces. A unit with no screen text of its own (a
// letter or a sign the value is composed with) has a VOICE_ key: voice_text_unit_key gives it, NULL for another
size_t voice_text_number(const char *value, const char **unit);
const char *voice_text_unit_key(const char *unit);

// A composed text ("Talk to TG 91"): the length of the longest start of text shorter than n that ends at a word, its
// spaces after it left out ("Talk to TG", then "Talk to", "Talk"); 0 when there is none. The radio task says the
// longest start the pack has, then the rest as a name
size_t voice_text_head(const char *text, size_t n);

// A part of the sentence in the slot: how the radio task says its text
typedef enum {
	VOICE_PART_NONE,	// unused part
	VOICE_PART_PHRASE,	// a screen text: its clip, else as a value; else nothing (a miss is counted, never spelled)
	VOICE_PART_VALUE,	// a row's value: its clip; else a number, or a number and the clip of its unit ("5 s")
	VOICE_PART_NAME,	// a name: words the pack has, the rest spelled (voice_say_name)
	VOICE_PART_SPELL,	// letters and digits one by one (voice_say_spell)
} voice_part_t;

#define VOICE_TEXT_PARTS	4	// a screen's title and its name part, then the row's label and value
#define VOICE_TEXT_LEN		44	// bytes of one part with its NUL: an item's value (ui_item_t, 44) fits

typedef struct {
	uint8_t kind[VOICE_TEXT_PARTS];		// voice_part_t
	char text[VOICE_TEXT_PARTS][VOICE_TEXT_LEN];
} voice_text_t;

// The UI task (the one writer): the slot to fill in place, marked as being written; then publish it. The returned
// seq goes in RREQ_SAY's arg2 (RADIO_SAY_TEXT). The slot is static, so no copy lands on the UI task's stack
voice_text_t *voice_text_begin(void);
uint32_t voice_text_commit(void);

// The radio task: copies the slot published as seq into out. False when a newer sentence was begun since (a torn or
// an old read): that one has its own request coming, so this one is dropped
bool voice_text_take(uint32_t seq, voice_text_t *out);

// The Voice prompts level, mirrored by the radio task when its settings change, for the UI to read without a copy of
// the settings: 0 Off .. 3
void voice_text_set_level(uint8_t level);
uint8_t voice_text_level(void);
#endif
