// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
#include <string.h>
#include "hrc6000_air_sim.h"
#include "air/air_softmodem.h"
#include "modem/hrc_common/hrc6000_air.h"
#include "modem/hrc6000/hrc6000.h"

#define SENT_MAX	512

static uint8_t regs[8][256];
static uint16_t copy_next;
static uint32_t t_us, next_half_us;
static int half;
static hrc6000_air_t air;
static hrc6000_air_buf_t buf;
static air_softmodem_t softmodem;
static hrc_t dev;
static hrc_sim_refuse_t refuse;
static bool active, opened;
static bool synth_rx;		// the one synthesizer on receive
static uint8_t record[HRC6000_AIR_RAW_BYTES];
static bool record_due;
static hrc_sim_stats_t st;
static air_tx_chunk_t queued[SENT_MAX];
static void (*on_chunk)(const uint8_t *syms, uint16_t nsyms);
static air_event_cb_t session_cb;
static uint8_t idle_byte;

// A half written to TX RAM: the next queued chunk, idle, or something that must not be there
static void tx_half(const uint8_t *data)
{
	if (st.sent < st.queued) {
		const air_tx_chunk_t *c = &queued[st.sent];
		if (memcmp(data, c->syms, c->nsyms / 4u) == 0) {
			st.sent++;
			if (on_chunk != NULL) {
				on_chunk(c->syms, c->nsyms);
			}
			return;
		}
	}
	for (unsigned i = 0; i < HRC6000_AIR_HALF_BYTES; i++) {
		if (data[i] != idle_byte) {
			st.stray++;
			return;
		}
	}
}

static bool transfer(void *ctx, const uint8_t *hdr, uint8_t hdr_len, const uint8_t *tx, uint8_t *rx, uint16_t len)
{
	uint8_t page = hdr[0] & 7u;
	uint16_t addr = (uint16_t)(hdr[1] | ((hdr[0] & 0x40u) != 0 ? hdr[2] << 8 : 0));

	(void)ctx;
	(void)hdr_len;
	if ((hdr[0] & 0x80u) != 0) {
		if (page == 2 && addr == 0x30 && len == HRC6000_AIR_RAW_BYTES && !air.copy) {	// the correlator's record
			memcpy(rx, record, len);
			return true;
		}
		for (uint16_t i = 0; i < len; i++) {
			if (page == 2) {	// the FM receive RAM: a ramp
				uint16_t v = (uint16_t)(copy_next++ & 0x3FFu);
				rx[i] = (i & 1u) != 0 ? (uint8_t)v : (uint8_t)(v >> 8);
			} else {
				rx[i] = regs[page][(uint8_t)(addr + i)];
			}
		}
		return true;
	}
	if (page == 2 && len == HRC6000_AIR_HALF_BYTES && (addr == 0x00 || addr == 0x24)) {
		if (air.tx != HRC6000_AIR_RX) {
			tx_half(tx);
		}
		return true;
	}
	if (page == 4) {
		for (uint16_t i = 0; i < len; i++) {
			regs[4][(uint8_t)(addr + i)] = tx[i];
		}
	}
	return true;
}

static bool voice(void *ctx, bool write, uint8_t *data, uint8_t len) { return true; }
static void no_delay(uint32_t v) { (void)v; }
static const hrc_bus_t bus = { transfer, no_delay, no_delay, NULL, voice };

static bool rf(void *ctx, bool tx) { return true; }
static uint32_t now(void *ctx) { return t_us; }
static void nothing(void *ctx) { }
static const hrc6000_dmr_ops_t ops = { rf, now, nothing, nothing, nothing, NULL, NULL, NULL, NULL };

// The FM copy as the soft modem's fit sees it; the driver feeds the samples, so these two are never called
static bool tap_start(void) { return false; }
static uint16_t tap_read(int16_t *out, uint16_t max) { return 0; }
static const hal_baseband_t tap = { .rx_rate_hz = HRC6000_AIR_COPY_HZ, .rx_hi_hz = HRC6000_AIR_COPY_HI_HZ, .rx_channels = 1,
				    .rx_start = tap_start, .rx_read = tap_read };

void hrc_sim_reset(void)
{
	memset(regs, 0, sizeof(regs));
	regs[4][0x45] = 0x2A;
	regs[4][0x46] = 0x52;
	t_us = 1000000;
	next_half_us = t_us + 32000;
	half = 0;
	refuse = HRC_SIM_ACCEPT;
	active = true;
	synth_rx = true;
	record_due = false;
	opened = false;
	on_chunk = NULL;
	memset(&st, 0, sizeof(st));
	memset(&air, 0, sizeof(air));
	hrc6000_attach(&dev, &bus);
	hrc6000_air_init(&air, &dev, &ops, &buf, &softmodem, &tap);
}

void hrc_sim_refuse(hrc_sim_refuse_t how) { refuse = how; }
void hrc_sim_on_chunk(void (*cb)(const uint8_t *syms, uint16_t nsyms)) { on_chunk = cb; }
const hrc_sim_stats_t *hrc_sim_stats(void) { st.active = opened && hrc6000_air_tx_active(&air); return &st; }
void hrc_sim_mark(void) { st.queued = st.sent = st.stray = 0; }
uint8_t hrc_sim_queued(void) { return (uint8_t)(air.txq_head - air.txq_tail); }

void hrc_sim_resume(void)
{
	active = true;
	if (opened) {
		hrc6000_air_rx_restart(&air);
	}
}

static void copy_half(void)
{
	regs[4][0x82] = 0x02;
	hrc6000_air_isr_sys(&air);
	half ^= 1;
}

void hrc_sim_step(void)
{
	if (!opened) {
		return;
	}
	t_us += 30000;
	hrc6000_air_isr_timeslot(&air);
	while ((int32_t)(t_us - next_half_us) >= 0) {
		next_half_us += 32000;
		if (air.copy) {
			copy_half();
		}
	}
	if (record_due) {
		record_due = false;
		if (synth_rx && !air.rx_paused && !hrc6000_air_tx_active(&air)) {
			regs[4][0x82] = 0x01;
			regs[4][0x51] = 0x00;	// no sync flag: the framer finds the sync in the symbols
			t_us += 2420;
			hrc6000_air_isr_sys(&air);
			t_us -= 2420;
		}
	}
	hrc6000_air_poll(&air);
}

// The symbols of one slot as the chip's record of them (the plain layout, hrc6000_air.c), read at the next slot. No
// sync is flagged, so the driver re-arms its correlator now and then and a long call can be heard in two parts
void hrc_sim_air_rx(const uint8_t *syms, uint16_t nsyms)
{
	static const uint8_t layout[][2] = { { 0, 12 }, { 36, 54 }, { 12, 24 }, { 90, 54 } };
	static const int8_t level[4] = { 7, 20, -7, -20 };	// per dibit: +1, +3, -1, -3
	unsigned j = 0;

	if (!opened || air.rx_copy || nsyms != HRC6000_AIR_SYMS) {
		return;
	}
	for (unsigned k = 0; k < 4; k++) {
		for (unsigned i = layout[k][0]; i < (unsigned)layout[k][0] + layout[k][1]; i++, j++) {
			int v = level[(syms[j / 4] >> (6 - 2 * (j % 4))) & 3u];
			record[2 * i] = (uint8_t)(v & 0x3F);
			record[2 * i + 1] = (uint8_t)(v > 14 || v < -14 ? 0x20 : 0x00);
		}
	}
	record_due = true;
}

bool hrc_sim_receives(void)
{
	if (!opened || !active || !synth_rx || air.rx_paused || hrc6000_air_tx_active(&air)) {
		return false;
	}
	if (air.rx_copy) {	// the FM copy runs and the soft modem takes its halves
		uint32_t before = air.st.modem_span_us;
		for (int i = 0; i < 8; i++) {
			hrc_sim_step();
		}
		return air.copy && air.st.modem_span_us > before;
	}
	return air.rx_on;	// the chip's correlator
}

static uint32_t fit(const air_profile_t *p) { return hrc6000_air_fit_tap(p, dev.chip, &tap); }

// As the glue's air_event: the receiver back at the end of a transmission
static void sim_event(const air_event_t *ev, void *ctx)
{
	if (ev->kind == AIR_EV_TX_DONE) {
		synth_rx = true;
	}
	session_cb(ev, ctx);
}

static bool sim_open(const air_profile_t *p, air_event_cb_t cb, void *ctx)
{
	session_cb = cb;
	opened = hrc6000_air_open(&air, p, sim_event, ctx);
	idle_byte = p->idle;
	return opened;
}

static void sim_close(void)
{
	if (opened) {
		hrc6000_air_close(&air, true);
	}
	opened = false;
}

static void sim_rx_restart(void)
{
	if (opened) {
		hrc6000_air_rx_restart(&air);
	}
}

static void restored(void) { synth_rx = true; }

// The board's mode leaves DMR (stm32_hrc_dmr_leave): the glue inactive, the session suspended
static void leave(void)
{
	active = false;
	hrc6000_air_suspend(&air);
}

// The synthesizer to TX (the board's tx_prepare). HRC_SIM_REFUSE_DURING: the mode leaves while it does
static void synth_tx(hrc_sim_refuse_t how)
{
	synth_rx = false;
	st.switched++;
	if (how == HRC_SIM_REFUSE_DURING) {
		leave();
	}
}

// As air_tx_begin in the STM32F4 glue
static bool sim_tx_begin(void)
{
	hrc_sim_refuse_t how = refuse;
	bool ok;

	refuse = HRC_SIM_ACCEPT;
	st.begins++;
	if (how == HRC_SIM_REFUSE_BOARD) {
		leave();
	} else if (how == HRC_SIM_REFUSE_ENTRY) {
		hrc6000_air_suspend(&air);	// the glue's own check passes; the driver refuses
	}
	if (!active || !opened) {
		if (opened) {
			hrc6000_air_tx_refused(&air, hrc6000_air_session(&air));
		}
		ok = false;
	} else if (air.rx_copy) {
		ok = hrc6000_air_tx_prepare(&air);
		if (ok) {
			synth_tx(how);
			ok = hrc6000_air_tx_finish(&air, restored);
			st.prepared++;
		}
	} else {
		uint32_t session = hrc6000_air_session(&air);
		synth_tx(how);
		ok = hrc6000_air_tx_begin_in(&air, session);
		if (!ok) {
			restored();
		}
	}
	st.refusals += !ok;
	return ok;
}

static bool sim_tx_queue(const air_tx_chunk_t *c)
{
	if (!opened || !hrc6000_air_tx_queue(&air, c)) {
		return false;
	}
	if (st.queued < SENT_MAX) {
		queued[st.queued++] = *c;
	}
	return true;
}

static uint8_t sim_tx_space(void) { return opened ? hrc6000_air_tx_space(&air) : 0; }
static void sim_tx_end(void) { if (opened) hrc6000_air_tx_end(&air); }
static void sim_tx_abort(void) { if (opened) hrc6000_air_tx_abort(&air); }
static uint32_t sim_now(void) { return t_us; }

const hal_air_t hrc_sim_air = {
	.fit = fit, .open = sim_open, .close = sim_close, .rx_restart = sim_rx_restart, .tx_begin = sim_tx_begin,
	.tx_queue = sim_tx_queue, .tx_space = sim_tx_space, .tx_end = sim_tx_end, .tx_abort = sim_tx_abort,
	.now_us = sim_now, .tx_chunk_syms = HRC6000_AIR_SYMS, .tx_queue_depth = HRC6000_AIR_TXQ,
	.tx_lead_ms = HRC6000_AIR_TX_LEAD_MS, .time_accuracy_us = HRC6000_AIR_TIME_US,
};
