// SPDX-License-Identifier: MIT AND GPL-3.0-or-later
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 lyra XE1POC
// Copyright (c) 2026 David Behnke
// The radio core's state machine: channel / zone / VFO selection, software squelch, PTT checks and the TX timer,
// and the everyday features around them (docs/spec/radio-features.md): scan, busy channel lockout, roger beep and
// 1750 Hz burst, VOX, beeps, the battery monitor and receiver battery saving.
// No RTOS here: radio_task.c serializes the calls, and the host tests drive it directly.
#include <string.h>
#include "board.h"
#include "radio/voice_gain.h"
#include "radio/radio_sm.h"
#include "radio/tones.h"
#include "radio/ref_trim.h"
#include "settings/settings.h"
#include "storage/storage.h"
#include "config.h"
#include "audio/mic_test.h"
#if CONFIG_MIC_TEST
#include "radio/mic_gain.h"
#endif
#include "audio/rx_agc.h"
#include "audio/mic_auto.h"
#include "radio/digital_agc.h"
#include "hal_dtmf.h"
#include "hal_time.h"	// hal_micros: a scan stop's retune time
#include "codeplug/codeplug_modes.h"	// channel kinds (docs/spec/channel-modes.md): parked channels, in every build
#include "codeplug/codeplug_tag.h"	// CODEPLUG_SYSTEM_NONE
#if CONFIG_ZONE_WRITE
#include "codeplug/zone_edit.h"
#define ZONE_WRITE_BUSY()	zone_edit_busy()
#define ZONES_MOVED(sm)		(zone_edit_shifts() != (sm)->zone_shifts)
#else
#define ZONE_WRITE_BUSY()	false
#define ZONES_MOVED(sm)		false
#endif
#if CONFIG_DMR
#include "dmr/call/dmr_call.h"
#include "dmr/ambe/ambeVoice.h"
#include "codeplug/dmr_iddb.h"
#include "codeplug/contact_name.h"
#endif
#if CONFIG_DMR_PRIVACY
#include "dmr/dmrPrivacy.h"
#endif
#if CONFIG_DMR_AES
#include "radio/radio_aes.h"
#endif
#include "radio/beep.h"	// beep_t (beep_play only with CONFIG_BEEP)
#if CONFIG_VOICE_PROMPTS
#include "voice/voice_play.h"
#include "voice/voice_say.h"
#include "voice/voice_text.h"
#include "voice/voice_area.h"
#endif
#include "radio/spk_aux.h"
#include "radio/sigtone.h"
#include "radio/vibe.h"	// vibe_t (vibe_play only with CONFIG_VIBRATE)
#include "radio/tx_limit.h"	// the test TX limit (radio-features.md 3.1)
#if CONFIG_SATELLITE_TLE
#include "satellite/tracking.h"	// SATELLITE_TRACKING_VISIBLE: the pass squelch's AOS to LOS
#endif
#if CONFIG_AIR
#include "air/air_session.h"	// air_tx_state_t
#endif
#if CONFIG_M17
#include "radio/radio_m17.h"	// M17 (docs/spec/m17.md 6)
#endif
#if CONFIG_DSTAR
#include "radio/radio_dstar.h"	// D-STAR receive (docs/spec/dstar.md 9)
#endif
#if CONFIG_P25
#include "radio/radio_p25.h"	// P25 conventional (docs/spec/p25.md 7)
#include "p25/p25_codeplug.h"	// an encrypted channel's transmit refused (p25-codeplug.md 2.4)
#if CONFIG_IMBE
#include "p25/p25Voice.h"
#include "radio/mic_gain.h"
#endif
#endif
#if AUDIO_MUX_BUILT
#include "usbaudio/audio_mux.h"	// the PCM stream shared with a host audio session and APRS
#endif
#if CONFIG_DMR_DATA_CORE
#include "dmr/dmrDataService.h"
#include "dmr/dmr_data_api.h"	// dmr_sms_format_t
#include "position/nmea.h"	// DMR APRS positions heard (data_position)
#endif
#include "radio/radio_keys.h"	// the codeplug settings area's keys: tones, data service
#if CONFIG_DMR_EMERGENCY || CONFIG_P25_PARROT || CONFIG_MIC_TEST
#include "dmr/dmr_emergency.h"
#endif
#if CONFIG_SFR
#include "radio/radio_sfr.h"		// standalone SFR roles (docs/spec/sfr.md 4)
#endif
#include "dmr/sfr.h"			// the SFR bytes the VFO keeps in every build (vfo_sfr_set)
#if CONFIG_HOTSPOT
#include "radio/radio_hotspot.h"	// the CW ID handover
#endif
#if CONFIG_SFR_CWID
static void cw_cancel(radio_sm_t *sm);
#endif
#if CONFIG_DMR_IP_GATEWAY
#include "hostlink/hostlink_net_air.h"	// the IP gateway's air side (the data service's packet hook)
#include "hostlink/hostlink_net.h"	// control station passthrough
#include "dmr/ipGateway.h"		// the off-net route's gateway ID
#endif
#if CONFIG_DMR_AIR_QUEUE
#include "dmr/dmrAirQueue.h"	// what the gateway and zone sharing send, in order (docs/spec/dmr-data.md 12)
#endif
#if CONFIG_ZONE_SHARE
#include "dmr/zone_share_api.h"
#endif
#if CONFIG_AM_RX
#include "radio/radio_am.h"	// air band AM receive (docs/spec/airband-and-broadcast.md 3)
#endif
#if CONFIG_BCAST_FM
#include "radio/radio_bcast.h"	// broadcast FM receive (docs/spec/airband-and-broadcast.md 4)
#endif
#include "radio/radio_bands.h"	// the listen bands, never DMR
#if CONFIG_APRS_AFSK
#include "aprs/afsk.h"			// AFSK_BAUD, the tones
#endif
#if CONFIG_MDC1200
#include "mdc/mdc1200.h"		// the MDC-1200 ID burst (docs/spec/radio-features.md 3.8)
#endif
#if CONFIG_POSITION
#include "position/position.h"		// our position for DMR GPS Info and LRRP (docs/spec/position.md)
#endif

static void ptt_release(radio_sm_t *sm, bool roger, uint32_t now_ms);
static void fm_released(radio_sm_t *sm, bool roger, bool keyed, uint32_t now_ms);

// The board's receive, its return to it and its DMR transmit end, each with the band's reference trim handed over
// first (radio/ref_trim.h): the value for the frequency tuned, and back to the receive band's after a transmission
static bool hw_rx(uint32_t hz, radio_bw_t bw, const subtone_t *tone)
{
	radio_ref_trim_tune(hz, true);
	return board.radio->rx(hz, bw, tone);
}

static void pa_drive_clear(void)
{
#if CONFIG_PA_LEVEL_GUIDE
	if (board.radio->tx_drive != NULL)
		(void)board.radio->tx_drive(0);
#endif
}

static void hw_tx_off(void)
{
	radio_ref_trim_rx();
	board.radio->tx_off();
	pa_drive_clear();
}

#if CONFIG_DMR
static bool hw_dmr_tx_end(void)
{
	radio_ref_trim_rx();
	bool ended = board.radio->dmr_tx_end();
	pa_drive_clear();
	return ended;
}
#endif

// The radio's own DMR ID when the codeplug's general settings hold none (build value; 0 = refuse DMR transmit)
#ifndef RADIO_DMR_ID_DEFAULT
#define RADIO_DMR_ID_DEFAULT	0
#endif

// Simplex frequencies tried, in order, for the VFO when there is nothing better to start from
// The VFO is analog (CONFIG_VFO_FM), digital (CONFIG_VFO_DMR) or both, with the mode a setting of the VFO itself
#define VFO_AVAILABLE	(CONFIG_VFO_FM || CONFIG_VFO_DMR)
// The mode a VFO starts in
#define VFO_MODE_DEFAULT	(CONFIG_VFO_FM ? RADIO_MODE_FM : RADIO_MODE_DMR)

// P25 on this board: built, and the air interface can receive it
static inline bool p25_ok(void)
{
#if CONFIG_P25
	return radio_p25_fits();
#else
	return false;
#endif
}

// NXDN on this board: built, and the air interface receives or transmits it at either rate
static inline bool nxdn_ok(void)
{
#if CONFIG_NXDN
	return radio_nxdn_fits();
#else
	return false;
#endif
}

// YSF on this board: built, and the air interface receives or transmits it
static inline bool ysf_ok(void)
{
#if CONFIG_YSF
	return radio_ysf_fits();
#else
	return false;
#endif
}

// M17 on this board: built, and the air interface receives or transmits it
static inline bool m17_ok(void)
{
#if CONFIG_M17
	return radio_m17_fits();
#else
	return false;
#endif
}

// D-STAR on this board: built, and the air interface receives it
static inline bool dstar_ok(void)
{
#if CONFIG_DSTAR
	return radio_dstar_fits();
#else
	return false;
#endif
}

// An air-framed mode this build runs (P25, NXDN, YSF, M17, D-STAR): the radio core runs it with the board in its
// digital mode
static inline bool air_mode(uint8_t mode)
{
	return (CONFIG_P25 && mode == RADIO_MODE_P25) || (CONFIG_NXDN && mode == RADIO_MODE_NXDN) ||
	       (CONFIG_YSF && mode == RADIO_MODE_YSF) || (CONFIG_M17 && mode == RADIO_MODE_M17) ||
	       (CONFIG_DSTAR && mode == RADIO_MODE_DSTAR);
}
// What a scan stop hears of an air mode's call (air_heard)
enum { AIR_HEARD_NONE, AIR_HEARD_PENDING, AIR_HEARD_PLAYED, AIR_HEARD_OTHER };
#if CONFIG_AIR_RAW
#define BENCH_HELD(sm)		((sm)->air_bench)	// the debug link's air interface bench has the modem
#else
#define BENCH_HELD(sm)		false
#endif

// radio_core_safe_start: for the power-up's radio_sm_init only (a detour's return restores the VFO as saved)
static bool safe_start;

void radio_core_safe_start(bool on)
{
	safe_start = on;
}

static const uint32_t vfo_start_hz[] = { 146520000, 145500000, 446000000, 433500000 };

// Used ahead of their definitions by the emergency and trunking code
static void ptt_down(radio_sm_t *sm, uint32_t now_ms, bool operator_ptt);
static void ptt_release(radio_sm_t *sm, bool roger, uint32_t now_ms);

#if CONFIG_DMR_TRUNK
// The engine and the system it runs, in plain RAM (radio_sm_t sits in the CPU-only RAM, which is full on some radios)
static t3_ms_t t3m;
#if CONFIG_DMR_TRUNK_TX
static uint32_t t3_ring_next;
#endif
static radio_t3_setup_t t3s;	// the system, copied from the staged one at RADIO_T3_START
radio_t3_view_t radio_t3v;	// the whole trunking view (view.t3 is its brief: radio_sm_t3_brief); in RAM, not the
				// CPU-only RAM radio_sm_t may be in
#endif
#if CONFIG_DMR_ROAMING
radio_roam_detail_t radio_roamd;	// roaming's detail (view.roam is its brief), out of the view: copied by every task
#endif

// The VFO's step in use: auto follows the width (the air band's channels are 25 kHz apart). In the broadcast band
// it is always the broadcast step setting's, whatever the VFO step: a fixed 12.5 kHz step for the other bands
// shouldn't make the stations 8 or 16 knob clicks apart
static void step_update(radio_sm_t *sm)
{
	uint32_t hz = sm->vfo_step_set;
	if (hz == 0)
		hz = sm->view.ch.bw == RADIO_BW_25K || sm->view.am ? 25000u : RADIO_VFO_STEP_HZ;
#if CONFIG_BCAST_FM
	if (sm->view.bcast)
		hz = radio_bcast_step_hz(sm->set.bcast_step);
#endif
	sm->view.vfo_step_hz = hz;
	sm->view.vfo_step_auto = sm->vfo_step_set == 0;
}

#if CONFIG_SATELLITE_TLE
static bool satellite_pass_up(const radio_sm_t *sm);
static bool satellite_same_channel(const radio_sm_t *sm);
#endif
#define MODEM_VOICE_TX_AHEAD	2	// bursts queued ahead of the air (dmr_call_config_t.tx_ahead)

static void changed(radio_sm_t *sm)
{
	step_update(sm);	// every change that can move the width comes here
	sm->view.vfo_profile = sm->vfo_memory[sm->vfo_idx].mode;
#if CONFIG_SATELLITE_TLE
	sm->view.sat_pass = satellite_pass_up(sm);	// every satellite update ends here (or in tune, which comes here)
	sm->view.sat_session = sm->satellite_session && sm->satellite_view.tracking && satellite_same_channel(sm);
	sm->view.sat_index = sm->satellite_view.index;
	sm->view.sat_dual_paused = sm->satellite_dual_paused;
#endif
	sm->serial++;
}

void radio_settings_default(radio_settings_t *s)
{
	memset(s, 0, sizeof(*s));
	s->tot_s = RADIO_TOT_DEFAULT_S;
	s->tot_warn_s = 10;
	s->bcl = RADIO_BCL_OFF;
	s->scan_resume = SCAN_RESUME_CARRIER;
	s->scan_hold_s = RADIO_SCAN_HOLD_S;
	s->scan_delay_ms = RADIO_SCAN_DELAY_MS;
	s->scan_dwell_ms = RADIO_SCAN_DWELL_MS;
	s->dual_delay_ms = RADIO_DUAL_DELAY_MS;
	s->beep_level = 50;
	s->key_beep = true;
	s->talk_permit = true;
	s->vox = RADIO_VOX_OFF;
	s->vox_level = 5;
	s->vox_tail_ms = 1500;
	s->rx_save = 0;		// off until the board's receiver sleep is verified on the bench
	s->rx_save_idle_s = 10;
	s->battery_off_s = 0;
	// A radio on vehicle power leaves its screen on (the menu's "Never"): it is read at a glance while driving, and
	// there is no battery to save. A handheld dims after 30 s and goes dark after 2 minutes.
	// This is keyed on the radio having no battery, so it holds for every mobile, the ones added later included:
	// don't make it a per-board opt-in (`CAP_NO_BATTERY` already says which radios these are). It is only the
	// default, and it is overridden two ways: the user picks any dim and off pair in Settings > Display > Backlight
	// Dim/Off, and once a value is stored (settings_t.rs_stored) that is what the radio starts with instead. A board
	// that needs to differ should say why here rather than add a flag of its own
	bool fixed_supply = !board_has_battery();
	s->backlight_dim_s = fixed_supply ? 0 : 30;
	s->backlight_off_s = fixed_supply ? 0 : 120;
	s->reply_s = RADIO_REPLY_CODEPLUG;
	s->roam_rssi_dbm = -105;	// ROAM_RSSI_DEFAULT
	s->roam_hyst_db = 6;		// ROAM_HYST_DEFAULT
	s->roam_probe = 0;		// passive: no automatic transmission (P7)
	s->roam_check_s = 0;
	s->roam_beacon_s = 60;		// ROAM_BEACON_DEFAULT_S: the common setting of networked repeaters
	s->roam_beacon_len_s = 4;	// ROAM_BEACON_LEN_DEFAULT
	s->roam_survey = 1;		// listening only (P7 allows it): the survey of the synchronized beacon window
	s->rpt_beacon = false;		// transmits: off until the user turns it on (P7)
	s->sfr_rx = 0;			// DMR_SFR_RX_REPEATER
	s->sfr_cwid = 0;		// transmits: off until the user turns it on
}

static void activity(radio_sm_t *sm, uint32_t now_ms)
{
	sm->activity_ms = now_ms;
#if CONFIG_BEEP
	beep_warm(now_ms);	// a sound may follow: the amplifier up now (a board with a speaker hang)
#endif
}

// Whether a voice stream (DMR or P25) owns the PCM audio: beeps are mixed into it
static inline bool voice_streaming(void)
{
	bool on = false;
#if CONFIG_DMR
	on = ambeVoiceStreaming();
#endif
#if CONFIG_P25 && CONFIG_IMBE
	on = on || p25VoiceStreaming();
#endif
#if CONFIG_M17
	on = on || radio_m17_streaming();	// its own stream, mixing beeps in (radio_m17_set_mixer)
#endif
	return on;
}

#if CONFIG_BEEP
// The level a beep plays at, and whether it is mixed into the voice stream (running) or has its own stream
#if CONFIG_VOICE_PROMPTS
// Prompts the radio starts by itself wait for the speaker (say_due_poll), and are dropped after this long
#define RADIO_SAY_DUE_MS	30000u
#define SAY_DUE_NONE		0x00u
#define SAY_DUE_SCAN		0x01u	// level 2: the channel a scan stopped on
#define SAY_DUE_CALLER		0x02u	// level 3: the caller of the call that ended
#if CONFIG_DMR || CONFIG_AIR
static void say_caller_take(radio_sm_t *sm, uint32_t now_ms);
#endif
#endif

static uint8_t beep_level_now(const radio_sm_t *sm)
{
	uint8_t level = sm->set.beep_level;
	const hal_radio_t *r = board.radio;
	if (r == NULL) {
		return level;
	}
	int16_t vol = sm->volume_sent;
	if (r->volume == NULL) {
		// An analog knob the MCU only reads: the knob scales the beep like the voice after it
		if (r->volume_db10 == NULL) {
			return level;
		}
		vol = sm->view.volume_knob;
	} else if (!r->volume_pcm) {
		return radio_beep_level(level, vol);
	}
	if (r->volume_db10 != NULL && vol > 0) {
		// The volume scales the beep in the speaker path: above the cap step, softer by the gain added there
		level = radio_beep_pcm_level(level, r->volume_db10((uint8_t)vol),
					     r->volume_db10(radio_volume_percent(RADIO_BEEP_VOLUME_STEP)));
	}
	return level;
}

static bool beep_shared_now(void)
{
	return voice_streaming();
}
#endif

// A beep at the settings' level: mixed into the voice stream when one runs, else on its own stream
static void beep(radio_sm_t *sm, uint8_t b)
{
#if CONFIG_BEEP
	if (radio_tone_off(sm->set.tones_off, b)) {
		return;		// Settings > Sound turned it off (the codeplug's settings area)
	}
	beep_play((beep_t)b, beep_level_now(sm), beep_shared_now());
#else
	(void)sm;
	(void)b;
#endif
}

// --- Signaling tones (sigtone.h, docs/spec/radio-features.md 4.3) ---

_Static_assert(SIG_EV_COUNT == 3, "radio_settings_t.sig_* hold three events");
_Static_assert(SIG_STEPS == 10, "radio_settings_t.sig_hz / sig_ms hold ten steps");

// Where the event's tone goes on this channel's mode (sig_out_t). sig_dmr is every digital mode's (DMR, P25, NXDN,
// YSF, M17), and in Crucible a digital mode's tones are local only (docs/crucible/signaling-tones-digital.md 3.2): an
// on air or speaker + air output, stored by older firmware or another tool, plays on the speaker. FM keeps all five
static uint8_t sig_out(const radio_sm_t *sm, sig_event_t ev)
{
#if CONFIG_SIG_TONES
	if (sm->view.ch.mode == RADIO_MODE_FM) {
		return sm->set.sig_fm[ev];
	}
	uint8_t out = sm->set.sig_dmr[ev];
	return out == SIG_OUT_AIR || out == SIG_OUT_BOTH ? SIG_OUT_LOCAL : out;
#else
	(void)sm;
	(void)ev;
	return SIG_OUT_DEFAULT;	// built without the chains: the radio's own sounds
#endif
}

// Whether the event's tone sounds on the speaker instead of the radio's own: the setting says so, on a channel that
// allows beeps
static bool sig_local_on(const radio_sm_t *sm, sig_event_t ev)
{
	return CONFIG_BEEP && !sm->view.ch.no_beep && sig_out_local(sig_out(sm, ev));
}

// The event's tone on the speaker
static void sig_local(radio_sm_t *sm, sig_event_t ev)
{
#if CONFIG_BEEP && CONFIG_SIG_TONES
	beep_seg_t seg[SIG_STEPS];
	uint8_t n = sig_chain(sm->set.sig_hz[ev], sm->set.sig_ms[ev], ev, seg);
	beep_play_custom(seg, n, beep_level_now(sm), beep_shared_now());
#else
	(void)sm;
	(void)ev;
#endif
}

#if CONFIG_DMR_DATA_CORE
static void data_kv_load(void);
#endif

// The keys of the codeplug's settings area the radio core holds (radio_keys.h), read at start, on a reload (a codeplug
// written) and whenever codeplug_kv_serial() moves on (a key written by the menu or the debug link). No copy of the
// area in RAM: a read is a few bytes of flash, and only on those events
static uint8_t kv_seen;		// codeplug_kv_serial() at the last load

// The Settings > Sound tones' keys over s->tones_off, the radio's own copy (docs/spec/codeplug-settings.md 5.2): true
// if one changed it
_Static_assert(RADIO_TONES_MASK <= (SETTINGS_TONES_OFF_MASK >> SETTINGS_TONES_OFF_SHIFT), "the tones fit sound_flags");
static bool tones_apply(radio_settings_t *s)
{
	radio_tones_t t;
	radio_tones_unpack(s->tones_off, &t);
	if (!codeplug_keys_apply(radio_tone_rows, RADIO_TONE_ROWS_N, &t)) {
		return false;
	}
	s->tones_off = radio_tones_pack(&t);
	return true;
}

#if CONFIG_SIG_TONES
// The signaling tones' records over s->sig_*, the radio's own copy: one walk over their keys. A record the setting can't
// take reads as absent (sig_rec_decode). True if one changed
static bool sig_apply(radio_settings_t *s)
{
	bool changed = false;
	codeplug_kv_cursor_t c;
	uint16_t key;
	uint8_t v[SIG_REC_LEN];
	int len;
	codeplug_kv_begin(&c, CODEPLUG_KEY_SIG_BEGIN, CODEPLUG_KEY_SIG_BEGIN + SIG_EV_COUNT - 1);
	while ((len = codeplug_kv_next(&c, &key, v, sizeof(v))) >= 0) {
		sig_event_t ev = (sig_event_t)(key - CODEPLUG_KEY_SIG_BEGIN);
		sig_rec_t r, now;
		uint8_t a[SIG_REC_LEN], b[SIG_REC_LEN];
		radio_sig_get(s, ev, &now);
		if (sig_rec_decode(v, len, ev, &r)) {
			sig_rec_encode(&r, a);	// compared as stored: the struct has padding
			sig_rec_encode(&now, b);
			if (memcmp(a, b, sizeof a) != 0) {
				radio_sig_put(s, ev, &r);
				changed = true;
			}
		}
	}
	return changed;
}
#endif

static void radio_to_settings(const radio_settings_t *s, uint32_t now_ms);

static void kv_load(radio_sm_t *sm, uint32_t now_ms)
{
	kv_seen = codeplug_kv_serial();
	bool sig = false;
#if CONFIG_SIG_TONES
	sig = sig_apply(&sm->set);
#endif
	if (tones_apply(&sm->set) || sig) {
		changed(sm);	// published with the settings (radio_get_settings): the menu shows it
		radio_to_settings(&sm->set, now_ms);	// the radio's own copy follows the key
	}
#if CONFIG_DMR_DATA_CORE
	data_kv_load();
#endif
}

// The TX time-out in effect (FM and DMR): the channel's own from the codeplug, or the radio's (settings, 180 s by
// default) when the channel's is 0 (builtin channels and the VFO too)
static void apply_tot(radio_sm_t *sm)
{
	uint16_t t = sm->view.ch.tot_s;
	sm->view.tot_s = t != 0 ? t : sm->set.tot_s;
}

static uint8_t master_power = SETTINGS_UNSET8;	// the settings' power for "default" channels
// The radio task's copy of the settings for the few places that read more than one field (data_init, cw_begin,
// reload). Static: off the radio task's stack; one copy, since none of them calls another (RAM is tight on some radios)
static settings_t st_copy;

static uint8_t default_power(void)
{
	if (board.power_count == 0) {
		return 0;
	}
	if (master_power < board.power_count) {
		return master_power;
	}
	return board.power_default < board.power_count ? board.power_default : board.power_count - 1;
}

// The channel's stored FM squelch (codeplug.h CODEPLUG_SQUELCH_*), or the radio default where it has none: a digital
// channel, the VFO, or 0. The codeplug's 1-21 is qdmr's 1-10 doubled; the radio's control stops at RADIO_SQUELCH_MAX.
// Always open is level 0. From lyra XE1POC's channel-squelch patch (74f8f0f3, CREDITS.md)
static uint8_t channel_squelch(const radio_sm_t *sm)
{
	const channel_t *ch = &sm->view.ch;
	if (sm->view.vfo || ch->mode != RADIO_MODE_FM || ch->squelch == CODEPLUG_SQUELCH_DEFAULT ||
	    ch->squelch > CODEPLUG_SQUELCH_OPEN) {
		return sm->base_squelch;
	}
	if (ch->squelch == CODEPLUG_SQUELCH_OPEN) {
		return 0;
	}
	uint8_t level = (uint8_t)((ch->squelch + 1u) / 2u);
	return level > RADIO_SQUELCH_MAX ? RADIO_SQUELCH_MAX : level;
}

static uint8_t channel_power(const channel_t *ch)
{
	if (ch->power == CODEPLUG_POWER_DEFAULT || ch->power >= board.power_count) {
		return default_power();
	}
	return ch->power;
}

bool radio_view_wakes(const radio_view_t *v)
{
	if (v->hotspot) {
		return false;		// the host's traffic
	}
	if (v->sat_pass) {
		return true;		// a pass: the sky plot and countdown stay readable whatever the squelch does
	}
	switch (v->state) {
	case RS_TX:
		return !v->tx_auto;
	case RS_TX_DENIED:
		return true;		// PTT held: the screen says why
	case RS_RX:
		if (v->bcast) {
			return false;	// a broadcast program plays on: not something new to look at
		}
#if CONFIG_DMR
		if (v->ch.mode == RADIO_MODE_DMR) {
			return v->dmr.state == RDMR_RX;	// a call that plays; not data or a call we don't play
		}
#endif
#if CONFIG_P25
		if (v->ch.mode == RADIO_MODE_P25) {
			return (v->p25.flags & RADIO_P25_PLAYED) != 0;
		}
#endif
#if CONFIG_NXDN
		if (v->ch.mode == RADIO_MODE_NXDN) {
			return (v->nxdn.flags & RADIO_NXDN_PLAYED) != 0;
		}
#endif
#if CONFIG_YSF
		if (v->ch.mode == RADIO_MODE_YSF) {
			return (v->ysf.flags & RADIO_YSF_PLAYED) != 0;
		}
#endif
#if CONFIG_M17
		if (v->ch.mode == RADIO_MODE_M17) {
			return (v->m17.flags & RADIO_M17_PLAYED) != 0;
		}
#endif
#if CONFIG_DSTAR
		if (v->ch.mode == RADIO_MODE_DSTAR) {
			return (v->dstar.flags & RADIO_DSTAR_PLAYED) != 0;
		}
#endif
		return true;		// FM: the squelch opened, something plays
	default:
		return false;
	}
}

static bool same_tone(const subtone_t *a, const subtone_t *b)
{
	return a->type == b->type && (a->type == TONE_NONE || a->value == b->value);
}

#if CONFIG_REPEATER_OPERATION
static bool tx_held(const radio_sm_t *sm);

// The operation overlays a saved repeater pair (radio-features.md 6.3). Only conventional FM and DMR
// qualify, and only FM can reverse. The derived frequencies must both be usable on this board.
static bool repeater_allowed(const radio_sm_t *sm, uint8_t operation)
{
	const channel_t *ch = &sm->view.ch;
	if (tx_held(sm) || sm->view.split != RADIO_SPLIT_OFF || sm->view.vfo || !sm->have_channels ||
	    sm->view.channel_number == 0 || ch->rx_only ||
	    ch->kind != CODEPLUG_KIND_NONE || ch->mode != sm->base_mode || sm->base_tx_hz == 0 ||
	    sm->base_tx_hz == sm->base_rx_hz || radio_listen_band(sm->base_rx_hz)) {
		return false;
	}
	bool fm = CONFIG_FM && ch->mode == RADIO_MODE_FM;
	bool dmr = false;
#if CONFIG_DMR
	dmr = ch->mode == RADIO_MODE_DMR && !sm->dmr_killed && !ch->dmo &&
	      !(ch->sfr_flag1 & SFR_CHANNEL_FLAG1_ENABLED);
#endif
	uint32_t rx = operation == RADIO_REPEATER_REVERSE ? sm->base_tx_hz : sm->base_rx_hz;
	return (fm || (dmr && operation == RADIO_REPEATER_TALKAROUND)) &&
	       board_in_band(rx, false) && !radio_listen_band(rx) &&
	       board_in_band(sm->base_rx_hz, true) && tx_limit_allows(sm->base_rx_hz);
}

static void repeater_apply(radio_sm_t *sm, uint8_t operation)
{
	channel_t *ch = &sm->view.ch;
	if (sm->view.repeater_operation == RADIO_REPEATER_NORMAL) {
		sm->repeater_rx_tone = ch->rx_tone;
		sm->repeater_tx_tone = ch->tx_tone;
	}
	sm->view.repeater_operation = operation;
	ch->rx_hz = operation == RADIO_REPEATER_REVERSE ? sm->base_tx_hz : sm->base_rx_hz;
	ch->tx_hz = operation == RADIO_REPEATER_NORMAL ? sm->base_tx_hz : sm->base_rx_hz;
	ch->rx_tone = sm->repeater_rx_tone;
	ch->tx_tone = sm->repeater_tx_tone;
	if (operation == RADIO_REPEATER_REVERSE) {
		ch->rx_tone = sm->base_tx_tone;
		ch->tx_tone = sm->base_rx_tone;
	} else if (operation == RADIO_REPEATER_TALKAROUND) {
		ch->rx_tone = sm->base_rx_tone;
		ch->tx_tone = sm->base_rx_tone.type == TONE_NONE ? sm->base_tx_tone : sm->base_rx_tone;
	}
}
#endif

// The split's frequencies and tones in the view, from the channel's own (radio-features.md 6.3): reverse swaps them;
// talkaround transmits on the RX frequency with the RX tone, so the radios listening to the repeater's output open,
// or the TX tone when the channel has no RX tone
static void split_apply(radio_sm_t *sm)
{
	channel_t *ch = &sm->view.ch;
	uint8_t s = sm->view.split;
	ch->rx_hz = sm->base_rx_hz;
	ch->tx_hz = sm->base_tx_hz;
	ch->rx_tone = sm->base_rx_tone;
	ch->tx_tone = sm->base_tx_tone;
	if (s != RADIO_SPLIT_OFF) {
		ch->tx_hz = sm->base_rx_hz;
		if (s == RADIO_SPLIT_REVERSE) {
			ch->rx_hz = sm->base_tx_hz;
			ch->rx_tone = sm->base_tx_tone;
			ch->tx_tone = sm->base_rx_tone;
		} else if (sm->base_rx_tone.type != TONE_NONE) {
			ch->tx_tone = sm->base_rx_tone;
		}
	}
}

// No reverse on DMR (radio-features.md 6.3): the stack frames for a repeater whenever the frequencies differ, and a
// radio heard on the repeater's output couldn't answer, with no repeater sync there. A channel made DMR for now
// goes back to the repeater
#if CONFIG_DMR
static void split_dmr(radio_sm_t *sm)
{
	if (sm->view.split == RADIO_SPLIT_REVERSE && sm->view.ch.mode == RADIO_MODE_DMR) {
		sm->view.split = RADIO_SPLIT_OFF;
		split_apply(sm);
	}
}
#endif

// Recompute the temporary flags. Bandwidth and tones count against the channel's own values; in the VFO they are
// the VFO's settings, never temporary. Talkaround and reverse move the tones and are never saved: no tone flags then
static void set_temporary(radio_sm_t *sm)
{
	bool repeater = false;
#if CONFIG_REPEATER_OPERATION
	repeater = sm->view.repeater_operation != RADIO_REPEATER_NORMAL;
#endif
	uint8_t t = 0;
	if (sm->temp_power) {
		t |= RADIO_TEMP_POWER;
	}
	if (sm->temp_squelch) {
		t |= RADIO_TEMP_SQUELCH;
	}
	if (!sm->view.vfo) {
		bool tones = sm->view.split == RADIO_SPLIT_OFF;
		if (sm->view.ch.bw != sm->base_bw) {
			t |= RADIO_TEMP_BW;
		}
		if (tones && !repeater && !same_tone(&sm->view.ch.tx_tone, &sm->base_tx_tone)) {
			t |= RADIO_TEMP_TX_TONE;
		}
		if (tones && !repeater && !same_tone(&sm->view.ch.rx_tone, &sm->base_rx_tone)) {
			t |= RADIO_TEMP_RX_TONE;
		}
		if (sm->view.ch.mode != sm->base_mode) {
			t |= RADIO_TEMP_MODE;
		}
		if (sm->view.ch.mode == RADIO_MODE_DMR) {
			if (sm->view.ch.color_code != sm->base_cc) {
				t |= RADIO_TEMP_CC;
			}
			if (sm->temp_ts != 0) {
				t |= RADIO_TEMP_TS;
			}
		}
	}
	sm->view.temp = t;
	sm->view.temporary = t != 0 || repeater || sm->view.split != RADIO_SPLIT_OFF;
	// A duplex channel of its own frequencies: not the VFO (its offset is its own setting), a trunked channel (the
	// system says where: DMR Tier III or P25)
	sm->view.split_ok = !sm->view.vfo && !sm->view.ch.rx_only && !codeplug_kind_trunked(sm->view.ch.kind) &&
			    sm->base_tx_hz != 0 && sm->base_tx_hz != sm->base_rx_hz;
#if CONFIG_DMR_TRUNK
	sm->view.split_ok = sm->view.split_ok && !sm->t3_tagged;
#if CONFIG_REPEATER_OPERATION
	// One at a time: the Talkaround and Reverse keys (repeater_operation) or the Talkaround/Rev key (split)
	sm->view.split_ok = sm->view.split_ok && !repeater;
#endif
#endif
}

// Back to the channel's own settings. Returns whether the receiver needs retuning (bandwidth, RX tone, mode, color
// code or timeslot changed: tune() also reconfigures the DMR call stack)
static bool clear_temporary(radio_sm_t *sm)
{
	bool retune = (sm->view.temp & (RADIO_TEMP_BW | RADIO_TEMP_RX_TONE | RADIO_TEMP_MODE | RADIO_TEMP_CC |
					RADIO_TEMP_TS)) != 0 || sm->view.split != RADIO_SPLIT_OFF;
#if CONFIG_REPEATER_OPERATION
	if (sm->view.repeater_operation != RADIO_REPEATER_NORMAL) {
		repeater_apply(sm, RADIO_REPEATER_NORMAL);
		retune = true;
	}
#endif
	if (sm->view.split != RADIO_SPLIT_OFF) {
		sm->view.split = RADIO_SPLIT_OFF;
		if (!sm->view.vfo) {	// the VFO just loaded has its own
			split_apply(sm);
		}
	}
	sm->temp_power = false;
	sm->temp_squelch = false;
	sm->temp_ts = 0;
	sm->ts_pending = 0;
	sm->view.power = channel_power(&sm->view.ch);
	if (!sm->view.vfo) {
		sm->view.ch.bw = sm->base_bw;
		sm->view.ch.rx_tone = sm->base_rx_tone;
		sm->view.ch.tx_tone = sm->base_tx_tone;
		sm->view.ch.mode = sm->base_mode;
		sm->view.ch.color_code = sm->base_cc;
		sm->view.ch.timeslot = sm->base_ts;
	}
	sm->view.squelch = channel_squelch(sm);	// with the channel's own mode back
	set_temporary(sm);
	return retune;
}

#if (CONFIG_SCAN && CONFIG_DUAL_WATCH) || CONFIG_RADIO_DETOUR
// The channel's changes for now, as they are while the receiver is on it. Always inlined: dual watch's callers then
// build as they would with the body written in them, so the detour costs nothing in a build without it
static inline __attribute__((always_inline)) void keep_save(radio_sm_t *sm, radio_dual_keep_t *k)
{
	const channel_t *ch = &sm->view.ch;
	k->valid = true;
	k->temp_power = sm->temp_power;
	k->power = sm->view.power;
	k->temp_squelch = sm->temp_squelch;
	k->squelch = sm->view.squelch;
	k->temp_ts = sm->temp_ts;
	k->bw = ch->bw;
	k->mode = ch->mode;
	k->color_code = ch->color_code;
	k->timeslot = ch->timeslot;
	k->rx_tone = ch->rx_tone;
	k->tx_tone = ch->tx_tone;
#if CONFIG_REPEATER_OPERATION
	k->repeater_operation = sm->view.repeater_operation;
	if (k->repeater_operation != RADIO_REPEATER_NORMAL) {
		k->repeater_rx_hz = sm->base_rx_hz;
		k->repeater_tx_hz = sm->base_tx_hz;
		k->repeater_channel = sm->view.channel_number;
		k->repeater_rx_tone = sm->repeater_rx_tone;
		k->repeater_tx_tone = sm->repeater_tx_tone;
	}
#endif
	k->split = sm->view.split;
#if CONFIG_DMR
	k->manual = sm->manual && sm->manual_ch == sm->view.channel_number && sm->manual_vfo == sm->view.vfo;
	k->manual_id = sm->manual_id;
	k->manual_private = sm->manual_private;
	k->manual_ts = sm->manual_ts;
	k->hear_all_latch = sm->hear_all_latch && sm->latch_ch == sm->view.channel_number &&
			    sm->latch_vfo == sm->view.vfo;
#endif
}

// ... and back on it (the channel or the VFO just loaded, not tuned yet)
static inline __attribute__((always_inline)) void keep_load(radio_sm_t *sm, const radio_dual_keep_t *k)
{
	if (!k->valid) {
#if CONFIG_DMR
		// Nothing kept for this side: no talk target or hear all latch. A retune between two air channels keeps
		// them (tune), so without this one side's latch would carry to the other
		sm->manual = false;
		sm->hear_all_latch = false;
#endif
		return;
	}
	if (k->temp_power) {
		sm->temp_power = true;
		sm->view.power = k->power;
	}
	if (k->temp_squelch) {
		sm->temp_squelch = true;
		sm->view.squelch = k->squelch;
	}
	if (!sm->view.vfo) {	// the VFO keeps its own settings
		channel_t *ch = &sm->view.ch;
		if (k->split != RADIO_SPLIT_OFF && sm->view.split_ok) {	// split_ok as the channel just loaded is (a
			sm->view.split = k->split;	// codeplug write may have made it simplex). Before the tones: a
							// tone chosen for now under the split stays
			split_apply(sm);
		}
		ch->bw = k->bw;
		ch->mode = k->mode;
		ch->color_code = k->color_code;
		ch->timeslot = k->timeslot;
		ch->rx_tone = k->rx_tone;
		ch->tx_tone = k->tx_tone;
		sm->temp_ts = k->temp_ts;
#if CONFIG_REPEATER_OPERATION
		if (k->repeater_operation != RADIO_REPEATER_NORMAL) {
			ch->rx_tone = sm->base_rx_tone;
			ch->tx_tone = sm->base_tx_tone;
			if (k->repeater_channel == sm->view.channel_number &&
			    k->repeater_rx_hz == sm->base_rx_hz && k->repeater_tx_hz == sm->base_tx_hz) {
				ch->rx_tone = k->repeater_rx_tone;
				ch->tx_tone = k->repeater_tx_tone;
				if (repeater_allowed(sm, k->repeater_operation)) {
					repeater_apply(sm, k->repeater_operation);
					ch->rx_tone = k->rx_tone;
					ch->tx_tone = k->tx_tone;
				}
			}
		}
#endif
	}
	set_temporary(sm);
#if CONFIG_DMR
	sm->manual = k->manual;
	sm->manual_id = k->manual_id;
	sm->manual_private = k->manual_private;
	sm->manual_ts = k->manual_ts;
	sm->manual_ch = sm->view.channel_number;
	sm->manual_vfo = sm->view.vfo;
	sm->hear_all_latch = k->hear_all_latch;
	sm->latch_ch = sm->view.channel_number;
	sm->latch_vfo = sm->view.vfo;
#endif
}
#endif

// RX tone squelch: whether the tone counts as heard, debounced. Always heard when the channel sets no RX tone
// (DMR channels never use one)
static bool tone_needed(const radio_sm_t *sm)
{
	if (sm->view.am || sm->view.bcast) {
		return false;	// AM and broadcast: sub-audio ignored
	}
	return sm->view.ch.rx_tone.type != TONE_NONE && sm->view.ch.mode == RADIO_MODE_FM;
}

static void follow_tone(radio_sm_t *sm, bool raw)
{
	bool needed = tone_needed(sm);
	if (!needed) {
		raw = true;
	}
	if (raw == sm->view.tone_ok) {
		sm->tone_count = 0;
		return;
	}
	sm->tone_count++;
	if (!needed || sm->tone_count >= (raw ? RADIO_TONE_ON_POLLS : RADIO_TONE_OFF_POLLS)) {
		sm->view.tone_ok = raw;
		sm->tone_count = 0;
		changed(sm);
	}
}

// After a retune, or with a new RX tone: nothing heard yet (or no tone needed)
static void reset_tone(radio_sm_t *sm)
{
	sm->view.tone_ok = !tone_needed(sm);
	sm->tone_count = 0;
}

// The APRS job's phases (aprs_phase)
enum { APRS_RF_OFF = 0, APRS_RF_LISTEN, APRS_RF_KEYUP, APRS_RF_SEND };

// A broadcast station is listened to, not squelched: the state stays RX (so the screen shows the level; the LED stays
// off, outputs()) whatever the signal, and the audio plays. A scan keeps the squelch to stop on stations
static bool bcast_listening(const radio_sm_t *sm)
{
#if CONFIG_BCAST_FM
	bool own_rx = true;	// an APRS job has the channel receiver on its own frequency
#if CONFIG_APRS_AFSK
	own_rx = sm->aprs_phase == APRS_RF_OFF;
#endif
#if CONFIG_SCAN
	if (scan_on(&sm->scan)) {
		return false;
	}
#endif
	return own_rx && sm->view.bcast && !sm->view.bcast_fault;
#else
	(void)sm;
	return false;
#endif
}

static bool ptt_line_stuck(void)
{
	return board.input != NULL && board.input->ptt_line_stuck != NULL && board.input->ptt_line_stuck();
}

// The LEDs' timed signals over what the state shows (RADIO_LED_*_MS). A stuck PTT line flashes red and green fast.
// A deny flashes red, green, ... once: a radio without a screen has no other way to say PTT was refused. While the
// radio waits for a repeater to wake, red shows each wake-up burst going out, not the whole wait, which is mostly
// listening
static void led_signals(radio_sm_t *sm, bool *red, bool *green)
{
	uint32_t now = sm->led_now;
	bool timed = false;
	if (ptt_line_stuck()) {
		*red = ((now / RADIO_LED_STUCK_STEP_MS) & 1u) == 0;	// until the power cycle that releases it
		*green = !*red;
		sm->led_timed = true;
		return;
	}
	if (sm->deny_led) {
		uint32_t step = (now - sm->deny_led_ms) / RADIO_LED_DENY_STEP_MS;
		// A new transmission ends the flash: red then shows the air (or the wake-up bursts), not the refusal before
		if (step < RADIO_LED_DENY_STEPS && sm->view.state != RS_TX) {
			*red = (step & 1u) == 0;
			*green = !*red;
			sm->led_timed = true;
			return;
		}
		sm->deny_led = false;
	}
#if CONFIG_DMR
	bool waking = sm->view.state == RS_TX && sm->view.ch.mode != RADIO_MODE_FM && !sm->hotspot &&
		(sm->view.dmr.state == RDMR_TX_WAIT || sm->view.dmr.state == RDMR_TX_PERMIT);
	if (sm->wake_led && now - sm->wake_led_ms >= RADIO_LED_WAKE_MS) {
		sm->wake_led = false;
	}
	if (waking) {
		*red = sm->wake_led;
		timed = sm->wake_led;
	}
#endif
#if CONFIG_SCAN
	// Dual watch is a way of listening, not a scan: it runs for as long as the radio is on
	if ((board.caps & CAP_LED_SCAN_FLASH) != 0 && !*red && !*green &&
	    (sm->scan.kind == SCAN_ZONE || sm->scan.kind == SCAN_VFO)) {
		*green = (now / RADIO_LED_SCAN_STEP_MS & 1u) == 0;
		timed = true;
	}
#endif
	sm->led_timed = timed;
}

static void deny_led_start(radio_sm_t *sm)
{
	sm->deny_led = true;
	sm->deny_led_ms = sm->led_now;
}

// A channel of a kind the radio doesn't run (docs/spec/channel-modes.md 6): tuned to its frequency but silent, never
// scanned and never keyed, whatever its record says. A built kind's mode module took its channel when it was read
// (channel_read), which gave it the mode's own: P25, NXDN or YSF. A Tier III channel runs on its record's DMR (the
// trunking engine follows its system)
static bool parked(const channel_t *ch)
{
	if (ch->kind == CODEPLUG_KIND_NONE) {
		return false;
	}
	if (!codeplug_kind_built(ch->kind)) {
		return true;
	}
	if (ch->kind == CODEPLUG_KIND_DMR_AES)
		return ch->mode != RADIO_MODE_DMR;
	return ch->kind != CODEPLUG_KIND_DMR_TRUNK && ch->mode != RADIO_MODE_P25 && ch->mode != RADIO_MODE_NXDN &&
	       ch->mode != RADIO_MODE_YSF && ch->mode != RADIO_MODE_M17 && ch->mode != RADIO_MODE_DSTAR;
}

// Channel number from the codeplug as the radio runs it: the mode module of its kind takes it
static bool channel_read(uint16_t number, channel_t *ch)
{
	if (!codeplug_channel(number, ch)) {
		return false;
	}
#if CONFIG_P25
	radio_p25_take(ch);
#endif
#if CONFIG_NXDN
	radio_nxdn_take(ch);
#endif
#if CONFIG_YSF
	radio_ysf_take(ch);
#endif
#if CONFIG_M17
	radio_m17_take(ch);
#endif
#if CONFIG_DSTAR
	radio_dstar_take(ch);
#endif
	return true;
}

// Speaker and LEDs follow the state; only changes go to the board
// FM: the board's speaker path follows the squelch (or the monitor). DMR voice goes out as PCM from the vocoder
// (core/dmr/ambe routes the speaker itself), except with a modem that plays the voice itself (CAP_MODEM_VOICE): its
// voice reaches the speaker through the board's path, open while a call is played. The green LED shows a call played
// A mode search runs: its try is what the receiver does, and nothing may transmit
static inline bool mode_searching(const radio_sm_t *sm)
{
#if CONFIG_MODE_SEARCH
	return mode_search_running(&sm->mode_search);
#else
	(void)sm;
	return false;
#endif
}

static void outputs(radio_sm_t *sm)
{
	bool tx = sm->view.state == RS_TX;
	bool fm = sm->view.ch.mode == RADIO_MODE_FM && !sm->hotspot && !parked(&sm->view.ch);
#if CONFIG_P25_PARROT
	fm = fm && !sm->p25_parrot;
#endif
#if CONFIG_MIC_TEST
	fm = fm && !sm->mic_test;
#endif
	bool open = !tx && fm && (sm->view.monitor || sm->view.state == RS_RX || (sm->view.state == RS_TX_DENIED && sm->deny_rx));
	bool green = open;
	bool digital_rx = false;
#if CONFIG_P25
	if (sm->view.ch.mode == RADIO_MODE_P25 && !tx && sm->view.state == RS_RX &&
	    (sm->view.p25.flags & RADIO_P25_PLAYED) != 0) {
		green = true;
		digital_rx = true;
		// The modem's stream (or, on a Phase 2 voice channel, its voice) reaches the speaker through the board's path
		open = radio_p25_speaker_path(sm->view.p25.p2);
	}
#endif
#if CONFIG_NXDN
	if (sm->view.ch.mode == RADIO_MODE_NXDN && !tx && sm->view.state == RS_RX &&
	    (sm->view.nxdn.flags & RADIO_NXDN_PLAYED) != 0) {
		green = true;
		digital_rx = true;
		open = radio_nxdn_modem_voice();	// the modem's voice reaches the speaker through the board's path
	}
#endif
#if CONFIG_YSF
	if (sm->view.ch.mode == RADIO_MODE_YSF && !tx && sm->view.state == RS_RX &&
	    (sm->view.ysf.flags & RADIO_YSF_PLAYED) != 0) {
		green = true;
	}
#endif
#if CONFIG_M17
	if (sm->view.ch.mode == RADIO_MODE_M17 && !tx && sm->view.state == RS_RX &&
	    (sm->view.m17.flags & RADIO_M17_PLAYED) != 0) {
		green = true;
	}
#endif
#if CONFIG_DSTAR
	if (sm->view.ch.mode == RADIO_MODE_DSTAR && !tx && sm->view.state == RS_RX &&
	    (sm->view.dstar.flags & RADIO_DSTAR_PLAYED) != 0) {
		green = true;
	}
#endif
#if CONFIG_DMR
	if (!fm && !tx && sm->view.state == RS_RX && sm->view.dmr.state == RDMR_RX) {
		green = true;
		digital_rx = true;
		open = !sm->hotspot && board_modem_voice();
	}
	if ((sm->hotspot || sm->sfr_rpt) && board.dmr != NULL && board.dmr->is_transmitting()) {
		tx = true;
	}
#endif
#if RADIO_SM_CW
	if (sm->cw_phase != 0) {
		tx = true;	// a CW ID
	}
#endif
	// Receive audio from a signal, for a board whose own noise reaches the audio only with a carrier present: on
	// before the speaker opens, off after it closes. The green LED's state before any LED pattern; a beep alone never
	// sets it
	if (mode_searching(sm)) {
		open = green = digital_rx = false;	// the speaker stays closed until it knows
	}
	bool rx_open_change = board.radio->rx_open != NULL && sm->rx_open_out != (int8_t)green;
	if (rx_open_change && green) {
		sm->rx_open_out = 1;
		board.radio->rx_open(true);
	}

	// The broadcast receiver plays instead of the channel receiver while the channel is a broadcast one
	bool bcast = false;
#if CONFIG_BCAST_FM
	bcast = sm->view.bcast;
	// A refused PTT silences the station as it closes an FM channel's open squelch (open above), unless a call goes on
	// playing through it (deny_rx); Monitor still plays it (#1130)
	bool bcast_play = bcast && !tx && bcast_listening(sm) && (sm->view.state != RS_TX_DENIED || sm->deny_rx);
	if (sm->bcast_on && sm->bcast_audio_out != (int8_t)((open || bcast_play) && bcast)) {
		sm->bcast_audio_out = (int8_t)((open || bcast_play) && bcast);
		board.bcast->audio((open || bcast_play) && bcast);
	}
#endif
	bool spk = open && !bcast;
	bool muted = false;
#if CONFIG_APRS_RX
	// APRS > Mute APRS audio: on the APRS frequency the speaker stays silent, the LED and the decoder go on. Monitor
	// (the squelch held open) still plays it, to listen on purpose. A board with speaker_mute keeps the receive audio
	// path open for its decoder; otherwise the path closes. The board's mute follows the frequency, not the squelch, so
	// the amplifier never opens for a moment when the squelch closes, before audio(false)
	bool on_aprs = !sm->view.monitor && fm && sm->view.ch.rx_hz == aprs_mute_hz();
	muted = spk && on_aprs;
	if (board.radio->speaker_mute != NULL) {
		if (sm->speaker_mute_out != (int8_t)on_aprs) {
			sm->speaker_mute_out = (int8_t)on_aprs;
			board.radio->speaker_mute(on_aprs);
		}
	} else if (muted) {
		spk = false;
	}
#endif
	(void)muted;	// read only by APRS receive and dual watch
	if (sm->audio_out != (int8_t)spk) {
		sm->audio_out = (int8_t)spk;
		board.radio->audio(spk);
	}
	if (rx_open_change && !green) {
		sm->rx_open_out = 0;
		board.radio->rx_open(false);
	}
#if CONFIG_DUAL_WATCH
	// The second receiver has the speaker while the selected channel is quiet: that one's calls always win
	if (board.rx2 != NULL) {
		int8_t on = (int8_t)(sm->rx2_on && !tx && !(green && !muted));	// a muted APRS carrier doesn't hold it
		if (sm->rx2_audio_out != on) {
			sm->rx2_audio_out = on;
			board.rx2->audio(on != 0);
		}
	}
#endif
	bool red = tx;
	if (bcast) {
		green = false;	// a broadcast station playing isn't a call: the LED stays dark (after dual watch's use above)
	}
	led_signals(sm, &red, &green);
	bool blue = false;
	if ((board.caps & CAP_LED_RGB) != 0) {
		blue = digital_rx && green && !red;	// cyan
#if CONFIG_DMR
		if (sm->sfr_rpt && !red && !sm->led_timed) {
			red = green = true;		// orange; red alone while it repeats
			blue = false;
		}
#endif
		if (sm->blue_out != (int8_t)blue) {
			sm->blue_out = (int8_t)blue;
			board.power->led(LED_BLUE, blue);
		}
	}
	if (sm->green_out != (int8_t)green) {
		sm->green_out = (int8_t)green;
		board.power->led(LED_GREEN, green);
	}
	if (sm->red_out != (int8_t)red) {
		sm->red_out = (int8_t)red;
		board.power->led(LED_RED, red);
	}
	sm->view.leds = (uint8_t)((green ? RADIO_LED_GREEN : 0u) | (red ? RADIO_LED_RED : 0u) | (blue ? RADIO_LED_BLUE : 0u));
}

static void end_reception(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->view.state == RS_RX) {
		sm->view.state = RS_IDLE;
		sm->view.last_rx_ms = now_ms != 0 ? now_ms : 1;
#if CONFIG_MDC1200_RX
		if (sm->view.ch.mode == RADIO_MODE_FM) {
			sm->view.mdc.source = 0;	// the MDC-1200 ID was this reception's; last_source keeps it
		}
#endif
	}
	sm->close_count = 0;
}

static bool dual_peeking(const radio_sm_t *sm);

// Receive on what view.ch says now
static void dmr_begin(radio_sm_t *sm);
static void dmr_end(radio_sm_t *sm);
#if CONFIG_AIR
// Not inlined: tune's frame is on the radio task's deepest path
static void air_stop(radio_sm_t *sm) __attribute__((noinline));
static void air_begin(radio_sm_t *sm) __attribute__((noinline));
static void air_apply(radio_sm_t *sm);
static bool air_running(void);
#if CONFIG_SCAN
static uint8_t air_heard(const radio_sm_t *sm);
#endif
#endif

#if CONFIG_BCAST_FM
// The broadcast receiver on or off. Off mutes it first
static void bcast_power(radio_sm_t *sm, bool on)
{
	if (on == sm->bcast_on) {
		return;
	}
	if (on) {
		sm->bcast_on = board.bcast->power(true);
		sm->bcast_audio_out = -1;
		sm->bcast_volume_out = -1;
		return;
	}
	board.bcast->audio(false);
	board.bcast->power(false);
	sm->bcast_on = false;
}

// Broadcast or not for what view.ch says now (radio_bcast.h): on a broadcast channel the receiver is switched on and
// tuned; view.bcast_fault says it didn't answer. Never in hotspot mode, where the host link owns the radio
static void bcast_tune(radio_sm_t *sm)
{
	sm->view.bcast = !sm->view.am && !sm->hotspot && radio_bcast_channel(&sm->view.ch);
	if (!sm->view.bcast) {
		bcast_power(sm, false);
		sm->view.bcast_fault = false;
		return;
	}
	bcast_power(sm, true);
	sm->view.bcast_fault = !sm->bcast_on || !board.bcast->tune(radio_bcast_khz(sm->view.ch.rx_hz));
}

// The squelch and the meter on the broadcast receiver's signal strength; its volume follows the radio's
static void bcast_status(radio_sm_t *sm, radio_status_t *st)
{
	bcast_status_t bs;
	bool got = sm->bcast_on && board.bcast->status(&bs);
	uint8_t rssi = got ? bs.rssi : 0;
	sm->view.bcast_khz = got ? bs.khz : 0;
	st->rssi_dbm = (int16_t)(rssi + RADIO_BCAST_DBUV_DBM);
	st->noise = radio_bcast_noise(rssi);
	st->carrier = false;
	st->pending = false;
	st->tone_ok = true;
	uint8_t vol = radio_bcast_volume(board.radio->volume != NULL ? sm->volume_sent : -1);
	if (sm->bcast_on && sm->bcast_volume_out != (int8_t)vol) {
		sm->bcast_volume_out = (int8_t)vol;
		board.bcast->volume(vol);
	}
}
#endif

#if CONFIG_SATELLITE_TLE
// Doppler deadbands (satellite.md 4). Receive: a retune restarts the receiver, which the speaker hears as a click, so
// the downlink follows in steps of RADIO_SATELLITE_RX_DEADBAND_HZ, a fraction of narrow FM's deviation, about every
// 6 s at the fastest Doppler rate of a 70 cm pass and far less often elsewhere in it. Transmit: the uplink is applied
// only at the next key-up and costs no retune, so it follows closely
#define RADIO_SATELLITE_RX_DEADBAND_HZ 1000u
#define RADIO_SATELLITE_TX_DEADBAND_HZ 10u
// The receiver's noise reading after a satellite retune is not the new frequency's yet; the squelch waits this long
// before it can open on it, as a scan stop does (SCAN_SETTLE_MS)
#define RADIO_SAT_RETUNE_SETTLE_MS 50u
// The RX tone a session waits on before AOS (and after LOS): a CTCSS tone no satellite and next to no ground station
// sends, so the receiver stays muted on noise and on any carrier until the pass. 254.1 Hz is the top of the EIA table:
// every board's tone decoder has it (core/radio/tones.c, the chips' own tables), and it is the one least used on a
// repeater. AOS drops it (carrier squelch for the pass); the session's end restores the channel's own RX tone. The
// TX tone is never touched (satellite.md 4)
#define RADIO_SAT_WAIT_TONE_TENTHS 2541u

static bool satellite_same_channel(const radio_sm_t *sm)
{
	return sm->view.vfo == sm->satellite_saved_vfo && sm->view.vfo_index == sm->satellite_saved_vfo_index &&
	       sm->view.zone_index == sm->satellite_saved_zone && sm->view.zone_pos == sm->satellite_saved_pos &&
	       sm->view.channel_number == sm->satellite_saved_channel;
}

// The temporary wait tone also applies when tracking is unavailable.
static bool satellite_wait_tone(const radio_sm_t *sm)
{
	return sm->satellite_session && sm->satellite_view.status != SATELLITE_TRACKING_VISIBLE &&
	       satellite_same_channel(sm);
}

static bool satellite_tx_active(const radio_sm_t *sm)
{
	if (sm->ptt || sm->view.state == RS_TX || sm->tx_no_ptt)
		return true;
#if CONFIG_DMR
	if (sm->dmr_keyed)
		return true;
#endif
	return false;
}

static void satellite_apply_pending(radio_sm_t *sm, uint32_t now_ms);

// A tracked satellite is up, AOS to LOS, on the channel tracking set up: the window of the pass squelch and the lit
// screen (view.sat_pass)
static bool satellite_pass_up(const radio_sm_t *sm)
{
	return sm->satellite_session && sm->satellite_view.tracking &&
	       sm->satellite_view.status == SATELLITE_TRACKING_VISIBLE && satellite_same_channel(sm);
}

// A satellite session on its channel with the satellite not up: before AOS or after LOS
static bool satellite_waiting(const radio_sm_t *sm)
{
	return sm->satellite_session && sm->satellite_view.tracking &&
	       sm->satellite_view.status != SATELLITE_TRACKING_VISIBLE && satellite_same_channel(sm);
}

// A satellite retune's settle still running (RADIO_SAT_RETUNE_SETTLE_MS), in a session only
static bool satellite_settling(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->satellite_settling && (!sm->satellite_session ||
	    now_ms - sm->satellite_settle_ms >= RADIO_SAT_RETUNE_SETTLE_MS))
		sm->satellite_settling = false;
	return sm->satellite_settling;
}

// The pass squelch (satellite.md, Pass squelch): its level while the tracked satellite is up, AOS to LOS, on the
// tracked channel, unless the setting is Normal or the user changed the squelch during this pass;
// RADIO_SAT_SQUELCH_NONE otherwise
static uint8_t satellite_pass_squelch(const radio_sm_t *sm)
{
	if (!satellite_pass_up(sm) || sm->satellite_squelch_yield || sm->satellite_squelch > RADIO_SQUELCH_MAX)
		return RADIO_SAT_SQUELCH_NONE;
	return sm->satellite_squelch;
}

// The session's squelch in force (satellite_view.squelch, view.sq_force): the pass squelch from AOS to LOS; with the
// satellite down (before AOS, after LOS, or no tracking: no GPS fix, an old TLE, out of band) the radio waits quiet,
// so an Open squelch is the default level, unless the user set the squelch during the session; else the radio's own
static void squelch_force_view(radio_sm_t *sm)
{
	uint8_t level = satellite_pass_squelch(sm);
	bool wait = level == RADIO_SAT_SQUELCH_NONE && sm->view.squelch == 0 && !sm->satellite_squelch_set &&
		    satellite_waiting(sm);
	if (wait)
		level = RADIO_SQUELCH_DEFAULT;
	if (sm->satellite_view.squelch != level || sm->satellite_view.squelch_wait != wait) {
		sm->satellite_view.squelch = level;
		sm->satellite_view.squelch_wait = wait;
		changed(sm);
	}
	if (sm->view.sq_force != level || sm->view.sq_wait != wait) {
		sm->view.sq_force = level;
		sm->view.sq_wait = wait;
		changed(sm);
	}
}

// A session ended, or the pass did (LOS): the next pass starts on the setting again
static void satellite_squelch_reset(radio_sm_t *sm)
{
	sm->satellite_squelch_yield = false;
	squelch_force_view(sm);
}

// The user changed the squelch: theirs for the rest of the session while the satellite is down, and during a pass the
// setting yields to theirs for the rest of it
static void satellite_squelch_user(radio_sm_t *sm)
{
	if (sm->satellite_session)
		sm->satellite_squelch_set = true;
	if (satellite_pass_squelch(sm) != RADIO_SAT_SQUELCH_NONE)
		sm->satellite_squelch_yield = true;
	squelch_force_view(sm);
}
#endif

// The FM squelch level in force: the pass squelch during a satellite pass, else the radio's own (view.squelch, which
// the screens show and the user changes). In a satellite session with the satellite down (before AOS, after LOS) the
// radio waits quiet for the pass (satellite.md, Pass squelch): an Open squelch from the channel or the radio is the
// default level then, unless the user set the squelch during the session. The monitor key still opens it
static uint8_t effective_squelch(const radio_sm_t *sm)
{
#if CONFIG_SATELLITE_TLE
	if (sm->satellite_view.squelch != RADIO_SAT_SQUELCH_NONE)
		return sm->satellite_view.squelch;	// squelch_force_view keeps it current
#endif
	return sm->view.squelch;
}

#if CONFIG_TONE_SEARCH
// The tone search's phase and result into the view
static void tone_search_show(radio_sm_t *sm)
{
	const tone_search_t *s = &sm->tone_search;
	subtone_t found = s->phase == TONE_SEARCH_FOUND ? s->found : (subtone_t){ TONE_NONE, 0 };
	if (sm->view.tone_search != s->phase || !same_tone(&found, &sm->view.tone_search_found)) {
		sm->view.tone_search = s->phase;
		sm->view.tone_search_found = found;
		changed(sm);
	}
}

// A search that ran (or just ended) gives the detector back to the channel's own RX tone
static void tone_search_restore(radio_sm_t *sm)
{
	board.radio->rx_tone_test(&sm->view.ch.rx_tone);
	reset_tone(sm);
}

// End a search, and forget its result. Returns whether one was running
static bool tone_search_stop(radio_sm_t *sm)
{
	bool running = tone_search_cancel(&sm->tone_search);
	if (running) {
		tone_search_restore(sm);
	}
	tone_search_show(sm);
	return running;
}
#endif

#if CONFIG_MODE_SEARCH
// The search's phase and mode into the view (the result's ID and slot: mode_search_service)
static void mode_search_show(radio_sm_t *sm)
{
	const mode_search_t *s = &sm->mode_search;
	if (sm->view.mode_search != s->phase || sm->view.mode_search_mode != s->trial) {
		sm->view.mode_search = s->phase;
		sm->view.mode_search_mode = s->trial;
		changed(sm);
	}
}

// The tries changed only the radio's copy of the channel in use: the VFO's own fields come back into it
static void mode_search_undo(radio_sm_t *sm)
{
	dmr_call_set_rx_tap(NULL, NULL);
#if CONFIG_NXDN
	radio_nxdn_force_rate(-1);
#endif
#if CONFIG_P25
	radio_p25_mute(false);
#endif
	if (!sm->view.vfo) {
		return;		// already another channel
	}
	channel_t *c = &sm->view.ch;
	const channel_t *v = &sm->vfo_ch;
	c->mode = v->mode;
	c->kind = v->kind;
	c->rx_only = v->rx_only;
	c->accept_bad_crc = v->accept_bad_crc;
	c->sfr_flag1 = v->sfr_flag1;
	c->sfr_a = v->sfr_a;
	c->sfr_b = v->sfr_b;
}
#endif

#if CONFIG_AIR
static void vfo_bind_air_memory(radio_sm_t *sm);
#endif
static void vfo_memory_fields(channel_t *v, const radio_vfo_memory_t *m);

#if CONFIG_PA_LEVEL_GUIDE
static void pa_trial_stop(radio_sm_t *sm, bool finished);
#endif

static void tune(radio_sm_t *sm, uint32_t now_ms)
{
#if CONFIG_PA_LEVEL_GUIDE
	pa_trial_stop(sm, false);
#endif
#if CONFIG_TONE_SEARCH
	tone_search_stop(sm);	// the receiver goes elsewhere (or gets another RX tone): the search and its result end
#endif
#if CONFIG_MODE_SEARCH
	bool ms_tuning = sm->ms_tuning;
	if (!ms_tuning) {
		if (mode_search_cancel(&sm->mode_search)) {
			mode_search_undo(sm);	// something else tunes: the search ends where it was
		}
		mode_search_show(sm);
	}
#endif
#if CONFIG_SIGNAL_METER
	sm->view.display_rssi_hz = 0;
#endif
	#if CONFIG_SATELLITE_TLE
	if ((sm->satellite_session || (sm->satellite_pending && sm->satellite_restore_config_pending)) &&
	    !satellite_same_channel(sm)) {
		sm->satellite_session = false;
		sm->satellite_pending = false;
		sm->satellite_dual_paused = false;	// the user went to another channel: the UI's dual watch takes it from there
		sm->satellite_view.tracking = false;
		sm->satellite_view.status = 0;
		sm->satellite_view.rx_offset_hz = sm->satellite_view.tx_offset_hz = 0;
		satellite_squelch_reset(sm);
	}
	#endif
	sm->retune_pending = sm->retune_due = false;	// this tune is the one they wait for
#if CONFIG_P25
	sm->p25_open_tries = 0;	// a refused P25 start of the last tune is not retried on this one (air_begin)
#endif
#if CONFIG_SFR_CWID
	cw_cancel(sm);		// the repeater's ID: the board is set up for the channel below
#endif
	end_reception(sm, now_ms);
#if CONFIG_APRS_RX
	// Off the APRS frequency (or out of FM): APRS lets go of the FM receive audio before the board changes mode. A
	// P25, NXDN or YSF engine can't start while it holds it (HR_C7000: air_take), and nothing retries the start until
	// the next tune: the channel was left with no engine, and PTT refused ("NO TX") until a retune or power cycle
	if (aprs_rx_listening() && !(sm->view.ch.mode == RADIO_MODE_FM && sm->view.ch.rx_hz == aprs_rx_freq())) {
		aprs_rx_release();
	}
#endif
	if (radio_listen_band(sm->view.ch.rx_hz)) {
		// AM or broadcast there, whatever the channel says; the VFO stays FM when it leaves the band. The channel's
		// own mode follows, so FM there is not a temporary change (dual watch brings a pane back already FM)
		sm->view.ch.mode = RADIO_MODE_FM;
		if (sm->view.vfo) {
			sm->vfo_ch.mode = RADIO_MODE_FM;
			vfo_memory_fields(&sm->vfo_ch, &sm->vfo_memory[sm->vfo_idx]);
			vfo_memory_fields(&sm->view.ch, &sm->vfo_memory[sm->vfo_idx]);
		} else {
			sm->base_mode = RADIO_MODE_FM;
		}
		set_temporary(sm);
	}
#if CONFIG_AM_RX
	sm->view.am = radio_am_channel(&sm->view.ch);	// an FM channel in the air band: AM, no sub-audio
	sm->view.am_fault = false;
#endif
	reset_tone(sm);
#if CONFIG_BATTERY_SAVE
	sm->save_on = sm->save_asleep = false;	// rx() below wakes the receiver
	sm->save_tone_wait = false;
	sm->view.rx_sleeping = false;
#endif
	radio_mode_t mode = (CONFIG_DMR && sm->view.ch.mode == RADIO_MODE_DMR && !parked(&sm->view.ch)) ?
		RADIO_MODE_DMR : RADIO_MODE_FM;
	// P25, NXDN and YSF run with the board in its digital mode, the DMR stack stopped; a retune starts the engine over
	bool air = air_mode(sm->view.ch.mode);
	if (air) {
		mode = (radio_mode_t)sm->view.ch.mode;
	}
	// No sub-audio squelch in DMR, P25, NXDN or YSF, whatever tone the channel or the VFO still holds from its FM settings
	static const subtone_t no_tone = { TONE_NONE, 0 };
	if (sm->board_mode == RADIO_MODE_DMR && mode != RADIO_MODE_DMR) {
#if CONFIG_AIR
		if (air && air_running()) {
			// From one air channel to another (dual watch switches every dwell): the engine stops and starts again
			// below, and the talk target and hear all latch stay, as on a retune between DMR channels. The latch
			// is per channel (air_hear_all, keep_load)
			air_stop(sm);
		} else
#endif
			dmr_end(sm);	// the call stack (or an air mode) lets go of the modem before the chip leaves DMR
	}
#if CONFIG_AIR
	if (!air && air_running()) {
		air_stop(sm);		// to DMR: the engine closes and the vocoder's memory is back before DMR starts
	}
#if CONFIG_MODE_SEARCH
	if (!ms_tuning)		// a search's tries keep the VFO's own, temporary changes included
#endif
	vfo_bind_air_memory(sm);
#endif
	radio_mode_t board_mode = air ? RADIO_MODE_DMR : mode;
	if (board_mode != sm->board_mode) {
		sm->board_mode = board_mode;
		board.radio->set_mode(board_mode);
	}
#if CONFIG_AM_RX
	if (sm->view.am)
		radio_ref_trim_tune(sm->view.ch.rx_hz, true);
	if (sm->view.am && !board.radio->rx_am(sm->view.ch.rx_hz, (radio_bw_t)sm->view.ch.bw)) {
		sm->view.am = false;	// the board refused: FM as before (TX stays refused in the air band)
		sm->view.am_fault = true;
	}
#endif
#if CONFIG_BCAST_FM
	bcast_tune(sm);		// the channel receiver keeps its last frequency, muted, while the broadcast one plays
#endif
	if (!sm->view.am && !sm->view.bcast)
		hw_rx(sm->view.ch.rx_hz, air ? RADIO_BW_12K5 : (radio_bw_t)sm->view.ch.bw,
		      mode != RADIO_MODE_FM ? &no_tone : &sm->view.ch.rx_tone);
	if (mode == RADIO_MODE_DMR) {
		dmr_begin(sm);		// after set_mode(DMR): the modem only starts in DMR mode
	}
#if CONFIG_AIR
	if (air) {
		air_begin(sm);
	}
#endif
	outputs(sm);
	changed(sm);
}

#if CONFIG_SATELLITE_TLE
static void satellite_dual_resume(radio_sm_t *sm, uint32_t now_ms);

static void satellite_apply_pending(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->satellite_pending || satellite_tx_active(sm))
		return;
	sm->satellite_pending = false;
	uint32_t rx_hz = sm->satellite_pending_rx_hz;
	uint32_t tx_hz = sm->satellite_pending_tx_hz;
	bool changed_config = sm->satellite_config_pending;
	if (changed_config) {
#if CONFIG_REPEATER_OPERATION
		sm->view.repeater_operation = RADIO_REPEATER_NORMAL;
#endif
		if (sm->satellite_restore_config_pending) {
			sm->view.ch.mode = sm->satellite_saved_mode;
			sm->view.ch.kind = sm->satellite_saved_kind;
			sm->view.ch.bw = sm->satellite_saved_bw;
			sm->view.ch.rx_tone = sm->satellite_saved_rx_tone;
			sm->view.ch.tx_tone = sm->satellite_saved_tx_tone;
			// the power as it was, a level the user chose during the session included
			sm->view.power = sm->satellite_saved_power;
			sm->temp_power = sm->satellite_saved_temp_power;
			if (sm->view.vfo)
				sm->view.ch.power = sm->vfo_ch.power = sm->satellite_saved_vfo_power;
		} else {
			// No satellite is digital: FM, fixed, at the board's top level for the session; the power key still
			// changes it (power_request)
			if (board.power_count > 0u) {
				sm->view.power = (uint8_t)(board.power_count - 1u);
				sm->temp_power = sm->view.power != channel_power(&sm->view.ch);
			}
			sm->view.ch.mode = RADIO_MODE_FM;
			// and a plain FM record: a P25, NXDN, YSF, M17 or DMR AES kind under FM reads as parked (parked()),
			// whose squelch never opens, speaker stays off and PTT is refused, the whole pass (u124)
			sm->view.ch.kind = CODEPLUG_KIND_NONE;
			sm->view.ch.bw = RADIO_BW_12K5;
			sm->view.ch.rx_tone = (subtone_t){ TONE_NONE, 0u };
			sm->view.ch.tx_tone = sm->satellite_profile_tx_tone_tenths != 0u ?
				(subtone_t){ TONE_CTCSS, sm->satellite_profile_tx_tone_tenths } :
				(subtone_t){ TONE_NONE, 0u };
		}
		set_temporary(sm);
		sm->satellite_config_pending = false;
		sm->satellite_restore_config_pending = false;
	}
	// Waiting for the pass, the receiver needs a tone nothing sends; from AOS, carrier squelch (the session's own: no RX
	// tone). Only in a session on its channel: the end restores the channel's own above
	bool changed_tone = false;
	if (sm->satellite_session && satellite_same_channel(sm)) {
		subtone_t want = satellite_wait_tone(sm) ?
			(subtone_t){ TONE_CTCSS, RADIO_SAT_WAIT_TONE_TENTHS } : (subtone_t){ TONE_NONE, 0u };
		if (!same_tone(&want, &sm->view.ch.rx_tone)) {
			sm->view.ch.rx_tone = want;
			changed_tone = true;
			set_temporary(sm);	// Home shows it (R254.1) in the warning color, as the session's other changes
		}
	}
	// Only a new receive frequency, RX tone (or set-up) retunes: the transmit one is handed to the board when it keys
	// (key_tx)
	bool changed_rx = sm->view.ch.rx_hz != rx_hz;
	sm->view.ch.rx_hz = rx_hz;
	sm->view.ch.tx_hz = tx_hz;
	sm->satellite_applied_rx_hz = rx_hz;
	sm->satellite_applied_tx_hz = tx_hz;
	if (changed_rx || changed_config || changed_tone) {
		bool was_open = sm->view.state == RS_RX;
		tune(sm, now_ms);
		// The settle keeps noise from opening a closed squelch; an open one (the pass playing) reopens at once
		sm->satellite_settling = sm->satellite_session && !was_open;
		sm->satellite_settle_ms = now_ms;
	} else {
		changed(sm);
	}
	if (!sm->satellite_session)
		satellite_dual_resume(sm, now_ms);	// the channel as it was: dual watch goes on from it
}

#if CONFIG_MODE_SEARCH
static void mode_search_stop(radio_sm_t *sm, uint32_t now_ms);
#endif

void radio_sm_satellite_update(radio_sm_t *sm, bool enabled, uint8_t record_index, uint8_t status,
			       uint32_t nominal_rx_hz, uint32_t nominal_tx_hz, uint16_t tx_tone_tenths,
			       bool targets_valid, uint32_t rx_hz, uint32_t tx_hz,
			       int64_t rx_offset_hz, int64_t tx_offset_hz, uint32_t now_ms)
{
#if CONFIG_P25_PARROT
	if (sm->p25_parrot)
		return;
#endif
#if CONFIG_MIC_TEST
	if (sm->mic_test)
		return;
#endif
	if (!enabled) {
		if (sm->satellite_session && satellite_same_channel(sm)) {
			sm->satellite_session = false;
			sm->satellite_pending = true;
			sm->satellite_pending_rx_hz = sm->satellite_restore_rx_hz;
			sm->satellite_pending_tx_hz = sm->satellite_restore_tx_hz;
			sm->satellite_config_pending = true;
			sm->satellite_restore_config_pending = true;
		} else if (!sm->satellite_pending || !sm->satellite_restore_config_pending ||
			   !satellite_same_channel(sm)) {
			sm->satellite_session = false;
			sm->satellite_pending = false;
		}
		sm->satellite_view.tracking = false;
		sm->satellite_view.status = 0;
		sm->satellite_view.rx_offset_hz = sm->satellite_view.tx_offset_hz = 0;
		satellite_squelch_reset(sm);
		satellite_apply_pending(sm, now_ms);
		if (!sm->satellite_pending)
			satellite_dual_resume(sm, now_ms);	// no session to undo (a refused request)
		return;
	}
#if CONFIG_MODE_SEARCH
	// Not a radio_sm_request: a search or its result ends here, before the session saves the channel to come back to
	if (sm->mode_search.phase != MODE_SEARCH_IDLE) {
		mode_search_stop(sm, now_ms);
	}
#endif
	if (sm->satellite_session && (!satellite_same_channel(sm) ||
	    sm->view.ch.rx_hz != sm->satellite_applied_rx_hz || sm->view.ch.tx_hz != sm->satellite_applied_tx_hz)) {
		sm->satellite_session = false;
		sm->satellite_pending = false;
		sm->satellite_dual_paused = false;	// the user went to another channel: the UI's dual watch takes it from there
		sm->satellite_view.tracking = false;
		sm->satellite_view.status = 0;
		sm->satellite_view.rx_offset_hz = sm->satellite_view.tx_offset_hz = 0;
		satellite_squelch_reset(sm);
		changed(sm);
		return;
	}
	if (!sm->satellite_session) {
		bool restoring = sm->satellite_pending && sm->satellite_restore_config_pending &&
				 satellite_same_channel(sm);
		sm->satellite_session = true;
		if (!restoring) {
			// A split ends: the pass ends on the channel's own frequencies and tones. The view keeps the split's
			// until the pass's first tune, so a transmission under way isn't changed under it
			bool split = sm->view.split != RADIO_SPLIT_OFF;
			sm->view.split = RADIO_SPLIT_OFF;
			sm->satellite_saved_vfo = sm->view.vfo;
			sm->satellite_saved_vfo_index = sm->view.vfo_index;
			sm->satellite_saved_zone = sm->view.zone_index;
			sm->satellite_saved_pos = sm->view.zone_pos;
			sm->satellite_saved_channel = sm->view.channel_number;
			sm->satellite_saved_mode = sm->view.ch.mode;
			sm->satellite_saved_kind = sm->view.ch.kind;
			sm->satellite_saved_bw = sm->view.ch.bw;
			sm->satellite_saved_rx_tone = split ? sm->base_rx_tone : sm->view.ch.rx_tone;
			sm->satellite_saved_tx_tone = split ? sm->base_tx_tone : sm->view.ch.tx_tone;
			sm->satellite_saved_power = sm->view.power;
			sm->satellite_saved_temp_power = sm->temp_power;
			sm->satellite_saved_vfo_power = sm->vfo_ch.power;
			sm->satellite_restore_rx_hz = split ? sm->base_rx_hz : sm->view.ch.rx_hz;
			sm->satellite_restore_tx_hz = split ? sm->base_tx_hz : sm->view.ch.tx_hz;
#if CONFIG_REPEATER_OPERATION
			// End the operation at the pass's first safe retune, or when an unapplied pass is
			// canceled. A transmission already in progress keeps its current pair until then.
			if (sm->view.repeater_operation != RADIO_REPEATER_NORMAL) {
				sm->satellite_restore_rx_hz = sm->base_rx_hz;
				sm->satellite_restore_tx_hz = sm->base_tx_hz;
				sm->satellite_saved_rx_tone = sm->repeater_rx_tone;
				sm->satellite_saved_tx_tone = sm->repeater_tx_tone;
			}
#endif
		}
		sm->satellite_view.nominal_rx_hz = nominal_rx_hz;
		sm->satellite_view.nominal_tx_hz = nominal_tx_hz;
		sm->satellite_profile_tx_tone_tenths = tx_tone_tenths;
		sm->satellite_applied_rx_hz = sm->view.ch.rx_hz;
		sm->satellite_applied_tx_hz = sm->view.ch.tx_hz;
		sm->satellite_config_pending = true;
		sm->satellite_restore_config_pending = false;
		sm->satellite_squelch_set = false;	// a squelch set before the session is not a choice made in it
		satellite_squelch_reset(sm);
	}
	sm->satellite_view.tracking = true;
	sm->satellite_view.index = record_index;
	sm->satellite_view.status = status;
	if (targets_valid &&
	    ((sm->satellite_view.nominal_rx_hz != 0u && (rx_hz == 0u || !board_in_band(rx_hz, false))) ||
	     (sm->satellite_view.nominal_tx_hz != 0u &&
	      (tx_hz == 0u || !board_in_band(tx_hz, true) || !tx_limit_allows(tx_hz))))) {
		targets_valid = false;
		sm->satellite_view.status = 1u;
	}
	if (targets_valid) {
		bool down = sm->satellite_view.status != SATELLITE_TRACKING_VISIBLE;
		if (sm->satellite_view.nominal_rx_hz == 0u) {
			rx_hz = 0u;
		} else if (down) {
			// Nothing to hear before AOS or after LOS: the downlink stays on its nominal frequency, so no retune
			// can open the squelch while the radio waits; AOS retunes once onto the Doppler (satellite.md 4)
			rx_hz = sm->satellite_view.nominal_rx_hz;
			rx_offset_hz = 0;
		} else if (rx_hz > sm->view.ch.rx_hz ? rx_hz - sm->view.ch.rx_hz < RADIO_SATELLITE_RX_DEADBAND_HZ :
			 sm->view.ch.rx_hz - rx_hz < RADIO_SATELLITE_RX_DEADBAND_HZ) {
			rx_hz = sm->view.ch.rx_hz;
		}
		if (sm->satellite_view.nominal_tx_hz == 0u)
			tx_hz = 0u;
		else if (tx_hz > sm->view.ch.tx_hz ? tx_hz - sm->view.ch.tx_hz < RADIO_SATELLITE_TX_DEADBAND_HZ :
			 sm->view.ch.tx_hz - tx_hz < RADIO_SATELLITE_TX_DEADBAND_HZ)
			tx_hz = sm->view.ch.tx_hz;
		sm->satellite_view.rx_offset_hz = rx_offset_hz;
		sm->satellite_view.tx_offset_hz = tx_offset_hz;
	} else {
		rx_hz = sm->satellite_view.nominal_rx_hz;
		tx_hz = sm->satellite_view.nominal_tx_hz;
		sm->satellite_view.rx_offset_hz = 0;
		sm->satellite_view.tx_offset_hz = 0;
	}
	if (sm->satellite_view.status != SATELLITE_TRACKING_VISIBLE)
		satellite_squelch_reset(sm);	// LOS (or no valid pass): a change made in the pass is forgotten
	squelch_force_view(sm);
	sm->satellite_pending = true;
	sm->satellite_pending_rx_hz = rx_hz;
	sm->satellite_pending_tx_hz = tx_hz;
	satellite_apply_pending(sm, now_ms);
}
#endif

// From position start in z, the first readable channel going in dir (wraps once round the zone). z may be All
// channels (codeplug_zone_len / _at)
static bool find_channel(const zone_t *z, int start, int dir, uint16_t *pos, channel_t *ch)
{
	int n = codeplug_zone_len(z);
	for (int i = 0; i < n; i++) {
		int p = ((start + dir * i) % n + n) % n;
		if (channel_read(codeplug_zone_at(z, (uint16_t)p), ch)) {
			*pos = (uint16_t)p;
			return true;
		}
	}
	return false;
}

static void set_zone(radio_sm_t *sm, uint16_t index, const zone_t *z)
{
	if (z != &sm->zone) {
		sm->zone = *z;
	}
	sm->zone.name[CODEPLUG_NAME_LEN] = '\0';
	sm->view.zone_index = index;
	sm->view.zone_size = codeplug_zone_len(&sm->zone);
	memcpy(sm->view.zone_name, sm->zone.name, sizeof(sm->view.zone_name));
}

#if CONFIG_DMR_TRUNK
static bool t3_channel(radio_sm_t *sm, uint16_t number, const channel_t *ch);
static void t3_off(radio_sm_t *sm);
#endif

// A channel's own settings into the view, temporary changes dropped (P7)
static void load_channel(radio_sm_t *sm, const channel_t *ch)
{
	sm->view.ch = *ch;
	sm->view.ch.name[CODEPLUG_NAME_LEN] = '\0';
#if !CONFIG_SUBTONE
	sm->view.ch.rx_tone = sm->view.ch.tx_tone = (subtone_t){ TONE_NONE, 0 };	// built without CTCSS / DCS
#endif
	sm->base_bw = sm->view.ch.bw;
	sm->base_rx_tone = sm->view.ch.rx_tone;
	sm->base_tx_tone = sm->view.ch.tx_tone;
	sm->base_mode = sm->view.ch.mode;
	sm->base_cc = sm->view.ch.color_code;
	sm->base_ts = sm->view.ch.timeslot;
	sm->base_rx_hz = sm->view.ch.rx_hz;
	sm->base_tx_hz = sm->view.ch.tx_hz;
	sm->view.split = RADIO_SPLIT_OFF;	// a new channel: its own frequencies
#if CONFIG_REPEATER_OPERATION
	sm->view.repeater_operation = RADIO_REPEATER_NORMAL;
#endif
	clear_temporary(sm);
	apply_tot(sm);
}

// Channel number (0: the VFO) taken, in any mode: YSF's quick DG-ID and voice mode for another channel go (ysf.md 5).
// A dual watch look is not a change: the watched channel's stay
static void ysf_took(radio_sm_t *sm, uint16_t number)
{
	(void)sm;
#if CONFIG_YSF
#if CONFIG_SCAN
	if (sm->scan.kind == SCAN_DUAL)
		return;
#endif
	radio_ysf_channel(number);
#else
	(void)number;
#endif
}

// A channel change
static void set_channel(radio_sm_t *sm, uint16_t pos, const channel_t *ch)
{
#if CONFIG_DMR_TRUNK
	// A trunked channel starts its system; any other leaves it. Another channel of the system running keeps the
	// engine where it is (a payload channel, another TSCC), not on the record's frequencies
	bool kept = t3_channel(sm, codeplug_zone_at(&sm->zone, pos), ch);
	uint32_t rx_hz = sm->view.ch.rx_hz, tx_hz = sm->view.ch.tx_hz;
	uint8_t cc = sm->view.ch.color_code, ts = sm->view.ch.timeslot;
#endif
	sm->view.vfo = false;
	sm->view.zone_pos = pos;
	sm->view.channel_number = sm->zone_ch = codeplug_zone_at(&sm->zone, pos);
#if CONFIG_MDC1200_RX
	// Another channel: the MDC-1200 IDs heard were the last one's
	sm->view.mdc.source = sm->view.mdc.last_source = 0;
	sm->view.mdc.last_ms = 0;
#endif
	ysf_took(sm, sm->view.channel_number);
	load_channel(sm, ch);
#if CONFIG_DMR_TRUNK
	if (kept) {
		sm->view.ch.rx_hz = rx_hz;	// as t3_retune left them
		sm->view.ch.tx_hz = tx_hz;
		sm->view.ch.mode = RADIO_MODE_DMR;
		sm->view.ch.dmo = false;
		sm->view.ch.color_code = cc;
		sm->view.ch.timeslot = ts;
	}
	if (sm->t3_tagged && radio_t3v.unavail) {
		sm->view.ch.rx_only = true;	// a system that can't be used: the tag's transmit bit keys nothing on the
						// record's frequencies
	}
#endif
}

static bool read_zone(uint16_t index, zone_t *z)
{
	if (!codeplug_zone(index, z)) {
		return false;
	}
	if (z->count > CODEPLUG_ZONE_MAX) {
		z->count = CODEPLUG_ZONE_MAX;
	}
	return codeplug_zone_len(z) > 0;
}

static uint32_t vfo_default_hz(void)
{
	for (unsigned i = 0; i < sizeof(vfo_start_hz) / sizeof(vfo_start_hz[0]); i++) {
		if (board_in_band(vfo_start_hz[i], true)) {
			return vfo_start_hz[i];
		}
	}
	for (uint8_t i = 0; i < board_band_count(); i++) {
		if (board.bands[i].tx) {
			uint32_t mid = board.bands[i].lo_hz + (board.bands[i].hi_hz - board.bands[i].lo_hz) / 2;
			return mid - mid % RADIO_VFO_STEP_HZ;
		}
	}
	return board_band_count() > 0 ? board.bands[0].lo_hz : 0;
}

// A new RX frequency. A split VFO keeps its offset within one transmit band (board_offset_carries); otherwise it is
// simplex
static void vfo_set_hz(radio_sm_t *sm, uint32_t hz)
{
	uint32_t tx = sm->vfo_ch.tx_hz - sm->vfo_ch.rx_hz + hz;
	if (!sm->vfo_seeded || !board_offset_carries(sm->vfo_ch.rx_hz, hz, tx))
		tx = hz;
	sm->vfo_ch.rx_hz = hz;
	sm->vfo_ch.tx_hz = tx;
	sm->vfo_seeded = true;
	if (sm->view.vfo) {
		sm->view.ch.rx_hz = hz;
		sm->view.ch.tx_hz = tx;
	}
}

static void enter_vfo(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->vfo_seeded) {
		bool keep = !sm->view.vfo && board_in_band(sm->view.ch.rx_hz, false);
		uint32_t hz = keep ? sm->view.ch.rx_hz : vfo_default_hz();
		vfo_set_hz(sm, hz);
	}
#if CONFIG_DMR_TRUNK
	t3_off(sm);
#endif
	sm->view.ch = sm->vfo_ch;
	sm->view.vfo = true;
#if CONFIG_REPEATER_OPERATION
	sm->view.repeater_operation = RADIO_REPEATER_NORMAL;
#endif
#if CONFIG_MDC1200_RX
	sm->view.mdc.source = sm->view.mdc.last_source = 0;	// as set_channel
	sm->view.mdc.last_ms = 0;
#endif
	ysf_took(sm, 0);
	sm->view.channel_number = 0;
	clear_temporary(sm);
	apply_tot(sm);
	tune(sm, now_ms);
}

#if CONFIG_DUAL_WATCH
// VFO idx (0 or 1) becomes the one in use: vfo_ch and its talk target swap with vfo_other. The caller retunes when
// the radio is in the VFO
static void vfo_use(radio_sm_t *sm, uint8_t idx)
{
	idx &= 1u;
	if (idx == sm->vfo_idx) {
		return;
	}
	radio_vfo_t t = sm->vfo_other;
	sm->vfo_other.ch = sm->vfo_ch;
	sm->vfo_other.seeded = sm->vfo_seeded;
	sm->vfo_other.talk_id = sm->vfo_talk_id;
	sm->vfo_other.talk_private = sm->vfo_talk_private;
	sm->vfo_ch = t.ch;
	sm->vfo_seeded = t.seeded;
	sm->vfo_talk_id = t.talk_id;
	sm->vfo_talk_private = t.talk_private;
	sm->vfo_idx = idx;
	sm->view.vfo_index = idx;
}
#endif

static bool vfo_copy_mode(const channel_t *ch)
{
	switch (ch->mode) {
	case RADIO_MODE_FM: return CONFIG_VFO_FM;
	case RADIO_MODE_DMR: return CONFIG_VFO_DMR && !radio_listen_band(ch->rx_hz);
	case RADIO_MODE_P25: return p25_ok() && !radio_listen_band(ch->rx_hz);
	case RADIO_MODE_NXDN: return nxdn_ok() && !radio_listen_band(ch->rx_hz);
	case RADIO_MODE_YSF: return ysf_ok() && !radio_listen_band(ch->rx_hz);
	case RADIO_MODE_M17: return m17_ok() && !radio_listen_band(ch->rx_hz);
	default: return false;
	}
}

radio_vfo_copy_t radio_vfo_copy_check(const radio_view_t *v)
{
	if (!VFO_AVAILABLE) {
		return VFO_COPY_NO_VFO;
	}
	if (v->vfo) {
		return VFO_COPY_ALREADY;
	}
	const channel_t *ch = &v->ch;
	if (codeplug_kind_trunked(ch->kind)) {
		return VFO_COPY_CHANNEL_TYPE;	// the system, not the channel, supplies the frequencies
	}
	if (!board_in_band(ch->rx_hz, false) || (ch->tx_hz != 0 && !board_in_band(ch->tx_hz, false))) {
		return VFO_COPY_OUT_OF_BAND;
	}
	if (parked(ch) || !vfo_copy_mode(ch)) {
		return VFO_COPY_NO_MODE;
	}
#if CONFIG_NXDN
	if (ch->mode == RADIO_MODE_NXDN && (v->nxdn.fit & (AIR_FIT_RX | AIR_FIT_TX)) == 0) {
		return VFO_COPY_NO_RATE;
	}
#endif
	return VFO_COPY_OK;
}

#if CONFIG_AIR
// Apply only the selected fields to the latest saved settings, including edits already dequeued.
static void air_merge_fields(void *settings, const void *edit, size_t size, uint16_t fields)
{
	uint8_t *dst = settings;
	const uint8_t *src = edit;
	for (size_t i = 0; i < size; i++) {
		if (fields & (1u << i))
			dst[i] = src[i];
	}
}

static uint32_t vfo_memory_target(const radio_sm_t *sm, uint8_t idx)
{
	return sm->vfo_memory_generation[idx] << 1 | idx;
}

static uint32_t vfo_target(const radio_sm_t *sm, uint8_t mode)
{
	uint8_t idx = sm->vfo_idx;
	return sm->view.vfo && sm->view.ch.mode == mode && sm->vfo_memory[idx].mode == mode + 1u ?
	       vfo_memory_target(sm, idx) : 0;
}

static void vfo_bind_air_memory(radio_sm_t *sm)
{
	radio_vfo_memory_t *m = &sm->vfo_memory[sm->vfo_idx];
	uint8_t mode = sm->view.vfo && m->mode == sm->view.ch.mode + 1u ? sm->view.ch.mode : UINT8_MAX;
#if CONFIG_P25
	radio_p25_use_vfo_memory(mode == RADIO_MODE_P25 ? &m->air.p25 : NULL,
				  vfo_target(sm, RADIO_MODE_P25));
#endif
#if CONFIG_NXDN
	radio_nxdn_use_vfo_memory(mode == RADIO_MODE_NXDN ? &m->air.nxdn : NULL,
				  vfo_target(sm, RADIO_MODE_NXDN));
#endif
#if CONFIG_YSF
	radio_ysf_use_vfo_memory(mode == RADIO_MODE_YSF ? &m->air.ysf : NULL,
				  vfo_target(sm, RADIO_MODE_YSF));
#endif
#if CONFIG_M17
	radio_m17_use_vfo_memory(mode == RADIO_MODE_M17 ? &m->air.m17 : NULL,
				  vfo_target(sm, RADIO_MODE_M17));
#endif
}
#endif

#if CONFIG_P25
static uint32_t p25_own_id(const radio_sm_t *sm);
#endif

static void vfo_capture_memory(radio_sm_t *sm, const channel_t *ch)
{
	radio_vfo_memory_t copy = { .mode = (uint8_t)(ch->mode + 1u), .rx_only = ch->rx_only };
	radio_vfo_memory_t *m = &copy;
	uint16_t number = sm->view.channel_number;
	(void)number;
	switch (ch->mode) {
#if CONFIG_P25
	case RADIO_MODE_P25:
		radio_p25_memory_settings(ch, number, p25_own_id(sm), &m->air.p25);
		m->encrypted = p25_conv_encrypted(number, ch);
		break;
#endif
#if CONFIG_NXDN
	case RADIO_MODE_NXDN:
		radio_nxdn_memory_settings(ch, number, &m->air.nxdn);
		break;
#endif
#if CONFIG_YSF
	case RADIO_MODE_YSF:
		radio_ysf_memory_settings(ch, number, &m->air.ysf);
		break;
#endif
#if CONFIG_M17
	case RADIO_MODE_M17:
		radio_m17_memory_settings(ch, number, &m->air.m17);
		m->air.m17.hear_any |= (sm->view.m17.flags & RADIO_M17_ANY) != 0;
		break;
#endif
#if CONFIG_DMR_AES
	case RADIO_MODE_DMR:
		if (ch->kind == CODEPLUG_KIND_DMR_AES) {
			m->kind = ch->kind;
			m->air.aes.ref = ch->aes_ref;
			m->air.aes.system = ch->system;
		}
		break;
#endif
	default: break;
	}
	if ((ch->mode == RADIO_MODE_FM || ch->mode == RADIO_MODE_DMR) && m->kind == CODEPLUG_KIND_NONE && !m->rx_only)
		m->mode = 0;	// ordinary FM and DMR settings already fit in the VFO's fields
	storage_quick_lock();
	sm->vfo_memory[sm->vfo_idx] = copy;
	storage_quick_unlock();
#if CONFIG_AIR
	sm->vfo_memory_generation[sm->vfo_idx]++;
#endif
}

static void vfo_memory_fields(channel_t *v, const radio_vfo_memory_t *m)
{
	v->rx_only = m->rx_only != 0;
	v->kind = v->mode == RADIO_MODE_DMR && m->kind == CODEPLUG_KIND_DMR_AES ? m->kind : CODEPLUG_KIND_NONE;
#if CONFIG_DMR_AES
	v->aes_ref = v->kind == CODEPLUG_KIND_DMR_AES ? m->air.aes.ref : 0;
#endif
	v->system = v->kind == CODEPLUG_KIND_DMR_AES ? m->air.aes.system : CODEPLUG_SYSTEM_NONE;
}

// The VFO's SFR role from byte A (sfr.h), as a channel's: role bits 0 = none, the flag clear. No byte B: the outbound
// color code is the VFO's own
static void vfo_sfr_set(channel_t *c, uint8_t a)
{
	bool on = (a & 0x07u) != 0;
	c->sfr_flag1 = on ? SFR_CHANNEL_FLAG1_ENABLED : 0;
	c->sfr_a = on ? a : 0;
	c->sfr_b = 0;
}

// Copy to VFO: the channel as it is in effect now (view.ch holds the temporary bandwidth, tones, mode, color code and
// timeslot; the temporary power is view.power; a talk target chosen for now counts, a one-shot or reply target does
// not) becomes the VFO's own settings, which are saved like any VFO change. Codeplug lists, key material and
// channel services (data, roaming and emergency) stay with the memory channel.
static void vfo_copy(radio_sm_t *sm, uint32_t now_ms)
{
	const channel_t *c = &sm->view.ch;
	if (radio_vfo_copy_check(&sm->view) != VFO_COPY_OK) {
		return;
	}
	channel_t *v = &sm->vfo_ch;
	v->rx_hz = c->rx_hz;
	bool simplex = c->dmo && (c->mode == RADIO_MODE_FM || c->mode == RADIO_MODE_DMR);
	v->tx_hz = c->tx_hz != 0 && !simplex ? c->tx_hz : c->rx_hz;
	v->mode = c->mode;
	v->bw = c->bw;
	v->power = sm->temp_power ? sm->view.power : c->power;
	vfo_capture_memory(sm, c);
	vfo_memory_fields(v, &sm->vfo_memory[sm->vfo_idx]);
	if (c->mode == RADIO_MODE_DMR) {
#if CONFIG_VFO_DMR
		uint8_t over = sm->one_shot ? 0 : sm->manual ? sm->manual_ts : sm->talk_ts;
		if (sm->temp_ts != 0) {
			over = sm->temp_ts;
		}
		v->color_code = c->color_code & 0x0Fu;
		v->timeslot = over != 0 ? over : (c->timeslot == 2 ? 2 : 1);
		sm->vfo_talk_id = sm->manual ? sm->manual_id : sm->talk_id;
		sm->vfo_talk_private = sm->manual ? sm->manual_private : sm->talk_private;
#endif
	} else if (c->mode == RADIO_MODE_FM) {
		v->rx_tone = c->rx_tone;	// a DMR channel has no tones: the VFO keeps its own for its FM mode
		v->tx_tone = c->tx_tone;
	}
	// The channel's SFR role too (it acts on a simplex VFO only, as on a channel), with the VFO's color code; an FM
	// channel has none, so the VFO's old role doesn't come back at the next switch to DMR
	vfo_sfr_set(v, (c->sfr_flag1 & SFR_CHANNEL_FLAG1_ENABLED) ? c->sfr_a : 0);
	sm->vfo_seeded = true;
	enter_vfo(sm, now_ms);
}

static void leave_vfo(radio_sm_t *sm, uint32_t now_ms)
{
	uint16_t pos;
	channel_t ch;
	if (!sm->have_channels || !find_channel(&sm->zone, sm->view.zone_pos, 1, &pos, &ch)) {
		return;
	}
	set_channel(sm, pos, &ch);
	tune(sm, now_ms);
}

// Next band edge past hz in dir, wrapping round the board's bands
static uint32_t band_wrap(uint32_t hz, int dir)
{
	bool found = false;
	uint32_t best = 0;
	for (uint8_t i = 0; i < board_band_count(); i++) {
		const band_t *b = &board.bands[i];
		if (dir > 0 && b->lo_hz > hz && (!found || b->lo_hz < best)) {
			best = b->lo_hz;
			found = true;
		} else if (dir < 0 && b->hi_hz < hz && (!found || b->hi_hz > best)) {
			best = b->hi_hz;
			found = true;
		}
	}
	if (found) {
		return best;
	}
	for (uint8_t i = 0; i < board_band_count(); i++) {
		const band_t *b = &board.bands[i];
		uint32_t edge = dir > 0 ? b->lo_hz : b->hi_hz;
		if (!found || (dir > 0 ? edge < best : edge > best)) {
			best = edge;
			found = true;
		}
	}
	return best;
}

static void vfo_step(radio_sm_t *sm, int dir, uint32_t now_ms)
{
	step_update(sm);
	int64_t hz = (int64_t)sm->view.ch.rx_hz + (int64_t)dir * sm->view.vfo_step_hz;
#if CONFIG_AM_RX
	if (sm->view.vfo_step_hz == RADIO_AM_STEP_833) {
		hz = radio_am_step_833(sm->view.ch.rx_hz, dir);	// the 8.33 kHz grid kept exact
	}
#endif
#if CONFIG_BCAST_FM
	if (sm->view.bcast) {
		hz = radio_bcast_step(sm->view.ch.rx_hz, dir, sm->set.bcast_step);	// 200 kHz lands on the odd tenths
	}
#endif
	uint32_t next;
	if (hz > 0 && hz <= (int64_t)UINT32_MAX && board_in_band((uint32_t)hz, false)) {
		next = (uint32_t)hz;
	} else {
		next = band_wrap(sm->view.ch.rx_hz, dir);
	}
	vfo_set_hz(sm, next);
	tune(sm, now_ms);
}

// A trunked channel whose system isn't set up (dmr-trunking-codeplug.md 4): stepping passes it by
static bool channel_locked(const channel_t *ch)
{
#if CONFIG_DMR_TRUNK
	return ch->kind == CODEPLUG_KIND_DMR_TRUNK && !radio_t3_usable(ch->system);
#else
	(void)ch;
	return false;
#endif
}

static void channel_step(radio_sm_t *sm, int dir, uint32_t now_ms)
{
	uint16_t pos;
	channel_t ch;
	int start = sm->view.zone_pos + dir;
	for (int i = 0;; i++) {
		if (i >= sm->view.zone_size || !find_channel(&sm->zone, start, dir, &pos, &ch)) {
			return;		// nothing else in the zone the radio can use
		}
		if (!channel_locked(&ch)) {
			break;
		}
		start = pos + dir;
	}
	set_channel(sm, pos, &ch);
	tune(sm, now_ms);
}

// Something on the channel by the noise reading, at the squelch level (the default level when the squelch is open)
static bool carrier_heard(uint8_t sq, uint8_t noise)
{
	return noise < radio_squelch_open_below(sq != 0 ? sq : RADIO_SQUELCH_DEFAULT);
}

#if CONFIG_TONE_SEARCH
// While a search runs it has the receiver: the speaker stays closed and nothing else listens (radio_sm_poll)
static void tone_search_service(radio_sm_t *sm, const radio_status_t *st, uint32_t now_ms)
{
	tone_search_t *s = &sm->tone_search;
	tone_search_step_t step = tone_search_poll(s, now_ms, carrier_heard(sm->view.squelch, st->noise), st->tone_ok);
	if (step == TONE_SEARCH_TEST) {
		subtone_t c = tone_search_candidate(s);
		step = tone_search_tested(s, now_ms, board.radio->rx_tone_test(&c));
	}
	if (step == TONE_SEARCH_DONE) {
		tone_search_restore(sm);
	}
	tone_search_show(sm);
}
#endif

// Busy channel lockout (FM): refuse while the channel is in use (by anyone, or by a group with another tone)
static bool bcl_busy(const radio_sm_t *sm)
{
	if (sm->view.ch.mode != RADIO_MODE_FM || sm->set.bcl == RADIO_BCL_OFF) {
		return false;
	}
	// A numbered squelch can hold an active call above its opening threshold. Open needs a carrier reading
	// at the default threshold, including when Open is forced during a satellite pass.
	uint8_t sq = effective_squelch(sm);
	bool carrier = (sm->view.state == RS_RX && sq != 0) || carrier_heard(sq, sm->view.noise);
	if (sm->set.bcl == RADIO_BCL_CARRIER) {
		return carrier;
	}
	return carrier && tone_needed(sm) && !sm->view.tone_ok;
}

#if CONFIG_SFR
// Asked by the board as it keys each DMR burst, from the RF TX interrupt (hal_radio_t.dmr_direct_query): an SFR repeats
// right now, our repeater role or the hotspot's SFR mode (not a split role: hotspot_sfr_repeating). It reads the state
// itself, single flags, so the answer is never a stale copy
static radio_sm_t *direct_sm;

static bool sfr_repeats_now(void)
{
	const volatile radio_sm_t *sm = direct_sm;
	if (sm == NULL) {
		return false;
	}
	bool on = sm->sfr_rpt;
#if CONFIG_HOTSPOT
	on = on || (sm->hotspot && hotspot_sfr_repeating());
#endif
	return on;
}
#endif

// Every keying of the transmitter goes through here. What holds for the whole radio, whatever keys it (PTT, a reply,
// trunking, the hotspot, a CW ID, a beacon), is checked here and not only by each path: TX inhibit, a hardware option
// still pending, a critical battery. The test TX limit (tx_limit.h) refuses what it doesn't allow, as a board that
// can't key there would
static bool tx_held(const radio_sm_t *sm)
{
	return sm->set.tx_inhibit || (board_hwopt_pending() != NULL) || (sm->batt.level == BATT_CRITICAL);
}

#if CONFIG_PA_LEVEL_GUIDE
uint8_t radio_pa_drive_alias(uint32_t hz, uint8_t level)
{
	return board.radio->tx_drive_alias != NULL ? board.radio->tx_drive_alias(hz, level) : level;
}

bool radio_pa_drive_bounds(uint32_t hz, uint8_t level, uint16_t *drive, uint16_t *min, uint16_t *max)
{
	const hal_radio_t *rf = board.radio;
	if (rf == NULL || rf->tx_drive_level == NULL || rf->tx_drive == NULL || level >= board.power_count ||
	    level >= SETTINGS_PA_LEVELS || !board_in_band(hz, true) || radio_pa_drive_alias(hz, level) != level)
		return false;
	*drive = rf->tx_drive_level(hz, level);
	if (*drive == 0u)
		return false;
	*min = 1u;
	*max = *drive;
	if (level > 0u) {
		uint16_t lower = rf->tx_drive_level(hz, level - 1u);
		if (lower > 0u && lower <= *drive)
			*min = lower;
	}
	if (level + 1u < board.power_count) {
		uint16_t upper = rf->tx_drive_level(hz, level + 1u);
		if (upper > *drive)
			*max = upper - 1u;
	}
	return true;
}

static bool pa_drive_valid(uint32_t hz, uint8_t level, uint16_t step)
{
	uint16_t normal, min, max;
	return radio_pa_drive_bounds(hz, level, &normal, &min, &max) && step >= min && step <= max;
}
#endif

static bool key_tx(radio_sm_t *sm, uint32_t hz, radio_bw_t bw, uint8_t power,
			 const subtone_t *tone, bool ptt)
{
#if CONFIG_PA_LEVEL_GUIDE
	if (sm->pa_wait_release || sm->view.pa_store_held)
		return false;
#endif
	if (tx_held(sm)) {
		return false;
	}
	if (!tx_limit_allows(hz)) {
		tx_limit_refused(hz);
		return false;
	}
	radio_ref_trim_tune(hz, false);		// the transmit band's trim: a split may cross to the other band
#if CONFIG_PA_LEVEL_GUIDE
	bool trial = sm->view.pa_trial == RADIO_PA_ARMED && sm->pa_hz == hz &&
		     (ptt || sm->pa_pulse) && sm->view.ch.mode == RADIO_MODE_FM && sm->view.ch.rx_hz == hz &&
		     tone->type == TONE_NONE &&
		     (int32_t)(sm->led_now - sm->pa_deadline) < 0;
	if (trial) {
		uint8_t level = sm->pa_level;
		bool keyed = pa_drive_valid(hz, level, sm->pa_step) && board.radio->tx_drive(sm->pa_step) &&
			     board.radio->tx(hz, bw, level, tone);
		if (!keyed)
			(void)board.radio->tx_drive(0);
		sm->view.pa_trial = keyed ? RADIO_PA_KEYED : RADIO_PA_REFUSED;
		changed(sm);
		return keyed;
	}
	if (sm->view.pa_trial == RADIO_PA_ARMED)
		pa_trial_stop(sm, false);
	uint8_t physical_level = radio_pa_drive_alias(hz, power);
	uint16_t drive = settings_pa_drive(hz, physical_level);
	if (drive != 0u && pa_drive_valid(hz, physical_level, drive) && board.radio->tx_drive(drive)) {
		bool keyed;
#if CONFIG_PA_TUNE
		if (ptt && board.radio->tx_ptt != NULL) {
			keyed = board.radio->tx_ptt(hz, bw, power, tone);
		} else
#endif
		{
			keyed = board.radio->tx(hz, bw, power, tone);
		}
		if (!keyed)
			(void)board.radio->tx_drive(0);
		return keyed;
	}
#endif
#if CONFIG_PA_TUNE
	if (ptt && board.radio->tx_ptt != NULL) {
		return board.radio->tx_ptt(hz, bw, power, tone);
	}
#else
	(void)ptt;
#endif
	return board.radio->tx(hz, bw, power, tone);
}

static uint8_t tx_check(const radio_sm_t *sm)
{
	const channel_t *ch = &sm->view.ch;
	// A trunked channel's frequencies are the system's: checked when it keys (p25t_tick, p25t_burst)
	bool trunk = ch->kind == CODEPLUG_KIND_P25_TRUNK;
#if CONFIG_SATELLITE_TLE
	if (sm->satellite_session && sm->satellite_view.nominal_tx_hz == 0u) {
		return TXDENY_RX_ONLY;	// a listen-only satellite: tracking tuned no uplink, whatever the channel holds
	}
#endif
	if (sm->set.tx_inhibit || (!trunk && !tx_limit_allows(ch->tx_hz))) {
		return TXDENY_INHIBIT;		// the test TX limit denies PTT as the inhibit does
	}
#if CONFIG_AM_RX
	if (sm->view.am || radio_am_tx_refused(ch->tx_hz)) {
		return TXDENY_AM;	// the air band is receive only, whatever the codeplug says
	}
#endif
#if CONFIG_BCAST_FM
	if (sm->view.bcast || radio_bcast_tx_refused(ch->tx_hz)) {
		return TXDENY_BCAST;	// so is the broadcast band
	}
#endif
	if (parked(ch)) {
		return TXDENY_MODE;	// before receive only: the record underneath says so, the mode is the reason
	}
#if CONFIG_DMR_AES
	if (ch->kind == CODEPLUG_KIND_DMR_AES) {
		uint8_t deny = radio_aes_tx_deny(ch);
		if (deny != TXDENY_NONE)
			return deny;
	}
#endif
#if CONFIG_P25
	// Its owner set encryption (another editor writes it): never sent in clear. Read at each check, so no stale state
	// lets it through
	if (sm->view.vfo ? ch->mode == RADIO_MODE_P25 && sm->vfo_memory[sm->vfo_idx].encrypted != 0 :
	    p25_conv_encrypted(sm->view.channel_number, ch)) {
		return TXDENY_ENCRYPTED;
	}
#endif
	if (trunk) {
		// Its tag's receive only, the system's listen only, or no follower with a transmit side (p25-trunking.md 7)
#if CONFIG_P25_TRUNK
		if (ch->rx_only || !radio_p25_trunk_tx()) {
			return TXDENY_RX_ONLY;
		}
#else
		return TXDENY_RX_ONLY;
#endif
	} else if (ch->tx_hz == 0) {
		return TXDENY_NO_FREQ;
	} else if (ch->rx_only) {
		return TXDENY_RX_ONLY;
	}
	if (ch->mode == RADIO_MODE_DMR ? !CONFIG_DMR : ch->mode == RADIO_MODE_P25 ? !CONFIG_P25 :
	    ch->mode == RADIO_MODE_NXDN ? !CONFIG_NXDN : ch->mode == RADIO_MODE_YSF ? !CONFIG_YSF :
	    ch->mode == RADIO_MODE_M17 ? !CONFIG_M17 : ch->mode == RADIO_MODE_DSTAR ? !CONFIG_DSTAR : !CONFIG_FM) {
		return TXDENY_MODE;
	}
	if (!trunk && !board_in_band(ch->tx_hz, true)) {
		return TXDENY_BAND;
	}
	if (board_hwopt_pending() != NULL) {
		// Unset, or stored but not applied until a restart: the transmitter may be set up for the wrong hardware
		return TXDENY_HWOPT;
	}
	if (sm->batt.level == BATT_CRITICAL) {
		return TXDENY_BATTERY;
	}
	if (bcl_busy(sm)) {
		return TXDENY_BUSY;
	}
	return TXDENY_NONE;
}

#if CONFIG_PA_LEVEL_GUIDE
static void pa_trial_stop(radio_sm_t *sm, bool finished)
{
	if (sm->view.pa_trial != RADIO_PA_ARMED && sm->view.pa_trial != RADIO_PA_KEYED)
		return;
	if (sm->view.pa_trial == RADIO_PA_KEYED && sm->view.state == RS_TX) {
		hw_tx_off();
		sm->pa_wait_release = sm->pa_wait_release || sm->ptt;
		sm->ptt = false;
		sm->view.state = RS_IDLE;
		sm->view.tx_auto = false;
		reset_tone(sm);
		outputs(sm);
	}
	sm->pa_pulse = false;
	sm->view.pa_trial = finished ? RADIO_PA_MEASURED : RADIO_PA_REFUSED;
	changed(sm);
}

static bool pa_trial_active(const radio_sm_t *sm)
{
	return sm->view.pa_trial == RADIO_PA_ARMED || sm->view.pa_trial == RADIO_PA_KEYED;
}

static void pa_trial_guard(radio_sm_t *sm, uint32_t now_ms)
{
	if (!pa_trial_active(sm))
		return;
	if (tx_held(sm) || sm->power_off_req || (int32_t)(now_ms - sm->pa_lease_deadline) >= 0)
		pa_trial_stop(sm, false);
	else if ((int32_t)(now_ms - sm->pa_deadline) >= 0)
		pa_trial_stop(sm, sm->pa_pulse && sm->view.state == RS_TX);
	else if (sm->view.pa_trial == RADIO_PA_KEYED && sm->view.state != RS_TX)
		pa_trial_stop(sm, false);
}

static void pa_store_hold(radio_sm_t *sm, const radio_req_t *req)
{
	if (req->arg < 0) {
		if (-req->arg == sm->view.pa_store_ack)
			sm->view.pa_store_held = false;
	} else if (!sm->view.pa_store_held) {
		const channel_t *ch = &sm->view.ch;
		sm->view.pa_store_ack = (uint8_t)req->arg;
		sm->view.pa_store_held = sm->view.state == RS_IDLE && !sm->ptt && !sm->pa_wait_release &&
			!sm->hotspot && !BENCH_HELD(sm) && !sm->power_off_req && !pa_trial_active(sm) &&
			req->arg2 != 0u && ch->rx_hz == req->arg2 && ch->tx_hz == req->arg2 &&
			ch->mode == RADIO_MODE_FM && !ch->rx_only && ch->tx_tone.type == TONE_NONE;
	}
	changed(sm);
}

static void pa_trial_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
	uint32_t packed = (uint32_t)req->arg;
	uint16_t step = (uint16_t)packed;
	uint8_t token = (uint8_t)(packed >> 24);
	if (step == 0u) {
		if (sm->view.pa_token == token)
			pa_trial_stop(sm, false);
		return;
	}
	if (sm->view.pa_trial == RADIO_PA_KEYED)
		return;

	uint8_t level = (uint8_t)((packed >> 16) & 15u);
	uint32_t hz = req->arg2;
	const channel_t *ch = &sm->view.ch;
	sm->view.pa_token = token;
	sm->view.pa_trial = RADIO_PA_REFUSED;
	sm->pa_pulse = false;
	changed(sm);
	if (sm->view.state != RS_IDLE || sm->hotspot || BENCH_HELD(sm) || sm->ptt || sm->pa_wait_release ||
	    sm->power_off_req ||
	    sm->board_mode != RADIO_MODE_FM || ch->mode != RADIO_MODE_FM || ch->rx_hz != hz || ch->tx_hz != hz ||
	    ch->tx_tone.type != TONE_NONE || tx_check(sm) != TXDENY_NONE ||
	    !pa_drive_valid(hz, level, step))
		return;
#if CONFIG_SCAN
	if (scan_on(&sm->scan))
		return;
#endif
#if CONFIG_SATELLITE_TLE
	if (sm->satellite_session)
		return;
#endif
	sm->pa_hz = hz;
	sm->pa_level = level;
	sm->pa_step = step;
	sm->pa_deadline = now_ms + RADIO_PA_ARM_MS;
	sm->pa_lease_deadline = now_ms + RADIO_PA_LEASE_MS;
	sm->view.pa_trial = RADIO_PA_ARMED;
	if ((packed & (1u << 20)) == 0u)
		return;

	sm->pa_pulse = true;
	if (!key_tx(sm, hz, (radio_bw_t)ch->bw, level, &ch->tx_tone, false)) {
		pa_trial_stop(sm, false);
		sm->pa_pulse = false;
		return;
	}
	sm->pa_deadline = now_ms + RADIO_PA_PULSE_MS;
	if (sm->view.tot_s == 1u)
		sm->pa_deadline = now_ms + 1000u;
	sm->view.state = RS_TX;
	sm->view.tx_auto = true;
	sm->view.tx_elapsed_ms = 0;
	sm->view.last_tx_ms = now_ms != 0u ? now_ms : 1u;
	sm->tx_start_ms = now_ms;
	outputs(sm);
}
#endif

// The power level has no drive at hz while another level has one, so another level would transmit
static bool level_uncalibrated(uint32_t hz, uint8_t power)
{
	uint16_t (*drive)(uint32_t, uint8_t) = board.radio->tx_drive_level;
	if (drive == NULL || !tx_limit_allows(hz) || drive(hz, power) != 0u) {
		return false;
	}
	for (uint8_t l = 0; l < board.power_count; l++) {
		if (l != power && drive(hz, l) != 0u) {
			return true;
		}
	}
	return false;
}

// The board didn't key a frequency tx_check passed: a hardware option it still needs, a power level its calibration
// gives no drive at this frequency while another level has one, or its own refusal, never the band
static uint8_t board_refusal(const radio_sm_t *sm, uint32_t hz)
{
	if (board_hwopt_pending() != NULL) {
		return TXDENY_HWOPT;
	}
	return !tx_held(sm) && level_uncalibrated(hz, sm->view.power) ? TXDENY_NO_PA_CAL : TXDENY_REFUSED;
}

// A busy refusal over a call the user hears is quiet: the screen says "Channel busy", and no tone covers the call. On
// FM that call plays on while PTT is held (deny_rx, set by ptt_down). With nothing playing (a wrong-tone carrier
// behind a closed squelch, a DMR call not ours) the tone is the only sign, so it plays
static void deny(radio_sm_t *sm, uint8_t reason)
{
	bool audible = sm->deny_rx;
#if CONFIG_DMR
	audible = audible || (sm->view.ch.mode == RADIO_MODE_DMR && sm->view.dmr.state == RDMR_RX);
#endif
	if (reason != TXDENY_BUSY) {
		sm->deny_rx = false;
	}
	sm->view.state = RS_TX_DENIED;
	sm->view.tx_deny = reason;
	sm->view.tot_warning = false;
	deny_led_start(sm);
	outputs(sm);
	changed(sm);
	if (reason != TXDENY_BUSY || !audible) {
		beep(sm, BEEP_TX_DENY);
	}
}

// The TX timer in the view, and the warning tot_warn_s before the time-out (FM and DMR)
static void tx_timer(radio_sm_t *sm, uint32_t now_ms)
{
	uint32_t elapsed = now_ms - sm->tx_start_ms;
	if (elapsed / 1000 != sm->view.tx_elapsed_ms / 1000) {
		changed(sm);
	}
	sm->view.tx_elapsed_ms = elapsed;
	uint16_t tot = sm->view.tot_s, warn = sm->set.tot_warn_s;
	if (tot != 0 && warn != 0 && tot > warn && !sm->tot_warned && elapsed >= (uint32_t)(tot - warn) * 1000u) {
		sm->tot_warned = true;
		sm->view.tot_warning = true;
		changed(sm);
		beep(sm, BEEP_TOT_WARN);
	}
}

#if CONFIG_DMR || CONFIG_AIR
// The talk permit before keying (CAP_BEEP_NOT_ON_AIR), in DMR and the air modes: the hold's minimum covers the beep's
// start (beep_busy is true from beep_play on); the hold lasts while the beep plays or its audio is still in the board's
// buffers, so none of it is left to reach the modulator
#define PERMIT_HOLD_MIN_MS	40u

static bool permit_busy(void)
{
#if CONFIG_BEEP
	const hal_audio_t *a = board.audio;
	return beep_busy() || (a != NULL && a->spk_pending != NULL && a->spk_pending());
#else
	return false;
#endif
}

// Whether the talk permit sounds on the speaker, in DMR and the air modes: the radio's own tone when the setting is
// the default (and the talk permit is on), else the start of transmission tone's sequence when it is set to sound there
static bool permit_local(const radio_sm_t *sm)
{
	return sig_out(sm, SIG_EV_BEGIN) == SIG_OUT_DEFAULT ? sm->set.talk_permit : sig_local_on(sm, SIG_EV_BEGIN);
}

// The talk permit on the speaker: the radio's own beep b, or the start tone's chain
static void permit_play(radio_sm_t *sm, uint8_t b)
{
	if (sm->view.ch.no_beep || !permit_local(sm)) {
		return;
	}
	if (sig_out(sm, SIG_EV_BEGIN) == SIG_OUT_DEFAULT) {
		beep(sm, b);
	} else {
		sig_local(sm, SIG_EV_BEGIN);
	}
}

// A call heard ended, in DMR and the air modes: the radio's call end tone, unless the channel free tone is set
static void idle_play(radio_sm_t *sm)
{
	if (sm->view.ch.no_beep) {
		return;
	}
	if (sig_out(sm, SIG_EV_IDLE) == SIG_OUT_DEFAULT) {
		beep(sm, BEEP_CALL_END);
	} else if (sig_local_on(sm, SIG_EV_IDLE)) {
		sig_local(sm, SIG_EV_IDLE);
	}
}
#endif

// --- DMR: the call stack on DMR channels (core/dmr/call), voice through core/dmr/ambe ---
#if CONFIG_DMR
static void add_name(radio_sm_t *sm, const contact_t *c)
{
	if (sm->name_count >= RADIO_NAMES_MAX || c->name[0] == '\0') {
		return;
	}
	radio_name_t *n = &sm->names[sm->name_count++];
	n->id = c->id;
	n->group = c->type != CONTACT_PRIVATE;
	memcpy(n->name, c->name, sizeof(n->name));
}

// A name for an ID: the channel's contacts (talk target, listen list), then the lookup cache, then every codeplug
// contact and, for a private ID, the DMR ID database (both read from flash once per ID, the answer cached, "" too)
static void find_name(radio_sm_t *sm, uint32_t id, bool group, char *out)
{
	out[0] = '\0';
	if (id == 0) {
		return;
	}
	for (uint8_t i = 0; i < sm->name_count; i++) {
		if (sm->names[i].id == id && sm->names[i].group == group) {
			memcpy(out, sm->names[i].name, CODEPLUG_NAME_LEN + 1);
			return;
		}
	}
	for (uint8_t i = 0; i < RADIO_LOOKUPS; i++) {
		if (sm->lookups[i].id == id && sm->lookups[i].group == group) {
			memcpy(out, sm->lookups[i].name, CODEPLUG_NAME_LEN + 1);
			return;
		}
	}
	radio_name_t *n = &sm->lookups[sm->lookup_next];
	sm->lookup_next = (uint8_t)((sm->lookup_next + 1u) % RADIO_LOOKUPS);
	n->id = id;
	n->group = group;
	n->name[0] = '\0';
	contact_name_lookup(id, group, n->name);
	memcpy(out, n->name, CODEPLUG_NAME_LEN + 1);
}

// The channel's talk target and listen list from the codeplug contacts, with their names for the screens
static void dmr_load_channel(radio_sm_t *sm)
{
	const channel_t *ch = &sm->view.ch;
	contact_t c;
	sm->name_count = 0;
	sm->listen_count = 0;
	sm->talk_id = 9;		// no contact: local talkgroup 9, the usual default
	sm->talk_private = false;
	sm->talk_ts = 0;
	if (sm->manual && (sm->manual_vfo != sm->view.vfo || sm->manual_ch != sm->view.channel_number)) {
		sm->manual = false;	// a chosen target lasts as long as its channel (temporary state, docs/ux)
	}
	if (sm->hear_all_latch && (sm->latch_vfo != sm->view.vfo || sm->latch_ch != sm->view.channel_number)) {
		sm->hear_all_latch = false;	// so does the hear all latch
	}
	if (sm->one_shot && (sm->view.vfo || sm->one_shot_ch != sm->view.channel_number)) {
		sm->one_shot = false;		// and a one-shot target
	}
	if (sm->view.vfo) {
		// The VFO's own target, kept with its other settings. It has no RX group list, so it hears its talkgroup,
		// all call and private calls to us, plus everything with digital monitor (docs/spec/dmr-voice.md 2)
		if (sm->vfo_talk_id != 0) {
			sm->talk_id = sm->vfo_talk_id;
			sm->talk_private = sm->vfo_talk_private;
		}
		return;
	}
	uint16_t talk = codeplug_channel_talk_contact(ch);
	if (talk != 0 && codeplug_contact(talk, &c)) {
		sm->talk_id = c.id;
		sm->talk_private = c.type == CONTACT_PRIVATE;
		sm->talk_ts = c.timeslot;
		add_name(sm, &c);
	}
	static listen_list_t list;	// only the radio task uses it
	if (ch->listen_list != 0 && codeplug_listen_list(ch->listen_list, &list)) {
		for (uint8_t i = 0; i < list.count; i++) {
			if (!codeplug_contact(list.contacts[i], &c)) {
				continue;
			}
			if (c.type != CONTACT_PRIVATE && sm->listen_count < CODEPLUG_LIST_LEN) {
				sm->listen[sm->listen_count++] = c.id;
			}
			add_name(sm, &c);
		}
	}
}

#if CONFIG_DMR_PRIVACY
static dmrPrivacyKey_t privacy_key;	// the call stack's privacy hook context (radio task only)

// A privacy change made during an over waits for its end (dmr_privacy_request): the over's LC was sent clear or
// private, and its voice must stay so. Folded in once no over is on; true when it was
static bool privacy_fold(radio_sm_t *sm)
{
	if (!sm->privacy_pending || sm->view.state == RS_TX) {
		return false;
	}
	sm->privacy_type = sm->privacy_pending_type;
	sm->privacy_key = sm->privacy_pending_key;
	sm->privacy_pending = false;
	return true;
}
#endif

// Hang time (ms) as the call stack's reply window (whole seconds, rounded up); 0 keeps the stack's default
static uint8_t hang_s(uint16_t ms, uint8_t dflt)
{
	if (ms == 0) {
		return dflt;
	}
	uint32_t s = (ms + 999u) / 1000u;
	return (uint8_t)(s > 30u ? 30u : s);
}

// Longest our DMR end tone waits for the audio path to open after the transmission (the engine's last burst)
#define DMR_END_WAIT_MS		400u


// Whether the talk permit sounds before keying on this channel: the board can't play it on air, and it is on
static bool permit_before_key(const radio_sm_t *sm)
{
	return CONFIG_BEEP && (board.caps & CAP_BEEP_NOT_ON_AIR) != 0 && permit_local(sm) && !sm->view.ch.no_beep;
}

// A scan that carries digital monitor from stop to stop (any but dual watch)
static bool scan_carries_hear_all(const radio_sm_t *sm)
{
#if CONFIG_SCAN
	return scan_on(&sm->scan) && sm->scan.kind != SCAN_DUAL;
#else
	(void)sm;
	return false;
#endif
}

// Digital monitor on now: latched on this channel, or carried by a zone or VFO scan started with it on, so every
// stop hears every talkgroup and a call on any of them holds the scan (#595)
static bool hear_all_on(const radio_sm_t *sm)
{
	if (sm->scan_hear_all && scan_carries_hear_all(sm)) {
		return true;
	}
	return sm->hear_all_latch;
}

#if CONFIG_DMR_PRIVACY
// A modem with its own vocoder, on a channel with privacy or a key: the voice frames through the MCU, so the stack
// scrambles and descrambles them (hal_vf_mode_t). The hotspot sets its own route
static bool modem_codec;
static void modem_codec_set(const radio_sm_t *sm, bool on)
{
	const hal_dmr_modem_t *m = board.dmr;

	if (sm->hotspot || !board_modem_voice() || m == NULL || m->voice_frames == NULL)
		return;
	modem_codec = on && m->rec_frame != NULL && m->play_frame != NULL;
	m->voice_frames(modem_codec ? HAL_VF_CODEC : HAL_VF_OFF);
}
#define MODEM_CODEC	modem_codec
#else
#define MODEM_CODEC	false
#endif

static void dmr_configure(radio_sm_t *sm)
{
#if CONFIG_DMR_PRIVACY
	privacy_fold(sm);
#endif
	const channel_t *ch = &sm->view.ch;
	dmr_call_config_t cfg;
	dmr_call_config_default(&cfg);
	cfg.own_id = ch->dmr_id != 0 ? ch->dmr_id : sm->own_id;
	cfg.cc = ch->color_code & 0x0Fu;
	// The talk target: a one-shot target (the focused row PTT went to), else one chosen for now, else the channel's.
	// A timeslot chosen for now beats a contact's timeslot override
	uint8_t ts_override = sm->one_shot ? 0 : sm->manual ? sm->manual_ts : sm->talk_ts;
	if (sm->temp_ts != 0) {
		ts_override = sm->temp_ts;
	}
	cfg.ts = ts_override != 0 ? ts_override : (ch->timeslot == 2 ? 2 : 1);
	cfg.rmo = ch->tx_hz != 0 && ch->rx_hz != ch->tx_hz && !ch->dmo;
#if CONFIG_SFR
	// A user of a single frequency repeater: the inbound slot and its sync, the copies heard (sfr.md 4)
	sfrConfig_t sc;
	sm->view.dmr.sfr_role = radio_sfr_channel(ch, &sc);
	sm->view.dmr.sfr_inbound = sc.inboundSlot;
	if (sfrRoleIsUser(sm->view.dmr.sfr_role) && !cfg.rmo) {
		cfg.sfr_user = true;
		radio_sfr_user(&sc, &cfg.ts, &cfg.tx_sync, &cfg.rx_sync, &cfg.cc2);
		cfg.sfr_rx = sm->set.sfr_rx;
	}
#endif
	cfg.talk_target.id = sm->one_shot ? sm->one_shot_id : sm->manual ? sm->manual_id : sm->talk_id;
	cfg.talk_target.private_call = sm->one_shot ? sm->one_shot_private : sm->manual ? sm->manual_private :
		sm->talk_private;
	// Digital monitor is the hear all latch alone, as on P25, NXDN and YSF. The FM monitor latch (the squelch held open,
	// Quick > Monitor on an FM channel) outlives a change to a DMR channel: taken as hear all there, it played every
	// talkgroup while digital monitor read Off (from lyra XE1POC's fork, CREDITS.md)
	cfg.listen.hear_all = hear_all_on(sm) || mode_searching(sm);
	// Digital monitor hears everything on the frequency: any color code, either timeslot (dmr-voice.md 1)
	cfg.listen.any_cc = cfg.listen.both_ts = cfg.listen.hear_all;
	cfg.listen.groups = sm->listen;
	cfg.listen.group_count = sm->listen_count;
	cfg.listen.accept_bad_crc = ch->accept_bad_crc;
	// The channel's TX time-out when it has one, else the radio's
	cfg.tot_s = sm->view.tot_s;	// apply_tot: the channel's, else the radio's
	if (sm->set.reply_s <= 30u) {
		cfg.reply_window_s = cfg.reply_window_private_s = sm->set.reply_s;	// the radio's setting
	} else {
		cfg.reply_window_s = hang_s(sm->group_hang_ms, cfg.reply_window_s);
		cfg.reply_window_private_s = hang_s(sm->private_hang_ms, cfg.reply_window_s);
	}
	sm->win_group_s = cfg.reply_window_s;
	sm->win_private_s = cfg.reply_window_private_s != 0 ? cfg.reply_window_private_s : cfg.reply_window_s;
#if CONFIG_DMR_GPS
	// The channel's own position setting for its timeslot (the codeplug): GPS Info in its calls with the radio-wide
	// setting off too
	sm->view.dmr.gps_tx_channel = !sm->view.vfo &&
		(ch->alias_tx & (cfg.ts == 2 ? CODEPLUG_ALIAS_TS2_GPS : CODEPLUG_ALIAS_TS1_GPS)) != 0;
#endif
	bool alias = false;
#if CONFIG_DMR_TALKER_ALIAS
	alias = sm->radio_name[0] != '\0' && !sm->view.vfo &&
		(ch->alias_tx & (cfg.ts == 2 ? CODEPLUG_ALIAS_TS2_TEXT : CODEPLUG_ALIAS_TS1_TEXT)) != 0;
	if (alias) {
		memcpy(cfg.tx_alias, sm->radio_name, sizeof(sm->radio_name));
		cfg.tx_alias_format = DMR_TA_ISO8;
	}
#endif
	bool privacy = false;
#if CONFIG_DMR_PRIVACY
	privacy = ch->kind != CODEPLUG_KIND_DMR_AES && sm->privacy_type != DMR_PRIVACY_OFF;
	if (privacy) {
		privacy_key.type = (dmrPrivacyType_t)sm->privacy_type;
		privacy_key.key = sm->privacy_key;
		cfg.privacy = dmrPrivacyCallHook;
		cfg.privacy_ctx = &privacy_key;
		cfg.tx_fid = dmrPrivacyFID(privacy_key.type, cfg.tx_fid);
		cfg.tx_svc = dmrPrivacyServiceOptions(privacy_key.type, cfg.tx_svc);
	}
#endif
#if CONFIG_DMR_AES
	privacy = radio_aes_configure(ch, &cfg) || privacy;
#endif
#if CONFIG_DMR_EMERGENCY
	// In emergency: every call carries the emergency service option, goes to the emergency target, and doesn't wait
	// for a busy channel (docs/spec/dmr-emergency.md 3)
	if (dmr_emergency_in_progress()) {
		uint32_t id;
		bool priv;
		dmr_emergency_target(&id, &priv);
		if (id != 0) {
			cfg.talk_target.id = id;
			cfg.talk_target.private_call = priv;
		}
		cfg.tx_svc |= DMR_SVC_EMERGENCY;
		cfg.access = DMR_ACCESS_IMPOLITE;
	}
	sm->em_cfg_serial = dmr_emergency_config_serial();
#endif
	if (permit_before_key(sm)) {
		cfg.permit_hold_ms = PERMIT_HOLD_MIN_MS;
		cfg.permit_busy = permit_busy;
	}
	if (board_modem_voice())
		cfg.tx_ahead = MODEM_VOICE_TX_AHEAD;
#if CONFIG_DMR_TRUNK
	// A trunked system: both slots on the control channel; on a payload channel the engine chose the call, so it
	// plays whatever its talkgroup, and PTT talks to it
	if (sm->t3_on) {
		cfg.own_id = t3s.cfg.own_id;	// the system's ID: calls to it, and the source of ours
		cfg.both_slots = sm->t3_both;
		// Digital monitor follows every grant (t3_monitor), not every burst: the call plays on its own slot and the
		// system's color code, while the other slot carries another call
		cfg.listen.any_cc = cfg.listen.both_ts = false;
		if (t3m.state == T3_FOLLOW) {
			const t3_call_t *c = &t3m.call;
			cfg.listen.hear_all = true;
			cfg.talk_target.private_call = !c->group;
			cfg.talk_target.id = c->group || c->src == cfg.own_id ? c->dst : c->src;
			// 361-2 5.3.2.1, 5.3.3.1: a broadcast or all-call says so in its LC, whatever grant came back (a
			// TV_GRANT to an all-unit ID is one too, table 7.11)
			if (c->ours && (c->op == T3_OP_BTV_GRANT || (c->group && c->dst >= T3_ID_ALLMSIDL))) {
				cfg.tx_svc |= DMR_SVC_BROADCAST;
			}
		}
		cfg.reply_window_s = cfg.reply_window_private_s = 0;
	}
#endif
	dmr_call_configure(&cfg);
#if CONFIG_SIG_TONES
	sm->dmr_end_wait = false;	// a pending end tone belongs to the channel it was sent on
#endif
	sm->view.dmr.own_id = cfg.own_id;
	// The channel's color code, timeslot and repeater mode in the same update as the channel: dmr_publish copies the
	// stack's own only at the next tick, and a reader between the two (dual watch's snapshot at each hop) would take
	// the old channel's timeslot for the new one
	sm->view.dmr.cc = cfg.cc;
	sm->view.dmr.ts = cfg.ts;
	sm->view.dmr.rmo = cfg.rmo;
	sm->view.dmr.hear_all = cfg.listen.hear_all;
	sm->view.dmr.hear_all_latch = hear_all_on(sm);
	sm->view.dmr.one_shot = sm->one_shot;
	sm->view.dmr.target_manual = sm->manual;
	// The target with its flags in one update (dmr_publish copies the stack's own at the next tick): a reader never
	// sees the new manual / one-shot flag beside the old target
	sm->view.dmr.target_id = cfg.talk_target.id;
	sm->view.dmr.target_private = cfg.talk_target.private_call;
	find_name(sm, cfg.talk_target.id, !cfg.talk_target.private_call, sm->view.dmr.target_name);
	sm->view.dmr.alias_tx = alias;
	sm->view.dmr.privacy = privacy;
#if CONFIG_DMR_PRIVACY
	modem_codec_set(sm, privacy);
#endif
}

// The VFO's talk target (typed, a contact): a setting of the VFO, kept with it, and in force from now on
static void vfo_set_talk(radio_sm_t *sm, uint32_t id, bool private_call)
{
	sm->vfo_talk_id = id;
	sm->vfo_talk_private = private_call;
	sm->talk_id = id;
	sm->talk_private = private_call;
	sm->one_shot = false;		// an explicit choice replaces a one-shot or call back target
	sm->manual = false;
	if (sm->dmr_running) {
		dmr_configure(sm);
		sm->dmr_serial = dmr_call_view()->serial - 1u;	// publish the new target at the next tick
	}
	changed(sm);
}

// A talk target (typed, a contact, a call back): reconfigures the stack, which ends the reply window. On a channel
// it is for now; in the VFO a typed or picked one (keep) is the VFO's own target, a call back is for now
static void dmr_set_manual(radio_sm_t *sm, uint32_t id, bool private_call, uint8_t ts, bool keep)
{
	if (id == 0 || id > DMR_ID_MAX) {
		return;
	}
	if (sm->view.vfo && keep) {
		if (CONFIG_VFO_DMR) {
			vfo_set_talk(sm, id, private_call);
		}
		return;
	}
	if (sm->view.ch.mode != RADIO_MODE_DMR) {
		return;
	}
	sm->one_shot = false;		// an explicit choice replaces a one-shot target
	sm->manual = true;
	sm->manual_id = id;
	sm->manual_private = private_call;
	sm->manual_ts = ts;
	sm->manual_ch = sm->view.channel_number;
	sm->manual_vfo = sm->view.vfo;
	if (sm->dmr_running) {
		dmr_configure(sm);
		sm->dmr_serial = dmr_call_view()->serial - 1u;	// publish the new target at the next tick
	}
	changed(sm);
}

// The stack follows a change of the channel's DMR settings (temporary color code, timeslot, hear all)
static void dmr_reconfigure(radio_sm_t *sm)
{
	if (sm->dmr_running) {
		dmr_configure(sm);
		sm->dmr_serial = dmr_call_view()->serial - 1u;	// publish at the next tick
	}
	changed(sm);
}

// Digital monitor (the hear all latch: every talkgroup on the slot and color code) on or off, for this channel, and
// during a scan for the rest of the scan (RREQ_DMR_HEAR_ALL, and the monitor key's press on DMR)
static void set_hear_all_latch(radio_sm_t *sm, bool on)
{
	if (on == hear_all_on(sm)) {
		return;
	}
	sm->hear_all_latch = on;
	sm->scan_hear_all = on;
	sm->latch_ch = sm->view.channel_number;
	sm->latch_vfo = sm->view.vfo;
	// On here only where a channel has digital monitor: asked for at an FM stop, it waits for the next digital one
	sm->view.dmr.hear_all_latch = on && radio_dmon_mode(&sm->view.ch);
	dmr_reconfigure(sm);
#if CONFIG_AIR
	if (air_running()) {
		air_apply(sm);	// NXDN or P25: the receive RAN or NAC and the group squelch (not while transmitting:
				// the end of the transmission applies it)
	}
#endif
}

// A timeslot for now (RREQ_DMR_TS). The slot the radio would use without it (a contact's override, else the
// channel's) clears it again
static void dmr_set_timeslot(radio_sm_t *sm, int32_t ts, bool busy)
{
	if (sm->view.ch.mode != RADIO_MODE_DMR || (ts != 1 && ts != 2)) {
		return;
	}
	if (busy) {
		// A data burst list (ARS after a slot change, a position) is not the user's transmission: the change waits
		// for its end instead of being lost (a TS2 call went out on TS1, 2026-10-27)
		if (sm->view.state == RS_TX && sm->tx_no_ptt && !sm->hotspot) {
			sm->ts_pending = (uint8_t)ts;
		}
		return;
	}
	sm->ts_pending = 0;
	if (sm->view.vfo) {
		// The VFO's own slot, not a temporary change
		if (ts != sm->view.ch.timeslot) {
			sm->view.ch.timeslot = (uint8_t)ts;
			sm->vfo_ch.timeslot = (uint8_t)ts;
			dmr_reconfigure(sm);
		}
		return;
	}
	uint8_t over = sm->one_shot ? 0 : sm->manual ? sm->manual_ts : sm->talk_ts;
	uint8_t natural = over != 0 ? over : (sm->base_ts == 2 ? 2 : 1);
	uint8_t want = ts == natural ? 0 : (uint8_t)ts;
	if (want == sm->temp_ts) {
		return;
	}
	sm->temp_ts = want;
	sm->view.ch.timeslot = want != 0 ? want : sm->base_ts;
	set_temporary(sm);
	dmr_reconfigure(sm);
}

#if CONFIG_SFR

// The repeater role lets go of the modem and the keying
static void sfr_rpt_end(radio_sm_t *sm)
{
	if (!sm->sfr_rpt) {
		return;
	}
	radio_sfr_stop();
	if (sm->dmr_keyed) {
		sm->dmr_keyed = false;
		hw_tx_off();
	}
	sm->sfr_rpt = false;
	sm->view.dmr.sfr_rpt = false;
	sm->view.dmr.sfr_keyed = false;
	sm->view.dmr.sfr_busy = false;
}

// The repeater role waits while the radio may not transmit (TX inhibit, the battery, the band) and while a scan or dual
// watch runs: they visit the channel to listen, and their activity check reads the call stack
static bool sfr_rpt_wait(radio_sm_t *sm)
{
#if CONFIG_SCAN
	if (scan_on(&sm->scan)) {
		return true;
	}
#endif
	return tx_check(sm) != TXDENY_NONE;
}

#if CONFIG_SFR_CWID
#define SFR_RPT_RESUMING(sm)	((sm)->cw_sfr)	// back from its CW ID: the same role, its counters carry on
#else
#define SFR_RPT_RESUMING(sm)	false
#endif

// A channel whose SFR role is a repeater: the runner takes the modem instead of the call stack, and the keying is armed
// on the channel's frequency for the modem's per-burst keying, as in hotspot mode. Not while it must wait (sfr_rpt_wait),
// or when the board won't key: then the channel is an ordinary one. False: the call stack's channel
static bool sfr_rpt_begin(radio_sm_t *sm)
{
	static const subtone_t none = { TONE_NONE, 0 };
	const channel_t *ch = &sm->view.ch;
	sfrConfig_t sc;

	sm->view.dmr.sfr_role = radio_sfr_channel(ch, &sc);
	sm->view.dmr.sfr_inbound = sc.inboundSlot;
	sfr_rpt_end(sm);
	sm->sfr_denied = false;
	if (!sfrRoleIsRepeater(sm->view.dmr.sfr_role) || board.dmr == NULL) {
		return false;
	}
	if (sfr_rpt_wait(sm)) {
		sm->sfr_denied = true;	// radio_sm_tick starts the role once it may
		return false;
	}
	if (sm->dmr_running) {
		dmr_call_ptt(false);
		dmr_call_stop();
		ambeVoiceStop();
		sm->dmr_running = false;
	}
	if (!radio_sfr_start(board.dmr, &sc, sm->set.rpt_beacon ? sm->set.roam_beacon_s : 0, sm->set.roam_beacon_len_s,
			     SFR_RPT_RESUMING(sm), 0)) {	// the beacon schedule starts at the first poll
		return false;
	}
	sm->dmr_keyed = key_tx(sm, ch->tx_hz, RADIO_BW_12K5, sm->view.power, &none, false);
	if (!sm->dmr_keyed) {
		radio_sfr_stop();	// the board refused the keying: no repeater that can't send
		return false;
	}
#if CONFIG_SFR_CWID
	if (!sm->cw_sfr) {
		memset(&sm->cwid, 0, sizeof(sm->cwid));	// a new role (not back from its ID): the first ID after its first
	}						// transmission
#endif
	sm->sfr_rpt = true;
	sm->view.dmr.sfr_rpt = true;
	sm->view.dmr.active = false;
	return true;
}
#endif

// A modem with its own voice (CAP_MODEM_VOICE): the stack still paces the call's bursts, but nothing it gives the
// modem is voiced and nothing it hears is played. The modem keys its vocoder and speaker path itself. With the
// frames through the MCU (MODEM_CODEC) the encoder's frames are the source and the decoder plays what the stack gives
static bool modem_voice_next(uint8_t ambe72[DMR_AMBE_FRAME_BYTES], void *ctx)
{
	(void)ctx;
	if (MODEM_CODEC)
		return board.dmr->rec_frame(ambe72);
	memset(ambe72, 0, DMR_AMBE_FRAME_BYTES);
	return true;
}

static void modem_voice_frame(const uint8_t ambe72[DMR_AMBE_FRAME_BYTES], void *ctx)
{
	(void)ctx;
	if (MODEM_CODEC)
		board.dmr->play_frame(ambe72);
}

static void modem_voice_lost(void *ctx)
{
	(void)ctx;
}

static const dmr_voice_source_t modem_voice_source = { .next = modem_voice_next };
static const dmr_voice_sink_t modem_voice_sink = { .frame = modem_voice_frame, .lost = modem_voice_lost };

// On a DMR channel, after set_mode(DMR) and rx(): configure, and start the stack if it isn't running
static void dmr_begin(radio_sm_t *sm)
{
	if (sm->dmr_killed) {
		sm->view.dmr.active = false;	// killed (6.4.10.0): no DMR at all, conventional or trunked, PTT denied
		return;
	}
#if CONFIG_SFR
	if (sfr_rpt_begin(sm)) {
		return;
	}
#endif
	// A new frequency with the stack running: the receiver drops the slot timing it took on the last one and searches
	// again. Without it a modem may keep that timing and decode nothing from another transmitter until its own stale
	// restart, 390-600 ms later: longer than a scan's dwell (gotchas 17.2). A start (set_mode) searches anyway
	if (sm->dmr_running && sm->dmr_rx_hz != sm->view.ch.rx_hz) {
		board.dmr->rx_restart();
	}
	sm->dmr_rx_hz = sm->view.ch.rx_hz;
	dmr_load_channel(sm);
	dmr_configure(sm);
	if (!sm->dmr_running && board.dmr != NULL) {
		sm->dmr_running = dmr_call_start();
	}
	sm->view.dmr.active = sm->dmr_running;
	sm->dmr_serial = dmr_call_view()->serial - 1u;	// copy the stack's view at the next tick
}

// A split or color code change in the VFO, whose SFR role reads both (radio_sfr_channel): the role is looked at again,
// so a repeater stops on a split and starts on one frequency, and takes a new color code
static void dmr_reconfigure_sfr(radio_sm_t *sm)
{
#if CONFIG_SFR
	if (sm->view.vfo && sm->view.ch.mode == RADIO_MODE_DMR && (sm->sfr_rpt || sm->view.ch.sfr_flag1 != 0)) {
		dmr_begin(sm);
		changed(sm);
		return;
	}
#endif
	dmr_reconfigure(sm);
}

// Leaving DMR (or into hotspot mode): drop any transmission, stop the stack and the PCM stream
static void dmr_end(radio_sm_t *sm)
{
#if CONFIG_AIR
	air_stop(sm);
#endif
#if CONFIG_SFR
	sfr_rpt_end(sm);
#endif
	dmr_call_ptt(false);
	dmr_call_stop();
	ambeVoiceStop();
	if (sm->dmr_keyed) {
		sm->dmr_keyed = false;
		hw_tx_off();
	}
	sm->dmr_running = false;
#if CONFIG_SFR
	sm->view.dmr.sfr_role = SFR_ROLE_OFF;	// no role in force outside DMR (the VFO keeps its stored one in FM)
	sm->view.dmr.sfr_inbound = 0;
#endif
#if CONFIG_MODE_SEARCH
	if (!sm->ms_tuning)	// a mode search comes back to the same VFO
#endif
	{
		sm->manual = false;		// a chosen talk target ends with the channel
		sm->view.dmr.target_manual = false;
		sm->one_shot = false;
		sm->view.dmr.one_shot = false;
		sm->hear_all_latch = false;	// and so does the hear all latch
		sm->view.dmr.hear_all_latch = false;
	}
	sm->view.dmr.hear_all = false;
	memset(&sm->view.dmr.call, 0, sizeof(sm->view.dmr.call));
	sm->view.dmr.active = false;
	sm->view.dmr.state = RDMR_IDLE;
	sm->view.dmr.reply_active = false;
	sm->view.dmr.alias[0] = '\0';
}

static uint8_t dmr_deny_reason(uint8_t err)
{
	switch (err) {
	case DMR_TX_ERR_BUSY: return TXDENY_BUSY;
	case DMR_TX_ERR_NO_REPEATER: return TXDENY_NO_REPEATER;
	case DMR_TX_ERR_REJECTED:
	case DMR_TX_ERR_STALLED: return TXDENY_REJECTED;	// stalled: the modem never sent a burst
	case DMR_TX_ERR_TIMEOUT: return TXDENY_TIMEOUT;
	case DMR_TX_ERR_CEASED: return TXDENY_CEASED;
	case DMR_TX_ERR_CRYPT: return TXDENY_AES_KEY;
	case DMR_TX_ERR_MODEM_FAULT: return TXDENY_MODEM_FAULT;
	default: return TXDENY_NO_DMR;
	}
}

static bool dmr_tx_phase(uint8_t phase)
{
	return phase == DMR_CALL_PHASE_TX_ACCESS || phase == DMR_CALL_PHASE_TX_WAKEUP ||
		phase == DMR_CALL_PHASE_TX_VOICE || phase == DMR_CALL_PHASE_TX_ENDING || phase == DMR_CALL_PHASE_TX_DATA ||
		phase == DMR_CALL_PHASE_TX_PERMIT;
}

#if CONFIG_DMR_GPS
// Our position for DMR GPS Info (docs/spec/dmr-voice.md): the position service's (GPS, host, fixed). send: the
// "send position in DMR calls" setting
static bool own_position(int32_t *lat, int32_t *lon, uint32_t *err_m, bool *send, uint32_t now_ms)
{
#if CONFIG_POSITION
	return position_now(lat, lon, err_m, send, now_ms);
#else
	(void)lat;
	(void)lon;
	(void)err_m;
	(void)now_ms;
	*send = false;
	return false;	// built without a position source
#endif
}

// At PTT: our GPS Info for this transmission, or none. It goes out when the radio-wide setting or the channel's own
// (the codeplug) asks for it
static void dmr_gps_tx(const radio_sm_t *sm, uint32_t now_ms)
{
	int32_t lat, lon;
	uint32_t err_m;
	bool send;
	if (own_position(&lat, &lon, &err_m, &send, now_ms) && (send || sm->view.dmr.gps_tx_channel)) {
		dmr_gps_t g = { .err = dmr_gps_err_code(err_m), .lat = lat, .lon = lon };
		dmr_call_set_tx_gps(&g);
	} else {
		dmr_call_set_tx_gps(NULL);
	}
}
#endif

static void copy_call(radio_sm_t *sm, const dmr_caller_t *c, radio_dmr_call_t *out, uint32_t now_ms)
{
	out->src = c->src;
	out->dst = c->dst;
	out->group = c->group;
	out->to_us = c->to_us;
	out->encrypted = c->encrypted;
	out->emergency = c->emergency;
	out->pi_header = c->pi_header;
	find_name(sm, c->src, false, out->src_name);
	find_name(sm, c->dst, c->group, out->dst_name);
	out->gps_valid = false;
	out->gps_range = false;
#if !CONFIG_DMR_GPS
	(void)now_ms;
#else
	if (c->gps_valid) {
		int32_t lat, lon;
		uint32_t err_m;
		bool send;
		out->gps_valid = true;
		out->gps_err = c->gps.err;
		out->gps_lat = c->gps.lat;
		out->gps_lon = c->gps.lon;
		if (own_position(&lat, &lon, &err_m, &send, now_ms)) {
			out->gps_range = true;
			dmr_gps_range(lat, lon, c->gps.lat, c->gps.lon, &out->gps_dist_m, &out->gps_bearing);
		}
	}
#endif
}

// The stack's view into radio_view_t.dmr
static void dmr_publish(radio_sm_t *sm, uint32_t now_ms)
{
	const dmr_call_view_t *cv = dmr_call_view();
	radio_dmr_view_t *d = &sm->view.dmr;
	if (cv->serial == sm->dmr_serial) {
		return;
	}
	sm->dmr_serial = cv->serial;
	switch (cv->phase) {
	case DMR_CALL_PHASE_RX_VOICE: d->state = RDMR_RX; break;
	case DMR_CALL_PHASE_RX_BUSY: d->state = RDMR_RX_OTHER; break;
	case DMR_CALL_PHASE_TX_ACCESS:
	case DMR_CALL_PHASE_TX_WAKEUP: d->state = RDMR_TX_WAIT; break;
	case DMR_CALL_PHASE_TX_VOICE: d->state = RDMR_TX; break;
	case DMR_CALL_PHASE_TX_ENDING: d->state = RDMR_TX_ENDING; break;
	case DMR_CALL_PHASE_TX_DATA: d->state = RDMR_TX_DATA; break;
	case DMR_CALL_PHASE_TX_PERMIT: d->state = RDMR_TX_PERMIT; break;
	default: d->state = RDMR_IDLE; break;
	}
	d->codec = sm->codec;
	d->cc = cv->cc;
	d->ts = cv->ts;
	d->rx_cc = cv->rx_cc;
	d->rx_ts = cv->rx_ts;
	d->rmo = cv->rmo;
	d->repeater_up = cv->repeater_up;
	d->target_id = cv->tx_target.id;
	d->target_private = cv->tx_target.private_call;
	find_name(sm, d->target_id, !d->target_private, d->target_name);
	d->reply_active = cv->reply_active;
	d->reply_s = cv->reply_s;
	d->one_shot = sm->one_shot;
#if CONFIG_DMR_EMERGENCY
	bool emergency = cv->caller.emergency;
#if CONFIG_DMR_TRUNK
	// Trunked: the grant's Emergency flag too (table 7.11), should a site's voice LC lose its option bit
	emergency |= sm->t3_on && t3m.state == T3_FOLLOW && t3m.call.emergency && !t3m.call.ours;
#endif
	if (d->state == RDMR_RX && emergency) {
		dmr_emergency_heard(DMR_EMERGENCY_ALERT_CALL, cv->caller.src, cv->caller.dst, cv->caller.group, cv->call_start_ms);
	}
#endif
	if (d->state != RDMR_IDLE) {
		copy_call(sm, &cv->caller, &d->call, now_ms);
		d->late_entry = cv->caller.late_entry;
#if CONFIG_DMR_TALKER_ALIAS
		memcpy(d->alias, cv->caller.alias, sizeof(d->alias));
		d->alias[RADIO_ALIAS_MAX] = '\0';
#else
		d->alias[0] = '\0';
#endif
	}
	if (cv->rssi_dbm != 0 || d->state == RDMR_RX || d->state == RDMR_RX_OTHER) {
		d->rssi_dbm = cv->rssi_dbm;	// an RX call without a modem level gets the held one at the next poll
	}
	d->call_ms = cv->call_ms;
	if (cv->last_heard_ms != 0) {
		copy_call(sm, &cv->last_heard, &d->last, now_ms);
		d->last_ms = cv->last_heard_ms;
	}
	d->underruns = cv->tx_underruns;
	d->tx_released = cv->tx_released;
	changed(sm);
}

// A look at the other channel (dual_wait_service) plays no DMR call it finds: the stack has no voice sink while it
// runs, so nothing reaches the vocoder or the speaker, and the radio shows no reception, as FM's squelch stays shut.
// Followed every poll, so a look ended any way (a tune, a stop, PTT) gives the voice back
static void dmr_look_mute(radio_sm_t *sm)
{
#if CONFIG_DUAL_WATCH
	bool look = dual_peeking(sm);
	if (look != sm->dual_look_muted) {
		sm->dual_look_muted = look;
		dmr_call_set_voice(look ? NULL : ambeVoiceSink(), ambeVoiceSource());
	}
#else
	(void)sm;
#endif
}

// Follow the stack: release the board's TX arming once the stack is off the air (after the modem's TX done), PTT
// refusals, TX while the stack sends without PTT, the RX state from the calls and data heard
static void dmr_follow(radio_sm_t *sm, uint32_t now_ms)
{
	const dmr_call_view_t *cv = dmr_call_view();
	bool tx = dmr_tx_phase(cv->phase);

	if (cv->wake_sent != sm->wake_seen) {
		sm->wake_seen = cv->wake_sent;
		sm->wake_led = true;	// a wake-up burst just went out: one blink
		sm->wake_led_ms = now_ms;
	}

	if (sm->dmr_keyed && !tx) {
		sm->dmr_keyed = false;
#if CONFIG_DMR_TRUNK
		if (sm->t3_on) {
			sm->t3_tx_end_ms = now_ms != 0 ? now_ms : 1;	// for the turnaround (t3_tap)
		}
#endif
		// The stack is off the air: the receiver stays as the last burst left it when it can (a reply in our own
		// timeslot comes 30 ms after our terminator; a receive set-up then misses it)
		if (board.radio->dmr_tx_end == NULL || !hw_dmr_tx_end()) {
			hw_tx_off();
		}
	}
	if (sm->ptt) {
		sm->tx_no_ptt = false;	// the user keyed: that transmission counts
		if (sm->view.tx_auto) {
			sm->view.tx_auto = false;
			changed(sm);
		}
		if (cv->phase == DMR_CALL_PHASE_TX_DENIED && sm->view.state != RS_TX_DENIED) {
			deny(sm, dmr_deny_reason(cv->tx_error));
#if CONFIG_DMR_ROAMING
			if (cv->tx_error == DMR_TX_ERR_NO_REPEATER) {
				roam_trigger(&sm->roam, ROAM_WHY_TX_FAIL);	// the site didn't wake: look for another
			}
#endif
		}
	} else if (tx && !sm->hotspot && sm->view.state != RS_TX && sm->view.state != RS_TX_DENIED) {
		// On the air without PTT: a data burst list (ARS, SMS, a position, the IP gateway) or a roaming probe. The
		// view says TX like a call does, so the strip, the LEDs and everything that asks whether the radio is
		// transmitting see it
		sm->view.state = RS_TX;
		sm->tx_no_ptt = true;
		sm->view.tx_auto = true;
		sm->view.last_tx_ms = now_ms != 0 ? now_ms : 1;
		sm->view.tx_deny = TXDENY_NONE;
		sm->view.tx_elapsed_ms = 0;
		sm->tx_start_ms = now_ms;
		sm->tot_warned = false;
		sm->view.tot_warning = false;
		changed(sm);
	} else if (sm->view.state == RS_TX && !tx) {
		bool data = sm->view.dmr.state == RDMR_TX_DATA;
		sm->tx_no_ptt = false;
		sm->view.state = RS_IDLE;
		sm->view.tx_deny = TXDENY_NONE;
		changed(sm);
		if (sm->ts_pending != 0) {
			uint8_t ts = sm->ts_pending;
			sm->ts_pending = 0;	// taken or refused now, never left for a later transmission
			dmr_set_timeslot(sm, ts, sm->hotspot);
		}
		if (cv->tx_error == DMR_TX_ERR_NO_REPEATER && !data) {	// a data sender hears about its own failure
			// A short press goes on waking the repeater after the release: its failure still gets the deny tone and
			// the deny flash
			beep(sm, BEEP_TX_DENY);
			deny_led_start(sm);
#if CONFIG_DMR_ROAMING
			roam_trigger(&sm->roam, ROAM_WHY_TX_FAIL);
#endif
		}
	}
#if CONFIG_DMR_PRIVACY
	// A privacy change made during the over: from the next key-up, once the stack is off the air, however the over
	// ended (PTT let go, or refused: a time-out or a repeater drop goes through RS_TX_DENIED, not the branch above,
	// and is taken in when PTT is let go; a dmr_configure meanwhile takes it in too)
	if (!tx && sm->view.state != RS_TX_DENIED && privacy_fold(sm) && sm->dmr_running) {
		dmr_configure(sm);
	}
#endif
#if CONFIG_DMR_GPS && CONFIG_APRS_RX
	// A caller's position (ETSI GPS Info) into the APRS station list, once per change of the call view
	if (cv->serial != sm->dmr_serial && cv->phase <= DMR_CALL_PHASE_RX_BUSY && cv->caller.gps_valid) {
		aprs_dmr_heard(cv->caller.src, cv->caller.alias, cv->caller.gps.lat, cv->caller.gps.lon, now_ms);
	}
#endif
	dmr_publish(sm, now_ms);
	dmr_look_mute(sm);
	if (sm->view.state != RS_TX && sm->view.state != RS_TX_DENIED) {
		bool rx = cv->state == DMR_CALL_STATE_RX && !dual_peeking(sm);
		if (rx && sm->view.state != RS_RX) {
			sm->view.state = RS_RX;
			changed(sm);
		} else if (!rx && sm->view.state == RS_RX) {
			end_reception(sm, now_ms);
			changed(sm);
		}
	}
	if (sm->view.state == RS_TX) {
		tx_timer(sm, now_ms);
	}
	outputs(sm);

	// Talk permit when the voice goes on air (unless turned off in the settings), call end when a call we played
	// ends (neither on no-beep channels). A board whose beeps can't sound on air plays a short permit before keying
	// instead, in the stack's hold (permit_seq)
	bool early = (board.caps & CAP_BEEP_NOT_ON_AIR) != 0;
	uint8_t permit = early ? BEEP_TX_PERMIT_SHORT : BEEP_TX_PERMIT;
	if (cv->wake_admits != sm->dmr_wake_admits) {
		sm->dmr_wake_admits = cv->wake_admits;
		permit_play(sm, permit);	// a short press: the repeater woke after PTT was let go
	}
	if (cv->permit_seq != sm->dmr_permit_seq) {
		sm->dmr_permit_seq = cv->permit_seq;
		if (permit_before_key(sm)) {
			permit_play(sm, BEEP_TX_PERMIT_SHORT);	// the stack holds the key-up until it has played
		}
	}
	uint8_t st = sm->view.dmr.state;
	if (st != sm->dmr_prev_state) {
#if CONFIG_VOICE_PROMPTS
		if (sm->dmr_prev_state == RDMR_RX && (st == RDMR_IDLE || st == RDMR_RX_OTHER)) {
			say_caller_take(sm, now_ms);
		}
#endif
		if (!sm->view.ch.no_beep) {
			if (st == RDMR_TX && !early) {
				permit_play(sm, BEEP_TX_PERMIT);
			} else if (sm->dmr_prev_state == RDMR_RX && (st == RDMR_IDLE || st == RDMR_RX_OTHER) &&
				   sm->view.state != RS_TX_DENIED) {	// a refusal's idle: the call plays on
				idle_play(sm);	// the call heard ended
#if CONFIG_SIG_TONES
			} else if (sm->dmr_prev_state == RDMR_TX && st != RDMR_TX && !sm->ptt &&
				   sig_local_on(sm, SIG_EV_END)) {
				// Our transmission is over (PTT let go: not a time-out or a denial, as in FM), but the engine may still be sending its last burst: a board whose
				// audio path is gated drops what is queued meanwhile, and the tone was heard half. Wait for it
				sm->dmr_end_wait = true;
				sm->dmr_end_ms = now_ms;
#endif
			}
		}
		sm->dmr_prev_state = st;
	}
#if CONFIG_SIG_TONES
	if (sm->dmr_end_wait && sm->view.ch.mode != RADIO_MODE_DMR) {
		sm->dmr_end_wait = false;	// the channel is not DMR any more
	}
	if (sm->dmr_end_wait) {
		const hal_audio_t *a = board.audio;
		bool blocked = a != NULL && a->speaker_blocked != NULL && a->speaker_blocked();
		if (st == RDMR_TX || (!blocked && !sm->dmr_keyed) || now_ms - sm->dmr_end_ms >= DMR_END_WAIT_MS) {
			sm->dmr_end_wait = false;
			if (st != RDMR_TX) {
				sig_local(sm, SIG_EV_END);
			}
		}
	}
#endif
}

// --- One-shot talk target: PTT while a list row is focused talks to that row's target once, and keeps it as the
// talk target for the reply window after the call (information-architecture.md 1). The stack sees it as the talk
// target, so replies on that talkgroup are heard; radio_sm_tick ends it ---

static bool same_dmr_target(uint32_t id_a, bool priv_a, uint32_t id_b, bool priv_b)
{
	return id_a == id_b && priv_a == priv_b;
}

// At PTT down: the focused target, if it isn't where PTT goes already
static void one_shot_start(radio_sm_t *sm)
{
	if (sm->focus_id == 0 || !sm->dmr_running) {
		if (sm->one_shot) {
			sm->one_shot_until = 0;	// PTT again inside the window: it runs again after this call
		}
		return;
	}
	const dmr_call_view_t *cv = dmr_call_view();
	if (same_dmr_target(cv->tx_target.id, cv->tx_target.private_call, sm->focus_id, sm->focus_private)) {
		if (sm->one_shot) {
			sm->one_shot_until = 0;
		}
		return;
	}
	sm->one_shot = true;
	sm->one_shot_id = sm->focus_id;
	sm->one_shot_private = sm->focus_private;
	sm->one_shot_ch = sm->view.channel_number;
	sm->one_shot_until = 0;
	dmr_configure(sm);
	sm->dmr_serial = cv->serial - 1u;	// publish the new target at the next tick
}

static void one_shot_end(radio_sm_t *sm)
{
	if (!sm->one_shot) {
		return;
	}
	sm->one_shot = false;
	sm->view.dmr.one_shot = false;
	if (sm->dmr_running) {
		dmr_configure(sm);
		sm->dmr_serial = dmr_call_view()->serial - 1u;
	}
	changed(sm);
}

// Every tick: the window runs from the end of our call (or of the target's answer), then the target goes back
static void one_shot_follow(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->one_shot) {
		return;
	}
	radio_dmr_view_t *d = &sm->view.dmr;
	const radio_dmr_call_t *c = &d->call;
	bool theirs = sm->view.state == RS_RX && d->state == RDMR_RX &&
		(sm->one_shot_private ? c->src == sm->one_shot_id : (c->group && c->dst == sm->one_shot_id));
	if (sm->ptt || sm->view.state == RS_TX || sm->view.state == RS_TX_DENIED || theirs) {
		sm->one_shot_until = 0;
		return;
	}
	const dmr_call_view_t *cv = dmr_call_view();
	if (sm->one_shot_until == 0) {
		uint8_t w = sm->one_shot_private ? sm->win_private_s : sm->win_group_s;
		sm->one_shot_until = now_ms + (uint32_t)w * 1000u;
		if (sm->one_shot_until == 0) {
			sm->one_shot_until = 1;
		}
	}
	int32_t left = (int32_t)(sm->one_shot_until - now_ms);
	if (left <= 0) {
		if (!cv->reply_active) {	// someone else's reply window runs: the target comes back after it
			one_shot_end(sm);
		}
		return;
	}
	if (!cv->reply_active) {
		uint8_t s = (uint8_t)((left + 999) / 1000);
		if (!d->reply_active || d->reply_s != s) {
			d->reply_active = true;
			d->reply_s = s;
			changed(sm);
		}
	}
}

// PTT on a DMR channel (band, RX-only and frequency checks passed): arm the board's per-burst keying, then the stack
// decides when the bursts go out
static void dmr_ptt_down(radio_sm_t *sm, uint32_t now_ms, bool operator_ptt)
{
	const channel_t *ch = &sm->view.ch;
	if (!sm->codec) {
		deny(sm, TXDENY_NO_CODEC);
		return;
	}
	if (!sm->dmr_running) {
		deny(sm, TXDENY_NO_DMR);
		return;
	}
	if ((ch->dmr_id != 0 ? ch->dmr_id : sm->own_id) == 0) {
		deny(sm, TXDENY_NO_ID);
		return;
	}
	if (dmr_call_modem_fault()) {
		deny(sm, TXDENY_MODEM_FAULT);	// before keying: a board whose transmitter needs the chip refuses too
		return;
	}
	if (!sm->dmr_keyed) {
		static const subtone_t none = { TONE_NONE, 0 };
		dmr_call_key_listening();
		if (!key_tx(sm, ch->tx_hz, (radio_bw_t)ch->bw, sm->view.power, &none, operator_ptt)) {
			dmr_call_key_refused();
			deny(sm, board_refusal(sm, ch->tx_hz));
			return;
		}
		sm->dmr_keyed = true;
	}
#if CONFIG_DMR_PRIVACY
	if (privacy_fold(sm)) {
		dmr_configure(sm);	// still pending from the last over: this one goes out with it
	}
#endif
	one_shot_start(sm);
	sm->view.state = RS_TX;
	sm->view.tx_auto = false;
	sm->view.last_tx_ms = now_ms != 0 ? now_ms : 1;
	sm->view.tx_deny = TXDENY_NONE;
	sm->view.tx_elapsed_ms = 0;
	sm->tx_start_ms = now_ms;
	changed(sm);
#if CONFIG_DMR_GPS
	dmr_gps_tx(sm, now_ms);
#endif
	dmr_call_ptt(true);
	dmr_call_poll(now_ms);
	dmr_follow(sm, now_ms);
}

#if CONFIG_DMR_DATA_CORE
// --- DMR data: the data service (core/dmr/dmrDataService.c) on the call stack. The service decides what to send and
// when (listen before talk, retries); this side checks the channel allows it, arms the board's per-burst keying as
// PTT does, and lends the list to the stack. dmr_follow releases the keying once the stack is off the air ---

#if CONFIG_DMR_TRUNK_TX && CONFIG_DMR_EMERGENCY
// Emergency on a Tier III system (docs/spec/dmr-trunking.md 7.8): the alarm acknowledged, so its cancel is due when
// the emergency ends, on the system that took the alarm; the last status heard that was looked at
static struct {
	bool alarm_sent;
	bool alarm_group;
	uint8_t alarm_sys;	// radio_t3_setup_t.sys: another system's IDs are another network's
	uint32_t alarm_dst;
	uint32_t status_seen;
} t3_em;
#endif

static struct {
	const dmrBurst_t *list;		// the service's buffer, valid until dmrDataServiceTxDone
	int count, next;
#if CONFIG_DMR_TRUNK_TX
	// A Tier III system: list waits while the engine gets a packet data channel for it (data_t3_tick)
	bool t3_wait;
	bool t3_sms;		// waiting for a short data result
	bool t3_asked;
	bool t3_group;
	uint32_t t3_dst;
	uint32_t t3_ip;		// to IPI: the IPv4 destination, asked for as a multi-part call (dmr-trunking.md 7.7)
	uint8_t t3_status;	// not 0: the list is the emergency alarm or a radio check, sent as this status instead
	bool t3_sent;		// sent on the packet data channel: its outcome ends the call (t3_ms_data_done)
	uint32_t t3_failures;	// dmrDataServiceIpFailures when it was sent
#endif
} data_tx;

static bool data_next(dmr_tx_burst_t *out, void *ctx)
{
	(void)ctx;
	if (data_tx.list == NULL || data_tx.next >= data_tx.count) {
		return false;
	}
	const dmrBurst_t *d = &data_tx.list[data_tx.next++];
	memset(out, 0, sizeof(*out));
	out->kind = d->dataType;
	out->host_crc = (d->flags & DMR_BURST_FLAG_MCU_CRC) != 0;	// CRC_MCU_Control (gotcha 5.1)
	out->sync_override = DMR_SYNC_NONE;
	out->len = d->length <= DMR_PAYLOAD_MAX ? d->length : DMR_PAYLOAD_MAX;
	memcpy(out->payload, d->payload, out->len);
	return true;
}

static void data_done(uint8_t err, void *ctx)
{
#if CONFIG_DMR_ROAMING
	radio_sm_t *sm = ctx;
	if (err == DMR_TX_ERR_NO_REPEATER && sm != NULL) {
		roam_trigger(&sm->roam, ROAM_WHY_TX_FAIL);	// the site didn't wake for our data either
	}
#else
	(void)ctx;
#endif
	data_tx.list = NULL;
	dmrDataServiceTxDone(err);
}

// Every data / control burst the stack heard on our slot
static void data_rx(const dmr_burst_t *b, uint32_t now_ms, void *ctx)
{
	(void)ctx;
	dmrBurst_t d;
	d.dataType = b->kind;
	d.length = b->len <= DMR_BURST_PAYLOAD_MAX ? b->len : DMR_BURST_PAYLOAD_MAX;
	d.flags = b->crc_ok ? 0 : DMR_BURST_FLAG_RX_CRC_ERROR;
	memcpy(d.payload, b->payload, d.length);
#if CONFIG_DMR_TRUNK_TX
	if (b->kind != DMR_BURST_CSBK) {
		t3_ms_data_heard(&t3m, now_ms);	// a reply on the radio's data channel holds it a while longer
	}
#endif
	dmrDataServiceRxBurst(&d, now_ms);
}

// Why the channel can't send data now (tx_deny_t, TXDENY_NONE: it can). A DMR VFO sends data as a DMR channel does: it
// has its own color code, slot and talk target, and tx_check covers its frequency. An FM VFO is out by the mode
static uint8_t data_deny(const radio_sm_t *sm)
{
	if (sm->view.ch.mode != RADIO_MODE_DMR) {
		return TXDENY_NOT_DMR;
	}
	if (!sm->dmr_running) {
		return TXDENY_NO_DMR;
	}
	if (sm->hotspot) {
		return TXDENY_HOTSPOT;
	}
	uint8_t why = tx_check(sm);
	if (why != TXDENY_NONE) {
		return why;
	}
	if (sm->view.dmr.own_id == 0) {
		return TXDENY_NO_ID;
	}
#if CONFIG_DMR_ROAMING
	if (roam_searching(&sm->roam)) {
		return TXDENY_BUSY;	// never on a site being looked at
	}
#endif
#if CONFIG_DMR_TRUNK_TX
	// A trunked system: data asks for a channel on the TSCC, or goes on the packet data call the radio is in. Never
	// while hunting or in a voice call
	if (sm->t3_on && !(t3m.state == T3_CAMPED || (t3m.state == T3_FOLLOW && t3m.call.data))) {
		// In a voice call the channel is busy; TXDENY_TRUNK's text is the last refused PTT's (t3.why)
		return t3m.state == T3_FOLLOW ? TXDENY_BUSY : TXDENY_TRUNK;
	}
#endif
	return TXDENY_NONE;
}

static bool data_can_send(const radio_sm_t *sm)
{
	return data_deny(sm) == TXDENY_NONE;
}

static bool data_send(radio_sm_t *sm, const dmrBurst_t *bursts, int count)
{
	if (!sm->dmr_keyed) {
		static const subtone_t none = { TONE_NONE, 0 };
		const channel_t *ch = &sm->view.ch;
		dmr_call_key_listening();
		if (!key_tx(sm, ch->tx_hz, (radio_bw_t)ch->bw, sm->view.power, &none, false)) {
			dmr_call_key_refused();
			return false;
		}
		sm->dmr_keyed = true;
	}
	data_tx.list = bursts;
	data_tx.count = count;
	data_tx.next = 0;
	dmr_data_source_t src = { .next = data_next, .done = data_done, .ctx = sm,
				  .count = (uint8_t)(count > 255 ? 255 : count), .tag = dmrDataServiceTxStartingName() };
	if (!dmr_call_data_tx(&src)) {
		data_tx.list = NULL;
		return false;	// the keying is released by dmr_follow (the stack isn't transmitting)
	}
	return true;
}

#if CONFIG_DMR_TRUNK_TX
// Packet data on a Tier III system (docs/spec/dmr-trunking.md 7.7): it goes on a payload channel the TSCC grants for
// it (6.6.3). The list waits here while the engine asks; the caller sends first (6.6.3.3), so it goes as soon as the
// radio is there. On a packet data call already (a response, a retry, the next packet to the same party) it goes at once
static bool data_t3_start(radio_sm_t *sm, const dmrBurst_t *bursts, int count)
{
	// Preambles wake a radio on a conventional channel; on the payload channel the called party is already there
	int i = 0;
	while (i < count && bursts[i].dataType != DMR_BURST_DATA_HEADER) {
		i++;
	}
	if (data_tx.t3_wait) {
		return false;
	}
#if CONFIG_DMR_EMERGENCY
	// The emergency alarm CSBK: on a trunked system it is the status service, status 126 (361-4 6.6.6.3.1), sent once
	// (the TSCC acknowledges it; the module's repeats are for a channel nobody acknowledges on)
	if (strcmp(dmrDataServiceTxStartingName(), "emergency") == 0) {
		uint32_t id;
		bool priv;
		dmr_emergency_target(&id, &priv);
		if (id == 0 || t3m.state != T3_CAMPED || t3m.ax.state != T3_AX_IDLE) {
			return false;
		}
		data_tx.list = NULL;
		data_tx.t3_wait = true;
		data_tx.t3_asked = false;
		data_tx.t3_group = !priv;
		data_tx.t3_dst = id;
		data_tx.t3_status = T3_STATUS_EMERGENCY;
		return true;
	}
#endif
#if CONFIG_DMR_SIGNALING
	// A radio check: on a trunked system the status polling service (6.6.6.2), whose answer is the called MS's own
	// status. Its answer finishes the check (dmrDataServiceSignalResult); there is no conventional answer CSBK
	if (strcmp(dmrDataServiceTxStartingName(), "signal") == 0 && count >= 1 && bursts[0].length >= 10 &&
	    (bursts[0].payload[0] & 0x3Fu) == DMR_CSBKO_RADIO_CHECK) {
		uint32_t id = dmrDataRadioCheckDst(bursts[0].payload);
		if (id == 0 || t3m.state != T3_CAMPED || t3m.ax.state != T3_AX_IDLE) {
			return false;
		}
		data_tx.list = NULL;
		data_tx.t3_wait = true;
		data_tx.t3_asked = false;
		data_tx.t3_group = false;
		data_tx.t3_dst = id;
		data_tx.t3_status = T3_STATUS_POLL;
		return true;
	}
#endif
	if (i == count || bursts[i].length < 8) {
		return false;
	}
	// 361-1 9.2.6: G/I in octet 0, the destination in octets 2-4
	const uint8_t *h = bursts[i].payload;
	bool group = (h[0] & 0x80) != 0;
	uint32_t dst = ((uint32_t)h[2] << 16) | ((uint32_t)h[3] << 8) | h[4];
	if (t3m.state == T3_FOLLOW && t3m.call.data) {
		const t3_call_t *c = &t3m.call;
		bool same = group == c->group && (dst == c->dst || (!group && dst == c->src));
		if (same && t3_ms_data_ready(&t3m, sm->t3_now) && data_send(sm, bursts + i, count - i)) {
			data_tx.t3_sent = c->ours;
			data_tx.t3_failures = dmrDataServiceIpFailures();
			return true;
		}
		return false;
	}
	if (t3m.state != T3_CAMPED || t3m.ax.state != T3_AX_IDLE) {
		return false;
	}
	// Off-net IP on a system with an IP gateway: the IP gateway's ID is the destination (data_tick routes it there),
	// the packet's own destination the call's extended address
	uint32_t ip = !group && dst == T3_ID_IPI ? dmrDataServiceTxIpDst() : 0;
	if (!group && dst == T3_ID_IPI && ip == 0) {
		return false;
	}
	data_tx.list = bursts + i;
	data_tx.count = count - i;
	data_tx.next = 0;
	data_tx.t3_wait = true;
	data_tx.t3_asked = false;
	data_tx.t3_group = group;
	data_tx.t3_dst = dst;
	data_tx.t3_ip = ip;
	data_tx.t3_status = 0;
	return true;
}

static void data_t3_fail(uint8_t err)
{
	data_tx.t3_wait = false;
	data_tx.list = NULL;
	dmrDataServiceTxDone(err);
}

// Tier III UDT uses UTF-16BE without a BOM or terminator. The editor supplies Latin-1.
static bool data_t3_sms(uint32_t dst, bool group, const char *text, uint32_t now_ms, void *ctx)
{
	const radio_sm_t *sm = ctx;
	uint8_t utf16[T3_UDT_MAX];
	size_t len = strlen(text);
	if (!sm->t3_on || sm->ptt || t3m.state != T3_CAMPED || len > sizeof utf16 / 2u) {
		return false;
	}
	(void)dmrDataLatin1ToUtf16BE(text, utf16, len);
	if (!t3_ms_sdata(&t3m, now_ms, dst, group, T3_UDTF_UTF16, utf16, (uint8_t)(2 * len))) {
		return false;
	}
	data_tx.t3_sms = true;
	return true;
}

// From t3_tick: ask for the channel, send once on it, or give the list back failed
static void data_t3_tick(radio_sm_t *sm, uint32_t now_ms)
{
	if (data_tx.t3_sent && !dmrDataServiceIsBusy() && !dmrDataServiceIpBusy()) {
		// The single item (and any confirmed retries) is over: so is the radio's data call (dmr-trunking.md 7.7)
		data_tx.t3_sent = false;
		t3_ms_data_done(&t3m, now_ms, dmrDataServiceIpFailures() == data_tx.t3_failures);
	}
	if (data_tx.t3_sms && (t3m.ax.svc != T3_SVC_SDATA || t3m.ax.state == T3_AX_IDLE)) {
		bool ok = t3m.ax.svc == T3_SVC_SDATA && t3m.ax.result == T3_RES_DONE;
		data_tx.t3_sms = false;
		dmrDataServiceTxDone(ok ? DMR_TX_OK : DMR_TX_ERR_NO_REPEATER);
	}
	if (!data_tx.t3_wait) {
		return;
	}
	if (!data_tx.t3_asked) {
		bool ok = data_tx.t3_status != 0 ?
			t3_ms_status(&t3m, now_ms, data_tx.t3_dst, data_tx.t3_group, data_tx.t3_status) :
			data_tx.t3_ip != 0 ? t3_ms_pdata_ip(&t3m, now_ms, data_tx.t3_ip) :
			t3_ms_pdata(&t3m, now_ms, data_tx.t3_dst, data_tx.t3_group);
		if (!ok) {
			data_t3_fail(DMR_TX_ERR_REJECTED);
			return;
		}
		data_tx.t3_asked = true;
		return;
	}
	const t3_ms_t *m = &t3m;
	if (data_tx.t3_status != 0) {
		if (m->ax.svc == T3_SVC_STATUS && (m->ax.state != T3_AX_IDLE || m->ax.result == T3_RES_PENDING)) {
			return;
		}
		bool ok = m->ax.svc == T3_SVC_STATUS && m->ax.result == T3_RES_DONE;
		uint8_t status = data_tx.t3_status;
		data_tx.t3_wait = false;
		data_tx.t3_status = 0;
		if (status == T3_STATUS_POLL) {
#if CONFIG_DMR_SIGNALING
			dmrDataServiceSignalResult(data_tx.t3_dst, ok);	// answered: the MS is there
#endif
			dmrDataServiceTxDone(ok ? DMR_TX_OK : DMR_TX_ERR_NO_REPEATER);
			return;
		}
#if CONFIG_DMR_EMERGENCY
		if (ok) {
			t3_em.alarm_dst = data_tx.t3_dst;
			t3_em.alarm_group = data_tx.t3_group;
			t3_em.alarm_sys = t3s.sys;
			t3_em.alarm_sent = true;
		}
		dmrDataServiceTxDone(ok ? DMR_TX_OK : DMR_TX_ERR_NO_REPEATER);
		if (ok) {
			dmrDataServiceEmergencyAlarmCancel();	// acknowledged: no repeats; the module goes on to the call
		}
#endif
		return;
	}
	if (t3m.state == T3_FOLLOW && t3m.call.data && t3m.call.ours) {
		if (t3_ms_data_ready(&t3m, now_ms) && !sm->ptt) {
			data_tx.t3_wait = false;
			if (!data_send(sm, data_tx.list, data_tx.count)) {
				dmrDataServiceTxDone(DMR_TX_ERR_REJECTED);
			} else {
				data_tx.t3_sent = true;
				data_tx.t3_failures = dmrDataServiceIpFailures();
			}
		}
		return;
	}
	if (m->ax.svc != T3_SVC_PDATA || (m->ax.state == T3_AX_IDLE && m->ax.result != T3_RES_PENDING)) {
		// Refused, no answer, timed out, or the call came and went without the radio sending
		data_t3_fail(m->ax.result == T3_RES_REFUSED ? DMR_TX_ERR_REJECTED : DMR_TX_ERR_NO_REPEATER);
	}
}
#endif

static bool data_tx_start(const dmrBurst_t *bursts, int count, void *ctx)
{
	radio_sm_t *sm = ctx;
	if (!data_can_send(sm) || sm->ptt || count <= 0) {
		return false;
	}
#if CONFIG_DMR_TRUNK_TX
	if (sm->t3_on) {
		return data_t3_start(sm, bursts, count);
	}
#endif
	return data_send(sm, bursts, count);
}

static bool data_channel_clear(uint32_t now_ms, void *ctx)
{
#if CONFIG_DMR_TRUNK
	// A trunked system gives the slot: random access on the TSCC, a grant on the payload channel
	const radio_sm_t *sm = ctx;
	if (sm->t3_on) {
		return true;
	}
#else
	(void)ctx;
#endif
	return dmr_call_channel_clear(now_ms);
}

#if CONFIG_APRS_RX
// A DMR APRS position (an NMEA sentence on UDP 10110, docs/spec/aprs.md 8.2) into the station list, as a GPS Info is
static void data_position(uint32_t src, const uint8_t *nmea, int length, uint32_t now_ms, void *ctx)
{
	nmea_fix_t f;
	(void)ctx;
	if (nmea_parse_unchecked(nmea, (size_t)length, &f) && f.fix) {
		// No talker alias in a data call: the ID database's "callsign name ..." in its place (aprs_dmr_heard takes
		// the first word when it is a callsign, else the DMR ID)
		char text[DMR_IDDB_TEXT_MAX + 1] = "";
		if (!dmr_iddb_lookup(src, text, sizeof(text))) {
			text[0] = '\0';
		}
		aprs_dmr_heard(src, text, f.lat, f.lon, now_ms);
	}
}
#endif

static bool data_in_rx_group(uint32_t tg, void *ctx)
{
	const radio_sm_t *sm = ctx;
#if CONFIG_DMR_TRUNK
	if (sm->t3_on) {
		return t3_ms_wants_group(&t3m, tg, false);
	}
#endif
	for (uint16_t i = 0; i < sm->listen_count; i++) {
		if (sm->listen[i] == tg) {
			return true;
		}
	}
	return false;
}

// The data service's settings as last saved: a change (dmr_data_set_settings, applied by the service's tick) is
// noted in the settings store from data_tick
static dmrDataSettings_t data_saved;

// The ARS server and the IP gateway as the codeplug's settings area gives them (docs/spec/codeplug-settings.md 5),
// read at start, whenever codeplug_serial() (a codeplug written) or codeplug_kv_serial() (a key written) moves on and
// whenever the settings change. A key that is present holds its
// setting: a change made another way is put back at the next tick, before it is saved. An absent key leaves the
// setting as the radio has it (the settings store's copy), so a codeplug from a tool that doesn't carry the area
// changes nothing. No copy of the keys in RAM: a read is a few bytes of flash, and only on those events. The keys are the
// table in radio_keys.h (codeplug_keys_apply)
static void data_kv_load(void)
{
	dmrDataSettings_t set;
	dmrDataServiceGetSettings(&set);
	if (codeplug_keys_apply(radio_keys, RADIO_KEYS_N, &set)) {
		dmrDataServiceSetSettings(&set);
	}
}

static void data_save_settings(uint32_t now_ms)
{
	dmrDataSettings_t cur;
	dmrDataServiceGetSettings(&cur);
	if (cur.arsServer == data_saved.arsServer && cur.radioCheckReply == data_saved.radioCheckReply &&
	    cur.callAlertAck == data_saved.callAlertAck && cur.lrrpReply == data_saved.lrrpReply &&
	    cur.smsFormat == data_saved.smsFormat && cur.radioCheckEtsi == data_saved.radioCheckEtsi &&
	    cur.udpCompress == data_saved.udpCompress && cur.ipConfirmed == data_saved.ipConfirmed &&
	    cur.ipConfirmedTries == data_saved.ipConfirmedTries && cur.ipGatewayId == data_saved.ipGatewayId &&
	    memcmp(cur.ipConfirmedRule, data_saved.ipConfirmedRule, sizeof(cur.ipConfirmedRule)) == 0) {
		return;
	}
	if (codeplug_keys_apply(radio_keys, RADIO_KEYS_N, &cur)) {
		dmrDataServiceSetSettings(&cur);	// the codeplug's key holds against the change
	}
	data_saved = cur;
	settings_t *st = settings_begin();
	st->ds_ars_server = cur.arsServer;
	st->ds_flags = (uint8_t)((cur.radioCheckReply ? SETTINGS_DS_RADIO_CHECK_REPLY : 0) |
				 (cur.callAlertAck ? SETTINGS_DS_CALL_ALERT_ACK : 0) |
				 (cur.lrrpReply ? SETTINGS_DS_LRRP_REPLY : 0) |
				 (cur.smsFormat == DMR_SMS_FORMAT_ETSI || cur.smsFormat == DMR_SMS_FORMAT_DEFAULT ? SETTINGS_DS_SMS_ETSI : 0) |
				 (cur.smsFormat == DMR_SMS_FORMAT_ETSI_IP || cur.smsFormat == DMR_SMS_FORMAT_DEFAULT ? SETTINGS_DS_SMS_ETSI_IP : 0) |
				 (cur.radioCheckEtsi ? SETTINGS_DS_RADIO_CHECK_ETSI : 0) |
				 (cur.udpCompress == DMR_UDPC_OFF ? SETTINGS_DS_UDPC_OFF : 0) |
				 (cur.udpCompress == DMR_UDPC_ALL ? SETTINGS_DS_UDPC_ALL : 0));
	st->ds_ip_cnf = (uint8_t)((cur.ipConfirmedTries & 0x0F) | SETTINGS_DS_CHECK_SET |
				  ((cur.ipConfirmed == DMR_IPC_OFF ? SETTINGS_DS_IPC_OFF :
				    cur.ipConfirmed == DMR_IPC_ALL ? SETTINGS_DS_IPC_ALL : 0u) << SETTINGS_DS_IPC_SHIFT));
	memcpy(st->ds_ip_rule, cur.ipConfirmedRule, sizeof(st->ds_ip_rule));
	st->ds_ip_gateway = cur.ipGatewayId;
	st->ds_stored = 1;
	settings_end(now_ms);
}

#if CONFIG_DMR_EMERGENCY
// --- DMR emergency (core/dmr/dmr_emergency.c): the module decides; this keys the hot mic as the 1750 Hz burst keys
// the transmitter (PTT taken over by a real press), reconfigures the stack when the emergency starts or ends, sounds
// the alert tone and keeps the settings in the store (settings_t em_*) ---

static uint32_t em_saved_serial;
static void ptt_down(radio_sm_t *sm, uint32_t now_ms, bool operator_ptt);

static void emergency_init(const settings_t *st)
{
	dmr_emergency_settings_t es;
	dmr_emergency_settings_default(&es);
	if (st->em_stored == 1) {
		es.mode = st->em_mode;
		es.dst = st->em_dst;
		es.dst_private = (st->em_flags & SETTINGS_EM_DST_PRIVATE) != 0;
		es.etsi_fid = (st->em_flags & SETTINGS_EM_ETSI_FID) != 0;
		es.rx_tone = (st->em_flags & SETTINGS_EM_NO_TONE) == 0;
		es.alarm_tries = st->em_alarm_tries;
		es.hot_mic_s = st->em_hot_mic_s;
	}
	dmr_emergency_init(&es);
	em_saved_serial = dmr_emergency_settings_serial();
}

static void emergency_save(uint32_t now_ms)
{
	if (dmr_emergency_settings_serial() == em_saved_serial) {
		return;
	}
	em_saved_serial = dmr_emergency_settings_serial();
	dmr_emergency_settings_t es;
	dmr_emergency_get_settings_now(&es);
	settings_t *st = settings_begin();
	st->em_mode = es.mode;
	st->em_dst = es.dst;
	st->em_flags = (uint8_t)((es.dst_private ? SETTINGS_EM_DST_PRIVATE : 0) | (es.etsi_fid ? SETTINGS_EM_ETSI_FID : 0) |
				 (es.rx_tone ? 0 : SETTINGS_EM_NO_TONE));
	st->em_alarm_tries = es.alarm_tries;
	st->em_hot_mic_s = es.hot_mic_s;
	st->em_stored = 1;
	settings_end(now_ms);
}

#if CONFIG_DMR_TRUNK_TX
static uint32_t t3_base_talk_id(bool *group);
#endif

static void emergency_tick(radio_sm_t *sm, uint32_t now_ms)
{
	dmr_emergency_channel_t c = {
		.can_transmit = data_can_send(sm),
		.talk_id = sm->manual ? sm->manual_id : sm->talk_id,
		.talk_private = sm->manual ? sm->manual_private : sm->talk_private,
	};
#if CONFIG_DMR_TRUNK_TX
	if (sm->t3_on) {
		bool group;
		c.talk_id = t3_base_talk_id(&group);
		c.talk_private = !group;
		c.can_transmit = t3m.state == T3_CAMPED || t3_ms_can_talk(&t3m);	// the hot mic lasts into the granted call
	}
#endif
	dmr_emergency_tick(now_ms, &c);
	if (sm->dmr_running && dmr_emergency_config_serial() != sm->em_cfg_serial) {
		dmr_configure(sm);	// the emergency option and target on or off; takes effect at the next call
	}
	bool want = dmr_emergency_hot_mic();
	if (want && !sm->em_keyed && !sm->ptt) {
		ptt_down(sm, now_ms, false);
		sm->em_keyed = sm->ptt;		// held by the hot mic, even when refused (the deny shows until it ends)
	} else if (!want && sm->em_keyed) {
		sm->em_keyed = false;
		ptt_release(sm, false, now_ms);
	}
	if (dmr_emergency_take_tone()) {
		beep(sm, BEEP_EMERGENCY);
	}
	emergency_save(now_ms);
}
#endif

#if CONFIG_DMR_LRRP
// LRRP's position (dmrDataEnv_t.ownPosition): the position service's, with the ambiguity setting applied as for DMR
// GPS Info
static bool data_own_position(lrrpPosition_t *position, uint32_t now_ms, void *ctx)
{
	(void)ctx;
	position_fix_t f;
	uint32_t err_m;
	if (position_report(&f, &err_m, now_ms) == POSITION_SRC_NONE) {
		return false;
	}
	uint16_t kn = f.speed_kmh == 0xFFFFu ? 0xFFFFu : (uint16_t)(((uint32_t)f.speed_kmh * 1000u + 926u) / 1852u);
	lrrpPositionFromE7(f.lat, f.lon, kn, f.course, f.utc_hms, f.date, position);
	return true;
}
#endif

static void data_init(radio_sm_t *sm)
{
	dmrDataEnv_t env = { .txStart = data_tx_start, .channelClear = data_channel_clear,
			     .inRxGroup = data_in_rx_group, .ctx = sm,
			     .noRate34 = board.dmr != NULL && board.dmr->tx_rate34_bad };
#if CONFIG_DMR_TRUNK_TX
	env.txSmsUdt = data_t3_sms;
#endif
#if CONFIG_DMR_AIR_QUEUE
	airqInit();
#endif
#if CONFIG_APRS_RX
	env.position = data_position;
#endif
#if CONFIG_DMR_LRRP
	env.ownPosition = data_own_position;
#endif
#if CONFIG_DMR_IP_GATEWAY
	env.packet = hostlink_net_air_packet;
	hostlink_net_air_start();
#endif
	// No ARS server until the user sets one (docs/ux/principles.md). Radio checks are answered and call alerts
	// acknowledged (that is what makes them work for the radio asking); LRRP answers "no fix" without a position
	// source
	// IP packets: compressed headers where the ports allow, confirmed only for the rules the user sets
	dmrDataSettings_t set = { .arsServer = 0, .radioCheckReply = true, .callAlertAck = true, .lrrpReply = true,
				  .hasGps = false, .smsFormat = DMR_SMS_FORMAT_DEFAULT, .udpCompress = DMR_UDPC_AUTO,
				  .ipConfirmed = DMR_IPC_RULES, .ipConfirmedTries = DMR_IPC_TRIES_DEFAULT };
#if CONFIG_DMR_LRRP
	// The position service answers (data_own_position). A source can come later (a GPS found after start-up, a fixed
	// position typed in): no fix until then
	set.hasGps = true;
#endif
	settings_t *st = &st_copy;
	settings_read(st);
	if (st->ds_stored == 1) {	// as saved (docs/spec/settings-store.md 3)
		set.arsServer = st->ds_ars_server <= 0xFFFFFFu ? st->ds_ars_server : 0;
		// A record from before the default became On answers too (as zone shares, docs/spec/dmr-data.md 8)
		set.radioCheckReply = !(st->ds_ip_cnf & SETTINGS_DS_CHECK_SET) ||
				      (st->ds_flags & SETTINGS_DS_RADIO_CHECK_REPLY) != 0;
		set.callAlertAck = (st->ds_flags & SETTINGS_DS_CALL_ALERT_ACK) != 0;
		set.lrrpReply = (st->ds_flags & SETTINGS_DS_LRRP_REPLY) != 0;
		// Both format bits indicate Automatic. Earlier records have at most one bit set; neither means TMS.
		uint8_t fmt = st->ds_flags & (SETTINGS_DS_SMS_ETSI | SETTINGS_DS_SMS_ETSI_IP);
		set.smsFormat = fmt == (SETTINGS_DS_SMS_ETSI | SETTINGS_DS_SMS_ETSI_IP) ? DMR_SMS_FORMAT_DEFAULT :
				fmt == SETTINGS_DS_SMS_ETSI_IP ? DMR_SMS_FORMAT_ETSI_IP :
				fmt == SETTINGS_DS_SMS_ETSI ? DMR_SMS_FORMAT_ETSI : DMR_SMS_FORMAT_TMS;
		set.radioCheckEtsi = (st->ds_flags & SETTINGS_DS_RADIO_CHECK_ETSI) != 0;
		set.udpCompress = (st->ds_flags & SETTINGS_DS_UDPC_OFF) ? DMR_UDPC_OFF :
				  (st->ds_flags & SETTINGS_DS_UDPC_ALL) ? DMR_UDPC_ALL : DMR_UDPC_AUTO;
		uint8_t ipc = (uint8_t)(st->ds_ip_cnf >> SETTINGS_DS_IPC_SHIFT) & 3u;
		set.ipConfirmed = ipc == SETTINGS_DS_IPC_OFF ? DMR_IPC_OFF : ipc == SETTINGS_DS_IPC_ALL ? DMR_IPC_ALL :
				  DMR_IPC_RULES;
		set.ipConfirmedTries = (st->ds_ip_cnf & 0x0F) ? (st->ds_ip_cnf & 0x0F) : DMR_IPC_TRIES_DEFAULT;
		memcpy(set.ipConfirmedRule, st->ds_ip_rule, sizeof(set.ipConfirmedRule));
		set.ipGatewayId = st->ds_ip_gateway & 0xFFFFFFu;	// 0 in a record from before it (off)
	}
	// The settings store's copy as saved, then the keys over it: a key it doesn't hold yet (a factory reset leaves the
	// codeplug, a power cut before the copy was saved) differs from data_saved, so the first tick saves the copy
	// (docs/spec/codeplug-settings.md 5.2: the radio's own copy follows the key)
	data_saved = set;
	codeplug_keys_apply(radio_keys, RADIO_KEYS_N, &set);
	data_tx.list = NULL;
	dmrDataServiceInit(&env);
	dmrDataServiceSetSettings(&set);
#if CONFIG_ZONE_SHARE
	zone_share_init();
	// On unless the user turned it off (docs/spec/zone-share.md 5)
	zone_share_set_offers(settings_zs_accept(st) ? ZS_OFFERS_ASK : ZS_OFFERS_OFF);
#endif
	dmr_call_set_data_rx(data_rx, NULL);
#if CONFIG_DMR_EMERGENCY
	emergency_init(st);
#endif
}

static void data_tick(radio_sm_t *sm, uint32_t now_ms)
{
	const channel_t *ch = &sm->view.ch;
	uint8_t deny = data_deny(sm);
	dmrDataChannel_t c = {
		.ownId = sm->view.dmr.own_id,
		.talkGroup = sm->talk_private ? 0 : sm->talk_id,
		.rmo = sm->view.dmr.rmo,
		.canTransmit = deny == TXDENY_NONE,
	};
	uint32_t h = 2166136261u;	// FNV-1a of what a registration is for
	uint32_t vals[] = { ch->rx_hz, ch->tx_hz, sm->view.dmr.ts, sm->view.dmr.cc };
#if CONFIG_DMR_TRUNK
	if (sm->t3_on) {
		// A trunked system: the call's talkgroup; one registration for the system, whichever channel it is on
		c.trunked = true;
		c.talkGroup = t3m.state == T3_FOLLOW && t3m.call.group ? t3m.call.dst : 0;
		vals[0] = t3s.cfg.own_id;
		vals[1] = vals[2] = vals[3] = 0;
	}
#endif
	for (unsigned i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
		h = (h ^ vals[i]) * 16777619u;
	}
	c.channelKey = h;
#if CONFIG_DMR_PRIVACY
	// The voice key is the data key: data is encrypted or held back as the scheme says
	static dmrPrivacyKey_t data_key;	// the data layer's crypt context points here (radio task only)
	data_key.type = (dmrPrivacyType_t)sm->privacy_type;
	data_key.key = sm->privacy_key;
	dmrPrivacyDataConfig(&data_key, &c.privacy);
#endif
#if CONFIG_DMR_AES
	radio_aes_data_config(ch, &c.privacy);	// an AES channel: its rule, not the basic privacy key's
#endif
	uint8_t packet = deny != TXDENY_NONE ? deny :
		c.privacy.mode == DMR_DATA_PRIVACY_BLOCK ? TXDENY_DATA_ENCRYPTED : TXDENY_NONE;
	if (deny != sm->view.data_deny || packet != sm->view.packet_deny) {
		sm->view.data_deny = deny;
		sm->view.packet_deny = packet;
		changed(sm);	// the UI reads these before a send: a stale copy refuses one that would go, or the reverse
	}
#if CONFIG_DMR_IP_GATEWAY
	// Control station passthrough while the PC can take the packets (docs/spec/usb-network.md 5.2)
	dmrDataServiceSetPassthrough(hostlink_net_passthrough_active());
#endif
	dmrDataServiceTick(now_ms, &c);
#if CONFIG_DMR_IP_GATEWAY
	hostlink_net_air_tick(sm->view.dmr.own_id, now_ms);
#endif
#if CONFIG_DMR_AIR_QUEUE
	airqTick(sm->view.dmr.own_id, now_ms);	// the next queued packet, when the service is free
#endif
#if CONFIG_ZONE_SHARE
	zone_share_tick(now_ms);
#endif
	data_save_settings(now_ms);
	if (sm->power_off_req && sm->power_off_busy) {
		sm->power_off_busy = dmrDataServicePowerOff();	// ARS deregistration, until it has gone out
	}
#if CONFIG_DMR_IP_GATEWAY
	// the setting in force (data_save_settings above follows it); on a system with an IP gateway, that gateway
	uint32_t off_net = data_saved.ipGatewayId;
#if CONFIG_DMR_TRUNK_TX
	if (sm->t3_on && radio_t3v.ip_gw) {
		off_net = T3_ID_IPI;
	}
#endif
	ipGatewaySetOffNetId(off_net);
#endif
}
#endif

#if CONFIG_DMR_TRUNK
// --- A Tier III trunked system (docs/spec/dmr-trunking.md 11). The engine (dmr/trunk/t3_ms.c) decides; this side tunes
// where it says, hands it the control bursts the stack hears (the RX tap) and one tick per slot, sends its CSBKs through
// the stack's data path, and turns PTT on the control channel into a call request ---

static bool t3_send_next(dmr_tx_burst_t *out, void *ctx)
{
	radio_sm_t *sm = ctx;
	if (sm->t3_send_left == 0) {
		return false;
	}
	uint8_t i = (uint8_t)(sm->t3_send_n - sm->t3_send_left);
	sm->t3_send_left--;
	memset(out, 0, sizeof(*out));
	// A short data upload is a UDT header, then its rate 1/2 blocks in the next frames
	out->kind = !sm->t3_send_udt ? DMR_BURST_CSBK : (i == 0 ? DMR_BURST_DATA_HEADER : DMR_BURST_RATE_12_DATA);
	out->host_crc = true;
	out->sync_override = DMR_SYNC_NONE;
	out->len = T3_CSBK_BYTES;
	memcpy(out->payload, sm->t3_send_burst[i], T3_CSBK_BYTES);
	return true;
}

static void t3_count8(uint8_t *n)
{
	if (*n != UINT8_MAX) {
		(*n)++;
	}
}

static void t3_send_done(uint8_t err, void *ctx)
{
	radio_sm_t *sm = ctx;
	sm->t3_sending = false;
	if (err != DMR_TX_OK) {
		radio_t3v.send_fail++;
		t3_count8(&radio_t3v.send_err);
	}
	sm->t3_sent_report = err == DMR_TX_OK ? 1u : 2u;	// to the engine at the next step (t3_ms_sent)
}

// The color code a channel uses: its own, else the control channel's, else the system's
static uint8_t t3_chan_cc(const radio_sm_t *sm, const t3_chan_t *c)
{
	if (c->cc != T3_CC_ANY) {
		return c->cc & 0x0Fu;
	}
	if (t3m.confirmed && t3m.tscc.cc != T3_CC_ANY) {
		return t3m.tscc.cc & 0x0Fu;
	}
	return t3s.cc & 0x0Fu;
}

// Power save (dmr-trunking.md 7.13): the receiver off while the engine sleeps, on boards whose rx_sleep works on DMR.
// Awake again, the modem searches the TSCC's slot timing afresh: the old timing went with the signal
static void t3_rx_sleep(radio_sm_t *sm, bool off, uint32_t now_ms)
{
	if (off == sm->t3_rx_off) {
		return;
	}
	sm->t3_rx_off = off;
	radio_t3v.rx_off = off;
	board.radio->rx_sleep(off);
	if (off) {
		sm->t3_rx_off_at = now_ms;
		radio_t3v.rx_offs++;
		return;
	}
	radio_t3v.rx_off_ms += now_ms - sm->t3_rx_off_at;
	if (sm->dmr_running) {
		board.dmr->rx_restart();
	}
}

static void t3_retune(radio_sm_t *sm, const t3_chan_t *c, uint8_t slot, uint32_t now_ms)
{
	sm->t3_tune_held = false;
	sm->t3_tx_end_ms = 0;	// the turnaround counts on the channel transmitted on only
	t3_rx_sleep(sm, false, now_ms);
	channel_t *ch = &sm->view.ch;
	uint8_t ts = slot == 2 ? 2 : 1;
	bool rf = ch->rx_hz != c->rx_hz || sm->board_mode != RADIO_MODE_DMR || !sm->dmr_running;
	ch->rx_hz = c->rx_hz;
	ch->tx_hz = c->tx_hz;
	ch->mode = RADIO_MODE_DMR;
	ch->dmo = false;
	ch->color_code = t3_chan_cc(sm, c);
	ch->timeslot = ts;	// a control channel: its first slot carries the TSCC (dedicated)
	sm->t3_cc = ch->color_code;
	sm->t3_both = slot == 0;
	sm->temp_ts = 0;
	if (rf) {
		tune(sm, now_ms);
	} else {
		dmr_reconfigure(sm);
	}
}

// Where the engine says. A burst list still with the stack (an answer before leaving a payload channel, 6.6.2.3.2.7)
// goes out first: a new slot or channel would drop it before its slot came
static void t3_tune(radio_sm_t *sm, const t3_act_t *a, uint32_t now_ms)
{
	if (sm->t3_sending) {
		sm->t3_tune_held = true;
		sm->t3_tune_chan = a->chan;
		sm->t3_tune_slot = a->slot;
		sm->t3_tune_ms = now_ms;
		return;
	}
	t3_retune(sm, &a->chan, a->slot, now_ms);
}

// A send refused: counted under its reason and told to the engine, which retries what needs it
static void t3_send_refused(uint8_t *reason, uint32_t now_ms)
{
	radio_t3v.send_fail++;
	t3_count8(reason);
	t3_ms_sent(&t3m, now_ms, false);
}

static void t3_send(radio_sm_t *sm, const t3_act_t *a, uint32_t now_ms)
{
	// A held retune: the engine is elsewhere already
	if (sm->t3_tune_held) {
		t3_send_refused(&radio_t3v.send_held, now_ms);
		return;
	}
	if (sm->view.ch.timeslot != (a->slot == 2 ? 2 : 1)) {
		t3_send_refused(&radio_t3v.send_slot, now_ms);
		return;
	}
	// PTT held while waiting for our grant is the request itself, not talking
	if ((sm->ptt && !sm->t3_ptt_wait) || sm->view.state == RS_TX) {
		t3_send_refused(&radio_t3v.send_talk, now_ms);
		return;
	}
	if (!sm->dmr_keyed) {
		static const subtone_t none = { TONE_NONE, 0 };
		if (!key_tx(sm, sm->view.ch.tx_hz, (radio_bw_t)sm->view.ch.bw, sm->view.power, &none, false)) {
			t3_send_refused(tx_held(sm) ? &radio_t3v.send_inhibit
				      : tx_limit_allows(sm->view.ch.tx_hz) ? &radio_t3v.send_key : &radio_t3v.send_limit, now_ms);
			return;
		}
		sm->dmr_keyed = true;
	}
	uint8_t nb = a->udt && a->blocks != NULL ? (a->nblocks > T3_UDT_BLOCKS_MAX ? T3_UDT_BLOCKS_MAX : a->nblocks) : 0u;
	memcpy(sm->t3_send_burst[0], a->burst, T3_CSBK_BYTES);
	for (uint8_t i = 0; i < nb; i++) {
		memcpy(sm->t3_send_burst[1 + i], a->blocks[i], T3_CSBK_BYTES);
	}
	sm->t3_send_udt = a->udt;
	sm->t3_send_n = (uint8_t)(1u + nb);
	sm->t3_send_left = sm->t3_send_n;
	dmr_data_source_t src = { .next = t3_send_next, .done = t3_send_done, .ctx = sm, .count = sm->t3_send_n,
				  .tag = "t3" };
	if (!dmr_call_data_tx(&src)) {
		sm->t3_send_left = 0;
		if (dmr_call_data_busy()) {
			t3_count8(&radio_t3v.send_data_busy);
		}
		t3_send_refused(&radio_t3v.send_stack, now_ms);	// the keying is released by dmr_follow
		return;
	}
	sm->t3_sending = true;
	radio_t3v.last_tx_op = (a->udt ? a->burst[9] : a->burst[0]) & 0x3Fu;
	memcpy(radio_t3v.last_tx, a->burst, T3_CSBK_BYTES);
	radio_t3v.last_tx_ms = now_ms != 0 ? now_ms : 1;
}

// The RX tap: control bursts to the engine, activity on the followed slot. Voice and the rest go on to the stack
static bool t3_tap(const dmr_burst_t *b, uint32_t now_ms, void *ctx)
{
	radio_sm_t *sm = ctx;
	if (!sm->t3_on) {
		return false;
	}
	uint8_t slot = (b->ts == 1 || b->ts == 2) ? (uint8_t)b->ts : 0;
	// TV_Inactive measures signal quality (6.6.2.3.2.9 a): every burst with a sync counts, a hang's idles included
	if (slot != 0) {
		t3_ms_activity(&t3m, now_ms, slot);
		if (b->kind == DMR_BURST_VOICE || b->kind == DMR_BURST_VOICE_LC_HEADER || b->kind == DMR_BURST_TERMINATOR_LC) {
			t3_ms_call_burst(&t3m, now_ms, slot, b->cc);
		}
		if (sm->t3_tx_end_ms != 0) {
			uint32_t gap = now_ms - sm->t3_tx_end_ms;
			sm->t3_tx_end_ms = 0;
			radio_t3v.turns++;
			radio_t3v.turn_ms = gap > 0xFFFFu ? 0xFFFFu : (uint16_t)gap;
			if (radio_t3v.turn_ms > radio_t3v.turn_max_ms) {
				radio_t3v.turn_max_ms = radio_t3v.turn_ms;
			}
			if (gap > 90u) {
				radio_t3v.turn_slow++;
			}
		}
	}
	if (b->kind != DMR_BURST_CSBK && b->kind != DMR_BURST_MBC_HEADER && b->kind != DMR_BURST_MBC_CONT &&
	    b->kind != DMR_BURST_DATA_HEADER && b->kind != DMR_BURST_RATE_12_DATA) {
		return false;
	}
	if (t3m.state == T3_FOLLOW && t3m.call.data && b->kind != DMR_BURST_CSBK && b->kind != DMR_BURST_MBC_HEADER &&
	    b->kind != DMR_BURST_MBC_CONT) {
		return false;	// a packet data call: its data is the data service's (UDT is a control channel's)
	}
	if (slot == 0) {
		slot = sm->view.ch.timeslot;	// not known: the slot we listen to
	}
	if (b->len >= T3_CSBK_BYTES) {
		// Whether the data service can take packet data to the radio now (6.6.3.2.6)
#if CONFIG_DMR_DATA_CORE
		t3m.data_nack = dmr_call_data_busy() ? T3_RC_EQUIP_BUSY : 0u;
#else
		t3m.data_nack = T3_RC_MS_NOT_SUPPORTED;
#endif
		t3_ms_rx(&t3m, now_ms, slot, b->kind, b->cc, b->payload);
		if (b->kind != DMR_BURST_RATE_12_DATA) {
			// A UDT header's opcode is in octet 9
			radio_t3v.last_rx_op = b->payload[b->kind == DMR_BURST_DATA_HEADER ? 9 : 0] & 0x3Fu;
			radio_t3v.last_rx_slot = slot;
			radio_t3v.last_rx_ms = now_ms != 0 ? now_ms : 1;
		}
	}
	return true;
}

#if CONFIG_DMR_TRUNK_TX
// The system's talk target, as the emergency module's channel target too
static uint32_t t3_base_talk_id(bool *group)
{
	const radio_t3_setup_t *s = &t3s;
	*group = !s->talk_private;
	if (s->talk_id != 0) {
		return s->talk_id;
	}
	*group = true;
	if (t3m.dgna_onekey != 0) {
		return t3m.dgna_onekey;	// DGNA's One-key talkgroup (6.6.8.1)
	}
	for (uint8_t i = 0; i < s->cfg.ntg; i++) {
		if (s->cfg.tg[i].flags & T3_TG_TALK) {
			return s->cfg.tg[i].id;
		}
	}
	return s->cfg.ntg != 0 ? s->cfg.tg[0].id : 0;
}

// PTT's target: in emergency, the emergency target; else the focused row's (one call), the one chosen for now, the
// system's own, as on a conventional channel
static uint32_t t3_talk_id(const radio_sm_t *sm, bool *group)
{
#if CONFIG_DMR_EMERGENCY
	if (dmr_emergency_in_progress()) {
		uint32_t id;
		bool priv;
		dmr_emergency_target(&id, &priv);
		if (id != 0) {
			*group = !priv;
			return id;
		}
	}
#endif
	if (sm->focus_id != 0) {
		*group = !sm->focus_private;
		return sm->focus_id;
	}
	if (sm->manual) {
		*group = !sm->manual_private;
		return sm->manual_id;
	}
	return t3_base_talk_id(group);
}
#endif

static void t3_publish(radio_sm_t *sm)
{
	radio_t3_view_t *v = &radio_t3v;
	const t3_ms_t *m = &t3m;
	v->on = sm->t3_on;
	v->state = (uint8_t)m->state;
	v->reg = (uint8_t)m->reg;
	v->confirmed = m->confirmed;
	v->syscode = m->syscode;
	v->tscc_lcn = m->tscc.lcn;
	v->rx_hz = sm->view.ch.rx_hz;
	v->tx_hz = sm->view.ch.tx_hz;
	v->slot = sm->t3_both ? 0 : sm->view.ch.timeslot;
	v->cc = sm->t3_cc;
	v->aloha_mask = m->aloha.mask;
	v->aloha_sf = m->aloha.service_fn;
	v->aloha_nrand = m->aloha.nrand_wait;
	v->aloha_backoff = m->aloha.backoff;
	v->aloha_reg = m->aloha.reg;
	v->call_dst = m->call.dst;
	v->call_src = m->call.src;
	v->call_group = m->call.group;
	v->call_ours = m->call.ours;
	v->ax_svc = (uint8_t)m->ax.svc;
	v->ax_result = (uint8_t)m->ax.result;
	v->ax_reason = m->ax.reason;
	v->ax_state = (uint8_t)m->ax.state;
	v->ax_info = m->ax.info;
	v->own_status = m->own_status;
	v->reg_tgs = m->reg_tgs;
	_Static_assert(T3_RA_LOG == sizeof(v->ra) / sizeof(v->ra[0]), "the view holds the whole log");
	v->nra = (uint8_t)(m->st.ra_tries < T3_RA_LOG ? m->st.ra_tries : T3_RA_LOG);
	for (uint8_t i = 0; i < v->nra; i++) {
		uint8_t k = (uint8_t)((m->st.ra_tries - v->nra + i) % T3_RA_LOG);
		v->ra[i].tx_ms = m->st.ra_log[k].tx_ms;
		v->ra[i].rx_ms = m->st.ra_log[k].rx_ms;
		v->ra[i].tx_slot = m->st.ra_log[k].tx_slot;
		v->ra[i].frames = m->st.ra_log[k].frames;
		v->ra[i].rx_slot = m->st.ra_log[k].rx_slot;
		v->ra[i].op = m->st.ra_log[k].op;
		v->ra[i].air_ms = m->st.ra_log[k].air_ms;
	}
	v->reg_tg_ok = m->reg_tg_ok;
	v->call_data = m->call.data;
	v->stunned = m->stunned;
	v->stuns = m->stuns;
	v->revives = m->revives;
	v->auth_key = m->cfg != NULL && m->cfg->auth_key_set;
	v->auths = m->auths;
	v->massregs = m->massregs;
	v->moves = m->moves;
	v->ps_rq = m->ps_rq;
	v->ps_offset = m->ps_offset;
	v->asleep = m->asleep;
	v->sleeps = m->sleeps;
	v->csc_valid = m->csc_valid;
	v->csc = m->csc;
	v->ip_advised = m->ip_advised;
	v->ahoys = m->st.ahoys;
	v->ahoy_src = m->st.ahoy_src;
	v->ahoy_ms = m->st.ahoy_ms;
	v->ahoy_kind = m->st.ahoy_kind;
	_Static_assert(RADIO_T3_DGNA == T3_DGNA_MAX, "the view holds the DGNA list");
	memcpy(v->dgna, m->dgna, sizeof(v->dgna));
	v->ndgna = m->ndgna;
	v->dgna_onekey = m->dgna_onekey;
	v->dgna_alias_tg = m->dgna_alias_tg;
	v->dgnas = m->dgnas;
	v->divert_to = m->ax.divert_to;
	v->divert_group = m->ax.divert_group;
	v->als_calls = m->als_calls;
	v->killed = m->killed;
	v->kills = m->kills;
	v->tscc_auth_fails = m->tscc_auth_fails;
	v->call_als = m->call.als;
#if CONFIG_DMR_DATA_CORE && CONFIG_DMR_TRUNK_TX
	v->pd_wait = data_tx.t3_wait;
#endif
	v->st_count = m->status_rx.count;
	v->st_src = m->status_rx.src;
	v->st_dst = m->status_rx.dst;
	v->st_group = m->status_rx.group;
	v->st_value = m->status_rx.value;
	v->st_ms = m->status_rx.ms;
	v->sd_count = m->sd_rx.count;
	v->sd_src = m->sd_rx.src;
	v->sd_dst = m->sd_rx.dst;
	v->sd_group = m->sd_rx.group;
	v->sd_format = m->sd_rx.format;
	v->sd_len = m->sd_rx.len;
	memcpy(v->sd_data, m->sd_rx.data, sizeof(v->sd_data));
	v->sd_ms = m->sd_rx.ms;
#if CONFIG_DMR_TRUNK_GW
	v->cli_count = m->cli.count;
	v->cli_gw = m->cli.gw;
	v->call_cli = m->call.cli;
	v->cli_dst = m->cli.dst;
	v->cli_group = m->cli.group;
	v->cli_n = m->cli.n;
	memcpy(v->cli_bcd, m->cli.bcd, sizeof(v->cli_bcd));
	v->cli_ms = m->cli.ms;
#endif
#if CONFIG_DMR_TRUNK_SUPL
	v->supl_count = m->supl_rx.count;
	v->supl_src = m->supl_rx.src;
	v->supl_dst = m->supl_rx.dst;
	v->supl_group = m->supl_rx.group;
	v->supl_format = m->supl_rx.format;
	v->supl_len = m->supl_rx.len;
	memcpy(v->supl_data, m->supl_rx.data, sizeof(v->supl_data));
	v->supl_ms = m->supl_rx.ms;
#endif
	v->ptt_wait = sm->t3_ptt_wait;
	v->can_talk = t3_ms_can_talk(m);
	v->unverified = m->unverified;
	v->ticks = sm->t3_ticks;
	v->csbk = m->st.csbk;
	v->crc_bad = m->st.crc_bad;
	v->crc_taken = m->st.crc_taken;
	v->grants = m->st.grants;
	v->followed = m->st.followed;
	v->unmapped = m->st.unmapped;
	v->lent = m->st.lent;
	v->lent_calls = m->st.lent_calls;
	v->last_unmapped = m->st.last_unmapped;
	v->returns = m->st.returns;
	v->hunts = m->st.hunts;
	v->foreign = m->st.foreign;
	v->learned = m->st.learned;
	v->sent = m->st.sent;
	v->ra_tries = m->st.ra_tries;
	v->votes = m->st.votes;
	v->vote_moves = m->st.vote_moves;
	v->weak_leaves = m->st.weak_leaves;
	v->weak_hold_ms = m->weak_hold_ms;
	v->adj_refused = m->st.adj_refused;
	v->level_dbm = m->level_dbm;
	v->leave_dbm = t3s.cfg.leave_dbm;
	v->reg_area = m->reg_area;
	v->dmrla = t3s.cfg.dmrla;
	v->vote_on = m->vote.on;
	v->hunt_strict = m->hunt_strict;
	_Static_assert(T3_ADJ_MAX == sizeof v->adj / sizeof v->adj[0], "radio_t3_view_t.adj");
	v->nadj = m->nadj;
	for (uint8_t i = 0; i < m->nadj; i++) {
		v->adj[i].rx_hz = m->adj[i].chan.rx_hz;
		v->adj[i].sys14 = m->adj[i].sys14;
		v->adj[i].prio = (uint8_t)(m->adj[i].conf_prio << 4 | m->adj[i].adj_prio);
		v->adj[i].dbm = m->adj[i].dbm;
		v->adj[i].sampled_ms = m->adj[i].sampled_ms;
	}
	v->own_id = t3s.cfg.own_id;
}

// The settings' t3_stun for a stun of codeplug system sys (n + 1; 0 = a staged system, never kept)
static uint8_t t3_stun_word(uint8_t sys, uint8_t model, uint16_t net)
{
	if (sys == 0 || sys > RADIO_T3_SYSTEMS) {
		return 0;
	}
	uint8_t h = (uint8_t)(model ^ net ^ (net >> 4) ^ (net >> 8));
	return (uint8_t)(SETTINGS_T3_STUN | ((sys - 1u) << 4) | (h & 0x0Fu));
}

#if CONFIG_DMR_TRUNK_GW
// RREQ_T3_DIAL: the 16 BCD nibbles radio_req_t3_dial packs, into the system in use (the engine reads cfg.dial when
// the gateway asks); a new start copies the staged system's digits again
static void t3_dial(int32_t a, uint32_t b)
{
	uint32_t w[2] = { (uint32_t)a, b };
	uint8_t n = 0;
	memset(t3s.dial, 0xFF, sizeof t3s.dial);
	while (n < 16u) {
		uint8_t d = (uint8_t)(w[n / 8u] >> (28u - 4u * (n % 8u)) & 0xFu);
		if (d > 0xBu) {
			break;
		}
		t3s.dial[n / 2u] = (uint8_t)(n & 1u ? (t3s.dial[n / 2u] & 0xF0u) | d : (d << 4) | 0x0Fu);
		n++;
	}
	t3s.cfg.dial_n = n;
}
#endif

// A short data poll from the menus (6.6.5): the system's prearranged format and size; the answer comes as short data
// (into the inbox, t3_sd_inbox). A poll that can't start, is refused or goes unanswered counts in poll_fails
static void t3_poll(radio_sm_t *sm, uint32_t dst, uint32_t now_ms)
{
	radio_t3v.polls++;
#if CONFIG_DMR_TRUNK_TX
	uint8_t fmt = t3s.cfg.poll_len != 0 || t3s.cfg.poll_format != 0 ? t3s.cfg.poll_format : T3_UDTF_ISO8;
	uint8_t blocks = t3s.poll_blocks != 0 ? t3s.poll_blocks : T3_UDT_BLOCKS_MAX;
	if (sm->t3_on && !sm->t3_polling && t3_ms_sdata_poll(&t3m, now_ms, dst, fmt, blocks)) {
		sm->t3_polling = true;
		return;
	}
#else
	(void)dst;
	(void)now_ms;
#endif
	(void)sm;
	radio_t3v.poll_fails++;
}

static void t3_poll_tick(radio_sm_t *sm)
{
	const t3_ms_t *m = &t3m;
	if (!sm->t3_polling || (m->ax.svc == T3_SVC_SDPOLL && (m->ax.state != T3_AX_IDLE || m->ax.result == T3_RES_PENDING))) {
		return;
	}
	sm->t3_polling = false;
	if (m->ax.svc != T3_SVC_SDPOLL || m->ax.result != T3_RES_DONE) {
		radio_t3v.poll_fails++;
	}
}

// Short data text to the radio (6.6.4; a reply to its own poll too) goes into the message inbox as a received message.
// Other formats (binary, BCD, addresses, NMEA, IP) stay for the debug link only
static void t3_sd_inbox(radio_sm_t *sm)
{
	if (t3m.sd_rx.count == sm->t3_sd_seen) {
		return;
	}
	sm->t3_sd_seen = t3m.sd_rx.count;
#if CONFIG_DMR_DATA_CORE
	char text[(T3_UDT_MAX * 8) / 7 + 1];	// the most a UDT holds: ISO 7 bit, 52 characters (on the radio task's stack)
	if (!dmrDataDecodeUdtText(t3m.sd_rx.format, t3m.sd_rx.data, t3m.sd_rx.len * 8, text, sizeof text)) {
		return;
	}
	size_t n = strlen(text);
	while (n > 0 && text[n - 1] == 0x7F) {
		text[--n] = '\0';	// ISO 7 bit: the pad bits of the last octet, all ones, read as one more character
	}
	dmrDataServiceInboxAdd(t3m.sd_rx.src, t3m.sd_rx.dst, t3m.sd_rx.group, text);
#endif
}

// A stun or revive taken on a codeplug system: kept in the settings (written once the changes rest)
static void t3_keep_stun(radio_sm_t *sm, uint32_t now_ms)
{
	uint8_t want = t3m.stunned ? t3_stun_word(radio_t3v.sys, t3s.cfg.auth.model, t3s.cfg.auth.net) : 0u;
	if (want == sm->t3_stun_kept) {
		return;
	}
	settings_t *st = settings_begin();
	if (want != 0) {
		st->t3_stun = want;
	} else if (st->t3_stun == sm->t3_stun_kept) {
		st->t3_stun = 0;	// revived: only this system's stun goes
	}
	settings_end(now_ms);
	sm->t3_stun_kept = want;
}

// A kill taken (6.4.10.0: the radio "shall lose all DMR functionality"): kept in the settings, and the DMR stack stops
// now and never starts again until a factory reset clears it. FM stays
static void t3_keep_kill(radio_sm_t *sm, uint32_t now_ms)
{
	if (!t3m.killed || sm->dmr_killed) {
		return;
	}
	settings_t *st = settings_begin();
	st->t3_kill |= SETTINGS_T3_KILLED;
	settings_end(now_ms);
	sm->dmr_killed = true;
	sm->view.dmr.killed = true;
	if (sm->dmr_running) {
		dmr_end(sm);
		sm->view.dmr.active = false;
	}
	changed(sm);
}

// Digital monitor on a trunked channel follows every talkgroup's grant (T3_OPT_MONITOR), as it hears every talkgroup
// on a conventional one; off, the system's own setting again (t3_monitor_set, taken where t3s is loaded: t3s keeps
// monitor's bit while the engine stops for the fallback and starts again). The engine reads the option at each grant:
// a call already followed plays to its end
static void t3_monitor(radio_sm_t *sm)
{
	if (sm->t3_monitor_set || hear_all_on(sm)) {
		t3s.cfg.opts |= T3_OPT_MONITOR;
	} else {
		t3s.cfg.opts &= (uint16_t)~T3_OPT_MONITOR;
	}
}

// Start the engine on t3s
static void t3_begin(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->t3_on) {
		t3_ms_stop(&t3m);
		sm->t3_on = false;
	}
	if (t3s.cfg.own_id == 0) {
		t3s.cfg.own_id = sm->own_id;
	}
	if (t3s.cfg.nctrl == 0 || t3s.cfg.own_id == 0) {
		radio_t3v.unavail = true;	// nothing to hunt on, or no ID: shown, not silently idle
		t3_publish(sm);
		return;
	}
#if CONFIG_REPEATER_OPERATION
	if (sm->view.repeater_operation != RADIO_REPEATER_NORMAL) {
		repeater_apply(sm, RADIO_REPEATER_NORMAL);
		set_temporary(sm);
	}
#endif
	if (t3s.cfg.leave_dbm == 0) {
		t3s.cfg.leave_dbm = sm->set.roam_rssi_dbm;	// the roaming threshold: weak below it (6.3.2.3)
	}
#if CONFIG_DMR_DATA_CORE
	// IP through the system: its gateway learns the radio's address at registration (6.4.11), the CAI address of
	// the ID the radio registers with
	t3s.cfg.ip_addr = t3s.ip_gw ? dmrDataIdAddress(false, t3s.cfg.reg_id != 0 ? t3s.cfg.reg_id : t3s.cfg.own_id) : 0u;
#endif
	// The view's counters start over with the engine; the channel's system and the fallback are the radio core's
	uint8_t sys = radio_t3v.sys, fallback = radio_t3v.fallback;		// not a whole copy: the view is big
	uint32_t fallbacks = radio_t3v.fallbacks, backs = radio_t3v.backs;
	uint16_t polls = radio_t3v.polls, poll_fails = radio_t3v.poll_fails;
	memset(&radio_t3v, 0, sizeof(radio_t3v));
	radio_t3v.polls = polls;
	radio_t3v.poll_fails = poll_fails;
	radio_t3v.sys = sys;
	radio_t3v.fallback = fallback;
	radio_t3v.fallbacks = fallbacks;
	radio_t3v.backs = backs;
	radio_t3v.ip_gw = t3s.ip_gw;
	radio_t3v.last_tx_op = 0xFF;
	sm->t3_tx_end_ms = 0;
	sm->t3_sent_report = 0;
	sm->t3_on = true;
	sm->t3_sending = false;
	sm->t3_tune_held = false;
	sm->t3_ptt_wait = false;
	sm->t3_als_keyed = false;
	sm->t3_als_quiet_ms = 0;
	sm->t3_talking = false;
	sm->t3_ticks = dmr_call_ticks(NULL);
	sm->t3_slot = 0;
	sm->t3_hunt_ms = now_ms | 1u;	// hunting from now (the fallback's clock)
	memset(sm->t3_at, 0, sizeof(sm->t3_at));
	sm->t3_cc = t3s.cc;
	t3_monitor(sm);
	dmr_call_set_rx_tap(t3_tap, sm);
	// A stun outlasts leaving the system and coming back (6.4.9): it is the network's, so another network's
	// doesn't carry over
	static int32_t last_net = -1;
	int32_t net = (int32_t)(((uint32_t)t3s.cfg.auth.model << 16) | t3s.cfg.auth.net);
	bool stunned = t3m.stunned && net == last_net;
	// ... and a restart, for a codeplug system: kept in the settings with the system's slot and network
	sm->t3_stun_kept = t3_stun_word(radio_t3v.sys, t3s.cfg.auth.model, t3s.cfg.auth.net);
	settings_t *st = settings_begin();
	bool kept = sm->t3_stun_kept != 0 && st->t3_stun == sm->t3_stun_kept;
	settings_end(now_ms);
	stunned = stunned || kept;
	if (!kept) {
		sm->t3_stun_kept = 0;
	}
	bool killed = t3m.killed || sm->dmr_killed;	// any network's
	last_net = net;
	t3_ms_start(&t3m, &t3s.cfg, now_ms);
	sm->t3_sd_seen = t3m.sd_rx.count;
	t3_ms_set_stunned(&t3m, stunned);
	t3_ms_set_killed(&t3m, killed);
	t3_publish(sm);
	changed(sm);
}

void radio_sm_t3_brief(radio_sm_t *sm)
{
	const radio_t3_view_t *x = &radio_t3v;
	radio_t3_brief_t *b = &sm->view.t3;
	b->on = x->on;
	b->ring_src = x->on ? t3m.ring_src : 0;
	b->sys = x->sys;
	b->unavail = x->unavail;
	b->fallback = x->fallback;
	b->fallbacks = x->fallbacks;
	b->backs = x->backs;
	b->state = x->state;
	b->reg = x->reg;
	b->polls = x->polls;
	b->poll_fails = x->poll_fails;
	b->other = x->other;
	b->other_fid = x->other_fid;
	b->refused = x->refused;
	b->alerting = t3m.ax.alerting;
	b->unmapped = x->last_unmapped;
	b->why = x->why;
}

// RADIO_T3_START: the debug link's staged system, on whatever channel the radio is on
static void t3_start(radio_sm_t *sm, uint32_t now_ms)
{
	t3_off(sm);
	t3s = *radio_t3_staged();
	radio_t3_fix(&t3s);
	sm->t3_monitor_set = (t3s.cfg.opts & T3_OPT_MONITOR) != 0;
	t3_begin(sm, now_ms);
}

static void t3_leave(radio_sm_t *sm)
{
	if (!sm->t3_on) {
		return;
	}
	t3_rx_sleep(sm, false, sm->t3_now);
	t3_ms_stop(&t3m);
	sm->t3_on = false;
#if CONFIG_DMR_DATA_CORE && CONFIG_DMR_TRUNK_TX
	if (data_tx.t3_wait) {
		data_t3_fail(DMR_TX_ERR_REJECTED);	// the system went before its channel came
	}
	if (data_tx.t3_sms) {
		data_tx.t3_sms = false;
		dmrDataServiceTxDone(DMR_TX_ERR_REJECTED);
	}
	data_tx.t3_sent = false;	// its data call went with the engine: not the next engine's to end
#endif
	sm->t3_both = false;
	sm->t3_ptt_wait = false;
	if (sm->t3_polling) {
		sm->t3_polling = false;
		radio_t3v.poll_fails++;		// left before the answer
	}
	dmr_call_set_rx_tap(NULL, NULL);
	t3_publish(sm);
}

// The system goes, and with it the fallback and the channel's tag (a conventional channel, the VFO, the debug link)
static void t3_off(radio_sm_t *sm)
{
	t3_leave(sm);
	sm->t3_pending = false;
	sm->t3_tagged = false;
	sm->t3_fb = 0;
	sm->t3_fb_number = 0;
	radio_t3v.sys = 0;
	radio_t3v.unavail = false;
	radio_t3v.fallback = 0;
}

// A channel selected (docs/spec/dmr-trunking-codeplug.md 4): a trunked one starts its system, or on the system running
// takes the channel's talk target and talkgroups; an unavailable one leaves any; a conventional one leaves it. True:
// the system running kept its engine and channel
static bool t3_channel(radio_sm_t *sm, uint16_t number, const channel_t *ch)
{
	if (number == 0 || ch->kind != CODEPLUG_KIND_DMR_TRUNK) {
		t3_off(sm);
		return false;
	}
	sm->t3_fb = 0;
	radio_t3v.fallback = 0;
	radio_t3v.unavail = false;
	sm->t3_tagged = true;
	if (sm->t3_on && t3s.sys == ch->system && sm->t3_ch_rx == ch->rx_only && sm->t3_kv == codeplug_kv_serial()) {
		// Another channel of the system running: the same TSCC, the new channel's talkgroups
		uint8_t ntg = t3s.cfg.ntg;
		t3_tg_t tg[T3_TG_MAX];
		memcpy(tg, t3s.cfg.tg, sizeof(tg));
		radio_t3_talk(ch, &t3s);
		sm->t3_fb_number = radio_t3_fallback(number, &t3s, &sm->t3_fb_ch);
		if (ntg != t3s.cfg.ntg || memcmp(tg, t3s.cfg.tg, ntg * sizeof(tg[0])) != 0) {
			t3_ms_groups_changed(&t3m, sm->t3_now);
		}
		return true;
	}
	t3_leave(sm);
	sm->t3_pending = false;
	// (a channel that names no system still shows as a trunked one)
	radio_t3v.sys = (uint8_t)(ch->system < CODEPLUG_SYSTEM_NONE ? ch->system + 1u : CODEPLUG_SYSTEM_NONE);
	if (!radio_t3_load(ch->system, &t3s)) {
		radio_t3v.unavail = true;	// no such system, no control channel, or no key where the system needs one
		sm->t3_fb_number = 0;
		return false;
	}
	if (t3s.cfg.own_id == 0 && sm->own_id == 0) {
		radio_t3v.unavail = true;	// no ID to register with: the system's record nor the radio's
		sm->t3_fb_number = 0;
		return false;
	}
	sm->t3_kv = codeplug_kv_serial();
	sm->t3_ch_rx = ch->rx_only;
	if (ch->rx_only) {
		// A receive-only channel never transmits (channel-modes.md 2.1): no registration from it either
		t3s.cfg.opts |= T3_OPT_LISTEN_ONLY;
	}
	if (!(t3s.cfg.opts & T3_OPT_LISTEN_ONLY)) {
		// The system code learned from the air (dmr-trunking-codeplug.md 1) only for listening: a radio that
		// transmits registers on the system its codeplug names, never on whichever it heard first
		t3s.cfg.opts &= (uint16_t)~T3_OPT_LEARN_SYSCODE;
	}
	sm->t3_monitor_set = (t3s.cfg.opts & T3_OPT_MONITOR) != 0;
	if (ch->accept_bad_crc) {
		t3s.cfg.opts |= T3_OPT_ACCEPT_BAD_CRC;	// for this channel only: the system record's opts don't carry it
	}
	radio_t3_talk(ch, &t3s);
	sm->t3_fb_number = radio_t3_fallback(number, &t3s, &sm->t3_fb_ch);
	sm->t3_pending = true;		// started by t3_tick, which has the clock
	return false;
}

// To the fallback channel (12.5): the engine stops, the radio works the channel as any conventional one
static void t3_to_fallback(radio_sm_t *sm, uint32_t now_ms)
{
	t3_leave(sm);
	if (sm->t3_fb == 0) {
		radio_t3v.fallbacks++;
	}
	sm->t3_fb = 1;
	radio_t3v.fallback = 1;
	load_channel(sm, &sm->t3_fb_ch);
	tune(sm, now_ms);
	sm->t3_probe_ms = now_ms + RADIO_T3_PROBE_MS;
	changed(sm);
}

// On the fallback channel: look for the TSCC every RADIO_T3_PROBE_MS while the channel is quiet
static void t3_fallback_tick(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->t3_fb != 1 || (int32_t)(now_ms - sm->t3_probe_ms) < 0) {
		return;
	}
	bool quiet = sm->view.state == RS_IDLE && !sm->ptt &&
		     (sm->view.last_rx_ms == 0 || now_ms - sm->view.last_rx_ms >= RADIO_T3_PROBE_QUIET_MS) &&
		     (sm->view.last_tx_ms == 0 || now_ms - sm->view.last_tx_ms >= RADIO_T3_PROBE_QUIET_MS);
	if (!quiet) {
		return;		// tried again at the next tick: the probe waits for the channel to go quiet
	}
	sm->t3_fb = 2;
	radio_t3v.fallback = 2;
	t3_begin(sm, now_ms);
	sm->t3_probe_ms = now_ms + RADIO_T3_PROBE_HUNT_MS;
}

static void t3_stop(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->t3_on) {
		return;
	}
	if (sm->t3_als_keyed) {
		sm->t3_als_keyed = false;
		ptt_release(sm, false, now_ms);
	}
	t3_off(sm);
	// Back to the channel or the VFO the user had
	channel_t ch;
	if (sm->view.vfo) {
		sm->view.ch = sm->vfo_ch;
	} else if (sm->have_channels && codeplug_channel(sm->view.channel_number, &ch)) {
		sm->view.ch = ch;
	}
	tune(sm, now_ms);
}

static void t3_request(radio_sm_t *sm, uint8_t cmd, uint32_t now_ms)
{
	switch (cmd) {
	case RADIO_T3_START:
		t3_start(sm, now_ms);
		break;
	case RADIO_T3_STOP:
		t3_stop(sm, now_ms);
		break;
#if CONFIG_DMR_TRUNK_TX
	case RADIO_T3_DEREG:
		if (sm->t3_on) {
			(void)t3_ms_deregister(&t3m, now_ms);
		}
		break;
	case RADIO_T3_REJECT:
		(void)t3_ms_reject_call(&t3m, now_ms);
		break;
	case RADIO_T3_CANCEL:
		if (t3m.ax.alerting) {
			sm->t3_ptt_wait = false;
			t3_ms_cancel(&t3m, now_ms);
		}
		break;
	case RADIO_T3_END:
		if (sm->t3_on) {
			t3_ms_end_call(&t3m, now_ms);
		}
		break;
	case RADIO_T3_STATUS:
		if (sm->t3_on) {
			const radio_t3_setup_t *st = radio_t3_staged();
			(void)t3_ms_status(&t3m, now_ms, st->sd_dst, st->sd_group, st->sd_status);
		}
		break;
	case RADIO_T3_SDATA:
		if (sm->t3_on) {
			const radio_t3_setup_t *st = radio_t3_staged();
			(void)t3_ms_sdata(&t3m, now_ms, st->sd_dst, st->sd_group, st->sd_format, st->sd_data, st->sd_len);
		}
		break;
	case RADIO_T3_ALS:
		if (sm->t3_on) {
			const radio_t3_setup_t *st = radio_t3_staged();
			(void)t3_ms_request_als(&t3m, now_ms, st->sd_dst, st->sd_group);
		}
		break;
	case RADIO_T3_SDPOLL:
		if (sm->t3_on) {
			const radio_t3_setup_t *st = radio_t3_staged();
			(void)t3_ms_sdata_poll(&t3m, now_ms, st->sd_dst, st->sd_format, st->sd_len);
		}
		break;
	case RADIO_T3_INTERRUPT:
	case RADIO_T3_ALS_END:
		if (sm->t3_on && !sm->ptt) {
			(void)t3_ms_interrupt(&t3m, now_ms, cmd == RADIO_T3_ALS_END);
		}
		break;
	case RADIO_T3_DIVERT:
		if (sm->t3_on) {
			const radio_t3_setup_t *st = radio_t3_staged();
			if (st->div_mode == RADIO_T3_DIV_SET) {
				(void)t3_ms_divert(&t3m, now_ms, st->div_svcs, st->sd_dst, st->sd_group);
			} else {
				(void)t3_ms_divert_clear(&t3m, now_ms, st->div_svcs, st->div_mode == RADIO_T3_DIV_CLEAR_IN);
			}
		}
		break;
#endif
	default:
		break;
	}
}

// PTT refused on a trunked system: TXDENY_TRUNK, and why for the screen
static void t3_deny(radio_sm_t *sm, uint8_t why)
{
	radio_t3v.why = why;
	sm->view.t3.why = why;	// the brief is made before the view goes out, but not before deny publishes it
	deny(sm, TXDENY_TRUNK);
}

#if CONFIG_DMR_TRUNK_TX
// Why the engine can't ask for a channel now (PTT pressed, or a request that ended without one)
static uint8_t t3_why_now(uint32_t now_ms, uint8_t result)
{
	uint16_t code;
	if (t3m.state == T3_HUNT) {
		uint8_t fid;
		if (t3_ms_other(&t3m, now_ms, &code)) {
			return RADIO_TRUNK_WHY_OTHER_SYS;
		}
		if (t3_ms_other_fid(&t3m, now_ms, &fid)) {
			return RADIO_TRUNK_WHY_OTHER_KIND;
		}
		return t3_ms_reg_refused(&t3m) ? RADIO_TRUNK_WHY_REG_REFUSED : RADIO_TRUNK_WHY_NO_CC;
	}
	if (t3_ms_reg_refused(&t3m)) {
		return RADIO_TRUNK_WHY_REG_REFUSED;
	}
	if (t3m.reg != T3_REG_OK && t3m.reg != T3_REG_NOT_NEEDED) {
		return t3m.reg == T3_REG_LISTEN ? RADIO_TRUNK_WHY_OFF : RADIO_TRUNK_WHY_NOT_REG;
	}
	switch (result) {
	case T3_RES_REFUSED:
	case T3_RES_NOT_ALLOWED: return RADIO_TRUNK_WHY_DENIED;
	case T3_RES_LOST: return RADIO_TRUNK_WHY_NO_CC;
	case T3_RES_UNMAPPED: return RADIO_TRUNK_WHY_UNMAPPED;
	default: return RADIO_TRUNK_WHY_NO_ANSWER;
	}
}
#endif

// PTT on a trunked system. True: handled here (a request on the control channel; PTT stays held while it runs)
static bool t3_ptt_down(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->t3_on) {
		return false;
	}
	if (t3_ms_can_talk(&t3m)) {
		sm->t3_talking = true;
		return false;	// on the payload channel: the stack sends the voice
	}
#if CONFIG_DMR_TRUNK_TX
	if (t3m.ring_src != 0) {
		(void)t3_ms_answer_call(&t3m, now_ms);
		sm->ptt = true;	// consume this press to answer; the mic needs a new press
		changed(sm);
		return true;
	}
	if (sm->t3_ptt_wait) {
		sm->ptt = true;	// PTT pressed again while the called user is ringing
		return true;
	}
	bool group;
	uint32_t dst = t3_talk_id(sm, &group);
	bool emergency = false;
#if CONFIG_DMR_EMERGENCY
	emergency = dmr_emergency_in_progress();
#endif
	if (t3m.state == T3_CAMPED && dst != 0 && t3_ms_request(&t3m, now_ms, dst, group, emergency)) {
		sm->t3_ptt_wait = true;
		sm->ptt = true;
		changed(sm);
		return true;
	}
	// Only a result this refusal set: an earlier request's (granted, unmapped, lost) says nothing of this PTT.
	// Following a call the radio may not talk on (a broadcast, P_PROTECT): the system's rule
	uint8_t res = t3m.state != T3_CAMPED ? T3_RES_NOT_ALLOWED
					      : t3m.ax.state == T3_AX_IDLE ? t3m.ax.result : T3_RES_PENDING;
	t3_deny(sm, dst == 0 && t3m.state == T3_CAMPED ? RADIO_TRUNK_WHY_OFF : t3_why_now(now_ms, res));
#else
	t3_deny(sm, RADIO_TRUNK_WHY_OFF);	// a build that never transmits on a trunked system
#endif
	return true;
}

static void t3_ptt_up(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->t3_on) {
		return;
	}
#if CONFIG_DMR_TRUNK_TX
	// Once a private call is ringing, releasing PTT only releases the mic.
	if (sm->t3_ptt_wait && !t3m.ax.alerting) {
		sm->t3_ptt_wait = false;
		if (t3m.ax.state != T3_AX_IDLE) {
			t3_ms_cancel(&t3m, now_ms);
		}
	}
#endif
	sm->t3_talking = false;
	(void)now_ms;
}

#if CONFIG_DMR_TRUNK_TX
// An Ambient Listening call to the radio (6.6.2.6.3): it transmits with no one at the PTT until T_ALS, then ends the
// call (terminator, then P_MAINT). A user's PTT meanwhile is the user's
static void t3_als_tick(radio_sm_t *sm, uint32_t now_ms)
{
	bool want = t3_ms_als_tx(&t3m, now_ms);
	if (want && !sm->t3_als_keyed && !sm->ptt) {
		ptt_down(sm, now_ms, false);
		sm->t3_als_keyed = sm->ptt;
		sm->t3_als_quiet_ms = 0;
	} else if (!want && sm->t3_als_keyed) {
		sm->t3_als_keyed = false;
		ptt_release(sm, false, now_ms);
		sm->t3_als_quiet_ms = now_ms | 1u;
	}
	if (sm->t3_als_quiet_ms != 0 && (int32_t)(now_ms - sm->t3_als_quiet_ms) >= 360) {	// quiet may be 1 ms ahead
		sm->t3_als_quiet_ms = 0;
		if (t3_ms_als_over(&t3m, now_ms)) {
			t3_ms_end_call(&t3m, now_ms);
		}
	}
}
#endif

#if CONFIG_DMR_TRUNK_TX && CONFIG_DMR_EMERGENCY
// An emergency alarm heard (status 126) raises the alert; the radio's own emergency over, its alarm is canceled with
// status 124 to the same target (361-4 6.6.6.3.2)
static void t3_emergency_tick(uint32_t now_ms)
{
	const t3_ms_t *m = &t3m;
	if (m->status_rx.count != t3_em.status_seen) {
		t3_em.status_seen = m->status_rx.count;
		if (m->status_rx.value == T3_STATUS_EMERGENCY) {
			dmr_emergency_heard(DMR_EMERGENCY_ALERT_ALARM, m->status_rx.src, m->status_rx.dst, m->status_rx.group,
					    now_ms);
		}
	}
	if (t3_em.alarm_sent && !dmr_emergency_in_progress() && t3s.sys == t3_em.alarm_sys && m->state == T3_CAMPED &&
	    m->ax.state == T3_AX_IDLE && !data_tx.t3_wait &&
	    t3_ms_status(&t3m, now_ms, t3_em.alarm_dst, t3_em.alarm_group, T3_STATUS_EMERGENCY_CANCEL)) {
		t3_em.alarm_sent = false;
	}
}
#endif

// Each radio tick while a system is selected: the slots since the last tick, then the engine's actions
static void t3_tick(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->t3_pending) {
		sm->t3_pending = false;
		t3_begin(sm, now_ms);
	}
	t3_fallback_tick(sm, now_ms);
	if (!sm->t3_on) {
		return;
	}
	t3_monitor(sm);
	uint32_t tc = dmr_call_ticks(NULL);
	uint32_t n = tc - sm->t3_ticks;
	if (n > 8u) {
		n = 8u;		// a stall: the engine only needs the frames to count, not every one
	}
	for (uint32_t i = 0; i < n; i++) {
		// The tick's slot when the modem knows it, else alternating; its CACH's AT bit when the modem reads it. A
		// modem that never reports AT gets every slot as free, so random access still runs (docs 7)
		int8_t kts;
		uint8_t fl = dmr_call_tick_at(tc - n + 1u + i, &kts);
		uint8_t slot = (kts == 1 || kts == 2) ? (uint8_t)kts : (sm->t3_slot == 1 ? 2u : 1u);
		sm->t3_slot = slot;
		// fl is the AT of the CACH naming this slot; the one for this slot's inbound may be the other's (t3_ms_at_tc)
		sm->t3_at[slot - 1u] = fl;
		fl = sm->t3_at[t3_ms_at_tc(&t3m, slot) - 1u];
		bool known = (fl & DMR_TICK_AT_KNOWN) != 0;
		if (known) {
			radio_t3v.at_known++;
			if (fl & DMR_TICK_AT_BUSY) {
				radio_t3v.at_busy++;
			}
		}
		t3_ms_slot(&t3m, now_ms, slot, true, known && (fl & DMR_TICK_AT_BUSY) != 0);
	}
	sm->t3_ticks = tc;
	sm->t3_now = now_ms;
	// The stack's report on our last burst list, after the frames before it were counted: a random access burst's
	// answer window runs from here
	if (sm->t3_sent_report != 0) {
		t3_ms_sent(&t3m, now_ms, sm->t3_sent_report == 1u);
		sm->t3_sent_report = 0;
	}
	// The CACH short LC (C_SYS_Parms): the system's identity check and the Common_Slot_Counter power save counts by
	uint32_t slc, slc_bad;
	uint32_t slc_n = dmr_call_short_lc(&slc, &slc_bad);
	if (slc_n != sm->t3_slc_n) {
		sm->t3_slc_n = slc_n;
		t3_ms_slc(&t3m, now_ms, slc);
	}
	radio_t3v.slc_ok = slc_n;
	radio_t3v.slc_bad = slc_bad;
	radio_t3v.ticks += n;
	// Talking (or sending data) on the payload channel: the radio doesn't hear its own slot, so its transmission is the
	// call's activity (TV_Inactive would otherwise pull it back to the control channel mid-sentence)
	if (n != 0 && t3m.state == T3_FOLLOW && (sm->view.state == RS_TX || sm->dmr_keyed)) {
		t3_ms_activity(&t3m, now_ms, sm->view.ch.timeslot);
	}

	if (n != 0 && t3m.state != T3_FOLLOW) {
		t3_ms_level(&t3m, now_ms, sm->view.rssi_dbm);	// once a frame: the TSCC's or the one hunted or sampled
	}

	if (sm->t3_tune_held && (!sm->t3_sending || now_ms - sm->t3_tune_ms >= RADIO_T3_TUNE_HOLD_MS)) {
		t3_retune(sm, &sm->t3_tune_chan, sm->t3_tune_slot, now_ms);
	}
	t3_act_t a;
	while (t3_ms_poll(&t3m, now_ms, &a)) {
		if (a.type == T3_ACT_TUNE) {
			t3_tune(sm, &a, now_ms);
		} else if (a.type == T3_ACT_SEND) {
			t3_send(sm, &a, now_ms);
		}
	}
	t3_rx_sleep(sm, t3_ms_asleep(&t3m) && board.radio->rx_sleep_dmr && board.radio->rx_sleep != NULL &&
		    sm->board_mode == RADIO_MODE_DMR && sm->view.state == RS_IDLE && !sm->ptt, now_ms);
#if CONFIG_DMR_DATA_CORE && CONFIG_DMR_TRUNK_TX
	data_t3_tick(sm, now_ms);
#endif
#if CONFIG_DMR_TRUNK_TX && CONFIG_DMR_EMERGENCY
	t3_emergency_tick(now_ms);
#endif
	// Fallback (12.5): hunting with no TSCC for the hold time goes to it; a probe from it that finds the TSCC stays
	if (t3m.state != T3_HUNT) {
		sm->t3_hunt_ms = 0;
	} else if (sm->t3_hunt_ms == 0) {
		sm->t3_hunt_ms = now_ms | 1u;
	}
	if (sm->t3_fb == 2 && t3m.state == T3_CAMPED && t3m.confirmed) {
		// Found from the fallback channel: the trunked channel again (the engine tunes the radio)
		channel_t ch;
		if (codeplug_channel(sm->view.channel_number, &ch)) {
			load_channel(sm, &ch);
		}
		sm->t3_fb = 0;
		radio_t3v.fallback = 0;
		radio_t3v.backs++;
		beep(sm, BEEP_SYSTEM_BACK);
		changed(sm);
	} else if (sm->t3_fb == 2 && (int32_t)(now_ms - sm->t3_probe_ms) >= 0) {
		t3_to_fallback(sm, now_ms);	// not found: back to the fallback channel
		return;
	} else if (sm->t3_fb == 0 && sm->t3_fb_number != 0 && sm->t3_hunt_ms != 0 &&
		   (int32_t)(now_ms - sm->t3_hunt_ms) >=
			   (int32_t)(t3s.fb_hold_s != 0 ? t3s.fb_hold_s : RADIO_T3_FALLBACK_HOLD_S) * 1000) {
		t3_to_fallback(sm, now_ms);
		return;
	}
#if CONFIG_DMR_TRUNK_TX
	t3_als_tick(sm, now_ms);
	if (t3m.ring_src == 0) {
		t3_ring_next = 0;
	} else if (t3_ring_next == 0 || (int32_t)(now_ms - t3_ring_next) >= 0) {
		beep(sm, BEEP_CALL_ALERT);	// the ring a call alert plays: one sound for a page
		t3_ring_next = now_ms + 2000u;
	}
	// Our grant came while PTT is held: talk now
	if (sm->t3_ptt_wait) {
		if (t3_ms_can_talk(&t3m) && t3m.state == T3_FOLLOW) {
			sm->t3_ptt_wait = false;
			if (sm->ptt) {
				sm->ptt = false;	// ptt_down runs again on the payload channel
				ptt_down(sm, now_ms, false);
			}
		} else if (t3m.ax.state == T3_AX_IDLE && t3m.ax.result != T3_RES_PENDING &&
			   t3m.ax.result != T3_RES_GRANTED) {
			sm->t3_ptt_wait = false;	// refused, no answer, timed out
			t3_deny(sm, t3_why_now(now_ms, t3m.ax.result));
		}
	}
#endif
	t3_keep_stun(sm, now_ms);
	t3_keep_kill(sm, now_ms);
	t3_sd_inbox(sm);
	t3_poll_tick(sm);
	uint16_t other;
	radio_t3v.other = t3_ms_other(&t3m, now_ms, &other) ? other : 0u;
	uint8_t fid;
	radio_t3v.other_fid = t3_ms_other_fid(&t3m, now_ms, &fid) ? fid : 0u;
	radio_t3v.refused = t3_ms_reg_refused(&t3m);
	t3_publish(sm);
}
#endif

#else
static void dmr_begin(radio_sm_t *sm) { (void)sm; }
#if CONFIG_AIR
static void dmr_end(radio_sm_t *sm) { air_stop(sm); }
#else
static void dmr_end(radio_sm_t *sm) { (void)sm; }
#endif
#endif

// --- Scan (radio/scan.c decides; this tunes) ---
#if CONFIG_SCAN
// A channel scan and dual watch can listen to (number: where it is stored, 0 the VFO): not parked, and one a stop can
// judge. A P25 trunked channel is left out: it follows its system's control channel, nothing a stop of a few hundred
// milliseconds decides, and so is a Tier III one. An NXDN channel at a rate the board's air interface can't receive hears nothing
static bool scan_listens(const channel_t *ch, uint16_t number)
{
	(void)number;
	if (parked(ch) || codeplug_kind_trunked(ch->kind)) {
		return false;
	}
#if CONFIG_NXDN
	if (ch->mode == RADIO_MODE_NXDN && !radio_nxdn_receives(ch, number)) {
		return false;
	}
#endif
	return true;
}

static bool scan_usable(uint16_t pos, void *ctx)
{
	const radio_sm_t *sm = ctx;
	channel_t ch;
	return pos < sm->zone.count && channel_read(sm->zone.channels[pos], &ch) && !ch.scan_skip &&
	       scan_listens(&ch, sm->zone.channels[pos]);
}

// Dual watch (SCAN_DUAL): the receiver alternates between two channels, dual[0] and dual[1], skip flags ignored. With
// CONFIG_DUAL_WATCH each is a channel of any zone or the VFO, and PTT talks on the selected one without ending the
// watch; without it, two channels of the current zone (the debug link's) and PTT ends it as any scan

static bool dual_running(const radio_sm_t *sm)
{
	return sm->scan.kind == SCAN_DUAL;
}

static void dual_busy_set(radio_sm_t *sm, uint8_t busy)
{
	if (sm->view.dual_busy != busy) {
		sm->view.dual_busy = busy;
		changed(sm);
	}
}

// The receiver is on the other channel for a look (dual_wait_service): its squelch stays shut
static bool dual_peeking(const radio_sm_t *sm)
{
#if CONFIG_DUAL_WATCH
	return sm->dual_peek && dual_running(sm);
#else
	(void)sm;
	return false;
#endif
}

static bool dual_same(const radio_dual_ref_t *a, const radio_dual_ref_t *b)
{
	return a->vfo == b->vfo && a->pos == b->pos && (a->vfo || a->zone == b->zone);
}

// The receiver is on channel i now
static bool dual_here(const radio_sm_t *sm, uint8_t i)
{
	const radio_dual_ref_t *r = &sm->dual[i];
	return r->vfo ? sm->view.vfo && sm->vfo_idx == r->pos :
			!sm->view.vfo && r->zone == sm->view.zone_index && r->pos == sm->view.zone_pos;
}

// A channel's zone (the current one, or read into buf) and its settings; NULL when it can't be watched. buf may be
// NULL without CONFIG_DUAL_WATCH: only the current zone then
static const zone_t *dual_read(const radio_sm_t *sm, const radio_dual_ref_t *r, zone_t *buf, channel_t *ch)
{
	const zone_t *z = NULL;
	if (r->vfo) {
		return NULL;
	}
	if (sm->have_channels && r->zone == sm->view.zone_index) {
		z = &sm->zone;
	}
#if CONFIG_DUAL_WATCH
	else if (read_zone(r->zone, buf)) {
		z = buf;
	}
#else
	(void)buf;
#endif
	return z != NULL && r->pos < z->count && channel_read(z->channels[r->pos], ch) &&
	       scan_listens(ch, z->channels[r->pos]) ? z : NULL;
}

static bool dual_ok(const radio_sm_t *sm, const radio_dual_ref_t *r)
{
	if (r->vfo) {
		return CONFIG_DUAL_WATCH && VFO_AVAILABLE;
	}
	channel_t ch;
#if CONFIG_DUAL_WATCH
	zone_t z;
	return dual_read(sm, r, &z, &ch) != NULL;
#else
	return dual_read(sm, r, NULL, &ch) != NULL;
#endif
}

#if CONFIG_DUAL_WATCH
// Channel i's changes for now: saved while the receiver is on it, and back on it
static void dual_keep_save(radio_sm_t *sm, uint8_t i)
{
	keep_save(sm, &sm->dual_keep[i]);
}

static void dual_keep_load(radio_sm_t *sm, uint8_t i)
{
	keep_load(sm, &sm->dual_keep[i]);
}
#endif

// Tune channel i (the VFO with its own settings), with its changes for now. False when it can't be read now (the
// codeplug changed)
static bool dual_tune(radio_sm_t *sm, uint8_t i, uint32_t now_ms)
{
	const radio_dual_ref_t *r = &sm->dual[i];
	channel_t ch;
#if CONFIG_DUAL_WATCH
	sm->dual_peek = false;	// a look at the other channel ends with any tune (dual_wait_service starts one after)
	if (sm->dual_at != i && dual_here(sm, sm->dual_at)) {
		dual_keep_save(sm, sm->dual_at);
	}
	if (r->vfo) {
		if (!VFO_AVAILABLE) {
			return false;
		}
		vfo_use(sm, (uint8_t)r->pos);	// each channel its own VFO
		enter_vfo(sm, now_ms);
		dual_keep_load(sm, i);
#if CONFIG_DMR
		if (sm->dmr_running) {
			dmr_configure(sm);	// a talk target or the hear all latch kept
		}
#endif
#if CONFIG_AIR
		if (air_running()) {
			air_apply(sm);		// NXDN or P25: this VFO's latch (enter_vfo started the engine before it)
		}
#endif
		sm->dual_at = i;
		sm->view.dual_at = i;
		return true;
	}
	zone_t buf;
	const zone_t *z = dual_read(sm, r, &buf, &ch);
#else
	const zone_t *z = dual_read(sm, r, NULL, &ch);
#endif
	if (z == NULL) {
		return false;
	}
	if (z != &sm->zone) {
		set_zone(sm, r->zone, z);	// the view reports the tuned channel's zone, as it does its position
	}
	set_channel(sm, r->pos, &ch);
#if CONFIG_DUAL_WATCH
	dual_keep_load(sm, i);
#endif
	tune(sm, now_ms);
	sm->dual_at = i;
	sm->view.dual_at = i;
	return true;
}

#if CONFIG_DUAL_WATCH
// Two receivers (board.rx2, hal_rx2.h): the main receiver stays on the selected channel and the second one gets the
// other, so dual watch hears both at once. While the second one is down or refuses the channel, the main receiver
// alternates as on any radio, and the second is tried again after RADIO_RX2_RETRY_MS

// Channel i's settings for the second receiver. False: it can't be read now
static bool rx2_settings(radio_sm_t *sm, uint8_t i, rx2_tune_t *t)
{
	static zone_t buf;		// only the radio task uses it
	const radio_dual_ref_t *r = &sm->dual[i];
	channel_t ch;
	memset(t, 0, sizeof(*t));
	if (r->vfo) {
		if (!VFO_AVAILABLE) {
			return false;
		}
		ch = r->pos == sm->vfo_idx ? sm->vfo_ch : sm->vfo_other.ch;
	} else if (dual_read(sm, r, &buf, &ch) == NULL) {
		return false;
	}
	if (air_mode(ch.mode)) {
		return false;	// the second receiver takes FM and DMR: the main one alternates onto a P25, NXDN or YSF channel
	}
	t->rx_hz = ch.rx_hz;
	t->mode = ch.mode;
	t->bw = ch.bw;
	t->squelch = sm->view.squelch;
	t->rx_tone = ch.rx_tone;
#if CONFIG_DMR
	if (ch.mode == RADIO_MODE_DMR) {
		static listen_list_t list;	// only the radio task uses it
		contact_t c;
		t->color_code = ch.color_code & 0x0Fu;
		t->timeslot = ch.timeslot == 2 ? 2 : 1;
		t->own_id = ch.dmr_id != 0 ? ch.dmr_id : sm->own_id;
		t->talk_group = 9;
		if (r->vfo) {
			bool cur = r->pos == sm->vfo_idx;
			uint32_t id = cur ? sm->vfo_talk_id : sm->vfo_other.talk_id;
			if (id != 0) {
				t->talk_group = (cur ? sm->vfo_talk_private : sm->vfo_other.talk_private) ? 0 : id;
			}
		} else {
			uint16_t talk = codeplug_channel_talk_contact(&ch);
			if (talk != 0 && codeplug_contact(talk, &c)) {
				t->talk_group = c.type == CONTACT_PRIVATE ? 0 : c.id;
			}
			if (ch.listen_list != 0 && codeplug_listen_list(ch.listen_list, &list)) {
				for (uint8_t k = 0; k < list.count && t->group_count < RX2_GROUPS; k++) {
					if (codeplug_contact(list.contacts[k], &c) && c.type != CONTACT_PRIVATE) {
						t->groups[t->group_count++] = c.id;
					}
				}
			}
		}
	}
#endif
	return true;
}

static void rx2_publish(radio_sm_t *sm)
{
	if (sm->view.rx2 != sm->rx2_on) {
		sm->view.rx2 = sm->rx2_on;
		changed(sm);
	}
}

static void rx2_release(radio_sm_t *sm)
{
	if (sm->rx2_on) {
		sm->rx2_on = false;
		board.rx2->stop();
		outputs(sm);
		rx2_publish(sm);
	}
}

// Give the second receiver the channel not selected, and the main receiver the selected one. False: it can't now
static bool rx2_engage(radio_sm_t *sm, uint32_t now_ms)
{
	rx2_tune_t t;
	sm->rx2_try_ms = sm->rx2_refresh_ms = now_ms;
	if (board.rx2 == NULL || !rx2_settings(sm, (uint8_t)!sm->dual_sel, &t) || !board.rx2->tune(&t)) {
		rx2_release(sm);
		return false;
	}
	if (!dual_here(sm, sm->dual_sel)) {
		if (!dual_tune(sm, sm->dual_sel, now_ms)) {
			rx2_release(sm);
			return false;
		}
		scan_tuned(&sm->scan, now_ms);
	}
	sm->dual_at = sm->dual_sel;
	sm->view.dual_at = sm->dual_sel;
	sm->rx2_on = true;
	sm->rx2_look = false;
	sm->rx2_relook = true;
	rx2_publish(sm);
	return true;
}

// The selected channel has a signal, a call or its reply window, or the monitor is on: it keeps the main receiver
static bool dual_sel_busy(const radio_sm_t *sm)
{
	if (sm->view.monitor || sm->view.state == RS_RX) {
		return true;
	}
#if CONFIG_DMR
	if (sm->view.ch.mode == RADIO_MODE_DMR &&
	    (sm->view.dmr.state == RDMR_RX || sm->view.dmr.reply_active)) {
		return true;
	}
#endif
	return false;
}

// The second receiver only senses its channel (rx2_status_t.sense: DMR with one decoder). On a carrier there while
// the selected channel is quiet, the main receiver goes to decode it: a look, which the scan runs as on one receiver
// (a hold on the call, the wait after it), and its step brings the main receiver back. A look that found no call for
// us isn't repeated until the carrier drops, or for RADIO_RX2_RELOOK_MS; after one that played a call the next goes
// at once (a repeater's hang keeps the carrier up for the reply). True: the main receiver is on the selected channel
// (nothing for the scan to do)
static bool rx2_sense(radio_sm_t *sm, const rx2_status_t *st, uint32_t now_ms)
{
	if (!dual_here(sm, sm->dual_sel)) {
		if (sm->rx2_look) {
#if CONFIG_DMR
			sm->rx2_look_call = sm->rx2_look_call || sm->view.dmr.state == RDMR_RX;
#endif
			return false;
		}
		if (dual_tune(sm, sm->dual_sel, now_ms)) {
			scan_tuned(&sm->scan, now_ms);
		}
		return true;
	}
	if (sm->rx2_look) {
		sm->rx2_look = false;
		sm->rx2_look_ms = now_ms;
		sm->rx2_relook = sm->rx2_look_call;
	}
	if (!st->active) {
		sm->rx2_relook = true;
		return true;
	}
	if (dual_sel_busy(sm) || (!sm->rx2_relook && now_ms - sm->rx2_look_ms < RADIO_RX2_RELOOK_MS)) {
		return true;
	}
	if (dual_tune(sm, (uint8_t)!sm->dual_sel, now_ms)) {
		scan_tuned(&sm->scan, now_ms);
		sm->rx2_look = true;
		sm->rx2_look_call = false;
	}
	return true;	// this poll's readings are from before the retune
}

// Every poll in dual watch on a radio with a second receiver. True: it has the other channel (nothing to alternate)
static bool rx2_service(radio_sm_t *sm, uint32_t now_ms)
{
	rx2_status_t st;
	board.rx2->status(&st);
	if (!sm->rx2_on) {
		if (st.up && now_ms - sm->rx2_try_ms >= RADIO_RX2_RETRY_MS) {
			return rx2_engage(sm, now_ms);
		}
		return false;
	}
	if (!st.up || (!st.tuned && now_ms - sm->rx2_try_ms >= RADIO_RX2_TUNE_MS)) {
		rx2_release(sm);	// gone, or it won't take the channel: alternate until it's back
		sm->rx2_try_ms = now_ms;
		return false;
	}
	if (st.tuned) {
		sm->rx2_try_ms = now_ms;	// the deadline runs from the last time it was on its settings
	}
	if (now_ms - sm->rx2_refresh_ms >= RADIO_RX2_REFRESH_MS) {
		rx2_tune_t t;
		sm->rx2_refresh_ms = now_ms;
		if (rx2_settings(sm, (uint8_t)!sm->dual_sel, &t)) {
			board.rx2->tune(&t);	// a codeplug edit or a squelch change; the same settings again send nothing
		}
	}
	if (st.sense) {
		return rx2_sense(sm, &st, now_ms);
	}
	if (!dual_here(sm, sm->dual_sel) && dual_tune(sm, sm->dual_sel, now_ms)) {
		scan_tuned(&sm->scan, now_ms);
	}
	return true;
}
#else
static void rx2_release(radio_sm_t *sm) { (void)sm; }
#endif

static void scan_publish(radio_sm_t *sm)
{
	const scan_t *sc = &sm->scan;
	// The empty stops' times (scan_timed): published with the next change, a retune has one
	for (uint8_t k = 0; k < SCAN_T_KINDS; k++) {
		const scan_time_t *t = &sc->times[k];
		radio_scan_time_t *v = &sm->view.scan_t[k];
		v->n = (uint16_t)(t->n > 0xFFFFu ? 0xFFFFu : t->n);
		v->tune_us = t->n != 0 ? t->tune_us_sum / t->n : 0;
		v->tune_max_us = t->tune_us_max;
		v->stop_ms = (uint16_t)(t->n != 0 ? t->stop_ms_sum / t->n : 0);
		v->stop_max_ms = (uint16_t)(t->stop_ms_max > 0xFFFFu ? 0xFFFFu : t->stop_ms_max);
	}
	sm->view.scan_quiet = (uint16_t)(sc->quiet_exits > 0xFFFFu ? 0xFFFFu : sc->quiet_exits);
	sm->view.scan_prio_pos = sc->watch && sc->kind == SCAN_ZONE ? sc->priority_pos : 0xFFFFu;
	sm->view.scan_peeks = (uint16_t)(sc->peeks > 0xFFFFu ? 0xFFFFu : sc->peeks);
	if (sm->view.scan != sc->kind || sm->view.scan_phase != sc->phase || sm->view.scan_skipped != sc->skipped) {
		sm->view.scan = sc->kind;
		sm->view.scan_phase = sc->phase;
		sm->view.scan_skipped = sc->skipped;
		sm->view.scan_probes = (uint16_t)sc->probes;	// with the phase changes, not a change of their own
		sm->view.scan_synced = (uint16_t)sc->stats_synced;
		changed(sm);
	}
}

// Keep caller data with the confirmed hold. Retuning can discard the current call before the UI sees it.
static void scan_heard(radio_sm_t *sm, bool continuing)
{
	radio_view_t *v = &sm->view;
	const char *caller = "";
	uint32_t id = 0;
	switch (v->ch.mode) {
#if CONFIG_DMR
	case RADIO_MODE_DMR:
		id = v->dmr.call.src;
		caller = v->dmr.call.src_name;
		break;
#endif
#if CONFIG_P25
	case RADIO_MODE_P25: id = v->p25.src; break;
#endif
#if CONFIG_NXDN
	case RADIO_MODE_NXDN: id = v->nxdn.src; break;
#endif
#if CONFIG_YSF
	case RADIO_MODE_YSF: caller = v->ysf.src; break;
#endif
#if CONFIG_M17
	case RADIO_MODE_M17: caller = v->m17.src; break;
#endif
	default: break;
	}
	if (!continuing || v->scan_heard.number != v->channel_number || v->scan_heard.pos != v->zone_pos) {
		v->scan_heard.number = v->channel_number;
		v->scan_heard.pos = v->zone_pos;
		v->scan_heard.mode = v->ch.mode;
		memcpy(v->scan_heard.channel, v->ch.name, sizeof v->scan_heard.channel);
	} else if ((id == 0 && *caller == '\0') ||
		   (id == v->scan_heard.caller_id && strcmp(caller, v->scan_heard.caller) == 0)) {
		return;
	}
	v->scan_heard.caller_id = id;
	memcpy(v->scan_heard.caller, caller, strlen(caller) + 1);	// the protocol IDs and names fit
	changed(sm);
}

// End the scan: stay where it is, or (cancel) go back to where it started
static void scan_stop(radio_sm_t *sm, bool cancel, uint32_t now_ms)
{
	scan_t *sc = &sm->scan;
	if (!scan_on(sc)) {
		return;
	}
	uint8_t kind = sc->kind;
	if (kind == SCAN_DUAL) {
		rx2_release(sm);
		dual_busy_set(sm, 0);
	}
#if CONFIG_DMR
	bool hear_all = hear_all_on(sm);	// never in dual watch (hear_all_on)
#endif
	scan_end(sc);
	if (cancel) {
		if (kind == SCAN_DUAL) {
			if (!dual_here(sm, sm->dual_sel)) {
				dual_tune(sm, sm->dual_sel, now_ms);	// dual watch: back on the selected channel
			}
		} else if (kind == SCAN_VFO) {
			bool changed_rx = sm->view.ch.rx_hz != sc->origin_hz;
			if (changed_rx || sm->view.ch.tx_hz != sc->origin_tx_hz) {
				// A stop can drop the split at a band edge, so restore the pair even after RX wraps.
				sm->vfo_ch.rx_hz = sm->view.ch.rx_hz = sc->origin_hz;
				sm->vfo_ch.tx_hz = sm->view.ch.tx_hz = sc->origin_tx_hz;
				if (changed_rx) {
					tune(sm, now_ms);
#if CONFIG_DMR
				} else if (sm->view.ch.mode == RADIO_MODE_DMR) {
					// A split changes repeater/direct operation without retuning the receiver.
					dmr_reconfigure_sfr(sm);
#endif
				}
			}
		} else if (sm->view.zone_pos != sc->origin_pos) {
			channel_t ch;
			if (channel_read(sm->zone.channels[sc->origin_pos], &ch)) {
				set_channel(sm, sc->origin_pos, &ch);
				tune(sm, now_ms);
			}
		}
	}
#if CONFIG_DMR
	// A scan with digital monitor leaves it on, latched on the channel it ends on (the stack still hears all)
	sm->scan_hear_all = false;
	if (hear_all && radio_dmon_mode(&sm->view.ch)) {
		set_hear_all_latch(sm, true);
	}
#endif
	scan_publish(sm);
}

#define SCAN_NO_POS	0xFFFFu

// Tune zone position pos as a scan stop, outside the sweep's order (the sweep goes on from where it was)
static bool scan_tune_pos(radio_sm_t *sm, uint16_t pos, uint32_t now_ms)
{
	uint8_t was = sm->view.ch.mode;
	uint32_t t0 = hal_micros();
	channel_t ch;
	if (pos >= sm->zone.count || !channel_read(sm->zone.channels[pos], &ch)) {
		return false;
	}
	set_channel(sm, pos, &ch);
	tune(sm, now_ms);
	scan_tuned(&sm->scan, now_ms);
	scan_timed(&sm->scan, sm->view.ch.mode == was ? SCAN_T_SAME : SCAN_T_CHANGE, hal_micros() - t0);
	return true;
}

// The first scannable digital channel (DMR, P25, NXDN, YSF) of the zone from position from on, on the receive frequency of
// the FM stop at position fm, -1 if none
static int scan_twin_pos(const radio_sm_t *sm, uint16_t fm, uint16_t from)
{
	for (uint16_t pos = from; pos < sm->zone.count; pos++) {
		channel_t ch;
		if (pos == fm || scan_pos_skipped(&sm->scan, pos) || !channel_read(sm->zone.channels[pos], &ch) ||
		    ch.scan_skip || ch.rx_hz != sm->view.ch.rx_hz || !scan_listens(&ch, sm->zone.channels[pos])) {
			continue;
		}
		if ((CONFIG_DMR && ch.mode == RADIO_MODE_DMR) || air_mode(ch.mode)) {
			return pos;
		}
	}
	return -1;
}

// An FM channel and a digital one on the same frequency (a mixed zone): a digital signal opens the FM squelch, and a
// scan that held the FM stop would sit through the call there, never reaching the channel that plays it. So before an
// FM stop holds, the scan checks the zone's digital channels of that frequency in turn (DMR, P25, NXDN and YSF may share
// it), each as a stop with the usual probe: a call there holds it, and a stop that heard its mode's signal (a call not
// for us included) goes on with the sweep. When none heard its mode it was an FM signal: the scan goes back to the FM
// stop, which holds this time. True when it retuned (poll's action is spent). heard: this stop heard its own digital
// mode
static bool scan_mixed(radio_sm_t *sm, uint8_t was, scan_act_t act, bool heard, uint32_t now_ms)
{
	scan_t *sc = &sm->scan;
	if (sc->kind != SCAN_ZONE) {
		return false;
	}
	if (sm->scan_twin_fm != SCAN_NO_POS) {
		// On the digital channel for the check: a hold or the probe stays here; scan_step clears the check
		sm->scan_twin_digital |= heard;
		if (act != SCAN_ACT_NEXT || sm->scan_twin_digital) {
			return false;
		}
		uint16_t fm = sm->scan_twin_fm;
		int next = scan_twin_pos(sm, fm, (uint16_t)(sm->view.zone_pos + 1u));
		if (next >= 0 && scan_tune_pos(sm, (uint16_t)next, now_ms)) {
			return true;	// the frequency's next digital channel
		}
		sm->scan_twin_fm = SCAN_NO_POS;
		if (!scan_tune_pos(sm, fm, now_ms)) {
			return false;
		}
		sm->scan_fm_heard = fm;
		return true;
	}
	bool holds = sc->phase == SCAN_PH_HOLD && was != SCAN_PH_HOLD && was != SCAN_PH_RESUME;
	if (!holds || sm->view.ch.mode != RADIO_MODE_FM || sm->view.zone_pos == sm->scan_fm_heard) {
		return false;
	}
	int twin = scan_twin_pos(sm, sm->view.zone_pos, 0);
	uint16_t fm = sm->view.zone_pos;
	if (twin < 0 || !scan_tune_pos(sm, (uint16_t)twin, now_ms)) {
		return false;
	}
	sc->holds--;		// not a hold after all
	sm->scan_twin_fm = fm;
	sm->scan_twin_digital = false;
	return true;
}

// A VFO scan's next stop after hz, 0 when there is none. A VFO in a digital mode skips the listen bands (AM air band,
// broadcast FM): tuning there turns the VFO to FM for good (tune), so the scan would go on, and end, in FM
static uint32_t scan_vfo_next(const radio_sm_t *sm, uint32_t hz)
{
	const scan_t *sc = &sm->scan;
	uint32_t step = sm->view.vfo_step_hz;
	if (step == 0 || sc->hi_hz < sc->lo_hz) {
		return 0;
	}
	bool digital = sm->view.ch.mode != RADIO_MODE_FM;
	uint32_t n = (sc->hi_hz - sc->lo_hz) / step + 1;
	for (uint32_t i = 0; i < n; i++) {
		hz = scan_next_hz(sc, hz, step);
		if (hz == 0 || !digital || !radio_listen_band(hz)) {
			return hz;
		}
	}
	return 0;
}

// Move to the next stop. False (and the scan ends) when there is none
static bool scan_step(radio_sm_t *sm, uint32_t now_ms)
{
#if CONFIG_MDC1200
	if (sm->mdc_phase != 0) {
		return false;	// the ID first: the board sends one or the other
	}
#endif
	scan_t *sc = &sm->scan;
	// A stop's cost: finding and reading the next channel, and the retune (scan_timed)
	uint8_t was = sm->view.ch.mode;
	uint32_t t0 = hal_micros();
#if CONFIG_ZONE_PRIORITY
	bool back = false;	// a peek ends: back to the held channel
#endif
	sm->scan_twin_fm = sm->scan_fm_heard = SCAN_NO_POS;	// a mixed frequency's check ends with its stop (scan_mixed)
	// scan_reply_leave: a zone or VFO scan moving on from a stop leaves the call heard there, so its DMR reply window
	// ends, as it does with a channel change. The stack ends it only on a new color code, timeslot or talk target,
	// not a new frequency, so a later stop with the same settings would hear the left call's talkgroup and hold for
	// the whole resume delay (RadioFoundry #1515). Kept where the radio stays: dual watch (the window holds its
	// selected channel), a failed step (scan_stop leaves the radio where it is) and the zone-priority look's return
	// to the held stop (its call may have ended during the look, and its answer belongs to it)
	if (sc->kind == SCAN_DUAL) {
		if (!dual_tune(sm, (uint8_t)!sm->dual_at, now_ms)) {
			scan_stop(sm, false, now_ms);
			return false;
		}
		dual_busy_set(sm, (uint8_t)(sm->view.dual_busy & ~(1u << sm->dual_at)));	// the watch hears it itself now
	} else if (sc->kind == SCAN_VFO) {
		uint32_t hz = scan_vfo_next(sm, sm->view.ch.rx_hz);
		if (hz == 0 || !board_in_band(hz, false)) {
			scan_stop(sm, false, now_ms);
			return false;
		}
#if CONFIG_DMR
		dmr_call_reply_cancel();	// leaving the stop (scan_reply_leave)
#endif
		vfo_set_hz(sm, hz);
		tune(sm, now_ms);
	} else {
		// A peek at the priority channel ends here: back to the held channel, unless it was left out meanwhile
		int pos = -1;
#if CONFIG_ZONE_PRIORITY
		uint16_t from = sc->peek_from;
		sc->peek_from = SCAN_NO_PEEK;
		if (from != SCAN_NO_PEEK && from < sm->zone.count && !scan_pos_skipped(sc, from) && scan_usable(from, sm)) {
			pos = from;
			back = true;
		}
#endif
		if (pos < 0) {
			pos = scan_next_pos(sc, sm->zone.count, scan_usable, sm);
		}
		channel_t ch;
		if (pos < 0 || !channel_read(sm->zone.channels[pos], &ch)) {
			scan_stop(sm, false, now_ms);
			return false;
		}
#if CONFIG_DMR
#if CONFIG_ZONE_PRIORITY
		if (!back)
#endif
		{
			dmr_call_reply_cancel();	// leaving the stop (scan_reply_leave)
		}
#endif
		set_channel(sm, (uint16_t)pos, &ch);
		tune(sm, now_ms);
	}
	scan_tuned(sc, now_ms);
#if CONFIG_ZONE_PRIORITY
	if (back) {
		scan_peek_back(sc);
	}
#endif
	if (sc->kind != SCAN_DUAL) {
		scan_timed(sc, sm->view.ch.mode == was ? SCAN_T_SAME : SCAN_T_CHANGE, hal_micros() - t0);
	}
	scan_publish(sm);
	return true;
}

_Static_assert(RADIO_SCAN_DWELL_MS >= SCAN_SETTLE_MS, "a stop's dwell covers its settle");
_Static_assert(RADIO_DUAL_DWELL_MS >= SCAN_SETTLE_MS, "a stop's dwell covers its settle");

static void scan_config(const radio_sm_t *sm, uint8_t kind, scan_cfg_t *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->settle_ms = kind == SCAN_ZONE ? RADIO_SCAN_ZONE_SETTLE_MS : SCAN_SETTLE_MS;
	// The board's dwell (radio_sm.h), not the stored setting: a board's measured value reaches a radio whose
	// settings were saved before it (set.scan_dwell_ms stays for the layout and the debug link view only). Dual
	// watch keeps its own: its looks during the wait and its time back on the selected channel weren't measured
	cfg->dwell_ms = kind == SCAN_DUAL ? RADIO_DUAL_DWELL_MS : RADIO_SCAN_DWELL_MS;
	cfg->hold_ms = (uint16_t)(sm->set.scan_hold_s * 1000u);
	cfg->delay_ms = sm->set.scan_delay_ms;
	cfg->resume = sm->set.scan_resume;
	cfg->priority = sm->set.scan_priority;
	if (kind == SCAN_DUAL) {
		// A signal holds dual watch for as long as it lasts: it neither ends the watch (stop) nor leaves a call
		// after the hold (time). It waits its own delay after the signal
		cfg->resume = SCAN_RESUME_CARRIER;
		cfg->delay_ms = sm->set.dual_delay_ms;
	}
}

static void scan_start(radio_sm_t *sm, uint8_t kind, uint32_t lo_hz, uint32_t hi_hz, int8_t direction, uint32_t now_ms)
{
	scan_t *sc = &sm->scan;
	// No scan in All channels (ui.md): its channels are every channel, so no zone scan or dual watch starts there,
	// however asked (the UI, a side key, the debug link, a scan resumed at power on). The VFO's band scan still runs
	if (kind != SCAN_VFO && !sm->view.vfo && sm->view.zone_index == CODEPLUG_ZONE_ALL) {
		return;
	}
	if (scan_on(sc)) {
		scan_stop(sm, false, now_ms);
	}
	if (kind == SCAN_VFO) {
		if (!sm->view.vfo) {
			return;
		}
		const channel_t *origin = &sm->view.ch;
		uint32_t origin_rx = origin->rx_hz;
#if CONFIG_SATELLITE_TLE
		bool tracking = sm->satellite_session && satellite_same_channel(sm);
		if (tracking) {
			if (satellite_tx_active(sm)) {
				return;
			}
			origin = &sm->vfo_ch;
			origin_rx = sm->satellite_restore_rx_hz;
		}
#endif
		if (lo_hz == 0 && hi_hz == 0) {
			// The band the VFO is in
			for (uint8_t i = 0; i < board_band_count(); i++) {
				if (origin_rx >= board.bands[i].lo_hz && origin_rx <= board.bands[i].hi_hz) {
					lo_hz = board.bands[i].lo_hz;
					hi_hz = board.bands[i].hi_hz;
				}
			}
		}
		// Both ends in one band, and room for two stops
		bool same_band = false;
		for (uint8_t i = 0; i < board_band_count(); i++) {
			const band_t *b = &board.bands[i];
			if (lo_hz >= b->lo_hz && hi_hz <= b->hi_hz) {
				same_band = true;
			}
		}
		if (!same_band || hi_hz < lo_hz + sm->view.vfo_step_hz || !scan_listens(origin, 0)) {
			return;
		}
#if CONFIG_SATELLITE_TLE
		if (tracking) {
			// A VFO scan replaces tracking. Restore the saved channel before recording its start.
			sm->satellite_dual_paused = false;
			radio_sm_satellite_update(sm, false, 0, 0, 0, 0, 0, false, 0, 0, 0, 0, now_ms);
		}
#endif
	} else if (sm->view.vfo || !sm->have_channels) {
		return;
	}
	scan_cfg_t cfg;
	scan_config(sm, kind, &cfg);
#if CONFIG_DMR
	// Digital monitor on here (latched on this channel, not one left behind): on at every stop (#595)
	sm->scan_hear_all = sm->hear_all_latch && sm->latch_ch == sm->view.channel_number &&
			    sm->latch_vfo == sm->view.vfo;
#endif
	sm->scan_twin_fm = sm->scan_fm_heard = SCAN_NO_POS;
	sc->origin_vfo = sm->view.vfo;
	sc->origin_pos = sm->view.zone_pos;
	sc->origin_hz = sm->view.ch.rx_hz;
	sc->origin_tx_hz = sm->view.ch.tx_hz;
	sc->lo_hz = lo_hz;
	sc->hi_hz = hi_hz;
	memset(&sm->view.scan_heard, 0, sizeof sm->view.scan_heard);
	scan_begin(sc, kind, &cfg, now_ms);
	sc->direction = direction < 0 ? -1 : 1;
	// The zone's priority channel (zone_t.priority), if it can be scanned: priority revisits go there whatever the
	// Priority setting, and a hold elsewhere looks at it every SCAN_PEEK_MS. Started on it: the others come first
#if CONFIG_ZONE_PRIORITY
	for (uint16_t i = 0; kind == SCAN_ZONE && sm->zone.priority != 0 && sm->zone.count > 1 && i < sm->zone.count; i++) {
		if (sm->zone.channels[i] == sm->zone.priority && scan_usable(i, sm)) {
			scan_watch(sc, i);
			if (i == sm->view.zone_pos) {
				sc->since_priority = 0;
			}
			break;
		}
	}
#endif
	if (kind != SCAN_VFO) {
		// Nothing to scan when no other channel qualifies
		scan_t probe = *sc;
		int next = scan_next_pos(&probe, sm->zone.count, scan_usable, sm);
		if (next < 0 || next == sm->view.zone_pos) {
			scan_end(sc);
			return;
		}
	}
	activity(sm, now_ms);
	scan_step(sm, now_ms);
}

// Dual watch on ref[0] and ref[1], ref[sel] selected. Asked again with the same pair: only the selection changes. A
// new pair keeps the receiver where it is (a call it holds too) if that channel is still one of the two, else it
// starts on the selected one
static void dual_start(radio_sm_t *sm, const radio_dual_ref_t ref[2], uint8_t sel, uint32_t now_ms)
{
	scan_t *sc = &sm->scan;
	if (sel > 1 || dual_same(&ref[0], &ref[1]) || !dual_ok(sm, &ref[0]) || !dual_ok(sm, &ref[1])) {
		return;
	}
	bool running = dual_running(sm);
	if (scan_on(sc) && !running) {
		scan_stop(sm, false, now_ms);
	}
#if CONFIG_DUAL_WATCH
	for (uint8_t i = 0; i < 2; i++) {
		if (!dual_same(&sm->dual[i], &ref[i])) {
			sm->dual_keep[i].valid = false;	// another channel: its changes for now went with the old one
			dual_busy_set(sm, (uint8_t)(sm->view.dual_busy & ~(1u << i)));
		}
	}
#endif
	sm->dual[0] = ref[0];
	sm->dual[1] = ref[1];
	sm->dual_sel = sel;
	sm->view.dual_sel = sel;
	bool here = false;
	for (uint8_t i = 0; i < 2; i++) {
		if (dual_here(sm, i)) {
			sm->dual_at = i;
			sm->view.dual_at = i;
			here = true;
		}
	}
	if (running && here) {
#if CONFIG_DUAL_WATCH
		if (board.rx2 != NULL) {
			rx2_engage(sm, now_ms);	// the selection may have changed: the receivers swap channels
			scan_publish(sm);
		}
#endif
		return;
	}
	if (!running) {
		scan_cfg_t cfg;
		scan_config(sm, SCAN_DUAL, &cfg);
		scan_begin(sc, SCAN_DUAL, &cfg, now_ms);
		activity(sm, now_ms);
	}
#if CONFIG_DUAL_WATCH
	if (board.rx2 != NULL && rx2_engage(sm, now_ms)) {
		scan_publish(sm);
		return;
	}
#endif
	if (!here) {
		if (!dual_tune(sm, sel, now_ms)) {
			scan_end(sc);
			scan_publish(sm);
			return;
		}
		scan_tuned(sc, now_ms);
	}
	scan_publish(sm);
}

#if CONFIG_DUAL_WATCH
// PTT in dual watch: on the selected channel (tuned first if the receiver is on the other), and the watch goes on
// after the transmission (scan_talked every poll while it lasts)
static void dual_talk(radio_sm_t *sm, uint32_t now_ms)
{
	sm->dual_peek = false;
	if (!dual_here(sm, sm->dual_sel) && !dual_tune(sm, sm->dual_sel, now_ms)) {
		scan_stop(sm, false, now_ms);
		return;
	}
	scan_talked(&sm->scan, now_ms);
	scan_publish(sm);
}

// A request for the selected channel (the monitor, a change for now, a talk target) while the receiver is on the
// other: it tunes the selected one first, as PTT does, and the watch goes on from there. Monitor held pauses it there
// (scan_service)
static void dual_to_selected(radio_sm_t *sm, uint32_t now_ms)
{
	sm->dual_peek = false;
	if (dual_here(sm, sm->dual_sel)) {
		return;
	}
	if (!dual_tune(sm, sm->dual_sel, now_ms)) {
		scan_stop(sm, false, now_ms);
		return;
	}
	scan_tuned(&sm->scan, now_ms);
	scan_publish(sm);
}

static radio_dual_ref_t dual_ref(uint32_t a)
{
	radio_dual_ref_t r = { false, 0, 0 };
	if ((a & RADIO_DUAL_VFO) != 0) {
		r.vfo = true;
		r.pos = (uint16_t)(a & 1u);
	} else {
		r.zone = (uint16_t)((a >> 16) & 0x3FFFu);
		r.pos = (uint16_t)a;
	}
	return r;
}

static void dual_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
	uint32_t a = (uint32_t)req->arg, b = req->arg2;
	if (sm->view.state == RS_TX || sm->hotspot || sm->ptt) {
		return;
	}
	if (((a | b) & RADIO_DUAL_SEL) == 0) {
		if (dual_running(sm)) {
			scan_stop(sm, true, now_ms);	// on the selected channel
		}
		sm->dual_keep[0].valid = sm->dual_keep[1].valid = false;	// the user stopped it: the other's go
		return;
	}
	radio_dual_ref_t ref[2] = { dual_ref(a), dual_ref(b) };
	dual_start(sm, ref, (b & RADIO_DUAL_SEL) != 0 ? 1 : 0, now_ms);
}
#endif

#if CONFIG_DMR || CONFIG_AIR
// A DMR, P25, NXDN or YSF carrier by its signal strength at the squelch level (the default level when the squelch is open):
// the board's digital mode, whose noise reading may not follow the signal (gotchas 17.3)
static bool dmr_strength_heard(const radio_sm_t *sm, int16_t rssi_dbm)
{
	uint8_t sq = sm->view.squelch != 0 ? sm->view.squelch : RADIO_SQUELCH_DEFAULT;
	if (sq > RADIO_SQUELCH_MAX) {
		sq = RADIO_SQUELCH_MAX;
	}
	int16_t above = (int16_t)((sq - 1) * RADIO_SQL_DB_PER_STEP), floor_dbm;
	if (scan_floor(&sm->scan, &floor_dbm) && rssi_dbm <= floor_dbm + RADIO_DMR_SQL_L1_FLOOR_DB + above) {
		return false;
	}
	return rssi_dbm > RADIO_DMR_SQL_L1_DBM + above;
}
#endif

#if CONFIG_DUAL_WATCH
// A look's carrier, after the settle: the noise reading, and on a digital channel its strength as well, as at a scan
// stop (scan_service). Some receivers' noise reading stays up on a DMR signal while its strength rises.
// The look doesn't feed scan_level: a signal on the other channel never raises this stop's floor
static bool dual_look_heard(const radio_sm_t *sm, const radio_status_t *st)
{
	if (carrier_heard(sm->view.squelch, st->noise)) {
		return true;
	}
#if CONFIG_DMR || CONFIG_AIR
	bool digital = air_mode(sm->view.ch.mode);
#if CONFIG_DMR
	digital = digital || sm->view.ch.mode == RADIO_MODE_DMR;
#endif
	return digital && dmr_strength_heard(sm, st->rssi_dbm);
#else
	return false;
#endif
}

// Dual watch on one receiver, in the wait after a signal (SCAN_PH_RESUME): the receiver stays for the reply, but after
// each dwell there it looks at the other channel for one. A signal there is shown (view.dual_busy), not played or
// held: the receiver goes back and the wait goes on, and the watch goes there when the wait ends. A hold (a signal,
// the DMR reply window) has no looks. True while a look runs: this poll's readings are the other channel's
static bool dual_wait_service(radio_sm_t *sm, const radio_status_t *st, uint32_t now_ms)
{
	scan_t *sc = &sm->scan;
	uint32_t dwell = sc->cfg.dwell_ms;
	sc->cfg.delay_ms = sm->set.dual_delay_ms;	// a new setting applies at once
	if (sm->dual_peek) {
		uint32_t since = now_ms - sc->tuned_ms;
		if (since >= SCAN_SETTLE_MS && dual_look_heard(sm, st)) {
			sm->dual_peek_heard = true;
		}
		if (since < dwell) {
			return true;
		}
		uint8_t bit = (uint8_t)(1u << sm->dual_at);
		dual_busy_set(sm, sm->dual_peek_heard ? (uint8_t)(sm->view.dual_busy | bit) : (uint8_t)(sm->view.dual_busy & ~bit));
		if (!dual_tune(sm, (uint8_t)!sm->dual_at, now_ms)) {
			scan_stop(sm, false, now_ms);
			return true;
		}
		scan_tuned(sc, now_ms);
		sc->phase = SCAN_PH_RESUME;	// the wait goes on where it was
		sc->phase_ms = sm->dual_wait_ms;
		return true;
	}
	// An FM reply whose squelch opened on the last poll hasn't reached scan_poll yet: it takes the hold there before a
	// look can retune away from it. At squelch 0 it needs a carrier, as scan_service's own test does, so open noise
	// doesn't stop the looks (from lyra XE1POC's fork, CREDITS.md)
	bool fm_reply = sm->view.ch.mode == RADIO_MODE_FM && sm->view.state == RS_RX &&
			(sm->view.squelch != 0 || carrier_heard(sm->view.squelch, st->noise));
	if (sc->phase != SCAN_PH_RESUME || sm->view.monitor || fm_reply || now_ms - sc->tuned_ms < dwell ||
	    now_ms - sc->phase_ms < dwell) {
		return false;
	}
	if (now_ms - sc->phase_ms + 2u * dwell > sc->cfg.delay_ms) {
		return false;	// no time for a look and a dwell back: the wait ends here
	}
	sm->dual_wait_ms = sc->phase_ms;
	uint8_t busy = sm->view.dual_busy;
	if (!dual_tune(sm, (uint8_t)!sm->dual_at, now_ms)) {
		scan_stop(sm, false, now_ms);
		return true;
	}
	scan_tuned(sc, now_ms);
	sc->phase = SCAN_PH_RESUME;
	sc->phase_ms = sm->dual_wait_ms;
	sm->dual_peek = true;
	sm->dual_peek_heard = false;
#if CONFIG_DMR
	dmr_look_mute(sm);	// before the stack's next burst
#endif
	sm->view.dual_busy = busy;	// the mark stays until this look says
	return true;
}
#endif

// The early exit's test, every poll of a zone or VFO scan (radio-features.md 2, early exit): the stop reads clearly empty. Not on
// a mixed zone's check of a digital twin (scan_mixed), which keeps its full listen. heard: a carrier, sync or a
// signal of the stop's mode by the usual tests this poll
static void scan_quiet_service(radio_sm_t *sm, const radio_status_t *st, uint32_t now_ms, bool digital, bool heard)
{
	scan_t *sc = &sm->scan;
	bool on = sc->kind == SCAN_ZONE || sc->kind == SCAN_VFO;
	if (sc->kind == SCAN_ZONE && sm->scan_twin_fm != SCAN_NO_POS) {
		on = false;
	}
	if (!on) {
		sc->cfg.quiet_polls = 0;
	} else if (sc->kind != SCAN_ZONE) {
		sc->cfg.quiet_polls = digital ? RADIO_SCAN_QUIET_DIGITAL_POLLS : RADIO_SCAN_QUIET_FM_POLLS;
	} else if (sm->view.ch.mode == RADIO_MODE_DMR) {
		sc->cfg.quiet_polls = sc->early > 0 ? RADIO_SCAN_ZONE_DMR_QUIET_POLLS : RADIO_SCAN_QUIET_DIGITAL_POLLS;
	} else {
		sc->cfg.quiet_polls = RADIO_SCAN_ZONE_QUIET_POLLS;
	}
	if (!on) {
		return;
	}
	bool quiet = !heard;
	if (quiet && digital) {
		// The strength near the floor of enough stops: an uncalibrated reading (gotchas 17.4) is judged against
		// itself, and a floor learned on a busy band still needs the usual tests' no as well
		int16_t floor_dbm;
		quiet = scan_floor_stops(sc) >= SCAN_QUIET_FLOOR_STOPS && scan_floor(sc, &floor_dbm) &&
			st->rssi_dbm <= floor_dbm + RADIO_SCAN_QUIET_FLOOR_DB;
	} else if (quiet) {
		uint8_t sq = sm->view.squelch != 0 ? sm->view.squelch : RADIO_SQUELCH_DEFAULT;
		// pending: a strong stop whose chip has not given its carrier verdict yet keeps the full dwell
		quiet = !st->pending && (int)st->noise >= (int)radio_squelch_open_below(sq) + RADIO_SCAN_QUIET_NOISE_DB;
	}
	scan_quiet(sc, now_ms, quiet);
}

#if CONFIG_SCAN && CONFIG_DMR
// A zone scan's DMR stop: one extra reading on the modem tick between the retune and the first poll
// (RADIO_SCAN_ZONE_DMR_QUIET_POLLS). Quiet by the polls' own test: no carrier by the noise or the strength, and the
// strength near the floor. It never opens the squelch, starts a probe or joins the floor: it only lets the stop leave
// at its second quiet poll instead of the third
static void scan_early_service(radio_sm_t *sm, uint32_t now_ms)
{
	scan_t *sc = &sm->scan;
	uint32_t age = now_ms - sc->tuned_ms;
	if (sc->kind != SCAN_ZONE || sc->phase != SCAN_PH_LISTEN || sc->early != 0 || sm->view.monitor ||
	    sm->view.ch.mode != RADIO_MODE_DMR || sm->scan_twin_fm != SCAN_NO_POS ||
	    age < RADIO_SCAN_ZONE_EARLY_MIN_MS || age > RADIO_SCAN_ZONE_EARLY_MAX_MS) {
		return;
	}
	radio_status_t st = { 0 };	// pending and carrier stay false unless the board sets them
	board.radio->status(&st);
	int16_t floor_dbm;
	bool quiet = !carrier_heard(sm->view.squelch, st.noise) && !dmr_strength_heard(sm, st.rssi_dbm) &&
		     scan_floor_stops(sc) >= SCAN_QUIET_FLOOR_STOPS && scan_floor(sc, &floor_dbm) &&
		     st.rssi_dbm <= floor_dbm + RADIO_SCAN_QUIET_FLOOR_DB;
	scan_early(sc, quiet);
}
#endif

// Every poll while scanning: pause on the monitor, what the receiver hears, move on
static void scan_service(radio_sm_t *sm, const radio_status_t *st, uint32_t now_ms)
{
	scan_t *sc = &sm->scan;
#if CONFIG_DUAL_WATCH
	if (sc->kind == SCAN_DUAL && board.rx2 != NULL && rx2_service(sm, now_ms)) {
		scan_publish(sm);
		return;
	}
	// The second receiver only senses its channel and the main one looks there: no looks back from the look
	if (sc->kind == SCAN_DUAL && !sm->rx2_on && dual_wait_service(sm, st, now_ms)) {
		scan_publish(sm);
		return;
	}
#endif
	scan_pause(sc, sm->view.monitor, now_ms);
	bool dmr = sm->view.ch.mode == RADIO_MODE_DMR;
	bool air = air_mode(sm->view.ch.mode);
	bool carrier = carrier_heard(sm->view.squelch, st->noise);
	bool active, sync = false, digital = false;	// digital: the stop's own digital mode heard (scan_mixed)
#if CONFIG_DMR
	if (dmr) {
		active = sm->view.dmr.state == RDMR_RX;
		// Some receivers' noise reading stays put on a DMR signal while its strength rises: either one is a
		// carrier, the strength once the settle has passed (a reading just after the retune is the last stop's)
		// The strength scale also sits above the floor read on the stops before: some receivers' strength
		// reading isn't calibrated, and reads far up the scale on an empty channel (gotchas 17.4)
		scan_level(sc, now_ms, st->rssi_dbm);
		carrier = carrier || (now_ms - sc->tuned_ms >= sc->cfg.settle_ms && dmr_strength_heard(sm, st->rssi_dbm));
		// Sync: bursts with the channel's color code since this stop's settle, a call or a late entry still
		// waiting for its LC. A call known not to be for us (another group, a private call) holds nothing
		uint32_t heard_ms;
		sync = dmr_call_last_activity(&heard_ms) && (int32_t)(heard_ms - sc->tuned_ms) >= (int32_t)sc->cfg.settle_ms &&
		       now_ms - heard_ms <= RADIO_SCAN_DMR_SYNC_AGE_MS;
		digital = sync || active || sm->view.dmr.state == RDMR_RX_OTHER;
		if (sm->view.dmr.state == RDMR_RX_OTHER) {
			carrier = sync = false;
		}
#if CONFIG_DUAL_WATCH
		// Dual watch: the reply window holds the selected channel (PTT talks there)
		active = active || (dual_running(sm) && sm->dual_at == sm->dual_sel && sm->view.dmr.reply_active);
#endif
	} else
#endif
#if CONFIG_AIR
	if (air) {
		// P25, NXDN, YSF: a carrier by either reading, as on DMR. Sync: a call of the channel's NAC, RAN or DG-ID whose
		// squelch isn't decided yet (a late entry before its talk group or group is read). Active: a call that
		// plays. A call decided against (another talk group, encrypted) holds nothing
		uint8_t h = air_heard(sm);
		scan_level(sc, now_ms, st->rssi_dbm);
		carrier = carrier || (now_ms - sc->tuned_ms >= sc->cfg.settle_ms && dmr_strength_heard(sm, st->rssi_dbm));
		active = h == AIR_HEARD_PLAYED;
		sync = h == AIR_HEARD_PENDING;
		digital = h != AIR_HEARD_NONE;
		if (h == AIR_HEARD_OTHER) {
			carrier = false;
		}
	} else
#endif
	{
		active = sm->view.state == RS_RX && (sm->view.squelch != 0 || carrier);
	}
	bool fm_tone = tone_needed(sm);
	sc->cfg.probe_ms = dmr ? RADIO_SCAN_DMR_PROBE_MS : air ? RADIO_SCAN_AIR_PROBE_MS :
			   fm_tone ? RADIO_SCAN_FM_PROBE_MS : 0;
	uint16_t ctcss_min = board.radio->scan_ctcss_min_ms > RADIO_SCAN_CTCSS_MIN_MS ? board.radio->scan_ctcss_min_ms :
			     RADIO_SCAN_CTCSS_MIN_MS;
	if (fm_tone && sm->view.ch.rx_tone.type == TONE_CTCSS && ctcss_min > sc->cfg.dwell_ms + sc->cfg.probe_ms) {
		sc->cfg.probe_ms = ctcss_min - sc->cfg.dwell_ms;
	}
	sc->cfg.sync_ms = dmr ? RADIO_SCAN_DMR_SYNC_MS : air ? RADIO_SCAN_AIR_SYNC_MS : 0;
	sc->cfg.carrier_hold_ms = dmr || air ? RADIO_SCAN_DMR_CARRIER_MS : 0;
	// Held on another channel of a zone with a priority channel: a quick look at it every SCAN_PEEK_MS. A quiet one
	// comes back here (scan_step), a call there holds it (docs/spec/radio-features.md 2)
#if CONFIG_ZONE_PRIORITY
	if (active && scan_peek_due(sc, sm->view.zone_pos, now_ms) && scan_usable(sc->priority_pos, sm)) {
		scan_heard(sm, true);
		scan_peek_begin(sc, sm->view.zone_pos);
		sm->scan_twin_fm = sm->scan_fm_heard = SCAN_NO_POS;
		if (!scan_tune_pos(sm, sc->priority_pos, now_ms)) {
			sc->peek_from = SCAN_NO_PEEK;
		}
		scan_publish(sm);
		return;
	}
#endif
	scan_quiet_service(sm, st, now_ms, dmr || air, carrier || sync || digital || active);
	uint8_t was = sc->phase;
	scan_act_t act = scan_poll(sc, now_ms, active, carrier, sync);
	if (scan_mixed(sm, was, act, digital, now_ms)) {
		scan_publish(sm);
		return;
	}
	if (sc->kind == SCAN_ZONE && sc->phase == SCAN_PH_HOLD && active) {
		scan_heard(sm, was == SCAN_PH_HOLD || (was == SCAN_PH_RESUME && sc->peek_back));
	}
	switch (act) {
	case SCAN_ACT_NEXT:
		scan_step(sm, now_ms);
		return;
	case SCAN_ACT_STOP:
		scan_stop(sm, false, now_ms);
		break;
	default:
		break;
	}
	if (sc->phase == SCAN_PH_HOLD && was != SCAN_PH_HOLD && was != SCAN_PH_RESUME && sm->set.scan_beep) {
		beep(sm, BEEP_SCAN_HOLD);
	}
#if CONFIG_VOICE_PROMPTS
	if (sc->phase == SCAN_PH_HOLD && was != SCAN_PH_HOLD && was != SCAN_PH_RESUME && sm->set.voice_level >= 2u) {
		sm->say_due |= SAY_DUE_SCAN;	// said once the call is over (say_due_poll)
		sm->say_due_ms = now_ms;
	}
#endif
	scan_publish(sm);
}

// A scan stop asked for (the debug link): dual watch stops on the selected channel, as the UI's stop does, and the
// view counts it so the UI knows it was asked for and doesn't start the watch again
static void scan_stop_asked(radio_sm_t *sm, bool cancel, uint32_t now_ms)
{
	if (dual_running(sm)) {
		cancel = true;
		sm->view.dual_stops++;
#if CONFIG_DUAL_WATCH
		// The user's stop, as dual_request's: the UI asks for nothing after it, so the other's go here
		sm->dual_keep[0].valid = sm->dual_keep[1].valid = false;
#endif
	}
	scan_stop(sm, cancel, now_ms);
}

static void scan_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
	if (sm->view.state == RS_TX || sm->hotspot || sm->ptt) {
		return;
	}
	switch (req->arg) {
	case RSCAN_STOP:
		scan_stop_asked(sm, false, now_ms);
		break;
	case RSCAN_CANCEL:
		scan_stop_asked(sm, true, now_ms);
		break;
	case RSCAN_LAST_HEARD: {
		uint16_t pos = sm->view.scan_heard.pos, number = sm->view.scan_heard.number;
		channel_t ch;
		if (sm->scan.kind == SCAN_ZONE && number != 0 && codeplug_zone_at(&sm->zone, pos) == number &&
		    channel_read(number, &ch)) {
			scan_stop(sm, false, now_ms);
			if (pos != sm->view.zone_pos) {
				set_channel(sm, pos, &ch);
				tune(sm, now_ms);
			}
		}
		break;
	}
	case RSCAN_ZONE:
		scan_start(sm, SCAN_ZONE, 0, 0, 1, now_ms);
		break;
	case RSCAN_VFO:
		scan_start(sm, SCAN_VFO, 0, 0, 1, now_ms);
		break;
	case RSCAN_DUAL: {
		// The current channel (selected) and position arg2 of the current zone
		radio_dual_ref_t ref[2] = {
			{ sm->view.vfo, sm->view.vfo ? 0 : sm->view.zone_index, sm->view.vfo ? 0 : sm->view.zone_pos },
			{ false, sm->view.zone_index, (uint16_t)req->arg2 },
		};
		dual_start(sm, ref, 0, now_ms);
		break;
	}
	case RSCAN_TOGGLE:
		if (scan_on(&sm->scan)) {
			scan_stop_asked(sm, false, now_ms);
		} else {
			scan_start(sm, sm->view.vfo ? SCAN_VFO : SCAN_ZONE, 0, 0, 1, now_ms);
		}
		break;
	case RSCAN_UP:
	case RSCAN_DOWN: {
		int8_t direction = req->arg == RSCAN_UP ? 1 : -1;
		if (dual_running(sm)) {
			break;	// Dual Watch keeps its own two-channel order
		}
		if (scan_on(&sm->scan)) {
			sm->scan.direction = direction;	// take effect at the next stop; don't retune the current one
		} else {
			scan_start(sm, sm->view.vfo ? SCAN_VFO : SCAN_ZONE, 0, 0, direction, now_ms);
		}
		break;
	}
	case RSCAN_NUISANCE:
		if (scan_on(&sm->scan) && !dual_running(sm)) {	// dual watch: both channels were picked
			bool ok = sm->scan.kind == SCAN_VFO ? scan_nuisance_hz(&sm->scan, sm->view.ch.rx_hz)
				: scan_nuisance_pos(&sm->scan, sm->view.zone_pos);
			if (ok) {
				scan_step(sm, now_ms);
			}
		}
		break;
	default:
		break;
	}
}
#else
static void scan_stop(radio_sm_t *sm, bool cancel, uint32_t now_ms) { (void)sm; (void)cancel; (void)now_ms; }
static bool dual_running(const radio_sm_t *sm) { (void)sm; return false; }
static bool dual_peeking(const radio_sm_t *sm) { (void)sm; return false; }
#endif

#if CONFIG_SATELLITE_TLE
// A scan moves the receiver, so a pass can't be tracked while one runs (satellite.md, Scan and dual watch)
uint8_t radio_sm_satellite_prepare(radio_sm_t *sm, uint32_t now_ms)
{
#if CONFIG_SCAN
	if (!scan_on(&sm->scan) || sm->view.state == RS_TX || sm->ptt)
		return RADIO_SAT_NOTICE_NONE;
	if (dual_running(sm)) {
		// Paused, not ended: on the selected channel, the pair and each channel's changes kept for after
		sm->satellite_dual_paused = true;
		sm->satellite_saved_dual[0] = sm->dual[0];
		sm->satellite_saved_dual[1] = sm->dual[1];
		sm->satellite_saved_dual_sel = sm->dual_sel;
		scan_stop(sm, true, now_ms);
		return RADIO_SAT_NOTICE_DUAL_PAUSED;
	}
	scan_stop(sm, false, now_ms);	// as the scan key stops it: on the channel it was on
	return RADIO_SAT_NOTICE_SCAN_STOPPED;
#else
	(void)sm;
	(void)now_ms;
	return RADIO_SAT_NOTICE_NONE;
#endif
}

void radio_sm_satellite_notice(radio_sm_t *sm, uint8_t notice)
{
	sm->satellite_view.notice = notice;
	sm->satellite_view.notice_seq++;
	changed(sm);
}

static void satellite_dual_resume(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->satellite_dual_paused)
		return;
	sm->satellite_dual_paused = false;
#if CONFIG_SCAN
	if (!scan_on(&sm->scan))
		dual_start(sm, sm->satellite_saved_dual, sm->satellite_saved_dual_sel, now_ms);
#else
	(void)now_ms;
#endif
	changed(sm);
}
#endif

static void persist(radio_sm_t *sm, uint32_t now_ms);

// --- DMR repeater roaming (radio/roam.c decides; this builds the site list, measures, tunes and keeps the block
// list; docs/spec/dmr-roaming.md) ---
#if CONFIG_DMR_ROAMING
static bool roam_zone_flag(const radio_sm_t *sm, uint16_t zi)
{
	return zi < SETTINGS_ROAM_ZONE_BYTES * 8u && (sm->roam_zones[zi / 8u] & (1u << (zi % 8u))) != 0;
}

static void roam_cfg_of(const radio_settings_t *s, roam_cfg_t *c)
{
	c->rssi_dbm = s->roam_rssi_dbm;
	c->hyst_db = s->roam_hyst_db;
	c->probe = s->roam_probe;
	c->check_s = s->roam_check_s;
	c->beacon_s = s->roam_beacon_s;
	c->beacon_len_s = s->roam_beacon_len_s;
	c->survey = s->roam_survey;
}

// Where a channel talks: its default contact's ID and call type, else talkgroup 9 (as dmr_load_channel)
static void roam_talk_of(const channel_t *ch, uint32_t *id, bool *priv)
{
	contact_t c;
	uint16_t talk = codeplug_channel_talk_contact(ch);
	*id = 9;
	*priv = false;
	if (talk != 0 && codeplug_contact(talk, &c)) {
		*id = c.id;
		*priv = c.type == CONTACT_PRIVATE;
	}
}

// A DMR repeater channel the radio could roam to (docs/spec/dmr-roaming.md 2)
static bool roam_repeater(const channel_t *ch)
{
	return ch->mode == RADIO_MODE_DMR && !parked(ch) && !ch->rx_only && ch->tx_hz != 0 && ch->tx_hz != ch->rx_hz && !ch->dmo &&
		board_in_band(ch->rx_hz, false);
}

static void roam_publish(radio_sm_t *sm, uint32_t now_ms)
{
	const roam_t *r = &sm->roam;
	radio_roam_view_t *v = &sm->view.roam;
	radio_roam_detail_t *d = &radio_roamd;
	bool on = r->state != ROAM_OFF;
	int16_t avg = on ? roam_signal(r, now_ms) : 0;
	bool zone_on = !sm->view.vfo && sm->have_channels && roam_zone_flag(sm, sm->view.zone_index);
	bool weak = avg != 0 && avg < sm->set.roam_rssi_dbm;
	uint8_t sites = on ? r->count : 0;
	uint8_t visit = roam_searching(r) ? r->visit : 0xFF;
	if (v->zone_on != zone_on || v->state != r->state || v->why != r->why || v->pending != r->pending ||
	    v->sites != sites || v->site != r->cur || v->home != r->home || v->weak != weak ||
	    d->searches != r->searches || v->roams != r->roams || d->aborts != r->aborts || v->visit != visit ||
	    d->surveys != r->surveys || d->beacons != r->beacons || v->win_conf != r->win_conf) {
		changed(sm);
	}
	uint32_t next = 0;
	v->visit = visit;
	v->win_conf = r->win_conf;
	d->win_next_ms = on && roam_window(r, now_ms, &next) ? next - now_ms : 0;
	v->confirm = r->confirm;
	d->surveys = r->surveys;
	d->visits = r->visits;
	d->cuts = r->cuts;
	d->beacons = r->beacons;
	d->confirms = r->confirms;
	d->site_fresh = 0;
	uint32_t period = (uint32_t)r->cfg.beacon_s * 1000u;
	for (uint8_t i = 0; i < ROAM_SITES_MAX; i++) {
		const roam_site_t *s = &r->site[i];
		bool here = i < sites;
		uint32_t age = here && s->surv_ms != 0 ? (now_ms - s->surv_ms) / 1000u : 0xFFFFu;
		d->site_surv[i] = here ? s->surv_dbm : 0;
		d->site_age_s[i] = (uint16_t)(age > 0xFFFEu && age != 0xFFFFu ? 0xFFFEu : age);
		d->site_phase_ms[i] = here && s->phase_ms != 0 && period != 0 ? s->phase_ms % period : UINT32_MAX;
		if (here && roam_site_fresh(r, i, now_ms)) {
			d->site_fresh |= 1u << i;
		}
	}
	v->zone_on = zone_on;
	v->state = r->state;
	v->why = r->why;
	v->pending = r->pending;
	v->sites = sites;
	v->site = r->cur;
	v->home = r->home;
	v->rssi_dbm = avg;
	v->weak = weak;
	v->roams = r->roams;
	d->searches = r->searches;
	d->stays = r->stays;
	d->aborts = r->aborts;
	d->probes = r->probes;
	d->triggers = r->triggers;
	for (uint8_t i = 0; i < ROAM_SITES_MAX; i++) {
		d->site_number[i] = i < sites ? r->site[i].number : 0;
		d->site_rssi[i] = i < sites ? r->site[i].rssi_dbm : 0;
	}
}

// The site list from the current zone (docs/spec/dmr-roaming.md 2). user: the user picked this channel (it is home)
static void roam_rebuild(radio_sm_t *sm, uint32_t now_ms, bool user)
{
	roam_site_t sites[ROAM_SITES_MAX];
	uint8_t n = 0;
	int cur = -1;
	channel_t here, ch;
	sm->roam_dirty = false;
	sm->roam_zone = sm->view.zone_index;
	sm->roam_channel = sm->view.vfo ? 0 : sm->view.channel_number;
	if (sm->view.vfo || !sm->have_channels || !roam_zone_flag(sm, sm->view.zone_index) ||
	    !channel_read(sm->view.channel_number, &here) || !roam_repeater(&here)) {
		roam_set_sites(&sm->roam, sites, 0, -1, -1, now_ms);
		roam_publish(sm, now_ms);
		return;
	}
	uint32_t talk_id;
	bool talk_priv, any_flag = false;
	roam_talk_of(&here, &talk_id, &talk_priv);
	for (uint16_t p = 0; p < sm->zone.count; p++) {
		uint32_t id;
		bool priv;
		if (!channel_read(sm->zone.channels[p], &ch)) {
			continue;
		}
		if (ch.roam && !any_flag) {
			// Once the zone uses the Roaming flag, discard the unflagged fallback list.
			any_flag = true;
			n = 0;
		}
		if (n >= ROAM_SITES_MAX || (any_flag && !ch.roam) || !roam_repeater(&ch)) {
			continue;
		}
		roam_talk_of(&ch, &id, &priv);
		if (id != talk_id || priv != talk_priv) {
			continue;
		}
		memset(&sites[n], 0, sizeof(sites[n]));
		sites[n].pos = p;
		sites[n].number = sm->zone.channels[p];
		n++;
	}
	for (uint8_t i = 0; i < n; i++) {
		if (sites[i].pos == sm->view.zone_pos) {
			cur = i;
		}
	}
	roam_set_sites(&sm->roam, sites, n, cur, user ? cur : -1, now_ms);
	roam_publish(sm, now_ms);
}

// Why a search can't start now (docs/spec/dmr-roaming.md 4.3)
static uint8_t roam_blocked(const radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->hotspot) {
		return RROAM_BLOCK_HOTSPOT;
	}
	if (sm->view.vfo || sm->view.ch.mode != RADIO_MODE_DMR || !sm->dmr_running) {
		return RROAM_BLOCK_MODE;
	}
#if CONFIG_SCAN
	if (scan_on(&sm->scan)) {
		return RROAM_BLOCK_SCAN;
	}
#endif
	if (sm->ptt || sm->view.state == RS_TX || sm->view.state == RS_TX_DENIED || sm->dmr_keyed || dmr_call_data_busy()) {
		return RROAM_BLOCK_TX;
	}
	if (sm->view.state == RS_RX || sm->view.dmr.state != RDMR_IDLE) {
		return RROAM_BLOCK_CALL;
	}
	if (sm->view.dmr.reply_active || sm->one_shot) {
		return RROAM_BLOCK_REPLY;
	}
	if (now_ms - sm->roam_quiet_ms < ROAM_QUIET_MS) {
		return RROAM_BLOCK_QUIET;
	}
	if (sm->view.temporary || sm->manual || sm->hear_all_latch || sm->view.monitor) {
		return RROAM_BLOCK_OVERRIDE;
	}
#if CONFIG_DMR_EMERGENCY
	if (dmr_emergency_in_progress()) {
		return RROAM_BLOCK_EMERGENCY;
	}
#endif
	return RROAM_BLOCK_NONE;
}

// Tune site idx (a roaming move, not the user's: the site list stays). force: retune even when already there
static bool roam_tune(radio_sm_t *sm, uint8_t idx, bool force, uint32_t now_ms)
{
	const roam_site_t *s = &sm->roam.site[idx];
	channel_t ch;
	if (idx >= sm->roam.count || s->pos >= sm->zone.count || sm->zone.channels[s->pos] != s->number ||
	    !channel_read(s->number, &ch)) {
		return false;
	}
	sm->roam_channel = s->number;
	if (!force && !sm->view.vfo && sm->view.zone_pos == s->pos) {
		return true;
	}
	set_channel(sm, s->pos, &ch);
	tune(sm, now_ms);
	return true;
}

void radio_sm_shown_view(const radio_sm_t *sm, radio_view_t *v)
{
	if (!sm->roam_shown || sm->roam.state != ROAM_SURVEY) {
		return;
	}
	v->ch = sm->roam_shown_ch;
	v->zone_pos = sm->roam_shown_pos;
	v->channel_number = sm->roam_shown_number;
}

// The wake probe: one BS_Dwn_Act CSBK through the stack's data path, which wakes the repeater first (its own
// activation bursts and retries) when it isn't up (docs/spec/dmr-roaming.md 4.5)
static uint8_t roam_probe_left;

static bool roam_probe_next(dmr_tx_burst_t *out, void *ctx)
{
	const radio_sm_t *sm = ctx;
	if (roam_probe_left == 0) {
		return false;
	}
	roam_probe_left--;
	memset(out, 0, sizeof(*out));
	out->kind = DMR_BURST_CSBK;
	out->host_crc = true;
	out->sync_override = DMR_SYNC_NONE;
	out->len = 12;
	dmr_csbk_bs_activation(sm->view.dmr.own_id, out->payload);
	return true;
}

static void roam_probe_done(uint8_t err, void *ctx)
{
	radio_sm_t *sm = ctx;
	sm->roam_probing = false;
	sm->roam_probe_err = err;
}

static bool roam_probe(radio_sm_t *sm)
{
	const channel_t *ch = &sm->view.ch;
	if (!sm->dmr_running || sm->ptt || sm->view.dmr.own_id == 0 || tx_check(sm) != TXDENY_NONE ||
	    dmr_call_data_busy()) {
		return false;
	}
	if (!sm->dmr_keyed) {
		static const subtone_t none = { TONE_NONE, 0 };
		if (!key_tx(sm, ch->tx_hz, (radio_bw_t)ch->bw, sm->view.power, &none, false)) {
			return false;
		}
		sm->dmr_keyed = true;
	}
	roam_probe_left = 1;
	dmr_data_source_t src = { .next = roam_probe_next, .done = roam_probe_done, .ctx = sm, .count = 1,
				  .tag = "roam" };
	if (!dmr_call_data_tx(&src)) {
		return false;	// dmr_follow releases the keying
	}
	sm->roam_probing = true;
	sm->roam_probe_err = 0xFF;
	return true;
}

// End a search now and go back to where it started (the user did something)
static void roam_cancel(radio_sm_t *sm, uint32_t now_ms)
{
	if (!roam_searching(&sm->roam)) {
		return;
	}
	roam_abort(&sm->roam, now_ms);
	bool restart = sm->roam_probing || dmr_call_data_busy() || sm->dmr_keyed;
	if (restart) {
		dmr_end(sm);		// our probe is on the air: stop it with the stack (tune() starts it again)
		sm->roam_probing = false;
	}
	if (!roam_tune(sm, sm->roam.cur, restart, now_ms)) {
		sm->roam_dirty = true;
	}
	roam_publish(sm, now_ms);
}

// Every poll (DMR builds, not in hotspot mode): the site list, the measurement, the search
static void roam_service(radio_sm_t *sm, const radio_status_t *st, uint32_t now_ms)
{
	roam_t *r = &sm->roam;
	if (sm->view.state != RS_IDLE || sm->view.dmr.state != RDMR_IDLE) {
		sm->roam_quiet_ms = now_ms;
	}
	if (!roam_searching(r)) {
		bool moved = sm->view.zone_index != sm->roam_zone ||
			     sm->view.channel_number != sm->roam_channel || (sm->view.vfo && sm->roam_channel != 0);
		bool scanning = false;
#if CONFIG_SCAN
		scanning = scan_on(&sm->scan);
#endif
		if ((moved || sm->roam_dirty) && !scanning) {
			if (moved) {
				roam_lock(r, false, now_ms);	// a lock ends with the user's channel change
			}
			roam_rebuild(sm, now_ms, moved);
		}
	}
	if (r->state == ROAM_OFF) {
		roam_publish(sm, now_ms);
		return;
	}
	bool heard = sm->dmr_running && dmr_call_view()->repeater_up;
	roam_sample(r, now_ms, heard, sm->view.rssi_dbm, sm->view.state == RS_RX || sm->view.dmr.state != RDMR_IDLE);
	uint8_t blocked = roam_blocked(sm, now_ms);
	sm->view.roam.blocked = blocked;
	if (roam_searching(r) && (sm->roam_probing || sm->dmr_keyed)) {
		roam_publish(sm, now_ms);	// the probe is on the air: no retune until it is done
		return;
	}
	uint32_t roams = r->roams;
	bool was_away = roam_searching(r);
	switch (roam_poll(r, now_ms, blocked, sm->view.dmr.state == RDMR_RX)) {
	case ROAM_ACT_TUNE:
		if (roam_surveying(r) && !was_away) {
			// A survey round leaves: the screens keep the site it returns to (radio_sm_shown_view)
			sm->roam_shown = true;
			sm->roam_shown_ch = sm->view.ch;
			sm->roam_shown_pos = sm->view.zone_pos;
			sm->roam_shown_number = sm->view.channel_number;
		}
		if (roam_tune(sm, r->visit, false, now_ms)) {
			roam_tuned(r, now_ms);
		} else {
			roam_cancel(sm, now_ms);
			sm->roam_dirty = true;
		}
		break;
	case ROAM_ACT_PROBE:
		roam_probe_sent(r, roam_probe(sm));
		break;
	case ROAM_ACT_DONE:
		if (!roam_tune(sm, r->cur, false, now_ms)) {
			sm->roam_dirty = true;
		}
		if (r->roams != roams) {
			persist(sm, now_ms);	// powers up on this site
			if (sm->set.key_beep && !sm->view.ch.no_beep) {
				beep(sm, BEEP_SCAN_HOLD);
			}
		}
		break;
	default:
		break;
	}
	roam_publish(sm, now_ms);
}

static void roam_request(radio_sm_t *sm, uint8_t cmd, uint32_t now_ms)
{
	roam_t *r = &sm->roam;
	switch (cmd) {
	case RROAM_ZONE_OFF:
	case RROAM_ZONE_ON:
	case RROAM_ZONE_TOGGLE: {
		uint16_t zi = sm->view.zone_index;
		if (sm->view.vfo || !sm->have_channels || zi >= SETTINGS_ROAM_ZONE_BYTES * 8u) {
			break;
		}
		bool on = cmd == RROAM_ZONE_ON || (cmd == RROAM_ZONE_TOGGLE && !roam_zone_flag(sm, zi));
		if (!on) {
			roam_cancel(sm, now_ms);
		}
		uint8_t bit = (uint8_t)(1u << (zi % 8u));
		sm->roam_zones[zi / 8u] = (uint8_t)(on ? sm->roam_zones[zi / 8u] | bit : sm->roam_zones[zi / 8u] & ~bit);
		settings_t *s = settings_begin();
		// Only this zone's flag: the others are the zone writes' to move (zone_settle.c), and a reload not done yet
		// leaves this zone's index the old one
		uint16_t saved = zi;
#if CONFIG_ZONE_WRITE
		if (zone_edit_map(sm->zone_shifts, zone_edit_shifts(), zi, &saved) != ZONE_MAP_KEPT) {
			saved = SETTINGS_ROAM_ZONE_BYTES * 8u;	// gone or lost: the reload reads the saved flags again
		}
#endif
		if (saved < SETTINGS_ROAM_ZONE_BYTES * 8u) {
			uint8_t sb = (uint8_t)(1u << (saved % 8u));
			s->roam_zones[saved / 8u] = (uint8_t)(on ? s->roam_zones[saved / 8u] | sb : s->roam_zones[saved / 8u] & ~sb);
		}
		settings_end(now_ms);
		roam_rebuild(sm, now_ms, true);
		break;
	}
	case RROAM_NOW:
		if (sm->roam_dirty) {
			roam_rebuild(sm, now_ms, false);
		}
		roam_trigger(r, ROAM_WHY_MANUAL);
		break;
	case RROAM_LOCK:
	case RROAM_UNLOCK:
	case RROAM_LOCK_TOGGLE:
		roam_cancel(sm, now_ms);
		roam_lock(r, cmd == RROAM_LOCK || (cmd == RROAM_LOCK_TOGGLE && r->state != ROAM_LOCKED), now_ms);
		break;
	default:
		break;
	}
	roam_publish(sm, now_ms);
}
#else
static inline void roam_cancel(radio_sm_t *sm, uint32_t now_ms) { (void)sm; (void)now_ms; }
void radio_sm_shown_view(const radio_sm_t *sm, radio_view_t *v) { (void)sm; (void)v; }
#endif

#if CONFIG_APRS_AFSK
// --- APRS transmissions (core/aprs, docs/spec/aprs.md 6) ---
// The engine (aprs_tick) decides what to send; here the radio leaves the user's channel for the APRS frequency (FM,
// no subtone), waits for a clear channel (p-persistent CSMA on the noise reading), keys up, lets board.afsk send the
// tones, and tunes back. Only from idle: no PTT, no reception, no scan, no hotspot, no DMR call or data, TX allowed.
// Any user action (PTT, a request) cuts it short and the engine tries again later.

#define APRS_SETTLE_MS		50	// the receiver settles on the APRS frequency before the first carrier check
#define APRS_SLOT_MS		100	// CSMA slot time
#define APRS_PERSIST		63	// p = (63 + 1) / 256 per clear slot
#define APRS_KEYUP_MS		25	// carrier up before the tones (the preamble flags follow)
#define APRS_SEND_MAX_MS	6000u	// longer than any tone buffer (4096 symbols = 3.4 s)

static bool aprs_can_start(const radio_sm_t *sm)
{
#if CONFIG_TONE_SEARCH
	if (tone_search_running(&sm->tone_search)) {
		return false;	// the search has the receiver
	}
#endif
	if (mode_searching(sm)) {
		return false;
	}
	if (sm->aprs_phase != APRS_RF_OFF || sm->ptt || sm->hotspot || (sm->view.state != RS_IDLE && !(sm->view.state == RS_RX && bcast_listening(sm))) ||
	    sm->view.monitor || sm->power_off_req || sm->set.tx_inhibit || sm->batt.level == BATT_CRITICAL || board.afsk == NULL ||
	    board.afsk->tx_start == NULL || (board.afsk->tx_ready != NULL && !board.afsk->tx_ready())) {
		return false;
	}
#if CONFIG_SCAN
	if (scan_on(&sm->scan) && !dual_running(sm)) {
		return false;
	}
#if CONFIG_DUAL_WATCH
	if (dual_peeking(sm)) {
		return false;
	}
	if (sm->rx2_on) {
		rx2_status_t st;
		board.rx2->status(&st);
		if (st.active) {
			return false;
		}
	}
#endif
#endif
#if CONFIG_FM_TX_TONES
	if (sm->roger_ms != 0 || sm->burst_keyed) {
		return false;
	}
#endif
#if CONFIG_VOX
	if (sm->vox_keyed) {
		return false;
	}
#endif
#if CONFIG_DMR
	if ((sm->dmr_running && sm->view.dmr.state != RDMR_IDLE) || sm->dmr_keyed) {
		return false;
	}
#if RADIO_SM_CW
	if (sm->cw_phase != 0) {
		return false;
	}
#endif
#endif
#if CONFIG_DMR_DATA_CORE
	if (dmrDataServiceIsBusy()) {
		return false;
	}
#endif
#if CONFIG_DMR_ROAMING
	if (sm->roam_probing) {
		return false;
	}
#endif
#if CONFIG_DMR_EMERGENCY
	if (sm->em_keyed) {
		return false;
	}
#endif
	return true;
}

// Back to the user's channel; how it ended for the engine
static void aprs_rf_end(radio_sm_t *sm, aprs_rf_result_t r, uint32_t now_ms)
{
	uint8_t phase = sm->aprs_phase;
	if (phase == APRS_RF_OFF) {
		return;
	}
	if (phase == APRS_RF_SEND) {
		board.afsk->tx_stop();
	}
	if (phase >= APRS_RF_KEYUP) {
		hw_tx_off();
		sm->tx_end_ms = now_ms;
	}
	sm->aprs_phase = APRS_RF_OFF;
	sm->view.state = RS_IDLE;
	sm->view.aprs_tx = false;
	aprs_rf_done(r, now_ms);
	tune(sm, now_ms);	// the channel again (DMR set up again if it was DMR)
#if CONFIG_SCAN
	if (dual_running(sm)) {
		scan_tuned(&sm->scan, now_ms);
		scan_publish(sm);
#if CONFIG_DUAL_WATCH
		if (board.rx2 != NULL) {
			rx2_engage(sm, now_ms);
		}
#endif
	}
#endif
}

static void aprs_rf_abort(radio_sm_t *sm, uint32_t now_ms)
{
	aprs_rf_end(sm, APRS_RF_ABORTED, now_ms);
}

static void aprs_rf_start(radio_sm_t *sm, uint32_t now_ms)
{
	static const subtone_t none = { TONE_NONE, 0 };
	if (!aprs_rf_take(&sm->aprs_job, now_ms)) {
		return;
	}
#if CONFIG_SCAN && CONFIG_DUAL_WATCH
	if (dual_running(sm)) {
		rx2_release(sm);	// the other receiver must be quiet while APRS has the transmitter
	}
#endif
	if (sm->board_mode == RADIO_MODE_DMR) {
		dmr_end(sm);		// the call stack lets go of the modem before the chip leaves DMR
	}
	if (sm->board_mode != RADIO_MODE_FM) {
		sm->board_mode = RADIO_MODE_FM;
		board.radio->set_mode(RADIO_MODE_FM);
	}
	sm->aprs_phase = APRS_RF_LISTEN;
	sm->aprs_ms = now_ms;
	sm->aprs_listen_ms = now_ms;
	sm->aprs_rand ^= now_ms;
	hw_rx(sm->aprs_job.hz, sm->aprs_job.narrow ? RADIO_BW_12K5 : RADIO_BW_25K, &none);
	outputs(sm);
	changed(sm);
}

// Every poll while on the APRS frequency
static void aprs_rf_service(radio_sm_t *sm, const radio_status_t *st, uint32_t now_ms)
{
	static const subtone_t none = { TONE_NONE, 0 };
	switch (sm->aprs_phase) {
	case APRS_RF_LISTEN:
		if (now_ms - sm->aprs_listen_ms >= APRS_CSMA_GIVE_UP_MS) {
			aprs_rf_end(sm, APRS_RF_BUSY, now_ms);
			return;
		}
		if (now_ms - sm->aprs_ms < APRS_SETTLE_MS + APRS_SLOT_MS) {
			return;
		}
		sm->aprs_ms = now_ms - APRS_SETTLE_MS;	// the next check a slot later
		if (st->noise < radio_squelch_open_below(RADIO_SQUELCH_DEFAULT)) {
			return;		// a carrier: wait
		}
		sm->aprs_rand = sm->aprs_rand * 1103515245u + 12345u;
		if ((sm->aprs_rand >> 24) > APRS_PERSIST) {
			return;		// clear, but not our turn this slot
		}
		sm->aprs_phase = APRS_RF_KEYUP;		// before tx(): aprs_rf_end unkeys from here on
		sm->aprs_ms = now_ms;
		sm->view.state = RS_TX;			// speaker off, red LED on, before keying
		sm->view.tx_auto = true;
		sm->view.last_tx_ms = now_ms != 0 ? now_ms : 1;
		sm->view.tx_deny = TXDENY_NONE;
		sm->view.aprs_tx = true;
		outputs(sm);
		changed(sm);
		// APRS's own power level when it has one, else the radio's current one (a temporary change included), as for
		// PTT. The settings' default (the board's default power) ignored a lowered level
		if (!key_tx(sm, sm->aprs_job.hz, sm->aprs_job.narrow ? RADIO_BW_12K5 : RADIO_BW_25K,
				     aprs_tx_power(sm->view.power), &none, false)) {
			aprs_rf_end(sm, APRS_RF_NO_KEY, now_ms);
		}
		break;
	case APRS_RF_KEYUP:
		if (now_ms - sm->aprs_ms < APRS_KEYUP_MS) {
			return;
		}
		if (!board.afsk->tx_start(sm->aprs_job.tones, sm->aprs_job.nbits, AFSK_BAUD, AFSK_MARK_HZ, AFSK_SPACE_HZ,
					  sm->aprs_job.level)) {
			aprs_rf_end(sm, APRS_RF_NO_AFSK, now_ms);
			return;
		}
		sm->aprs_phase = APRS_RF_SEND;
		sm->aprs_ms = now_ms;
		break;
	case APRS_RF_SEND:
		if (!board.afsk->tx_busy()) {
			aprs_rf_end(sm, APRS_RF_SENT, now_ms);
		} else if (now_ms - sm->aprs_ms > APRS_SEND_MAX_MS) {
			aprs_rf_end(sm, APRS_RF_TIMEOUT, now_ms);
		}
		break;
	default:
		break;
	}
}

#else
static inline void aprs_rf_abort(radio_sm_t *sm, uint32_t now_ms) { (void)sm; (void)now_ms; }
#endif

#if CONFIG_APRS
// Every poll, before anything else: the engine, the "after PTT" trigger, a transmission to start
static void aprs_poll(radio_sm_t *sm, uint32_t now_ms)
{
	bool tx_now = sm->view.state == RS_TX && !sm->tx_no_ptt;
#if CONFIG_APRS_AFSK
	tx_now = tx_now && sm->aprs_phase == APRS_RF_OFF;
#endif
	if (sm->aprs_was_tx && !tx_now) {
		aprs_ptt_end(now_ms);
	}
	sm->aprs_was_tx = tx_now;
	aprs_radio_t r;
	memset(&r, 0, sizeof(r));
#if CONFIG_APRS_AFSK
	r.can_rf = aprs_can_start(sm);
	r.fm_rx = sm->aprs_phase == APRS_RF_OFF && sm->view.ch.mode == RADIO_MODE_FM && !sm->hotspot &&
		  sm->view.state != RS_TX;
	r.rx_hz = sm->view.ch.rx_hz;
#endif
#if CONFIG_DMR
	r.on_dmr = sm->dmr_running && !sm->hotspot;
	r.own_dmr_id = sm->own_id;
#endif
	aprs_tick(&r, now_ms);
#if CONFIG_APRS_AFSK
	// Asked again: the tick may have queued a DMR report (Both on a DMR channel, aprs_dmr_send), and the data service
	// sends it only while the radio stays on DMR. Retuning for the FM beacon now would hold the report back until
	// after it, or drop it past the service's start timeout while it still counts as sent
	if (r.can_rf && aprs_rf_pending() && aprs_can_start(sm)) {
		aprs_rf_start(sm, now_ms);
	}
#endif
}
#endif

#if CONFIG_MDC1200
enum { MDC_OFF = 0, MDC_PRE_WAIT, MDC_PRE, MDC_POST };	// radio_sm_t.mdc_phase
#endif

// --- DTMF (CONFIG_DTMF; radio-features.md 3.7): a digit key held during an FM transmission sends its pair ---

#if CONFIG_DTMF
// A digit key would send now: FM TX that PTT holds, with nothing else on the air
static bool dtmf_allowed(const radio_sm_t *sm)
{
	if (board.radio->tx_dtmf == NULL || sm->view.state != RS_TX || sm->view.ch.mode != RADIO_MODE_FM || !sm->ptt ||
			sm->hotspot || sm->host_audio) {
		return false;
	}
#if CONFIG_FM_TX_TONES
	if (sm->roger_ms != 0 || sm->view.tone_burst || sm->burst_keyed) {
		return false;
	}
#endif
#if CONFIG_MDC1200
	if (sm->mdc_phase != MDC_OFF) {
		return false;		// the PTT ID owns the signal path, including its leading delay
	}
#endif
	return true;
}

static void dtmf_start(radio_sm_t *sm, char digit, bool held, uint32_t now_ms)
{
	if (!board.radio->tx_dtmf(digit)) {
		return;
	}
	sm->view.dtmf = digit;
	sm->dtmf_held = held;
	sm->dtmf_on_ms = now_ms;
	sm->view.dtmf_sent++;
	size_t n = strlen(sm->view.dtmf_digits);
	if (n >= RADIO_DTMF_SHOWN) {
		memmove(sm->view.dtmf_digits, sm->view.dtmf_digits + 1, RADIO_DTMF_SHOWN - 1);	// keep the newest
		n = RADIO_DTMF_SHOWN - 1;
	}
	sm->view.dtmf_digits[n] = digit;
	sm->view.dtmf_digits[n + 1] = 0;
	changed(sm);
}

// The digit sounding off, the microphone back
static void dtmf_end(radio_sm_t *sm, uint32_t now_ms)
{
	board.radio->tx_dtmf(0);
	sm->view.dtmf = 0;
	sm->dtmf_held = false;
	sm->dtmf_off_ms = now_ms != 0 ? now_ms : 1;
	changed(sm);
}

// Everything off at once: the transmission ends, or something else takes the air
static void dtmf_cancel(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->view.dtmf != 0) {
		dtmf_end(sm, now_ms);
	}
	sm->dtmf_next = 0;
	if (sm->view.dtmf_ready) {
		sm->view.dtmf_ready = false;
		changed(sm);
	}
}

// Every poll while transmitting: the tone sounding ends once its key is up and it has had its shortest length; a
// waiting digit starts after the gap
static void dtmf_poll(radio_sm_t *sm, uint32_t now_ms)
{
	if (!dtmf_allowed(sm)) {
		dtmf_cancel(sm, now_ms);
		return;
	}
	if (!sm->view.dtmf_ready) {
		sm->view.dtmf_ready = true;
		changed(sm);
	}
	if (sm->view.dtmf != 0 && !sm->dtmf_held && now_ms - sm->dtmf_on_ms >= RADIO_DTMF_MIN_MS) {
		dtmf_end(sm, now_ms);
	}
	if (sm->view.dtmf == 0 && sm->dtmf_next != 0 &&
			(sm->dtmf_off_ms == 0 || now_ms - sm->dtmf_off_ms >= RADIO_DTMF_GAP_MS)) {
		char d = sm->dtmf_next;
		sm->dtmf_next = 0;
		dtmf_start(sm, d, sm->dtmf_next_held, now_ms);
	}
}

// RREQ_DTMF: a key down or up. Up always counts (a key held from before still lets go); down only while allowed
static void dtmf_key(radio_sm_t *sm, char digit, bool down, uint32_t now_ms)
{
	if (!down) {
		if (sm->view.dtmf == digit) {
			sm->dtmf_held = false;
		}
		if (sm->dtmf_next == digit) {
			sm->dtmf_next_held = false;
		}
		if (sm->view.state == RS_TX) {
			dtmf_poll(sm, now_ms);
		}
		return;
	}
	if (!dtmf_valid(digit) || !dtmf_allowed(sm)) {
		return;
	}
	activity(sm, now_ms);
	if (sm->view.dtmf == digit && sm->dtmf_held) {
		return;		// the same key again (a repeated edge)
	}
	if (sm->dtmf_next != 0) {
		return;		// one digit waits already: a third key in the rollover is dropped
	}
	// Another key down (rollover) ends the digit sounding once it has had its shortest length; this one waits for
	// that and the gap
	sm->dtmf_held = false;
	sm->dtmf_next = digit;
	sm->dtmf_next_held = true;
	dtmf_poll(sm, now_ms);
}
#else
static inline void dtmf_cancel(radio_sm_t *sm, uint32_t now_ms) { (void)sm; (void)now_ms; }
#endif

// --- FM transmit tones and the end of an FM transmission ---

#if CONFIG_MDC1200
// --- MDC-1200 PTT ID (radio-features.md 3.8): the channel's ID as a data burst at the start of a transmission, at
// its end, or both. The board's AFSK sender plays the tones in place of the microphone (hal_afsk.h) ---

// Carrier up this long before the first burst, so the far receiver's squelch is open for it; longer when it also
// has to detect our sub-audio tone
#define RADIO_MDC_PRETIME_MS		100u
#define RADIO_MDC_PRETIME_TONE_MS	300u
#define RADIO_MDC_SEND_MAX_MS		600u	// a burst is 173 ms: a sender still busy by now is stuck
// hal_afsk_t level: about 3 kHz peak on a 25 kHz channel, half that on 12.5 kHz
#define RADIO_MDC_LEVEL_25K		50u
#define RADIO_MDC_LEVEL_12K5		25u

// The burst's tones, valid while it is sent. With APRS on FM built that is its transmit buffer: PTT ended any APRS
// transmission (ptt_down), and none starts while this one lasts (aprs_can_start)
static uint8_t *mdc_tone_buf(void)
{
#if CONFIG_APRS_AFSK
	return aprs_rf_scratch();
#else
	static uint8_t buf[MDC1200_BURST_BYTES];
	return buf;
#endif
}

// The ID sent at this point (CODEPLUG_ANI_PRE or _POST), 0 none. A channel with an ID of its own sends it when the
// channel says; the FM VFO and FM channels without one send the radio-wide ID when the setting says. The MDC
// roger sends the ID at the end whatever they say
static uint16_t mdc_tx_id(const radio_sm_t *sm, uint8_t when)
{
	const channel_t *ch = &sm->view.ch;
	if (ch->mode != RADIO_MODE_FM || ch->kind != CODEPLUG_KIND_NONE)
		return 0;
	bool roger = when == CODEPLUG_ANI_POST && sm->set.fm_mdc_roger;
	if (ch->ani_type == CODEPLUG_ANI_MDC1200 && ch->ani_id != 0)
		return (ch->ani_opts & when) != 0 || roger ? ch->ani_id : 0;
	return (sm->set.fm_mdc_when & when) != 0 || roger ? sm->set.fm_mdc_id : 0;
}

// An ID is sent at this point and the board can
static bool mdc_wanted(const radio_sm_t *sm, uint8_t when)
{
	return mdc_tx_id(sm, when) != 0 && !sm->host_audio && !sm->hotspot && board.afsk != NULL &&
	       board.afsk->tx_start != NULL;
}

// The MDC roger is on and an ID goes out at the end: it takes the roger beep's place
static inline bool roger_by_mdc(const radio_sm_t *sm)
{
	return sm->set.fm_mdc_roger && mdc_wanted(sm, CODEPLUG_ANI_POST);
}

static bool mdc_send(radio_sm_t *sm, uint8_t arg, uint8_t phase, uint32_t now_ms)
{
	uint8_t *tones = mdc_tone_buf();
	uint16_t id = mdc_tx_id(sm, arg == MDC1200_ARG_PTT_PRE ? CODEPLUG_ANI_PRE : CODEPLUG_ANI_POST);
	uint16_t n = mdc1200_tones(MDC1200_OP_PTT_ID, arg, id, tones);
	uint8_t level = sm->view.ch.bw == RADIO_BW_25K ? RADIO_MDC_LEVEL_25K : RADIO_MDC_LEVEL_12K5;
	if (!board.afsk->tx_start(tones, n, MDC1200_BAUD, MDC1200_MARK_HZ, MDC1200_SPACE_HZ, level)) {
		sm->mdc_phase = MDC_OFF;
		return false;
	}
	sm->mdc_phase = phase;
	sm->mdc_ms = now_ms;
	return true;
}

// Whatever is on its way ends here: the microphone has the transmitter again
static void mdc_cancel(radio_sm_t *sm)
{
	if (sm->mdc_phase == MDC_PRE || sm->mdc_phase == MDC_POST) {
		board.afsk->tx_stop();
	}
	sm->mdc_phase = MDC_OFF;
}

// Every poll while transmitting with an ID on its way
static void mdc_poll(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->mdc_phase == MDC_PRE_WAIT) {
		uint32_t wait = sm->view.ch.tx_tone.type != TONE_NONE ? RADIO_MDC_PRETIME_TONE_MS : RADIO_MDC_PRETIME_MS;
		if (now_ms - sm->tx_start_ms >= wait) {
			mdc_send(sm, MDC1200_ARG_PTT_PRE, MDC_PRE, now_ms);
		}
		return;
	}
	if (board.afsk->tx_busy() && now_ms - sm->mdc_ms < RADIO_MDC_SEND_MAX_MS) {
		return;
	}
	bool post = sm->mdc_phase == MDC_POST;
	mdc_cancel(sm);
	if (post) {
		fm_released(sm, true, false, now_ms);	// the roger beep and the tail, as if PTT were let go now
	}
}
#else
static inline bool roger_by_mdc(const radio_sm_t *sm)
{
	(void)sm;
	return false;
}
#endif

#if CONFIG_MDC1200_RX
// --- MDC-1200 IDs received (radio-features.md 3.8): on an FM channel set to decode them, the receive audio APRS
// listens to (the board's AFSK receive path, else FM receive audio on the PCM stream: aprs_rx_lend_start) runs through
// the decoder all the time the channel is received, squelch open or not, and an ID heard shows as the last caller.
// The decoder's state and the sample buffer are the idle APRS demodulator's: APRS has the audio on its own
// frequency, and this gives way to it (aprs_rx_claims) ---

_Static_assert(sizeof(mdc1200_dec_t) <= sizeof(afsk_demod_t), "the decoder fits the APRS demodulator's memory");
_Static_assert(_Alignof(mdc1200_dec_t) <= _Alignof(afsk_demod_t), "the decoder is aligned as the APRS demodulator's memory");

static bool mdc_rx_wanted(const radio_sm_t *sm)
{
	const channel_t *ch = &sm->view.ch;
	if (ch->mode != RADIO_MODE_FM || ch->kind != CODEPLUG_KIND_NONE || ch->ani_type != CODEPLUG_ANI_MDC1200 ||
	    !(ch->ani_opts & CODEPLUG_ANI_DECODE) || sm->view.state == RS_TX || sm->view.state == RS_TX_DENIED || sm->ptt ||
	    sm->hotspot || sm->host_audio || sm->view.am || sm->view.bcast || sm->aprs_phase != APRS_RF_OFF ||
	    !aprs_can_receive()) {
		return false;
	}
#if CONFIG_SCAN
	if (scan_on(&sm->scan)) {
		return false;	// the receiver hops (a scan or dual watch): no burst would be whole
	}
#endif
	return !aprs_rx_claims(ch->rx_hz);
}

static void mdc_rx_stop(radio_sm_t *sm)
{
	if (sm->mdc_rx) {
		aprs_rx_lend_stop();
		sm->mdc_rx = false;
	}
}

// Every poll, before APRS: it starts and stops with the channel, and what was heard goes through the decoder
static void mdc_rx_service(radio_sm_t *sm, uint32_t now_ms)
{
	if (!mdc_rx_wanted(sm)) {
		mdc_rx_stop(sm);
		return;
	}
	size_t size;
	mdc1200_dec_t *dec = aprs_rx_scratch(&size);
	if (!sm->mdc_rx) {
		uint32_t rate = 0;
		if (!aprs_rx_lend_start(&rate)) {
			return;		// no memory for the audio now: the next poll tries again
		}
		sm->mdc_rx = true;
		if (!mdc1200_dec_init(dec, rate)) {
			return;		// a rate the decoder can't take: the audio is read and dropped
		}
	}
	int16_t buf[64];	// 8 ms at 8 kHz, as APRS reads it
	uint16_t n;
	while ((n = aprs_rx_lend_read(buf, (uint16_t)(sizeof(buf) / sizeof(buf[0])))) != 0) {
		mdc1200_packet_t p;
		if (mdc1200_dec(dec, buf, n, &p) != 0) {
			// Any burst names its sender: a PTT ID at either end of a transmission, or another message
			sm->view.mdc.source = sm->view.mdc.last_source = p.unit;
			sm->view.mdc.last_ms = now_ms != 0 ? now_ms : 1;
			changed(sm);
		}
	}
}
#endif

#if CONFIG_SUBTONE
static void tail_cancel(radio_sm_t *sm);
#endif

// Back to receive after an FM transmission (PTT released, roger beep done, burst released)
// keyed: DMR per-burst keying is still armed (dmr_follow releases it), so no tx_off here
static void fm_tx_end(radio_sm_t *sm, bool keyed, uint32_t now_ms)
{
#if CONFIG_MDC1200
	mdc_cancel(sm);
#endif
#if CONFIG_FM_TX_TONES
	sm->burst_timed = sm->burst_held = sm->burst_key_owned = false;
	sm->burst_ms = sm->burst_end_ms = 0;
#endif
	dtmf_cancel(sm, now_ms);
#if CONFIG_DTMF
	sm->view.dtmf_digits[0] = 0;
#endif
	if (sm->view.state == RS_TX && !keyed) {
#if CONFIG_SUBTONE
		tail_cancel(sm);	// while keyed: the board gives the microphone back
#endif
		hw_tx_off();	// ends a sub-audio tail too
	}
#if CONFIG_SUBTONE
	sm->tail_ms = 0;
	sm->view.tx_released = false;
#endif
	if (sm->view.state == RS_TX || sm->view.state == RS_TX_DENIED) {
		bool sent = sm->view.state == RS_TX && sm->view.tx_deny == TXDENY_NONE;
		// A busy refusal's reception goes on as it was, its tone already heard; anything else starts from idle
		bool rx_on = sm->view.state == RS_TX_DENIED && sm->deny_rx;
		sm->deny_rx = false;
		sm->view.state = rx_on ? RS_RX : RS_IDLE;
		sm->view.tx_deny = TXDENY_NONE;
		sm->view.tot_warning = false;
		sm->view.tone_burst = false;
		sm->view.roger = false;
		sm->close_count = 0;
		if (!rx_on) {
			reset_tone(sm);
		}
		outputs(sm);
		changed(sm);
		// The end of transmission tone on the speaker, once the transmitter is off (so a board that can't beep on
		// air plays it too). Not after a time-out or a denial: they have their own beeps
		// (FM and the air modes: DMR waits for its last burst, dmr_tick)
		if (sent && sm->view.ch.mode != RADIO_MODE_DMR && sig_local_on(sm, SIG_EV_END)) {
			sig_local(sm, SIG_EV_END);
		}
	}
	sm->tx_end_ms = now_ms;
	if (sm->retune_pending) {
		sm->retune_pending = false;
		tune(sm, now_ms);	// a temporary bandwidth or RX tone was undone during TX
	}
}

#if CONFIG_SUBTONE
// The sub-audio tail at the end of an FM transmission (the DCS turn-off): the board starts it, the core holds the
// carrier RADIO_SUBTONE_TAIL_MS, then unkeys. True when it runs (the poll unkeys)
static bool tail_start(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->view.state != RS_TX || sm->view.ch.mode != RADIO_MODE_FM || board.radio->tx_tail == NULL ||
			!board.radio->tx_tail(true)) {
		return false;
	}
	sm->tail_ms = now_ms != 0 ? now_ms : 1;
	sm->view.tx_released = true;
	return true;
}

static void tail_cancel(radio_sm_t *sm)
{
	if (sm->tail_ms != 0) {
		board.radio->tx_tail(false);
		sm->tail_ms = 0;
		sm->view.tx_released = false;
	}
}

static void tail_poll(radio_sm_t *sm, uint32_t now_ms)
{
	if (now_ms - sm->tail_ms >= RADIO_SUBTONE_TAIL_MS) {
		tail_cancel(sm);
		fm_tx_end(sm, false, now_ms);
	}
}
#endif

// The end of an FM transmission the user let go of: the sub-audio tail first, if the board sends one
static void fm_unkey(radio_sm_t *sm, bool keyed, uint32_t now_ms)
{
#if CONFIG_SUBTONE
	if (!keyed && tail_start(sm, now_ms)) {
		return;		// tail_poll unkeys
	}
#endif
	fm_tx_end(sm, keyed, now_ms);
}

#if CONFIG_FM_TX_TONES
#if CONFIG_SIG_TONES
// The start tone's sidetone stays on through the silent steps of the chain; it ends with the chain
static void tone_side_off(void)
{
	if (board.radio->tx_tone_side != NULL) {
		board.radio->tx_tone_side(false);
	}
}
#endif

static bool tx_tone(uint16_t hz)
{
	return board.radio->tx_tone != NULL && board.radio->tx_tone(hz);
}

#if CONFIG_SIG_TONES

// Step i of an on-air FM chain. A pause is a silent carrier (tx_tone_key), not tx_tone(0): that gives the microphone
// back on some chips (HR_C7000), so every gap would send live audio. A chain that opens with a pause first starts its
// first tone, then keys it off. A board without tx_tone_key can't key a silent carrier: the old behavior (tx_tone(0)
// between steps, the microphone live before a leading pause)
static bool chain_tone(const beep_seg_t *g, uint8_t n, uint8_t i)
{
	if (g[i].hz != 0) {
		return board.radio->tx_tone(g[i].hz);
	}
	if (board.radio->tx_tone_key == NULL) {
		return i == 0 || board.radio->tx_tone(0);
	}
	if (i == 0) {
		uint8_t k = 0;
		while (k < n && g[k].hz == 0) {
			k++;
		}
		if (k == n || !board.radio->tx_tone(g[k].hz)) {
			return false;
		}
	}
	return board.radio->tx_tone_key(false) || board.radio->tx_tone(0);
}

// The tone sent before unkeying on an FM channel when PTT is let go: the roger beep (the end tone's default, if it is
// on) or the end tone's sequence when it is set to go on air. Starts its first step; true when it runs (roger_poll
// goes through the rest and unkeys)
static bool roger_start(radio_sm_t *sm, uint32_t now_ms)
{
	uint8_t out = sig_out(sm, SIG_EV_END);
	beep_seg_t *g = sm->roger_seg;
	uint8_t n;
	if (out == SIG_OUT_DEFAULT) {
		if (!sm->set.roger_beep || roger_by_mdc(sm)) {
			return false;
		}
		g[0] = (beep_seg_t){ RADIO_ROGER_HZ1, RADIO_ROGER_STEP_MS };
		g[1] = (beep_seg_t){ RADIO_ROGER_HZ2, RADIO_ROGER_STEP_MS };
		n = 2;
#if CONFIG_SIG_TONES
	} else if (sig_out_air(out, SIG_EV_END)) {
		n = sig_chain(sm->set.sig_hz[SIG_EV_END], sm->set.sig_ms[SIG_EV_END], SIG_EV_END, g);
#endif
	} else {
		return false;
	}
	if (board.radio->tx_tone == NULL || !chain_tone(g, n, 0)) {
		return false;
	}
	sm->roger_n = n;
	sm->roger_i = 0;
	sm->roger_lead = false;
	sm->roger_ms = now_ms != 0 ? now_ms : 1;
	return true;
}

// The next step of the tone, then its end (every poll while it runs)
static void roger_poll(radio_sm_t *sm, uint32_t now_ms)
{
	while (sm->roger_ms != 0 && now_ms - sm->roger_ms >= sm->roger_seg[sm->roger_i].ms) {
		sm->roger_ms += sm->roger_seg[sm->roger_i].ms;	// from the step's own start: no drift over the steps
		if (++sm->roger_i >= sm->roger_n) {
			tx_tone(0);
			tone_side_off();
			sm->roger_ms = 0;
			if (sm->roger_lead) {
				sm->roger_lead = false;	// the start tone is over: the transmission goes on, the microphone live
				return;
			}
			sm->view.roger = false;
			fm_unkey(sm, false, now_ms);
			return;
		}
		chain_tone(sm->roger_seg, sm->roger_n, sm->roger_i);
	}
}

static void roger_cancel(radio_sm_t *sm)
{
	if (sm->roger_ms != 0) {
		tx_tone(0);
		tone_side_off();
		sm->roger_ms = 0;
		sm->roger_lead = false;
		sm->view.roger = false;
		changed(sm);
	}
}
#else
// Without the chains: the roger beep alone, two fixed steps timed from roger_ms (no steps to keep in RAM)
static bool roger_start(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->set.roger_beep || roger_by_mdc(sm) || !tx_tone(RADIO_ROGER_HZ1)) {
		return false;
	}
	sm->roger_ms = now_ms != 0 ? now_ms : 1;
	return true;
}

// The roger beep's second tone, then its end (every poll while it runs)
static void roger_poll(radio_sm_t *sm, uint32_t now_ms)
{
	uint32_t t = now_ms - sm->roger_ms;
	if (t >= 2u * RADIO_ROGER_STEP_MS) {
		tx_tone(0);
		sm->roger_ms = 0;
		sm->view.roger = false;
		fm_unkey(sm, false, now_ms);
	} else if (t >= RADIO_ROGER_STEP_MS && t < RADIO_ROGER_STEP_MS + RADIO_POLL_MS) {
		tx_tone(RADIO_ROGER_HZ2);
	}
}

static void roger_cancel(radio_sm_t *sm)
{
	if (sm->roger_ms != 0) {
		tx_tone(0);
		sm->roger_ms = 0;
		sm->view.roger = false;
		changed(sm);
	}
}
#endif
#endif

#if CONFIG_SIG_TONES && CONFIG_FM_TX_TONES
// The start tone goes to the speaker with the board's sidetone, on air too
static bool lead_side(const radio_sm_t *sm)
{
	return board.radio->tx_tone_side != NULL && sig_local_on(sm, SIG_EV_BEGIN) &&
	       sig_out_air(sig_out(sm, SIG_EV_BEGIN), SIG_EV_BEGIN);
}

// The start tone on air in FM (sigtone.h): right after keying, the chain goes out as tone on the carrier with
// hal_radio_t.tx_tone, step by step as the roger beep does (roger_poll), and the microphone opens when it ends. Not on
// a no-beep channel, with the host's audio, or on a board with no tx_tone
static void fm_lead_start(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->host_audio || sm->view.ch.no_beep || board.radio->tx_tone == NULL ||
	    !sig_out_air(sig_out(sm, SIG_EV_BEGIN), SIG_EV_BEGIN)) {
		return;
	}
	beep_seg_t *g = sm->roger_seg;
	uint8_t n = sig_chain(sm->set.sig_hz[SIG_EV_BEGIN], sm->set.sig_ms[SIG_EV_BEGIN], SIG_EV_BEGIN, g);
	if (!chain_tone(g, n, 0)) {
		return;
	}
	sm->roger_n = n;
	sm->roger_i = 0;
	sm->roger_ms = now_ms != 0 ? now_ms : 1;
	sm->roger_lead = true;
	// On the speaker too: the modem's sidetone plays what goes on air (the speaker copy of sig_local isn't played then)
	if (lead_side(sm)) {
		board.radio->tx_tone_side(true);
	}
}
#endif

#if CONFIG_P25
// --- P25 conventional: radio_p25.c runs the engine and the voice; the transmitter is the air modes' (below) ---

static uint32_t p25_own_id(const radio_sm_t *sm)
{
#if CONFIG_DMR
	return sm->own_id;
#else
	(void)sm;
	return codeplug_dmr_id();
#endif
}

#endif

#if CONFIG_AIR
// The stored channel an air mode runs on, 0 in the VFO: its tag gives the parameters (radio_p25_params, radio_nxdn.c)
static uint16_t air_number(const radio_sm_t *sm)
{
	return sm->view.vfo ? 0u : sm->view.channel_number;
}
#endif

#if CONFIG_AIR
// --- Air-framed modes (P25, NXDN, YSF): their modules (radio_p25.c, radio_nxdn.c, radio_ysf.c) run the engine and the voice; here, when
// it runs and the transmitter, the same for each (radio_air.h). One runs at a time ---

#if CONFIG_NXDN
// NXDN is the mode whose engine runs, or the channel's when none runs
static bool nxdn_now(const radio_sm_t *sm)
{
#if CONFIG_P25
	if (radio_p25_running()) {
		return false;
	}
#endif
#if CONFIG_YSF
	if (radio_ysf_running()) {
		return false;
	}
#endif
#if CONFIG_M17
	if (radio_m17_running()) {
		return false;
	}
#endif
#if CONFIG_DSTAR
	if (radio_dstar_running()) {
		return false;
	}
#endif
	return radio_nxdn_running() || sm->view.ch.mode == RADIO_MODE_NXDN;
}
#endif

#if CONFIG_YSF
// YSF is the mode whose engine runs, or the channel's when none runs
static bool ysf_now(const radio_sm_t *sm)
{
#if CONFIG_P25
	if (radio_p25_running()) {
		return false;
	}
#endif
#if CONFIG_NXDN
	if (radio_nxdn_running()) {
		return false;
	}
#endif
#if CONFIG_M17
	if (radio_m17_running()) {
		return false;
	}
#endif
#if CONFIG_DSTAR
	if (radio_dstar_running()) {
		return false;
	}
#endif
	return radio_ysf_running() || sm->view.ch.mode == RADIO_MODE_YSF;
}
#endif

#if CONFIG_M17
// M17 is the mode whose engine runs, or the channel's when none runs
static bool m17_now(const radio_sm_t *sm)
{
#if CONFIG_P25
	if (radio_p25_running()) {
		return false;
	}
#endif
#if CONFIG_NXDN
	if (radio_nxdn_running()) {
		return false;
	}
#endif
#if CONFIG_YSF
	if (radio_ysf_running()) {
		return false;
	}
#endif
#if CONFIG_DSTAR
	if (radio_dstar_running()) {
		return false;
	}
#endif
	return radio_m17_running() || sm->view.ch.mode == RADIO_MODE_M17;
}
#endif

#if CONFIG_DSTAR
// D-STAR is the mode whose engine runs, or the channel's when none runs
static bool dstar_now(const radio_sm_t *sm)
{
	if (radio_p25_running()) {
		return false;
	}
#if CONFIG_NXDN
	if (radio_nxdn_running()) {
		return false;
	}
#endif
#if CONFIG_YSF
	if (radio_ysf_running()) {
		return false;
	}
#endif
#if CONFIG_M17
	if (radio_m17_running()) {
		return false;
	}
#endif
	return radio_dstar_running() || sm->view.ch.mode == RADIO_MODE_DSTAR;
}
#endif

static const radio_air_ops_t *air_ops(const radio_sm_t *sm)
{
	(void)sm;
#if CONFIG_DSTAR
	if (dstar_now(sm)) {
		return &radio_dstar_air;
	}
#endif
#if CONFIG_M17
	if (m17_now(sm)) {
		return &radio_m17_air;
	}
#endif
#if CONFIG_YSF
	if (ysf_now(sm)) {
		return &radio_ysf_air;
	}
#endif
#if CONFIG_NXDN
	if (nxdn_now(sm)) {
		return &radio_nxdn_air;
	}
#endif
#if CONFIG_P25
	return &radio_p25_air;
#elif CONFIG_NXDN
	return &radio_nxdn_air;
#elif CONFIG_YSF
	return &radio_ysf_air;
#else
	return &radio_m17_air;
#endif
}

static bool air_running(void)
{
	bool on = false;
#if CONFIG_P25
	on = radio_p25_running();
#endif
#if CONFIG_NXDN
	on = on || radio_nxdn_running();
#endif
#if CONFIG_YSF
	on = on || radio_ysf_running();
#endif
#if CONFIG_M17
	on = on || radio_m17_running();
#endif
#if CONFIG_DSTAR
	on = on || radio_dstar_running();
#endif
	return on;
}

#if CONFIG_P25 || CONFIG_NXDN
// The P25 or NXDN channel's talk target and the heard call's target by their contact names, as DMR names its own
// (find_name: the codeplug's contacts, a unit also the DMR ID database). Calls to all have no contact
static void air_names(radio_sm_t *sm)
{
	radio_view_t *v = &sm->view;
	uint32_t talk = 0, dst = 0;
	bool talk_unit = false, unit = false;
#if CONFIG_NXDN
	if (v->ch.mode == RADIO_MODE_NXDN) {
		talk_unit = (v->nxdn.flags & RADIO_NXDN_TALK_UNIT) != 0;
		unit = (v->nxdn.flags & RADIO_NXDN_UNIT) != 0;
		talk = talk_unit || v->nxdn.talk != 0xFFFFu ? v->nxdn.talk : 0u;
		if ((v->nxdn.flags & RADIO_NXDN_RX) != 0 && (unit || v->nxdn.dst != 0xFFFFu))
			dst = v->nxdn.dst;
	}
#endif
#if CONFIG_P25
	if (v->ch.mode == RADIO_MODE_P25) {
		talk_unit = (v->p25.flags & RADIO_P25_TALK_UNIT) != 0;
		unit = (v->p25.flags & RADIO_P25_UNIT) != 0;
		talk = v->p25.talk;
		if ((v->p25.flags & RADIO_P25_RX) != 0)
			dst = v->p25.dst;
	}
#endif
#if CONFIG_DMR
	find_name(sm, talk, !talk_unit, v->air_talk_name);
	find_name(sm, dst, !unit, v->air_dst_name);
#else
	(void)talk;
	(void)dst;
	(void)talk_unit;
	(void)unit;
	v->air_talk_name[0] = '\0';
	v->air_dst_name[0] = '\0';
#endif
}
#endif

// The engine's view into the radio view. True when it changed
static bool air_poll(radio_sm_t *sm)
{
#if CONFIG_DSTAR
	if (dstar_now(sm)) {
		return radio_dstar_poll(&sm->view.dstar);
	}
#endif
#if CONFIG_M17
	if (m17_now(sm)) {
		return radio_m17_poll(&sm->view.m17);
	}
#endif
#if CONFIG_YSF
	if (ysf_now(sm)) {
		return radio_ysf_poll(&sm->view.ysf);
	}
#endif
#if CONFIG_NXDN
	if (nxdn_now(sm)) {
		bool updated = radio_nxdn_poll(&sm->view.nxdn);
		if (updated)
			air_names(sm);
		return updated;
	}
#endif
#if CONFIG_P25
	bool updated = radio_p25_poll(&sm->view.p25);
	if (updated)
		air_names(sm);
	return updated;
#else
	return false;
#endif
}

// A call on the channel (our NAC or RAN): it shows as a reception, whether or not it plays
static bool air_rx(const radio_sm_t *sm)
{
#if CONFIG_DSTAR
	if (dstar_now(sm)) {
		return (sm->view.dstar.flags & RADIO_DSTAR_RX) != 0;
	}
#endif
#if CONFIG_M17
	if (m17_now(sm)) {
		return (sm->view.m17.flags & RADIO_M17_RX) != 0;
	}
#endif
#if CONFIG_YSF
	if (ysf_now(sm)) {
		return (sm->view.ysf.flags & RADIO_YSF_RX) != 0;
	}
#endif
#if CONFIG_NXDN
	if (nxdn_now(sm)) {
		return (sm->view.nxdn.flags & RADIO_NXDN_RX) != 0;
	}
#endif
#if CONFIG_P25
	return (sm->view.p25.flags & RADIO_P25_RX) != 0;
#else
	return false;
#endif
}

// The call on the channel plays: it passed the squelch (its talk group, unit or CAN)
static bool air_played_now(const radio_sm_t *sm)
{
#if CONFIG_DSTAR
	if (dstar_now(sm)) {
		return (sm->view.dstar.flags & RADIO_DSTAR_PLAYED) != 0;
	}
#endif
#if CONFIG_M17
	if (m17_now(sm)) {
		return (sm->view.m17.flags & RADIO_M17_PLAYED) != 0;
	}
#endif
#if CONFIG_YSF
	if (ysf_now(sm)) {
		return (sm->view.ysf.flags & RADIO_YSF_PLAYED) != 0;
	}
#endif
#if CONFIG_NXDN
	if (nxdn_now(sm)) {
		return (sm->view.nxdn.flags & RADIO_NXDN_PLAYED) != 0;
	}
#endif
#if CONFIG_P25
	return (sm->view.p25.flags & RADIO_P25_PLAYED) != 0;
#else
	return false;
#endif
}

// The talk permit and call end tones of the air modes (docs/spec/radio-features.md 4): on the speaker, never on air,
// under the same switches as DMR's (Settings > Sound), the channel's no_beep and the digital signaling tones (sig_out:
// the radio's own beep by default, else the event's chain on the speaker; docs/crucible/signaling-tones-digital.md)
#define AIR_PERMIT_MAX_MS	400u	// the hold before keying keys after this long, whatever permit_busy says

static bool air_permit_on(const radio_sm_t *sm)
{
	return CONFIG_BEEP && permit_local(sm) && !sm->view.ch.no_beep;
}

// PTT on a board whose beeps can't sound on air (CAP_BEEP_NOT_ON_AIR): the short permit now, and air_tick keys once
// it has played (as DMR's permit_hold_ms). False: key now
static bool air_hold(radio_sm_t *sm, uint32_t now_ms)
{
	if ((board.caps & CAP_BEEP_NOT_ON_AIR) == 0 || !air_permit_on(sm)) {
		return false;
	}
	permit_play(sm, BEEP_TX_PERMIT_SHORT);
	sm->air_hold_ms = now_ms != 0 ? now_ms : 1;
	return true;
}

#if CONFIG_SCAN
// What a scan stop hears of the engine's call (AIR_HEARD_*): a call of the channel's NAC or RAN is pending while its
// squelch waits for a field, a late entry's talk group (P25) or a call's VCALL (NXDN); played; or decided against
static uint8_t air_heard(const radio_sm_t *sm)
{
	bool rx = false, played = false, pending = false;
#if CONFIG_DSTAR
	if (dstar_now(sm)) {
		const radio_dstar_view_t *v = &sm->view.dstar;
		rx = (v->flags & RADIO_DSTAR_RX) != 0;
		played = (v->flags & RADIO_DSTAR_PLAYED) != 0;
		// No squelch: every call heard plays
	} else
#endif
#if CONFIG_M17
	if (m17_now(sm)) {
		const radio_m17_view_t *v = &sm->view.m17;
		rx = (v->flags & RADIO_M17_RX) != 0;
		played = (v->flags & RADIO_M17_PLAYED) != 0;
		// The CAN is in the LSF: decided when the call starts, nothing waits
	} else
#endif
#if CONFIG_YSF
	if (ysf_now(sm)) {
		const radio_ysf_view_t *v = &sm->view.ysf;
		rx = (v->flags & RADIO_YSF_RX) != 0;
		played = (v->flags & RADIO_YSF_PLAYED) != 0;
		// The DG-ID is in every FICH: decided with the first frame, nothing waits
	} else
#endif
#if CONFIG_NXDN
	if (nxdn_now(sm)) {
		const radio_nxdn_view_t *v = &sm->view.nxdn;
		rx = (v->flags & RADIO_NXDN_RX) != 0;
		played = (v->flags & RADIO_NXDN_PLAYED) != 0;
		pending = (v->flags & RADIO_NXDN_ENC) == 0 && v->src == 0;	// no VCALL yet: nothing decided
	} else
#endif
	{
#if CONFIG_P25
		const radio_p25_view_t *v = &sm->view.p25;
		rx = (v->flags & RADIO_P25_RX) != 0;
		played = (v->flags & RADIO_P25_PLAYED) != 0;
		// Only a late entry waits (the header gives the talk group): its link control isn't in while src is 0
		pending = (v->flags & (RADIO_P25_ENC | RADIO_P25_LATE)) == RADIO_P25_LATE && v->src == 0;
#endif
	}
	return !rx ? AIR_HEARD_NONE : played ? AIR_HEARD_PLAYED : pending ? AIR_HEARD_PENDING : AIR_HEARD_OTHER;
}
#endif

#if CONFIG_M17
// The radio name M17's callsign falls back to (m17-codeplug.md 3): the DMR settings hold it, so none without DMR
#if CONFIG_DMR
#define M17_RADIO_NAME(sm)	((sm)->radio_name)
#else
#define M17_RADIO_NAME(sm)	((const char *)NULL)
#endif
#endif

// Digital monitor for the air modes: the hear all latch on this channel (it ends when the channel changes, as on DMR),
// or carried by a scan; told to NXDN and P25 before they take their parameters
static void air_hear_all(radio_sm_t *sm)
{
	bool on = false;
#if CONFIG_DMR
	if (sm->hear_all_latch && (sm->latch_vfo != sm->view.vfo || sm->latch_ch != sm->view.channel_number)) {
		sm->hear_all_latch = false;
	}
	on = radio_dmon_mode(&sm->view.ch) && hear_all_on(sm);
	sm->view.dmr.hear_all_latch = on;
#endif
	on = on || mode_searching(sm);	// a mode search: any NAC, RAN or CAN
#if CONFIG_NXDN
	radio_nxdn_monitor(on);
#endif
#if CONFIG_P25
	radio_p25_monitor(on);
#endif
#if CONFIG_M17
	radio_m17_monitor(on);
#endif
	(void)on;
}

#if CONFIG_P25
// A P25 receiver start the provider refused while the modem was still busy letting go of the last mode (the DMR
// stack's end of transmission, FM receive audio: HR_C7000 air_take, the HR_C6000 glue's transmission check, a sample
// tap's rx_start) is tried again on the same tune, every RADIO_P25_OPEN_RETRY_MS up to RADIO_P25_OPEN_RETRIES times,
// instead of leaving the channel deaf until the next tune. Its p25-retry-rx-open source is in CREDITS.md
#define RADIO_P25_OPEN_RETRY_MS		50u
#define RADIO_P25_OPEN_RETRIES		10u

static bool p25_start(radio_sm_t *sm)
{
	bool ok = radio_p25_begin(&sm->view.ch, air_number(sm), p25_own_id(sm));

	radio_p25_poll(&sm->view.p25);
	air_names(sm);
	return ok;
}

// Radio tick, while a retry is pending. A new tune (tune), leaving the air mode (air_stop), the hotspot or the bench
// taking the modem, or an engine started another way ends it: the start it retries belonged to the receiver as it
// was. PTT held or a transmission on air only pauses it: a press refused because P25 had not started yet must not
// leave this tune deaf. The tries left stay as they were, and the next one comes a full interval after the release
static void p25_open_retry(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->view.ch.mode != RADIO_MODE_P25 || sm->board_mode != RADIO_MODE_DMR || sm->hotspot ||
	    BENCH_HELD(sm) || air_running()) {
		sm->p25_open_tries = 0;
		return;
	}
	if (sm->ptt || sm->view.state == RS_TX) {
		sm->p25_open_ms = now_ms;
		return;
	}
	if (now_ms - sm->p25_open_ms < RADIO_P25_OPEN_RETRY_MS)
		return;
	sm->p25_open_ms = now_ms;
	sm->p25_open_tries--;
	if (p25_start(sm)) {
		sm->p25_open_tries = 0;
		outputs(sm);
		changed(sm);
	}
}
#endif

// On an air mode's channel, the board in its digital mode and tuned: the engine starts (dmr_end stopped any before)
static void air_begin(radio_sm_t *sm)
{
#if CONFIG_P25
	sm->p25_open_tries = 0;
#endif
	air_hear_all(sm);
#if CONFIG_DSTAR
	if (sm->view.ch.mode == RADIO_MODE_DSTAR) {
		radio_dstar_begin(&sm->view.ch, air_number(sm));
		radio_dstar_poll(&sm->view.dstar);
		return;
	}
#endif
#if CONFIG_M17
	if (sm->view.ch.mode == RADIO_MODE_M17) {
		radio_m17_begin(&sm->view.ch, air_number(sm), M17_RADIO_NAME(sm));
		radio_m17_poll(&sm->view.m17);
		return;
	}
#endif
#if CONFIG_YSF
	if (sm->view.ch.mode == RADIO_MODE_YSF) {
		radio_ysf_begin(&sm->view.ch, air_number(sm), sm->radio_name);
		radio_ysf_poll(&sm->view.ysf);
		return;
	}
#endif
#if CONFIG_NXDN
	if (sm->view.ch.mode == RADIO_MODE_NXDN) {
		radio_nxdn_begin(&sm->view.ch, air_number(sm));
		radio_nxdn_poll(&sm->view.nxdn);
		air_names(sm);
		return;
	}
#endif
#if CONFIG_P25
	// A provider that can't carry P25 at all (no fit) is not retried: only a busy one
	if (!p25_start(sm) && radio_p25_fits()) {
		sm->p25_open_tries = RADIO_P25_OPEN_RETRIES;
		sm->p25_open_ms = sm->led_now;
	}
#endif
}

// The air modes stop (leaving them, or something else takes the modem): the engine closes, which cuts a
// transmission, and the transmitter goes off. Called from dmr_end, so every path that takes the modem stops them too
static void air_stop(radio_sm_t *sm)
{
#if CONFIG_P25
	sm->p25_open_tries = 0;
	radio_p25_end();
#endif
#if CONFIG_NXDN
	radio_nxdn_end();
#endif
#if CONFIG_YSF
	radio_ysf_end();
#endif
#if CONFIG_M17
	radio_m17_end();
#endif
#if CONFIG_DSTAR
	radio_dstar_end();
#endif
	if (sm->air_keyed) {
		sm->air_keyed = false;
		hw_tx_off();
	}
	sm->air_tx = false;
	sm->air_permit_due = sm->air_played = false;
	sm->air_hold_ms = 0;
#if CONFIG_P25_TRUNK
	sm->p25_req = sm->p25_talk = false;
#endif
#if CONFIG_P25
	sm->view.p25.flags = 0;
	sm->view.p25.tx = AIR_TX_IDLE;
	sm->view.p25.trunk = RADIO_P25_TRUNK_OFF;
#endif
#if CONFIG_NXDN
	sm->view.nxdn.flags &= (uint8_t)~(RADIO_NXDN_ON | RADIO_NXDN_RX | RADIO_NXDN_PLAYED);
	sm->view.nxdn.tx = AIR_TX_IDLE;
#endif
#if CONFIG_YSF
	sm->view.ysf.flags &= (uint8_t)~(RADIO_YSF_ON | RADIO_YSF_RX | RADIO_YSF_PLAYED);
	sm->view.ysf.tx = AIR_TX_IDLE;
#endif
#if CONFIG_M17
	sm->view.m17.flags &= (uint8_t)~(RADIO_M17_ON | RADIO_M17_RX | RADIO_M17_PLAYED);
	sm->view.m17.tx = AIR_TX_IDLE;
#endif
#if CONFIG_DSTAR
	sm->view.dstar.flags &= (uint8_t)~(RADIO_DSTAR_ON | RADIO_DSTAR_RX | RADIO_DSTAR_PLAYED);
#endif
}

// PTT on an air mode's channel, tx_check passed: the header queued, the transmitter keyed at the channel's power, the
// provider started (hal_air.h: it keys only inside that). A refusal after the engine began ends at its AIR_TX_DONE
// in air_tick, which switches off
static void air_key(radio_sm_t *sm, uint32_t now_ms, uint32_t hz)
{
	static const subtone_t none = { TONE_NONE, 0 };
	const radio_air_ops_t *o = air_ops(sm);

	if (!o->running()) {
		deny(sm, TXDENY_REFUSED);	// no engine on this board (no provider, no fit, no memory)
		return;
	}
	if (o->no_tx != NULL && o->no_tx()) {
		deny(sm, TXDENY_AIR_NO_TX);	// the provider receives this profile only
		return;
	}
	if (board.modem_version_unsupported != NULL && board.modem_version_unsupported()) {
		deny(sm, TXDENY_MODEM_VERSION);
		return;
	}
	bool primed = o->tx_prepare();
	sm->air_tx = o->tx_state() != AIR_TX_IDLE;
	// Not a WIRES-X command (no PTT), nor where the permit played before keying
	sm->air_permit_due = sm->ptt && (board.caps & CAP_BEEP_NOT_ON_AIR) == 0;
	if (!primed) {
		o->tx_abort();
		deny(sm, TXDENY_REFUSED);
		return;
	}
	sm->view.state = RS_TX;		// speaker off, red LED on, before keying
	sm->view.tx_auto = false;
	sm->view.last_tx_ms = now_ms != 0 ? now_ms : 1;
	sm->view.tx_deny = TXDENY_NONE;
	sm->view.tx_elapsed_ms = 0;
	sm->tx_start_ms = now_ms;
	outputs(sm);
	if (!key_tx(sm, hz, RADIO_BW_12K5, sm->view.power, &none, false)) {
		o->tx_abort();
		deny(sm, board_refusal(sm, hz));
		return;
	}
	sm->air_keyed = true;
#if CONFIG_P25 && CONFIG_IMBE
	if (sm->view.ch.mode == RADIO_MODE_P25)
		radio_p25_mic_gain_apply();
#endif
	if (!o->tx_go()) {
		deny(sm, TXDENY_REFUSED);	// AIR_TX_DONE already: the tick switches off
		return;
	}
	air_poll(sm);			// the engine's transmit state in the view now, not at the next tick
	changed(sm);
}

// The settings sent while it transmitted (RREQ_P25_SET, RREQ_NXDN_SET, RREQ_YSF_SET): the engine takes them now
static void air_apply(radio_sm_t *sm)
{
	air_hear_all(sm);
#if CONFIG_DSTAR
	if (dstar_now(sm)) {
		radio_dstar_apply(&sm->view.ch, air_number(sm));	// every call plays; the route is PTT's
		return;
	}
#endif
#if CONFIG_M17
	if (m17_now(sm)) {
		radio_m17_apply(&sm->view.ch, air_number(sm), M17_RADIO_NAME(sm));
		return;
	}
#endif
#if CONFIG_YSF
	if (ysf_now(sm)) {
		radio_ysf_apply(&sm->view.ch, air_number(sm), sm->radio_name);
		return;
	}
#endif
#if CONFIG_NXDN
	if (nxdn_now(sm)) {
		radio_nxdn_apply(&sm->view.ch, air_number(sm));
		return;
	}
#endif
#if CONFIG_P25
	radio_p25_apply(&sm->view.ch, air_number(sm), p25_own_id(sm));
#endif
}
#endif

#if CONFIG_P25_TRUNK
// --- P25 trunked (docs/spec/p25-trunking.md 7): PTT asks the follower for a voice channel; it keys there on the grant.
// Between calls the follower's inbound bursts (registration, affiliation, requests) go out on the control channel's
// inbound frequency through the same engine and checks ---

// PTT on a trunked channel, tx_check passed
static void p25t_ptt(radio_sm_t *sm)
{
	uint8_t why = radio_p25_trunk_ptt(true);
	if (why != RADIO_TRUNK_WHY_NONE) {
		sm->view.p25.twhy = why;	// (the next poll keeps it)
		deny(sm, TXDENY_TRUNK);
		return;
	}
	sm->p25_req = true;
	changed(sm);
}

// A frequency the follower gives us to transmit on: the board's transmit bands, and no listen-only band
static bool p25t_tx_ok(uint32_t hz)
{
	return hz != 0 && board_in_band(hz, true) && !radio_listen_band(hz);
}

// One inbound block: the transmit checks a channel's PTT has (the inhibit, the battery, a hardware option, the band),
// then keyed for the burst alone. The view stays idle (no red LED, no TX timer); air_tick switches off at its end
static void p25t_burst(radio_sm_t *sm, uint32_t hz)
{
	static const subtone_t none = { TONE_NONE, 0 };

	if (sm->set.tx_inhibit || !p25t_tx_ok(hz) || board_hwopt_pending() != NULL || sm->batt.level == BATT_CRITICAL ||
	    sm->view.ch.rx_only) {
		radio_p25_trunk_burst_drop();
		return;
	}
	if (!radio_p25_trunk_burst_start()) {
		radio_p25_tx_abort();
		sm->air_tx = radio_p25_tx_state() != AIR_TX_IDLE;
		return;
	}
	sm->air_tx = true;
	if (!key_tx(sm, hz, RADIO_BW_12K5, sm->view.power, &none, false)) {
		radio_p25_tx_abort();		// AIR_TX_DONE follows: air_tick clears it
		return;
	}
	sm->air_keyed = true;
	radio_p25_trunk_burst_go();
}

// Every tick on a trunked channel: a request's grant keys the transmitter, its failure denies; bursts between calls.
// noinline: inlined, its locals (the keying's) land in the tick's frame and, with link time optimization, in the radio
// task's own, which is under the task's deepest path
static void __attribute__((noinline)) p25t_tick(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->p25_req && !sm->air_tx) {
		uint32_t hz = 0;
		uint8_t r = radio_p25_trunk_talk(&hz);
		if (r == RADIO_P25T_GO) {
			sm->p25_req = false;
			if (!sm->ptt) {
				radio_p25_trunk_talk_end();	// released meanwhile
			} else if (!p25t_tx_ok(hz)) {
				radio_p25_trunk_talk_end();
				deny(sm, TXDENY_BAND);
			} else {
				sm->p25_talk = true;
				air_key(sm, now_ms, hz);
				if (!sm->air_tx) {
					sm->p25_talk = false;	// refused before the engine began: no AIR_TX_DONE to end it
					radio_p25_trunk_talk_end();
				}
			}
			changed(sm);
		} else if (r == RADIO_P25T_FAIL) {
			sm->p25_req = false;
			radio_p25_trunk_ptt(false);
			radio_p25_poll(&sm->view.p25);	// its twhy now
			if (sm->ptt) {
				deny(sm, TXDENY_TRUNK);
			}
			changed(sm);
		}
	}
	if (!sm->air_tx && sm->view.state != RS_TX) {
		uint32_t hz = radio_p25_trunk_burst_hz();
		if (hz != 0) {
			p25t_burst(sm, hz);
		}
	}
}
#endif

#if CONFIG_AIR
// Every tick while an air mode's engine runs: its view, the end of a transmission, the receive state
static void air_tick(radio_sm_t *sm, uint32_t now_ms)
{
	const radio_air_ops_t *o = air_ops(sm);

	if (air_poll(sm)) {
		changed(sm);
	}
	if (sm->air_permit_due && sm->air_tx && o->tx_state() == AIR_TX_ON) {
		sm->air_permit_due = false;	// the voice goes on air
		if (air_permit_on(sm)) {
			permit_play(sm, BEEP_TX_PERMIT);
		}
	}
	if (sm->air_tx && o->tx_state() == AIR_TX_DONE) {
		sm->air_permit_due = false;
		bool failed = o->tx_failed();
		if (sm->air_keyed) {
			sm->air_keyed = false;
			hw_tx_off();
		}
		o->tx_clear();
		sm->air_tx = false;
#if CONFIG_P25_TRUNK
		if (sm->p25_talk) {
			sm->p25_talk = false;
			radio_p25_trunk_talk_end();	// back to the control channel
		}
#endif
		air_apply(sm);
		if (sm->view.state == RS_TX) {
			fm_tx_end(sm, true, now_ms);	// (the transmitter is off already)
			if (failed) {
				if (sm->ptt)
					deny(sm, TXDENY_REFUSED);	// the provider's path stopped: no new key-up until released
			} else if (sm->ptt) {
				sm->ptt = false;	// pressed again while the last one ended: a new transmission
				ptt_down(sm, now_ms, false);
			}
		}
		changed(sm);
	}
#if CONFIG_P25_TRUNK
	if (radio_p25_trunked()) {
		p25t_tick(sm, now_ms);
	}
#endif
	if (sm->air_hold_ms != 0 && !sm->air_tx) {
		uint32_t held = now_ms - sm->air_hold_ms;
		if ((held >= PERMIT_HOLD_MIN_MS && !permit_busy()) || held >= AIR_PERMIT_MAX_MS) {
			sm->air_hold_ms = 0;	// the permit has played: key (PTT let go meanwhile ended the hold)
			air_key(sm, now_ms, sm->view.ch.tx_hz);
			changed(sm);
		}
	}
	if (sm->air_tx || sm->view.state == RS_TX || sm->view.state == RS_TX_DENIED) {
		return;
	}
	// A call on our NAC or RAN shows as a reception; its voice plays only if it passes the squelch (PLAYED)
	bool rx = air_rx(sm);
	if (rx && sm->view.state == RS_IDLE) {
		sm->view.state = RS_RX;
		sm->air_played = false;
		activity(sm, now_ms);
		changed(sm);
	} else if (!rx && sm->view.state == RS_RX) {
		end_reception(sm, now_ms);
		if (sm->air_played) {
			idle_play(sm);	// a call we played ended (the call end switch is in beep())
		}
#if CONFIG_VOICE_PROMPTS
		if (sm->air_played) {
			say_caller_take(sm, now_ms);
		}
#endif
		sm->air_played = false;
		changed(sm);
	}
	if (rx && sm->view.state == RS_RX && air_played_now(sm)) {
		sm->air_played = true;
	}
	outputs(sm);
}

// The TX timer and the time-out while an air mode's transmission runs (radio_sm_poll)
static void air_poll_tx(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->view.state != RS_TX || !sm->air_tx) {
		return;
	}
	tx_timer(sm, now_ms);
	if (sm->view.tot_s != 0 && sm->view.tx_elapsed_ms >= (uint32_t)sm->view.tot_s * 1000) {
		const radio_air_ops_t *o = air_ops(sm);	// a typed pointer: the stack check follows its calls
		o->tx_abort();	// cut at once; AIR_TX_DONE follows and air_tick switches off
		if (sm->ptt) {
			deny(sm, TXDENY_TIMEOUT);	// until PTT is released
		}
	}
}
#endif

static void ptt_down(radio_sm_t *sm, uint32_t now_ms, bool operator_ptt)
{
	if (sm->ptt) {
		return;
	}
#if CONFIG_DMR_TRUNK
	if (sm->t3_fb == 2) {
		t3_to_fallback(sm, now_ms);	// looking for the TSCC from the fallback channel: PTT talks on the fallback
	}
#endif
	aprs_rf_abort(sm, now_ms);	// back on the channel first: PTT talks there
	activity(sm, now_ms);
	roam_cancel(sm, now_ms);	// PTT transmits on the site the user saw before a roaming search
#if CONFIG_FM_TX_TONES
	if (sm->roger_ms != 0 && sm->view.state == RS_TX) {
		roger_cancel(sm);	// pressed again during the roger beep: the transmission goes on
		sm->ptt = true;
		return;
	}
#endif
#if CONFIG_MDC1200
	if (sm->mdc_phase == MDC_POST && sm->view.state == RS_TX) {
		mdc_cancel(sm);		// pressed again during the ID at the end: the transmission goes on
		sm->ptt = true;
		return;
	}
#endif
#if CONFIG_SUBTONE
	if (sm->tail_ms != 0 && sm->view.state == RS_TX) {
		tail_cancel(sm);	// pressed again during the tail: the transmission goes on
		sm->ptt = true;
		return;
	}
	sm->tail_ms = 0;	// a transmission that ended some other way (tx_off() ended its tail)
	sm->view.tx_released = false;
#endif
#if CONFIG_SCAN
#if CONFIG_DUAL_WATCH
	if (dual_running(sm)) {
		dual_talk(sm, now_ms);
	} else
#endif
	if (scan_on(&sm->scan)) {
		// On a signal: talk back on it. Still searching: back to the start channel
		bool on_signal = sm->scan.phase == SCAN_PH_HOLD || sm->scan.phase == SCAN_PH_RESUME;
		scan_stop(sm, !on_signal, now_ms);
	}
#endif
	sm->ptt = true;
	sm->tot_warned = false;
	sm->view.tot_warning = false;
	if (sm->hotspot) {
		deny(sm, TXDENY_HOTSPOT);	// the host link transmits for the hotspot; PTT does nothing until it ends
		return;
	}
#if CONFIG_AIR_RAW
	if (sm->air_bench) {
		deny(sm, TXDENY_BENCH);	// the air interface bench transmits; PTT does nothing until it ends
		return;
	}
#endif
#if CONFIG_DMR && CONFIG_SFR
	if (sm->sfr_rpt) {
		deny(sm, TXDENY_SFR_RPT);	// the repeater keys for the calls it repeats
		return;
	}
#endif
	bool was_rx = sm->view.state == RS_RX;
	uint8_t reason = tx_check(sm);	// before the reception ends: busy channel lockout asks if the squelch is open
	end_reception(sm, now_ms);

	if (reason != TXDENY_NONE) {
		if (reason == TXDENY_INHIBIT && !sm->set.tx_inhibit) {
			tx_limit_refused(sm->view.ch.tx_hz);	// counted here: tx_check is also a plain test elsewhere
		}
		sm->deny_rx = reason == TXDENY_BUSY && was_rx && sm->view.ch.mode == RADIO_MODE_FM;
		deny(sm, reason);
		return;
	}
#if CONFIG_DMR
#if CONFIG_DMR_TRUNK
	if (t3_ptt_down(sm, now_ms)) {
		return;
	}
#endif
	if (sm->view.ch.mode == RADIO_MODE_DMR) {
		dmr_ptt_down(sm, now_ms, operator_ptt);
		return;
	}
#endif
#if CONFIG_NXDN
	if (sm->view.ch.mode == RADIO_MODE_NXDN && !sm->codec) {
		deny(sm, TXDENY_NO_CODEC);	// its voice is the DMR vocoder's
		return;
	}
#endif
#if CONFIG_YSF
	if (sm->view.ch.mode == RADIO_MODE_YSF && !sm->codec) {
		deny(sm, TXDENY_NO_CODEC);	// its voice is the DMR vocoder's
		return;
	}
	if (sm->view.ch.mode == RADIO_MODE_YSF && (sm->view.ysf.flags & RADIO_YSF_NO_CALL) != 0) {
		deny(sm, TXDENY_NO_ID);		// no callsign to send (docs/spec/ysf.md 5)
		return;
	}
#endif
#if CONFIG_M17
	if (sm->view.ch.mode == RADIO_MODE_M17 && (sm->view.m17.flags & RADIO_M17_NO_CALL) != 0) {
		deny(sm, TXDENY_NO_ID);		// no callsign to send (docs/spec/m17-codeplug.md 3)
		return;
	}
#endif
#if CONFIG_AIR
	if (air_mode(sm->view.ch.mode)) {
#if CONFIG_P25_TRUNK
		if (radio_p25_trunked()) {
			p25t_ptt(sm);		// the grant keys it (p25t_tick)
			return;
		}
#endif
		if (!sm->air_tx && !air_hold(sm, now_ms)) {
			air_key(sm, now_ms, sm->view.ch.tx_hz);
		}		// else the last transmission is still ending, or the permit plays: air_tick keys
		return;
	}
#endif
#if CONFIG_NET_USRP
	// The host's audio replaces the microphone: never key without a way to send it
	const hal_audio_tap_t *tap = board.audio_tap;
	if (sm->host_audio && (tap == NULL || tap->fm_tx_inject == NULL)) {
		deny(sm, TXDENY_MODE);
		return;
	}
#endif
#if CONFIG_MDC1200_RX
	mdc_rx_stop(sm);		// the receive audio path goes back before the transmitter takes the modem
#endif
	sm->view.state = RS_TX;		// speaker off, red LED on, before keying
	sm->view.tx_auto = false;
	sm->view.last_tx_ms = now_ms != 0 ? now_ms : 1;
	sm->view.tx_deny = TXDENY_NONE;
	sm->view.tx_elapsed_ms = 0;
	sm->tx_start_ms = now_ms;
	outputs(sm);
	const channel_t *ch = &sm->view.ch;
	if (!key_tx(sm, ch->tx_hz, (radio_bw_t)ch->bw, sm->view.power, &ch->tx_tone, operator_ptt)) {
		deny(sm, board_refusal(sm, ch->tx_hz));
		return;
	}
#if CONFIG_PA_LEVEL_GUIDE
	// A calibration carrier has no lead signaling. The trial guard also enforces the transmit time-out.
	if (sm->view.pa_trial == RADIO_PA_KEYED) {
		uint32_t limit_ms = (uint32_t)sm->view.tot_s * 1000u;
		if (limit_ms != 0u && limit_ms < sm->pa_deadline - now_ms)
			sm->pa_deadline = now_ms + limit_ms;
		return;
	}
#endif
#if CONFIG_NET_USRP
	// The board ends the injection itself at tx_off() / rx()
	if (sm->host_audio && !tap->fm_tx_inject(audio_mux_fm_pull, AUDIO_TAP_VOICE)) {
		hw_tx_off();
		deny(sm, TXDENY_MODE);
		return;
	}
#endif
	// The start of transmission tone on the speaker. CAP_BEEP_NOT_ON_AIR is about the DMR engine closing the audio path
	// while it transmits; the FM transmitter doesn't, so the speaker copy plays on every board
	bool side = false;
#if CONFIG_FM_TX_TONES && CONFIG_SIG_TONES
	side = !sm->host_audio && board.radio->tx_tone != NULL && lead_side(sm);	// the sidetone plays it
#endif
	if (!side && sig_local_on(sm, SIG_EV_BEGIN)) {
		sig_local(sm, SIG_EV_BEGIN);
	}
#if CONFIG_FM_TX_TONES && CONFIG_SIG_TONES
	fm_lead_start(sm, now_ms);	// and on air
#endif
#if CONFIG_MDC1200
	sm->mdc_phase = mdc_wanted(sm, CODEPLUG_ANI_PRE) ? MDC_PRE_WAIT : MDC_OFF;	// mdc_poll sends it
#endif
	changed(sm);
}

#if CONFIG_SATELLITE_TLE && CONFIG_FM_TX_TONES
static void satellite_arm(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->satellite_session || !sm->satellite_view.tracking ||
	    sm->view.ch.mode != RADIO_MODE_FM ||
	    sm->view.state == RS_TX || sm->view.state == RS_TX_DENIED || sm->ptt || sm->hotspot || sm->host_audio ||
	    sm->view.scan != 0u || board.radio->tx_tone == NULL) {
		beep(sm, BEEP_ERROR);
		return;
	}
	subtone_t normal_tone = sm->view.ch.tx_tone;
	sm->view.ch.tx_tone = (subtone_t){ TONE_CTCSS, 744u };
	ptt_down(sm, now_ms, false);
	sm->view.ch.tx_tone = normal_tone;
	if (sm->view.state != RS_TX || !sm->ptt) {
		ptt_release(sm, false, now_ms);
		return;
	}
	sm->satellite_arm_active = true;
	sm->satellite_arm_end_ms = now_ms + 2000u;
}
#endif

// roger: send the roger beep (if set) before unkeying
static void ptt_release(radio_sm_t *sm, bool roger, uint32_t now_ms)
{
	if (!sm->ptt) {
		return;
	}
#if CONFIG_SATELLITE_TLE && CONFIG_FM_TX_TONES
	sm->satellite_arm_active = false;
	sm->satellite_arm_end_ms = 0u;
#endif
	sm->ptt = false;
	activity(sm, now_ms);
	if (sm->host_audio) {
		roger = false;		// the host sends its own audio, tones included
	}
#if CONFIG_P25_TRUNK
	if (radio_p25_trunked()) {
		radio_p25_trunk_ptt(false);	// a request not granted yet is dropped
		sm->p25_req = false;
	}
#endif
#if CONFIG_AIR
	sm->air_hold_ms = 0;
	if (sm->air_tx && sm->view.state == RS_TX) {
		const radio_air_ops_t *o = air_ops(sm);
		o->tx_stop();	// the frame on air is finished and the end sent; air_tick ends it at done
		return;
	}
#endif
#if CONFIG_DMR
	if (sm->dmr_running) {
		dmr_call_ptt(false);
		dmr_call_poll(now_ms);
		if (sm->view.state == RS_TX) {
			dmr_follow(sm, now_ms);	// on air until the superframe ends and the modem reports TX done
			return;
		}
	}
	bool keyed = sm->dmr_keyed;	// the DMR keying stays armed until the stack lets go (dmr_follow)
#else
	bool keyed = false;
#endif
	dtmf_cancel(sm, now_ms);	// before the roger beep: the board never mixes the two
#if CONFIG_FM_TX_TONES
	roger_cancel(sm);	// let go during the start tone on air: it ends here (the end tone is next)
	sm->burst_timed = sm->burst_held = sm->burst_key_owned = false;
	sm->burst_ms = sm->burst_end_ms = 0;
	if (sm->view.tone_burst) {
		roger = false;	// releasing PTT during a burst ends the transmission
		tx_tone(0);
		sm->view.tone_burst = false;
	}
	sm->burst_keyed = false;
#endif
#if CONFIG_MDC1200
	// The user let go (not a time-out or a tone burst's end): the ID at the end goes out before the roger beep. An
	// ID at the start that hadn't finished is dropped
	mdc_cancel(sm);
	if (roger && !keyed && sm->view.state == RS_TX && mdc_wanted(sm, CODEPLUG_ANI_POST) &&
			mdc_send(sm, MDC1200_ARG_PTT_POST, MDC_POST, now_ms)) {
		changed(sm);
		return;		// mdc_poll goes on from here
	}
#endif
	fm_released(sm, roger, keyed, now_ms);
}

// PTT is up and nothing else is on the air: the roger beep (roger, and the setting), then the tail and the carrier
// off
static void fm_released(radio_sm_t *sm, bool roger, bool keyed, uint32_t now_ms)
{
#if CONFIG_FM_TX_TONES
	if (roger && !keyed && sm->view.state == RS_TX && sm->view.ch.mode == RADIO_MODE_FM && roger_start(sm, now_ms)) {
		sm->view.roger = true;
		changed(sm);
		return;		// roger_poll unkeys
	}
#else
	(void)roger;
#endif
	fm_unkey(sm, keyed, now_ms);
#if CONFIG_SATELLITE_TLE
	satellite_apply_pending(sm, now_ms);
#endif
}

static void ptt_up(radio_sm_t *sm, uint32_t now_ms)
{
#if CONFIG_DMR_TRUNK
	t3_ptt_up(sm, now_ms);
#endif
	ptt_release(sm, true, now_ms);
}

// --- Hotspot mode (core/hotspot drives the modem; hotspot_radio_ops_t in radio_task.c posts these) ---

bool radio_sm_hotspot_freq_ok(uint32_t rx_hz, uint32_t tx_hz)
{
#if CONFIG_AM_RX
	if (radio_am_tx_refused(tx_hz)) {
		return false;	// never a transmitter in the air band
	}
#endif
#if CONFIG_BCAST_FM
	if (radio_bcast_tx_refused(tx_hz)) {
		return false;	// nor in the broadcast band
	}
#endif
	return rx_hz != 0 && tx_hz != 0 && board_in_band(rx_hz, false) && board_in_band(tx_hz, true);
}

uint8_t radio_sm_hotspot_power(uint8_t rf_level, uint8_t own)
{
	if (board.power_count == 0) {
		return 0;
	}
	if (rf_level == RADIO_HS_RF_OWN) {
		return own < board.power_count ? own : board.power_count - 1u;
	}
	return (uint8_t)(((uint32_t)rf_level * (board.power_count - 1u) + 127u) / 255u);
}

#if CONFIG_DMR
// Per-burst keying stays armed on the hotspot's TX frequency: the modem keys each burst the host sends. A board whose
// keying takes the receiver (dmr_tx_deaf) is keyed only while the modem transmits, so the hotspot hears in between
static void hotspot_arm(radio_sm_t *sm)
{
	static const subtone_t none = { TONE_NONE, 0 };
	// Without the hotspot nothing sets sm->hotspot (radio_hotspot.c posts the requests): the compiler drops the rest
	if (!CONFIG_HOTSPOT || !sm->hotspot || sm->hs_tx_hz == 0) {
		return;
	}
	bool want = !board.radio->dmr_tx_deaf || board.dmr->is_transmitting();
#if RADIO_SM_CW
	if (sm->cw_phase != 0) {
		return;		// armed again when the CW ID ends
	}
#endif
	// Already keyed (a new power level while armed): unkey first. A board's tx() starts a keying from receive; called
	// again under one it reprograms the synthesizer and the RF switches while a burst may hold the PA on (where a
	// board's RF task sleeps between a burst's PA-on and PA-off, a split frequency's RX word could land mid-burst).
	// tx_off waits for the burst in flight and the hotspot listens through the gap. Not while the modem transmits: a
	// board's tx_off may end that transmission (the split TX half's outbound stops for good), so the new level waits
	// for its end (radio_sm_poll). A hold (TX inhibit, a critical battery) drops the keying at once all the same
	bool was = sm->dmr_keyed;
	if (was) {
		if (!tx_held(sm) && board.dmr != NULL && board.dmr->is_transmitting()) {
			sm->hs_power_due = true;
			return;
		}
		sm->dmr_keyed = false;
		hw_tx_off();
	}
	sm->hs_power_due = false;
	if (!want) {
		if (was) {
			hw_rx(sm->hs_rx_hz, RADIO_BW_12K5, &none);
		}
		return;
	}
	sm->dmr_keyed = key_tx(sm, sm->hs_tx_hz, RADIO_BW_12K5, sm->hs_power, &none, false);
	if (was && !sm->dmr_keyed) {
		hw_rx(sm->hs_rx_hz, RADIO_BW_12K5, &none);	// refused now (TX inhibit): not left armed
	}
}

// A hotspot on the radio's own power (the host's RF level left at its default) follows the radio's power level
static void hotspot_follow_power(radio_sm_t *sm)
{
	if (CONFIG_HOTSPOT && sm->hotspot && sm->hs_rf_level == RADIO_HS_RF_OWN && sm->hs_power != sm->view.power) {
		sm->hs_power = sm->view.hs_power = sm->view.power;
		hotspot_arm(sm);
	}
}

#if RADIO_SM_CW
// --- CW IDs: the hotspot's (SEND_CWID, docs/spec/mmdvm-protocol.md 2.11; the hotspot is idle, mmdvm.c accepts it only
// then) and the standalone SFR repeater's (CONFIG_SFR_CWID, docs/spec/sfr.md 4, CW ID). The DMR keying is released, the
// board goes to FM and keys a carrier on the TX frequency, the board's TX tone is keyed in Morse (core/radio/morse.c)
// at the settings' speed, then FM is left: set_mode(DMR) sets up the modem again (gotcha 8.13), the receiver goes
// back to the RX frequency and the hotspot's keying is armed again, or the repeater role starts again ---

#define CW_LEAD_MS		150	// carrier up before the first element
#define CW_TAIL_MS		150	// and after the last
#define CW_TONE_MIN_HZ		300
#define CW_TONE_MAX_HZ		3000
enum { CW_OFF = 0, CW_KEYING, CW_TAIL };

static void cw_key(radio_sm_t *sm, bool down)
{
	sm->cw_key = down;
	if (board.radio->tx_tone_key != NULL && board.radio->tx_tone_key(down)) {
		return;
	}
	board.radio->tx_tone(down ? sm->cw_tone_hz : 0);
}

static void cw_ended(radio_sm_t *sm, bool sent, uint32_t ms)
{
	(void)ms;
#if CONFIG_SFR_CWID
	if (sm->cw_sfr) {
		if (sent) {
			sm->view.dmr.sfr_cwid_sent++;
		} else {
			sm->view.dmr.sfr_cwid_cut++;
		}
		sm->cw_sfr = false;
		sm->view.dmr.sfr_cw = false;
		changed(sm);
		return;
	}
#endif
#if CONFIG_HOTSPOT
	radio_hs_cw_ended(sent, ms);
#endif
}

// FM off again, the hotspot's or the repeater's DMR set-up back
static void cw_restore(radio_sm_t *sm)
{
	static const subtone_t none = { TONE_NONE, 0 };
	board.radio->tx_tone(0);
	hw_tx_off();
	sm->cw_phase = CW_OFF;
	sm->cw_key = false;
	sm->board_mode = RADIO_MODE_DMR;
	board.radio->set_mode(RADIO_MODE_DMR);
#if CONFIG_SFR_CWID
	if (sm->cw_sfr) {
		hw_rx(sm->view.ch.rx_hz, RADIO_BW_12K5, &none);
		dmr_begin(sm);		// the role again (sfr_rpt still set; cw_sfr keeps the ID schedule), or the call
					// stack if the radio may not transmit now
		outputs(sm);
		return;
	}
#endif
	if (sm->hs_rx_hz != 0) {
		hw_rx(sm->hs_rx_hz, RADIO_BW_12K5, &none);
	}
	hotspot_arm(sm);
	outputs(sm);
}

// The carrier up in FM on hz and the text queued after the lead-in: the keying speed, 0 if the board refused
static uint8_t cw_begin(radio_sm_t *sm, uint32_t hz, uint8_t power, const char *text, uint8_t n, uint32_t now_ms)
{
	static const subtone_t none = { TONE_NONE, 0 };
	settings_t *st = &st_copy;
	settings_read(st);
	uint8_t wpm = st->cw_wpm != 0 ? st->cw_wpm : MORSE_WPM_DEFAULT;
	if (wpm < MORSE_WPM_MIN || wpm > MORSE_WPM_MAX) {
		wpm = MORSE_WPM_DEFAULT;
	}
	uint16_t tone_hz = st->cw_tone_hz;
	sm->cw_tone_hz = (tone_hz >= CW_TONE_MIN_HZ && tone_hz <= CW_TONE_MAX_HZ) ? tone_hz : MORSE_TONE_HZ_DEFAULT;

	if (sm->dmr_keyed) {
		sm->dmr_keyed = false;
		hw_tx_off();
	}
	sm->board_mode = RADIO_MODE_FM;
	board.radio->set_mode(RADIO_MODE_FM);
	sm->cw_phase = CW_KEYING;	// before tx(): cw_restore and outputs see it
	if (!key_tx(sm, hz, RADIO_BW_12K5, power, &none, false) || !board.radio->tx_tone(sm->cw_tone_hz)) {
		cw_restore(sm);
		cw_ended(sm, false, 0);
		return 0;
	}
	cw_key(sm, false);		// a silent carrier for the lead-in
	morse_start(&sm->cw, text, n, wpm, now_ms + CW_LEAD_MS);
	sm->cw_start_ms = now_ms;
	outputs(sm);
	changed(sm);
	return wpm;
}

#if CONFIG_HOTSPOT
// Leaving hotspot mode, retuning or a split role ending (RREQ_HS_CW_ABORT) in the middle: the ID is cut
static void cw_abort(radio_sm_t *sm)
{
	if (sm->cw_phase != CW_OFF) {
		cw_restore(sm);
		cw_ended(sm, false, 0);
	}
}

static void cw_start(radio_sm_t *sm, uint32_t now_ms)
{
	char text[MORSE_TEXT_MAX];
	uint8_t n = radio_hs_cw_take(text, sizeof(text));
	if (n == 0) {
		return;
	}
	if (sm->cw_phase != CW_OFF || !sm->hotspot || sm->hs_tx_hz == 0 || board.radio->tx_tone == NULL ||
	    (board.dmr != NULL && board.dmr->is_transmitting())) {
		radio_hs_cw_ended(false, 0);
		return;
	}
	uint8_t wpm = cw_begin(sm, sm->hs_tx_hz, sm->hs_power, text, n, now_ms);
	if (wpm != 0) {
		radio_hs_cw_started(wpm);
	}
}
#endif

#if CONFIG_SFR_CWID
// The SFR repeater's ID, idle and due (sfr_rpt_tick): the runner lets go of the modem, sfr_rpt stays set (PTT stays
// refused, the poll leaves the state alone) and the callsign is keyed on the channel's frequency
static void cw_start_sfr(radio_sm_t *sm, uint32_t now_ms)
{
	char text[MORSE_TEXT_MAX];
	uint8_t n = radio_cwid_callsign(sm->radio_name, text, sizeof(text));
	radio_cwid_sent(&sm->cwid, now_ms);
	if (n == 0 || board.radio->tx_tone == NULL) {
		sm->view.dmr.sfr_cwid_cut++;	// nothing to send: no radio name
		return;
	}
	radio_sfr_stop();
	sm->view.dmr.sfr_keyed = false;
	sm->view.dmr.sfr_busy = false;
	sm->cw_sfr = true;
	sm->view.dmr.sfr_cw = true;
	(void)cw_begin(sm, sm->view.ch.tx_hz, sm->view.power, text, n, now_ms);
}

// A retune or hotspot mode in the middle of the repeater's ID: cut; the caller sets the board up for what follows
static void cw_cancel(radio_sm_t *sm)
{
	if (sm->cw_phase == CW_OFF || !sm->cw_sfr) {
		return;
	}
	board.radio->tx_tone(0);
	hw_tx_off();
	sm->cw_phase = CW_OFF;
	sm->cw_key = false;
	cw_ended(sm, false, 0);
	sfr_rpt_end(sm);
}
#endif

// Every RADIO_TICK_MS
static void cw_service(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->cw_phase == CW_KEYING) {
		bool key = morse_poll(&sm->cw, now_ms);
		if (key != sm->cw_key) {
			cw_key(sm, key);
		}
		if (sm->cw.done) {
			sm->cw_phase = CW_TAIL;
			sm->cw_ms = now_ms;
		}
	} else if (sm->cw_phase == CW_TAIL && (now_ms - sm->cw_ms) >= CW_TAIL_MS) {
		uint32_t ms = now_ms - sm->cw_start_ms;
		cw_restore(sm);
		cw_ended(sm, true, ms);
		changed(sm);
	}
}
#endif

static void hotspot_enter(radio_sm_t *sm, uint32_t rx_hz, uint32_t now_ms)
{
	static const subtone_t none = { TONE_NONE, 0 };
	if (!CONFIG_HOTSPOT) {
		return;	// only the hotspot posts it (radio_hotspot.c)
	}
	bool keyed = sm->dmr_keyed;
#if CONFIG_SFR
	keyed = keyed && !sm->sfr_rpt;	// the repeater role's keying stays armed while it runs: dmr_end ends it
#endif
	if (sm->hotspot || board.dmr == NULL || sm->ptt || sm->view.state == RS_TX || keyed || sm->dmr_killed) {
		return;		// refused for now: the hotspot asks again
	}
#if CONFIG_AIR_RAW
	if (sm->air_bench) {
		return;		// the air interface bench has the modem
	}
#endif
#if CONFIG_SFR_CWID
	cw_cancel(sm);
#endif
	scan_stop(sm, false, now_ms);
	end_reception(sm, now_ms);
#if CONFIG_BCAST_FM
	bcast_power(sm, false);
	sm->view.bcast = sm->view.bcast_fault = false;
#endif
	if (sm->board_mode == RADIO_MODE_DMR) {
		dmr_end(sm);	// the modem is free for the hotspot
	}
	if (sm->board_mode != RADIO_MODE_DMR) {
		sm->board_mode = RADIO_MODE_DMR;
		board.radio->set_mode(RADIO_MODE_DMR);
	}
	uint32_t hz = (rx_hz != 0 && board_in_band(rx_hz, false)) ? rx_hz : sm->view.ch.rx_hz;
	if (hz != 0 && board_in_band(hz, false)) {
		hw_rx(hz, RADIO_BW_12K5, &none);
	}
	sm->hs_rx_hz = hz;
	sm->hs_tx_hz = 0;
	sm->hs_carrier = false;
	// The power set now, not the one from the last hotspot: the first keying (hotspot_freq) comes before the host's
	// level, and the screen shows it
	sm->hs_power = sm->view.hs_power = radio_sm_hotspot_power(sm->hs_rf_level, sm->view.power);
	sm->hotspot = true;
	sm->view.hotspot = true;
	sm->view.state = RS_IDLE;
	outputs(sm);
	changed(sm);
}

static void hotspot_freq(radio_sm_t *sm, uint32_t rx_hz, uint32_t tx_hz)
{
	static const subtone_t none = { TONE_NONE, 0 };
	if (!CONFIG_HOTSPOT || !sm->hotspot || !radio_sm_hotspot_freq_ok(rx_hz, tx_hz)) {
		return;
	}
#if CONFIG_HOTSPOT
	cw_abort(sm);
#endif
	hw_rx(rx_hz, RADIO_BW_12K5, &none);	// disarms; armed again below
	sm->dmr_keyed = false;
	sm->hs_rx_hz = rx_hz;
	sm->hs_tx_hz = tx_hz;
	hotspot_arm(sm);
	changed(sm);
}

static void hotspot_leave(radio_sm_t *sm, uint32_t now_ms)
{
	if (!CONFIG_HOTSPOT || !sm->hotspot) {
		return;
	}
#if CONFIG_HOTSPOT
	cw_abort(sm);
#endif
	if (sm->dmr_keyed) {
		sm->dmr_keyed = false;
		hw_tx_off();
	}
	sm->hotspot = false;
	sm->view.hotspot = false;
	sm->hs_carrier = false;
	sm->hs_power_due = false;
	tune(sm, now_ms);	// the channel again; on a DMR channel the call stack takes the modem back
}
#endif

#if CONFIG_AIR_RAW
// --- The debug link's air interface bench (debuglink_air.h): it takes the modem as a hotspot does, and keys only
// through here ---

static void bench_unkey(radio_sm_t *sm)
{
	if (!sm->bench_keyed) {
		return;
	}
	sm->bench_keyed = false;
	hw_tx_off();
	sm->view.state = RS_IDLE;
	outputs(sm);
	changed(sm);
}

// The DMR stack and P25 stopped, the board receiving in its digital mode on the channel's frequency. Refused while
// transmitting or a hotspot (the bench asks again)
static void bench_enter(radio_sm_t *sm, uint32_t now_ms)
{
	static const subtone_t none = { TONE_NONE, 0 };
	bool keyed = false;
#if CONFIG_DMR
	keyed = sm->dmr_keyed;
#endif
	if (sm->air_bench || sm->hotspot || sm->ptt || sm->view.state == RS_TX || keyed) {
		return;
	}
#if CONFIG_SFR_CWID
	cw_cancel(sm);
#endif
	scan_stop(sm, false, now_ms);
	end_reception(sm, now_ms);
#if CONFIG_BCAST_FM
	bcast_power(sm, false);
	sm->view.bcast = sm->view.bcast_fault = false;
#endif
	if (sm->board_mode == RADIO_MODE_DMR) {
		dmr_end(sm);	// the call stack and P25 let go of the modem
	}
	if (sm->board_mode != RADIO_MODE_DMR) {
		sm->board_mode = RADIO_MODE_DMR;
		board.radio->set_mode(RADIO_MODE_DMR);
	}
	if (sm->view.ch.rx_hz != 0 && board_in_band(sm->view.ch.rx_hz, false)) {
		hw_rx(sm->view.ch.rx_hz, RADIO_BW_12K5, &none);
	}
	sm->air_bench = true;
	sm->view.state = RS_IDLE;
	outputs(sm);
	changed(sm);
}

static void bench_leave(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->air_bench) {
		return;
	}
	bench_unkey(sm);
	sm->air_bench = false;
	tune(sm, now_ms);	// the channel again: DMR or P25 take the modem back
}

// The core's transmit checks, the transmitter on the channel's TX frequency at the lowest power, then the provider's
// tx_begin (the bench queued its first chunk). Off again after max_ms at most, or at the channel's time-out
static void bench_key(radio_sm_t *sm, uint16_t max_ms, uint32_t now_ms)
{
	static const subtone_t none = { TONE_NONE, 0 };
	if (!sm->air_bench || sm->bench_keyed || board.air == NULL || max_ms == 0 || tx_check(sm) != TXDENY_NONE) {
		return;
	}
	if (!key_tx(sm, sm->view.ch.tx_hz, RADIO_BW_12K5, 0, &none, false)) {	// level 0: the board's lowest (bench signals)
		return;
	}
	if (!board.air->tx_begin()) {
		hw_tx_off();
		return;
	}
	sm->bench_keyed = true;
	sm->bench_max_ms = max_ms;
	sm->bench_key_ms = now_ms;
	sm->view.state = RS_TX;
	sm->view.tx_auto = true;
	sm->view.last_tx_ms = now_ms != 0 ? now_ms : 1;
	sm->view.tx_elapsed_ms = 0;
	sm->tx_start_ms = now_ms;
	outputs(sm);
	changed(sm);
}

// The hard cap: the provider stops at once (its AIR_EV_TX_DONE still reaches the bench) and the transmitter goes off
static void bench_tick(radio_sm_t *sm, uint32_t now_ms)
{
	uint32_t cap = sm->bench_max_ms;
	if (sm->view.tot_s != 0 && (uint32_t)sm->view.tot_s * 1000u < cap) {
		cap = (uint32_t)sm->view.tot_s * 1000u;
	}
	sm->view.tx_elapsed_ms = now_ms - sm->bench_key_ms;
	if (sm->view.tx_elapsed_ms >= cap) {
		board.air->tx_abort();
		bench_unkey(sm);
	}
}
#endif

// --- Settings: what the radio was set to, back at power-on (core/settings), and saved when it changes ---

// The radio's own DMR ID, the codeplug's (set on the radio in Settings > My radio, which writes the codeplug). Taken
// before a channel is selected: a trunked channel's system needs an ID to start, and one selected without would stay
// unavailable
static void load_own_id(radio_sm_t *sm)
{
#if CONFIG_DMR
	sm->own_id = codeplug_dmr_id();
	if (sm->own_id == 0) {
		sm->own_id = RADIO_DMR_ID_DEFAULT;
	}
	sm->view.dmr.own_id = sm->own_id;
#else
	(void)sm;
#endif
}

// The preferences the radio core uses: base squelch, master power, VFO step
static void apply_prefs(radio_sm_t *sm, const settings_t *st)
{
#if CONFIG_RX_AGC
	for (unsigned mode = 0; mode < RX_AGC_MODES; mode++)
		rx_agc_configure((rx_agc_mode_t)mode, dagc_rx((st->agc_manual & SETTINGS_AGC_RX_MANUAL) != 0,
							      settings_rx_agc(st, mode), board.rx_agc_default_db));
#endif
#if CONFIG_P25_RX_SMOOTHING
	p25VoiceSetRxSmoothing((st->caller_flags & SETTINGS_P25_RX_SMOOTHING) != 0);
#endif
	master_power = st->master_power;
	sm->vol_step = radio_volume_step(st->volume);
#if CONFIG_SATELLITE_TLE
	sm->satellite_squelch = st->sat_squelch <= SETTINGS_SAT_SQUELCH_NORMAL ? st->sat_squelch :
				SETTINGS_SAT_SQUELCH_OPEN;
	squelch_force_view(sm);	// a new setting applies to the pass under way
#endif
	if (st->squelch <= RADIO_SQUELCH_MAX && sm->base_squelch != st->squelch) {
#if CONFIG_SATELLITE_TLE
		satellite_squelch_user(sm);	// the Default squelch changed during a pass
#endif
		sm->base_squelch = st->squelch;
		if (!sm->temp_squelch) {
			sm->view.squelch = channel_squelch(sm);	// a channel with its own squelch keeps it
		}
#if CONFIG_SATELLITE_TLE
		squelch_force_view(sm);
#endif
	}
	if (!sm->temp_power) {
		sm->view.power = channel_power(&sm->view.ch);
#if CONFIG_DMR
		hotspot_follow_power(sm);	// the settings' power while a hotspot runs on it
#endif
	}
	sm->vfo_step_set = st->vfo_step_hz >= 1000u && st->vfo_step_hz <= 1000000u ? st->vfo_step_hz : 0;
	step_update(sm);
#if CONFIG_DMR
	// The radio name (talker alias text): the settings' override, else the codeplug's; hang times from the codeplug
	codeplug_dmr_settings_t gs;
	codeplug_dmr_settings(&gs);
	if (st->radio_name[0] != '\0') {
		memset(gs.radio_name, 0, sizeof(gs.radio_name));
		memcpy(gs.radio_name, st->radio_name, CODEPLUG_RADIO_NAME_LEN);
	}
	memcpy(sm->radio_name, gs.radio_name, sizeof(sm->radio_name));
	sm->group_hang_ms = gs.group_hang_ms;
	sm->private_hang_ms = gs.private_hang_ms;
#if CONFIG_DMR_PRIVACY
	// The privacy key in use, kept in the settings (slot 1 for now; per-channel choice: codeplug-native.md)
	uint8_t slot = st->privacy_active;
	if (slot >= 1 && slot <= SETTINGS_PRIVACY_KEYS && st->privacy_type[slot - 1] < DMR_PRIVACY_NUM_TYPES &&
	    st->privacy_type[slot - 1] != DMR_PRIVACY_OFF &&
	    dmrPrivacyKeyIsValid(st->privacy_type[slot - 1], (uint16_t)st->privacy_key[slot - 1])) {
		sm->privacy_type = st->privacy_type[slot - 1];
		sm->privacy_key = (uint16_t)st->privacy_key[slot - 1];
	} else {
		sm->privacy_type = DMR_PRIVACY_OFF;
		sm->privacy_key = 0;
	}
#endif
#endif
	set_temporary(sm);
}

// The VFO as saved, if its frequency still fits the board
static void vfo_defaults(channel_t *c)
{
	memset(c, 0, sizeof(*c));
	strcpy(c->name, "VFO");
	c->mode = VFO_MODE_DEFAULT;
	c->bw = RADIO_BW_12K5;
	c->power = CODEPLUG_POWER_DEFAULT;
	c->timeslot = 1;
	c->color_code = 1;	// the settings' default too: the usual repeater color code
}

// One saved VFO, whichever settings fields hold it: VFO 0 the first ones (packed), VFO 1 page 1's
typedef struct {
	uint32_t rx_hz, tx_hz;
	uint32_t talk;		// ID in bits 0-23, bit 31 private call
	uint16_t rx_tone, tx_tone;
	uint8_t mode, bw, power, cc, ts, rx_tone_type, tx_tone_type;
	uint8_t sfr_a;		// its SFR role: a channel's SFR byte A, role 0 none
} vfo_saved_t;

static void vfo_saved_get(const settings_t *st, uint8_t idx, vfo_saved_t *o)
{
#if CONFIG_DUAL_WATCH
	if (idx != 0) {
		*o = (vfo_saved_t){ st->vfo2_rx_hz, st->vfo2_tx_hz, st->vfo2_talk, st->vfo2_rx_tone, st->vfo2_tx_tone,
				    st->vfo2_mode, st->vfo2_bw, st->vfo2_power, st->vfo2_cc, st->vfo2_ts,
				    st->vfo2_rx_tone_type, st->vfo2_tx_tone_type, st->vfo2_sfr };
		return;
	}
#endif
	(void)idx;
	*o = (vfo_saved_t){ st->vfo_rx_hz, st->vfo_tx_hz,
			    settings_vfo_talk_id(st) | (settings_vfo_talk_private(st) ? 0x80000000u : 0),
			    st->vfo_rx_tone, st->vfo_tx_tone, settings_vfo_mode(st), settings_vfo_bw(st), st->vfo_power,
			    settings_vfo_cc(st), settings_vfo_ts(st), st->vfo_rx_tone_type, st->vfo_tx_tone_type,
			    st->vfo_sfr };
}

static void restore_vfo(radio_sm_t *sm, const settings_t *st, uint8_t idx)
{
	vfo_saved_t v;
	vfo_saved_get(st, idx, &v);
	bool valid = v.rx_hz != 0 && board_in_band(v.rx_hz, false);
	storage_quick_lock();
	sm->vfo_memory[idx] = valid ? st->vfo_memory[idx] : (radio_vfo_memory_t){ 0 };
	storage_quick_unlock();
#if CONFIG_AIR
	sm->vfo_memory_generation[idx]++;
#endif
#if CONFIG_VFO_DMR
	uint32_t id = v.talk & 0xFFFFFFu;
	sm->vfo_talk_id = id <= DMR_ID_MAX ? id : 0;
	sm->vfo_talk_private = sm->vfo_talk_id != 0 && (v.talk & 0x80000000u) != 0;
#endif	// a build without the DMR VFO leaves the saved target alone (persist() doesn't write it)
	if (!valid) {
		return;
	}
	sm->vfo_ch.rx_hz = v.rx_hz;
	sm->vfo_ch.tx_hz = v.tx_hz != 0 ? v.tx_hz : v.rx_hz;
	// The saved mode if this build has that VFO (P25: and the board runs it); an older record holds FM
	sm->vfo_ch.mode = v.mode == RADIO_MODE_DMR && CONFIG_VFO_DMR ? RADIO_MODE_DMR :
		v.mode == RADIO_MODE_FM && CONFIG_VFO_FM ? RADIO_MODE_FM :
		v.mode == RADIO_MODE_P25 && p25_ok() ? RADIO_MODE_P25 :
		v.mode == RADIO_MODE_NXDN && nxdn_ok() ? RADIO_MODE_NXDN :
		v.mode == RADIO_MODE_YSF && ysf_ok() ? RADIO_MODE_YSF :
		v.mode == RADIO_MODE_M17 && m17_ok() ? RADIO_MODE_M17 :
		v.mode == RADIO_MODE_DSTAR && dstar_ok() ? RADIO_MODE_DSTAR : VFO_MODE_DEFAULT;
	if (safe_start && air_mode(sm->vfo_ch.mode)) {
		sm->vfo_ch.mode = VFO_MODE_DEFAULT;	// after a crash: not a mode that may have caused it
	}
	if (sm->vfo_ch.mode != v.mode) {
		sm->view.vfo_drop = (uint8_t)(v.mode + 1u);	// the debug link's vfo_drop: why the VFO came back changed
	}
	vfo_memory_fields(&sm->vfo_ch, &sm->vfo_memory[idx]);
	sm->vfo_ch.bw = v.bw == RADIO_BW_25K ? RADIO_BW_25K : RADIO_BW_12K5;
	sm->vfo_ch.power = v.power < board.power_count ? v.power : CODEPLUG_POWER_DEFAULT;
	sm->vfo_ch.color_code = v.cc <= 15 ? v.cc : 1;
	sm->vfo_ch.timeslot = v.ts == 2 ? 2 : 1;
	subtone_t rx = { v.rx_tone_type, v.rx_tone }, tx = { v.tx_tone_type, v.tx_tone };
	sm->vfo_ch.rx_tone = tones_valid(&rx) ? rx : (subtone_t){ TONE_NONE, 0 };
	sm->vfo_ch.tx_tone = tones_valid(&tx) ? tx : (subtone_t){ TONE_NONE, 0 };
	vfo_sfr_set(&sm->vfo_ch, v.sfr_a);
	sm->vfo_seeded = true;
}

// The VFO in use (vfo_ch and its target) into VFO idx's settings fields
static void persist_vfo(const radio_sm_t *sm, settings_t *st, uint8_t idx)
{
	if (idx == 0 && sm->vfo_import_serial != settings_vfo_import_serial())
		return;		// the CPS wrote VFO A and the radio has yet to reload it
	const channel_t *v = &sm->vfo_ch;
	uint8_t power = v->power == CODEPLUG_POWER_DEFAULT ? SETTINGS_UNSET8 : v->power;
	if (sm->vfo_seeded)
		st->vfo_memory[idx] = sm->vfo_memory[idx];
#if CONFIG_DUAL_WATCH
	if (idx != 0) {
		if (sm->vfo_seeded) {
			st->vfo2_rx_hz = v->rx_hz;
			st->vfo2_tx_hz = v->tx_hz;
			st->vfo2_mode = v->mode;	// P25, NXDN and YSF too: a build without them reads its default
			st->vfo2_bw = v->bw;
			st->vfo2_power = power;
			st->vfo2_cc = v->color_code;
			st->vfo2_ts = v->timeslot;
			st->vfo2_rx_tone_type = v->rx_tone.type;
			st->vfo2_rx_tone = v->rx_tone.value;
			st->vfo2_tx_tone_type = v->tx_tone.type;
			st->vfo2_tx_tone = v->tx_tone.value;
			st->vfo2_sfr = v->sfr_a;
		}
#if CONFIG_VFO_DMR
		st->vfo2_talk = sm->vfo_talk_id | (sm->vfo_talk_private ? 0x80000000u : 0);
#endif
		return;
	}
#endif
	(void)idx;
	if (sm->vfo_seeded) {
		st->vfo_rx_hz = v->rx_hz;
		st->vfo_tx_hz = v->tx_hz;
		settings_set_vfo_mode_bw(st, v->mode, v->bw);
		st->vfo_power = power;
		settings_set_vfo_cc_ts(st, v->color_code, v->timeslot);
		st->vfo_rx_tone_type = v->rx_tone.type;
		st->vfo_rx_tone = v->rx_tone.value;
		st->vfo_tx_tone_type = v->tx_tone.type;
		st->vfo_tx_tone = v->tx_tone.value;
		st->vfo_sfr = v->sfr_a;
	}
#if CONFIG_VFO_DMR
	settings_set_vfo_talk(st, sm->vfo_talk_id, sm->vfo_talk_private);
#endif
}

// The position of channel number in z, or -1
static int zone_find(const zone_t *z, uint16_t number)
{
	if (z->all) {
		uint16_t p = codeplug_all_pos(number);
		return p == CODEPLUG_ALL_NONE ? -1 : p;
	}
	for (uint16_t i = 0; number != 0 && i < z->count; i++) {
		if (z->channels[i] == number) {
			return i;
		}
	}
	return -1;
}

// Zone zi, on channel number (or else near pos); false if the zone has no readable channel
static bool select_in_zone(radio_sm_t *sm, uint16_t zi, uint16_t number, uint16_t pos)
{
	zone_t z;
	uint16_t p;
	channel_t ch;
	if (!read_zone(zi, &z)) {
		return false;
	}
	int at = zone_find(&z, number);
	if (at >= 0 && channel_read(number, &ch)) {
		p = (uint16_t)at;
	} else if (!find_channel(&z, pos < z.count ? pos : 0, 1, &p, &ch)) {
		return false;
	}
	set_zone(sm, zi, &z);
	set_channel(sm, p, &ch);
	sm->have_channels = true;
	return true;
}

// Zone and channel: the saved ones, else zone 0's first channel, else the first zone that has one
static void select_position(radio_sm_t *sm, uint16_t zi, uint16_t number, uint16_t pos)
{
	uint16_t zones = codeplug_zone_count();
	sm->have_channels = false;
	if ((zi < zones || zi == CODEPLUG_ZONE_ALL) && select_in_zone(sm, zi, number, pos)) {
		return;
	}
	for (uint16_t i = 0; i < zones; i++) {
		if (select_in_zone(sm, i, 0, 0)) {
			return;
		}
	}
	// No stored zone has a channel (or none is stored): All channels
	if (select_in_zone(sm, CODEPLUG_ZONE_ALL, number, 0)) {
		return;
	}
	memset(&sm->zone, 0, sizeof(sm->zone));
}

// Note the position and the VFO in the settings (saved later, when they rest; settings_end only marks changes)
static void persist(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->hotspot) {
		return;		// the hotspot's frequencies are the host's, not the radio's
	}
	settings_t *st = settings_begin();
	bool vfo = sm->view.vfo;
	uint8_t vfo_index = sm->vfo_idx;
	uint16_t zone = sm->view.zone_index, pos = sm->view.zone_pos;
	const zone_t *z = sm->have_channels ? &sm->zone : NULL;
#if CONFIG_SCAN && CONFIG_DUAL_WATCH
	zone_t buf;
	if (dual_running(sm) && !dual_here(sm, sm->dual_sel)) {
		// Dual watch on the other channel now: power up on the selected one
		const radio_dual_ref_t *r = &sm->dual[sm->dual_sel];
		vfo = r->vfo;
		if (r->vfo) {
			vfo_index = (uint8_t)r->pos;	// power up in the selected channel's VFO
		} else {
			if (r->zone != zone) {
				z = read_zone(r->zone, &buf) ? &buf : NULL;
			}
			zone = r->zone;
			pos = r->pos;
		}
	}
#endif
	st->vfo = vfo;
	// Zones moved and not followed yet: the indexes here are the old ones, and the zone write saved the new ones
	// (zone_settle.c). Checked under the settings lock, so a write can't come between
	if (z != NULL && !ZONES_MOVED(sm)) {
		st->zone_index = zone;
		st->zone_pos = pos;
		st->channel = pos < z->count ? z->channels[pos] : 0;
	}
	persist_vfo(sm, st, sm->vfo_idx);
	if (sm->squelch_save) {
		st->squelch = sm->base_squelch;
		sm->squelch_save = false;
	}
#if CONFIG_DUAL_WATCH
	uint8_t in_use = sm->vfo_idx;
	vfo_use(sm, (uint8_t)!in_use);		// the other VFO into its own fields: swap, write, swap back
	persist_vfo(sm, st, sm->vfo_idx);
	vfo_use(sm, in_use);
	st->vfo_index = vfo_index;
#else
	(void)vfo_index;
#endif
#if CONFIG_DMR_PRIVACY
	// A change waiting for the over's end is what the user chose: saved as that
	uint8_t ptype = sm->privacy_pending ? sm->privacy_pending_type : sm->privacy_type;
	uint16_t pkey = sm->privacy_pending ? sm->privacy_pending_key : sm->privacy_key;

	if (ptype != DMR_PRIVACY_OFF) {
		st->privacy_active = 1;
		st->privacy_type[0] = ptype;
		st->privacy_key[0] = pkey;
	} else {
		st->privacy_active = 0;		// the key stays in its slot
	}
#endif
	settings_end(now_ms);
}

static void clamp_settings(radio_settings_t *s)
{
	if (!CONFIG_SQL_TONE_HOLD || s->tone_hold > RADIO_TSQ_MANUAL) {
		s->tone_hold = RADIO_TSQ_OFF;	// a build without the Experimental squelch
	}
#if CONFIG_SQL_TONE_HOLD
	for (unsigned b = 0; b < 2; b++) {
		if (s->sql_floor_dbm[b] < RADIO_FLOOR_MIN_DBM || s->sql_floor_dbm[b] > RADIO_FLOOR_MAX_DBM) {
			s->sql_floor_dbm[b] = 0;	// not set
		}
	}
#endif
#if CONFIG_SIG_TONES
	for (int i = 0; i < SIG_EV_COUNT; i++) {
		s->sig_dmr[i] = sig_out_clean(s->sig_dmr[i], (sig_event_t)i);
		s->sig_fm[i] = sig_out_clean(s->sig_fm[i], (sig_event_t)i);
		for (unsigned k = 0; k < SIG_STEPS; k++) {
			if (s->sig_hz[i][k] > SIG_HZ_MAX) {
				s->sig_hz[i][k] = SIG_HZ_MAX;
			}
			s->sig_hz[i][k] = (uint16_t)(s->sig_hz[i][k] / SIG_HZ_UNIT * SIG_HZ_UNIT);
			if (s->sig_ms[i][k] > SIG_MAX_MS / SIG_MS_UNIT) {
				s->sig_ms[i][k] = SIG_MAX_MS / SIG_MS_UNIT;
			}
		}
	}
#endif
	if (s->voice_level > SETTINGS_VOICE_LEVEL) {
		s->voice_level = SETTINGS_VOICE_LEVEL;
	}
	if (s->beep_level > 100) {
		s->beep_level = 100;
	}
	if (s->vox_level > 10) {
		s->vox_level = 10;
	}
	if (s->rx_save > 3) {
		s->rx_save = 3;
	}
	if (s->reply_s > 30 && s->reply_s != RADIO_REPLY_CODEPLUG) {
		s->reply_s = 30;
	}
	if (s->dual_delay_ms > RADIO_DUAL_DELAY_MAX_MS) {
		s->dual_delay_ms = RADIO_DUAL_DELAY_MAX_MS;
	}
	if (s->scan_resume > SCAN_RESUME_STOP) {
		s->scan_resume = SCAN_RESUME_CARRIER;
	}
	if (s->scan_hold_s > RADIO_SCAN_HOLD_MAX_S) {
		s->scan_hold_s = RADIO_SCAN_HOLD_MAX_S;	// scan_cfg_t.hold_ms is 16 bits: past 65 s it would wrap short
	}
	if (s->bcast_step > RADIO_BCAST_STEP_100) {
		s->bcast_step = RADIO_BCAST_STEP_200_ODD;
	}
	if (s->roam_rssi_dbm < -125) {
		s->roam_rssi_dbm = -125;
	} else if (s->roam_rssi_dbm > -60) {
		s->roam_rssi_dbm = -60;
	}
	if (s->roam_hyst_db < 1) {
		s->roam_hyst_db = 1;
	} else if (s->roam_hyst_db > 30) {
		s->roam_hyst_db = 30;
	}
	if (s->roam_probe > 1) {
		s->roam_probe = 1;
	}
	if (s->roam_check_s != 0 && s->roam_check_s < 30) {
		s->roam_check_s = 30;
	} else if (s->roam_check_s > 3600) {
		s->roam_check_s = 3600;
	}
	if (s->roam_beacon_s != 0 && s->roam_beacon_s < 10) {
		s->roam_beacon_s = 10;
	} else if (s->roam_beacon_s > 600) {
		s->roam_beacon_s = 600;
	}
	if (s->roam_beacon_len_s < 1) {
		s->roam_beacon_len_s = 1;
	} else if (s->roam_beacon_len_s > 10) {
		s->roam_beacon_len_s = 10;
	}
	if (s->roam_survey > 2) {
		s->roam_survey = 1;
	}
	// 0 repeat only, 1 both (first arrival), 2 both (dual-path RX, CONFIG_SFR_DUALPATH_RX; else first arrival)
	if (s->sfr_rx > 2) {
		s->sfr_rx = 0;
	} else if (s->sfr_rx == 2 && !CONFIG_SFR_DUALPATH_RX) {
		s->sfr_rx = 1;
	}
	if (s->sfr_cwid > 4 || !CONFIG_SFR_CWID) {
		s->sfr_cwid = 0;
	}
}

// The radio core's settings as kept in the settings store (docs/spec/settings-store.md 3); the defaults if never set
static void settings_to_radio(const settings_t *st, radio_settings_t *s)
{
	radio_settings_default(s);
	if (st->roam_stored == 1) {
		s->roam_rssi_dbm = st->roam_rssi_dbm;
		s->roam_hyst_db = st->roam_hyst_db;
		s->roam_probe = st->roam_probe;
		s->roam_check_s = st->roam_check_s;
		s->roam_beacon_s = st->roam_beacon_s;
		s->roam_beacon_len_s = st->roam_beacon_len_s;
		s->roam_survey = st->roam_survey;
		s->rpt_beacon = (st->rpt_beacon & SETTINGS_RPT_BEACON) != 0;
		s->sfr_rx = (uint8_t)((st->rpt_beacon & SETTINGS_RPT_SFR_RX) >> SETTINGS_RPT_SFR_RX_SHIFT);
		s->sfr_cwid = (uint8_t)((st->rpt_beacon & SETTINGS_RPT_SFR_CWID) >> SETTINGS_RPT_SFR_CWID_SHIFT);
		clamp_settings(s);
	}
	// Page 1: 0 (never set, or a page 0 alone) keeps the default
	if (st->rs_dual_delay != 0) {
		s->dual_delay_ms = (uint16_t)((st->rs_dual_delay - 1u) * 100u);
		clamp_settings(s);
	}
	if (st->rs_bcast_step != 0) {
		s->bcast_step = (uint8_t)(st->rs_bcast_step - 1u);
		clamp_settings(s);
	}
	s->tones_off = settings_tones_off(st) & RADIO_TONES_MASK;	// 0, all on, in a record from before it
#if CONFIG_SQL_TONE_HOLD
	// Off in a record before it; 0.7.0's On (no Manual bit) reads On-Auto
	s->tone_hold = !(st->fm_flags & SETTINGS_FM_TONE_HOLD) ? RADIO_TSQ_OFF :
		       (st->fm_flags & SETTINGS_FM_FLOOR_MANUAL) ? RADIO_TSQ_MANUAL : RADIO_TSQ_AUTO;
	for (unsigned b = 0; b < 2; b++) {
		s->sql_floor_dbm[b] = (int16_t)-(int)st->sql_floor[b];	// 0 = not set, in a record before them
	}
#endif
#if CONFIG_SIG_TONES
	for (int i = 0; i < SIG_EV_COUNT; i++) {
		s->sig_dmr[i] = st->sig_dmr[i];	// 0 = default, in a record from before them; clamp_settings checks
		s->sig_fm[i] = st->sig_fm[i];
	}
#endif
	if (st->rs_stored != 1) {
		return;
	}
	s->tot_s = st->rs_tot_s;
	s->tot_warn_s = st->rs_tot_warn_s;
	s->bcl = st->rs_bcl;
	s->fm_mdc_id = st->mdc_id;
	s->fm_mdc_when = st->mdc_when & SETTINGS_MDC_WHEN_MASK;
	s->fm_mdc_roger = st->mdc_roger == 1u;
	s->voice_level = settings_voice_flags(st) & SETTINGS_VOICE_LEVEL;
	s->voice_phonetic = (settings_voice_flags(st) & SETTINGS_VOICE_PHONETIC) != 0;
	s->roger_beep = (st->rs_flags & SETTINGS_RS_ROGER_BEEP) != 0;
	s->tx_inhibit = (st->rs_flags & SETTINGS_RS_TX_INHIBIT) != 0;
	s->scan_priority = (st->rs_flags & SETTINGS_RS_SCAN_PRIORITY) != 0;
	s->scan_beep = (st->rs_flags & SETTINGS_RS_SCAN_BEEP) != 0;
	s->key_beep = (st->rs_flags & SETTINGS_RS_KEY_BEEP) != 0;
	s->talk_permit = (st->rs_flags & SETTINGS_RS_NO_TALK_PERMIT) == 0;
	s->scan_resume = st->rs_scan_resume;
	s->scan_hold_s = st->rs_scan_hold_s;
	s->scan_delay_ms = st->rs_scan_delay_ms;
	s->scan_dwell_ms = st->rs_scan_dwell_ms;
	s->beep_level = st->rs_beep_level;
	s->vox = st->rs_vox;
	s->vox_level = st->rs_vox_level;
	s->vox_tail_ms = st->rs_vox_tail_ms;
	s->rx_save = st->rs_rx_save;
	s->rx_save_idle_s = st->rs_rx_save_idle_s;
	s->battery_off_s = st->rs_battery_off_s;
	s->backlight_dim_s = st->rs_backlight_dim_s;
	s->backlight_off_s = st->rs_backlight_off_s;
	s->reply_s = st->rs_reply_s;
	clamp_settings(s);
}

static void radio_to_settings(const radio_settings_t *s, uint32_t now_ms)
{
	settings_t *st = settings_begin();
	st->rs_tot_s = s->tot_s;
	st->rs_tot_warn_s = s->tot_warn_s;
	st->rs_bcl = s->bcl;
	st->mdc_id = s->fm_mdc_id;
	st->mdc_when = s->fm_mdc_when & SETTINGS_MDC_WHEN_MASK;
	st->mdc_roger = s->fm_mdc_roger ? 1u : 0u;
	settings_set_voice_flags(st, (uint8_t)((s->voice_level & SETTINGS_VOICE_LEVEL) | (s->voice_phonetic ? SETTINGS_VOICE_PHONETIC : 0u)));
	st->rs_flags = (uint8_t)((s->roger_beep ? SETTINGS_RS_ROGER_BEEP : 0) | (s->tx_inhibit ? SETTINGS_RS_TX_INHIBIT : 0) |
				 (s->scan_priority ? SETTINGS_RS_SCAN_PRIORITY : 0) |
				 (s->scan_beep ? SETTINGS_RS_SCAN_BEEP : 0) | (s->key_beep ? SETTINGS_RS_KEY_BEEP : 0) |
				 (s->talk_permit ? 0 : SETTINGS_RS_NO_TALK_PERMIT));
	st->rs_scan_resume = s->scan_resume;
	st->rs_scan_hold_s = s->scan_hold_s;
	st->rs_scan_delay_ms = s->scan_delay_ms;
	st->rs_scan_dwell_ms = s->scan_dwell_ms;
	st->rs_beep_level = s->beep_level;
	st->rs_vox = s->vox;
	st->rs_vox_level = s->vox_level;
	st->rs_vox_tail_ms = s->vox_tail_ms;
	st->rs_rx_save = s->rx_save;
	st->rs_rx_save_idle_s = s->rx_save_idle_s;
	st->rs_battery_off_s = s->battery_off_s;
	st->rs_backlight_dim_s = s->backlight_dim_s;
	st->rs_backlight_off_s = s->backlight_off_s;
	st->rs_reply_s = s->reply_s;
	st->rs_dual_delay = (uint8_t)(s->dual_delay_ms / 100u + 1u);
	st->rs_bcast_step = (uint8_t)(s->bcast_step + 1u);
	settings_set_tones_off(st, s->tones_off);
#if CONFIG_SQL_TONE_HOLD
	st->fm_flags = (uint8_t)((st->fm_flags & ~(SETTINGS_FM_TONE_HOLD | SETTINGS_FM_FLOOR_MANUAL)) | SETTINGS_FM_SET |
				 (s->tone_hold != RADIO_TSQ_OFF ? SETTINGS_FM_TONE_HOLD : 0) |
				 (s->tone_hold == RADIO_TSQ_MANUAL ? SETTINGS_FM_FLOOR_MANUAL : 0));
	for (unsigned b = 0; b < 2; b++) {
		st->sql_floor[b] = (uint8_t)-(int)s->sql_floor_dbm[b];
	}
#endif
#if CONFIG_SIG_TONES
	for (int i = 0; i < SIG_EV_COUNT; i++) {
		st->sig_dmr[i] = s->sig_dmr[i];
		st->sig_fm[i] = s->sig_fm[i];
	}
#endif
	st->rs_stored = 1;
	st->roam_rssi_dbm = s->roam_rssi_dbm;
	st->roam_hyst_db = s->roam_hyst_db;
	st->roam_probe = s->roam_probe;
	st->roam_check_s = s->roam_check_s;
	st->roam_beacon_s = s->roam_beacon_s;
	st->roam_beacon_len_s = s->roam_beacon_len_s;
	st->roam_survey = s->roam_survey;
	st->rpt_beacon = (uint8_t)((s->rpt_beacon ? SETTINGS_RPT_BEACON : 0) |
				   ((s->sfr_rx << SETTINGS_RPT_SFR_RX_SHIFT) & SETTINGS_RPT_SFR_RX) |
				   ((s->sfr_cwid << SETTINGS_RPT_SFR_CWID_SHIFT) & SETTINGS_RPT_SFR_CWID));
	st->roam_stored = 1;
	settings_end(now_ms);
}

_Static_assert(-RADIO_FLOOR_MAX_DBM == (int)SETTINGS_SQL_FLOOR_LO && -RADIO_FLOOR_MIN_DBM == (int)SETTINGS_SQL_FLOOR_HI,
	       "the floors' range, in the store as in the radio core");

// On-Manual with a floor not set yet: the band's learned floor, rounded into range, or RADIO_FLOOR_SEED_DBM before one
// was learned. Saved with the rest (radio_to_settings), so the menu shows the value in force
static void seed_floors(radio_sm_t *sm)
{
	if (!CONFIG_SQL_TONE_HOLD || sm->set.tone_hold != RADIO_TSQ_MANUAL) {
		return;
	}
	for (uint8_t b = 0; b < 2; b++) {
		if (sm->set.sql_floor_dbm[b] != 0) {
			continue;
		}
		int16_t f = noise_floor_dbm(&sm->floor, b);
		f = f == NOISE_FLOOR_NONE ? RADIO_FLOOR_SEED_DBM : f < RADIO_FLOOR_MIN_DBM ? RADIO_FLOOR_MIN_DBM :
		    f > RADIO_FLOOR_MAX_DBM ? RADIO_FLOOR_MAX_DBM : f;
		sm->set.sql_floor_dbm[b] = f;
	}
}

static void use_settings(radio_sm_t *sm, const radio_settings_t *s, uint32_t now_ms)
{
#if CONFIG_DMR
	bool inhibit_changed = s->tx_inhibit != sm->set.tx_inhibit;
	bool reply_changed = s->reply_s != sm->set.reply_s || s->sfr_rx != sm->set.sfr_rx ||
		s->talk_permit != sm->set.talk_permit	// the permit hold (permit_before_key)
#if CONFIG_SIG_TONES
		|| s->sig_dmr[SIG_EV_BEGIN] != sm->set.sig_dmr[SIG_EV_BEGIN]
#endif
		;
#endif
	sm->set = *s;
	clamp_settings(&sm->set);
	seed_floors(sm);
	apply_tot(sm);
#if CONFIG_VOICE_PROMPTS
	voice_text_set_level(sm->set.voice_level);	// for the UI's prompts (voice_text.h)
#endif
#if CONFIG_SCAN
	if (scan_on(&sm->scan) && sm->scan.kind != SCAN_DUAL) {
		// A scan running now takes the new delay, hold and resume mode (dual watch is always carrier with its own
		// delay: scan_config). A change to stop applies from the next signal the scan stops on
		sm->scan.cfg.delay_ms = sm->set.scan_delay_ms;
		sm->scan.cfg.hold_ms = (uint16_t)(sm->set.scan_hold_s * 1000u);
		sm->scan.cfg.resume = sm->set.scan_resume;
	}
#endif
#if CONFIG_DMR_ROAMING
	roam_cfg_t rc;
	roam_cfg_of(&sm->set, &rc);
	roam_set_cfg(&sm->roam, &rc);
#endif
	activity(sm, now_ms);
#if CONFIG_DMR
	if (inhibit_changed) {
		hotspot_arm(sm);	// the hotspot's keying stays armed between bursts: dropped or armed again
	}
	if (reply_changed && sm->dmr_running) {
		dmr_configure(sm);	// the reply window, an SFR user's copies, the talk permit
	}
#endif
#if CONFIG_VOX
	if (sm->vox_keyed && sm->set.vox == RADIO_VOX_OFF) {
		sm->vox_keyed = false;
		sm->view.vox_keyed = false;
		ptt_release(sm, false, now_ms);
	}
#endif
	changed(sm);
}

// From radio_set_settings (the settings screen, the debug link): in effect at once, saved by the settings store
void radio_sm_set_settings(radio_sm_t *sm, const radio_settings_t *s, uint32_t now_ms)
{
	use_settings(sm, s, now_ms);
	tones_apply(&sm->set);	// a tone's key that is present holds against the change (codeplug-settings.md 5.2)
	radio_to_settings(&sm->set, now_ms);
}

// The codeplug changed underneath (an edit, a CPS write) or the preferences did: read them again, keep the zone and
// the channel if they still exist
#if CONFIG_ZONE_WRITE
// A zone added ahead of others or a zone deleted moves the indexes after it (zone_edit.h). Followed here: the zone in
// use (in the VFO too: the zone it goes back to) and dual watch's two channels. The saved roaming zones were moved by
// the zone write itself (zone_settle.c; a deleted one loses its flag) and the reload reads them. Returns the zone in
// use's index now; *gone: it was deleted, and the index is the zone that took its place
static uint16_t follow_zones(radio_sm_t *sm, bool *gone, uint32_t now_ms)
{
	uint32_t from = sm->zone_shifts, to = zone_edit_shifts();
	uint16_t zi = sm->view.zone_index, out;
	sm->zone_shifts = to;
	*gone = false;
	if (from == to) {
		return zi;
	}
	zone_map_t m = zone_edit_map(from, to, zi, &out);
	if (m != ZONE_MAP_LOST) {
		zi = out;
		*gone = m == ZONE_MAP_GONE;
	}
#if CONFIG_SCAN
	for (uint8_t i = 0; i < 2; i++) {
		if (!sm->dual[i].vfo && zone_edit_map(from, to, sm->dual[i].zone, &out) != ZONE_MAP_LOST) {
			sm->dual[i].zone = out;		// a deleted one: the UI finds its channel again or ends the watch
		}
	}
#endif
	(void)now_ms;
	return zi;
}

#if CONFIG_SCAN
// A checksum of the zone in use and its channel list: an edit of it ends a zone scan (its skips are by position)
static uint32_t zone_sum(const radio_sm_t *sm)
{
	uint32_t h = sm->have_channels ? 2166136261u ^ sm->zone.count : 0;
	for (uint16_t i = 0; sm->have_channels && i < sm->zone.count; i++) {
		h = (h ^ sm->zone.channels[i]) * 16777619u;
	}
	return h ^ sm->view.zone_index;
}
#endif
#endif

static void reload(radio_sm_t *sm, uint32_t now_ms)
{
	settings_t *st = &st_copy;
	roam_cancel(sm, now_ms);	// back to the site the search started from first
	uint32_t codeplug = codeplug_serial();
	storage_quick_lock();
	settings_read(st);
	uint32_t serial = settings_vfo_import_serial();
	storage_quick_unlock();
	if (serial != sm->vfo_import_serial) {
#if CONFIG_DUAL_WATCH
		uint8_t active = sm->vfo_idx;
		vfo_use(sm, 0);
#endif
		vfo_defaults(&sm->vfo_ch);
		sm->vfo_seeded = false;
		restore_vfo(sm, st, 0);
#if CONFIG_DUAL_WATCH
		vfo_use(sm, active);
#endif
		sm->vfo_import_serial = serial;
	}
#if CONFIG_DMR_ROAMING
	memcpy(sm->roam_zones, st->roam_zones, sizeof(sm->roam_zones));
	sm->roam_dirty = true;
#endif
	sm->reload_pending = false;
	sm->codeplug_serial = codeplug;
	sm->view.source = codeplug_source();
#if CONFIG_DSTAR
	radio_dstar_reload();	// the radio record's D-PRS setting
#endif
#if CONFIG_DMR
	// The cached names may be gone or new now ("" is cached too): a contact added after its ID was heard or called
	// would otherwise stay a bare ID on the screens until it fell out of the cache
	memset(sm->lookups, 0, sizeof(sm->lookups));
	sm->lookup_next = 0;
#endif
	uint16_t number = sm->have_channels ? sm->zone_ch : 0;
	bool vfo = sm->view.vfo;
	uint16_t zi = sm->view.zone_index, pos = sm->view.zone_pos;
#if CONFIG_ZONE_WRITE && CONFIG_SCAN
	uint32_t sum = zone_sum(sm);	// read by the zone scan check below
#endif
#if CONFIG_ZONE_WRITE
	bool gone;
	zi = follow_zones(sm, &gone, now_ms);
	if (gone) {
		// The zone in use was deleted: the zone that took its place (the last one when it was the last), on the
		// same channel when that zone holds it, else its first channel
		uint16_t n = codeplug_zone_count();
		zi = n > 0 && zi >= n ? (uint16_t)(n - 1u) : zi;
		pos = 0;
	}
	sm->view.zone_index = zi;
#endif
	load_own_id(sm);
	select_position(sm, zi, number, pos);
#if CONFIG_ZONE_WRITE && CONFIG_SCAN
	if (sm->scan.kind == SCAN_ZONE && zone_sum(sm) != sum) {
		scan_stop(sm, false, now_ms);
	}
#endif
	apply_prefs(sm, st);
	radio_settings_t rs;
	settings_to_radio(st, &rs);
	use_settings(sm, &rs, now_ms);
	kv_load(sm, now_ms);	// after the settings: the keys hold over the radio's own copies
#if CONFIG_RX_EXT
	// A VFO left in the receive range past the table, now off, goes back to a band the next time it is used
	if (sm->vfo_seeded && !board_in_band(sm->vfo_ch.rx_hz, false)) {
		sm->vfo_seeded = false;
	}
#if CONFIG_DUAL_WATCH
	if (sm->vfo_other.seeded && !board_in_band(sm->vfo_other.ch.rx_hz, false)) {
		sm->vfo_other.seeded = false;
	}
#endif
#endif
	if (vfo || !sm->have_channels) {
		if (VFO_AVAILABLE) {
			enter_vfo(sm, now_ms);
		} else {
			strcpy(sm->view.ch.name, "No channels");
			changed(sm);
		}
	} else {
		tune(sm, now_ms);
	}
}

#if CONFIG_RADIO_DETOUR
// A detour (docs/spec/debuglink.md 7.4): the debug link takes the radio off its home channel, mode or settings for a
// while and a deadline brings it back. Mark keeps what the settings don't (the changes for now, the talk target, the
// RAM-only P25 and NXDN settings) and holds the settings saves, so a power cut meanwhile finds the home state stored
static void detour_mark(radio_sm_t *sm, uint32_t backstop_ms, uint32_t now_ms)
{
	radio_detour_view_t *d = &sm->view.detour;
	if (d->armed) {
		sm->detour_backstop_ms = now_ms + backstop_ms;	// a second mark only moves the deadline
		return;
	}
	if (sm->hotspot || sm->view.state == RS_TX) {
		return;		// view.detour.armed stays false: the debug link answers BUSY and the host tries again
	}
	radio_detour_home_t *h = &sm->detour;
#if CONFIG_SCAN
	if (scan_on(&sm->scan)) {
		// A scan or dual watch stops first, as Cancel does (u98): back on the channel or frequency it started from,
		// or dual watch's selected channel. Home is then a real channel, the one the stored settings hold once
		// saved, so the return's check finds it; a stop the sweep had reached is never stored. This mark only
		// stops: the position waits for its save, and the runner's next mark arms. The return starts the scan again
		memset(h, 0, sizeof(*h));
		h->scan_kind = (uint8_t)sm->scan.kind;
		h->scan_lo_hz = sm->scan.lo_hz;
		h->scan_hi_hz = sm->scan.hi_hz;
		h->dual[0] = sm->dual[0];
		h->dual[1] = sm->dual[1];
		h->dual_sel = sm->dual_sel;
		sm->detour_scan = true;
		scan_stop(sm, true, now_ms);
		return;
	}
#endif
	if (!settings_hold()) {
		return;
	}
#if CONFIG_SCAN
	// The scan the last mark stopped is kept for the return (its fields only: the rest is this mark's)
	uint8_t kind = sm->detour_scan ? h->scan_kind : (uint8_t)SCAN_OFF;
	uint32_t lo_hz = h->scan_lo_hz, hi_hz = h->scan_hi_hz;
	radio_dual_ref_t dual[2] = { h->dual[0], h->dual[1] };
	uint8_t dual_sel = h->dual_sel;
	memset(h, 0, sizeof(*h));
	h->scan_kind = kind;
	h->scan_lo_hz = lo_hz;
	h->scan_hi_hz = hi_hz;
	h->dual[0] = dual[0];
	h->dual[1] = dual[1];
	h->dual_sel = dual_sel;
#else
	memset(h, 0, sizeof(*h));
#endif
	sm->detour_scan = false;
	keep_save(sm, &h->keep);
	h->monitor = sm->view.monitor;
	h->vfo = sm->view.vfo;
	h->zone = sm->view.zone_index;
	h->pos = sm->view.zone_pos;
	h->rx_hz = sm->view.ch.rx_hz;
	h->tx_hz = sm->view.ch.tx_hz;
#if CONFIG_P25
	radio_p25_default_settings(&h->p25);
#endif
#if CONFIG_NXDN
	radio_nxdn_default_settings(&h->nxdn);
#endif
	uint16_t count = d->count;
	memset(d, 0, sizeof(*d));
	d->count = count;
	d->armed = true;
	sm->detour_ms = sm->detour_poll_ms = now_ms;
	sm->detour_backstop_ms = now_ms + backstop_ms;
	sm->detour_state = (uint8_t)sm->view.state;
	sm->detour_why = 0;
	changed(sm);
}

// One VFO back as the settings hold it (radio_sm_init's way)
static void detour_vfo(radio_sm_t *sm, const settings_t *st, uint8_t idx)
{
#if CONFIG_DUAL_WATCH
	vfo_use(sm, idx);
#endif
	vfo_defaults(&sm->vfo_ch);
	sm->vfo_seeded = false;
	sm->vfo_talk_id = 0;
	sm->vfo_talk_private = false;
	restore_vfo(sm, st, idx);
}

// The scan or dual watch a mark stopped (detour_scan), started again where the radio is
static void detour_rescan(radio_sm_t *sm, uint32_t now_ms)
{
#if CONFIG_SCAN
	const radio_detour_home_t *h = &sm->detour;
	if (sm->detour_scan && h->scan_kind == SCAN_DUAL) {
		dual_start(sm, h->dual, h->dual_sel, now_ms);
	} else if (sm->detour_scan && h->scan_kind != SCAN_OFF) {
		scan_start(sm, h->scan_kind, h->scan_lo_hz, h->scan_hi_hz, 1, now_ms);
	}
#else
	(void)now_ms;
#endif
	sm->detour_scan = false;
}

// The return: false while a transmission goes on (tried again at each poll; the PTT was released)
static bool detour_return(radio_sm_t *sm, uint8_t why, uint32_t now_ms)
{
	radio_detour_view_t *d = &sm->view.detour;
	if (!d->armed) {
		detour_rescan(sm, now_ms);	// a mark that stopped a scan and never armed: the runner gave up
		return true;
	}
	if (sm->detour_why == 0 || why == RADIO_DETOUR_WHY_BACKSTOP) {	// the first reason, or the backstop's
		sm->detour_why = why;
	}
	ptt_release(sm, false, now_ms);
	if (sm->view.state == RS_TX) {
		d->returning = true;	// a reception is cut; a transmission ends first (the data a radio queued with it)
		changed(sm);
		return false;
	}
	d->mode = sm->view.ch.mode;
	d->rx_hz = sm->view.ch.rx_hz;
	scan_stop(sm, true, now_ms);
	settings_release(true);		// the live settings back to the stored ones: the VFOs, the position, radio_settings_t
	settings_t *st = &st_copy;
	settings_read(st);
	const radio_detour_home_t *h = &sm->detour;
#if CONFIG_P25
	radio_p25_use_vfo_memory(NULL, 0);
#endif
#if CONFIG_NXDN
	radio_nxdn_use_vfo_memory(NULL, 0);
#endif
#if CONFIG_YSF
	radio_ysf_use_vfo_memory(NULL, 0);
#endif
#if CONFIG_M17
	radio_m17_use_vfo_memory(NULL, 0);
#endif
#if CONFIG_DUAL_WATCH
	detour_vfo(sm, st, 1);
	detour_vfo(sm, st, 0);
	vfo_use(sm, st->vfo_index);
#else
	detour_vfo(sm, st, 0);
#endif
	sm->view.monitor = h->monitor;
#if CONFIG_DMR
	sm->one_shot = false;
#endif
	select_position(sm, st->zone_index, st->channel, st->zone_pos);
	apply_prefs(sm, st);
	radio_settings_t rs;
	settings_to_radio(st, &rs);
	use_settings(sm, &rs, now_ms);
	kv_load(sm, now_ms);
#if CONFIG_P25
	radio_p25_use_vfo_memory(NULL, 0);
	radio_p25_set_settings(&h->p25, false);
#endif
#if CONFIG_NXDN
	radio_nxdn_use_vfo_memory(NULL, 0);
	radio_nxdn_set_settings(&h->nxdn, false);
#endif
	if ((st->vfo && VFO_AVAILABLE) || !sm->have_channels) {
		if (VFO_AVAILABLE) {
			enter_vfo(sm, now_ms);
		}
	}
	keep_load(sm, &h->keep);	// the home channel's changes for now, its talk target and hear all
#if CONFIG_DMR
	sm->view.dmr.hear_all_latch = sm->hear_all_latch;
#endif
	tune(sm, now_ms);
#if CONFIG_P25
	if (radio_p25_running()) {
		radio_p25_apply(&sm->view.ch, air_number(sm), p25_own_id(sm));
	}
#endif
#if CONFIG_NXDN
	if (radio_nxdn_running()) {
		radio_nxdn_apply(&sm->view.ch, air_number(sm));
	}
	radio_nxdn_poll(&sm->view.nxdn);
	air_names(sm);
#endif
	persist(sm, now_ms);
	settings_stats_t ss;
	settings_get_stats(&ss);
	d->restored = !ss.dirty && sm->view.vfo == h->vfo && sm->view.ch.rx_hz == h->rx_hz &&
		      sm->view.ch.tx_hz == h->tx_hz && (h->vfo || (sm->view.zone_index == h->zone &&
							     sm->view.zone_pos == h->pos));
	// The scan or dual watch the detour stopped, started again from home once the check above saw home
	sm->detour_scan = true;
	detour_rescan(sm, now_ms);
	d->armed = false;
	d->returning = false;
	d->why = sm->detour_why;
	d->ms = now_ms - sm->detour_ms;
	d->count++;
	changed(sm);
	return true;
}

// While armed: the summary's counters, the backstop, a return that waits for a transmission's end
static void detour_poll(radio_sm_t *sm, uint32_t now_ms)
{
	radio_detour_view_t *d = &sm->view.detour;
	if (!d->armed) {
		return;
	}
	uint32_t dt = now_ms - sm->detour_poll_ms;
	radio_state_t was = (radio_state_t)sm->detour_state, is = sm->view.state;
	if (was == RS_RX) {
		d->rx_ms += dt;
	} else if (was == RS_TX) {
		d->tx_ms += dt;
	}
	if (is != was) {
		if (is == RS_RX) {
			d->rx_count++;
		} else if (is == RS_TX) {
			d->tx_count++;
		} else if (is == RS_TX_DENIED) {
			d->tx_denied++;
		}
	}
	if (is == RS_RX && sm->view.rssi_dbm != 0 && (d->rssi_max == 0 || sm->view.rssi_dbm > d->rssi_max)) {
		d->rssi_max = sm->view.rssi_dbm;
	}
	sm->detour_poll_ms = now_ms;
	sm->detour_state = (uint8_t)is;
	if (d->returning) {
		detour_return(sm, RADIO_DETOUR_WHY_ASKED, now_ms);
	} else if ((int32_t)(now_ms - sm->detour_backstop_ms) >= 0) {
		detour_return(sm, RADIO_DETOUR_WHY_BACKSTOP, now_ms);
	}
}
#endif

#if CONFIG_NET_USRP
// A host transmission whose audio stopped coming ends here too: the network service's own watchdog doesn't run while
// the USB link isn't in network mode (a personality switch mid-transmission)
static void host_audio_watch(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->ptt || !sm->host_audio) {
		return;
	}
	uint32_t p = audio_mux_host_pushes();
	if (p != sm->host_pushes) {
		sm->host_pushes = p;
		sm->host_push_ms = now_ms;
	} else if ((now_ms - sm->host_push_ms) >= AUDIO_MUX_HOST_STALE_MS) {
		ptt_release(sm, false, now_ms);
	}
}

#endif
#if CONFIG_BEEP || CONFIG_DMR || CONFIG_P25 || CONFIG_M17   // its only users; without them, it would be unused (a warning)
// The PCM stream the radio's own users (beeps, DMR voice) take: the board's, its speaker blocks sent to the board's
// second output while the stream's can't be heard (spk_aux.h), shared with a host audio session
static const hal_audio_t *pcm_audio(void)
{
#if AUDIO_MUX_BUILT
	return audio_mux_wrap(board.audio);	// the mux runs the second output's step itself
#else
	return spk_aux_stream(board.audio);
#endif
}
#endif

#if CONFIG_BEEP && (CONFIG_DMR || CONFIG_M17 || (CONFIG_P25 && CONFIG_IMBE))
// The mic gate of every voice path that transmits (docs/spec/radio-features.md 4): the AMBE one (DMR, NXDN, YSF DN and
// VD), M17's and P25's. Closed while a beep's sound can reach the mic (beep_mic_echo: from the block after it first
// sounded until its audio has left the board and a tail has passed), or while a sound is on the speaker's second output (it plays later than the
// stream's), so a talk permit or any other beep never goes on air with the voice. Open when a host audio session's
// samples replace the mic (they never hear the speaker), or when DMR itself transmits on a board whose audio path drops
// the speaker audio for the whole of a DMR transmission (hal_audio_t.speaker_blocked): its speaker sounds nothing the
// mic could hear. NXDN and YSF on the same voice path have no such hold. Audio task
static bool tx_mic_gate_for(bool dmr)
{
#if CONFIG_NET_USRP
	if (audio_mux_host_mic()) {
		return false;
	}
#endif
	if (dmr && board.audio != NULL && board.audio->speaker_blocked != NULL) {
		return false;
	}
	return beep_mic_echo() || spk_aux_busy(board.audio);
}

#if CONFIG_DMR
// The AMBE voice path's: DMR unless NXDN or YSF runs it
static bool dmr_mic_gate(void)
{
	bool dmr = true;
#if CONFIG_NXDN
	dmr = dmr && !radio_nxdn_running();
#endif
#if CONFIG_YSF
	dmr = dmr && !radio_ysf_running();
#endif
	return tx_mic_gate_for(dmr);
}
#endif

#if CONFIG_M17 || (CONFIG_P25 && CONFIG_IMBE)
// The air modes' own voice paths (M17, P25)
static bool air_mic_gate(void)
{
	return tx_mic_gate_for(false);
}
#endif
#endif

void radio_sm_init(radio_sm_t *sm, uint32_t now_ms)
{
	settings_t st;
	storage_quick_lock();
	settings_read(&st);	// a zone add or delete a power cut interrupted is settled first (radio_core_start)
	uint32_t vfo_import_serial = settings_vfo_import_serial();
	storage_quick_unlock();
#if CONFIG_POSITION
	position_init();
	position_load(&st);
#endif

	memset(sm, 0, sizeof(*sm));
	sm->vfo_import_serial = vfo_import_serial;
#if CONFIG_DMR_AES
	radio_aes_start(st.aes_mi_res, st.aes_migration != SETTINGS_AES_READY);
#endif
#if CONFIG_SFR
	direct_sm = sm;
	if (board.radio->dmr_direct_query != NULL) {
		board.radio->dmr_direct_query(sfr_repeats_now);
	}
#endif
	sm->audio_out = -1;
#if CONFIG_APRS_RX
	sm->speaker_mute_out = -1;
#endif
	sm->rx_open_out = -1;
	noise_floor_reset(&sm->floor);	// not known yet: no voice peak hold before an idle poll measured it
#if CONFIG_VOICE_PROMPTS
	sm->voice_area_seen = voice_area_serial();	// the pack radio_task opens after this is the area as it is now
#endif
#if CONFIG_SATELLITE_TLE
	sm->satellite_view.squelch = RADIO_SAT_SQUELCH_NONE;	// 0 would read as an open pass squelch
#endif
	sm->view.sq_force = RADIO_SAT_SQUELCH_NONE;		// the radio's own squelch
	sm->green_out = -1;
	sm->blue_out = -1;
#if CONFIG_BCAST_FM
	sm->bcast_audio_out = -1;
	sm->bcast_volume_out = -1;
#endif
	sm->red_out = -1;
#if CONFIG_DUAL_WATCH
	sm->rx2_audio_out = -1;
#endif
	sm->volume_sent = -1;
	sm->vol_step = RADIO_VOLUME_DEFAULT;
	sm->vol_override = -1;
	sm->knob_seen = -1;
	sm->vol_hold = false;
	sm->view.volume = -1;
	sm->view.volume_knob = -1;
	sm->view.volume_b = -1;
	sm->view.volume_override = -1;
	sm->view.volume_step = RADIO_VOLUME_DEFAULT;
	sm->base_squelch = RADIO_SQUELCH_DEFAULT;
	sm->view.squelch = RADIO_SQUELCH_DEFAULT;
	settings_to_radio(&st, &sm->set);	// as saved (docs/spec/settings-store.md 3)
#if CONFIG_DMR
	sm->dmr_killed = (st.t3_kill & SETTINGS_T3_KILLED) != 0;	// a kill holds in a build without trunking too
	sm->view.dmr.killed = sm->dmr_killed;
#endif
#if CONFIG_DMR_TRUNK
	t3m.killed = false;	// a start: the kill is the settings' (dmr_killed) from here on
#endif
#if CONFIG_DMR_ROAMING
	roam_cfg_t rc;
	roam_cfg_of(&sm->set, &rc);
	roam_init(&sm->roam, &rc);
	memcpy(sm->roam_zones, st.roam_zones, sizeof(sm->roam_zones));
	sm->roam_dirty = true;
#endif
	sm->view.tot_s = sm->set.tot_s;
	sm->activity_ms = now_ms;
	batt_init(&sm->batt);
#if CONFIG_BEEP
	beep_init(pcm_audio());
	beep_init_tone(pcm_audio() == NULL && board.radio != NULL ? board.radio->beep_tone : NULL,
		       board.radio != NULL ? board.radio->beep_lead_ms : 0);
#endif
	step_update(sm);
	sm->view.source = codeplug_source();
	sm->codeplug_serial = codeplug_serial();
#if CONFIG_ZONE_WRITE
	sm->zone_shifts = zone_edit_shifts();
#endif

#if CONFIG_DUAL_WATCH
	vfo_defaults(&sm->vfo_ch);	// the second VFO first, then moved to vfo_other
	restore_vfo(sm, &st, 1);
	sm->vfo_other = (radio_vfo_t){ sm->vfo_ch, sm->vfo_seeded, sm->vfo_talk_id, sm->vfo_talk_private };
	sm->vfo_seeded = false;
	sm->vfo_talk_id = 0;
	sm->vfo_talk_private = false;
#endif
	vfo_defaults(&sm->vfo_ch);
	restore_vfo(sm, &st, 0);
#if CONFIG_DUAL_WATCH
	vfo_use(sm, st.vfo_index);
#endif

	sm->board_mode = RADIO_MODE_FM;
	board.radio->set_mode(RADIO_MODE_FM);

#if CONFIG_DMR
	bool modem_voice = board_modem_voice();
	sm->codec = modem_voice ||
			(board.vocoder != NULL && board.vocoder->present != NULL && board.vocoder->present());
	sm->view.dmr.codec = sm->codec;
	dmr_call_init(board.dmr);	// board.dmr NULL: DMR channels receive nothing and refuse PTT
#if CONFIG_DMR_DATA_CORE	// dmrData.c is built with the data features only
	dmrDataSetClearedBitsRepair(board.dmr != NULL && board.dmr->clears_crc9);
#endif
	ambeVoiceInit(pcm_audio(), board.vocoder);
	ambeVoiceSetSpkGainQ8(radio_voice_gain_q8());	// no effect on a modem that decodes the voice itself
	if (modem_voice) {
		dmr_call_set_voice(&modem_voice_sink, &modem_voice_source);
	} else {
		dmr_call_set_voice(ambeVoiceSink(), ambeVoiceSource());
	}
#if CONFIG_BEEP
	ambeVoiceSetMixer(beep_mix);	// beeps while the voice stream owns the PCM audio
	ambeVoiceSetMicGate(dmr_mic_gate);	// ... and kept off the air: the mic hears the speaker
#endif
#if CONFIG_DMR_DATA_CORE
	data_init(sm);
#endif
#endif
#if CONFIG_NXDN
	// The stored NXDN radio default, here only: a settings reload or a detour's end keeps the RAM settings (a
	// temporary talk target, the debug link's)
	radio_nxdn_init((st.nxdn_flags & SETTINGS_NXDN_9600) != 0, st.nxdn_rx_ran, st.nxdn_tx_ran, st.nxdn_tg);
#endif
#if CONFIG_YSF
	radio_ysf_init(st.ysf_vfo & SETTINGS_YSF_VOICE, (st.ysf_vfo & SETTINGS_YSF_NARROW) != 0);
#endif
#if CONFIG_M17
	radio_m17_init(pcm_audio());
	radio_m17_seed(st.m17_vfo, st.m17_dest);
#if CONFIG_BEEP
	radio_m17_set_mixer(beep_mix);	// beeps while the M17 voice stream owns the PCM audio
	radio_m17_set_mic_gate(air_mic_gate);	// and none of them on air
#endif
#endif
#if CONFIG_DSTAR
	radio_dstar_init();	// its voice is P25's path, with P25's beep mixer
#endif
#if CONFIG_P25
	radio_p25_init(pcm_audio());
	radio_p25_seed(st.p25_nac, st.p25_tg);	// the stored radio default, here only as NXDN's
#if CONFIG_IMBE && CONFIG_BEEP
	p25VoiceSetMixer(beep_mix);
	p25VoiceSetMicGate(air_mic_gate);	// ... and kept off the air (tx_mic_gate_for)
#endif
#endif

	kv_load(sm, now_ms);

	// The saved zone and channel; else zone 0 and its first channel; if zone 0 has none, the first zone that has one
	load_own_id(sm);
	select_position(sm, st.zone_index, st.channel, st.zone_pos);
	apply_prefs(sm, &st);
#if CONFIG_DMR
	sm->hs_power = sm->view.hs_power = default_power();
	sm->hs_rf_level = RADIO_HS_RF_OWN;
#endif
	sm->view.safe_start = safe_start;
	// After a crash, a channel of an air mode gives way to the VFO (FM, restore_vfo): the user goes back to it
	bool air_ch = safe_start && sm->have_channels && air_mode(sm->view.ch.mode);
	if (!sm->have_channels || (st.vfo && VFO_AVAILABLE) || (air_ch && VFO_AVAILABLE)) {
		if (VFO_AVAILABLE) {
			enter_vfo(sm, now_ms);
		} else {
			strcpy(sm->view.ch.name, "No channels");	// built without a VFO and nothing programmed: nothing to tune
		}
	} else {
		tune(sm, now_ms);
	}
	sm->rssi_published = sm->view.rssi_dbm;
	safe_start = false;
#if CONFIG_APRS
	aprs_init(now_ms);
#endif
}


#if CONFIG_FM_TX_TONES
// The 1750 Hz burst: on keys up (FM channel, the usual TX checks) if not transmitting yet
static void tone_burst(radio_sm_t *sm, bool on, uint32_t max_ms, uint32_t now_ms)
{
	if (on) {
		if (sm->view.tone_burst) {
			return;
		}
		sm->burst_timed = sm->burst_held = sm->burst_key_owned = false;
		sm->burst_ms = sm->burst_end_ms = 0;
		if (sm->view.ch.mode != RADIO_MODE_FM || sm->hotspot || board.radio->tx_tone == NULL) {
			beep(sm, BEEP_ERROR);
			return;
		}
		if (sm->view.state != RS_TX || !sm->ptt) {
			ptt_down(sm, now_ms, false);
			sm->burst_keyed = sm->ptt;	// held by the burst, even when refused (the deny shows until release)
			if (sm->view.state != RS_TX) {
				return;
			}
		}
		roger_cancel(sm);
		dtmf_cancel(sm, now_ms);
#if CONFIG_MDC1200
		mdc_cancel(sm);		// the burst has the transmitter: no ID before or over it
#endif
		if (tx_tone(RADIO_BURST_HZ)) {
			sm->view.tone_burst = true;
			sm->burst_end_ms = max_ms != 0 ? (now_ms + max_ms) | 1u : 0;	// | 1: never 0, "no limit"
			changed(sm);
		} else {
			beep(sm, BEEP_ERROR);
			if (sm->burst_keyed) {
				ptt_release(sm, false, now_ms);
			}
		}
		return;
	}
	sm->burst_timed = sm->burst_held = sm->burst_key_owned = false;
	sm->burst_ms = sm->burst_end_ms = 0;
	if (sm->view.tone_burst) {
		tx_tone(0);
		sm->view.tone_burst = false;
		changed(sm);
	}
	if (sm->burst_keyed) {
		sm->burst_keyed = false;
		ptt_release(sm, false, now_ms);
	}
}
#endif

#if CONFIG_FM_TX_TONES
// A channel with its tone burst on (channel_t.tone_burst): each PTT key-up opens with one timed burst, as the Tone
// burst key pressed during PTT does; the microphone follows. Nothing on a channel or board that can't send it
static void channel_burst(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->view.ch.tone_burst || sm->view.vfo || sm->view.ch.mode != RADIO_MODE_FM || sm->hotspot || sm->host_audio ||
	    board.radio->tx_tone == NULL || sm->view.state != RS_TX || sm->view.tone_burst ||
	    sm->view.split != RADIO_SPLIT_OFF) {	// talkaround and reverse: not to the repeater's input
		return;
	}
#if CONFIG_REPEATER_OPERATION
	if (sm->view.repeater_operation != RADIO_REPEATER_NORMAL) {
		return;	// the automatic access burst belongs to the repeater input
	}
#endif
	tone_burst(sm, true, 0, now_ms);
	sm->burst_timed = sm->view.tone_burst;
	sm->burst_held = false;
	sm->burst_ms = sm->burst_timed ? now_ms : 0;
}
#endif

// What radio_sm_request does around a request's own work. A request is the user doing something unless it says
// otherwise: it counts as activity, an APRS transmission gives way and a roaming search goes back where it started
enum {
	RQ_ALERT	= 1u << 0,	// not the user: no activity, nothing gives way (beeps, vibration, the volume)
	RQ_KEEP_APRS	= 1u << 1,	// an APRS transmission carries on
	RQ_KEEP_ROAM	= 1u << 2,	// a roaming search carries on
	RQ_RETUNES	= 1u << 3,	// changes what the receiver is tuned to: a scan ends first (it stays where it is)
	RQ_SELECTED	= 1u << 4,	// acts on the channel the receiver is on: in dual watch the selected one
};

static const uint8_t req_flags[RREQ_COUNT] = {
	[RREQ_BEEP] = RQ_ALERT,
	[RREQ_SAY] = RQ_KEEP_APRS | RQ_KEEP_ROAM,
	[RREQ_MIC] = RQ_ALERT | RQ_KEEP_APRS,
	[RREQ_VIBRATE] = RQ_ALERT,
	[RREQ_VOLUME] = RQ_ALERT,
	[RREQ_VOLUME_OVERRIDE] = RQ_ALERT,
	[RREQ_VOLUME_HOLD] = RQ_ALERT,
	[RREQ_DMR_FOCUS] = RQ_KEEP_APRS | RQ_KEEP_ROAM,
	[RREQ_SETTINGS] = RQ_KEEP_APRS | RQ_KEEP_ROAM,
	[RREQ_RETUNE] = RQ_KEEP_APRS,
	[RREQ_ROAM] = RQ_KEEP_ROAM,
	[RREQ_CH_STEP] = RQ_RETUNES,
	[RREQ_ZONE_POS] = RQ_RETUNES,
	[RREQ_ZONE] = RQ_RETUNES,
	[RREQ_VFO] = RQ_RETUNES,
	[RREQ_VFO_STEP] = RQ_RETUNES,
	[RREQ_VFO_SET] = RQ_RETUNES,
	[RREQ_VFO_TX] = RQ_RETUNES,
	[RREQ_VFO_COPY] = RQ_RETUNES,
	[RREQ_VFO_SFR] = RQ_RETUNES,
	[RREQ_BANDWIDTH] = RQ_RETUNES,
	[RREQ_TONE] = RQ_RETUNES,
	[RREQ_MODE] = RQ_RETUNES,
	[RREQ_DMR_TS] = RQ_RETUNES,
	[RREQ_DMR_CC] = RQ_RETUNES,
	[RREQ_SPLIT] = RQ_RETUNES,
	[RREQ_POWER] = RQ_SELECTED,
	[RREQ_SQUELCH] = RQ_SELECTED,
	[RREQ_CLEAR_TEMP] = RQ_SELECTED,
	[RREQ_DMR_TARGET] = RQ_SELECTED,
	[RREQ_DMR_CONTACT] = RQ_SELECTED,
	[RREQ_DMR_CALL_BACK] = RQ_SELECTED,
	[RREQ_DMR_TARGET_CLEAR] = RQ_SELECTED,
	[RREQ_DMR_HEAR_ALL] = RQ_SELECTED,
};

// --- The requests' own work (radio_sm_request). busy: transmitting, a hotspot or the air bench has the radio ---

// A step request's count, its direction aside
static int req_steps(const radio_req_t *req)
{
	// (RREQ_DUAL packs a channel into arg, RADIO_DUAL_VFO in bit 31: INT32_MIN can't be negated, and isn't a step)
	return req->arg > 0 ? req->arg : req->arg != INT32_MIN ? -req->arg : INT32_MAX;
}

static void ch_step_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	int dir = req->arg > 0 ? 1 : -1;
	int steps = req_steps(req);
	if (busy || steps == 0) {
		return;
	}
	for (int i = 0; i < steps; i++) {
		if (sm->view.vfo) {
			vfo_step(sm, dir, now_ms);
		} else {
			channel_step(sm, dir, now_ms);
		}
	}
}

static void vfo_step_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	int dir = req->arg > 0 ? 1 : -1;
	int steps = req_steps(req);
	if (busy || !sm->view.vfo) {
		return;
	}
	for (int i = 0; i < steps; i++) {
		vfo_step(sm, dir, now_ms);
	}
}

static void zone_pos_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	channel_t ch;
	if (busy || !sm->have_channels || req->arg < 0 || req->arg >= sm->view.zone_size) {
		return;
	}
	uint16_t pos = (uint16_t)req->arg;
	if (channel_read(codeplug_zone_at(&sm->zone, pos), &ch)) {
		set_channel(sm, pos, &ch);
		tune(sm, now_ms);
	}
}

static void zone_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	zone_t z;
	uint16_t pos;
	channel_t ch;
	if (busy || req->arg < 0 || (req->arg >= codeplug_zone_count() && req->arg != CODEPLUG_ZONE_ALL)) {
		return;
	}
	if (read_zone((uint16_t)req->arg, &z) && find_channel(&z, 0, 1, &pos, &ch)) {
		set_zone(sm, (uint16_t)req->arg, &z);
		set_channel(sm, pos, &ch);
		sm->have_channels = true;
		tune(sm, now_ms);
	}
}

static void vfo_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	if (busy || !VFO_AVAILABLE || (req->arg != 0) == sm->view.vfo) {
		return;
	}
	if (req->arg != 0) {
		enter_vfo(sm, now_ms);
	} else {
		leave_vfo(sm, now_ms);
	}
}

#if CONFIG_DUAL_WATCH
static void vfo_swap_request(radio_sm_t *sm, bool busy, uint32_t now_ms)
{
	if (busy || !VFO_AVAILABLE || !sm->view.vfo || dual_running(sm)) {
		return;
	}
	// Stop a standalone frequency scan before swapping; a rejected request must leave dual watch running.
	scan_stop(sm, false, now_ms);
	vfo_use(sm, (uint8_t)!sm->vfo_idx);
	enter_vfo(sm, now_ms);
}
#endif

static void vfo_set_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	if (busy || !VFO_AVAILABLE || req->arg <= 0 || !board_in_band((uint32_t)req->arg, false)) {
		return;
	}
	vfo_set_hz(sm, (uint32_t)req->arg);
	if (sm->view.vfo) {
		tune(sm, now_ms);
	} else {
		enter_vfo(sm, now_ms);
	}
}

// The receiver stays as it is: TX is set up at the next key-up. DMR works out repeater or direct from the split, so
// the call stack is set up again (it publishes the view)
static void vfo_tx_request(radio_sm_t *sm, const radio_req_t *req, bool busy)
{
	uint32_t tx = req->arg > 0 ? (uint32_t)req->arg : sm->vfo_ch.rx_hz;
	if (busy || !sm->view.vfo || req->arg < 0 || !board_in_band(tx, true)) {
		return;
	}
	sm->vfo_ch.tx_hz = tx;
	sm->view.ch.tx_hz = tx;
#if CONFIG_DMR
	dmr_reconfigure_sfr(sm);
#else
	changed(sm);
#endif
}

static void vfo_step_size_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
	if ((req->arg == 0 || (req->arg >= 1000 && req->arg <= 1000000)) && (uint32_t)req->arg != sm->vfo_step_set) {
		sm->vfo_step_set = (uint32_t)req->arg;
		settings_t *st = settings_begin();
		st->vfo_step_hz = sm->vfo_step_set;
		settings_end(now_ms);
		changed(sm);
	}
}

static void ptt_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
#if CONFIG_SATELLITE_TLE && CONFIG_FM_TX_TONES
	if (sm->satellite_arm_active) {
		return;	// Keep the operator-requested arm burst at its full duration
	}
#endif
#if CONFIG_FM_TX_TONES
	if (sm->burst_keyed) {
		sm->burst_keyed = req->arg == 0;	// PTT pressed during a burst takes the transmission over
		return;
	}
#endif
#if CONFIG_DMR_EMERGENCY
	if (sm->em_keyed) {
		sm->em_keyed = req->arg == 0;	// PTT pressed during the hot mic takes the transmission over
		return;
	}
#endif
#if CONFIG_VOX
	if (sm->vox_keyed) {
		if (req->arg != 0) {
			sm->vox_keyed = false;		// PTT takes a VOX transmission over
			sm->view.vox_keyed = false;
			changed(sm);
		}
		return;
	}
#endif
	if (req->arg == 0) {
		ptt_up(sm, now_ms);
		return;
	}
	if (!sm->ptt) {
		sm->host_audio = req->arg == 2;	// a transmission keeps the source it started with
#if CONFIG_NET_USRP
		sm->host_pushes = audio_mux_host_pushes();
		sm->host_push_ms = now_ms;
#endif
	}
#if CONFIG_FM_TX_TONES
	bool was_tx = sm->view.state == RS_TX && !sm->view.tx_auto;	// the radio's own transmission is not the user's key-up
#endif
	ptt_down(sm, now_ms, !sm->host_audio);
#if CONFIG_PA_LEVEL_GUIDE
	if (sm->view.pa_trial == RADIO_PA_KEYED)
		return;
#endif
#if CONFIG_FM_TX_TONES
	if (!was_tx) {
		channel_burst(sm, now_ms);
	}
#endif
}

static void monitor_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
#if CONFIG_SCAN && CONFIG_DUAL_WATCH
	// Before the DMR test: the receiver may be on the other channel, of the other mode
	if (req->arg == 1 && dual_running(sm)) {
		dual_to_selected(sm, now_ms);
	}
#else
	(void)now_ms;
#endif
#if CONFIG_DMR
	// arg 1 down, 0 up, 2 up after the key's hold function ran. DMR: a short press toggles digital monitor (the hear
	// all latch) on its release, so a hold can do something else (#19); FM: the squelch is open while the key is
	// held. A key held across a change to DMR is still released here
	if (req->arg == 1) {
		sm->dmon_press = radio_dmon_mode(&sm->view.ch) && !sm->view.monitor;
	}
	if (sm->dmon_press) {
		// A press that starts on DMR is a digital monitor press, released wherever: a scan's stop is shorter than a
		// press, so the release often comes on the next stop, which may be FM. Off a scan, only on DMR
		if (req->arg != 1) {
			sm->dmon_press = false;
			if (req->arg == 0 && (radio_dmon_mode(&sm->view.ch) || scan_carries_hear_all(sm))) {
				set_hear_all_latch(sm, !hear_all_on(sm));
			}
		}
		return;
	}
	if (radio_dmon_mode(&sm->view.ch) && !sm->view.monitor) {	// NXDN and P25 as DMR (nxdn.md 6.5)
		if (req->arg == 0) {
			set_hear_all_latch(sm, !hear_all_on(sm));
		}
		return;
	}
#endif
	if (sm->view.monitor != (req->arg == 1)) {
		sm->view.monitor = req->arg == 1;
		outputs(sm);
		changed(sm);
	}
}

static void power_request(radio_sm_t *sm, const radio_req_t *req)
{
	int n = board.power_count;
	if (n == 0 || req_steps(req) == 0) {
		return;
	}
	int p = ((sm->view.power + req->arg) % n + n) % n;
	sm->view.power = (uint8_t)p;
	if (sm->view.vfo) {	// the VFO's own power, kept like its other settings (#486)
		sm->view.ch.power = sm->vfo_ch.power = (uint8_t)p;
	}
	sm->temp_power = sm->view.power != channel_power(&sm->view.ch);
	set_temporary(sm);
#if CONFIG_DMR
	hotspot_follow_power(sm);
#endif
	changed(sm);
}

static void squelch_request(radio_sm_t *sm, const radio_req_t *req)
{
#if CONFIG_SATELLITE_TLE
	satellite_squelch_user(sm);	// even at the end of the range: the press asks for the radio's squelch back
#endif
	int s = sm->view.squelch + req->arg;
	if (s < 0) {
		s = 0;
	} else if (s > RADIO_SQUELCH_MAX) {
		s = RADIO_SQUELCH_MAX;
	}
	if (s == sm->view.squelch) {
		return;
	}
	sm->view.squelch = (uint8_t)s;
	if (sm->view.vfo) {	// squelch is radio-wide: in the VFO it becomes the default, as a channel save does
		sm->base_squelch = sm->view.squelch;
		sm->squelch_save = true;
	}
	sm->temp_squelch = sm->view.squelch != channel_squelch(sm);
	set_temporary(sm);
#if CONFIG_SATELLITE_TLE
	squelch_force_view(sm);
#endif
	changed(sm);
}

static void clear_temp_request(radio_sm_t *sm, bool busy, uint32_t now_ms)
{
#if CONFIG_REPEATER_OPERATION
	if ((busy || sm->ptt) && sm->view.repeater_operation != RADIO_REPEATER_NORMAL) {
		return;	// keep the effective pair until the transmitter has released it
	}
#endif
	if (!sm->view.temporary) {
		return;
	}
	if (clear_temporary(sm)) {
		if (busy) {
			sm->retune_pending = true;
		} else {
			tune(sm, now_ms);
		}
	}
	changed(sm);
}

// Talkaround, reverse or back to the channel's own frequencies and tones (radio-features.md 6.3). No reverse on DMR
// (see split_dmr). Not during a satellite pass or while its end's restore waits: Doppler, then the restore, set the
// frequencies
static void split_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	uint32_t want = (uint32_t)req->arg;
	// The split in effect: nothing (split_apply would drop a tone chosen for now, and tune() cut a reception)
	if (busy || want >= RADIO_SPLIT_COUNT || want == sm->view.split || !sm->view.split_ok ||
	    (want == RADIO_SPLIT_REVERSE && sm->view.ch.mode == RADIO_MODE_DMR)) {
		return;
	}
#if CONFIG_SATELLITE_TLE
	if (sm->satellite_session || sm->satellite_pending) {
		return;
	}
#endif
	sm->view.split = (uint8_t)want;
	split_apply(sm);
	set_temporary(sm);
	tune(sm, now_ms);	// the receiver's frequency and tone, and the DMR stack's (direct on the one frequency)
}

static void bandwidth_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	if (busy || sm->view.ch.mode != RADIO_MODE_FM || (req->arg != RADIO_BW_12K5 && req->arg != RADIO_BW_25K) ||
			req->arg == sm->view.ch.bw) {
		return;
	}
	sm->view.ch.bw = (uint8_t)req->arg;
	if (sm->view.vfo) {
		sm->vfo_ch.bw = sm->view.ch.bw;
	}
	set_temporary(sm);
	tune(sm, now_ms);
}

static void tone_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	uint8_t which = (uint8_t)(((uint32_t)req->arg >> 24) & 3u);
	subtone_t t = { (uint8_t)(((uint32_t)req->arg >> 16) & 0xFFu), (uint16_t)req->arg };
	if (t.type == TONE_NONE) {
		t.value = 0;
	}
	if (busy || sm->view.ch.mode != RADIO_MODE_FM || which == 0 || !tones_valid(&t)) {
		return;
	}
	bool rx_changed = (which & RADIO_TONE_RX) && !same_tone(&t, &sm->view.ch.rx_tone);
	bool tx_changed = (which & RADIO_TONE_TX) && !same_tone(&t, &sm->view.ch.tx_tone);
	if (which & RADIO_TONE_TX) {
		sm->view.ch.tx_tone = t;
	}
	if (which & RADIO_TONE_RX) {
		sm->view.ch.rx_tone = t;
	}
	if (sm->view.vfo) {
		sm->vfo_ch.tx_tone = sm->view.ch.tx_tone;
		sm->vfo_ch.rx_tone = sm->view.ch.rx_tone;
	}
	set_temporary(sm);
	if (rx_changed) {
		tune(sm, now_ms);	// the receiver's tone detector
	} else if (tx_changed) {
		changed(sm);		// used on the next PTT
	}
}

#if CONFIG_TONE_SEARCH
static void tone_search_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	if (req->arg == RADIO_TONE_SEARCH_CANCEL) {
		tone_search_stop(sm);
		return;
	}
	if (req->arg == RADIO_TONE_SEARCH_USE) {
		if (sm->tone_search.phase == TONE_SEARCH_FOUND) {
			subtone_t t = sm->tone_search.found;
			tone_search_stop(sm);
			radio_req_t use = { .type = RREQ_TONE, .arg = radio_tone_arg(RADIO_TONE_RX, t) };
			tone_request(sm, &use, busy, now_ms);	// a temporary change, as on the Tones screen
		}
		return;
	}
	if (req->arg != RADIO_TONE_SEARCH_CTCSS && req->arg != RADIO_TONE_SEARCH_DCS) {
		return;
	}
	if (busy || sm->ptt || sm->view.monitor || sm->view.ch.mode != RADIO_MODE_FM || sm->view.am || sm->view.bcast ||
	    parked(&sm->view.ch) || !(board.caps & CAP_TONE_SEARCH) || board.radio->rx_tone_test == NULL) {
		return;
	}
#if CONFIG_SCAN
	if (scan_on(&sm->scan)) {
		return;	// scan and dual watch move the receiver
	}
#endif
	tone_search_stop(sm);
	end_reception(sm, now_ms);
	tone_search_start(&sm->tone_search, req->arg == RADIO_TONE_SEARCH_DCS, now_ms);
	tone_search_show(sm);
	outputs(sm);	// the speaker closes
}
#endif

#if CONFIG_DMR
static void dmr_contact_request(radio_sm_t *sm, const radio_req_t *req)
{
	contact_t c;
	if (req->arg > 0 && req->arg <= 0xFFFF && codeplug_contact((uint16_t)req->arg, &c)) {
		dmr_set_manual(sm, c.id, c.type == CONTACT_PRIVATE, c.timeslot, true);
	}
}

static void dmr_call_back_request(radio_sm_t *sm)
{
	const dmr_call_view_t *cv = dmr_call_view();
	if (sm->dmr_running && cv->last_heard_ms != 0) {
		const dmr_caller_t *l = &cv->last_heard;
		dmr_set_manual(sm, l->group ? l->dst : l->src, !l->group, 0, false);
	}
}

static void dmr_target_clear_request(radio_sm_t *sm)
{
	if (!sm->manual && !sm->one_shot) {
		return;
	}
	sm->manual = false;
	sm->one_shot = false;
	if (sm->dmr_running) {
		dmr_configure(sm);
		sm->dmr_serial = dmr_call_view()->serial - 1u;
	}
	changed(sm);
}

static void dmr_cc_request(radio_sm_t *sm, const radio_req_t *req, bool busy)
{
	if (busy || sm->view.ch.mode != RADIO_MODE_DMR || req->arg < 0 || req->arg > 15 ||
			req->arg == sm->view.ch.color_code) {
		return;
	}
	sm->view.ch.color_code = (uint8_t)req->arg;
	if (sm->view.vfo) {
		sm->vfo_ch.color_code = sm->view.ch.color_code;	// the VFO's own, not a temporary change
	}
	set_temporary(sm);
	dmr_reconfigure_sfr(sm);
}

#if CONFIG_SFR
// The VFO's SFR role (sfr.md 4): byte A as a channel's, taken as a channel's at a tune (a repeater role takes the
// modem, a user role the inbound slot). Kept in DMR and FM alike: it acts only in DMR
static void vfo_sfr_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	uint8_t a = (uint8_t)req->arg;
	if (busy || !sm->view.vfo || req->arg < 0 || req->arg > 0xFF || (a & 0x07u) >= SFR_ROLE_NUM_STORED) {
		return;
	}
	if (((a & 0x07u) != 0 ? a : 0) == sm->vfo_ch.sfr_a) {
		return;		// the same role again: a retune would only interrupt a running repeater
	}
	vfo_sfr_set(&sm->vfo_ch, a);
	vfo_sfr_set(&sm->view.ch, a);
	tune(sm, now_ms);
}
#endif

// A temporary mode change is allowed (a channel of a kind keeps the kind's mode, channel-modes.md 6)
static bool mode_allowed(const radio_sm_t *sm, int32_t mode)
{
	if ((!sm->view.vfo && sm->view.ch.kind != CODEPLUG_KIND_NONE) || mode == sm->view.ch.mode) {
		return false;
	}
	switch (mode) {
	case RADIO_MODE_FM:
		return sm->view.vfo ? CONFIG_VFO_FM : CONFIG_FM;
	case RADIO_MODE_DMR:
		return !radio_listen_band(sm->view.ch.rx_hz) && !(sm->view.vfo && !CONFIG_VFO_DMR);
	case RADIO_MODE_P25:
		return p25_ok() && !radio_listen_band(sm->view.ch.rx_hz);
	case RADIO_MODE_NXDN:
		return nxdn_ok() && !radio_listen_band(sm->view.ch.rx_hz);
	case RADIO_MODE_YSF:
		return ysf_ok() && !radio_listen_band(sm->view.ch.rx_hz);
	case RADIO_MODE_M17:
		return m17_ok() && !radio_listen_band(sm->view.ch.rx_hz);
	case RADIO_MODE_DSTAR:
		return dstar_ok() && !radio_listen_band(sm->view.ch.rx_hz);
	default:
		return false;
	}
}

static void mode_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	if (busy || !mode_allowed(sm, req->arg)) {
		return;
	}
#if CONFIG_REPEATER_OPERATION
	if (sm->view.repeater_operation != RADIO_REPEATER_NORMAL) {
		repeater_apply(sm, RADIO_REPEATER_NORMAL);
	}
#endif
	sm->view.ch.mode = (uint8_t)req->arg;
	if (sm->view.ch.mode == RADIO_MODE_DMR && sm->view.ch.timeslot != 2) {
		sm->view.ch.timeslot = 1;
	}
	split_dmr(sm);
	if (sm->view.vfo) {
		sm->vfo_ch.mode = sm->view.ch.mode;	// the VFO's own mode, not a temporary change
		sm->vfo_ch.timeslot = sm->view.ch.timeslot;
		vfo_memory_fields(&sm->vfo_ch, &sm->vfo_memory[sm->vfo_idx]);
		vfo_memory_fields(&sm->view.ch, &sm->vfo_memory[sm->vfo_idx]);
	}
	set_temporary(sm);
	tune(sm, now_ms);	// the call stack starts or stops with the mode
}

#if CONFIG_MODE_SEARCH
// Every burst heard while the search is on DMR: the ones that show a transmitter, not noise. A good CRC counts 2, an
// idle burst 1 (a 48-bit sync, then its slot type's Golay code); another color code starts over
static bool mode_search_burst(const dmr_burst_t *b, uint32_t now_ms, void *ctx)
{
	radio_sm_t *sm = ctx;
	uint8_t points = 0;
	(void)now_ms;
	switch (b->kind) {
	case DMR_BURST_IDLE:
		points = b->sync == DMR_SYNC_BS;
		break;
	case DMR_BURST_PI_HEADER:
	case DMR_BURST_VOICE_LC_HEADER:
	case DMR_BURST_TERMINATOR_LC:
	case DMR_BURST_CSBK:
	case DMR_BURST_MBC_HEADER:
	case DMR_BURST_DATA_HEADER:
	case DMR_BURST_USBD:
		points = b->crc_ok ? 2 : 0;
		break;
	default:
		break;
	}
	if (points != 0) {
		if (sm->ms_score == 0 || sm->ms_cc != b->cc) {
			sm->ms_score = 0;
			sm->ms_cc = b->cc;
		}
		sm->ms_score = (uint8_t)(sm->ms_score < 100 ? sm->ms_score + points : 100);
		sm->ms_ts = b->ts == 1 || b->ts == 2 ? (uint8_t)b->ts : 0;
	}
	return false;	// the stack's too
}
#define MODE_SEARCH_DMR_SCORE	4u	// two bursts with a good CRC, or four idle ones

// The modes this build and board receive
static uint8_t mode_search_modes(const radio_sm_t *sm)
{
	uint8_t m = board.dmr != NULL && !sm->dmr_killed ? 1u << MODE_SEARCH_DMR : 0;
#if CONFIG_YSF
	m |= (radio_ysf_fit() & AIR_FIT_RX) != 0 ? 1u << MODE_SEARCH_YSF : 0;
#endif
#if CONFIG_NXDN
	m |= (radio_nxdn_fit(false) & AIR_FIT_RX) != 0 ? 1u << MODE_SEARCH_NXDN : 0;
	m |= (radio_nxdn_fit(true) & AIR_FIT_RX) != 0 ? 1u << MODE_SEARCH_NXDN_9600 : 0;
#endif
#if CONFIG_P25
	m |= p25_ok() ? 1u << MODE_SEARCH_P25 : 0;
#endif
#if CONFIG_M17
	m |= (radio_m17_fit() & AIR_FIT_RX) != 0 ? 1u << MODE_SEARCH_M17 : 0;
#endif
#if CONFIG_DSTAR
	m |= (radio_dstar_fit() & AIR_FIT_RX) != 0 ? 1u << MODE_SEARCH_DSTAR : 0;
#endif
	return m;
}

static const uint8_t mode_search_radio[MODE_SEARCH_MODES] = {
	[MODE_SEARCH_DMR] = RADIO_MODE_DMR, [MODE_SEARCH_YSF] = RADIO_MODE_YSF, [MODE_SEARCH_NXDN] = RADIO_MODE_NXDN,
	[MODE_SEARCH_P25] = RADIO_MODE_P25, [MODE_SEARCH_M17] = RADIO_MODE_M17,
	[MODE_SEARCH_NXDN_9600] = RADIO_MODE_NXDN, [MODE_SEARCH_DSTAR] = RADIO_MODE_DSTAR,
};

// What the mode being tried has heard: sure only when a check code of its own passed (radio-features.md 2.4). A
// sync, or a P25 NID, is not enough: noise and voice make those
static mode_search_evidence_t mode_search_heard(const radio_sm_t *sm, uint16_t *id, uint8_t *ts)
{
	bool rx = false, sure = false;
	const radio_view_t *v = &sm->view;
	*id = 0;
	*ts = 0;
	switch (sm->mode_search.trial) {
	case MODE_SEARCH_DMR: {
		// The stack's own call (an LC that passed its Reed-Solomon code, or a late entry's voice and embedded LC)
		uint32_t at;
		sure = v->dmr.state == RDMR_RX || v->dmr.state == RDMR_RX_OTHER;
		*id = sure ? v->dmr.rx_cc : sm->ms_cc;
		*ts = sure ? v->dmr.rx_ts : sm->ms_ts;
		sure = sure || sm->ms_score >= MODE_SEARCH_DMR_SCORE;
		rx = sm->ms_score != 0 ||
		     (dmr_call_last_activity(&at) && (int32_t)(at - sm->mode_search.trial_ms) >= 0);
		break;
	}
#if CONFIG_YSF
	case MODE_SEARCH_YSF:
		rx = sure = (v->ysf.flags & RADIO_YSF_RX) != 0;		// a FICH: Golay and CRC-16
		*id = v->ysf.dgid;
		break;
#endif
#if CONFIG_NXDN
	case MODE_SEARCH_NXDN:
	case MODE_SEARCH_NXDN_9600:
		rx = (v->nxdn.flags & RADIO_NXDN_RX) != 0;
		sure = rx && (v->nxdn.src != 0 || v->nxdn.dst != 0 || (v->nxdn.flags & RADIO_NXDN_ENC) != 0);	// a VCALL
		*id = v->nxdn.ran;
		break;
#endif
#if CONFIG_P25
	case MODE_SEARCH_P25:
		rx = (v->p25.flags & RADIO_P25_RX) != 0;
		sure = rx && (v->p25.src != 0 || v->p25.dst != 0 || (v->p25.flags & RADIO_P25_ENC) != 0);	// an LC, header or ES
		*id = v->p25.nac;
		break;
#endif
#if CONFIG_M17
	case MODE_SEARCH_M17:
		rx = sure = (v->m17.flags & RADIO_M17_RX) != 0;		// an LSF: CRC-16
		*id = v->m17.can;
		break;
#endif
#if CONFIG_DSTAR
	case MODE_SEARCH_DSTAR:
		rx = (v->dstar.flags & RADIO_DSTAR_RX) != 0;
		sure = rx && (v->dstar.flags & RADIO_DSTAR_HDR) != 0;	// a header: CRC-16
		break;
#endif
	default:
		break;
	}
	return sure ? MODE_SEARCH_SURE : rx ? MODE_SEARCH_HEARD : MODE_SEARCH_NOTHING;
}

// Carry out a search's step: the receiver to the next mode, or back to the VFO as it was. Only view.ch, the copy of
// the channel in use, changes: the VFO itself (what is saved) never does
static void mode_search_do(radio_sm_t *sm, mode_search_step_t step, uint32_t now_ms)
{
	mode_search_t *s = &sm->mode_search;
	sm->ms_tuning = true;
	while (step == MODE_SEARCH_TRY) {
		channel_t *c = &sm->view.ch;
		c->mode = mode_search_radio[s->trial];
		c->kind = CODEPLUG_KIND_NONE;
		c->rx_only = true;		// tx_check refuses everything
		c->accept_bad_crc = false;
		vfo_sfr_set(c, 0);		// a repeater role keys by itself
		sm->ms_score = 0;
		dmr_call_set_rx_tap(s->trial == MODE_SEARCH_DMR ? mode_search_burst : NULL, sm);
#if CONFIG_P25
		radio_p25_mute(true);		// a late entry plays before its link control says it is a call
#endif
#if CONFIG_NXDN
		radio_nxdn_force_rate(s->trial == MODE_SEARCH_NXDN ? 0 : s->trial == MODE_SEARCH_NXDN_9600 ? 1 : -1);
#endif
		tune(sm, now_ms);
#if CONFIG_AIR
		bool ok = s->trial == MODE_SEARCH_DMR ? sm->dmr_running : air_running();
#else
		bool ok = sm->dmr_running;
#endif
		step = mode_search_tuned(s, now_ms, ok);
	}
	if (step == MODE_SEARCH_DONE) {
		mode_search_undo(sm);
		tune(sm, now_ms);
	}
	sm->ms_tuning = false;
	mode_search_show(sm);
}

// End a search, the radio back as it was, and forget a result
static void mode_search_stop(radio_sm_t *sm, uint32_t now_ms)
{
	mode_search_do(sm, mode_search_cancel(&sm->mode_search) ? MODE_SEARCH_DONE : MODE_SEARCH_STAY, now_ms);
}

static void mode_search_service(radio_sm_t *sm, uint32_t now_ms)
{
	uint16_t id;
	uint8_t ts;
	mode_search_evidence_t heard = mode_search_heard(sm, &id, &ts);
	mode_search_step_t step = mode_search_poll(&sm->mode_search, now_ms, heard);
	if (heard == MODE_SEARCH_SURE) {
		sm->view.mode_search_id = id;	// before the phase: a reader of FOUND has them
		sm->view.mode_search_ts = ts;
	}
	if (step != MODE_SEARCH_STAY) {
		mode_search_do(sm, step, now_ms);
	}
}

// Nothing else has the receiver, and it is on a VFO that could run these modes
static bool mode_search_can(const radio_sm_t *sm, bool busy)
{
	if (busy || sm->ptt || sm->view.monitor || !sm->view.vfo || sm->power_off_req ||
	    radio_listen_band(sm->view.ch.rx_hz)) {
		return false;
	}
#if CONFIG_SCAN
	if (scan_on(&sm->scan)) {
		return false;	// and dual watch
	}
#endif
#if CONFIG_TONE_SEARCH
	if (tone_search_running(&sm->tone_search)) {
		return false;
	}
#endif
#if CONFIG_SATELLITE_TLE
	if (sm->satellite_session || sm->satellite_pending) {
		return false;
	}
#endif
#if CONFIG_REPEATER_OPERATION
	if (sm->view.repeater_operation != RADIO_REPEATER_NORMAL) {
		return false;
	}
#endif
	return true;
}

#if CONFIG_NXDN
// Use on VFO for NXDN: the VFO gets the rate heard, the radio's default stays. A VFO without NXDN settings of its own
// runs at the default rate; at the other one it gets its own (as a copied channel's). An encrypted channel's copy is
// never replaced for that: back in its mode the VFO would send in clear. True when its rate changed
static bool mode_search_nxdn_rate(radio_sm_t *sm, bool rate9600)
{
	radio_vfo_memory_t *m = &sm->vfo_memory[sm->vfo_idx];
	if (m->mode != RADIO_MODE_NXDN + 1u) {
		if (m->mode != 0 && (m->encrypted != 0 || m->kind == CODEPLUG_KIND_DMR_AES)) {
			return false;
		}
		radio_nxdn_settings_t def;
		radio_nxdn_default_settings(&def);
		if (def.rate9600 == rate9600) {
			return false;
		}
		channel_t ch = sm->vfo_ch;
		ch.mode = RADIO_MODE_NXDN;
		ch.kind = CODEPLUG_KIND_NONE;
		vfo_capture_memory(sm, &ch);
	} else if (m->air.nxdn.settings.rate9600 == rate9600) {
		return false;
	}
	storage_quick_lock();
	m->air.nxdn.settings.rate9600 = rate9600;
	storage_quick_unlock();
#if CONFIG_AIR
	sm->vfo_memory_generation[sm->vfo_idx]++;	// the engine takes it at the tune that follows
#endif
	return true;
}
#endif

static void mode_search_request(radio_sm_t *sm, const radio_req_t *req, bool busy, uint32_t now_ms)
{
	const mode_search_t *s = &sm->mode_search;
	switch (req->arg) {
	case RADIO_MODE_SEARCH_START:
		if (!mode_search_can(sm, busy)) {
			return;
		}
		mode_search_stop(sm, now_ms);
		end_reception(sm, now_ms);
		mode_search_do(sm, mode_search_start(&sm->mode_search, mode_search_modes(sm), now_ms), now_ms);
		outputs(sm);	// the speaker closes
		break;
	case RADIO_MODE_SEARCH_USE: {
		if (s->phase != MODE_SEARCH_FOUND || busy || !sm->view.vfo) {
			return;
		}
		uint8_t found = s->trial;
		bool again = false;
		if (found == MODE_SEARCH_DMR && CONFIG_VFO_DMR) {
			sm->view.ch.color_code = sm->vfo_ch.color_code = (uint8_t)(sm->view.mode_search_id & 0x0Fu);
			if (sm->view.mode_search_ts != 0) {
				sm->view.ch.timeslot = sm->vfo_ch.timeslot = sm->view.mode_search_ts;
			}
			again = true;
		}
		mode_search_stop(sm, now_ms);
#if CONFIG_NXDN
		if (found == MODE_SEARCH_NXDN || found == MODE_SEARCH_NXDN_9600) {
			again = mode_search_nxdn_rate(sm, found == MODE_SEARCH_NXDN_9600);
		}
#endif
		radio_req_t use = { .type = RREQ_MODE, .arg = mode_search_radio[found] };
		if (mode_allowed(sm, use.arg)) {
			mode_request(sm, &use, busy, now_ms);	// as the user's own change of the VFO's mode
		} else if (again) {
			tune(sm, now_ms);	// in that mode already: its new color code and slot, or rate
		}
		break;
	}
	default:
		mode_search_stop(sm, now_ms);
		break;
	}
}
#endif

static void dmr_focus_request(radio_sm_t *sm, const radio_req_t *req)
{
	uint32_t id = (uint32_t)req->arg & DMR_ID_MAX;
	bool priv = (((uint32_t)req->arg >> 24) & 1u) != 0;
	if (id == sm->focus_id && priv == sm->focus_private) {
		return;
	}
	sm->focus_id = id;
	sm->focus_private = id != 0 && priv;
	sm->view.dmr.focus_id = id;
	sm->view.dmr.focus_private = sm->focus_private;
	changed(sm);
}

#if CONFIG_DMR_PRIVACY
static void dmr_privacy_request(radio_sm_t *sm, const radio_req_t *req)
{
	uint8_t type = (uint8_t)(((uint32_t)req->arg >> 16) & 0xFFu);
	uint16_t key = (uint16_t)req->arg;
	if (type >= DMR_PRIVACY_NUM_TYPES || (type != DMR_PRIVACY_OFF && !dmrPrivacyKeyIsValid(type, key))) {
		return;
	}
	if (sm->view.state == RS_TX) {
		// Not during an over: the call stack reads the privacy hook per burst, but the LC is fixed at its start, so a
		// change now would scramble voice in a call marked clear (or the reverse). From the next over
		sm->privacy_pending = true;
		sm->privacy_pending_type = type;
		sm->privacy_pending_key = type != DMR_PRIVACY_OFF ? key : 0;
		return;
	}
	sm->privacy_pending = false;
	sm->privacy_type = type;
	sm->privacy_key = type != DMR_PRIVACY_OFF ? key : 0;
	if (sm->dmr_running) {
		dmr_configure(sm);
	}
	changed(sm);
}
#endif

static void hs_power_request(radio_sm_t *sm, const radio_req_t *req)
{
	if (!CONFIG_HOTSPOT) {
		return;	// only the hotspot posts it
	}
	sm->hs_rf_level = (uint8_t)req->arg;
	uint8_t level = radio_sm_hotspot_power(sm->hs_rf_level, sm->view.power);
	bool same = level == sm->hs_power;
	sm->hs_power = sm->view.hs_power = level;
	// The host re-sends its level (a split TX half's cap): the same one keeps the keying as it is, unless keying is
	// held now (a critical battery), which drops it
	if (!same || !sm->dmr_keyed || tx_held(sm)) {
		hotspot_arm(sm);
	}
}
#endif

static void power_off_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
	if (req->arg != 0) {
		// Still running after all (auto power off with the knob on): back to normal, registration kept
		sm->power_off_req = false;
		sm->power_off_busy = false;
#if CONFIG_DMR_DATA_CORE
		dmrDataServicePowerOffCanceled();
#endif
		return;
	}
#if CONFIG_FM_TX_TONES
	if (sm->view.tone_burst || sm->burst_keyed) {
#if CONFIG_VOX
		sm->vox_keyed = sm->view.vox_keyed = false;
#endif
		ptt_release(sm, false, now_ms);
		fm_tx_end(sm, false, now_ms);	// shutdown does not wait for a sub-audio tail
	}
#else
	(void)now_ms;
#endif
	sm->power_off_req = true;
	sm->power_off_busy = CONFIG_DMR_DATA_CORE;	// data_tick clears it once the deregistration is out
}

static void reload_request(radio_sm_t *sm, bool busy, uint32_t now_ms)
{
#if CONFIG_POSITION
	settings_read(&st_copy);	// the task's scratch copy: a settings_t is too big for this frame
	position_load(&st_copy);	// the settings may have been replaced
#endif
#if CONFIG_APRS
	aprs_reload();
#endif
	if (busy || sm->ptt || ZONE_WRITE_BUSY()) {
		sm->reload_pending = true;	// after the transmission or the hotspot (radio_sm_poll)
	} else {
		reload(sm, now_ms);
	}
}

static void beep_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
	if (req->arg == BEEP_KEY && !sm->set.key_beep) {
		return;
	}
#if CONFIG_BEEP
	if (req->arg2 != 0) {	// later (a speaker test on a radio whose cable mutes the speaker): one at a time
		sm->beep_due = (uint8_t)req->arg;
		sm->beep_due_ms = now_ms + req->arg2;
		return;
	}
	sm->beep_due = BEEP_NONE;
#else
	(void)now_ms;
#endif
	beep(sm, (uint8_t)req->arg);
}

#if CONFIG_VOICE_PROMPTS
// The mode's letters, as ui_mode_name shows them; spelled, never phonetic ("D M R")
static const char *say_mode_name(uint8_t m)
{
	return m == RADIO_MODE_DMR ? "DMR" : m == RADIO_MODE_P25 ? "P25" : m == RADIO_MODE_NXDN ? "NXDN" :
	       m == RADIO_MODE_YSF ? "YSF" : m == RADIO_MODE_M17 ? "M17" : "FM";
}

// Where the radio is, so a request that moved it can say where it went (say_change)
typedef struct {
	uint16_t zone, pos;
	uint32_t hz;
	bool vfo;
	uint8_t mode;
} say_where_t;

static void say_where(const radio_sm_t *sm, say_where_t *w)
{
	const radio_view_t *v = &sm->view;
	w->zone = v->zone_index;
	w->pos = v->zone_pos;
	w->hz = v->ch.rx_hz;
	w->vfo = v->vfo;
	w->mode = v->ch.mode;
}

// A word of letters and digits, both, 3 to 8 long: spelled as a callsign
static bool say_callsign_like(const char *w)
{
	bool letter = false, digit = false;
	size_t n = 0;
	for (; w[n] != '\0'; n++) {
		char c = w[n];
		if (c >= '0' && c <= '9') {
			digit = true;
		} else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
			letter = true;
		} else {
			return false;
		}
	}
	return letter && digit && n >= 3u && n <= 8u;
}

// A caller: the first word spelled when it is a callsign ("KF8S Dave"), else the text as a name, else the number
static void say_who(const char *text, uint32_t id, bool phonetic)
{
	char w[CODEPLUG_NAME_LEN + 1];
	size_t n = 0;
	while (text[n] != '\0' && text[n] != ' ' && n < sizeof w - 1u) {
		w[n] = text[n];
		n++;
	}
	w[n] = '\0';
	if (n != 0u && say_callsign_like(w)) {
		voice_say_spell(w, phonetic);
	} else if (text[0] != '\0') {
		voice_say_name(text, phonetic);
	} else if (id != 0u) {
		voice_say_number((int32_t)id);
	}
}

// A request moved the radio (a channel, the zone, the VFO, the mode): level 1 says the channel's number in its zone
// or the mode, level 2 the zone and channel names or the VFO frequency (voice-prompts.md 10). A miss is silent.
// noinline: its frame stays off radio_sm_request's other paths (the static stack check)
static __attribute__((noinline)) void say_change(radio_sm_t *sm, const say_where_t *was)
{
	const radio_view_t *v = &sm->view;
	uint8_t lv = sm->set.voice_level;
	bool ph = sm->set.voice_phonetic;
	bool moved = v->vfo != was->vfo ||
		     (v->vfo ? v->ch.rx_hz != was->hz : v->zone_index != was->zone || v->zone_pos != was->pos);
	if (lv == 0u || sm->ptt || v->state == RS_TX || (!moved && v->ch.mode == was->mode)) {
		return;
	}
	if (moved) {
		sm->say_due &= (uint8_t)~SAY_DUE_SCAN;	// that stop is left behind
	}
	voice_say_begin();
	if (!moved) {
		voice_say_spell(say_mode_name(v->ch.mode), false);
	} else if (v->vfo) {
		if (lv >= 2u) {
			voice_say_freq(v->ch.rx_hz, true);
		}
	} else if (lv >= 2u) {
		if (!was->vfo && v->zone_index != was->zone) {
			voice_say_name(v->zone_name, ph);
		}
		voice_say_name(v->ch.name, ph);
	} else {
		voice_say_number((int32_t)v->zone_pos + 1);
	}
	(void)voice_say_start(beep_level_now(sm), beep_shared_now());
}

// A voice pack being loaded (voice-prompts.md 7.1): the pack is closed while the host link task writes its area, then
// opened with its body checked. A good pack turns Voice prompts on at 1 when they were Off: whoever loads a pack wants
// to hear it (ADR 011 6). noinline: off the tick's frame
#ifdef RADIO_VOICE_AREA_TEST
voice_pack_err_t radio_voice_area_test_load(void);	// the host test's pack in RAM (radioFeaturesTestVoice)
#define VOICE_AREA_LOAD()	radio_voice_area_test_load()
#else
#define VOICE_AREA_LOAD()	voice_play_load(true)
#endif
static void voice_area_poll(radio_sm_t *sm, uint32_t now_ms) __attribute__((noinline));
static void voice_area_poll(radio_sm_t *sm, uint32_t now_ms)
{
	uint32_t v = voice_area_serial();
	if (v == sm->voice_area_seen) {
		return;
	}
	sm->voice_area_seen = v;
	if ((v & 1u) != 0u) {
		voice_play_unload();
		return;
	}
	if (VOICE_AREA_LOAD() == VOICE_PACK_OK && sm->set.voice_level == 0u) {
		sm->set.voice_level = 1u;
		voice_text_set_level(1u);
		changed(sm);	// published with the settings (radio_get_settings): the menu shows it
		radio_to_settings(&sm->set, now_ms);
	}
}

#if CONFIG_DMR || CONFIG_AIR	// its callers: a DMR call's end and an air mode call's end
// A received call ended: at level 3 its caller is said once the speaker is free (say_due_poll)
static void say_caller_take(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->set.voice_level < 3u) {
		return;
	}
	const radio_view_t *v = &sm->view;
	const char *t = "";
	uint32_t id = 0;
	switch (v->ch.mode) {
#if CONFIG_DMR
	case RADIO_MODE_DMR: {
		const radio_dmr_call_t *c = v->dmr.last.src != 0u ? &v->dmr.last : &v->dmr.call;
		t = v->dmr.alias[0] != '\0' ? v->dmr.alias : c->src_name;
		id = c->src;
		break;
	}
#endif
#if CONFIG_P25
	case RADIO_MODE_P25: id = v->p25.src; break;
#endif
#if CONFIG_NXDN
	case RADIO_MODE_NXDN: id = v->nxdn.src; break;
#endif
#if CONFIG_YSF
	case RADIO_MODE_YSF: t = v->ysf.src; break;
#endif
#if CONFIG_M17
	case RADIO_MODE_M17: t = v->m17.src; break;
#endif
	default: break;
	}
	if (t[0] == '\0' && id == 0u) {
		return;
	}
	size_t n = 0;
	while (t[n] != '\0' && n < sizeof sm->say_text - 1u) {
		sm->say_text[n] = t[n];
		n++;
	}
	sm->say_text[n] = '\0';
	sm->say_id = id;
	sm->say_due |= SAY_DUE_CALLER;
	sm->say_due_ms = now_ms;
}
#endif

// The prompts the radio started, once nothing is heard, sent or played: the scan's channel, then the caller.
// noinline: off radio_sm_poll's frame
static __attribute__((noinline)) void say_due_poll(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->say_due == SAY_DUE_NONE) {
		return;
	}
#if CONFIG_SCAN
	if (sm->scan.phase != SCAN_PH_HOLD && sm->scan.phase != SCAN_PH_RESUME) {
		sm->say_due &= (uint8_t)~SAY_DUE_SCAN;	// the scan went on, or stopped elsewhere
	}
#endif
	if (sm->say_due == SAY_DUE_NONE || sm->set.voice_level == 0u || now_ms - sm->say_due_ms > RADIO_SAY_DUE_MS) {
		sm->say_due = SAY_DUE_NONE;
		return;
	}
	if (sm->ptt || sm->view.state != RS_IDLE || beep_busy() || voice_busy()) {
		return;
	}
	const radio_view_t *v = &sm->view;
	bool ph = sm->set.voice_phonetic;
	voice_say_begin();
	if ((sm->say_due & SAY_DUE_SCAN) != 0u) {
		if (v->vfo) {
			voice_say_freq(v->ch.rx_hz, true);
		} else {
			voice_say_name(v->ch.name, ph);
		}
	}
	if ((sm->say_due & SAY_DUE_CALLER) != 0u) {
		say_who(sm->say_text, sm->say_id, ph);
	}
	sm->say_due = SAY_DUE_NONE;
	(void)voice_say_start(beep_level_now(sm), beep_shared_now());
}

// A value: its clip; else a number at its start said as digits ("-30", "12.5"), then its unit's clip ("dBFS"); else
// nothing (counted as missing, never spelled)
static void say_value(const char *t)
{
	uint32_t h = voice_text_hash(t);
	if (voice_say_try(h)) {
		return;
	}
	const char *unit;
	size_t n = voice_text_number(t, &unit);
	if (n == 0u) {
		voice_say_hash(h);
		return;
	}
	static char num[VOICE_TEXT_LEN];	// radio task only: off its stack
	memcpy(num, t, n);
	num[n] = '\0';
	voice_say_spell(num, false);
	if (unit[0] != '\0') {
		const char *key = voice_text_unit_key(unit);
		if (key != NULL) {
			voice_say_key(key);
		} else {
			voice_say_hash(voice_text_hash(unit));
		}
	}
}

// A screen text: its clip; else, when composed of a fixed text and a name ("Talk to TG 91", "Talking to Dave"), the
// longest start ending at a word the pack has, then the rest as a name; else as a value. A text with no start the
// pack has is counted as missing, never spelled
static void say_phrase(const char *t, bool phonetic)
{
	if (voice_say_try(voice_text_hash(t))) {
		return;
	}
	static char head[VOICE_TEXT_LEN];	// radio task only: off its stack
	for (size_t n = voice_text_head(t, strnlen(t, sizeof head - 1u)); n != 0u; n = voice_text_head(t, n)) {
		memcpy(head, t, n);
		head[n] = '\0';
		if (voice_say_try(voice_text_hash(head))) {
			voice_say_name(t + n, phonetic);
			return;
		}
	}
	say_value(t);
}

// A sentence the UI wrote in the slot (voice_text.h): only at a Voice prompts level, since the UI moved, not the
// user asking. A miss is silent: no error beep. The copy is static: off the radio task's stack.
// noinline: its frame stays off radio_sm_request's other paths (the static stack check)
static __attribute__((noinline)) void say_text(radio_sm_t *sm, uint32_t seq)
{
	static voice_text_t t;
	if (sm->set.voice_level == 0u || !voice_text_take(seq, &t)) {
		return;
	}
	bool ph = sm->set.voice_phonetic;
	voice_say_begin();
	for (unsigned p = 0; p < VOICE_TEXT_PARTS; p++) {
		const char *s = t.text[p];
		if (s[0] == '\0') {
			continue;
		}
		switch (t.kind[p]) {
		case VOICE_PART_PHRASE: say_phrase(s, ph); break;	// a row's label may be a value too ("5W")
		case VOICE_PART_VALUE: say_value(s); break;
		case VOICE_PART_NAME: voice_say_name(s, ph); break;
		case VOICE_PART_SPELL: voice_say_spell(s, ph); break;
		default: break;
		}
	}
	(void)voice_say_start(beep_level_now(sm), beep_shared_now());
}

// A prompt the user asked for (radio_req_say), built here so the UI only posts. Explicit requests speak at every
// Voice prompts level, Off too: the level chooses the prompts the radio starts by itself (voice-prompts.md 10).
// noinline: its frame stays off radio_sm_request's other paths (the static stack check)
static __attribute__((noinline)) void say_request(radio_sm_t *sm, const radio_req_t *req)
{
	if (sm->ptt || sm->view.state == RS_TX) {
		return;		// never on the air
	}
	if (req->arg == RADIO_SAY_TEXT) {
		say_text(sm, req->arg2);
		return;
	}
	if (req->arg == RADIO_SAY_AGAIN && voice_busy()) {
		voice_stop();
		return;
	}
	if (req->arg == RADIO_SAY_STATUS) {
		const radio_view_t *v = &sm->view;
		voice_say_begin();
		voice_say_status(v->vfo ? NULL : v->ch.name, v->vfo ? v->ch.rx_hz : 0u, say_mode_name(v->ch.mode),
				 board_has_battery() && v->battery_pct != 0u ? (int16_t)v->battery_pct : -1, sm->set.voice_phonetic);
	} else if (req->arg == RADIO_SAY_KEY) {
		voice_say_begin();
		voice_say_hash(req->arg2);
	}
	// Again: the kept queue plays once more. A pack the sentence found nothing in, or no pack: one error beep
	if (!voice_say_start(beep_level_now(sm), beep_shared_now())) {
		beep(sm, BEEP_ERROR);
	}
}
#endif

#if CONFIG_FM_TX_TONES
static void tone_burst_key_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
	if (req->arg != 0) {
		if (!sm->view.tone_burst) {
			tone_burst(sm, true, 0, now_ms);
			sm->burst_timed = sm->view.tone_burst;
			sm->burst_key_owned = sm->burst_timed || sm->burst_keyed;
			sm->burst_ms = sm->burst_timed ? now_ms : 0;
		}
		sm->burst_held = sm->burst_timed;
	} else if (sm->burst_key_owned) {
		sm->burst_held = false;
		if (!sm->burst_timed || now_ms - sm->burst_ms >= RADIO_BURST_MIN_MS) {
			tone_burst(sm, false, 0, now_ms);
		}
	}
}
#endif

#if CONFIG_P25
// radio_task.c copied the settings in: the engine takes them now, or when its transmission is done (air_tick)
static void p25_set_request(radio_sm_t *sm)
{
	if (radio_p25_running()) {
		radio_p25_apply(&sm->view.ch, air_number(sm), p25_own_id(sm));
	}
	changed(sm);
}
#endif

#if CONFIG_NXDN
// The same for NXDN; a new rate starts the engine over (radio_nxdn_apply)
static void nxdn_set_request(radio_sm_t *sm)
{
	if (radio_nxdn_running()) {
		radio_nxdn_apply(&sm->view.ch, air_number(sm));
	} else if (sm->view.ch.mode == RADIO_MODE_NXDN && sm->board_mode == RADIO_MODE_DMR && !BENCH_HELD(sm) &&
		   radio_nxdn_fits()) {
		air_begin(sm);		// not running at the old rate: perhaps at the new one
	}
	radio_nxdn_poll(&sm->view.nxdn);	// the settings in the view now, running or not
	air_names(sm);
	changed(sm);
}
#endif

#if CONFIG_M17
// The same for M17 (the CAN, hear every CAN, the destination)
static void m17_set_request(radio_sm_t *sm)
{
	if (radio_m17_running()) {
		radio_m17_apply(&sm->view.ch, air_number(sm), M17_RADIO_NAME(sm));
	} else if (sm->view.ch.mode == RADIO_MODE_M17 && sm->board_mode == RADIO_MODE_DMR && !BENCH_HELD(sm) &&
		   radio_m17_fits()) {
		air_begin(sm);
	}
	radio_m17_poll(&sm->view.m17);
	changed(sm);
}
#endif

#if CONFIG_YSF
// The same for YSF (the DG-IDs)
static void ysf_set_request(radio_sm_t *sm)
{
	if (radio_ysf_running()) {
		radio_ysf_apply(&sm->view.ch, air_number(sm), sm->radio_name);
	} else if (sm->view.ch.mode == RADIO_MODE_YSF && sm->board_mode == RADIO_MODE_DMR && !BENCH_HELD(sm) &&
		   radio_ysf_fits()) {
		air_begin(sm);
	}
	radio_ysf_poll(&sm->view.ysf);
	changed(sm);
}

// A room command (ysf.md 9.1): a short transmission the engine ends by itself, refused as PTT would be. A refusal
// says why in the view and beeps, without the refusal state PTT's release would clear
static void ysf_wx_request(radio_sm_t *sm, uint32_t now_ms)
{
	uint8_t reason;

	if (sm->view.ch.mode != RADIO_MODE_YSF || sm->air_tx || sm->ptt || sm->view.state == RS_TX ||
	    sm->hotspot || BENCH_HELD(sm)) {
		radio_ysf_wx_disarm();
		return;
	}
	end_reception(sm, now_ms);
	reason = tx_check(sm);
	if (reason == TXDENY_NONE && (sm->view.ysf.flags & RADIO_YSF_NO_CALL) != 0)
		reason = TXDENY_NO_ID;
	if (reason != TXDENY_NONE) {
		radio_ysf_wx_disarm();
		sm->view.tx_deny = reason;
		beep(sm, BEEP_TX_DENY);
		changed(sm);
		return;
	}
	air_key(sm, now_ms, sm->view.ch.tx_hz);
	if (sm->view.state == RS_TX_DENIED && !sm->ptt) {
		radio_ysf_wx_disarm();		// refused before the engine took it: not the next PTT's
		sm->view.state = RS_IDLE;	// refused by the engine or the board: nothing to release
		changed(sm);
	}
}
#endif

#if CONFIG_AIR_RAW
// RREQ_AIR_BENCH and RREQ_AIR_TX: arg bit 0 on or off, bits 15:8 the debug link's sequence number (0 = none)
static void bench_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
	bool on = (req->arg & 0xFF) != 0;
	if (req->type == RREQ_AIR_BENCH) {
		if (on) {
			bench_enter(sm, now_ms);
		} else {
			bench_leave(sm, now_ms);
		}
	} else if (on) {
		bench_key(sm, (uint16_t)(req->arg2 > 0xFFFFu ? 0xFFFFu : req->arg2), now_ms);
	} else {
		bench_unkey(sm);
	}
	if ((req->arg >> 8) != 0) {
		sm->bench_seq = (uint8_t)(req->arg >> 8);
	}
}
#endif

#if CONFIG_P25_PARROT
// A healthy drain fits the watchdog window: up to 64 ms queued plus 9 ms in the STM32 prompt FIFO, or 60 ms queued
// plus 32 ms in the HR_C7000 FIFO. Waiting on the queue leaves the progress counter unchanged.
#define PARROT_STALL_POLLS 8u	// 200 ms without capture or playback progress

static void parrot_release_mic(radio_sm_t *sm)
{
	if (!sm->p25_parrot_capture)
		return;
	if (board.radio->pcm_mic_gain != NULL)
		board.radio->pcm_mic_gain(mic_gain_on_board() ? mic_gain_offset_db(radio_mic_gain()) : 0);
	if (board.radio->pcm_mic_route != NULL)
		board.radio->pcm_mic_route(false);
	sm->p25_parrot_capture = false;
}

static void parrot_poll(radio_sm_t *sm)
{
	uint8_t state = p25VoiceParrotState();
	if (state != P25_PARROT_RECORD)
		parrot_release_mic(sm);
	if (state != P25_PARROT_RECORD && state != P25_PARROT_PLAY)
		return;
	uint16_t progress = p25VoiceParrotProgress();
	if (progress != sm->p25_parrot_progress) {
		sm->p25_parrot_progress = progress;
		sm->p25_parrot_stall_polls = 0;
	} else if (++sm->p25_parrot_stall_polls >= PARROT_STALL_POLLS) {
		p25VoiceParrotFail();
		parrot_release_mic(sm);
	}
}

static void parrot_close(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->p25_parrot) return;
	radio_p25_parrot_close();
	parrot_release_mic(sm);
#if AUDIO_MUX_BUILT
	audio_mux_local(false);
#endif
	sm->p25_parrot = false;
	(void)dmr_emergency_inhibit(false);
	tune(sm, now_ms);
}

static void parrot_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
	if (req->arg == P25_PARROT_CLOSE) { parrot_close(sm, now_ms); return; }
	if (req->arg == P25_PARROT_OPEN) {
		if (sm->p25_parrot || sm->hotspot || BENCH_HELD(sm) || sm->ptt || sm->view.state == RS_TX)
			return;
		if (!dmr_emergency_inhibit(true))
			return;
#if CONFIG_SFR_CWID
		cw_cancel(sm);
#endif
		scan_stop(sm, true, now_ms);
		end_reception(sm, now_ms);
#if CONFIG_APRS_RX
		aprs_rx_release();
#endif
#if AUDIO_MUX_BUILT
		audio_mux_local(true);
#endif
#if CONFIG_BCAST_FM
		bcast_power(sm, false);
		sm->view.bcast = sm->view.bcast_fault = false;
#endif
		dmr_end(sm);
		if (sm->board_mode != RADIO_MODE_DMR) {
			sm->board_mode = RADIO_MODE_DMR;
			board.radio->set_mode(RADIO_MODE_DMR);
		}
		// The digital PCM stream uses the microphone ADC without arming the transmitter.
		static const subtone_t none = { TONE_NONE, 0 };
		uint32_t hz = sm->view.ch.rx_hz;
		if (radio_listen_band(hz) && board.band_count != 0)
			hz = board.bands[0].lo_hz;
		sm->view.state = RS_IDLE;
		sm->p25_parrot = hw_rx(hz, RADIO_BW_12K5, &none) && radio_p25_parrot_open();
#if CONFIG_BEEP
		if (sm->p25_parrot) beep_service(true, now_ms); // the diagnostic took the beep stream over
#endif
		if (!sm->p25_parrot) {
			(void)dmr_emergency_inhibit(false);
#if AUDIO_MUX_BUILT
			audio_mux_local(false);
#endif
			tune(sm, now_ms);
		}
		outputs(sm);
		changed(sm);
	} else if (sm->p25_parrot && req->arg == P25_PARROT_CAPTURE) {
		uint8_t state = p25VoiceParrotState();
		if (state == P25_PARROT_RECORD || state == P25_PARROT_PLAY)
			return;
		bool agc = (req->arg2 & 256u) != 0;
		uint8_t mode = (req->arg2 >> 9) & 1u;
		bool dc = (req->arg2 & 1024u) != 0;
		if (mode == CODEC_DIAG_CALIBRATE) { agc = true; dc = true; }
		uint8_t step = SETTINGS_FIELD(mic_gain);
		if (step > MIC_GAIN_STEPS)
			step = MIC_GAIN_UNITY;
		bool hw_gain = board.radio->pcm_mic_gain != NULL;
		if (board.radio->pcm_mic_gain != NULL)
			board.radio->pcm_mic_gain(hw_gain && !agc ? mic_gain_offset_db(step) : 0);
		if (board.radio->pcm_mic_route != NULL)
			board.radio->pcm_mic_route(true);
		sm->p25_parrot_capture = true;
		sm->p25_parrot_progress = 0;
		sm->p25_parrot_stall_polls = 0;

		if (!p25VoiceParrotCaptureMode(mode, dc, agc, (int8_t)req->arg2, step, hw_gain))
			parrot_release_mic(sm);
	} else if (sm->p25_parrot && req->arg == P25_PARROT_STOP) {
		p25VoiceParrotStop();
	}
}
#endif

#if CONFIG_MIC_TEST
// The mic level tester (radio.h RADIO_MIC_TEST_*, core/audio/mic_test.h). It takes the receiver as the P25 parrot does:
// the board in DMR mode, tuned to receive, the PCM stream on the mic with the transmitter never armed. Its polls stop
// here, so PTT, VOX and the scan wait; closing tunes the channel again
#define MIC_TEST_STALL_POLLS 8u	// 200 ms without a block: the stream's clock stopped

// The gain the TX path would add after the mic, into the meter. A board that sets Mic gain in its ADC takes the step
// only at DMR entry or keying: its mic input is written again so the samples follow the step now
static void mic_test_gain(radio_sm_t *sm)
{
	bool hw = mic_gain_on_board();
	if (hw && board.radio->mic_input != NULL)
		board.radio->mic_input(sm->mic_input_steps);
	mic_test_set_gain(radio_mic_pcm_db(), hw);
}

static void mic_test_close(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->mic_test)
		return;
	mic_test_stop();
	if (board.radio->pcm_mic_route != NULL)
		board.radio->pcm_mic_route(false);
#if AUDIO_MUX_BUILT
	audio_mux_local(false);
#endif
	sm->mic_test = false;
	(void)dmr_emergency_inhibit(false);
	tune(sm, now_ms);
	outputs(sm);
	changed(sm);
}

static void mic_test_open(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->mic_test || sm->hotspot || BENCH_HELD(sm) || sm->ptt || sm->view.state == RS_TX)
		return;
#if CONFIG_P25_PARROT
	if (sm->p25_parrot)
		return;
#endif
	if (!dmr_emergency_inhibit(true))
		return;
#if CONFIG_SFR_CWID
	cw_cancel(sm);
#endif
	scan_stop(sm, true, now_ms);
	end_reception(sm, now_ms);
#if CONFIG_APRS_RX
	aprs_rx_release();
#endif
#if AUDIO_MUX_BUILT
	audio_mux_local(true);
#endif
#if CONFIG_BCAST_FM
	bcast_power(sm, false);
	sm->view.bcast = sm->view.bcast_fault = false;
#endif
	dmr_end(sm);
	if (sm->board_mode != RADIO_MODE_DMR) {
		sm->board_mode = RADIO_MODE_DMR;
		board.radio->set_mode(RADIO_MODE_DMR);
	}
	static const subtone_t none = { TONE_NONE, 0 };
	uint32_t hz = sm->view.ch.rx_hz;
	if (radio_listen_band(hz) && board.band_count != 0)
		hz = board.bands[0].lo_hz;
	sm->view.state = RS_IDLE;
	sm->mic_test = true;	// before the stream: close() undoes each step from here
	sm->mic_test_stalled = false;
	sm->mic_test_stall_polls = 0;
	sm->mic_test_blocks = 0;
	if (board.radio->pcm_mic_route != NULL)
		board.radio->pcm_mic_route(true);
	mic_test_gain(sm);
	if (!hw_rx(hz, RADIO_BW_12K5, &none) || !mic_test_start(board.audio)) {
		mic_test_close(sm, now_ms);
		return;
	}
#if CONFIG_BEEP
	beep_service(true, now_ms);	// the tester's stream mixes the beeps in
#endif
	outputs(sm);
	changed(sm);
}

static void mic_test_poll(radio_sm_t *sm)
{
	if (sm->mic_test_stalled)
		return;
	uint32_t n = mic_test_blocks();
	if (n != sm->mic_test_blocks) {
		sm->mic_test_blocks = n;
		sm->mic_test_stall_polls = 0;
	} else if (++sm->mic_test_stall_polls >= MIC_TEST_STALL_POLLS) {
		// The view says the stream isn't running; the receiver stays held until the tester closes
		mic_test_stop();
		sm->mic_test_stalled = true;
	}
}

static void mic_test_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
	switch (req->arg) {
	case RADIO_MIC_TEST_OPEN: mic_test_open(sm, now_ms); break;
	case RADIO_MIC_TEST_CLOSE: mic_test_close(sm, now_ms); break;
	case RADIO_MIC_TEST_GAIN: if (sm->mic_test) mic_test_gain(sm); break;
	}
}
#endif

static void mic_request(radio_sm_t *sm, const radio_req_t *req)
{
	if (req->arg == RADIO_MIC_INPUT) {
		sm->mic_input_steps = (int8_t)(int32_t)req->arg2;
		if (board.radio->mic_input != NULL) {
			board.radio->mic_input(sm->mic_input_steps);
#if CONFIG_MIC_TEST
			if (sm->mic_test)
				mic_test_set_gain(radio_mic_pcm_db(), true);
#endif
		}
	}
}

#if CONFIG_AIR
uint32_t radio_sm_selected_vfo_memory(const radio_sm_t *sm, radio_vfo_memory_t *out)
{
	uint8_t idx = sm->vfo_idx;
	bool vfo = sm->view.vfo;
	uint8_t mode = sm->view.ch.mode;
#if CONFIG_SCAN && CONFIG_DUAL_WATCH
	if (dual_running(sm)) {
		const radio_dual_ref_t *r = &sm->dual[sm->dual_sel];
		vfo = r->vfo;
		idx = r->pos & 1u;
		mode = idx == sm->vfo_idx ? sm->vfo_ch.mode : sm->vfo_other.ch.mode;
	}
#endif
	const radio_vfo_memory_t *m = &sm->vfo_memory[idx];
	if (!vfo || m->mode != mode + 1u)
		return 0;
	*out = *m;
	return vfo_memory_target(sm, idx);
}

static bool air_edit_applies(radio_sm_t *sm, const radio_req_t *req, uint8_t mode, bool busy, uint32_t now_ms)
{
#if CONFIG_SCAN && CONFIG_DUAL_WATCH
	if (((uint32_t)req->arg & RADIO_AIR_SELECTED) != 0 && dual_running(sm) && !dual_here(sm, sm->dual_sel)) {
		if (busy)
			return false;
		dual_to_selected(sm, now_ms);
		if (!dual_running(sm))
			return false;
	}
#else
	(void)busy;
	(void)now_ms;
#endif
	return req->arg2 == vfo_target(sm, mode);
}
#endif

#if CONFIG_REPEATER_OPERATION
static bool repeater_busy(const radio_sm_t *sm)
{
	if (sm->ptt || sm->view.state == RS_TX || sm->hotspot || sm->host_audio || sm->view.am || sm->view.bcast) {
		return true;
	}
#if CONFIG_DMR
	if (sm->dmr_keyed || dmr_call_data_busy())
		return true;
#endif
#if CONFIG_DMR_TRUNK
	if (sm->t3_tagged || sm->t3_on)
		return true;
#endif
#if CONFIG_AIR_RAW
	if (sm->air_bench)
		return true;
#endif
#if CONFIG_SATELLITE_TLE
	if (sm->satellite_session || sm->satellite_pending)
		return true;
#endif
#if CONFIG_SCAN
	if (scan_on(&sm->scan))
		return true;	// no change to a channel the main receiver is visiting
#endif
#if CONFIG_DMR_ROAMING
	if (roam_searching(&sm->roam))
		return true;
#endif
#if CONFIG_APRS_AFSK
	if (sm->aprs_phase != APRS_RF_OFF)
		return true;
#endif
	return false;
}

// Validate before general request handling can interrupt background tuning or transmit. An explicit request to
// restore the pair is allowed even if a transmit limit now denies it; PTT still checks the restored frequency.
static void repeater_request(radio_sm_t *sm, int32_t operation, uint32_t now_ms)
{
	if (operation < RADIO_REPEATER_NORMAL || operation > RADIO_REPEATER_REVERSE) {
		return;
	}
	if (repeater_busy(sm) ||
	    (operation != RADIO_REPEATER_NORMAL && !repeater_allowed(sm, (uint8_t)operation))) {
		sm->view.repeater_reply_seq++;
		sm->view.repeater_reply = RADIO_REPEATER_REFUSED;
		changed(sm);
		return;
	}
	if (operation == sm->view.repeater_operation) {
		return;
	}
	sm->view.repeater_reply_seq++;
	sm->view.repeater_reply = (uint8_t)operation;
	activity(sm, now_ms);
	repeater_apply(sm, (uint8_t)operation);
	set_temporary(sm);
	tune(sm, now_ms);
}
#endif

void radio_sm_request(radio_sm_t *sm, const radio_req_t *req, uint32_t now_ms)
{
	sm->led_now = now_ms;
	uint8_t flags = req->type < RREQ_COUNT ? req_flags[req->type] : 0;
#if CONFIG_PA_LEVEL_GUIDE
	pa_trial_guard(sm, now_ms);
	if (req->type == RREQ_PA_STORE_HOLD) {
		pa_store_hold(sm, req);
		return;
	}
	bool physical_ptt = req->arg2 != RADIO_PTT_REMOTE;
	if (sm->view.pa_store_held) {
		if (req->type == RREQ_PTT && physical_ptt)
			sm->pa_wait_release = req->arg != 0;
		return;
	}
	if (req->type == RREQ_PA_KEEPALIVE) {
		if (pa_trial_active(sm) && req->arg == sm->view.pa_token)
			sm->pa_lease_deadline = now_ms + RADIO_PA_LEASE_MS;
		return;
	}
	if (req->type == RREQ_PA_TRIAL && (uint16_t)req->arg == 0u) {
		pa_trial_request(sm, req, now_ms);
		return;
	}
	if (req->type == RREQ_PTT) {
		if (sm->pa_wait_release) {
			if (req->arg == 0 && physical_ptt)
				sm->pa_wait_release = false;
			return;
		}
		if (pa_trial_active(sm) && !physical_ptt)
			return;
		if (req->arg2 == RADIO_PTT_CAL_KEY && !pa_trial_active(sm))
			return;
		if (sm->view.pa_trial == RADIO_PA_KEYED) {
			if (req->arg == 0 && !sm->pa_pulse) {
				sm->ptt = false;
				pa_trial_stop(sm, true);
			} else if (req->arg == 1 && sm->pa_pulse) {
				sm->pa_wait_release = true;
				pa_trial_stop(sm, false);
			}
			return;
		}
	} else if ((flags & RQ_ALERT) == 0 && req->type != RREQ_SAY && req->type != RREQ_PA_TRIAL) {
		// Even a TX-only VFO edit that returns to the same frequency invalidates the trial.
		pa_trial_stop(sm, false);
	}
#endif
#if CONFIG_P25_PARROT
	if (sm->p25_parrot) {
		switch (req->type) {
		case RREQ_POWER_OFF: parrot_close(sm, now_ms); break;
		case RREQ_MONITOR:
			if (req->arg != 1 && sm->view.monitor) {
				sm->view.monitor = false;
				changed(sm);
			}
			return;
		case RREQ_P25_PARROT:
		case RREQ_VOLUME:
		case RREQ_VOLUME_OVERRIDE:
		case RREQ_VOLUME_HOLD:
			break;
		default: return;
		}
	}
#endif
#if CONFIG_MIC_TEST
	if (sm->mic_test) {
		switch (req->type) {
		case RREQ_POWER_OFF: mic_test_close(sm, now_ms); break;
#if CONFIG_RADIO_DETOUR
		case RREQ_DETOUR: mic_test_close(sm, now_ms); break;	// the detour's home is the receiver as it was
#endif
		case RREQ_MONITOR:
			if (req->arg != 1 && sm->view.monitor) {
				sm->view.monitor = false;
				changed(sm);
			}
			return;
		case RREQ_MIC_TEST:
		case RREQ_MIC:
		case RREQ_VOLUME:
		case RREQ_VOLUME_OVERRIDE:
		case RREQ_VOLUME_HOLD:
			break;
		default: return;
		}
	}
#endif
#if CONFIG_MODE_SEARCH
	if (sm->mode_search.phase != MODE_SEARCH_IDLE) {
		// PTT (the key, VOX, a host) ends a search, or takes its result off the screen, and never transmits: the next
		// press does. Anything else the user does ends a running one, with the radio back as it was first
		bool key = req->type == RREQ_PTT || req->type == RREQ_MONITOR;
		// The other requests that key are the same: a tone burst, a room command
		if (req->type == RREQ_YSF_WX || (req->arg != 0 && (req->type == RREQ_PTT ||
		    req->type == RREQ_TONE_BURST || req->type == RREQ_TONE_BURST_KEY))) {
#if CONFIG_YSF
			if (req->type == RREQ_YSF_WX) {
				radio_ysf_wx_disarm();	// not sent at the next PTT either
			}
#endif
			mode_search_stop(sm, now_ms);
			return;
		}
		if (mode_searching(sm) && req->type != RREQ_MODE_SEARCH && (flags & (RQ_ALERT | RQ_KEEP_ROAM)) == 0 &&
		    !(key && req->arg == 0)) {
			mode_search_stop(sm, now_ms);
		}
	}
#endif
#if CONFIG_REPEATER_OPERATION
	if (req->type == RREQ_REPEATER_OPERATION) {
		repeater_request(sm, req->arg, now_ms);
		return;
	}
#endif
#if CONFIG_TONE_SEARCH
	// PTT or the monitor ends a search; the first PTT press does nothing else, so a press to stop it doesn't transmit
	if ((req->type == RREQ_PTT && req->arg != 0) || (req->type == RREQ_MONITOR && req->arg != 0)) {
		if (tone_search_stop(sm) && req->type == RREQ_PTT) {
			return;
		}
	}
#endif
	if ((flags & (RQ_ALERT | RQ_KEEP_APRS)) == 0) {
		aprs_rf_abort(sm, now_ms);	// the user does something: an APRS transmission gives way
	}
	bool busy = sm->view.state == RS_TX || sm->hotspot;	// no retuning while transmitting or a hotspot
#if CONFIG_AIR_RAW
	busy = busy || sm->air_bench;				// ... or while the air interface bench has the modem
#endif
	if ((flags & RQ_ALERT) == 0) {
		activity(sm, now_ms);
	}
	if ((flags & (RQ_ALERT | RQ_KEEP_ROAM)) == 0) {
		roam_cancel(sm, now_ms);	// the user does something: back to the site a roaming search started from
	}
#if CONFIG_SCAN && CONFIG_DUAL_WATCH
	// The selected channel goes into a VFO the other channel isn't on: the one last used, else the other one. Chosen
	// while the pair is known, used once the stop has the receiver back on the selected channel
	bool to_vfo = req->type == RREQ_VFO_COPY || req->type == RREQ_VFO_SET || (req->type == RREQ_VFO && req->arg != 0);
	int vfo_pick = -1;
	if (to_vfo && dual_running(sm) && !sm->dual[sm->dual_sel].vfo) {
		const radio_dual_ref_t *o = &sm->dual[!sm->dual_sel];
		vfo_pick = o->vfo && o->pos == sm->vfo_idx ? !sm->vfo_idx : sm->vfo_idx;
	}
#endif
#if CONFIG_VOICE_PROMPTS
	// A request that moves the radio says where it went (say_change)
	say_where_t say_was;
	bool say_watch = (flags & RQ_RETUNES) != 0;
	if (say_watch) {
		say_where(sm, &say_was);
	}
#endif
	if ((flags & RQ_RETUNES) != 0) {
		scan_stop(sm, dual_running(sm), now_ms);	// dual watch: the change starts from the selected one
	}
#if CONFIG_SCAN && CONFIG_DUAL_WATCH
	if (vfo_pick >= 0) {
		vfo_use(sm, (uint8_t)vfo_pick);
	}
	if ((flags & RQ_SELECTED) != 0 && dual_running(sm)) {
		dual_to_selected(sm, now_ms);
	}
#endif
	switch (req->type) {
	case RREQ_CH_STEP: ch_step_request(sm, req, busy, now_ms); break;
	case RREQ_VFO_STEP: vfo_step_request(sm, req, busy, now_ms); break;
	case RREQ_ZONE_POS: zone_pos_request(sm, req, busy, now_ms); break;
	case RREQ_ZONE: zone_request(sm, req, busy, now_ms); break;
	case RREQ_VFO: vfo_request(sm, req, busy, now_ms); break;
#if CONFIG_DUAL_WATCH
	case RREQ_VFO_SWAP: vfo_swap_request(sm, busy, now_ms); break;
#endif
	case RREQ_VFO_COPY:
		if (!busy) {
			vfo_copy(sm, now_ms);
		}
		break;
	case RREQ_MIC: mic_request(sm, req); break;
	case RREQ_VFO_SET: vfo_set_request(sm, req, busy, now_ms); break;
	case RREQ_VFO_TX: vfo_tx_request(sm, req, busy); break;
	case RREQ_VFO_STEP_SIZE: vfo_step_size_request(sm, req, now_ms); break;
#if CONFIG_P25_PARROT
	case RREQ_P25_PARROT: parrot_request(sm, req, now_ms); break;
#endif
#if CONFIG_MIC_TEST
	case RREQ_MIC_TEST: mic_test_request(sm, req, now_ms); break;
#endif
#if CONFIG_PA_LEVEL_GUIDE
	case RREQ_PA_TRIAL: pa_trial_request(sm, req, now_ms); break;
#endif
	case RREQ_PTT: ptt_request(sm, req, now_ms); break;
	case RREQ_MONITOR: monitor_request(sm, req, now_ms); break;
	case RREQ_POWER: power_request(sm, req); break;
	case RREQ_VOLUME:
		sm->vol_step = (uint8_t)(req->arg < 0 ? 0 : req->arg > RADIO_VOLUME_MAX ? RADIO_VOLUME_MAX : req->arg);
		break;
	case RREQ_VOLUME_OVERRIDE:
		sm->vol_override = (int8_t)(req->arg < 0 ? -1 : req->arg > RADIO_VOLUME_MAX ? RADIO_VOLUME_MAX : req->arg);
		break;
	case RREQ_VOLUME_HOLD: sm->vol_hold = req->arg != 0; break;
	case RREQ_SQUELCH: squelch_request(sm, req); break;
	case RREQ_CLEAR_TEMP: clear_temp_request(sm, busy, now_ms); break;
	case RREQ_SPLIT: split_request(sm, req, busy, now_ms); break;
	case RREQ_RETUNE:	// a board that applies its reference trim when it tunes (hal_radio_t.ref_trim)
		sm->retune_due = true;	// radio_sm_poll: once the trim stops changing
		sm->retune_due_ms = now_ms + RADIO_RETUNE_SETTLE_MS;
		break;
	case RREQ_BANDWIDTH: bandwidth_request(sm, req, busy, now_ms); break;
	case RREQ_TONE: tone_request(sm, req, busy, now_ms); break;
#if CONFIG_TONE_SEARCH
	case RREQ_TONE_SEARCH: tone_search_request(sm, req, busy, now_ms); break;
#endif
#if CONFIG_MODE_SEARCH
	case RREQ_MODE_SEARCH: mode_search_request(sm, req, busy, now_ms); break;
#endif
#if CONFIG_DMR
	case RREQ_REPLY_CANCEL:
		// Crucible: not during an over, like the target requests (#1548): the over keeps the reply target in every LC,
		// so the screen must too. Back on Home in a reply over reached it. RadioFoundry has the same gap
		if (!busy) {
			dmr_call_reply_cancel();
			one_shot_end(sm);
		}
		break;
	case RREQ_DMR_TARGET:
		if (!busy) {
			dmr_set_manual(sm, (uint32_t)req->arg & DMR_ID_MAX, ((uint32_t)req->arg >> 24) & 1u, 0, true);
		}
		break;
	case RREQ_DMR_CONTACT:
		if (!busy) {
			dmr_contact_request(sm, req);
		}
		break;
	case RREQ_DMR_CALL_BACK:
		if (!busy) {
			dmr_call_back_request(sm);
		}
		break;
	case RREQ_DMR_TARGET_CLEAR:
		if (!busy) {
			dmr_target_clear_request(sm);
		}
		break;
	case RREQ_DMR_TS: dmr_set_timeslot(sm, req->arg, busy); break;
	case RREQ_DMR_CC: dmr_cc_request(sm, req, busy); break;
#if CONFIG_SFR
	case RREQ_VFO_SFR: vfo_sfr_request(sm, req, busy, now_ms); break;
#endif
	case RREQ_MODE: mode_request(sm, req, busy, now_ms); break;
	case RREQ_DMR_HEAR_ALL: set_hear_all_latch(sm, req->arg != 0); break;
#if CONFIG_SCAN
	case RREQ_DUAL_HEAR_ALL:
		if (dual_running(sm) && sm->dual_at == req->arg) {
			set_hear_all_latch(sm, true);	// the receiver is still on that channel: no retune to the selected one
		}
		break;
#endif
	case RREQ_DMR_FOCUS: dmr_focus_request(sm, req); break;
#if CONFIG_DMR_PRIVACY
	case RREQ_DMR_PRIVACY: dmr_privacy_request(sm, req); break;
#endif
	case RREQ_HS_ENTER: hotspot_enter(sm, (uint32_t)req->arg, now_ms); break;
	case RREQ_HS_FREQ: hotspot_freq(sm, (uint32_t)req->arg, req->arg2); break;
	case RREQ_HS_POWER: hs_power_request(sm, req); break;
	case RREQ_HS_LEAVE: hotspot_leave(sm, now_ms); break;
#if CONFIG_HOTSPOT
	case RREQ_HS_CWID: cw_start(sm, now_ms); break;
	case RREQ_HS_CW_ABORT:
		if (sm->cw_phase != CW_OFF) {
			if (!sm->cw_sfr) {
				cw_abort(sm);	// the hotspot's ID only; the repeater's own ID is cw_cancel's
			}
		} else if (radio_hs_cw_waiting()) {
			radio_hs_cw_ended(false, 0);	// its RREQ_HS_CWID, queued before this one, never came: nothing holds
		}
		break;
#endif
#endif
#if CONFIG_DMR_ROAMING
	case RREQ_ROAM: roam_request(sm, (uint8_t)req->arg, now_ms); break;
#endif
#if CONFIG_DMR_TRUNK
	case RREQ_T3: t3_request(sm, (uint8_t)req->arg, now_ms); break;
	case RREQ_T3_POLL: t3_poll(sm, req->arg2, now_ms); break;
	case RREQ_T3_DIAL:
#if CONFIG_DMR_TRUNK_GW
		t3_dial(req->arg, req->arg2);
#endif
		break;
#endif
	case RREQ_POWER_OFF: power_off_request(sm, req, now_ms); break;
	case RREQ_RELOAD: reload_request(sm, busy, now_ms); break;
#if CONFIG_SCAN
	case RREQ_SCAN: scan_request(sm, req, now_ms); break;
#if CONFIG_DUAL_WATCH
	case RREQ_DUAL: dual_request(sm, req, now_ms); break;
#endif
	case RREQ_SCAN_VFO:
		if (!busy && !sm->ptt) {
			scan_start(sm, SCAN_VFO, (uint32_t)req->arg, req->arg2, 1, now_ms);
		}
		break;
#endif
	case RREQ_BEEP: beep_request(sm, req, now_ms); break;
#if CONFIG_VOICE_PROMPTS
	case RREQ_SAY: say_request(sm, req); break;
#endif
#if CONFIG_VIBRATE
	case RREQ_VIBRATE:
		vibe_play((vibe_t)req->arg);	// dropped at the next poll on a radio without a motor
		break;
#endif
#if CONFIG_FM_TX_TONES
	case RREQ_TONE_BURST_KEY: tone_burst_key_request(sm, req, now_ms); break;
	case RREQ_TONE_BURST: tone_burst(sm, req->arg != 0, req->arg2, now_ms); break;
#endif
#if CONFIG_SATELLITE_TLE && CONFIG_FM_TX_TONES
	case RREQ_SATELLITE_ARM: satellite_arm(sm, now_ms); break;
	case RREQ_SATELLITE_SQUELCH:
		sm->satellite_squelch = req->arg >= 0 && req->arg <= (int32_t)SETTINGS_SAT_SQUELCH_NORMAL ?
					(uint8_t)req->arg : SETTINGS_SAT_SQUELCH_OPEN;
		squelch_force_view(sm);	// the pass under way takes it at once
		changed(sm);
		break;
#endif
#if CONFIG_DTMF
	case RREQ_DTMF: dtmf_key(sm, (char)(req->arg & 0xFF), (req->arg & 0x100) != 0, now_ms); break;
#endif
#if CONFIG_P25
	case RREQ_P25_SET:
		if (air_edit_applies(sm, req, RADIO_MODE_P25, busy, now_ms)) {
			radio_p25_settings_t active = req->air_settings.p25;
			uint16_t fields = (uint16_t)req->arg;
			storage_quick_lock();
			if (fields != 0) {
				radio_p25_settings(&active, false);
				air_merge_fields(&active, &req->air_settings.p25, sizeof active, fields);
				if (req->arg2 != 0 && ((uint32_t)req->arg & RADIO_AIR_TEMPORARY) == 0) {
					radio_p25_settings_t saved;
					radio_p25_settings(&saved, true);
					air_merge_fields(&saved, &req->air_settings.p25, sizeof saved, fields);
					radio_p25_set_settings(&saved, true);
				}
			}
			radio_p25_set_settings(&active, false);
			storage_quick_unlock();
			p25_set_request(sm);
		}
		break;
#endif
#if CONFIG_NXDN
	case RREQ_NXDN_SET:
		if (air_edit_applies(sm, req, RADIO_MODE_NXDN, busy, now_ms)) {
			radio_nxdn_settings_t active = req->air_settings.nxdn;
			uint16_t fields = (uint16_t)req->arg;
			storage_quick_lock();
			if (fields != 0) {
				radio_nxdn_settings(&active, false);
				air_merge_fields(&active, &req->air_settings.nxdn, sizeof active, fields);
				if (req->arg2 != 0 && ((uint32_t)req->arg & RADIO_AIR_TEMPORARY) == 0) {
					radio_nxdn_settings_t saved;
					radio_nxdn_settings(&saved, true);
					air_merge_fields(&saved, &req->air_settings.nxdn, sizeof saved, fields);
					radio_nxdn_set_settings(&saved, true);
				}
			}
			radio_nxdn_set_settings(&active, false);
			storage_quick_unlock();
			nxdn_set_request(sm);
		}
		break;
#endif
#if CONFIG_YSF
	case RREQ_YSF_SET:
		if (air_edit_applies(sm, req, RADIO_MODE_YSF, busy, now_ms)) {
			radio_ysf_settings_t active = req->air_settings.ysf;
			uint16_t fields = (uint16_t)req->arg;
			storage_quick_lock();
			if (fields != 0) {
				radio_ysf_settings(&active, false);
				air_merge_fields(&active, &req->air_settings.ysf, sizeof active, fields);
				if (req->arg2 != 0 && ((uint32_t)req->arg & RADIO_AIR_TEMPORARY) == 0) {
					radio_ysf_settings_t saved;
					radio_ysf_settings(&saved, true);
					air_merge_fields(&saved, &req->air_settings.ysf, sizeof saved, fields);
					radio_ysf_set_settings(&saved, true);
				}
			}
			radio_ysf_set_settings(&active, false);
			storage_quick_unlock();
			ysf_set_request(sm);
		}
		break;
	case RREQ_YSF_WX: ysf_wx_request(sm, now_ms); break;
#endif
#if CONFIG_M17
	case RREQ_M17_SET:
		if (air_edit_applies(sm, req, RADIO_MODE_M17, busy, now_ms)) {
			radio_m17_settings_t active = req->air_settings.m17;
			uint16_t fields = (uint16_t)req->arg;
			storage_quick_lock();
			if (fields != 0) {
				radio_m17_settings(&active, false);
				air_merge_fields(&active, &req->air_settings.m17, sizeof active, fields);
				if (req->arg2 != 0 && ((uint32_t)req->arg & RADIO_AIR_TEMPORARY) == 0) {
					radio_m17_settings_t saved;
					radio_m17_settings(&saved, true);
					air_merge_fields(&saved, &req->air_settings.m17, sizeof saved, fields);
					radio_m17_set_settings(&saved, true);
				}
			}
			radio_m17_set_settings(&active, false);
			storage_quick_unlock();
			m17_set_request(sm);
		}
		break;
#endif
#if CONFIG_RADIO_DETOUR
	case RREQ_DETOUR:
		if (req->arg == RADIO_DETOUR_MARK) {
			detour_mark(sm, req->arg2, now_ms);
		} else if (req->arg == RADIO_DETOUR_RETURN) {
			detour_return(sm, RADIO_DETOUR_WHY_ASKED, now_ms);
			return;		// the return persisted what it restored (a transmission's end: detour_poll does)
		}
		break;
#endif
#if CONFIG_AIR_RAW
	case RREQ_AIR_BENCH:
	case RREQ_AIR_TX: bench_request(sm, req, now_ms); break;
#endif
	default:
		break;
	}
#if CONFIG_VOICE_PROMPTS
	if (say_watch) {
		say_change(sm, &say_was);
	}
#endif
	persist(sm, now_ms);
}

bool radio_volume_soft(void)
{
	return board.radio != NULL && board.radio->volume != NULL && board.power != NULL &&
	       board.power->volume != NULL && board.power->volume() < 0;
}

bool radio_volume_follows_knob(void)
{
	return board.radio != NULL && board.radio->volume != NULL && board.power != NULL &&
	       board.power->volume != NULL && board.power->volume() >= 0;
}

bool radio_volume_settable(void)
{
	return board.radio != NULL && board.radio->volume != NULL;
}

uint8_t radio_volume_percent(uint8_t step)
{
	return (uint8_t)((step * 100u + RADIO_VOLUME_MAX / 2u) / RADIO_VOLUME_MAX);
}

// The stored byte (docs/spec/settings-store.md 3): 0 = the default; bits 7:6 set = 0xC0 | (step + 1) on this scale;
// bit 7 alone = 0x80 | (step + 1) of the 16-step version (0x81..0x91, so bit 6 was never set); 1..11 = a step 0..10 of
// the first version. The older forms are scaled to this range by their fraction of their top, so a radio keeps its
// loudness over the update (16-step 8 is 16 here). A byte out of its form's range reads as the top
#define VOLUME_FORM_MASK	0xC0u
#define VOLUME_FORM_32		0xC0u
#define VOLUME_FORM_16		0x80u
#define VOLUME_STEPS_16		16u
uint8_t radio_volume_step(uint8_t stored)
{
	if (stored == 0) {
		return RADIO_VOLUME_DEFAULT;
	}
	if ((stored & VOLUME_FORM_MASK) == VOLUME_FORM_32) {
		unsigned n = stored & 0x3Fu;
		return (uint8_t)(n == 0 || n - 1u > RADIO_VOLUME_MAX ? RADIO_VOLUME_MAX : n - 1u);
	}
	unsigned old, top;
	if (stored & VOLUME_FORM_16) {
		unsigned n = stored & 0x7Fu;
		old = n == 0 || n - 1u > VOLUME_STEPS_16 ? VOLUME_STEPS_16 : n - 1u;
		top = VOLUME_STEPS_16;
	} else {
		old = stored > 11 ? 10u : stored - 1u;
		top = 10u;
	}
	return (uint8_t)((old * RADIO_VOLUME_MAX + top / 2u) / top);
}

uint8_t radio_beep_level(uint8_t cap, int16_t volume_percent)
{
	if (volume_percent < 0 || volume_percent >= cap) {
		return cap;
	}
	return (uint8_t)volume_percent;
}

// 10^(-d/20) for d = 0..19 dB, and for d = 0.0..0.9 dB, Q15
static const uint16_t db_down_q15[20] = {
	32768, 29205, 26029, 23198, 20675, 18427, 16423, 14637, 13045, 11627,
	10362, 9235, 8231, 7336, 6538, 5827, 5193, 4629, 4125, 3677,
};
static const uint16_t db10_down_q15[10] = {
	32768, 32393, 32022, 31656, 31293, 30935, 30581, 30231, 29885, 29543,
};

uint8_t radio_beep_pcm_level(uint8_t level, int db10_now, int db10_cap)
{
	if (level == 0 || db10_now <= db10_cap) {
		return level;
	}
	unsigned d = (unsigned)(db10_now - db10_cap);
	// The level in hundredths: 20 dB at a time is a tenth. 255 x 100 x 32768 still fits 32 bits (thousandths didn't
	// above level 131)
	uint32_t centi = (uint32_t)level * 100u;
	for (; d >= 200u; d -= 200u) {
		centi /= 10u;
	}
	centi = (centi * db_down_q15[d / 10u] + 16384u) >> 15;
	centi = (centi * db10_down_q15[d % 10u] + 16384u) >> 15;
	uint32_t out = (centi + 50u) / 100u;
	return (uint8_t)(out == 0 ? 1 : out);
}

uint8_t radio_volume_stored(uint8_t step)
{
	return (uint8_t)(VOLUME_FORM_32 | ((step > RADIO_VOLUME_MAX ? RADIO_VOLUME_MAX : step) + 1u));
}

// A second volume knob (side B's): its position in the view for the UI, with the 2 % filter and the ends exactly. The
// board sets that side's level itself
static void follow_volume_b(radio_sm_t *sm)
{
	if (!RFOUNDRY_VOLUME_B || board.power == NULL || board.power->volume_b == NULL) {
		return;
	}
	int v = board.power->volume_b();
	int seen = sm->view.volume_b;
	int d = v - seen;
	if (v >= 0 && (seen < 0 || d >= 2 || d <= -2 || ((v == 0 || v == 100) && v != seen))) {
		sm->view.volume_b = (int8_t)v;
		changed(sm);
	}
}

// Follow a volume knob the MCU reads (soft volume): pass changes of 2 % or more, and the ends exactly. A radio with
// no knob (volume() = -1) gets the stored step instead, and a knob radio the debug link's override. A radio that can
// read its knob but can't set the volume only records where the knob is (radio-features.md 4.2)
static void follow_volume(radio_sm_t *sm)
{
	if (board.power == NULL || board.power->volume == NULL) {
		return;
	}
	int v = board.power->volume();
	if (v >= 0) {
		// The knob's own position, with the same 2 % filter as the level below, in force or not: the UI shows the
		// unlock hint when a held knob turns
		int dk = v - sm->knob_seen;
		if (sm->knob_seen < 0 || dk >= 2 || dk <= -2 || ((v == 0 || v == 100) && v != sm->knob_seen)) {
			sm->knob_seen = (int16_t)v;
			sm->view.volume_knob = (int8_t)v;
			changed(sm);
		}
	}
	if (board.radio->volume == NULL) {
		return;		// the firmware can't set the volume here: nothing more to do
	}
	uint8_t src = RVOL_KNOB;
	if (v < 0) {
		v = radio_volume_percent(sm->vol_step);
		src = RVOL_SOFT;
	} else if (sm->vol_override >= 0) {
		v = radio_volume_percent((uint8_t)sm->vol_override);
		src = RVOL_OVERRIDE;
	}
	else if (sm->vol_hold && sm->volume_sent >= 0) {
		// Keys locked with the knob lock on: the level in force stays. Let go, the knob's level goes out at once
		v = sm->volume_sent;
		src = RVOL_HOLD;
	}
	// The 2 % filter is for the knob's reading only: a level set by number (the override, a soft step) or a change of
	// source goes out exactly, even 1 % from the level in force
	bool exact = src != RVOL_KNOB || src != sm->view.volume_src;
	if (src != sm->view.volume_src || sm->vol_step != sm->view.volume_step ||
	    sm->vol_override != sm->view.volume_override) {
		sm->view.volume_src = src;
		sm->view.volume_step = sm->vol_step;
		sm->view.volume_override = sm->vol_override;
		changed(sm);
	}
	int d = v - sm->volume_sent;
	if (sm->volume_sent < 0 || (exact && d != 0) || d >= 2 || d <= -2 ||
	    ((v == 0 || v == 100) && v != sm->volume_sent)) {
		sm->volume_sent = (int16_t)v;
		sm->view.volume = (int8_t)v;
		changed(sm);
		board.radio->volume((uint8_t)v);
	}
}

// Battery monitor: a reading a second, none during or just after a transmission. A radio that measures its supply
// instead gets the reading a second for display, and nothing acts on it: no thresholds are defined for a supply
static void battery_poll(radio_sm_t *sm, uint32_t now_ms)
{
	bool tx = sm->view.state == RS_TX;
#if CONFIG_DMR
	tx = tx || sm->dmr_keyed;
#endif
	if (tx) {
		sm->tx_end_ms = now_ms;
		return;
	}
	if (board_volts() == BOARD_VOLTS_SUPPLY) {
		if (now_ms - sm->batt_ms >= RADIO_BATT_PERIOD_MS) {
			sm->batt_ms = now_ms;
			sm->view.supply_mv = board.power->supply_mv();
		}
		return;
	}
	if (!board_has_battery() || board.power == NULL || board.power->battery_mv == NULL || now_ms - sm->batt_ms < RADIO_BATT_PERIOD_MS ||
			(sm->tx_end_ms != 0 && now_ms - sm->tx_end_ms < RADIO_BATT_TX_QUIET_MS)) {
		return;
	}
	sm->batt_ms = now_ms;
	uint16_t mv = board.power->battery_mv();
	uint8_t pct = board.power->battery_pct != NULL ? board.power->battery_pct() : 0;
	batt_event_t ev = batt_update(&sm->batt, mv, board.battery_low_mv, board.battery_critical_mv, now_ms);
	// a change of a tenth of a volt is published, so Tools > Diagnostics follows (lyra XE1POC's fork, CREDITS.md)
	bool volts_changed = (sm->view.battery_mv + 50u) / 100u != (mv + 50u) / 100u;
	sm->view.battery_mv = mv;
	if (volts_changed || sm->view.battery != sm->batt.level || sm->view.battery_pct != pct) {
		sm->view.battery = sm->batt.level;
		sm->view.battery_pct = pct;
		changed(sm);
	}
	if (ev == BATT_EV_LOW) {
		beep(sm, BEEP_BATTERY_LOW);
	} else if (ev == BATT_EV_CRITICAL) {
		beep(sm, BEEP_BATTERY_CRIT);
	}
	bool off = sm->set.battery_off_s != 0 &&
		batt_critical_for(&sm->batt, now_ms) >= (uint32_t)sm->set.battery_off_s * 1000u;
	if (off != sm->view.power_off) {
		sm->view.power_off = off;
		changed(sm);
	}
}

#if CONFIG_BATTERY_SAVE
static bool save_eligible(const radio_sm_t *sm)
{
	if (mode_searching(sm)) {
		return false;
	}
#if CONFIG_TONE_SEARCH
	if (tone_search_running(&sm->tone_search)) {
		return false;
	}
#endif
	if (sm->set.rx_save == 0 || board.radio->rx_sleep == NULL || sm->view.ch.mode != RADIO_MODE_FM || sm->hotspot ||
			sm->view.state != RS_IDLE || sm->view.monitor || sm->ptt || sm->view.ch.no_eco || sm->view.bcast) {
		return false;
	}
#if CONFIG_APRS_AFSK
	if (sm->aprs_phase != APRS_RF_OFF || aprs_rf_pending() || aprs_rx_listening()) {
		return false;	// a sleeping receiver misses packets
	}
#endif
#if CONFIG_MDC1200_RX
	if (sm->mdc_rx) {
		return false;	// ... and the ID at the start of a transmission
	}
#endif
#if CONFIG_SCAN
	if (scan_on(&sm->scan)) {
		return false;
	}
#endif
#if CONFIG_VOX
	if (sm->set.vox != RADIO_VOX_OFF) {
		return false;	// VOX listens to the microphone; keep the radio fully awake
	}
#endif
	return true;
}

static void save_note_tone_wait(radio_sm_t *sm, uint32_t now_ms, uint8_t noise, uint8_t sq, uint8_t open_below)
{
	if (sm->view.tone_ok || dual_peeking(sm) || parked(&sm->view.ch)) {
		return;
	}
	// Open squelch needs a carrier threshold for the saver even though audio only needs the tone.
	uint8_t threshold = sq == 0 ? radio_squelch_open_below(RADIO_SQUELCH_DEFAULT) : open_below;
#if CONFIG_SQL_TONE_HOLD
	if (sm->view.tsq.active) {
		threshold = RADIO_SQL_OPEN_L1;
	}
#endif
	if (noise >= threshold || !save_eligible(sm)) {
		return;
	}
#if CONFIG_SATELLITE_TLE
	// A retune reading can be stale, and the synthetic wait tone would keep the receiver awake between passes.
	if (satellite_settling(sm, now_ms) || satellite_wait_tone(sm)) {
		return;
	}
#endif
	sm->save_tone_wait = true;
	sm->activity_ms = now_ms;
}

// Receiver duty cycling while idle on an FM channel. True: skip this poll's status and squelch (asleep, or the
// readings right after waking)
static bool save_poll(radio_sm_t *sm, uint32_t now_ms)
{
	bool tone_wait = sm->save_tone_wait;
	sm->save_tone_wait = false;
	if (tone_wait || !save_eligible(sm) || now_ms - sm->activity_ms < (uint32_t)sm->set.rx_save_idle_s * 1000u) {
		if (sm->save_on) {
			if (sm->save_asleep) {
				board.radio->rx_sleep(false);
			}
			sm->save_on = sm->save_asleep = false;
			sm->view.rx_sleeping = false;
			changed(sm);
		}
		return false;
	}
	if (!sm->save_on) {
		sm->save_on = true;
		sm->save_asleep = false;
		sm->save_ms = now_ms;
	}
	uint32_t t = now_ms - sm->save_ms;
	if (sm->save_asleep) {
		uint32_t sleep_ms = (uint32_t)RADIO_SAVE_SLEEP_MS << (sm->set.rx_save - 1u);	// x1, x2, x4
		if (t >= sleep_ms) {
			board.radio->rx_sleep(false);
			sm->save_asleep = false;
			sm->save_ms = now_ms;
			sm->view.rx_sleeping = false;
			changed(sm);
		}
		return true;
	}
	if (t < RADIO_SAVE_SETTLE_MS) {
		return true;
	}
	if (t >= RADIO_SAVE_WAKE_MS) {
		board.radio->rx_sleep(true);
		sm->save_asleep = true;
		sm->save_ms = now_ms;
		sm->view.rx_sleeping = true;
		changed(sm);
		return true;
	}
	return false;
}
#endif

_Static_assert(RADIO_SQL_CLOSE_POLLS * RADIO_POLL_MS == RADIO_SQL_CLOSE_MS, "the close polls make the close time");

// Polls of noise above the line before the squelch closes
static uint8_t close_polls(void)
{
#if CONFIG_APRS_RX
	if (aprs_rx_listening() && !(board.afsk != NULL && board.afsk->rx_ungated)) {
		return RADIO_SQL_CLOSE_POLLS_APRS;
	}
#endif
	return RADIO_SQL_CLOSE_POLLS;
}

// sql_rssi on a poll the squelch holds: the strength when the noise held it, none (INT16_MAX) when level 0 or a
// broadcast listen did, so a squelch raised over a noise-only channel closes as before
static int16_t held_rssi(const radio_status_t *st, uint8_t sq, uint8_t open_below)
{
	return sq != 0 && st->noise < open_below + RADIO_SQL_HYST_DB ? st->rssi_dbm : INT16_MAX;
}

// The receiver's floor in the tuned band (radio/noise_floor.h), from idle polls whose noise says no carrier at any
// level, on the channel itself (not a dual watch peek, not parked)
static void track_floor(radio_sm_t *sm, const radio_status_t *st, uint32_t now_ms)
{
	if (st->noise < RADIO_SQL_OPEN_L1 + RADIO_SQL_HYST_DB || dual_peeking(sm) || parked(&sm->view.ch)) {
		return;
	}
	noise_floor_learn(&sm->floor, noise_floor_band(sm->view.ch.rx_hz), st->rssi_dbm, now_ms);
}

// The floor in force in the tuned band: the user's in On-Manual, else the learned one (NOISE_FLOOR_NONE: none yet)
static int16_t floor_now(const radio_sm_t *sm)
{
	uint8_t b = noise_floor_band(sm->view.ch.rx_hz);
	if (CONFIG_SQL_TONE_HOLD && sm->set.tone_hold == RADIO_TSQ_MANUAL && sm->set.sql_floor_dbm[b] != 0) {
		return sm->set.sql_floor_dbm[b];
	}
	return noise_floor_dbm(&sm->floor, b);
}

// Polls of noise above the line before the squelch closes on this reading: close_polls(), or RADIO_SQL_PEAK_POLLS
// for a voice peak: a 12.5 kHz channel, the RX tone still there, the signal strength where it was on the last poll the
// squelch held and that strength RADIO_SQL_PEAK_FLOOR_DB over the floor, whatever the noise reads. An RX tone that
// goes and a carrier that fades or goes close as before; so does a carrier near the floor, whose strength may not
// fall far enough when it goes
static uint8_t close_need(const radio_sm_t *sm, const radio_status_t *st, uint8_t sq)
{
	uint8_t polls = close_polls();
	if (polls == RADIO_SQL_CLOSE_POLLS && sq != 0 && sm->view.tone_ok && sm->view.ch.bw == RADIO_BW_12K5 &&
	    st->rssi_dbm + RADIO_SQL_PEAK_RSSI_DB >= sm->sql_rssi &&
	    (int32_t)sm->sql_rssi >= (int32_t)floor_now(sm) + RADIO_SQL_PEAK_FLOOR_DB) {
		return RADIO_SQL_PEAK_POLLS;
	}
	return polls;
}

#if CONFIG_SQL_TONE_HOLD
// The Experimental squelch's close reasons (radio_tsq_view_t)
enum { TSQ_HOLD = 0, TSQ_LOST, TSQ_GONE, TSQ_TAIL, TSQ_MAX };

// In force: the setting on, an FM channel with an RX tone (tone_needed), a squelch level over 0, not a broadcast listen
static bool tsq_on(const radio_sm_t *sm, uint8_t sq, bool listening)
{
	return sm->set.tone_hold != RADIO_TSQ_OFF && sq != 0 && !listening && tone_needed(sm);
}

// The floor line (radio_sm.h RADIO_FLOOR_L1_DB): true when it lets this poll's open through. Every FM channel with the
// setting On and a level over 0, not a broadcast listen; none while no floor is known. Where the tone hold rules
// (tsq.active) the tone opens at level 1's line whatever the level, and so does the floor line
static bool floor_passes(radio_sm_t *sm, const radio_status_t *st, uint8_t sq, bool listening)
{
	radio_tsq_view_t *tsq = &sm->view.tsq;
	if (sm->set.tone_hold == RADIO_TSQ_OFF || sq == 0 || listening || sm->view.ch.mode != RADIO_MODE_FM) {
		sm->floor_refusing = false;
		return true;
	}
	int16_t floor = floor_now(sm);
	int32_t over = RADIO_FLOOR_L1_DB + (tsq->active ? 0 : (sq - 1) * RADIO_SQL_DB_PER_STEP);
	bool pass = floor == NOISE_FLOOR_NONE || (int32_t)st->rssi_dbm >= (int32_t)floor + over;
	if (!pass && !sm->floor_refusing && tsq->floor_refused[tsq->floor_band] != UINT16_MAX) {
		tsq->floor_refused[tsq->floor_band]++;
	}
	sm->floor_refusing = !pass;
	return pass;
}

// The floors' state for the debug link (radio_tsq_view_t floor_*), each poll; published with the next change
static void floor_view(radio_sm_t *sm)
{
	radio_tsq_view_t *tsq = &sm->view.tsq;
	for (uint8_t b = 0; b < 2; b++) {
		tsq->floor_dbm[b] = noise_floor_dbm(&sm->floor, b);
		tsq->floor_n[b] = sm->floor.n[b];
		tsq->floor_ms[b] = sm->floor.last_ms[b];
	}
	tsq->floor_band = noise_floor_band(sm->view.ch.rx_hz);
	tsq->floor_set = sm->set.tone_hold == RADIO_TSQ_MANUAL && sm->set.sql_floor_dbm[tsq->floor_band] != 0;
}

// Why it doesn't hold on this poll (TSQ_HOLD: it holds). The tail flag and a carrier gone close at once, a tone lost
// with the carrier there after the grace (radio_sm.h RADIO_TSQ_GRACE_POLLS)
static uint8_t tsq_reason(const radio_sm_t *sm, const radio_status_t *st, uint8_t open_below)
{
	if (board.radio->rx_tone_tail != NULL && board.radio->rx_tone_tail()) {
		return TSQ_TAIL;
	}
	// The carrier gone: the noise past the close line, and the strength down near the floor. A fade's noise reads as
	// high and its tone drops out with it, its strength doesn't fall that far. Before an idle poll measured the floor,
	// the noise past the fast close line with the tone lost (debounced) stands in, and the hold is bounded
	// (radio_sm.h RADIO_TSQ_HOLD_MAX_POLLS)
	int16_t floor = floor_now(sm);
	if (floor != NOISE_FLOOR_NONE) {
		if (st->noise >= open_below + RADIO_SQL_HYST_DB &&
		    (int32_t)st->rssi_dbm < (int32_t)floor + RADIO_TSQ_GONE_DB)
			return TSQ_GONE;
	} else {
		if (st->noise >= open_below + RADIO_SQL_HYST_DB + RADIO_SQL_FAST_CLOSE_DB && !sm->view.tone_ok)
			return TSQ_GONE;
		if (sm->tsq_past >= RADIO_TSQ_HOLD_MAX_POLLS)
			return TSQ_MAX;
	}
	return sm->view.tone_ok ? TSQ_HOLD : TSQ_LOST;
}

// Polls into the grace now (0: none), and the longest yet
static void tsq_grace(radio_tsq_view_t *tsq, uint8_t polls)
{
	tsq->grace = polls;
	if (polls > tsq->grace_max) {
		tsq->grace_max = polls;
	}
}

static void tsq_closed(radio_tsq_view_t *tsq, uint8_t why, uint8_t noise, uint8_t polls)
{
	if (why == TSQ_LOST) {
		tsq_grace(tsq, polls);	// a grace run out: as long as it gets
	}
	tsq->last_noise = noise;
	tsq->close_lost += why == TSQ_LOST;
	tsq->close_gone += why == TSQ_GONE;
	tsq->close_tail += why == TSQ_TAIL;
	tsq->close_max += why == TSQ_MAX;
}
#endif

#if CONFIG_VOX
static bool vox_enabled(const radio_sm_t *sm)
{
	if (sm->set.vox == RADIO_VOX_OFF || sm->set.vox_level == 0 || sm->view.ch.mode != RADIO_MODE_FM || sm->hotspot ||
			board.power == NULL || board.power->mic_level == NULL) {
		return false;
	}
	return sm->set.vox == RADIO_VOX_ALL || sm->view.ch.vox;
}

// Key on voice, unkey vox_tail_ms after it stops. Never keyed by received audio (squelch open, monitor, just after)

static void vox_poll(radio_sm_t *sm, uint32_t now_ms)
{
	if (!sm->vox_keyed) {
		if (sm->ptt || !vox_enabled(sm)) {
			sm->vox_count = 0;
			return;
		}
		bool rx_audio = sm->view.state == RS_RX || sm->view.monitor ||
			(sm->view.last_rx_ms != 0 && now_ms - sm->view.last_rx_ms < RADIO_VOX_RX_GUARD_MS);
		uint8_t level = board.power->mic_level();
		if (rx_audio || level < 100u - 8u * sm->set.vox_level) {
			sm->vox_count = 0;
			return;
		}
		if (++sm->vox_count < RADIO_VOX_ATTACK_POLLS) {
			return;
		}
		sm->vox_count = 0;
		sm->vox_quiet_ms = 0;
		ptt_down(sm, now_ms, false);
		sm->vox_keyed = sm->ptt;
		sm->view.vox_keyed = sm->vox_keyed;
		changed(sm);
		return;
	}
#if CONFIG_FM_TX_TONES
	if (sm->view.tone_burst) {
		sm->vox_quiet_ms = 0;	// the quiet tail starts after the burst restores the microphone
		return;
	}
#endif
	uint8_t level = vox_enabled(sm) ? board.power->mic_level() : 0;
	if (level >= 100u - 8u * sm->set.vox_level) {
		sm->vox_quiet_ms = 0;
		return;
	}
	if (sm->vox_quiet_ms == 0) {
		sm->vox_quiet_ms = now_ms != 0 ? now_ms : 1;
	} else if (now_ms - sm->vox_quiet_ms >= sm->set.vox_tail_ms) {
		sm->vox_keyed = false;
		sm->view.vox_keyed = false;
		ptt_release(sm, true, now_ms);
		changed(sm);
	}
}
#endif

#if CONFIG_DMR
// The RSSI to publish for this poll's reading: the peak of the last RADIO_RSSI_HOLD_MS while the DMR path runs (the
// call stack, or an SFR repeater role: a reading in an empty slot, or one of the repeater's own, is the floor), the
// reading itself otherwise (FM, idle, hotspot). The squelch and scan keep using the raw reading.
static int16_t rssi_held(radio_sm_t *sm, int16_t rssi_dbm)
{
	if (!sm->dmr_running && !sm->sfr_rpt) {
		sm->rssi_ring_n = 0;
		return rssi_dbm;
	}
	sm->rssi_ring[sm->rssi_ring_pos] = rssi_dbm;
	sm->rssi_ring_pos = (uint8_t)((sm->rssi_ring_pos + 1u) % RADIO_RSSI_HOLD_POLLS);
	if (sm->rssi_ring_n < RADIO_RSSI_HOLD_POLLS) {
		sm->rssi_ring_n++;
	}
	int16_t peak = sm->rssi_ring[0];
	for (uint8_t i = 1; i < sm->rssi_ring_n; i++) {
		if (sm->rssi_ring[i] > peak) {
			peak = sm->rssi_ring[i];
		}
	}
	return sm->rssi_ring_n > 0 ? peak : rssi_dbm;
}
#else
static int16_t rssi_held(radio_sm_t *sm, int16_t rssi_dbm)
{
	(void)sm;
	return rssi_dbm;
}
#endif

void radio_sm_poll(radio_sm_t *sm, uint32_t now_ms)
{
	radio_status_t st = { 0 };	// pending and carrier stay false unless the board sets them
	sm->led_now = now_ms;
#if CONFIG_P25_PARROT
	if (sm->p25_parrot) {
#if CONFIG_BATTERY_SAVE
		sm->save_tone_wait = false;
#endif
		parrot_poll(sm);
		follow_volume(sm);
		battery_poll(sm, now_ms);
		return;
	}
#endif
#if CONFIG_MIC_TEST
	if (sm->mic_test) {
#if CONFIG_BATTERY_SAVE
		sm->save_tone_wait = false;
#endif
		mic_test_poll(sm);
		follow_volume(sm);
		battery_poll(sm, now_ms);
		return;
	}
#endif
	if (sm->led_timed || sm->deny_led || ptt_line_stuck()) {
		outputs(sm);	// as in radio_sm_tick: some paths below return before their outputs()
	}
#if CONFIG_PA_LEVEL_GUIDE
	pa_trial_guard(sm, now_ms);
	if (sm->view.pa_store_held)
		return;
	if (sm->view.pa_trial == RADIO_PA_KEYED) {
		battery_poll(sm, now_ms);
		return;
	}
#endif
	// codeplug_serial() before zone_edit_busy(): a zone write that moved indexes has its log entry by then
	if ((sm->reload_pending || codeplug_serial() != sm->codeplug_serial || ZONES_MOVED(sm)) && !ZONE_WRITE_BUSY() &&
	    !sm->hotspot && !BENCH_HELD(sm) && !sm->ptt && sm->view.state != RS_TX) {
#if CONFIG_MODE_SEARCH
		if (mode_searching(sm)) {
			mode_search_stop(sm, now_ms);
		}
#endif
		reload(sm, now_ms);
		persist(sm, now_ms);
	}
	follow_volume(sm);
	follow_volume_b(sm);
	battery_poll(sm, now_ms);
#if CONFIG_RADIO_DETOUR
	detour_poll(sm, now_ms);
#endif
#if CONFIG_DMR_AES
	if (!sm->ptt && sm->view.state != RS_TX && !dmr_tx_phase(dmr_call_view()->phase))
		radio_aes_poll(&sm->view.ch, sm->own_id, now_ms);
#endif
#if CONFIG_BEEP
	bool shared = voice_streaming();
	if (sm->beep_due != BEEP_NONE && (int32_t)(now_ms - sm->beep_due_ms) >= 0) {
		uint8_t b = sm->beep_due;
		sm->beep_due = BEEP_NONE;
		beep(sm, b);
	}
#if CONFIG_GPS
	if (position_gps_first_fix_pending()) {
		bool enabled = (SETTINGS_FIELD(sound_flags) & SETTINGS_GPS_FIX_BEEP) != 0 && SETTINGS_FIELD(beeps) != 0 &&
			       sm->set.beep_level != 0;
		// The digital voice stream can stay open between calls and mix the tone while idle.
		bool quiet = sm->view.state == RS_IDLE && !sm->view.monitor && !sm->ptt && !sm->hotspot &&
		             !BENCH_HELD(sm) && !sm->power_off_req && !beep_busy();
		if ((!enabled || quiet) && position_gps_take_first_fix(now_ms) && enabled)
			beep(sm, BEEP_GPS_FIX);
	}
#endif
	beep_service(shared, now_ms);
#endif
#if CONFIG_VOICE_PROMPTS
	// Never on the air (docs/spec/voice-prompts.md 8): PTT stops a prompt
	if (voice_busy() && (sm->ptt || sm->view.state == RS_TX))
		voice_stop();
	voice_area_poll(sm, now_ms);
	say_due_poll(sm, now_ms);
	voice_service();
#endif
#if CONFIG_VIBRATE
	vibe_service(now_ms, board.power != NULL ? board.power->vibrate : NULL);
#endif
#if CONFIG_MDC1200_RX
	mdc_rx_service(sm, now_ms);	// before APRS and the stream: it lets go of the receive audio first where APRS listens
#endif
#if AUDIO_MUX_BUILT
	audio_mux_service(now_ms);	// the stream for a host audio session or APRS (after the beep: it may have stopped it)
#endif
#if CONFIG_NET_USRP
	host_audio_watch(sm, now_ms);
#endif
#if CONFIG_APRS
	aprs_poll(sm, now_ms);	// before battery saving: beacons are due while the receiver sleeps too
#endif
	// The reference trim changed (RREQ_RETUNE): one tune once it has held still, so stepping it drops a reception once,
	// not at every step. It waits for an APRS job; while transmitting or a hotspot, for the end of it
	if (sm->retune_due && !mode_searching(sm) && (int32_t)(now_ms - sm->retune_due_ms) >= 0) {
		bool aprs = false;
#if CONFIG_APRS_AFSK
		aprs = sm->aprs_phase != APRS_RF_OFF;
#endif
		if (sm->view.state == RS_TX || sm->hotspot || BENCH_HELD(sm)) {
			sm->retune_due = false;
			sm->retune_pending = true;
		} else if (!aprs) {
			tune(sm, now_ms);
		}
	}
#if CONFIG_BATTERY_SAVE
	if (save_poll(sm, now_ms)) {
		outputs(sm);
		return;
	}
#endif
	// An APRS job has the channel receiver on its own frequency in FM: its carrier sense reads that receiver as is
	bool own_rx = true;
#if CONFIG_APRS_AFSK
	own_rx = sm->aprs_phase == APRS_RF_OFF;
#endif
	(void)own_rx;
#if CONFIG_AIR_RAW
	if (sm->air_bench) {
		outputs(sm);
		return;		// the bench has the modem: no squelch, scan or time-out here (bench_tick caps a keying)
	}
#endif
#if CONFIG_BCAST_FM
	if (sm->view.bcast && own_rx)
		bcast_status(sm, &st);
	else
#endif
	board.radio->status(&st);
#if CONFIG_AM_RX
	if (sm->view.am && own_rx) {
		st.tone_ok = true;	// no sub-audio in AM; the board gives the AM squelch value (hal_radio.h rx_am)
	}
#endif
	sm->view.rssi_dbm = rssi_held(sm, st.rssi_dbm);
#if CONFIG_SIGNAL_METER
	// The UI caches by serial. Refresh steady levels twice per second, plus validity transitions, without
	// making each status poll repaint the display. Keep scan/squelch on their original held measurements.
	bool display_due = now_ms / 500u != sm->view.display_rssi_ms / 500u ||
		(st.rssi_dbm == 0) != (sm->view.display_rssi_dbm == 0) ||
		sm->view.display_rssi_hz != (own_rx ? sm->view.ch.rx_hz : 0);
	sm->view.display_rssi_dbm = st.rssi_dbm;
	sm->view.display_rssi_hz = own_rx ? sm->view.ch.rx_hz : 0;
	sm->view.display_rssi_ms = now_ms;
	if (display_due && (sm->view.state == RS_RX ||
	    (sm->view.state == RS_IDLE && sm->view.monitor && sm->view.ch.mode == RADIO_MODE_FM)))
		changed(sm);
#endif
	sm->view.noise = st.noise;
#if CONFIG_TONE_SEARCH
	if (tone_search_running(&sm->tone_search)) {
		activity(sm, now_ms);	// no battery saving, no time-outs
		tone_search_service(sm, &st, now_ms);
		return;		// the speaker stays closed; VOX, scan and the rest wait for the search
	}
#endif
#if CONFIG_MODE_SEARCH
	if (mode_searching(sm)) {
		activity(sm, now_ms);
		mode_search_service(sm, now_ms);
		outputs(sm);
		return;		// as a tone search
	}
#endif
#if CONFIG_DMR
	// The modem may not report a level per burst: then the call's level is the held one while a call is heard. A
	// finished call keeps its last value (dmr_publish leaves it alone once the stack's own is 0 and the state is idle).
	if (sm->view.dmr.state == RDMR_RX || sm->view.dmr.state == RDMR_RX_OTHER) {
		const dmr_call_view_t *cv = dmr_call_view();
		int16_t level = cv->rssi_dbm != 0 ? cv->rssi_dbm : sm->view.rssi_dbm;
		int move = level - sm->view.dmr.rssi_dbm;
		if (sm->view.dmr.rssi_dbm == 0 || move >= RADIO_RSSI_DEADBAND_DB || move <= -RADIO_RSSI_DEADBAND_DB) {
			sm->view.dmr.rssi_dbm = level;
			changed(sm);
		}
	}
#endif
	int drift = sm->view.rssi_dbm - sm->rssi_published;
	if (drift >= RADIO_RSSI_DEADBAND_DB || drift <= -RADIO_RSSI_DEADBAND_DB) {
		sm->rssi_published = sm->view.rssi_dbm;
		changed(sm);
	}
#if CONFIG_APRS_AFSK
	if (sm->aprs_phase != APRS_RF_OFF) {
		aprs_rf_service(sm, &st, now_ms);	// on the APRS frequency: no squelch, scan or time-out here
		outputs(sm);
		return;
	}
#endif
#if CONFIG_SCAN
	if (scan_on(&sm->scan) && !sm->ptt && sm->view.state != RS_TX && sm->view.state != RS_TX_DENIED && !sm->hotspot) {
		uint32_t steps = sm->scan.steps;
		scan_service(sm, &st, now_ms);
		if (sm->scan.steps != steps) {
			outputs(sm);
			return;		// retuned: this poll's readings belong to the last stop
		}
	}
#if CONFIG_DUAL_WATCH
	else if (dual_running(sm) && !sm->hotspot) {
		scan_talked(&sm->scan, now_ms);	// transmitting: the wait after it starts when it ends
	}
#endif
#endif
#if CONFIG_VOX
	vox_poll(sm, now_ms);
	if (vox_enabled(sm) != sm->view.vox_on) {
		sm->view.vox_on = !sm->view.vox_on;
		changed(sm);
	}
#endif
#if CONFIG_DMR
	if (sm->hotspot) {
		// Carrier for the host's listen before talk: the noise reading against the squelch level's threshold
		uint8_t sq = sm->view.squelch != 0 ? sm->view.squelch : RADIO_SQUELCH_DEFAULT;
		sm->hs_carrier = st.noise < radio_squelch_open_below(sq);
		if (sm->hs_power_due && !board.dmr->is_transmitting()) {
			hotspot_arm(sm);	// a level that came during a transmission (hotspot_arm)
		}
		if (board.radio->dmr_tx_deaf && sm->dmr_keyed != board.dmr->is_transmitting()) {
			hotspot_arm(sm);	// keyed for the modem's transmission only (dmr_tx_deaf)
		}
		outputs(sm);
		return;
	}
#if CONFIG_DMR_ROAMING
	roam_service(sm, &st, now_ms);
#endif
	if (sm->dmr_running) {
		return;		// the state follows the call stack (radio_sm_tick), and the stack keeps its own TX time-out
	}
#if CONFIG_SFR
	if (sm->sfr_rpt) {
		return;		// the state follows the repeater (sfr_rpt_tick)
	}
#endif
#endif
#if CONFIG_AIR
	if (air_running() || air_mode(sm->view.ch.mode)) {
		air_poll_tx(sm, now_ms);
		outputs(sm);
		return;		// the state follows the engine (air_tick)
	}
#endif

	if (sm->view.state == RS_TX) {
#if CONFIG_SATELLITE_TLE && CONFIG_FM_TX_TONES
		if (sm->satellite_arm_active && (int32_t)(now_ms - sm->satellite_arm_end_ms) >= 0) {
			sm->satellite_arm_active = false;
			ptt_release(sm, false, now_ms);
			return;
		}
#endif
#if CONFIG_FM_TX_TONES
		if (sm->burst_end_ms != 0 && sm->view.tone_burst && (int32_t)(now_ms - sm->burst_end_ms) >= 0) {
			tone_burst(sm, false, 0, now_ms);	// its "off" never came: unkey as the off would
			if (sm->view.state != RS_TX) {
				return;
			}
		}
		if (sm->roger_ms != 0) {
			roger_poll(sm, now_ms);
			if (sm->view.state != RS_TX) {
				return;
			}
		}
#endif
#if CONFIG_MDC1200
		if (sm->mdc_phase != MDC_OFF) {
			mdc_poll(sm, now_ms);
			if (sm->view.state != RS_TX) {
				return;
			}
		}
#endif
#if CONFIG_SUBTONE
		if (sm->tail_ms != 0) {
			tail_poll(sm, now_ms);
			if (sm->view.state != RS_TX) {
				return;
			}
		}
#endif
#if CONFIG_DTMF
		dtmf_poll(sm, now_ms);	// PTT is up during the tail: no digit sounds over it
#endif
		tx_timer(sm, now_ms);
		if (sm->view.tot_s != 0 && sm->view.tx_elapsed_ms >= (uint32_t)sm->view.tot_s * 1000) {
			dtmf_cancel(sm, now_ms);
#if CONFIG_FM_TX_TONES
			// Keep side-key ownership so its release clears the time-out denial.
			sm->burst_timed = sm->burst_held = false;
			sm->burst_ms = sm->burst_end_ms = 0;
			if (sm->roger_ms != 0 || sm->view.tone_burst) {
				tx_tone(0);
				sm->roger_ms = 0;
#if CONFIG_SIG_TONES
				sm->roger_lead = false;
#endif
				sm->view.roger = false;
				sm->view.tone_burst = false;
			}
#endif
#if CONFIG_SUBTONE
			tail_cancel(sm);
#endif
#if CONFIG_MDC1200
			mdc_cancel(sm);
#endif
			hw_tx_off();
			deny(sm, TXDENY_TIMEOUT);	// until PTT is released
			if (!sm->ptt) {
				fm_tx_end(sm, true, now_ms);	// the roger beep ran into the time-out: nothing holds the deny
			}
		}
		return;
	}
	if (sm->view.state == RS_TX_DENIED && !sm->deny_rx) {
		return;
	}

	// Open on carrier (noise below the level's threshold) and the RX tone, both; the monitor overrides (outputs())
	follow_tone(sm, st.tone_ok);
#if CONFIG_SATELLITE_TLE
	squelch_force_view(sm);
#endif
	uint8_t sq = effective_squelch(sm);
	// A satellite retune's settle: the reading is not the new frequency's yet, so it neither opens a closed squelch
	// nor teaches the noise floor. An Open level doesn't read the noise: nothing to wait for
	bool settling = false;
#if CONFIG_SATELLITE_TLE
	settling = sm->view.state == RS_IDLE && sq != 0 && satellite_settling(sm, now_ms);
#endif
	uint8_t open_below = radio_squelch_open_below(sq);
	radio_squelch_read_t sql = radio_squelch_read(sq, st.noise, sm->view.tone_ok);
	bool listening = bcast_listening(sm);
	bool opens = (listening || sql.opens) && !dual_peeking(sm) && !parked(&sm->view.ch);
	bool holds = listening || sql.holds;
	uint8_t need = close_need(sm, &st, sq);		// for the close below
	bool fast = sql.fast && need == RADIO_SQL_CLOSE_POLLS;
#if CONFIG_SQL_TONE_HOLD
	// The Experimental squelch: the tone holds; its close reasons replace the noise's (radio_sm.h RADIO_TSQ_*)
	radio_tsq_view_t *tsq = &sm->view.tsq;
	uint8_t why = TSQ_HOLD;
	tsq->active = tsq_on(sm, sq, listening);
	if (tsq->active) {
		// Polls in a row past the close line while open with no floor known: any poll under it, a floor, or the squelch
		// closed starts again
		bool past = sq != 0 && st.noise >= open_below + RADIO_SQL_HYST_DB && floor_now(sm) == NOISE_FLOOR_NONE;
		sm->tsq_past = sm->view.state == RS_RX && past ? (uint8_t)(sm->tsq_past + (sm->tsq_past < UINT8_MAX)) : 0;
		why = tsq_reason(sm, &st, open_below);
		opens = why == TSQ_HOLD && st.noise < RADIO_SQL_OPEN_L1 && !dual_peeking(sm) && !parked(&sm->view.ch);
		holds = why == TSQ_HOLD;
		need = why == TSQ_LOST ? RADIO_TSQ_GRACE_POLLS : 1;
		fast = false;
	}
	floor_view(sm);
	if (sm->view.state == RS_IDLE) {
		if (opens && !settling) {
			opens = floor_passes(sm, &st, sq, listening);
		} else {
			sm->floor_refusing = false;	// nothing to refuse: the next signal under the line counts again
		}
	}
#endif

	if (settling)
		opens = false;
	if (sm->view.state == RS_IDLE) {
		if (opens) {
			activity(sm, now_ms);	// a squelch open for one poll still keeps battery save awake its idle time
			sm->view.state = RS_RX;
			sm->close_count = 0;
			sm->sql_rssi = held_rssi(&st, sq, open_below);
#if CONFIG_MDC1200_RX
			// A new reception: an MDC-1200 ID heard a moment before the squelch opened is its start burst, an older
			// one (heard with the squelch closed) is not this caller's
			if (sm->view.ch.mode == RADIO_MODE_FM && now_ms - sm->view.mdc.last_ms > RADIO_MDC_RX_LEAD_MS) {
				sm->view.mdc.source = 0;
			}
#endif
#if CONFIG_SQL_TONE_HOLD
			tsq->opens += tsq->active;
#endif
			changed(sm);
		} else if (!settling) {
#if CONFIG_BATTERY_SAVE
			save_note_tone_wait(sm, now_ms, st.noise, sq, open_below);
#endif
			track_floor(sm, &st, now_ms);
		}
	} else if (holds) {
		activity(sm, now_ms);
#if CONFIG_SQL_TONE_HOLD
		if (tsq->grace != 0) {
			tsq->rides++;	// the tone came back within the grace
			tsq->grace = 0;
		}
#endif
		sm->close_count = 0;
		sm->sql_rssi = held_rssi(&st, sq, open_below);
	} else if (++sm->close_count >= need || fast) {
		bool was_rx = sm->view.state == RS_RX;
#if CONFIG_SQL_TONE_HOLD
		if (tsq->active) {
			tsq_closed(tsq, why, st.noise, sm->close_count);
		}
#endif
		sm->view.sql_close = sm->close_count;
		if (sm->view.state == RS_TX_DENIED) {
			// A busy refusal over a reception (deny_rx): its audio stops where the squelch closes; the refusal
			// stays until PTT is released
			sm->deny_rx = false;
			sm->close_count = 0;
		} else {
			end_reception(sm, now_ms);
		}
		changed(sm);
		// The channel is free again: the idle tone (a scan landing or a broadcast listen has none)
		// (not within a second of our own transmission: the end tone just played and the squelch tail is not a call)
		if (was_rx && !listening && sm->view.ch.mode == RADIO_MODE_FM && now_ms - sm->tx_end_ms > 1000u &&
		    sig_local_on(sm, SIG_EV_IDLE)) {
			sig_local(sm, SIG_EV_IDLE);
		}
	}
#if CONFIG_SQL_TONE_HOLD
	tsq_grace(tsq, sm->view.state != RS_IDLE && why == TSQ_LOST ? sm->close_count : 0);
#endif
#if CONFIG_SATELLITE_TLE
	satellite_apply_pending(sm, now_ms);
#endif
	outputs(sm);
}

#if CONFIG_SFR
// The repeater role: its runner, the state shown (receiving while it repeats a call), and back to an ordinary channel
// once the radio may not transmit any more (TX inhibit set, the battery critical)
static void sfr_rpt_tick(radio_sm_t *sm, uint32_t now_ms)
{
	radio_sfr_view_t v;

#if CONFIG_SFR_CWID
	if (sm->cw_phase != 0) {
		return;		// the ID is being keyed (cw_service); the role starts again after it
	}
#endif
	if (sfr_rpt_wait(sm)) {
		sfr_rpt_end(sm);
		dmr_begin(sm);
		changed(sm);
		return;
	}
	radio_sfr_poll(now_ms);
	radio_sfr_get_view(&v);
#if CONFIG_SFR_CWID
	if (radio_cwid_due(&sm->cwid, radio_cwid_interval_ms(sm->set.sfr_cwid), v.keyed || v.inbound_busy, now_ms)) {
		cw_start_sfr(sm, now_ms);
		return;
	}
#endif
	uint8_t state = v.inbound_busy ? RS_RX : RS_IDLE;
	if (v.keyed != sm->view.dmr.sfr_keyed || v.inbound_busy != sm->view.dmr.sfr_busy || state != sm->view.state) {
		sm->view.dmr.sfr_keyed = v.keyed;
		sm->view.dmr.sfr_busy = v.inbound_busy;
		if (state == RS_IDLE && sm->view.state == RS_RX) {
			end_reception(sm, now_ms);
		}
		sm->view.state = state;
		changed(sm);
	}
	outputs(sm);
}
#endif

#if CONFIG_DMR_TRUNK
// A key written while the channel is a trunked one whose system couldn't be used: select it again. Systems are keys,
// written apart from the channels; one that lands after the channel was selected (an editor writing the channel
// first) would otherwise stay "not set up" until another channel is selected, which a zone of one never allows.
// Through the reload a codeplug write takes (radio_sm_poll): it waits out a transmission, the hotspot or a zone write
static void t3_kv_retry(radio_sm_t *sm)
{
	if (sm->t3_tagged && radio_t3v.unavail && !sm->view.vfo && sm->have_channels) {
		sm->reload_pending = true;
	}
}
#endif

#if CONFIG_MIC_AUTO
// Mic input auto in FM transmit (mic_auto.h, radio-features.md 3.6): FM sends no voice stream to feed the loop, so the
// board's FM mic measurement does, each RADIO_FM_MIC_MS. The first reading of a transmission starts the board's meter
// and the loop's timers. Tones on the air (the burst, the roger beep, DTMF, AFSK) can reach the same input, so their
// readings are dropped
static void fm_mic_auto(radio_sm_t *sm, uint32_t now_ms)
{
	if (sm->view.state != RS_TX || sm->view.ch.mode != RADIO_MODE_FM || board.radio->fm_mic_level == NULL ||
	    !mic_auto_on()) {
		sm->fm_mic_on = false;
		return;
	}
	hal_mic_level_t level;
	if (!sm->fm_mic_on) {
		sm->fm_mic_on = true;
		sm->fm_mic_ms = now_ms;
		mic_auto_begin();
		(void)board.radio->fm_mic_level(&level);	// what it held from before the transmission is dropped
		return;
	}
	if (now_ms - sm->fm_mic_ms < RADIO_FM_MIC_MS)
		return;
	sm->fm_mic_ms = now_ms;
	unsigned n = board.radio->fm_mic_level(&level);
	bool tones = sm->view.tone_burst || sm->view.roger || sm->view.dtmf != 0 ||
		     (board.afsk != NULL && board.afsk->tx_busy != NULL && board.afsk->tx_busy());
	if (!tones)
		mic_auto_level(&level, n);
}
#endif

void radio_sm_tick(radio_sm_t *sm, uint32_t now_ms)
{
#if CONFIG_PA_LEVEL_GUIDE
	pa_trial_guard(sm, now_ms);
	if (sm->view.pa_store_held || sm->view.pa_trial == RADIO_PA_KEYED)
		return;
#endif
#if CONFIG_POSITION && (CONFIG_GPS || CONFIG_POSITION_HOST)
	position_tick(now_ms);
#endif
#if CONFIG_APRS_AFSK
	aprs_rf_retry_tick(now_ms);
#endif
	sm->led_now = now_ms;
#if CONFIG_P25_PARROT
	if (sm->p25_parrot) return;
#endif
#if CONFIG_MIC_TEST
	if (sm->mic_test) return;
#endif
	if (codeplug_kv_serial() != kv_seen) {
#if CONFIG_DMR_AES
		if (sm->dmr_running && sm->view.ch.kind == CODEPLUG_KIND_DMR_AES)
			dmr_configure(sm);
#endif
		kv_load(sm, now_ms);	// a key written (menu, debug link): its value only, without a codeplug reload
#if CONFIG_DMR_TRUNK
		t3_kv_retry(sm);
#endif
	}
#if CONFIG_FM_TX_TONES
	if (sm->burst_timed && !sm->burst_held && now_ms - sm->burst_ms >= RADIO_BURST_MIN_MS) {
		tone_burst(sm, false, 0, now_ms);
	}
#endif
#if CONFIG_MIC_AUTO
	fm_mic_auto(sm, now_ms);
#endif
#if RADIO_SM_CW
	cw_service(sm, now_ms);
#endif
#if CONFIG_DMR
	if (sm->dmr_running) {
		dmr_call_poll(now_ms);
		dmr_follow(sm, now_ms);
		one_shot_follow(sm, now_ms);
#if CONFIG_SCAN
		scan_early_service(sm, now_ms);
#endif
	}
#if CONFIG_SFR
	if (sm->sfr_rpt) {
		sfr_rpt_tick(sm, now_ms);
	} else if (sm->sfr_denied && sm->dmr_running && !sm->ptt && sm->view.state == RS_IDLE && !sfr_rpt_wait(sm)) {
		dmr_begin(sm);		// the repeater role back, between calls
		changed(sm);
	}
#endif
#if CONFIG_DMR_DATA_CORE
	data_tick(sm, now_ms);	// also off DMR: requests fail at once, ARS keeps its state. A list it starts is queued
				// to the modem at once (dmr_call_data_tx)
#endif
#if CONFIG_DMR_EMERGENCY
	emergency_tick(sm, now_ms);
#endif
#if CONFIG_DMR_TRUNK
	t3_tick(sm, now_ms);
#endif
#endif
#if CONFIG_AIR
#if CONFIG_P25
	if (sm->p25_open_tries) {
		p25_open_retry(sm, now_ms);
	}
#endif
	if (air_running()) {
		air_tick(sm, now_ms);
	}
#endif
#if CONFIG_AIR_RAW
	if (sm->bench_keyed) {
		bench_tick(sm, now_ms);
	}
#endif
	if (sm->led_timed || sm->deny_led || ptt_line_stuck()) {
		outputs(sm);	// a blink or the deny flash runs on time, not only when the state changes
	}
#if CONFIG_SATELLITE_TLE
	satellite_apply_pending(sm, now_ms);
#endif
}
