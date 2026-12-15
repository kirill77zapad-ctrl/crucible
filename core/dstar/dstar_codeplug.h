// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 lyra XE1POC
// Copyright (c) 2026 David Behnke
// D-STAR channels in the codeplug (docs/spec/dstar.md 8): kind 9's route block (UR, RPT1, RPT2) and the radio-wide
// record (MY, its suffix, the TX message, D-PRS), from the stored bytes to plain values and back. The route block is
// the source fork's (CREDITS.md), so its codeplugs read the same here. Built with CONFIG_DSTAR
#ifndef RFOUNDRY_DSTAR_CODEPLUG_H
#define RFOUNDRY_DSTAR_CODEPLUG_H

#include <stdbool.h>
#include <stdint.h>
#include "codeplug/codeplug.h"
#include "dstar.h"

enum { DSTAR_UR, DSTAR_RPT1, DSTAR_RPT2, DSTAR_ROUTE_FIELDS };
#define DSTAR_ROUTE_BYTES	(DSTAR_ROUTE_FIELDS * DSTAR_CALL_CHARS)

// The radio-wide record (key 0x0A09): MY (8), its suffix (4), the TX message (20), then a flags byte
#define DSTAR_REC_MY		0u
#define DSTAR_REC_SUFFIX	(DSTAR_REC_MY + DSTAR_CALL_CHARS)
#define DSTAR_REC_MSG		(DSTAR_REC_SUFFIX + DSTAR_SUFFIX_CHARS)
#define DSTAR_REC_FLAGS		(DSTAR_REC_MSG + DSTAR_MSG_CHARS)
#define DSTAR_REC_BYTES		(DSTAR_REC_FLAGS + 1u)
#define DSTAR_REC_DPRS		0x01u	// flags: show a caller's D-PRS position
#define DSTAR_REC_DPRS_TX	0x02u	// ... send our position as D-PRS with each transmission
#define DSTAR_REC_OURS		(DSTAR_REC_DPRS | DSTAR_REC_DPRS_TX)	// the flags this firmware writes

// A channel's route, each field as typed: no padding, "" where blank
typedef struct {
	char call[DSTAR_ROUTE_FIELDS][DSTAR_CALL_CHARS + 1u];
} dstar_route_t;

typedef struct {
	char my[DSTAR_CALL_CHARS + 1];
	char suffix[DSTAR_SUFFIX_CHARS + 1];
	char msg[DSTAR_MSG_CHARS + 1];
	bool dprs;		// show a caller's position (off by default)
	bool dprs_tx;		// send our position as D-PRS with each transmission (off by default)
} dstar_radio_t;

// len bytes of a block to its route (a short block, or none, is the simplex form: all blank)
void dstar_route_decode(const uint8_t *b, int len, dstar_route_t *out);
// The route as stored: space padded, upper case, a repeater's module in the last column ("N0ABC B" becomes
// "N0ABC  B"), a one-letter UR command ("E", "I", "U") in the last column. False: a field the radio can't send, or
// only one of RPT1 and RPT2 set
bool dstar_route_pack(const dstar_route_t *route, uint8_t packed[DSTAR_ROUTE_BYTES]);
// Channel number's route from its tag (ch read by codeplug_channel); false when it isn't a live D-STAR channel
bool dstar_chan_load(uint16_t number, const channel_t *ch, dstar_route_t *out);
// Write channel number as a D-STAR channel: ch's base record as the safe stand-in (DMR, receive only; the tag carries
// transmit allowed from ch->rx_only) and route as its block (NULL: none). False: refused, or a route that doesn't pack
bool dstar_chan_save(uint16_t number, const channel_t *ch, const dstar_route_t *route);

// The record: len bytes of it. A record of 20 bytes or fewer is the source fork's, the message alone
void dstar_radio_decode(const uint8_t *b, int len, dstar_radio_t *out);
void dstar_radio_encode(const dstar_radio_t *r, uint8_t out[DSTAR_REC_BYTES]);
void dstar_radio_load(dstar_radio_t *out);
// Write the record (a storage job): the flags byte's other bits kept; all blank with no flag set removes it. False: the
// write failed
bool dstar_radio_save(const dstar_radio_t *r);
// MY as typed, checked: upper case, at most 8 of A-Z, 0-9 and '/'; the suffix at most 4 of A-Z, 0-9 and space
bool dstar_my_ok(const char *s);
bool dstar_suffix_ok(const char *s);
// The callsign we send as: the record's MY, else the YSF record's callsign when it fits 8 characters. "" none
void dstar_callsign(char out[DSTAR_CALL_CHARS + 1]);

#endif
