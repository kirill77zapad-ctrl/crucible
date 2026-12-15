// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The MMDVM hotspot's D-STAR mode (CONFIG_HOTSPOT_DSTAR, docs/spec/hotspot-dstar.md): the radio as a D-STAR DV modem
// for an MMDVM host, one entry of the raw air modes (hotspotAir.h). As an MMDVM modem, it codes the radio header
// itself: the host writes the header's 41 bytes, and the radio sends the preamble, the frame sync and the header with
// its convolutional code, interleave and scramble; heard, the header is decoded (soft Viterbi, its FCS checked) and its
// 41 bytes go up. Voice frames (72 bits of voice, 24 of slow data) go both ways as they are, and the end of a
// transmission is a command of its own (EOT). No voice codec in the radio.
//
// The header's coding works in the memory the board's vocoder lends (no DMR voice runs in hotspot mode): where the
// board lends none, or too little, the mode is not offered. A ring slot is a kind byte and a voice frame's 12 bytes; a
// header takes four, as MMDVMHost counts it.
//
// D-STAR is a registered trademark of Icom Incorporated. Crucible is not affiliated with or endorsed by Icom.
#ifndef RFOUNDRY_HOTSPOT_DSTAR_H
#define RFOUNDRY_HOTSPOT_DSTAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "hotspot/hotspotAir.h"

#define HOTSPOT_DSTAR_SLOT_BYTES	13	// a ring slot: the kind and a voice frame's 12 bytes
#define HOTSPOT_DSTAR_HDR_SLOTS		4	// a header's slots (MMDVMHost takes four of the space for one)
#define HOTSPOT_DSTAR_RING		32	// slots from the host buffered for the air (a power of two): 640 ms of voice
#define HOTSPOT_DSTAR_PREBUFFER		6	// a transmission keys up with this many slots buffered (a header and two
						// frames) ...
#define HOTSPOT_DSTAR_PREBUFFER_MS	100	// ... or once its first entry has waited this long, or on its EOT
#define HOTSPOT_DSTAR_LEAD_MS		200	// the preamble's 1010 at key-up, ahead of the header's own preamble
#define HOTSPOT_DSTAR_HANG_FRAMES	10	// the ring empty mid-transmission: 1010 frames sent this long (200 ms),
						// then unkeyed

// The memory the header's coding needs, from the vocoder's lend (hostlink.c) or the test's. Called only as a session
// opens (the DMR stack stopped), never to ask whether the mode can run: on a radio lend() drops the codec's state
typedef void *(*hotspot_dstar_mem_fn)(size_t *len);

// The table entry (hotspotAir.h)
extern const hotspot_air_mode_t hotspot_dstar;
// After hotspot_air_init: register the entry with its memory and the bytes mem lends, known at build time
// (HAL_VOCODER_LEND_BYTES); less than hotspot_dstar_mem_bytes() leaves the mode out. The last call cleared
void hotspot_dstar_register(hotspot_dstar_mem_fn mem, size_t len);
// After hotspot_init() and mmdvm_init(), for a build whose only raw mode is D-STAR (the host tests): hotspot_air_init
// with the board's provider and the frame output to the host, then hotspot_dstar_register
void hotspot_dstar_init(const hal_air_t *air, hotspot_send_fn send, hotspot_dstar_mem_fn mem, size_t len);
static inline bool hotspot_dstar_on(void) { return hotspot_air_on() == &hotspot_dstar; }
// The bytes of memory the mode needs
size_t hotspot_dstar_mem_bytes(void);

// ---- Counters (since boot), for tests and the debug link: D-STAR's own (the shared layer's are hotspot_air_stats) ----
typedef struct {
	uint32_t hdr_ok, hdr_bad;	// headers heard: decoded with their FCS, not
	uint32_t hdr_fixed;		// coded bits the decoder corrected in the good ones
	uint32_t hdr_tx;		// headers the host wrote, coded for the air
	uint32_t eot_rx;		// end patterns heard (EOT up)
	uint32_t late;			// calls joined at a data sync
	uint32_t tx_silence;		// silence frames sent in a gap mid-call
	uint32_t tx_resync;		// host frames sent with the data sync moved to the superframe's count
} hotspot_dstar_stats_t;
void hotspot_dstar_get_stats(hotspot_dstar_stats_t *s);

// The air mode the hotspot opens with (tests)
extern const air_mode_t *const hotspot_dstar_air_mode;

#endif
