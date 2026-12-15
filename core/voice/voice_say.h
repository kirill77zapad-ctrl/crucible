// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The sentence builder (docs/spec/voice-prompts.md 9): text, numbers and frequencies to clip keys, added to the
// player's queue between voice_say_begin and voice_say_start. tools/voice_pack.py say follows the same rules, and
// tests/host/voicePackTest.c checks the two against each other. No RTOS calls
#ifndef VOICE_SAY_H
#define VOICE_SAY_H

#include <stdint.h>
#include <stdbool.h>

#define VOICE_SAY_WORD_MAX	24u	// a longer word in a name is spelled (tools/voice_pack.py WORD_MAX)

// Spell each space-separated token: every ASCII letter, digit and point in its place in the token (initial, medial,
// final; a lone symbol is final), other characters skipped. phonetic: letters as the phonetic alphabet (a letter the
// pack has no word for is said as the letter). For callsigns and typed text
void voice_say_spell(const char *text, bool phonetic);
// A channel, zone or talkgroup name: its words break at spaces and - / _; a word of letters only that the pack lists
// (VOICE_WORD_<WORD>, or one of its aliases) is said as a word, any other is spelled
void voice_say_name(const char *text, bool phonetic);
// A whole number, digit by digit, "minus" first when negative
void voice_say_number(int32_t n);
// A frequency in hertz as megahertz, digit by digit with the point, trailing zeros of the fraction dropped (one digit
// kept): 146940000 is "1 4 6 point 9 4". unit: "megahertz" after it
void voice_say_freq(uint32_t hz, bool unit);

// Say status (voice-prompts.md 10): the channel's name (name, NULL or "" none) or else the VFO frequency (vfo_hz, 0
// none) with "megahertz", the mode's name spelled ("DMR", NULL none), and "battery <n> percent" (battery_pct < 0:
// no battery, or not known)
void voice_say_status(const char *name, uint32_t vfo_hz, const char *mode, int16_t battery_pct, bool phonetic);
#endif
