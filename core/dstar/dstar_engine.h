// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// D-STAR DV on a channel (docs/spec/dstar.md 7, 11): the frames and the call's stream (dstar.h) on an air interface
// session (core/air/air_session.h), through the shared voice engine (air_voice.h). The radio core begins it on a
// D-STAR channel and ends it on leaving; in between it receives calls and hands their voice frames to a sink, and
// transmits (dstar_tx.h) the encoder's frames when the operator keys. No RTOS call: the radio core's task and the
// provider's task use it as air_session.h describes.
#ifndef RFOUNDRY_DSTAR_ENGINE_H
#define RFOUNDRY_DSTAR_ENGINE_H

#include "config.h"
#include "dstar.h"
#include "dstar_air.h"
#include "dstar_tx.h"
#include "../air/air_voice.h"

// The units the framer cuts: the header pattern with the coded header, and a superframe (frame 0, the one with the data
// sync, to frame 20). The framer hands them over a voice frame at a time, its buffer one frame long
#define DSTAR_HDR_UNIT_SYMS	(DSTAR_HDR_PATTERN_SYMS + DSTAR_HDR_CODED)
#define DSTAR_SF_UNIT_SYMS	DSTAR_SYNC_EVERY

// A call as the radio core sees it
typedef struct {
	dstar_header_t h;	// valid with have_header
	bool have_header;	// from the header, or (late entry) from the slow data
	bool late;		// joined at a data sync
	bool inverted;		// the received signal's sense
	char msg[DSTAR_MSG_CHARS + 1];	// the slow data's message, "" until one came
} dstar_call_t;

typedef struct {
	uint32_t headers;	// headers decoded
	uint32_t hdr_fail;	// header patterns whose header failed its FCS
	uint32_t hdr_fixed;	// coded bits the header decoder corrected, over all headers
	uint32_t late;		// calls joined at a data sync
	uint32_t frames;	// voice frames handed on
	uint32_t ends;		// calls ended by the end pattern
	uint32_t lost;		// calls ended by the signal lost
} dstar_engine_stats_t;

typedef struct {
	// From the provider's task. start: a call began (its fields may still change: update). voice: one frame's
	// 72-bit voice field (the mbe2400 frame); first: the call's first. data: a D-PRS line (dstar_stream_ops_t)
	void (*rx_start)(const dstar_call_t *c, void *ctx);
	void (*rx_update)(const dstar_call_t *c, void *ctx);
	void (*rx_voice)(const uint8_t voice[DSTAR_VOICE_BYTES], bool first, void *ctx);
	void (*rx_end)(void *ctx);
	void (*rx_data)(const uint8_t *line, unsigned n, void *ctx);
	// From the provider's task, while transmitting: the encoder's next voice frame. False: none ready yet (silence
	// covers it). NULL: no encoder, every frame silence
	bool (*tx_voice)(uint8_t voice[DSTAR_VOICE_BYTES], void *ctx);
} dstar_engine_hooks_t;

typedef struct {
	bool rx_active;		// a call is being received
	bool rx_played;
	dstar_call_t rx;	// its fields; kept after it ends (the last call heard)
	uint8_t tx;		// air_tx_state_t
	uint32_t rx_calls, tx_calls;
	uint32_t tx_filler;	// silence frames sent because the encoder had none ready
	uint32_t tx_frames;	// voice frames of the transmission in hand, or the last
	uint32_t tx_slow_hdr, tx_slow_msg, tx_slow_dprs;	// ... of them, carrying the header, message, D-PRS
	dstar_engine_stats_t stats;
} dstar_engine_view_t;

typedef struct {
	air_voice_t av;			// the session, the call in hand, the view (air_voice.h)
	dstar_stream_t stream;
#if CONFIG_DSTAR_TX
	dstar_tx_t tx;			// the transmission in hand
#endif
	dstar_engine_hooks_t hooks;
	void *ctx;
	bool first;			// the next voice frame is the call's first
	bool inv;			// the sense of the last sync seen
	bool hdr_unit;			// the unit in hand is a header
	bool skip_unit;			// ... is a superframe the stream does not see (a late join not yet confirmed)
	bool pending;			// a data sync with no call: the next superframe's confirms a late join
	dstar_header_t cur_h;		// the header the head hook decoded, for rx_frame
	dstar_call_t call;		// the call in hand
	dstar_call_t heard;		// ... as published with av's view
	dstar_engine_stats_t stats;
	dstar_hdr_work_t work;
	int8_t hdr[DSTAR_HDR_CODED];	// the coded header's soft values, gathered from the pieces, a 1 positive
	uint8_t frame[DSTAR_FRAME_BITS / 4];	// the framer's buffer: one voice frame ...
	int8_t soft[DSTAR_FRAME_BITS];		// ... and its soft values
} dstar_engine_t;

extern const air_mode_t dstar_air_mode;

// What the board's provider gives D-STAR: AIR_FIT_xxx, 0 = this board can't
uint32_t dstar_engine_fit(const hal_air_t *air);
// Start on the tuned channel (the board in its digital mode, its DMR stack stopped). False: no provider, no fit
bool dstar_engine_begin(dstar_engine_t *e, const hal_air_t *air, const dstar_engine_hooks_t *hooks, void *ctx);
void dstar_engine_end(dstar_engine_t *e);
// The receiver is on a new frequency: what it held is dropped
void dstar_engine_retuned(dstar_engine_t *e);
void dstar_engine_view(const dstar_engine_t *e, dstar_engine_view_t *out);

// Transmit (the radio core's task), as m17_engine.h: prepare with the header to send and the slow data (NULL: none),
// hal_radio_t.tx(), go; stop when the operator lets go (the end pattern follows the frame in hand); abort; the state;
// clear once AIR_TX_DONE is seen. False from prepare: the provider can't transmit, or a transmission is in hand
bool dstar_engine_tx_prepare(dstar_engine_t *e, const dstar_header_t *h, const dstar_tx_data_t *d);
bool dstar_engine_tx_go(dstar_engine_t *e);
void dstar_engine_tx_stop(dstar_engine_t *e);
void dstar_engine_tx_abort(dstar_engine_t *e);
air_tx_state_t dstar_engine_tx_state(const dstar_engine_t *e);
void dstar_engine_tx_clear(dstar_engine_t *e);

#endif
