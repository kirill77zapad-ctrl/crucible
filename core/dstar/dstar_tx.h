// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 lyra XE1POC
// Copyright (c) 2026 David Behnke
// D-STAR DV transmit (docs/spec/dstar.md 11): a transmission's symbols, as air_voice's transmit call layer
// (air_voice.h) takes them. The preamble, the frame sync and the coded header go first; then a 96-bit frame for each
// voice frame the encoder gives, its slow data carrying the 20-character message, D-PRS and the header again for a
// late receiver; then the end pattern. JARL D-STAR specification sections 4.1, 6.3 to 6.8. The slow data's schedule
// and the D-PRS line are ported from lyra XE1POC's GPL-3.0 fork (CREDITS.md; src/dstar/dv_frame.c, dv_engine.c).
//
// D-STAR is a registered trademark of Icom Incorporated. Crucible is not affiliated with or endorsed by Icom.
#ifndef RFOUNDRY_DSTAR_TX_H
#define RFOUNDRY_DSTAR_TX_H

#include <stdbool.h>
#include <stdint.h>

#include "dstar.h"
#include "dstar_air.h"

#define DSTAR_DPRS_MAX		60	// a GPS-A line: "$$CRCxxxx," the callsign, the route, the position, CR
// The transmission's head: preamble, frame sync, coded header
#define DSTAR_TX_HEAD_SYMS	(DSTAR_PREAMBLE_BITS + DSTAR_HDR_SYNC_BITS + DSTAR_HDR_CODED)
// Ahead of the head, the engine sends this long of the preamble's 1010 (air_session_tx_lead_in): the transmitter
// ramps and the far receiver settles before the frame sync, as MMDVM's default TX delay of 100 ms gives. The pattern
// byte is the preamble's dibits (1: 01, 0: 11), ending on a 0 so the preamble's first 1 follows on
#define DSTAR_TX_LEAD_MS	100u
#define DSTAR_TX_LEAD_BYTE	0x77u
#define DSTAR_TX_LEAD_SYMS	((DSTAR_SYM_RATE * DSTAR_TX_LEAD_MS / 1000u) & ~3u)


// What the slow data carries besides the header
typedef struct {
	char msg[DSTAR_MSG_CHARS + 1];	// "" none; else printable, space-padded to 20
	uint8_t dprs[DSTAR_DPRS_MAX];	// a GPS-A line (dstar_dprs_line), dprs_len bytes; 0 none
	uint8_t dprs_len;
} dstar_tx_data_t;

// The 20-character message for the slow data from text: printable ASCII kept, the rest a space, padded with spaces;
// "" when it is empty or all spaces
void dstar_tx_message(char out[DSTAR_MSG_CHARS + 1], const char *text);
// A D-PRS GPS-A line from our callsign (space-padded, as the header's MY) and an APRS position report (its text after
// the ':'): "$$CRCxxxx,CALL>APRS,DSTAR*:" the position, CR. Returns its length, 0 when it does not fit or the callsign
// is empty
uint8_t dstar_dprs_line(uint8_t out[DSTAR_DPRS_MAX], const uint8_t my[DSTAR_CALL_CHARS], const char *position);
// What a frame's slow data carried (dstar_slow_tx)
enum { DSTAR_SLOW_FILL = 0, DSTAR_SLOW_HDR, DSTAR_SLOW_MSG, DSTAR_SLOW_DPRS };

// Frame seq's slow data (0 is the data sync's, its value unused). A superframe (cycle) carries the message in its
// first eight frames, then as much of the D-PRS line as fits; when both are sent, the next superframe repeats the
// header, and so on. With neither, every superframe repeats the header. Returns what it carried (DSTAR_SLOW_*)
unsigned dstar_slow_tx(const uint8_t raw[DSTAR_HDR_FCS_BYTES], const dstar_tx_data_t *d, unsigned seq, unsigned cycle,
	uint8_t slow[DSTAR_SLOW_BYTES]);
// The superframe after cycle: the next part of the data, or 0 after a header superframe
unsigned dstar_slow_next(const dstar_tx_data_t *d, unsigned cycle);

// The call layer's state: one engine's
typedef struct {
	uint8_t state;		// TX_xxx (dstar_tx.c)
	bool ending;		// the operator let go
	uint8_t seq;		// the next frame's number in the superframe
	uint8_t cycle;		// the superframe's part of the slow data's schedule
	uint16_t nsyms;		// symbols built in syms
	uint16_t sent;		// ... of them sent
	uint32_t frames;	// voice frames built
	uint32_t slow_hdr, slow_msg, slow_dprs;	// ... of them, those whose slow data carried the header, message, D-PRS
	uint8_t raw[DSTAR_HDR_FCS_BYTES];	// the header with its FCS, for the slow data
	dstar_tx_data_t data;
	uint8_t syms[(DSTAR_TX_HEAD_SYMS + 3) / 4];	// packed dibits (air_syms.h): the head, a frame or the end
} dstar_tx_t;

// A new transmission of header h, its slow data d (NULL: none)
void dstar_tx_begin(dstar_tx_t *t, const dstar_header_t *h, const dstar_tx_data_t *d);
// air_voice_tx_ops_t's steps: symbols ready from *first; n of them sent; the next voice frame (false: a frame waits to
// be sent, or the transmission is ending); the operator let go; the transmission is complete
uint16_t dstar_tx_ready(const dstar_tx_t *t, uint16_t *first);
const uint8_t *dstar_tx_syms(const dstar_tx_t *t);
void dstar_tx_sent(dstar_tx_t *t, uint16_t n);
bool dstar_tx_voice(dstar_tx_t *t, const uint8_t voice[DSTAR_VOICE_BYTES]);
void dstar_tx_end(dstar_tx_t *t);
bool dstar_tx_done(const dstar_tx_t *t);

#endif
