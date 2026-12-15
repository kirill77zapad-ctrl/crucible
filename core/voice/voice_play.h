// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The voice prompt player (docs/spec/voice-prompts.md 8): a queue of clips for one sentence, decoded in the radio task
// into two 20 ms blocks that the beep path plays (beep_play_pcm). No RTOS calls: the host tests run it
#ifndef VOICE_PLAY_H
#define VOICE_PLAY_H

#include <stdint.h>
#include <stdbool.h>
#include "voice_pack.h"

#define VOICE_QUEUE_MAX	32u	// clips in one sentence

typedef struct {
	uint32_t sentences;	// voice_say_start calls that played
	uint32_t clips;		// clips played
	uint32_t missing;	// keys the pack lacks, skipped
	uint32_t dropped;	// keys past VOICE_QUEUE_MAX
	uint32_t underruns;	// audio blocks the radio task hadn't filled (played as silence)
	uint32_t read_errors;	// clips a read error cut short
} voice_stats_t;

// Open the pack in the board's voice area (hal_flash_map_t voice_addr, storage_voice_size); verify: check the body's
// CRC too (after a pack is written; a start reads only the header). The result stays until the next load
voice_pack_err_t voice_play_load(bool verify);
// The same through any read callback (host tests, a pack in RAM)
voice_pack_err_t voice_play_load_from(voice_read_fn read, void *ctx, uint32_t area_size, bool verify);
// Close the pack (its area is being written): VOICE_PACK_NONE until the next load
void voice_play_unload(void);
// The last load's result (VOICE_PACK_NONE before the first)
voice_pack_err_t voice_play_status(void);
const voice_pack_t *voice_play_pack(void);	// NULL without an open pack

// A sentence: begin clears the queue (stopping one that plays), say adds a clip by key (a key the pack lacks is
// skipped and counted), start plays the queue at beep level 1..100 (shared: the DMR voice stream mixes it in). False
// when there is nothing to play: no pack, an empty queue, or level 0
void voice_say_begin(void);
void voice_say_key(const char *key);
void voice_say_hash(uint32_t hash);
// Add a clip only if the pack has it, without counting a miss: a caller with a fallback (voice_say.c) tries the best
// key first
bool voice_say_try(uint32_t hash);
// Keys missed since voice_say_begin (the caller beeps once for a sentence that lost some)
uint8_t voice_say_missed(void);
// The key hash of the sentence's first clip (the debug link's vprompt.key), 0 for an empty sentence
uint32_t voice_say_first(void);
// The queue so far (host tests: which clips a sentence holds)
uint8_t voice_say_queue(const voice_clip_t **out);
bool voice_say_start(uint8_t level, bool shared);
// Stop at the next block (PTT, a new sentence)
void voice_stop(void);
// A sentence is playing or waiting for the audio side
bool voice_busy(void);

// Every radio poll: decode into the free blocks. Cheap when idle
void voice_service(void);

// The beep path's source (beep_pcm_fn; exposed for tests): one block from the ring, silence on an underrun
bool voice_pcm_block(int16_t *pcm, unsigned count);

void voice_get_stats(voice_stats_t *out);
void voice_reset_stats(void);

#endif
