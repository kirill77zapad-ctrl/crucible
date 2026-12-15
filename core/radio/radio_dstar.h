// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// D-STAR on a channel, the radio core's side (docs/spec/dstar.md 9): the engine (core/dstar/dstar_engine.h) on the
// memory it runs in, its voice through P25's voice path with the 2400 bit/s MBE codec (p25VoiceBegin2400), and a
// compact view for the radio view. radio_sm.c decides when D-STAR runs. With CONFIG_DSTAR_TX, PTT sends the channel's
// route, our callsign, the record's message and D-PRS (radio_dstar_air); without, PTT is refused.
#ifndef RFOUNDRY_RADIO_DSTAR_H
#define RFOUNDRY_RADIO_DSTAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "codeplug/codeplug.h"
#include "radio/radio_air.h"

#define RADIO_DSTAR_CALL	8	// a callsign's characters (dstar.h DSTAR_CALL_CHARS)
#define RADIO_DSTAR_SUFFIX	4
#define RADIO_DSTAR_MSG		20

// view flags
#define RADIO_DSTAR_ON		0x01u	// the engine runs on this channel
#define RADIO_DSTAR_RX		0x02u	// a call is being received
#define RADIO_DSTAR_PLAYED	0x04u	// ... and its voice plays
#define RADIO_DSTAR_LATE	0x08u	// ... was joined at a data sync, not its header
#define RADIO_DSTAR_HDR		0x10u	// the call's header is known (from the header or the slow data)
#define RADIO_DSTAR_RPT		0x20u	// ... and says it came through a repeater
#define RADIO_DSTAR_POS		0x40u	// the caller's D-PRS position is known (the D-PRS setting on)
#define RADIO_DSTAR_NO_CALL	0x80u	// we have no callsign to send as: PTT is refused

// The last message and the last position heard, kept past their calls (docs/spec/dstar.md 9.1): a call without them
// leaves them. Times are hal_millis() when each came in
typedef struct {
	char msg[RADIO_DSTAR_MSG + 1];		// "" none yet
	char msg_my[RADIO_DSTAR_CALL + 1];	// whose message
	uint32_t msg_ms;
	bool pos;				// a position below
	char pos_my[RADIO_DSTAR_CALL + 1];	// whose position
	int32_t lat_e7, lon_e7;
	uint32_t pos_ms;
} radio_dstar_last_t;

// The radio view's part (radio_view_t.dstar): the call heard now, or the last one. Text fields trimmed, "" not known
typedef struct {
	uint8_t flags;		// RADIO_DSTAR_*
	uint16_t fit;		// what the board's provider gives D-STAR (AIR_FIT_*), 0: nothing
	char my[RADIO_DSTAR_CALL + 1];		// the caller
	char suffix[RADIO_DSTAR_SUFFIX + 1];
	char ur[RADIO_DSTAR_CALL + 1];		// whom it calls
	char rpt1[RADIO_DSTAR_CALL + 1];
	char rpt2[RADIO_DSTAR_CALL + 1];
	char msg[RADIO_DSTAR_MSG + 1];		// the slow data's message
	int32_t lat_e7, lon_e7;			// with RADIO_DSTAR_POS
	uint8_t tx;				// air_tx_state_t
} radio_dstar_view_t;

// Counters for the debug link (any task reads them; the radio task writes them while D-STAR runs)
typedef struct {
	radio_air_counts_t air;		// the engine's calls and filler, the session's chunks, underruns and symbols
	uint32_t headers, hdr_fail, hdr_fixed, late, frames, ends, lost;	// the engine's (dstar_engine.h)
	uint32_t positions;		// D-PRS positions taken
	uint32_t v_frames, v_bad, v_bits, v_concealed, v_underruns, v_overflows;	// the voice path's
	uint32_t begins, begin_fails;	// engine starts, and the ones refused (no provider, no fit, no memory)
	// The transmission in hand, or the last: voice frames sent, and those whose slow data carried the header, the
	// message, D-PRS (CONFIG_DSTAR_TX)
	uint32_t tx_frames, tx_slow_hdr, tx_slow_msg, tx_slow_dprs;
} radio_dstar_stats_t;

#if CONFIG_DSTAR
// The block D-STAR's voice runs in (p25_voice_mem_t), 8-aligned: what the board's vocoder lends where it lends, else
// P25's memory while P25 idles. *len: its size; NULL: none now
void *radio_dstar_voice_mem(size_t *len);
// The block the engine runs in, beside the voice's (radio_dstar_mem.c). *len: its size; NULL: none
void *radio_dstar_engine_mem(size_t *len);

extern const radio_air_ops_t radio_dstar_air;

// Start-up
void radio_dstar_init(void);
// What the board's provider gives D-STAR (AIR_FIT_*; any task), and whether that is anything
uint32_t radio_dstar_fit(void);
bool radio_dstar_fits(void);
// A channel read from the codeplug, as the radio runs it: a live D-STAR channel (kind 9) becomes RADIO_MODE_DSTAR
// where the board receives D-STAR and its frequency allows a digital mode. False: left as read (parked)
bool radio_dstar_take(channel_t *ch);
// The board's provider receives D-STAR: what scan and dual watch visit
bool radio_dstar_receives(void);
// The radio record (dstar_codeplug.h) read again: the next call takes its D-PRS setting, the next PTT its callsign,
// suffix, message and Send D-PRS. Radio task
void radio_dstar_reload(void);
// The channel D-STAR runs on (0: the VFO) changed or was edited: its route, and the record, read again. Radio task
void radio_dstar_apply(const channel_t *ch, uint16_t number);

// Radio task. begin: the board tuned in its digital mode, its DMR stack stopped. False: no memory, no provider or no
// fit (D-STAR then receives nothing)
bool radio_dstar_begin(const channel_t *ch, uint16_t number);
void radio_dstar_end(void);
bool radio_dstar_running(void);
// The voice stream runs (radio task): a beep mixes into it instead of taking the stream over
bool radio_dstar_streaming(void);
void radio_dstar_retuned(void);
// Every tick: the voice stream, the view and the counters. True when the view changed
bool radio_dstar_poll(radio_dstar_view_t *v);

void radio_dstar_stats(radio_dstar_stats_t *out);
// The last message and position heard, past their calls (any task). False: none read this time (out zeroed)
bool radio_dstar_last(radio_dstar_last_t *out);
void radio_dstar_reset_stats(void);
#if CONFIG_DSTAR_TX
// What a transmission sends besides voice (any task, for the debug link): a TX message set, the Send D-PRS setting on,
// and the length of the D-PRS line the last transmission carried (0: none, no position or the setting off)
typedef struct {
	bool msg, dprs_on;
	uint8_t dprs_len;
} radio_dstar_tx_info_t;
void radio_dstar_tx_info(radio_dstar_tx_info_t *out);
#endif
#endif

#endif
