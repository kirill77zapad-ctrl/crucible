// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Henri Lavikainen OH6HL
// Copyright (c) 2026 David Behnke
// The MMDVM hotspot's raw air modes (CONFIG_HOTSPOT_AIR, docs/spec/hotspot-air.md): the radio as a modem for a mode
// the host codes itself. Each frame the host writes is the mode's on-air bits, sync word first; they go out as symbols
// on the board's air interface provider (hal_air.h) through an air session (core/air). What the receiver hears goes
// up the same way: hard-decided frames from a sync word, by the sync's type. No FEC and no voice codec in the radio.
//
// This layer is the part every such mode shares; a mode is one table entry (hotspot_air_mode_t): its air_mode_t
// (profile, syncs and receive hooks), its MMDVM ids, and a few hooks on frames. M17 is the first
// (core/hotspot/hotspotM17.c, docs/spec/hotspot-m17.md). From the M17 mode of Henri Lavikainen
// OH6HL's fork, made generic.
//
// While a mode holds the radio the DMR modem is stopped and hotspot.c's simplex engine is idle: the mode's buffers
// are that engine's data list memory (hotspot_dmr_release), so a mode costs no RAM of its own beyond a few words. The
// radio core keeps the hotspot's keying armed as for DMR; the provider keys inside it. mmdvm.c says which mode should
// hold the radio (hotspot_air_want) and passes it the mode's commands.
//
// Contexts: everything here is called from the host link task, except the air mode's receive hooks and the transmit
// feed, which run in the provider's task (air_session.h). The transmit ring (host link task -> provider's task) and
// the uplink queue (provider's task -> host link task) have one producer and one consumer each.
#ifndef RFOUNDRY_HOTSPOT_AIR_H
#define RFOUNDRY_HOTSPOT_AIR_H

#include "config.h"	// CONFIG_HOTSPOT_AIR is derived there
#include <stdbool.h>
#include <stdint.h>
#include "air/air_session.h"
#include "hotspot/hotspot.h"

// The longest frame of a mode built in: YSF's 960 bits, else M17's and NXDN48's 384
#if CONFIG_HOTSPOT_YSF
#define HOTSPOT_AIR_FRAME_MAX	120
#else
#define HOTSPOT_AIR_FRAME_MAX	48
#endif
// Host frames buffered for the air: 16 M17 frames (640 ms); with YSF built in, 8 of its frames (800 ms): MMDVMHost
// writes YSF only while the space it read is above 1, and reads it every 250 ms
#if CONFIG_HOTSPOT_YSF
#define HOTSPOT_AIR_RING_BYTES	960
#else
#define HOTSPOT_AIR_RING_BYTES	768
#endif
#define HOTSPOT_AIR_ENTRY_MAX	64	// the longest entry a mode's net_put builds (D-STAR: a header in four 13-byte slots)
#define HOTSPOT_AIR_RX_BYTES	64	// the receive state a mode keeps in the lent memory (its hooks' context)
#define HOTSPOT_AIR_MODES	4	// table entries hotspot_air_register takes
#define HOTSPOT_AIR_SPACE_MARGIN 2	// frames the host may have written while our status was on its way

// One raw mode. Hooks marked (host) run in the host link task, (air) in the provider's task
typedef struct {
	const char *name;		// the mode word on the hotspot screen ("M17")
	// Its profile, syncs and receive hooks. The hooks' context is the mode's receive state (HOTSPOT_AIR_RX_BYTES), zeroed
	// when a session opens; they send up with hotspot_air_up
	const air_mode_t *air;
	// (host) The air mode a session opens with, when SET_CONFIG can change its profile (YSF: low deviation), or NULL
	// for air. Same rate, syncs and hooks as air: only the profile may differ
	const air_mode_t *(*air_now)(void);
	// (host) Each accepted SET_CONFIG's payload, before the mode holding the radio is chosen, or NULL
	void (*config)(const uint8_t *p, uint8_t len);
	uint8_t mode, mode_bit;		// MMDVM state (SET_MODE, SET_CONFIG) and enable bit (SET_CONFIG, status byte 0)
	uint8_t cmds[4];		// the host's data commands for it (0: unused); every one is a frame for the air
	uint8_t cmd_lost;		// sent up when a call heard ends without its end (session closed, signal gone)
	uint8_t frame_bytes;		// a frame on air and in a data command (after its reserved byte)
	uint8_t status_at;		// GET_STATUS payload offset of its space (mmdvm-protocol.md 2.4)
	const char *marker;		// appended to GET_VERSION's description while available, or NULL
	// Transmit
	uint8_t fill;			// the byte that keys up, fills a gap and leads a frame that needs it (M17: preamble)
	uint16_t lead_in_ms;		// fill at key-up
	const uint8_t *key_up;		// symbols sent once after it, ahead of the first frame (NXDN: its preamble), or NULL
	uint8_t key_up_syms;		// ... how many (at most HOTSPOT_AIR_FRAME_MAX * 4)
	uint8_t ring;			// frames buffered (a power of two, ring * frame_bytes <= HOTSPOT_AIR_RING_BYTES)
	uint8_t prebuffer;		// a transmission keys up with this many frames buffered ...
	uint16_t prebuffer_ms;		// ... or once its first frame has waited this long, or on its end frame
	uint8_t hang_frames;		// the ring empty mid-transmission: fill frames sent this long, then unkeyed
	bool (*needs_fill)(const uint8_t *f);	// (air) a fill frame goes before f unless one did (M17: an LSF)
	bool (*is_fill)(const uint8_t *f);	// (air) f counts as fill (the host sent one)
	bool (*is_end)(const uint8_t *f);	// (host, air) f ends a transmission (M17: EoT)
	// Optional, for a mode whose host commands differ in length or whose entries need expanding for the air (D-STAR).
	// NULL: each command carries 00 and frame_bytes, takes one ring slot and goes out as it is. With them, a ring slot
	// is frame_bytes long and an entry one or more slots; the space a host reads counts slots
	uint16_t piece_syms;		// the framer's buffer and a fill frame, in symbols (0: air->frame_syms)
	uint8_t (*net_slots)(uint8_t cmd, uint8_t len);	// (host) the slots a command of len payload bytes takes, 0: wrong length
	// (host) Its entry (net_slots * frame_bytes bytes) from the payload; false: refused (NAK 5)
	bool (*net_put)(uint8_t cmd, const uint8_t *p, uint8_t len, uint8_t *entry);
	uint8_t (*entry_slots)(const uint8_t *first);	// (host, air) the slots of the entry that starts with this slot
	// (air) The entry's symbols, in the mode's own memory, and their count (0: nothing goes on air). Its slot k is at
	// ring + ((first + k) & mask) * frame_bytes. They stay valid until the next call
	const uint8_t *(*to_air)(const uint8_t *ring, uint8_t first, uint8_t mask, uint16_t *n);
	bool (*usable)(void);		// (any task) optional, no side effect: the mode can run (D-STAR: memory it borrows)
	void (*session_begin)(void);	// (host) optional: a session is about to open
	// (provider) optional: a fill frame's symbols, written over the fill bytes (D-STAR: a silence frame in the
	// superframe's sequence, so a gap mid-call keeps the data sync's count)
	void (*fill_build)(uint8_t *syms);
	// Receive
	bool (*rx_call)(const void *rx);	// (host) a call is being heard: carrier detect, M17's lock
	// The screen and the debug link (host link task), all optional
	void (*net_frame)(const uint8_t *f);	// a host frame was queued
	void (*up_frame)(uint8_t cmd, const uint8_t *payload, uint8_t len);	// a frame went up to the host
	void (*session_end)(void);		// the session closed (a call heard ends)
	void (*poll)(void);			// every poll while it holds the radio
	bool (*view)(hotspot_view_t *v);	// its fields of the view; true when the call shown changed
} hotspot_air_mode_t;

// After hotspot_init() and mmdvm_init(): the board's provider (NULL: no raw modes) and the frame output to the host.
// Then each mode registers
void hotspot_air_init(const hal_air_t *air, hotspot_send_fn send);
void hotspot_air_register(const hotspot_air_mode_t *m);
// The registered modes, in order (NULL past the last)
const hotspot_air_mode_t *hotspot_air_mode_at(uint8_t i);
// The entry that owns an MMDVM data command or state, NULL for none
const hotspot_air_mode_t *hotspot_air_by_cmd(uint8_t cmd);
const hotspot_air_mode_t *hotspot_air_by_mode(uint8_t mode);
// The provider can receive and transmit the mode's profile: its bit, state and marker count only then
bool hotspot_air_available(const hotspot_air_mode_t *m);

// mmdvm.c: which mode should hold the radio (NULL: none, DMR's). Taken over, or given back once a transmission has
// ended, in hotspot_poll(); another mode first gives the radio back
void hotspot_air_want(const hotspot_air_mode_t *m);
// The mode holding the radio now (the DMR modem is stopped), NULL for none
const hotspot_air_mode_t *hotspot_air_on(void);
// Pass what is heard up to the host (false: the POCSAG state, received but not passed up)
void hotspot_air_set_uplink(bool on);
// A frame from the host for mode m (its frame_bytes after the reserved byte), queued for the air. 0 if taken, else
// the MMDVM NAK reason (MMDVM_NAK_FULL; MMDVM_NAK_WRONG_MODE when m doesn't hold the radio and can't take it now)
uint8_t hotspot_air_net_frame(const hotspot_air_mode_t *m, const uint8_t *frame, uint32_t now_ms);
// mmdvm.c: an accepted SET_CONFIG's payload for each registered mode's config hook, before air_select
void hotspot_air_config(const uint8_t *p, uint8_t len);
// A command's payload from the host for mode m: with net_slots, its entry; else 00 and frame_bytes. As
// hotspot_air_net_frame
uint8_t hotspot_air_net_cmd(const hotspot_air_mode_t *m, uint8_t cmd, const uint8_t *p, uint8_t len, uint32_t now_ms);
// SET_MODE idle: nothing new goes out, a transmission ends after the frame on air, the rest is dropped
void hotspot_air_net_idle(void);

// ---- Status for GET_STATUS ----
uint8_t hotspot_air_space(const hotspot_air_mode_t *m);	// frames the host may write for m (its free ring less the margin)
bool hotspot_air_transmitting(void);	// from the first buffered frame until the transmission has left the air
bool hotspot_air_carrier(void);		// receiving: the mode's rx_call
bool hotspot_air_rx_overflow(void);	// sticky until read: a received frame was lost (uplink queue full)
bool hotspot_air_tx_overflow(void);	// sticky until read: a host frame was refused for lack of space

// ---- For a mode's hooks ----
// (air) A frame heard, up to the host: cmd, then the flag byte, the frame (frame_bytes) and the RSSI; frame NULL: the
// command alone (an end, a loss)
void hotspot_air_up(uint8_t cmd, uint8_t flag, const uint8_t *frame, int16_t rssi_dbm);
// (air) The same for a mode whose payloads have no flag byte and differ in length (D-STAR): cmd, len bytes of data,
// and the RSSI when rssi says so
void hotspot_air_up_raw(uint8_t cmd, const uint8_t *data, uint8_t len, bool rssi, int16_t rssi_dbm);

// ---- Counters (since boot, every mode), for tests and the debug link ----
typedef struct {
	uint32_t net_frames, net_refused;	// host frames queued; refused (NAK 5)
	uint32_t tx_keyups, tx_frames;		// transmissions started; host frames sent on air
	uint32_t tx_fill;			// fill frames sent because the ring ran dry mid-transmission
	uint32_t tx_preambles;			// fill frames put ahead of a frame that needs one mid-transmission
	uint32_t rx_frames, rx_flywheel;	// frames sent up; of those, without a sync (flag byte 00)
	uint32_t rx_eot, rx_lost;		// ends and losses sent up
	uint32_t rx_dropped;			// received frames lost: the uplink queue was full
	uint32_t opens, open_fails;		// air sessions opened; refused by the provider
	uint32_t takes, gives;			// the radio taken from the DMR modem, given back
} hotspot_air_stats_t;
void hotspot_air_get_stats(hotspot_air_stats_t *s);
// For a mode's receive hooks: they count their own frames here (rx_frames, rx_flywheel, rx_eot, rx_lost)
extern hotspot_air_stats_t hotspot_air_stats;

#endif
