// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// NXDN conventional on a channel, the radio core's side (radio_nxdn.h)
#include "config.h"
#if CONFIG_NXDN	// the whole file
#include <stddef.h>
#include <string.h>
#include "board.h"
#include "radio/radio_nxdn.h"
#include "radio/radio_bands.h"
#include "nxdn/nxdn_engine.h"
#include "nxdn/nxdn_codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "storage/storage.h"
#include "codeplug/codeplug_tag.h"
#include "dmr/ambe/ambeVoice.h"
#include "radio/voice_play.h"
#include "dmr/call/dmr_call.h"

// The 72-bit voice frame NXDN carries is the one the DMR side's voice path takes and gives (nxdn.md 5): the
// standard's second FEC test frame (7.2.1) is the DMR side's AMBE+2 silence frame
_Static_assert(NXDN_EHR_BYTES == DMR_AMBE_FRAME_BYTES, "one voice frame size");


// The reference pattern ahead of each transmission's preamble: a repeater's or hotspot's receiver settles in it and
// hears the header (ADR 007, 1b; the value from the fork CREDITS.md names). Tuned on a repeater in ADR 007 step 3
#define RADIO_NXDN_LEAD_IN_MS	200u

static const radio_nxdn_settings_t defaults = {
	.rate9600 = false, .rx_ran = NXDN_RAN_ANY, .tx_ran = 1, .rx_gid = 0, .unit_id = 0, .unit_call = false,
	.tx_dst = 1, .emergency = false,
};
static radio_nxdn_settings_t set;
static radio_nxdn_memory_t *vfo_memory;
static uint32_t vfo_target;
static radio_nxdn_settings_t vfo_active;	// RAM-only edits also use this copy
static bool tuned_rate9600;
static nxdn_engine_t *eng;		// while running
static radio_nxdn_stats_t stats;
static nxdn_call_stats_t call_base;	// the call layer's counters already counted (they restart with the engine)
static radio_air_counts_t air_base;	// the same for the engine's and the session's
static uint32_t tx_failed_base;	// the session's tx_failed, the same way
static uint32_t rejects_base;

void radio_nxdn_init(bool rate9600, uint8_t rx_ran, uint8_t tx_ran, uint16_t tg)
{
	radio_nxdn_settings_t s = defaults;

	s.rate9600 = rate9600;
	s.rx_ran = rx_ran;
	s.tx_ran = tx_ran;
	s.tx_dst = tg;
	tuned_rate9600 = rate9600;
	radio_nxdn_use_vfo_memory(NULL, 0);
	radio_nxdn_set_settings(&s, false);
	eng = NULL;
}

uint32_t radio_nxdn_settings(radio_nxdn_settings_t *out, bool saved_vfo)
{
	storage_quick_lock();
	uint32_t target = vfo_target;
	if (out != NULL)
		*out = target != 0 ? (saved_vfo ? vfo_memory->settings : vfo_active) : set;
	storage_quick_unlock();
	return target;
}

void radio_nxdn_default_settings(radio_nxdn_settings_t *out)
{
	*out = set;
}

void radio_nxdn_use_vfo_memory(radio_nxdn_memory_t *memory, uint32_t target)
{
	storage_quick_lock();
	if (vfo_memory != memory || vfo_target != target) {
		vfo_memory = memory;
		vfo_target = target;
		if (memory != NULL)
			vfo_active = vfo_memory->settings;
	}
	storage_quick_unlock();
}

void radio_nxdn_set_settings(const radio_nxdn_settings_t *s, bool save_vfo)
{
	radio_nxdn_settings_t value = *s;
	value.reserved = 0;
	if (value.rx_ran > RADIO_NXDN_RAN_MAX)
		value.rx_ran = NXDN_RAN_ANY;
	if (value.tx_ran > RADIO_NXDN_RAN_MAX)
		value.tx_ran = 1;
	if (value.unit_id > RADIO_NXDN_UNIT_MAX)
		value.unit_id = 0;	// the radio's own (nxdn_radio_unit_id)
	if (value.tx_dst == 0 && (vfo_memory == NULL || value.unit_call))
		value.tx_dst = defaults.tx_dst;	// only a copied RAN-only group uses destination 0
	storage_quick_lock();
	if (vfo_memory != NULL) {
		vfo_active = value;
		if (save_vfo)
			vfo_memory->settings = value;
	} else {
		set = value;
	}
	storage_quick_unlock();
}

uint32_t radio_nxdn_fit(bool rate9600)
{
	return board.air != NULL ? nxdn_engine_fit(board.air, rate9600) : 0;
}

bool radio_nxdn_fits(void)
{
	return ((radio_nxdn_fit(false) | radio_nxdn_fit(true)) & (AIR_FIT_RX | AIR_FIT_TX)) != 0;
}

bool radio_nxdn_take(channel_t *ch)
{
	if (ch->kind != CODEPLUG_KIND_NXDN || !radio_nxdn_fits() || radio_listen_band(ch->rx_hz))
		return false;
	ch->mode = RADIO_MODE_NXDN;
	ch->bw = RADIO_BW_12K5;
	return true;
}

bool radio_nxdn_receives(const channel_t *ch, uint16_t number)
{
	uint32_t slow = radio_nxdn_fit(false) & AIR_FIT_RX, fast = radio_nxdn_fit(true) & AIR_FIT_RX;
	nxdn_conv_cfg_t cc;

	if (slow == fast)
		return slow != 0;	// the rate doesn't matter: no channel record to read
	if (number != 0 && nxdn_conv_load(number, ch, &cc))
		return cc.conv.rate9600 ? fast != 0 : slow != 0;
	bool rate9600 = number == 0 && vfo_memory != NULL ? vfo_active.rate9600 : set.rate9600;
	return rate9600 ? fast != 0 : slow != 0;
}

// Digital monitor (radio_nxdn_monitor): every RAN and every call heard, whatever the channel says
static bool monitor;
#if CONFIG_MODE_SEARCH
static int8_t forced_rate = -1;	// a mode search's rate, whatever the settings say: -1 none, else 9600 bit/s
#endif

// The engine's configuration for channel ch at number (0: the VFO): the one place NXDN parameters come from. A live
// stored NXDN channel's tag and record give them (docs/spec/nxdn-codeplug.md 2), else the settings
static void params(const channel_t *ch, uint16_t number, nxdn_engine_cfg_t *c)
{
	nxdn_conv_cfg_t cc;

	memset(c, 0, sizeof(*c));
	c->silence = dmr_ambe_silence;
	c->lead_in_ms = RADIO_NXDN_LEAD_IN_MS;
#if CONFIG_NXDN_SCRAMBLER
	c->system = CODEPLUG_SYSTEM_NONE;
#endif
	if (number != 0 && nxdn_conv_load(number, ch, &cc)) {
		// Selective: the channel's group, all and unit calls to us; a channel that calls a unit or all keeps the
		// last two, and one with no contact (RAN only) adds RAN-only calls
		c->rate9600 = cc.conv.rate9600;
		c->rx_ran = cc.conv.rx_ran;
		c->tx_ran = cc.conv.tx_ran;
		c->ran_only = !cc.target_unit && cc.target == NXDN_CP_GROUP_NULL;
		if (cc.conv.squelch == NXDN_SQUELCH_SELECTIVE)
			c->rx_gid = cc.target_unit || c->ran_only ? (uint16_t)NXDN_ID_ALL : cc.target;
		c->unit_id = cc.unit_id;
		c->tx_call_type = cc.target_unit ? NXDN_CALL_INDIVIDUAL : NXDN_CALL_GROUP;
		c->tx_dst = cc.target;
		c->tx_cipher = cc.tx_cipher;
		c->tx_key_id = cc.tx_key_id;
		if (ch->system != CODEPLUG_SYSTEM_NONE || c->tx_cipher != NXDN_CIPHER_NONE) {
			uint16_t own_id;
#if CONFIG_NXDN_SCRAMBLER
			c->system = ch->system;
#endif
			c->tx_inhibit = !nxdn_system_load(ch->system, &own_id);
			if (own_id && (ch->dmr_id == 0 || ch->dmr_id > NXDN_CP_UNIT_MAX))
				c->unit_id = own_id;
		}
		return;
	}
	const radio_nxdn_memory_t *m = number == 0 ? vfo_memory : NULL;
	const radio_nxdn_settings_t *p = m != NULL ? &vfo_active : &set;
	c->rate9600 = p->rate9600;
	c->rx_ran = p->rx_ran;
	c->tx_ran = p->tx_ran;
	c->rx_gid = p->rx_gid;
	c->unit_id = p->unit_id != 0 ? p->unit_id : nxdn_radio_unit_id();
	c->tx_call_type = p->unit_call ? NXDN_CALL_INDIVIDUAL : NXDN_CALL_GROUP;
	c->tx_dst = p->tx_dst;
	c->emergency = p->emergency;
	if (m != NULL) {
		c->ran_only = !p->unit_call && p->tx_dst == NXDN_CP_GROUP_NULL;
		c->tx_cipher = m->cipher;
		c->tx_key_id = m->key_id;
		c->tx_inhibit = m->tx_inhibit != 0;
#if CONFIG_NXDN_SCRAMBLER
		c->system = m->system;
#endif
	}
}

void radio_nxdn_memory_settings(const channel_t *ch, uint16_t number, radio_nxdn_memory_t *out)
{
	nxdn_engine_cfg_t c;
	params(ch, number, &c);
	*out = (radio_nxdn_memory_t){
		.settings = { .rate9600 = c.rate9600, .rx_ran = c.rx_ran, .tx_ran = c.tx_ran,
			      .rx_gid = c.rx_gid, .unit_id = c.unit_id, .unit_call = c.tx_call_type == NXDN_CALL_INDIVIDUAL,
			      .tx_dst = c.tx_dst, .emergency = c.emergency },
		.system = ch->system, .cipher = c.tx_cipher, .key_id = c.tx_key_id, .tx_inhibit = c.tx_inhibit,
	};
}

// Digital monitor on top of the channel's parameters: the receive side only, what PTT sends stays the channel's
static void params_monitored(const channel_t *ch, uint16_t number, nxdn_engine_cfg_t *c)
{
	params(ch, number, c);
	if (monitor) {
		c->rx_ran = NXDN_RAN_ANY;
		c->rx_gid = 0;
	}
#if CONFIG_MODE_SEARCH
	if (forced_rate >= 0)
		c->rate9600 = forced_rate != 0;
#endif
}

#if CONFIG_MODE_SEARCH
void radio_nxdn_force_rate(int rate)
{
	forced_rate = (int8_t)rate;
}
#endif

void radio_nxdn_monitor(bool on)
{
	monitor = on;
}

// ── Voice: the DMR side's voice path, played on receive by voice_play.h and its source on transmit. The hooks run in
// the provider's task, which is the only one feeding that path while NXDN runs (the DMR stack is stopped); the
// audio stream is started and stopped by the radio task (begin, end) ──
// On transmit the modem's encoder gives the frames (rec_begin), started with the transmission and ended once it is off
// the air (voice_tx)
static volatile bool modem_recording;	// set by the radio task, read by the provider's

bool radio_nxdn_modem_voice(void)
{
	return voice_play_modem();
}

static void v_start(const nxdn_call_t *c, void *ctx)
{
#if CONFIG_RX_AGC
	ambeVoiceRxIdentity(RX_AGC_NXDN, c != NULL && c->have_vcall ? c->vcall.src : 0, c != NULL ? c->ran : 0);
#else
	(void)c;
#endif
	(void)ctx;
	if (!voice_play_begin())
		stats.modem_refused++;
}

#if CONFIG_RX_AGC
static void v_update(const nxdn_call_t *c, void *ctx)
{
	(void)ctx;
	ambeVoiceRxIdentity(RX_AGC_NXDN, c->have_vcall ? c->vcall.src : 0, c->ran);
}
#endif

static void v_voice(const uint8_t v[NXDN_EHR_BYTES], void *ctx)
{
	(void)ctx;
	if (voice_play_frame(v))
		stats.modem_frames++;
}

static void v_end(void *ctx)
{
	(void)ctx;
	voice_play_end();
}

static bool v_tx(uint8_t v[NXDN_EHR_BYTES], void *ctx)
{
	(void)ctx;
	if (radio_nxdn_modem_voice()) {
		if (!modem_recording || !board.dmr->rec_frame(v))
			return false;
		stats.modem_tx_frames++;
		return true;
	}
	return radio_air_voice_tx_next(v);
}

#if CONFIG_NXDN_SCRAMBLER
static uint16_t v_key(uint8_t system, uint8_t cipher, uint8_t id, void *ctx)
{
	(void)ctx;
	return nxdn_system_key(system, cipher, id);
}
#endif

static const nxdn_engine_hooks_t voice_hooks = {
	v_start,
#if CONFIG_RX_AGC
	v_update,
#else
	NULL,
#endif
	v_voice, v_end, v_tx,
#if CONFIG_NXDN_SCRAMBLER
	v_key,
#endif
};

// The encoder runs from the header on, so the first voice frames are ready when the engine asks: the DMR side's
// (radio_air_voice_tx), or a modem's own (rec_begin), which ends only at tx_clear
static void voice_tx(bool on)
{
	if (radio_nxdn_modem_voice()) {
		if (on && board.dmr->rec_begin != NULL) {
			modem_recording = board.dmr->rec_begin();
			if (!modem_recording)
				stats.modem_refused++;
		} else if (!on && modem_recording) {
			modem_recording = false;
			board.dmr->rec_end();
		}
		return;
	}
	radio_air_voice_tx(on);
}

bool radio_nxdn_begin(const channel_t *ch, uint16_t number)
{
	nxdn_engine_cfg_t cfg;

	radio_nxdn_end();
	stats.begins++;
	params_monitored(ch, number, &cfg);
	tuned_rate9600 = cfg.rate9600;
	eng = radio_air_engine_get(sizeof(nxdn_engine_t));
	if (eng == NULL || board.air == NULL || nxdn_engine_fit(board.air, cfg.rate9600) == 0) {
		eng = NULL;
		stats.begin_fails++;
		return false;
	}
	voice_play_open();	// before the engine: its first call may come at once
	if (!nxdn_engine_begin(eng, board.air, &cfg, &voice_hooks, NULL)) {
		voice_play_close();
		eng = NULL;
		stats.begin_fails++;
		return false;
	}
	memset(&call_base, 0, sizeof(call_base));
	memset(&air_base, 0, sizeof(air_base));
	rejects_base = 0;
	tx_failed_base = 0;
	return true;
}

void radio_nxdn_end(void)
{
	if (eng == NULL)
		return;
	nxdn_engine_end(eng);	// the provider closed: no hook runs after this
	voice_play_close();
	eng = NULL;
}

bool radio_nxdn_running(void)
{
	return eng != NULL;
}

void radio_nxdn_retuned(void)
{
	if (eng != NULL)
		nxdn_engine_retuned(eng);
}

void radio_nxdn_apply(const channel_t *ch, uint16_t number)
{
	nxdn_engine_cfg_t cfg;

	if (eng == NULL || nxdn_engine_tx_state(eng) != AIR_TX_IDLE)
		return;
	params_monitored(ch, number, &cfg);
	if (cfg.rate9600 != eng->cfg.rate9600) {
		radio_nxdn_begin(ch, number);	// the mode is the session's: a new rate is a new session
		return;
	}
	nxdn_engine_set(eng, &cfg);
}

// The engine's counters into ours; they restart with each engine, so ours add what moved since the last look
static void count(const nxdn_engine_view_t *ev)
{
	const nxdn_call_stats_t *c = &eng->rx.stats;

	radio_air_count(&stats.air, &air_base, ev->rx_calls, ev->tx_calls, ev->tx_filler, &eng->av.session.stats);
	stats.frames += c->frames - call_base.frames;
	stats.lich_fail += c->lich_fail - call_base.lich_fail;
	stats.sacch_fail += c->sacch_fail - call_base.sacch_fail;
	stats.facch_fail += c->facch_fail - call_base.facch_fail;
	stats.voice += c->voice - call_base.voice;
	stats.voice_held += c->voice_held - call_base.voice_held;
	stats.fec_bits += c->fec_bits - call_base.fec_bits;
	call_base = *c;
	stats.ran_rejects += eng->rx.rx.ran_rejects - rejects_base;
	rejects_base = eng->rx.rx.ran_rejects;
	stats.tx_failed += eng->av.session.stats.tx_failed - tx_failed_base;
	tx_failed_base = eng->av.session.stats.tx_failed;
}

// The engine's configuration as settings: what the screen, the view and the debug link show
static void cfg_settings(const nxdn_engine_cfg_t *c, radio_nxdn_settings_t *out)
{
	out->rate9600 = c->rate9600;
	out->rx_ran = c->rx_ran;
	out->tx_ran = c->tx_ran;
	out->rx_gid = c->rx_gid;
	out->unit_id = c->unit_id;
	out->unit_call = c->tx_call_type == NXDN_CALL_INDIVIDUAL;
	out->tx_dst = c->tx_dst;
	out->emergency = c->emergency;
}

bool radio_nxdn_in_force(radio_nxdn_settings_t *out)
{
	nxdn_engine_t *e = eng;

	if (e == NULL)
		return false;
	cfg_settings(&e->cfg, out);
	return true;
}

// What the screen shows of the parameters: the RANs, the rate and what PTT calls. Those in force while the engine runs
// (a stored channel's own), else the settings
static void settings_view(radio_nxdn_view_t *n)
{
	radio_nxdn_settings_t s = set;

	if (eng != NULL)
		cfg_settings(&eng->cfg, &s);
	n->rx_ran = s.rx_ran;
	n->tx_ran = s.tx_ran;
	n->talk = s.tx_dst;
	n->copied = vfo_memory != NULL;
	n->saved_talk = vfo_memory != NULL ? vfo_memory->settings.tx_dst : 0;
	n->saved_unit = vfo_memory != NULL && vfo_memory->settings.unit_call;
	// Even if no engine started, report fit for the channel's requested rate.
	n->fit = (uint16_t)radio_nxdn_fit(eng != NULL ? s.rate9600 : tuned_rate9600);
	if (s.unit_call)
		n->flags |= RADIO_NXDN_TALK_UNIT;
	if (s.rate9600)
		n->flags |= RADIO_NXDN_9600;
}

// The encoder waits for the lead-in to be queued (nxdn_engine_tx_leading); the radio task's poll starts it
static bool voice_wait;

bool radio_nxdn_poll(radio_nxdn_view_t *v)
{
	nxdn_engine_view_t ev;
	radio_nxdn_view_t n;

	if (voice_wait && (eng == NULL || !nxdn_engine_tx_leading(eng))) {
		voice_wait = false;
		if (eng != NULL)
			voice_tx(true);
	}

	if (eng == NULL) {
		n = *v;		// the last call heard stays
		n.flags = 0;
		n.tx = AIR_TX_IDLE;
	} else {
		nxdn_engine_view(eng, &ev);
		count(&ev);
		memset(&n, 0, sizeof(n));
		n.flags = RADIO_NXDN_ON;
		if (ev.rx_active) {
			n.flags |= RADIO_NXDN_RX;
			if (ev.rx_played)
				n.flags |= RADIO_NXDN_PLAYED;
		}
		if (ev.rx.iv || (ev.rx.have_vcall && ev.rx.vcall.cipher != NXDN_CIPHER_NONE))
			n.flags |= RADIO_NXDN_ENC;
		if (ev.rx.late)
			n.flags |= RADIO_NXDN_LATE;
		if (ev.rx.have_vcall && ev.rx.vcall.call_type == NXDN_CALL_INDIVIDUAL)
			n.flags |= RADIO_NXDN_UNIT;
		n.tx = ev.tx;
		n.ran = ev.rx.ran;
		n.src = ev.rx.have_vcall ? ev.rx.vcall.src : 0;
		n.dst = ev.rx.have_vcall ? ev.rx.vcall.dst : 0;
		n.emergency = ev.rx_active && ev.rx.have_vcall && (ev.rx.vcall.cc_opt & NXDN_CC_EMERGENCY) != 0;
	}
	settings_view(&n);
	bool changed = memcmp(&n, v, sizeof(n)) != 0;
	*v = n;
	return changed;
}

static bool nxdn_no_tx(void)
{
	return eng != NULL && (eng->av.session.fit & AIR_FIT_TX) == 0;
}

static bool nxdn_tx_prepare(void)
{
	const radio_nxdn_memory_t *m = vfo_memory;
	if (m != NULL && (m->system != CODEPLUG_SYSTEM_NONE || m->cipher != NXDN_CIPHER_NONE)) {
		uint16_t own_id;
		if (!nxdn_system_load(m->system, &own_id))
			return false;
	}
	if (eng == NULL || !nxdn_engine_tx_prepare(eng))
		return false;
	ambeVoiceTxProfile(AMBE_TX_NXDN);	// its own leveling target (ambeVoice.h); begin() takes it
	voice_wait = nxdn_engine_tx_leading(eng);
	if (!voice_wait)
		voice_tx(true);
	return true;
}

static bool nxdn_tx_go(void)
{
	return eng != NULL && nxdn_engine_tx_go(eng);
}

// The engine fills the frame on air with silence and asks for no more voice. The modem's encoder ends at tx_clear,
// with the transmitter off: ending it may restore codec outputs that share the modulator with the samples still
// queued (on one radio that corrupted the last two frames before the release at 9600 bit/s)
static void nxdn_tx_stop(void)
{
	if (eng != NULL) {
		voice_wait = false;
		if (!radio_nxdn_modem_voice())
			voice_tx(false);	// the engine fills the frame on air with silence
		nxdn_engine_tx_stop(eng);
	}
}

static void nxdn_tx_abort(void)
{
	if (eng != NULL) {
		voice_wait = false;
		voice_tx(false);
		nxdn_engine_tx_abort(eng);
	}
}

static uint8_t nxdn_tx_state(void)
{
	return eng != NULL ? (uint8_t)nxdn_engine_tx_state(eng) : (uint8_t)AIR_TX_IDLE;
}

static void nxdn_tx_clear(void)
{
	if (eng != NULL) {
		voice_wait = false;
		voice_tx(false);
		nxdn_engine_tx_clear(eng);
	}
}

static bool nxdn_tx_failed(void)
{
	return eng != NULL && nxdn_engine_tx_failed(eng);
}

const radio_air_ops_t radio_nxdn_air = {
	radio_nxdn_running, nxdn_no_tx, nxdn_tx_prepare, nxdn_tx_go, nxdn_tx_stop, nxdn_tx_abort, nxdn_tx_state,
	nxdn_tx_clear, nxdn_tx_failed,
};

void radio_nxdn_stats(radio_nxdn_stats_t *out)
{
	*out = stats;
}

void radio_nxdn_reset_stats(void)
{
	memset(&stats, 0, sizeof(stats));
}

#endif	// CONFIG_NXDN
