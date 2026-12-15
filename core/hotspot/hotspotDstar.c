// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The MMDVM hotspot's D-STAR mode, one entry of the raw air modes (see hotspotDstar.h, hotspotAir.h,
// docs/spec/hotspot-dstar.md). The receive hooks follow core/dstar's engine (dstar_engine.c): a header unit, then
// superframe units read a frame at a time.
//
// D-STAR is a registered trademark of Icom Incorporated. Crucible is not affiliated with or endorsed by Icom.
#include "config.h"
#if CONFIG_HOTSPOT_DSTAR	// the whole file
#include <string.h>
#include "hotspot/hotspotDstar.h"
#include "hotspot/mmdvm.h"
#include "dstar/dstar.h"
#include "dstar/dstar_air.h"
#include "../air/air_syms.h"

#define HDR_UNIT_SYMS	(DSTAR_HDR_PATTERN_SYMS + DSTAR_HDR_AIR_BITS)	// the header pattern and the coded header
#define SF_UNIT_SYMS	DSTAR_SYNC_EVERY				// a superframe: frame 0 ends with the data sync
#define PRE_BITS	(DSTAR_PREAMBLE_BITS - 9u)	// the preamble ahead of the header pattern (its last 9 bits)
#define TX_HEAD_SYMS	(PRE_BITS + DSTAR_HDR_PATTERN_SYMS + DSTAR_HDR_AIR_BITS)
#define TX_END_SYMS	(3u * DSTAR_END_BITS)		// the end pattern three times, as MMDVM sends it
// A lock without a header needs the data sync without error (MMDVM: the same); locked, the profile's one error
#define LATE_ERRS	0u
// The end pattern with at most this many of its 48 bits wrong ends the call (MMDVM: one of the 32 it checks)
#define END_ERRS	2u
// Superframes in a row without their data sync before the call is lost: about 150 frames, MMDVM's count
#define LOST_UNITS	7u

enum { K_HDR = 1, K_DATA, K_EOT };	// a slot's kind byte, an entry's first

_Static_assert((HOTSPOT_DSTAR_RING & (HOTSPOT_DSTAR_RING - 1)) == 0 && HOTSPOT_DSTAR_RING <= 128,
	       "the ring's free-running indexes need a power of two");
_Static_assert(HOTSPOT_DSTAR_RING * HOTSPOT_DSTAR_SLOT_BYTES <= HOTSPOT_AIR_RING_BYTES, "the ring outgrew the shared one");
_Static_assert(HOTSPOT_DSTAR_SLOT_BYTES == 1 + DSTAR_FRAME_BYTES, "a slot is the kind and a voice frame");
_Static_assert(HOTSPOT_DSTAR_HDR_SLOTS * HOTSPOT_DSTAR_SLOT_BYTES >= 1 + DSTAR_HDR_FCS_BYTES &&
	       HOTSPOT_DSTAR_HDR_SLOTS * HOTSPOT_DSTAR_SLOT_BYTES <= HOTSPOT_AIR_ENTRY_MAX, "a header entry's slots");
_Static_assert(DSTAR_HDR_FCS_BYTES + 2 <= 1 + HOTSPOT_AIR_FRAME_MAX + 2, "a header and its RSSI up to the host");
_Static_assert(DSTAR_FRAME_BITS / 4 <= HOTSPOT_AIR_FRAME_MAX, "a fill frame and the framer's piece");
_Static_assert(HOTSPOT_AIR_CALL_LEN >= DSTAR_CALL_CHARS + 1, "the screen's call signs: eight characters");

static uint16_t rx_head(const air_frame_t *f, void *ctx);
static void rx_frame(const air_frame_t *f, void *ctx);
static void rx_lost(void *ctx);

// The radio's own D-STAR profile and patterns (dstar_air.h). A unit is a superframe, read a frame at a time
// (piece_syms), as core/dstar's engine reads it
static const air_mode_t mode = {
	.name = "D-STAR MMDVM",
	.profile = DSTAR_AIR_PROFILE,
	.frame_syms = SF_UNIT_SYMS,
	.head_syms = DSTAR_FRAME_BITS,
	.lost_frames = LOST_UNITS,
	.head = rx_head,
	.rx_frame = rx_frame,
	.rx_lost = rx_lost,
};
const air_mode_t *const hotspot_dstar_air_mode = &mode;

// The lent memory (hotspotDstar.h): the receiver's header decode and the transmitter's header coding and symbols. Both
// run in the provider's task, one at a time each
typedef struct {
	int8_t soft[DSTAR_HDR_CODED];		// the header heard, as it comes in
	dstar_hdr_work_t dec;
	dstar_hdr_enc_t enc;
	uint8_t raw[DSTAR_HDR_FCS_BYTES];	// the host's header, gathered from its slots
	uint8_t air[DSTAR_HDR_AIR_BYTES];
	uint8_t frame[DSTAR_FRAME_BYTES];	// a voice frame moved in the sequence
	uint8_t syms[(TX_HEAD_SYMS + 3u) / 4u];	// what to_air hands out: a header, a frame or the end
} work_t;

// The receiver's state, in the shared layer's lent memory (the receive hooks' context): the provider's task
typedef struct {
	volatile bool lock;	// a call is being heard: its frames go up
	bool inv;		// heard inverted (the pattern's sense)
	bool hdr_unit;		// the unit being read is a header
} rx_t;
#if defined(HAL_VOCODER_LEND_BYTES)
_Static_assert(sizeof(work_t) <= HAL_VOCODER_LEND_BYTES, "the header coding no longer fits what the vocoder lends");
#endif
_Static_assert(sizeof(rx_t) <= HOTSPOT_AIR_RX_BYTES, "D-STAR's receive state outgrew the shared layer's room for it");

static hotspot_dstar_mem_fn mem_fn;
static size_t mem_len;			// what mem_fn lends, stated at register: usable() asks nothing of the vocoder
static uint8_t tx_seq;			// (provider) the next voice frame's number in the superframe on air
static work_t *wk;			// set by the host link task before a session opens
static hotspot_dstar_stats_t st;

// The last call read, either direction (host link task)
static struct {
	char src[DSTAR_CALL_CHARS + 1], dst[DSTAR_CALL_CHARS + 1];
	bool from_net;
	uint8_t serial, shown;
	bool hdr_up, late_noted;	// the RF call going up: its header went up; joined late, noted as unknown
} last_call;

static work_t *work(void)
{
	size_t len = 0;
	void *p = (mem_fn != NULL) ? mem_fn(&len) : NULL;

	return (p != NULL && len >= sizeof(work_t)) ? p : NULL;
}

size_t hotspot_dstar_mem_bytes(void)
{
	return sizeof(work_t);
}

// ---- Receive (provider's task) ----

static bool is_hdr(uint8_t id) { return id == DSTAR_SID_HDR || id == DSTAR_SID_HDR_INV; }
static bool is_data(uint8_t id) { return id == DSTAR_SID_DATA || id == DSTAR_SID_DATA_INV; }

// A unit's start: a header, a superframe of the call in hand, or (searching) a superframe whose data sync is clean
static uint16_t rx_head(const air_frame_t *f, void *ctx)
{
	rx_t *m = ctx;
	bool sync = (f->flags & AIR_FRAME_NO_SYNC) == 0;

	m->hdr_unit = false;
	if (sync && is_hdr(f->sync_id)) {
		m->inv = DSTAR_SID_INVERTED(f->sync_id);
		m->hdr_unit = true;
		return HDR_UNIT_SYMS;
	}
	if (sync && is_data(f->sync_id)) {
		if (!m->lock) {
			if (f->sync_errs > LATE_ERRS) {
				return 0;
			}
			m->lock = true;		// late entry: no header, frames from this one
			st.late++;
		}
		m->inv = DSTAR_SID_INVERTED(f->sync_id);
		return SF_UNIT_SYMS;
	}
	return m->lock ? SF_UNIT_SYMS : 0;	// frame 0's sync missed: the call goes on
}

// A header piece: its coded bits as soft values, in the sense sent (hard symbols: the session has no soft buffer)
static void hdr_piece(rx_t *m, const air_frame_t *f)
{
	for (uint16_t i = 0; i < f->nsyms; i++) {
		uint16_t at = (uint16_t)(f->offset + i);
		int v;

		if (at < DSTAR_HDR_PATTERN_SYMS || at >= HDR_UNIT_SYMS) {
			continue;
		}
		if (f->soft != NULL) {
			v = f->soft[i];
		} else {
			v = (air_sym_get(f->hard, i) & 2u) ? -AIR_SOFT_OUTER : AIR_SOFT_OUTER;
		}
		if (m->inv) {
			v = -v;
		}
		wk->soft[at - DSTAR_HDR_PATTERN_SYMS] = (int8_t)(v < -127 ? -127 : v > 127 ? 127 : v);
	}
}

// The whole header: up as its 41 bytes when the FCS holds (as MMDVM), the call locked; else nothing, and the next
// data sync can still find the call
static void hdr_done(rx_t *m, int16_t rssi_dbm)
{
	dstar_header_t h;
	int fixed = dstar_header_decode(wk->soft, &wk->dec, &h);

	if (fixed < 0) {
		st.hdr_bad++;
		return;
	}
	st.hdr_ok++;
	st.hdr_fixed += (uint32_t)fixed;
	m->lock = true;
	hotspot_air_up_raw(MMDVM_DSTAR_HEADER, wk->dec.raw, DSTAR_HDR_FCS_BYTES, true, rssi_dbm);
}

static void rx_frame(const air_frame_t *f, void *ctx)
{
	rx_t *m = ctx;
	uint8_t frame[DSTAR_FRAME_BYTES];

	if (wk == NULL) {
		return;
	}
	if (m->hdr_unit) {
		hdr_piece(m, f);
		if (f->offset + f->nsyms == HDR_UNIT_SYMS) {
			hdr_done(m, f->rssi_dbm);
		}
		return;
	}
	if (!m->lock || f->nsyms != DSTAR_FRAME_BITS) {
		return;
	}
	memset(frame, 0, sizeof(frame));
	for (uint16_t i = 0; i < DSTAR_FRAME_BITS; i++) {
		bool one = (air_sym_get(f->hard, i) & 2u) == 0;

		if (one != m->inv) {
			frame[i >> 3] |= (uint8_t)(1u << (i & 7u));
		}
	}
	if (dstar_end_errs(frame) <= END_ERRS) {
		m->lock = false;	// the rest of the unit is not ours
		st.eot_rx++;
		hotspot_air_stats.rx_eot++;
		hotspot_air_up(MMDVM_DSTAR_EOT, 0, NULL, 0);
		return;
	}
	bool head = f->offset == 0;
	bool sync = head && (f->flags & AIR_FRAME_NO_SYNC) == 0 && is_data(f->sync_id);

	if (sync) {
		// Frame 0: its slow data is the data sync, sent as the pattern itself (MMDVM), whatever bits were heard
		frame[9] = 0x55;
		frame[10] = 0x2D;
		frame[11] = 0x16;
	} else if (head) {
		hotspot_air_stats.rx_flywheel++;
	}
	hotspot_air_stats.rx_frames++;
	// The RSSI with frame 0 only, as MMDVM: a host reads it at each superframe
	hotspot_air_up_raw(MMDVM_DSTAR_DATA, frame, DSTAR_FRAME_BYTES, sync, f->rssi_dbm);
}

static void rx_lost(void *ctx)
{
	rx_t *m = ctx;

	if (m->lock) {
		m->lock = false;
		hotspot_air_stats.rx_lost++;
		hotspot_air_up(MMDVM_DSTAR_LOST, 0, NULL, 0);
	}
}

// ---- Transmit ----

// The slots a host command takes: 0 for a wrong length (NAK 4)
static uint8_t net_slots(uint8_t cmd, uint8_t len)
{
	switch (cmd) {
	case MMDVM_DSTAR_HEADER:
		return len == DSTAR_HDR_FCS_BYTES ? HOTSPOT_DSTAR_HDR_SLOTS : 0;
	case MMDVM_DSTAR_DATA:
		return len == DSTAR_FRAME_BYTES ? 1 : 0;
	case MMDVM_DSTAR_EOT:
		return len == 0 ? 1 : 0;
	default:
		return 0;
	}
}

// A call sign field as text: trailing spaces cut, anything not printable as '?'
static void cs_text(char *out, const uint8_t *field)
{
	uint8_t n = DSTAR_CALL_CHARS;

	while (n > 0 && field[n - 1] == ' ') {
		n--;
	}
	for (uint8_t i = 0; i < n; i++) {
		out[i] = (field[i] >= 0x20 && field[i] < 0x7F) ? (char)field[i] : '?';
	}
	out[n] = '\0';
}

// The screen's last call from a header's 41 bytes (FCS checked: a CRC over 39 bytes, no FEC)
static void note_call(const uint8_t *raw, bool from_net)
{
	dstar_header_t h;

	if (!dstar_header_unpack(raw, &h)) {
		return;
	}
	cs_text(last_call.src, h.my);
	cs_text(last_call.dst, h.ur);
	last_call.from_net = from_net;
	last_call.serial++;
}

// The entry: the kind, then the payload as written (a header's 41 bytes across its four slots). The header is coded
// when it goes out, not here: answering the host runs no FEC
static bool net_put(uint8_t cmd, const uint8_t *p, uint8_t len, uint8_t *e)
{
	memset(e, 0, (size_t)net_slots(cmd, len) * HOTSPOT_DSTAR_SLOT_BYTES);
	e[0] = cmd == MMDVM_DSTAR_HEADER ? K_HDR : cmd == MMDVM_DSTAR_DATA ? K_DATA : K_EOT;
	memcpy(e + 1, p, len);
	return true;
}

// An entry the ring took: a header is the screen's network call (one refused leaves the screen as it was)
static void net_frame(const uint8_t *e)
{
	if (e[0] == K_HDR) {
		note_call(e + 1, true);
	}
}

static uint8_t entry_slots(const uint8_t *first)
{
	return first[0] == K_HDR ? HOTSPOT_DSTAR_HDR_SLOTS : 1;
}

static bool is_end(const uint8_t *f)
{
	return f[0] == K_EOT;
}

static uint16_t put_bits(uint16_t at, const uint8_t *b, uint16_t nbits)
{
	for (uint16_t i = 0; i < nbits; i++) {
		air_sym_put(wk->syms, at++, ((b[i >> 3] >> (i & 7u)) & 1u) ? 1u : 3u);	// 1: +3 (01), 0: -3 (11)
	}
	return at;
}

static bool has_sync(const uint8_t *f)
{
	return f[9] == 0x55 && f[10] == 0x2D && f[11] == 0x16;
}

// A voice frame as it goes out, at tx_seq in the superframe on air: the data sync at frame 0 and nowhere else, whatever
// the host's frame carried. The host numbers its own frames; after a gap filled with silence (fill_build), its data
// sync would land off the count, and receivers flywheel on the count. The slow data of a frame moved this way is lost
static const uint8_t *frame_in_seq(const uint8_t *f)
{
	static const uint8_t filler[DSTAR_SLOW_BYTES] = { 0x66, 0x66, 0x66 };	// slow data's "nothing"

	if ((tx_seq == 0) != has_sync(f)) {
		dstar_frame_encode(wk->frame, f, filler, tx_seq);
		st.tx_resync++;
		f = wk->frame;
	}
	tx_seq = (uint8_t)((tx_seq + 1u) % DSTAR_FRAMES);
	return f;
}

// A gap mid-call: a frame of silence in the sequence, so the data sync stays every 21 frames
static void fill_build(uint8_t *syms)
{
	uint8_t f[DSTAR_FRAME_BYTES];

	if (wk == NULL) {
		return;		// the 1010 already written
	}
	dstar_frame_encode(f, dstar_silence, (const uint8_t[DSTAR_SLOW_BYTES]){ 0x66, 0x66, 0x66 }, tx_seq);
	tx_seq = (uint8_t)((tx_seq + 1u) % DSTAR_FRAMES);
	for (uint16_t i = 0; i < DSTAR_FRAME_BITS; i++) {
		air_sym_put(syms, i, ((f[i >> 3] >> (i & 7u)) & 1u) ? 1u : 3u);
	}
	st.tx_silence++;
}

// An entry's symbols. A header: the preamble's 1010 up to its last 9 bits, the header pattern (those 9 bits and the
// frame sync, as the profile's), the coded header; a frame: its 96 bits; the end: the end pattern three times
static const uint8_t *to_air(const uint8_t *ring, uint8_t first, uint8_t mask, uint16_t *n)
{
	const uint8_t *s0 = ring + (size_t)(first & mask) * HOTSPOT_DSTAR_SLOT_BYTES;
	uint16_t at = 0;

	*n = 0;
	if (wk == NULL) {
		return NULL;
	}
	if (s0[0] == K_HDR) {
		for (uint8_t i = 0; i < DSTAR_HDR_FCS_BYTES; i++) {
			uint8_t k = (uint8_t)((1u + i) / HOTSPOT_DSTAR_SLOT_BYTES);

			wk->raw[i] = ring[(size_t)((first + k) & mask) * HOTSPOT_DSTAR_SLOT_BYTES + (1u + i) % HOTSPOT_DSTAR_SLOT_BYTES];
		}
		dstar_header_encode_raw(wk->raw, wk->air, &wk->enc);
		st.hdr_tx++;
		tx_seq = 0;
		for (uint16_t i = 0; i < PRE_BITS; i++) {
			air_sym_put(wk->syms, at++, (i & 1u) ? 3u : 1u);	// 1010...: a 1 after the lead-in's last 0
		}
		for (uint16_t i = 0; i < DSTAR_HDR_PATTERN_SYMS; i++) {
			air_sym_put(wk->syms, at++, air_sym_get(mode.profile.sync[DSTAR_SID_HDR].syms, i));
		}
		at = put_bits(at, wk->air, DSTAR_HDR_AIR_BITS);
	} else if (s0[0] == K_DATA) {
		at = put_bits(at, frame_in_seq(s0 + 1), DSTAR_FRAME_BITS);
	} else {
		for (uint8_t r = 0; r < 3; r++) {
			at = put_bits(at, dstar_end_pattern, DSTAR_END_BITS);
		}
	}
	*n = at;
	return wk->syms;
}

// ---- The entry's hooks (host link task) ----

// Any task, any mode (the status, the debug link): no call to the vocoder, whose lend() drops its state
static bool usable(void)
{
	return mem_fn != NULL && mem_len >= sizeof(work_t);
}

// The DMR stack is stopped: the memory is free to take
static void session_begin(void)
{
	wk = work();
	tx_seq = 0;
}

// The provider's task no longer runs the session's hooks: the memory goes back to the vocoder, the call heard with it
static void session_end(void)
{
	wk = NULL;
	last_call.hdr_up = last_call.late_noted = false;
}

static void up_frame(uint8_t cmd, const uint8_t *payload, uint8_t len)
{
	if ((cmd == MMDVM_DSTAR_HEADER) && (len >= DSTAR_HDR_FCS_BYTES)) {
		note_call(payload, false);
		last_call.hdr_up = true;
	} else if (cmd == MMDVM_DSTAR_DATA && !last_call.hdr_up && !last_call.late_noted) {
		// Joined late: its call signs are only in the slow data, not decoded here. Shown as unknown rather than
		// leave the caller before on the screen
		last_call.src[0] = '?';
		last_call.src[1] = '\0';
		last_call.dst[0] = '\0';
		last_call.from_net = false;
		last_call.serial++;
		last_call.late_noted = true;
	} else if (cmd == MMDVM_DSTAR_EOT || cmd == MMDVM_DSTAR_LOST) {
		last_call.hdr_up = last_call.late_noted = false;
	}
}

static bool view(hotspot_view_t *v)
{
	if (last_call.shown == last_call.serial) {
		return false;
	}
	last_call.shown = last_call.serial;
	v->air_call = true;
	v->air_from_net = last_call.from_net;
	v->air_group = false;
	v->air_code_name = NULL;	// D-STAR's header carries no access code
	v->air_code = 0;
	strncpy(v->air_src, last_call.src, HOTSPOT_AIR_CALL_LEN - 1);
	v->air_src[HOTSPOT_AIR_CALL_LEN - 1] = '\0';
	strncpy(v->air_dst, last_call.dst, HOTSPOT_AIR_CALL_LEN - 1);
	v->air_dst[HOTSPOT_AIR_CALL_LEN - 1] = '\0';
	return true;
}

static bool rx_call(const void *rx)
{
	return ((const rx_t *)rx)->lock;
}

const hotspot_air_mode_t hotspot_dstar = {
	.name = "D-STAR",
	.air = &mode,
	.mode = MMDVM_MODE_DSTAR,
	.mode_bit = MMDVM_MODE_BIT_DSTAR,
	.cmds = { MMDVM_DSTAR_HEADER, MMDVM_DSTAR_DATA, MMDVM_DSTAR_EOT },
	.cmd_lost = MMDVM_DSTAR_LOST,
	.frame_bytes = HOTSPOT_DSTAR_SLOT_BYTES,
	.status_at = 3,			// frame offset 6, inside the base status: the SFR keeps its bytes (hotspot-air.md 3)
	.marker = NULL,			// MMDVMHost uses D-Star on any modem that takes the mode bit
	.fill = 0x77,			// the preamble's 1010 (1: 01, 0: 11), ending on a 0
	.lead_in_ms = HOTSPOT_DSTAR_LEAD_MS,
	.ring = HOTSPOT_DSTAR_RING,
	.prebuffer = HOTSPOT_DSTAR_PREBUFFER,
	.prebuffer_ms = HOTSPOT_DSTAR_PREBUFFER_MS,
	.hang_frames = HOTSPOT_DSTAR_HANG_FRAMES,
	.is_end = is_end,
	.piece_syms = DSTAR_FRAME_BITS,
	.net_slots = net_slots,
	.net_put = net_put,
	.entry_slots = entry_slots,
	.to_air = to_air,
	.usable = usable,
	.session_begin = session_begin,
	.session_end = session_end,
	.net_frame = net_frame,
	.fill_build = fill_build,
	.rx_call = rx_call,
	.up_frame = up_frame,
	.view = view,
};

void hotspot_dstar_register(hotspot_dstar_mem_fn mem, size_t len)
{
	mem_fn = mem;
	mem_len = len;
	wk = NULL;
	memset(&st, 0, sizeof(st));
	memset(&last_call, 0, sizeof(last_call));
	hotspot_air_register(&hotspot_dstar);
}

void hotspot_dstar_init(const hal_air_t *a, hotspot_send_fn send, hotspot_dstar_mem_fn mem, size_t len)
{
	hotspot_air_init(a, send);
	hotspot_dstar_register(mem, len);
}

void hotspot_dstar_get_stats(hotspot_dstar_stats_t *s)
{
	*s = st;
}

#endif	// CONFIG_HOTSPOT_DSTAR
