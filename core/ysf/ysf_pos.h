// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// A caller's position in a YSF voice call (docs/spec/ysf.md 4.5): the record in DN's DCH FN 6-7 and V/D mode 1's
// DCH from FN 3, whose coordinates are coded as APRS Mic-E codes them. Bytes to degrees and back. No RTOS or board call.
#ifndef RFOUNDRY_YSF_POS_H
#define RFOUNDRY_YSF_POS_H

#include <stdbool.h>
#include <stdint.h>

// The first DCH a record is in, by data type; it goes on to FN 7 at most
#define YSF_POS_FN_DN		6
#define YSF_POS_FN_VD1		3
// The record we send: the short one, one DCH of V/D mode 1 or two of DN
#define YSF_POS_REC_BYTES	20

// A record being received, in order from its first DCH. Zeroed: none
typedef struct {
	uint8_t next;		// the FN that goes on with it, 0: none is being received
	uint8_t n;		// bytes so far
	uint8_t sum, last;	// their sum, and the last of them
	uint8_t head[14];	// the first of them: the kind and the coordinates
} ysf_pos_rx_t;

// A DCH of len bytes at fn, first the data type's YSF_POS_FN_*. True when it completes a record with a position:
// lat, lon in 1e-7 degree. A DCH that fails its check is not given: the gap drops the record
bool ysf_pos_rx(ysf_pos_rx_t *r, uint8_t first, uint8_t fn, const uint8_t *d, uint8_t len, int32_t *lat, int32_t *lon);

// The short record of a position in 1e-7 degree, cut to a hundredth of a minute. False, with nothing written: the code
// has no such position (a pole, or 180 degrees of longitude)
bool ysf_pos_put(uint8_t rec[YSF_POS_REC_BYTES], int32_t lat, int32_t lon);

#endif
