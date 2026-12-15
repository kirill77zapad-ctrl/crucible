// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
/*
 * M17 voice between the engine (stream frames, two Codec 2 3200 frames each) and 20 ms blocks of PCM (hal_audio.h's
 * block). docs/spec/m17.md; the design is p25Voice's (core/p25/p25Voice.h).
 *
 *  RX: the engine hands in each stream frame's payload (m17_voice_rx); the audio block callback takes one Codec 2
 *      frame per 20 ms and decodes it. Playback starts once M17_VOICE_PRIME frames are queued. A block with nothing
 *      queued during a call plays the last frame again once, then silence.
 *  TX: while a transmission is on (m17_voice_tx), the block callback levels each mic block (m17_voice_set_tx_target),
 *      encodes it and queues the frame; the engine takes them one at a time (m17_voice_tx_next), two to a stream frame.
 *
 * Threading: m17_voice_begin, m17_voice_tx and m17_voice_end run in the radio core's task, m17_voice_rx and
 * m17_voice_tx_next in the provider's, the codec only in the block callback (m17_voice_block). Each queue is single
 * producer / single consumer, counters each side only reads from the other. No RTOS call.
 *
 * Memory is the caller's (m17_voice_mem_t): it may be lent by something idle while M17 runs. A radio transmits or
 * receives, so the encoder and the decoder share theirs; each is set up again when its direction starts.
 */
#ifndef RFOUNDRY_M17_VOICE_H
#define RFOUNDRY_M17_VOICE_H

#include <stdbool.h>
#include <stdint.h>

#include <codec2/codec2_fxp.h>

#include "m17.h"

#define M17_VOICE_BYTES		C2FXP_BYTES_PER_FRAME	// a Codec 2 3200 frame, 20 ms
#define M17_VOICE_SAMPLES	C2FXP_SAMPLES_PER_FRAME
#define M17_VOICE_QUEUE		16	// frames (320 ms), power of two: priming and jitter
#define M17_VOICE_PRIME		4	// queued before playback starts: two stream frames (80 ms)
#define M17_VOICE_TX_QUEUE	8	// encoded frames waiting for the engine (160 ms), power of two

_Static_assert(M17_STREAM_BYTES == 2 * M17_VOICE_BYTES, "a stream frame carries two Codec 2 frames");

// A Codec 2 3200 frame of silence: what the encoder settles to on digital silence (decoded, it peaks near -58 dBFS).
// The engine sends it when the encoder has nothing ready, and to fill the last stream frame
extern const uint8_t m17_voice_silence[M17_VOICE_BYTES];

typedef struct {
	uint8_t call;		// the call it belongs to (m17_voice_rx's new_call counts them)
	uint8_t bits[M17_VOICE_BYTES];
} m17_voice_entry_t;

typedef struct {
	union {
		c2fxp_encoder_t enc;
		c2fxp_decoder_t dec;
	} c;
	m17_voice_entry_t q[M17_VOICE_QUEUE];
	uint8_t tq[M17_VOICE_TX_QUEUE][M17_VOICE_BYTES];
	uint8_t last[M17_VOICE_BYTES];	// the frame played last, for one repeat
} m17_voice_mem_t;

typedef struct {
	uint32_t rx_in;		// Codec 2 frames the engine handed in
	uint32_t rx_frames;	// frames decoded and played
	uint32_t rx_concealed;	// blocks played from the last frame again, or as silence
	uint32_t rx_calls;	// calls that started playing
	uint32_t rx_underruns;	// blocks with nothing queued during a call
	uint32_t rx_overflows;	// frames dropped, queue full
	uint32_t tx_encoded;	// mic blocks encoded
	uint32_t tx_frames;	// frames handed to the engine
	uint32_t tx_dropped;	// encoded frames dropped, queue full
	uint32_t tx_limited;	// mic blocks the leveler's peak limit cut
	uint32_t tx_clipped;	// mic blocks whose input reached M17_VOICE_CLIP: clipped before the leveler (analog)
	uint16_t tx_mic_peak;	// the latest transmission's loudest mic sample, before the leveler (0..32768)
	uint32_t tx_mic_muted;	// the latest transmission's mic blocks the mic gate sent as silence (a beep the mic heard)
	uint32_t tx_gain_q16;	// the leveler's latest gain (TX_LEVEL_UNITY = 65536 is unity)
	// The latest transmission's mic blocks as they came, on the m17_voice_clock: how many, and the time from the
	// first to the last over the gaps between (20000 us each at 8 kHz), the shortest and the longest gap. A mic
	// sampled slower than 8 kHz shows here as longer gaps: its voice comes out high, short of frames
	uint32_t tx_mic_blocks;
	uint32_t tx_mic_span_us;
	uint32_t tx_mic_gap_min_us, tx_mic_gap_max_us;
} m17_voice_stats_t;
// A mic sample this loud is taken as clipped in the analog stage or the converter: no gain after it repairs it
#define M17_VOICE_CLIP	32000u	// a sample at or above this reached the ADC's rail

// Start on mem (radio task, before the engine starts): receiving, nothing queued
void m17_voice_begin(m17_voice_mem_t *mem);
// The microsecond clock the mic blocks are timed by (wraps; NULL: not timed). Radio task, before m17_voice_begin
#if CONFIG_M17_TX_CAPTURE
// The bench probe (CONFIG_M17_TX_CAPTURE, m17.md 7.4): from the transmission's frame M17_CAPTURE_SKIP, the next
// M17_CAPTURE_FRAMES frames as the encoder saw them and as the engine took them, then left alone until the next transmission. Read by address with
// the debug link's dump (READ_MEM; RAM is readable on some chips only, docs/spec/debuglink.md 3.10)
#define M17_CAPTURE_SKIP	25u	// half a second: past the key-up
#define M17_CAPTURE_FRAMES	64u
typedef struct {
	uint32_t magic;		// M17_CAPTURE_MAGIC once the block is set up
	uint32_t frames;	// frames held, 0..M17_CAPTURE_FRAMES; complete at M17_CAPTURE_FRAMES
	uint32_t first;		// the transmission's frame the first one is (0 = its first)
	uint32_t tx;		// transmissions since start: a dump reads one transmission's frames
	uint32_t sent;		// frames of the same stretch the engine took (m17_voice_tx_next), 0..M17_CAPTURE_FRAMES
	int16_t pcm[M17_CAPTURE_FRAMES][M17_VOICE_SAMPLES];	// the encoder's input, after the leveler
	uint8_t bits[M17_CAPTURE_FRAMES][M17_VOICE_BYTES];	// its output
	uint8_t out[M17_CAPTURE_FRAMES][M17_VOICE_BYTES];	// the same frames as the engine took them from the queue
} m17_capture_t;
#define M17_CAPTURE_MAGIC	0x3731434Du	// "MC17"
const m17_capture_t *m17_voice_capture(void);
#endif

void m17_voice_clock(uint32_t (*now_us)(void));
// A stream frame's payload (provider's task). new_call: the first frame of another call (a new LSF): what is queued
// of the last call is dropped and playback primes again
void m17_voice_rx(const uint8_t payload[M17_STREAM_BYTES], bool new_call);
// The call ended (its last frame, or the signal lost): what is queued plays out, then silence
void m17_voice_rx_end(void);
// Who the next call is from (provider's task, before its first frame): the receive AGC's caller and network
// (audio/rx_agc.h, mode RX_AGC_M17), here a fold of the caller's address and the CAN
void m17_voice_rx_caller(uint32_t source, uint16_t scope);
// A transmission starts (the encoder is set up again; from the next block the mic is encoded) or ends (the decoder
// is set up again). Radio task
void m17_voice_tx(bool on);
// The next encoded frame (provider's task); false with none queued. Frames left from a transmission before are
// dropped first
bool m17_voice_tx_next(uint8_t v[M17_VOICE_BYTES]);
// The mic leveling (dsp/tx_level.h): an RMS target (tx_level_choice_rms), or 0 for the manual gain (Q8, 256 unity)
// with only the peak limit. Any task; taken when a transmission starts
void m17_voice_set_tx_level(uint16_t rms, uint16_t manual_q8);
// The 20 ms block (the audio callback): mic in while transmitting, speaker out while receiving. True while a call
// plays (the block is its sound, or the one repeat that covers a late frame): the caller routes the speaker by it
bool m17_voice_block(const int16_t *mic, int16_t *spk);
// Stop (radio task, after the engine stops): mem is free again
void m17_voice_end(void);
void m17_voice_stats(m17_voice_stats_t *out);

#endif
