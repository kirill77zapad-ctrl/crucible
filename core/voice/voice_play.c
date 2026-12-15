// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The voice prompt player (voice_play.h). The radio task decodes clips into a ring of two 20 ms blocks (voice_service);
// the audio side takes one block a callback (voice_pcm_block, through beep_play_pcm). One writer each: the radio task
// owns head and the queue, the audio side owns tail
#include <string.h>
#include "config.h"
#include "board.h"
#include "hal_audio.h"
#include "radio/beep.h"
#include "storage/storage.h"
#include "voice/voice_play.h"

#define LOAD(x)		__atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v)	__atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

#define RING	2u
#define BLOCK	AUDIO_BLOCK_SAMPLES

static voice_pack_t pack;
static voice_pack_err_t status = VOICE_PACK_NONE;
static voice_stats_t stats;

// Radio task: the sentence and where the decoder is in it
static voice_clip_t queue[VOICE_QUEUE_MAX];
static uint8_t qn, qi;
static uint8_t missed;		// keys the pack lacked since voice_say_begin
static uint32_t first;		// the sentence's first key found (the debug link's vprompt.key), 0 none
static voice_clip_reader_t reader;
static bool in_clip;
static uint32_t gap_left;	// silent samples before the next clip
static bool playing;

// Shared: the ring and its flags
static int16_t ring[RING][BLOCK];
static uint8_t head;		// blocks the radio task filled (radio task writes)
static uint8_t tail;		// blocks the audio side played (audio side writes)
static bool done;		// every block of the sentence is in the ring
static bool stop_req;		// stop at the next block

voice_pack_err_t voice_play_load_from(voice_read_fn read, void *ctx, uint32_t area_size, bool verify)
{
	voice_stop();
	playing = false;
	status = voice_pack_open(&pack, read, ctx, area_size);
	if (status == VOICE_PACK_OK && verify) {
		status = voice_pack_verify(&pack);
	}
	return status;
}

static bool flash_read(void *ctx, uint32_t off, void *buf, uint32_t n)
{
	(void)ctx;
	return board.flash->read(storage_map()->voice_addr + off, buf, n);
}

voice_pack_err_t voice_play_load(bool verify)
{
	uint32_t size = storage_voice_size();
	if (size == 0u) {
		voice_play_unload();
		return status;
	}
	return voice_play_load_from(flash_read, NULL, size, verify);
}

void voice_play_unload(void)
{
	voice_stop();
	playing = false;
	status = VOICE_PACK_NONE;
}

voice_pack_err_t voice_play_status(void)
{
	return status;
}

const voice_pack_t *voice_play_pack(void)
{
	return status == VOICE_PACK_OK ? &pack : NULL;
}

void voice_say_begin(void)
{
	voice_stop();
	qn = 0;
	missed = 0;
	first = 0;
}

bool voice_say_try(uint32_t hash)
{
	voice_clip_t c;
	if (status != VOICE_PACK_OK || !voice_pack_find(&pack, hash, &c)) {
		return false;
	}
	if (qn >= VOICE_QUEUE_MAX) {
		stats.dropped++;	// found, but no room: the sentence is cut, not missing a clip
		return true;
	}
	if (qn == 0u) {
		first = hash;
	}
	queue[qn++] = c;
	return true;
}

void voice_say_hash(uint32_t hash)
{
	if (status == VOICE_PACK_OK && !voice_say_try(hash)) {
		stats.missing++;
		if (missed < UINT8_MAX) {
			missed++;
		}
	}
}

uint8_t voice_say_missed(void)
{
	return missed;
}

uint32_t voice_say_first(void)
{
	return first;
}

uint8_t voice_say_queue(const voice_clip_t **out)
{
	*out = queue;
	return qn;
}

void voice_say_key(const char *key)
{
	voice_say_hash(voice_key_hash(key));
}

// One block of the sentence into out: clips with the pack's gap between them, silence after the last. True when the
// sentence has nothing left after this block
static bool fill(int16_t *out)
{
	uint32_t k = 0;
	while (k < BLOCK) {
		if (gap_left != 0u) {
			uint32_t n = BLOCK - k < gap_left ? BLOCK - k : gap_left;
			memset(out + k, 0, n * sizeof(out[0]));
			k += n;
			gap_left -= n;
		} else if (in_clip) {
			uint32_t got = voice_clip_read(&pack, &reader, out + k, BLOCK - k);
			k += got;
			if (got == 0u) {
				in_clip = false;
				gap_left = qi < qn ? (uint32_t)pack.gap_ms * (VOICE_RATE / 1000u) : 0u;
			}
		} else if (qi < qn) {
			if (voice_clip_begin(&pack, &queue[qi], &reader)) {
				in_clip = true;
				stats.clips++;
			} else {
				stats.read_errors++;
			}
			qi++;
		} else {
			memset(out + k, 0, (BLOCK - k) * sizeof(out[0]));
			break;
		}
	}
	return !in_clip && qi >= qn && gap_left == 0u;
}

void voice_service(void)
{
	if (!playing) {
		return;
	}
	if (LOAD(stop_req)) {
		playing = false;
		return;
	}
	while (!done && (uint8_t)(head - LOAD(tail)) < RING) {
		bool last = fill(ring[head % RING]);
		STORE(head, (uint8_t)(head + 1u));
		if (last) {
			STORE(done, true);
		}
	}
	if (done && LOAD(tail) == head) {
		playing = false;
	}
}

bool voice_say_start(uint8_t level, bool shared)
{
	if (status != VOICE_PACK_OK || qn == 0u || level == 0u) {
		return false;
	}
	// The audio side reads nothing while stop_req holds (voice_say_begin set it), so the ring is ours to reset
	STORE(stop_req, true);
	head = 0;
	tail = 0;
	done = false;
	qi = 0;
	in_clip = false;
	gap_left = 0;
	playing = true;
	STORE(stop_req, false);
	voice_service();	// both blocks ready before the first callback
	stats.sentences++;
	beep_play_pcm(voice_pcm_block, level, shared);
	return true;
}

void voice_stop(void)
{
	STORE(stop_req, true);
}

bool voice_busy(void)
{
	return playing;
}

bool voice_pcm_block(int16_t *pcm, unsigned count)
{
	if (count > BLOCK) {
		count = BLOCK;
	}
	if (LOAD(stop_req)) {
		memset(pcm, 0, count * sizeof(pcm[0]));
		return false;
	}
	uint8_t t = tail;
	if (LOAD(head) == t) {
		memset(pcm, 0, count * sizeof(pcm[0]));
		if (LOAD(done)) {
			return false;
		}
		stats.underruns++;
		return true;
	}
	memcpy(pcm, ring[t % RING], count * sizeof(pcm[0]));
	STORE(tail, (uint8_t)(t + 1u));
	return !(LOAD(done) && LOAD(head) == (uint8_t)(t + 1u));
}

void voice_get_stats(voice_stats_t *out)
{
	*out = stats;
}

void voice_reset_stats(void)
{
	memset(&stats, 0, sizeof(stats));
}
