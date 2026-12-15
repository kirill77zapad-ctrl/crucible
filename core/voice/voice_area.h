// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The voice area being loaded (docs/spec/voice-prompts.md 7.1): a count the host link task moves while CPS-fast writes
// the area (area 1, cps-fast.md 3.7) and the radio task follows. Odd from a session's first write to its end: the
// radio task closes the pack meanwhile. Even and moved on: it opens the new pack and checks its body
#ifndef VOICE_AREA_H
#define VOICE_AREA_H
#include <stdint.h>

void voice_area_writing(void);	// a write session changes the area: odd
void voice_area_written(void);	// the session ended: even
uint32_t voice_area_serial(void);
#endif
