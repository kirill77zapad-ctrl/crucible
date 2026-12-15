// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 Henri Lavikainen OH6HL
// Copyright (c) 2026 David Behnke
// The MMDVM hotspot's raw air modes, the part they share (see hotspotAir.h, docs/spec/hotspot-air.md). From the
// M17 mode of Henri Lavikainen OH6HL's fork (hotspotM17.c), made generic over hotspot_air_mode_t
#include "config.h"
#if CONFIG_HOTSPOT_AIR	// the whole file
#include <string.h>
#include "hotspot/hotspotAir.h"
#include "hotspot/mmdvm.h"

// Received frames waiting for the host link task, which polls every 5 ms: 160 ms of M17; with YSF's longer frames
// built in, three (300 ms of YSF, 120 ms of M17), so the lent memory still holds it all
#if CONFIG_HOTSPOT_YSF
#define UPQ		3
#else
#define UPQ		4
#endif
#define OPEN_RETRY_MS	200	// the provider refused a session: asked again this often
#define UP_PAYLOAD	(1 + HOTSPOT_AIR_FRAME_MAX + 2)	// sync flag, the frame, the RSSI

typedef struct {
	uint8_t cmd;			// the mode's MMDVM command
	uint8_t len;			// payload bytes
	uint8_t payload[UP_PAYLOAD];
} up_t;

// Everything that is the mode's only while it holds the radio: in the simplex engine's data list memory
// (hotspot_dmr_release)
typedef struct {
	air_session_t s;
	union {
		uint64_t align;
		uint8_t b[HOTSPOT_AIR_RX_BYTES];
	} rx;							// the mode's receive state
	uint8_t frame[HOTSPOT_AIR_FRAME_MAX];			// the framer's frame buffer (hard decisions only)
	uint8_t ring[HOTSPOT_AIR_RING_BYTES];			// host frames for the air, mode->ring slots
	up_t up[UPQ];						// received frames for the host
	volatile uint8_t ring_in, ring_out;			// free running: host link task / the feed
	volatile uint8_t up_in, up_out;				// free running: provider's task / host link task
	// Transmit: the owner's task while priming, then the provider's
	uint8_t tx[HOTSPOT_AIR_FRAME_MAX];
	const uint8_t *txp;		// the symbols going out: tx, or a mode's own (to_air)
	uint16_t tx_pos;		// next symbol of tx; tx_len: the next frame is due
	uint16_t tx_len;		// symbols in tx: a frame's, or the key-up sequence's
	uint8_t idle_run;		// fill frames in a row because the ring was empty
	bool prev_fill, prev_end;	// the frame queued last was fill, an end frame
	volatile bool flush;		// drop the ring and end at the next frame boundary
} mem_t;
_Static_assert(sizeof(mem_t) <= HOTSPOT_DMR_LEND_BYTES, "the raw air modes no longer fit the simplex engine's data list");

static const hal_air_t *air;
static hotspot_send_fn send_up;
static const hotspot_air_mode_t *modes[HOTSPOT_AIR_MODES];
static uint8_t nmodes;
static const hotspot_air_mode_t *cur;	// the mode mem is set up for, while it holds the radio
static const hotspot_air_mode_t *want;
static mem_t *mem;
static bool open;
static volatile bool uplink_on = true;
static volatile bool rx_overflow;
static bool tx_overflow;
static uint32_t first_ms;		// the first frame of a transmission to come was queued
static uint32_t open_ms, now_cache;
static bool open_tried;
hotspot_air_stats_t hotspot_air_stats;
#define stats	hotspot_air_stats

static uint8_t ring_count(const mem_t *m)
{
	return (uint8_t)(m->ring_in - m->ring_out);
}

static uint8_t *slot(mem_t *m, uint8_t i)
{
	return m->ring + (size_t)(i & (cur->ring - 1u)) * cur->frame_bytes;
}

static uint16_t frame_syms(void)
{
	return cur->piece_syms != 0 ? cur->piece_syms : cur->air->frame_syms;
}

static uint8_t entry_slots(const uint8_t *first)
{
	return cur->entry_slots != NULL ? cur->entry_slots(first) : 1u;
}

// mem is valid only while hotspot.c says the radio is held: hotspot_stop gives it back behind our back
static mem_t *held(void)
{
	if (!hotspot_dmr_held()) {
		cur = NULL;
		open = false;
		mem = NULL;
	}
	return cur != NULL ? mem : NULL;
}

// ---- Receive (provider's task) ----

// An entry for the host: cmd, the flag byte (flag >= 0), len bytes of data and the RSSI when rssi says so
static void up(uint8_t cmd, int16_t flag, const uint8_t *data, uint8_t len, bool rssi, int16_t rssi_dbm)
{
	mem_t *m = mem;
	uint8_t raw;

	if (!uplink_on || m == NULL || cur == NULL) {
		return;
	}
	uint8_t in = m->up_in;

	if ((uint8_t)(in - m->up_out) >= UPQ) {
		rx_overflow = true;
		stats.rx_dropped++;
		return;
	}
	up_t *u = &m->up[in % UPQ];

	u->cmd = cmd;
	u->len = 0;
	if (data != NULL) {
		if (flag >= 0) {
			u->payload[u->len++] = (uint8_t)flag;
		}
		memcpy(u->payload + u->len, data, len);
		u->len = (uint8_t)(u->len + len);
		if (rssi && hotspot_rssi_byte(rssi_dbm, &raw)) {
			u->payload[u->len++] = 0;	// the RSSI after the frame, big endian (as after a DMR burst)
			u->payload[u->len++] = raw;
		}
	}
	__sync_synchronize();	// the entry is complete before the index says so
	m->up_in = (uint8_t)(in + 1);
}

void hotspot_air_up(uint8_t cmd, uint8_t flag, const uint8_t *frame, int16_t rssi_dbm)
{
	up(cmd, flag, frame, cur != NULL ? cur->frame_bytes : 0, true, rssi_dbm);
}

void hotspot_air_up_raw(uint8_t cmd, const uint8_t *data, uint8_t len, bool rssi, int16_t rssi_dbm)
{
	if (len <= UP_PAYLOAD - 2) {
		up(cmd, -1, data, len, rssi, rssi_dbm);
	}
}

// ---- Transmit ----

static void fill_frame(mem_t *m)
{
	memset(m->tx, cur->fill, (frame_syms() + 3u) / 4u);
	if (cur->fill_build != NULL) {
		cur->fill_build(m->tx);
	}
	m->txp = m->tx;
	m->prev_fill = true;
}

// The provider's queue has room (air_session.h): the host's frames as they are, back to back. Two things are the
// radio's own: a fill frame ahead of a frame that needs one and doesn't follow one (M17: a call behind another without
// unkeying; receivers find an LSF behind the preamble), and, with the ring empty mid-transmission, fill frames for as
// long as the air can spare, up to hang_frames, before the transmission ends (a late network frame doesn't unkey it).
// An end frame with nothing behind it ends the transmission at once
static void tx_fill(void *ctx)
{
	mem_t *m = ctx;
	const hotspot_air_mode_t *md = cur;
	uint16_t fs = frame_syms();
	uint16_t len = m->tx_len;
	uint16_t lead = air_session_tx_lead(&m->s);	// in the provider's symbols: NXDN48 is rate-doubled on some

	for (;;) {
		if (m->tx_pos >= len) {
			if (m->flush) {
				m->ring_out = m->ring_in;
				m->flush = false;
				air_session_tx_finish(&m->s);
				return;
			}
			uint16_t next = fs;	// symbols of what goes out next

			if (ring_count(m) > 0) {
				const uint8_t *f = slot(m, m->ring_out);

				if ((md->needs_fill != NULL) && md->needs_fill(f) && !m->prev_fill) {
					fill_frame(m);
					stats.tx_preambles++;
				} else {
					uint8_t k = entry_slots(f);
					bool is_fill = (md->is_fill != NULL) && md->is_fill(f);
					bool is_end = (md->is_end != NULL) && md->is_end(f);

					if (md->to_air != NULL) {
						m->txp = md->to_air(m->ring, m->ring_out, (uint8_t)(md->ring - 1u), &next);
					} else {
						memcpy(m->tx, f, md->frame_bytes);
						m->txp = m->tx;
					}
					__sync_synchronize();	// read before the slots are the host's again
					m->ring_out = (uint8_t)(m->ring_out + k);
					m->prev_fill = is_fill;
					m->prev_end = is_end;
					m->idle_run = 0;
					stats.tx_frames++;
				}
			} else if (m->prev_end) {
				air_session_tx_finish(&m->s);
				return;
			} else if (air_session_tx_state(&m->s) == AIR_TX_PRIMING || air_session_tx_queued(&m->s) >= lead) {
				return;		// the next frame may still come in time
			} else if (m->idle_run >= md->hang_frames) {
				air_session_tx_finish(&m->s);
				return;
			} else {
				fill_frame(m);
				m->idle_run++;
				stats.tx_fill++;
			}
			m->tx_pos = 0;
			m->tx_len = len = next;
		}
		uint16_t n = air_session_tx_space(&m->s);

		if (n == 0) {
			return;
		}
		if (n > len - m->tx_pos) {
			n = (uint16_t)(len - m->tx_pos);
		}
		if (!air_session_tx(&m->s, m->txp, m->tx_pos, n)) {
			return;
		}
		m->tx_pos = (uint16_t)(m->tx_pos + n);
	}
}

static const air_session_ops_t session_ops = { .tx_fill = tx_fill, .tx_done = NULL };

static bool ring_has_end(mem_t *m)
{
	if (cur->is_end == NULL) {
		return false;
	}
	for (uint8_t i = m->ring_out; i != m->ring_in; i = (uint8_t)(i + entry_slots(slot(m, i)))) {
		if (cur->is_end(slot(m, i))) {
			return true;
		}
	}
	return false;
}

// Owner's task, every poll: the end of a transmission, the start of the next. A transmission keys up once enough is
// buffered to ride out the network's jitter: prebuffer frames, its end frame, or prebuffer_ms
static void tx_service(mem_t *m, uint32_t now_ms)
{
	air_tx_state_t st = air_session_tx_state(&m->s);

	if (st == AIR_TX_DONE) {
		air_session_tx_clear(&m->s);	// the radio core keeps the hotspot's keying armed: nothing to switch off
		st = AIR_TX_IDLE;
		first_ms = now_ms;		// frames already behind it wait their prebuffer again
	}
	if (st != AIR_TX_IDLE) {
		return;
	}
	if (m->flush) {
		m->ring_out = m->ring_in;	// nothing feeds from the ring now
		m->flush = false;
	}
	if (hotspot_guard_cooling()) {
		return;			// the transmit guard's cool-down (hotspot.h): no key-up until it ends
	}
	uint8_t n = ring_count(m);

	if (n == 0 || ((n < cur->prebuffer) && !ring_has_end(m) && ((now_ms - first_ms) < cur->prebuffer_ms))) {
		return;
	}
	m->tx_pos = m->tx_len = frame_syms();
	m->txp = m->tx;
	if (cur->key_up_syms > 0) {
		memcpy(m->tx, cur->key_up, (cur->key_up_syms + 3u) / 4u);	// after the lead-in, ahead of the first frame
		m->tx_pos = 0;
		m->tx_len = cur->key_up_syms;
	}
	m->idle_run = 0;
	m->prev_fill = true;		// the key-up fill
	m->prev_end = false;
	m->flush = false;
	air_session_tx_lead_in(&m->s, cur->fill, cur->lead_in_ms);
	if (!air_session_tx_prime(&m->s)) {
		if (air_session_tx_state(&m->s) == AIR_TX_IDLE) {
			m->ring_out = m->ring_in;	// the provider can't transmit this profile: nothing will go out
		} else {
			air_session_tx_abort(&m->s);	// AIR_TX_DONE follows
		}
		return;
	}
	stats.tx_keyups++;
	air_session_tx_go(&m->s);	// (false: AIR_TX_DONE already, cleared on the next poll)
}

// ---- Holding the radio ----

static mem_t *take(void)
{
	mem_t *m = held();

	if (m != NULL) {
		return m;
	}
	if (want == NULL || air == NULL) {
		return NULL;
	}
	void *p = hotspot_dmr_release();

	if (p == NULL) {
		return NULL;
	}
	mem = p;
	memset(mem, 0, sizeof(*mem));
	cur = want;
	open = false;
	open_tried = false;
	stats.takes++;
	return mem;
}

static void session_open(mem_t *m, uint32_t now_ms)
{
	if (open || (open_tried && ((now_ms - open_ms) < OPEN_RETRY_MS))) {
		return;
	}
	memset(&m->rx, 0, sizeof(m->rx));
	m->up_in = m->up_out = 0;
	if (cur->session_begin != NULL) {
		cur->session_begin();
	}
	if (air_session_open(&m->s, air, (cur->air_now != NULL) ? cur->air_now() : cur->air, m->rx.b, m->frame, NULL, frame_syms(), &session_ops, m)) {
		open = true;
		open_tried = false;
		stats.opens++;
	} else {
		open_tried = true;
		open_ms = now_ms;
		stats.open_fails++;
	}
}

// The session closes; a call being heard ends for the host here (cmd_lost), and nothing heard before goes up after
static void session_close(mem_t *m)
{
	if (!open) {
		return;
	}
	bool call = (cur->rx_call != NULL) && cur->rx_call(m->rx.b);

	air_session_close(&m->s);
	open = false;
	m->up_out = m->up_in;
	if (cur->session_end != NULL) {
		cur->session_end();
	}
	if (call && uplink_on) {
		send_up(cur->cmd_lost, NULL, 0);
		stats.rx_lost++;
	}
	memset(&m->rx, 0, sizeof(m->rx));
}

static void up_drain(mem_t *m)
{
	while (m->up_out != m->up_in) {
		__sync_synchronize();
		const up_t *u = &m->up[m->up_out % UPQ];

		send_up(u->cmd, u->payload, u->len);
		if (cur->up_frame != NULL) {
			cur->up_frame(u->cmd, u->payload, u->len);
		}
		m->up_out = (uint8_t)(m->up_out + 1);
	}
}

// Back to DMR (or to the next mode) once nothing is left to send
static void give(mem_t *m, uint32_t now_ms)
{
	if (open && (ring_count(m) > 0 || air_session_tx_state(&m->s) != AIR_TX_IDLE)) {
		m->flush = true;	// SET_MODE idle has come: what is on air ends after its frame
		tx_service(m, now_ms);
		return;
	}
	session_close(m);
	hotspot_dmr_resume();
	if (!hotspot_dmr_held()) {
		cur = NULL;
		mem = NULL;
		stats.gives++;
	}
}

static void poll(uint32_t now_ms)
{
	mem_t *m = held();

	now_cache = now_ms;
	if (m != NULL && open) {
		up_drain(m);
	}
	if (m != NULL && cur->poll != NULL) {
		cur->poll();
	}
	if (want == NULL || !hotspot_running() || (m != NULL && cur != want)) {
		if (m != NULL) {
			give(m, now_ms);
		}
		return;
	}
	m = take();
	if (m == NULL) {
		return;		// DMR still sending: asked again on the next poll
	}
	session_open(m, now_ms);
	if (open) {
		tx_service(m, now_ms);
	}
}

// ---- hotspot.c's other mode ----

static bool alt_active(void)
{
	return held() != NULL;
}

static void alt_event(uint8_t kind, const dmr_burst_t *burst, uint32_t now_ms)
{
	(void)kind;
	(void)burst;
	(void)now_ms;		// the DMR modem is stopped: what it queued before is dropped
}

static uint8_t alt_net_frame(uint8_t command, uint8_t control, const uint8_t *frame, uint32_t now_ms)
{
	(void)command;
	(void)control;
	(void)frame;
	(void)now_ms;
	return MMDVM_NAK_WRONG_MODE;	// DMR frames while a raw mode holds the radio
}

// The screen's view while a mode holds the radio: receiving is its receiver locked to a call, not the DMR side's
// carrier; the mode fills in its last call
static bool alt_view(hotspot_view_t *v)
{
	if (held() == NULL) {
		return false;
	}
	v->air_name = cur->name;
	v->receiving = !v->transmitting && hotspot_air_carrier();
	return (cur->view != NULL) && cur->view(v);
}

static void alt_stopped(void)
{
	mem_t *m = held();

	if (m == NULL) {
		return;
	}
	session_close(m);
	m->ring_out = m->ring_in;
	m->flush = false;
}

static const hotspot_alt_t alt = {
	.active = alt_active, .poll = poll, .event = alt_event, .net_frame = alt_net_frame,
	.net_abort = hotspot_air_net_idle, .transmitting = hotspot_air_transmitting, .stopped = alt_stopped,
	.view = alt_view,
};

// ---- Public ----

void hotspot_air_init(const hal_air_t *a, hotspot_send_fn send)
{
	air = a;
	send_up = send;
	nmodes = 0;
	mem = NULL;
	cur = NULL;
	want = NULL;
	open = false;
	uplink_on = true;
	rx_overflow = false;
	tx_overflow = false;
	memset(&stats, 0, sizeof(stats));
	hotspot_set_alt_air(&alt);
}

void hotspot_air_register(const hotspot_air_mode_t *m)
{
	if (nmodes < HOTSPOT_AIR_MODES) {
		modes[nmodes++] = m;
	}
}

const hotspot_air_mode_t *hotspot_air_mode_at(uint8_t i)
{
	return i < nmodes ? modes[i] : NULL;
}

const hotspot_air_mode_t *hotspot_air_by_cmd(uint8_t cmd)
{
	for (uint8_t i = 0; i < nmodes; i++) {
		for (uint8_t k = 0; k < sizeof(modes[i]->cmds); k++) {
			if ((modes[i]->cmds[k] != 0) && (modes[i]->cmds[k] == cmd)) {
				return modes[i];
			}
		}
	}
	return NULL;
}

const hotspot_air_mode_t *hotspot_air_by_mode(uint8_t mode)
{
	for (uint8_t i = 0; i < nmodes; i++) {
		if (modes[i]->mode == mode) {
			return modes[i];
		}
	}
	return NULL;
}

bool hotspot_air_available(const hotspot_air_mode_t *m)
{
	uint32_t f = (m != NULL && air != NULL) ? air_session_fit(air, m->air) : 0;

	return (f & AIR_FIT_RX) && (f & AIR_FIT_TX) && (m->usable == NULL || m->usable());
}

void hotspot_air_want(const hotspot_air_mode_t *m)
{
	want = hotspot_air_available(m) ? m : NULL;
	if (want != NULL && hotspot_running() && held() == NULL) {
		mem_t *p = take();	// at once: the host's first frame follows within 10 ms

		if (p != NULL) {
			session_open(p, now_cache);
		}
	}
}

const hotspot_air_mode_t *hotspot_air_on(void)
{
	return held() != NULL ? cur : NULL;
}

void hotspot_air_set_uplink(bool on)
{
	uplink_on = on;
}

// An entry of k slots (frame from the host, or the mode's net_put) into the ring. 0 if taken, else the NAK reason
static uint8_t net_entry(const hotspot_air_mode_t *md, uint8_t cmd, const uint8_t *p, uint8_t len, uint32_t now_ms)
{
	if (hotspot_guard_cooling()) {
		return MMDVM_NAK_WRONG_MODE;	// the transmit guard's cool-down, as for DMR frames (hotspot.h)
	}
	mem_t *m = take();

	now_cache = now_ms;
	if (m == NULL || cur != md) {
		return MMDVM_NAK_WRONG_MODE;
	}
	uint8_t k = (md->net_slots != NULL) ? md->net_slots(cmd, len) : 1u;
	uint8_t e[HOTSPOT_AIR_ENTRY_MAX];
	const uint8_t *src = p;

	if (k == 0 || ((md->net_put != NULL) && ((size_t)k * md->frame_bytes > sizeof(e)))) {
		return MMDVM_NAK_INVALID;
	}
	if (ring_count(m) + k > md->ring) {
		tx_overflow = true;
		stats.net_refused++;
		return MMDVM_NAK_FULL;
	}
	if (md->net_put != NULL) {
		if (!md->net_put(cmd, p, len, e)) {
			stats.net_refused++;
			return MMDVM_NAK_FULL;
		}
		src = e;
	}
	if (entry_slots(src) != k) {
		return MMDVM_NAK_INVALID;	// the mode's two counts disagree: the ring's indexes would part
	}
	if (ring_count(m) == 0 && (!open || air_session_tx_state(&m->s) == AIR_TX_IDLE)) {
		first_ms = now_ms;
	}
	for (uint8_t i = 0; i < k; i++) {
		memcpy(slot(m, (uint8_t)(m->ring_in + i)), src + (size_t)i * md->frame_bytes, md->frame_bytes);
	}
	__sync_synchronize();	// the entry is in before the index says so
	m->ring_in = (uint8_t)(m->ring_in + k);
	stats.net_frames++;
	if (md->net_frame != NULL) {
		md->net_frame(src);
	}
	return 0;
}

uint8_t hotspot_air_net_frame(const hotspot_air_mode_t *md, const uint8_t *frame, uint32_t now_ms)
{
	return net_entry(md, 0, frame, md->frame_bytes, now_ms);
}

uint8_t hotspot_air_net_cmd(const hotspot_air_mode_t *md, uint8_t cmd, const uint8_t *p, uint8_t len, uint32_t now_ms)
{
	if (md->net_slots == NULL) {
		return len == 1u + md->frame_bytes ? net_entry(md, cmd, p + 1, md->frame_bytes, now_ms) : MMDVM_NAK_INVALID;
	}
	return net_entry(md, cmd, p, len, now_ms);
}

void hotspot_air_config(const uint8_t *p, uint8_t len)
{
	for (uint8_t i = 0; i < nmodes; i++) {
		if (modes[i]->config != NULL) {
			modes[i]->config(p, len);
		}
	}
}

void hotspot_air_net_idle(void)
{
	mem_t *m = held();

	if (m == NULL) {
		return;
	}
	if (!open || air_session_tx_state(&m->s) == AIR_TX_IDLE) {
		m->ring_out = m->ring_in;	// nothing on air: no feed runs
	} else {
		m->flush = true;		// the feed drops the rest and ends after the frame on air
	}
}

uint8_t hotspot_air_space(const hotspot_air_mode_t *md)
{
	if (hotspot_guard_cooling()) {
		return 0;		// the host waits out the cool-down
	}
	mem_t *m = held();
	int s = md->ring - ((m != NULL && cur == md) ? ring_count(m) : 0) - HOTSPOT_AIR_SPACE_MARGIN;

	return (uint8_t)(s < 0 ? 0 : s);
}

bool hotspot_air_transmitting(void)
{
	mem_t *m = held();

	return m != NULL && (ring_count(m) > 0 || (open && air_session_tx_state(&m->s) != AIR_TX_IDLE));
}

bool hotspot_air_carrier(void)
{
	mem_t *m = held();

	return m != NULL && open && (cur->rx_call != NULL) && cur->rx_call(m->rx.b);
}

bool hotspot_air_rx_overflow(void)
{
	bool o = rx_overflow;

	rx_overflow = false;
	return o;
}

bool hotspot_air_tx_overflow(void)
{
	bool o = tx_overflow;

	tx_overflow = false;
	return o;
}

void hotspot_air_get_stats(hotspot_air_stats_t *s)
{
	*s = stats;
}

#endif	// CONFIG_HOTSPOT_AIR
