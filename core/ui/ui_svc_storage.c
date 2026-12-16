// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// The ui_svc.h calls storage-cps answers (docs/spec/settings-store.md, core/codeplug editing):
//   - settings: each UI setting is read from where it is kept across power cycles. The radio core's own settings
//     (key tones, tone volume, TX timeout, backlight time, battery saver) from radio_get_settings, which the radio
//     core saves and restores itself (ui_svc_apply sends changes there); the preferences in settings_t (brightness,
//     default squelch, hotspot allowed) directly; the DMR data service's answers (radio check, call alert, LRRP) from
//     its settings, which the radio core saves; the UI's own (reply window, mic gain, auto lock, key timing, GPS
//     options) from their settings_t fields; the position settings from the position service, which saves them.
//     Settings nobody stores yet stay in the stub's RAM table.
//   - save to channel, the permanent talk target and the factory reset: the UI task only takes a copy of what to
//     write and hands a job to the housekeeping task (storage_job_post), so the UI never waits for a flash erase. The
//     channel is written with codeplug_set_channel; the radio core re-reads it when codeplug_serial() changes. A job
//     that fails tells the UI with a UI_EV_SAVE_FAILED event (a toast).
#include <string.h>
#include "board.h"
#include "ui_svc.h"
#include "i18n.h"
#include "radio/radio.h"
#include "settings/settings.h"
#include "radio/ref_trim.h"
#include "dsp/tx_level.h"
#include "radio/digital_agc.h"
#include "radio/scan.h"
#include "storage/storage.h"
#include "crash/crash.h"
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_kv.h"
#include "radio/radio_keys.h"
#include "dmr/dmr_emergency.h"	// the emergency tone (Settings > Sound); stubs without CONFIG_DMR_EMERGENCY
#include "hal_time.h"
#include "config.h"
#include "audio/rx_agc.h"
#if CONFIG_P25_RX_SMOOTHING
#include "p25/p25Voice.h"
#endif
#if CONFIG_HOSTLINK
#include "hostlink/hostlink.h"
#endif
#if CONFIG_DMR_DATA_CORE
#include "dmr/dmr_data_api.h"
#endif
#if CONFIG_TFTP
#include "net/tftp_codeplug.h"
#endif
#if CONFIG_ZONE_SHARE
#include "dmr/zone_share_api.h"
#endif
#if CONFIG_DMR_AES
#include "codeplug/codeplug_records.h"
#include "dmr/dmrAes.h"
#endif
#if CONFIG_DMR_PRIVACY
#include "dmr/dmrPrivacy.h"
#endif
#if CONFIG_POSITION
#include "position/position.h"
#endif
#include "codeplug/codeplug_tag.h"
#if CONFIG_P25
#include "p25/p25_codeplug.h"
#include "radio/radio_p25.h"
#endif
#if CONFIG_NXDN
#include "nxdn/nxdn_codeplug.h"
#include "radio/radio_nxdn.h"
#endif
#if CONFIG_YSF
#include "ysf/ysf_codeplug.h"
#include "radio/radio_ysf.h"
#endif
#if CONFIG_DSTAR
#include "dstar/dstar_codeplug.h"
#endif
#if CONFIG_KEY_ASSIGN
#include "input/input.h"
#include "input/input_engine.h"
#include "input/keyassign.h"
#endif

// The crash report's target is a contact number in 11 spare bits (settings.h)
#if CONFIG_CRASH_REPORT
_Static_assert(CODEPLUG_CONTACTS_MAX <= 0x7FF, "the crash report's target doesn't fit settings_crash_contact");
#endif

uint32_t ui_svc_feat_storage(void)
{
	return UI_FEAT_SAVE_CHANNEL | UI_FEAT_FACTORY_RESET;
}

static uint16_t clamp16(int32_t v, int32_t lo, int32_t hi)
{
	return (uint16_t)(v < lo ? lo : v > hi ? hi : v);
}

_Static_assert(UI_HOLD_UPDOWN_SCAN == SETTINGS_HOLD_UPDOWN_SCAN && UI_HOLD_UPDOWN_FAST == SETTINGS_HOLD_UPDOWN_FAST &&
	       UI_HOLD_UPDOWN_NOTHING == SETTINGS_HOLD_UPDOWN_NOTHING, "Hold Up/Down: the UI's values are the store's");

// The UI's on / off settings kept as settings_t.ui_flags bits (0: not one of them)
static uint8_t ui_flag(uint8_t id)
{
	switch (id) {
	case UI_SET_LARGE_TEXT: return SETTINGS_UI_LARGE_TEXT;
	case UI_SET_HINTS: return SETTINGS_UI_HINTS;
	case UI_SET_MESSAGE_TONE: return SETTINGS_UI_MESSAGE_TONE;
	case UI_SET_ALIAS_SHOW: return SETTINGS_UI_ALIAS;
	case UI_SET_PTT_LOCKED: return SETTINGS_UI_PTT_LOCKED;
	case UI_SET_HEAR_ALL_DEFAULT: return SETTINGS_UI_HEAR_ALL;
#if CONFIG_DUAL_WATCH
	case UI_SET_DUAL_TALK_BACK: return SETTINGS_UI_DUAL_TALK_BACK;
#endif
	default: return 0;
	}
}

radio_view_t ui_svc_view;	// ui_svc.h

#if CONFIG_DMR_PRIVACY
// Privacy key slot 1 (settings-store.md 3.1), typed in on the radio. While privacy is on, the radio core holds the
// key in use and writes it back to slot 1 itself, so it gets the new one too (type off turns privacy off)
static void privacy_store(uint8_t type, uint32_t key)
{
	if (type >= DMR_PRIVACY_NUM_TYPES) {
		type = DMR_PRIVACY_OFF;
	}
	if (type == DMR_PRIVACY_MOTOROLA_BP && (key < 1 || key > 255)) {
		key = key == 0 ? 1 : 255;
	}
	key &= 0xFFFFu;
	settings_t *st = settings_begin();
	st->privacy_type[0] = type;
	st->privacy_key[0] = type != DMR_PRIVACY_OFF ? key : 0;
	if (type == DMR_PRIVACY_OFF && st->privacy_active == 1) {
		st->privacy_active = 0;
	}
	settings_end(hal_millis());
	radio_get_view(&ui_svc_view);
	if (ui_svc_view.dmr.privacy) {
		radio_req_dmr_privacy(type, (uint16_t)key);
	}
}
#endif

#if CONFIG_KEY_ASSIGN
static int32_t key_get(uint8_t id);
static bool key_set(uint8_t id, int32_t value);
#endif
#if CONFIG_HOME_KEYS
static int32_t home_fn_get(uint8_t id);
static bool home_fn_set(uint8_t id, int32_t value);
#endif

// A stored knob job (settings.h SETTINGS_KNOB_*): a value past the jobs reads Channel
static int32_t knob_job_of(unsigned v)
{
	return v < UI_KNOB_JOBS ? (int32_t)v : UI_KNOB_CHANNEL;
}

#if CONFIG_DMR
static bool dmr_id_post(uint32_t id);	// a job: the codeplug write is the housekeeping task's
#endif
// The settings area's key of a Settings > Sound tone row (radio_keys.h radio_tone_rows)
static uint16_t tone_row_key(uint8_t id)
{
	return id == UI_SET_CALL_END_TONE ? CODEPLUG_KEY_CALL_END_TONE : id == UI_SET_TOT_WARN_TONE ? CODEPLUG_KEY_TOT_WARN_TONE :
		id == UI_SET_BATTERY_TONE ? CODEPLUG_KEY_BATTERY_TONE : CODEPLUG_KEY_TX_DENY_TONE;
}
static bool tone_post(uint16_t key, bool on);
#if CONFIG_SIG_TONES
static bool sig_post(uint8_t id, int32_t value);	// a job: the record's write is the housekeeping task's
#endif
#if CONFIG_DMR_DATA_CORE
// The menu row of a setting kept as a key of the settings area (radio_keys.h), else 0
static uint16_t data_row_key(uint8_t id)
{
	return id == UI_SET_ARS_SERVER ? CODEPLUG_KEY_ARS_SERVER : id == UI_SET_IP_GATEWAY ? CODEPLUG_KEY_IP_GATEWAY : 0;
}
static bool data_id_post(uint16_t key, uint32_t id);	// a job too: the key's write is the housekeeping task's
#endif

// The settings the radio core holds (radio_get_settings), apart from those read from flash below: two functions, so
// the radio_settings_t of this one is not on the stack under the latter's structs (the static stack check). INT32_MIN: not
// one of these
static __attribute__((noinline)) int32_t setting_get_radio(uint8_t id)
{
	radio_settings_t rs;
	switch (id) {
	case UI_SET_KEY_TONES:
	case UI_SET_TONE_VOLUME:
	case UI_SET_TOT_S:
	case UI_SET_BACKLIGHT_S:
	case UI_SET_BATTERY_SAVER:
		radio_get_settings(&rs);
		if (id == UI_SET_KEY_TONES)
			return rs.key_beep;
		if (id == UI_SET_TONE_VOLUME)
			return (rs.beep_level + 5) / 10;
		if (id == UI_SET_TOT_S)
			return rs.tot_s;
		if (id == UI_SET_BACKLIGHT_S)	// < 0: dims, never goes off
			return rs.backlight_off_s == 0 && rs.backlight_dim_s != 0 ? -(int32_t)rs.backlight_dim_s
										    : rs.backlight_dim_s;
		return rs.rx_save != 0;
	case UI_SET_REPLY_S:
		radio_get_settings(&rs);
		return ui_svc_reply_shown(&rs);
#if CONFIG_MDC1200
	case UI_SET_MDC_ID:
	case UI_SET_MDC_WHEN:
	case UI_SET_MDC_ROGER:
		radio_get_settings(&rs);
		return id == UI_SET_MDC_ID ? rs.fm_mdc_id : id == UI_SET_MDC_WHEN ? rs.fm_mdc_when : rs.fm_mdc_roger;
#endif
#if CONFIG_VOICE_PROMPTS
	case UI_SET_VOICE_PROMPTS:
	case UI_SET_CALLSIGNS:
		radio_get_settings(&rs);
		return id == UI_SET_VOICE_PROMPTS ? rs.voice_level : rs.voice_phonetic;
#endif
#if CONFIG_SFR
	case UI_SET_SFR_RX:
		radio_get_settings(&rs);
		return rs.sfr_rx;
#endif
#if CONFIG_SFR_CWID
	case UI_SET_SFR_CWID:
		radio_get_settings(&rs);
		return rs.sfr_cwid;
#endif
#if CONFIG_DUAL_WATCH
	case UI_SET_DUAL_DELAY_MS:
		radio_get_settings(&rs);
		return rs.dual_delay_ms;
#endif
#if CONFIG_SCAN
	case UI_SET_SCAN_DELAY_MS:
		radio_get_settings(&rs);
		return rs.scan_delay_ms;
	case UI_SET_SCAN_RESUME:
		radio_get_settings(&rs);
		return rs.scan_resume;
	case UI_SET_SCAN_HOLD_S:
		radio_get_settings(&rs);
		return rs.scan_hold_s;
#endif
#if CONFIG_BCAST_FM
	case UI_SET_BCAST_STEP:
		radio_get_settings(&rs);
		return rs.bcast_step == RADIO_BCAST_STEP_100 ? 100 : 200;
#endif
#if CONFIG_SQL_TONE_HOLD
	case UI_SET_TONE_HOLD:
		radio_get_settings(&rs);
		return rs.tone_hold;
	case UI_SET_SQL_FLOOR_VHF:
	case UI_SET_SQL_FLOOR_UHF:
		radio_get_settings(&rs);	// 0 (not set) only outside On-Manual, where the row is hidden
		return rs.sql_floor_dbm[id - UI_SET_SQL_FLOOR_VHF] != 0 ? rs.sql_floor_dbm[id - UI_SET_SQL_FLOOR_VHF] :
		       RADIO_FLOOR_SEED_DBM;
#endif
	case UI_SET_TALK_PERMIT:
	case UI_SET_SCAN_TONE:
		radio_get_settings(&rs);
		return id == UI_SET_TALK_PERMIT ? rs.talk_permit : rs.scan_beep;
#if CONFIG_SIG_TONES
	case UI_SET_SIG_DMR ... UI_SET_SIG_DMR_LAST:
		radio_get_settings(&rs);
		// digital tones are local only: a stored on air or speaker + air shows as what plays, the speaker (radio_sm.c
		// sig_out)
		return rs.sig_dmr[id - UI_SET_SIG_DMR] == SIG_OUT_AIR || rs.sig_dmr[id - UI_SET_SIG_DMR] == SIG_OUT_BOTH ?
		       SIG_OUT_LOCAL : rs.sig_dmr[id - UI_SET_SIG_DMR];
	case UI_SET_SIG_FM ... UI_SET_SIG_FM_LAST:
		radio_get_settings(&rs);
		return rs.sig_fm[id - UI_SET_SIG_FM];
	case UI_SET_SIG_HZ ... UI_SET_SIG_HZ_LAST:
		radio_get_settings(&rs);
		return rs.sig_hz[(id - UI_SET_SIG_HZ) / SIG_STEPS][(id - UI_SET_SIG_HZ) % SIG_STEPS];
	case UI_SET_SIG_MS ... UI_SET_SIG_MS_LAST:
		radio_get_settings(&rs);
		return (int32_t)rs.sig_ms[(id - UI_SET_SIG_MS) / SIG_STEPS][(id - UI_SET_SIG_MS) % SIG_STEPS] * 10;
#endif
	case UI_SET_CALL_END_TONE:
	case UI_SET_TOT_WARN_TONE:
	case UI_SET_BATTERY_TONE:
	case UI_SET_TX_DENY_TONE: {
		// The keys' bits come from the radio core (no flash read here, which sat on the radio and UI tasks' deepest
		// paths)
		radio_get_settings(&rs);
		int row = radio_tone_row(tone_row_key(id));
		return row < 0 || (rs.tones_off >> row & 1u) == 0;
	}
#if CONFIG_DMR_ROAMING
	case UI_SET_ROAM_SURVEY:
	case UI_SET_ROAM_BEACON_S:
	case UI_SET_ROAM_BEACON_LEN:
	case UI_SET_ROAM_PROBE:
		radio_get_settings(&rs);
		return id == UI_SET_ROAM_SURVEY ? rs.roam_survey : id == UI_SET_ROAM_BEACON_S ? rs.roam_beacon_s :
			id == UI_SET_ROAM_BEACON_LEN ? rs.roam_beacon_len_s : rs.roam_probe;
#endif
	default:
		return INT32_MIN;
	}
}

// A setting kept in settings_t. Each case reads just its field (SETTINGS_FIELD): a whole settings_t on this frame once
// made it one of the deepest on the radio, UI and host tasks' paths (docs/dev/stack-check.md)
static __attribute__((noinline)) int32_t setting_get_flash(uint8_t id)
{
	switch (id) {
#if CONFIG_LCD_CLOCK
	case UI_SET_LCD_CLOCK:
		return (SETTINGS_FIELD(net_flags) & SETTINGS_NET_LCD_CLOCK_MASK) == SETTINGS_NET_LCD_CLOCK_SLOW;
#endif
#if CONFIG_RX_AGC
	case UI_SET_RX_AGC_DMR:
	case UI_SET_RX_AGC_P25:
	case UI_SET_RX_AGC_NXDN:
	case UI_SET_RX_AGC_YSF:
	case UI_SET_RX_AGC_M17: {
		uint8_t choice = (uint8_t)settings_read_field(settings_rx_agc_offset(ui_set_rx_agc_mode(id)), 1);
		return choice < RX_AGC_TARGETS ? choice : 0;
	}
	case UI_SET_RX_AUDIO_LEVELS:
		return SETTINGS_FIELD(rx_audio_levels) != 0;
#endif
#if CONFIG_SIGNAL_METER
	case UI_SET_RSSI_VHF:
	case UI_SET_RSSI_UHF: {
		int8_t offset = (int8_t)settings_read_field(offsetof(settings_t, rssi_correction) + id - UI_SET_RSSI_VHF, 1);
		return offset >= -20 && offset <= 20 ? offset : 0;
	}
#endif
	case UI_SET_MASTER_POWER: {
		uint8_t power = SETTINGS_FIELD(master_power);
		return power < board.power_count ? power : -1;
	}
	case UI_SET_VOLUME:
		return radio_volume_step(SETTINGS_FIELD(volume));
	case UI_SET_KNOB_WHEN_LOCKED:
		return (SETTINGS_FIELD(sound_flags) & SETTINGS_KNOB_LOCK) == 0;	// stored as the lock, shown as the knob working
	case UI_SET_HANDSET_SPK:
		return (SETTINGS_FIELD(sound_flags) & SETTINGS_SOUND_HANDSET_SPK) != 0;
	case UI_SET_BRIGHTNESS: {
		uint8_t brightness = SETTINGS_FIELD(brightness);
		return brightness >= 10 && brightness <= 100 ? brightness : 100;
	}
	case UI_SET_SQUELCH: {
		uint8_t squelch = SETTINGS_FIELD(squelch);
		return squelch <= 9 ? squelch : ui_svc_ram_get(id);
	}
#if CONFIG_SATELLITE_TLE
	case UI_SET_SAT_SQUELCH: {
		uint8_t squelch = SETTINGS_FIELD(sat_squelch);
		return squelch <= SETTINGS_SAT_SQUELCH_NORMAL ? squelch : SETTINGS_SAT_SQUELCH_OPEN;
	}
#endif
#if CONFIG_RX_EXT
	case UI_SET_RX_EXT:
		return (SETTINGS_FIELD(cp_flags) & SETTINGS_CP_RX_EXT) != 0;
#endif
	case UI_SET_HOTSPOT_AUTO:
		return SETTINGS_FIELD(hotspot_allowed) != 0;
	case UI_SET_MIC_GAIN: {
		uint8_t mic_gain = SETTINGS_FIELD(mic_gain);
		return mic_gain <= 10 ? mic_gain : 5;
	}
	case UI_SET_REF_TRIM:
		return ref_trim_clamp(SETTINGS_FIELD(ref_trim_ppb));
	case UI_SET_REF_TRIM_VHF:
		return ref_trim_clamp(SETTINGS_FIELD(ref_trim_vhf_ppb));
	case UI_SET_HOLD_UPDOWN:
		return settings_hold_updown_of(SETTINGS_FIELD(trim_flags));
	case UI_SET_CLICK_SUPPRESS:
		return (SETTINGS_FIELD(trim_flags) & SETTINGS_NO_CLICK_SUPPRESS) == 0;
	case UI_SET_KNOB_HOME:
		return knob_job_of((SETTINGS_FIELD(trim_flags) & SETTINGS_KNOB_MASK) >> SETTINGS_KNOB_SHIFT);
	case UI_SET_KNOB_STICKY:
		return (SETTINGS_FIELD(nxdn_flags) & SETTINGS_KNOB_STICKY) != 0;
	case UI_SET_KNOB_JOB:
		return knob_job_of((SETTINGS_FIELD(nxdn_flags) & SETTINGS_KNOB_JOB_MASK) >> SETTINGS_KNOB_JOB_SHIFT);
#if CONFIG_HOME_KEYS
	case UI_SET_HOME_KEYS:
		return (SETTINGS_FIELD(nxdn_flags) & SETTINGS_HOME_KEYS) != 0;
#endif
#if MENU_GRID_ICONS
	case UI_SET_MENU_LIST:
		return (SETTINGS_FIELD(nxdn_flags) & SETTINGS_MENU_LIST) != 0;
#endif
	case UI_SET_SPEAKER:
		return hal_speaker_set(board.audio, (uint8_t)((SETTINGS_FIELD(trim_flags) & SETTINGS_SPEAKER_MASK) >>
								SETTINGS_SPEAKER_SHIFT));
	case UI_SET_FM_RX_LEVEL:
		return hal_fm_rx_level(board.radio, (int)SETTINGS_FIELD(fm_rx_level) - 1);
	case UI_SET_VFO_STEP: {
		uint32_t step = SETTINGS_FIELD(vfo_step_hz);
		return step >= 1000u && step <= 1000000u ? (int32_t)(step / 10u) : 0;
	}
#if CONFIG_DUAL_WATCH
	case UI_SET_DUAL_B: {
		uint16_t dual_b = SETTINGS_FIELD(dual_b);
		uint8_t dual_state = SETTINGS_FIELD(dual_state);
		if (dual_b > UI_DUAL_B_VFO2)
			return 0;
		return dual_b | ((dual_state & SETTINGS_DUAL_ON) ? UI_DUAL_ON : 0) |
		       ((dual_state & SETTINGS_DUAL_B_SEL) ? UI_DUAL_B_SEL : 0);
	}
#endif
	case UI_SET_AUTO_LOCK_S:
		return SETTINGS_FIELD(auto_lock_s);
	case UI_SET_LONG_PRESS_MS: {
		uint16_t ms = SETTINGS_FIELD(long_press_ms);
		return ms != 0 ? ms : ui_svc_ram_get(id);
	}
	case UI_SET_REPEAT_MS: {
		uint16_t ms = SETTINGS_FIELD(repeat_ms);
		return ms != 0 ? ms : ui_svc_ram_get(id);
	}
	case UI_SET_GPS:
		return SETTINGS_FIELD(gps) != 0;
#if CONFIG_GPS && CONFIG_BEEP
	case UI_SET_GPS_FIX_BEEP:
		return (SETTINGS_FIELD(sound_flags) & SETTINGS_GPS_FIX_BEEP) != 0;
#endif
	case UI_SET_BLUETOOTH:
		return (SETTINGS_FIELD(sound_flags) & SETTINGS_BT_OFF) == 0;
	case UI_SET_POS_FORMAT: {
		uint8_t format = SETTINGS_FIELD(pos_format);
		return format <= UI_POS_FORMAT_MAX ? format : UI_POS_DEGREES;
	}
	case UI_SET_POS_SEND_S:
		return SETTINGS_FIELD(pos_send_s);
	case UI_SET_LANGUAGE:
		return (int32_t)((uint8_t)SETTINGS_FIELD(lang[0]) << 8 | (uint8_t)SETTINGS_FIELD(lang[1]));
#if CONFIG_SCAN
	case UI_SET_SCAN_DISPLAY:
		return SETTINGS_FIELD(scan_last_caller);
#endif
	case UI_SET_LARGE_TEXT:
	case UI_SET_HINTS:
	case UI_SET_MESSAGE_TONE:
	case UI_SET_ALIAS_SHOW:
	case UI_SET_PTT_LOCKED:
	case UI_SET_HEAR_ALL_DEFAULT:
#if CONFIG_DUAL_WATCH
	case UI_SET_DUAL_TALK_BACK:
#endif
		return (SETTINGS_FIELD(ui_flags) & ui_flag(id)) != 0;
	case UI_SET_VIBRATE:
		return (SETTINGS_FIELD(ui_flags) & SETTINGS_UI_NO_VIBRATE) == 0;
	case UI_SET_THEME:
		return settings_theme_of(SETTINGS_FIELD(theme));
	case UI_SET_ACCENT:
		return SETTINGS_FIELD(accent) & SETTINGS_ACCENT_COLOR;
	case UI_SET_STRIP:
		return (SETTINGS_FIELD(accent) & SETTINGS_ACCENT_PLAIN) == 0;
	case UI_SET_UPDOWN_HOME:
		return settings_updown_home_of(SETTINGS_FIELD(updown_home));
	case UI_SET_P25_ID_LOOKUP:
		return CONFIG_P25_ID_LOOKUP && (SETTINGS_FIELD(caller_flags) & SETTINGS_CALLER_P25_DMR) != 0;
	case UI_SET_P25_RX_SMOOTHING:
		return CONFIG_P25_RX_SMOOTHING && (SETTINGS_FIELD(caller_flags) & SETTINGS_P25_RX_SMOOTHING) != 0;
	case UI_SET_LABEL_FIRST:
		return (SETTINGS_FIELD(updown_home) & SETTINGS_HOME_LABEL_FIRST) != 0;
	case UI_SET_LOW_BATTERY:
		return SETTINGS_FIELD(low_batt_pct);
	case UI_SET_AUTO_OFF_MIN:
		return SETTINGS_FIELD(auto_off_min);
	case UI_SET_EMERGENCY_TONE: {
		dmr_emergency_settings_t es;
		dmr_emergency_get_settings(&es);
		return es.rx_tone;
	}
	case UI_SET_TFTP_WRITE:
		return (SETTINGS_FIELD(net_flags) & SETTINGS_NET_TFTP_NO_WRITE) == 0;
#if CONFIG_ZONE_SHARE
	case UI_SET_ZONE_OFFERS:
		return settings_zs_accept_of(SETTINGS_FIELD(zs_offers));
#endif
#if CONFIG_DMR
	case UI_SET_DMR_ID:
		return (int32_t)codeplug_dmr_id();
#endif
	case UI_SET_NOISE_REDUCTION:
		return (SETTINGS_FIELD(accent) & SETTINGS_AUDIO_NO_NOISE_REDUCTION) == 0;
	case UI_SET_MIC_AGC:
		return (SETTINGS_FIELD(accent) & SETTINGS_AUDIO_AGC) != 0;
	case UI_SET_AGC_RX_AUTO:
		return (SETTINGS_FIELD(agc_manual) & SETTINGS_AGC_RX_MANUAL) == 0;
	case UI_SET_AGC_TX_AUTO:
		return (SETTINGS_FIELD(agc_manual) & SETTINGS_AGC_TX_MANUAL) == 0;
	case UI_SET_TX_LEVEL_P25:
		return dagc_tx_p25_stored(SETTINGS_FIELD(tx_level_p25), board.tx_level_default_db);
	case UI_SET_TX_LEVEL_NXDN:
		return dagc_tx_nxdn_stored(SETTINGS_FIELD(tx_level_nxdn), SETTINGS_FIELD(tx_level_dmr));
#if CONFIG_YSF
	case UI_SET_YSF_VOICE:
	case UI_SET_YSF_NARROW: {
		radio_vfo_memory_t memory;
		if (radio_get_selected_vfo_memory(RADIO_MODE_YSF, &memory) != 0)
			return id == UI_SET_YSF_VOICE ? memory.air.ysf.voice : memory.air.ysf.narrow;
		uint8_t flags = SETTINGS_FIELD(ysf_vfo);
		return id == UI_SET_YSF_VOICE ? flags & SETTINGS_YSF_VOICE : (flags & SETTINGS_YSF_NARROW) != 0;
	}
#endif
#if CONFIG_M17
	case UI_SET_M17_CAN:
	case UI_SET_M17_HEAR_ANY: {
		radio_vfo_memory_t memory;
		if (radio_get_selected_vfo_memory(RADIO_MODE_M17, &memory) != 0)
			return id == UI_SET_M17_CAN ? memory.air.m17.can : memory.air.m17.hear_any;
		uint8_t flags = SETTINGS_FIELD(m17_vfo);
		return id == UI_SET_M17_CAN ? flags & SETTINGS_M17_CAN : (flags & SETTINGS_M17_HEAR_ANY) != 0;
	}
	case UI_SET_TX_LEVEL_M17:
		return dagc_tx_m17_stored(SETTINGS_FIELD(tx_level_m17));
#endif
#if CONFIG_P25
	case UI_SET_P25_NAC:
	case UI_SET_P25_TG: {
		radio_vfo_memory_t memory;
		bool copied = radio_get_selected_vfo_memory(RADIO_MODE_P25, &memory) != 0;
		const radio_p25_settings_t *p = &memory.air.p25;
		if (id == UI_SET_P25_NAC)
			return copied ? p->tx_nac : SETTINGS_FIELD(p25_nac);
		return copied && !p->unit_call ? (int32_t)p->tx_dst : SETTINGS_FIELD(p25_tg);
	}
#endif
#if CONFIG_NXDN
	case UI_SET_NXDN_RATE:
	case UI_SET_NXDN_RX_RAN:
	case UI_SET_NXDN_TX_RAN:
	case UI_SET_NXDN_TG: {
		radio_vfo_memory_t memory;
		bool copied = radio_get_selected_vfo_memory(RADIO_MODE_NXDN, &memory) != 0;
		const radio_nxdn_settings_t *n = &memory.air.nxdn.settings;
		if (id == UI_SET_NXDN_RATE)
			return copied ? n->rate9600 : (SETTINGS_FIELD(nxdn_flags) & SETTINGS_NXDN_9600) != 0;
		if (id == UI_SET_NXDN_RX_RAN)
			return copied ? n->rx_ran : SETTINGS_FIELD(nxdn_rx_ran);
		if (id == UI_SET_NXDN_TX_RAN)
			return copied ? n->tx_ran : SETTINGS_FIELD(nxdn_tx_ran);
		return copied && !n->unit_call ? n->tx_dst : SETTINGS_FIELD(nxdn_tg);
	}
#endif
#if CONFIG_TX_MIC_LIMITER
	case UI_SET_TX_LEVEL_DMR:
	case UI_SET_TX_LEVEL_YSF: {
		uint8_t c = id == UI_SET_TX_LEVEL_DMR ? SETTINGS_FIELD(tx_level_dmr) : SETTINGS_FIELD(tx_level_ysf);
		return c < TX_LEVEL_CHOICES ? c : 0;
	}
	case UI_SET_MIC_INPUT: {
		int8_t v = (int8_t)SETTINGS_FIELD(mic_input);
		return v >= HAL_MIC_INPUT_MIN && v <= HAL_MIC_INPUT_MAX ? v - HAL_MIC_INPUT_DEFAULT : 0;
	}
#endif
#if CONFIG_MIC_AUTO
	case UI_SET_MIC_AUTO:
		return (SETTINGS_FIELD(mic_auto) & SETTINGS_MIC_AUTO_ON) != 0;
#endif
#if CONFIG_DMR_PRIVACY
	case UI_SET_PRIVACY_TYPE: {
		uint8_t type = SETTINGS_FIELD(privacy_type[0]);
		return type < DMR_PRIVACY_NUM_TYPES ? type : DMR_PRIVACY_OFF;
	}
	case UI_SET_PRIVACY_KEY:
		return (int32_t)(SETTINGS_FIELD(privacy_key[0]) & 0xFFFFu);
	case UI_SET_PRIVACY_ON:
		return SETTINGS_FIELD(privacy_active) != 0;
#endif
#if CONFIG_DMR_DATA_CORE
	case UI_SET_CHECK_REPLY:
	case UI_SET_ALERT_ANSWER:
	case UI_SET_POS_REPLY:
	case UI_SET_ARS_SERVER:
	case UI_SET_IP_GATEWAY: {
		dmrDataSettings_t ds;
		dmr_data_get_settings(&ds);
		if (data_row_key(id) != 0) {
			const codeplug_key_row_t *k = codeplug_keys_find(radio_keys, RADIO_KEYS_N, data_row_key(id));
			return k != NULL ? (int32_t)codeplug_keys_field(k, &ds) : 0;
		}
		return id == UI_SET_CHECK_REPLY ? ds.radioCheckReply : id == UI_SET_ALERT_ANSWER ? ds.callAlertAck :
			ds.lrrpReply;
	}
#endif
	case UI_SET_MSG_FORMAT:
#if CONFIG_DMR_SMS
		{
			dmrDataSettings_t ds;
			dmr_data_get_settings(&ds);
			return ds.smsFormat;
		}
#else
		return 2;
#endif
#if CONFIG_CRASH_REPORT
	case UI_SET_CRASH_MODE: {
		uint8_t mode = settings_crash_mode_of(SETTINGS_FIELD(accent));
		return mode <= UI_CRASH_SEND_AUTO ? mode : UI_CRASH_SEND_OFF;
	}
	case UI_SET_CRASH_CONTACT:
		return settings_crash_contact_of(SETTINGS_FIELD(theme), SETTINGS_FIELD(updown_home));
#endif
#if CONFIG_USB_NETWORK && CONFIG_HOSTLINK
	case UI_SET_USB_BOOT_NET:
		return SETTINGS_FIELD(usb_mode) == 1;
	case UI_SET_PC_ENDPOINT:
		return (SETTINGS_FIELD(net_flags) & SETTINGS_NET_PASSTHROUGH) != 0;
	case UI_SET_USB_FIXED_LINK:
		return (SETTINGS_FIELD(net_flags) & SETTINGS_NET_FIXED_LINK) != 0;
#endif
#if CONFIG_POSITION
	case UI_SET_POS_SOURCE:
	case UI_SET_POS_FIXED_LAT:
	case UI_SET_POS_FIXED_LON:
	case UI_SET_POS_DMR_CALLS:
	case UI_SET_POS_YSF_CALLS: {
		position_cfg_t pc;
		position_get_cfg(&pc);
		return id == UI_SET_POS_SOURCE ? pc.pref : id == UI_SET_POS_YSF_CALLS ? pc.ysf_pos :
		       id == UI_SET_POS_FIXED_LAT ? pc.fix_lat : id == UI_SET_POS_FIXED_LON ? pc.fix_lon : pc.dmr_gps;
	}
#endif
	default:
		return ui_svc_ram_get(id);
	}
}

int32_t ui_svc_setting_get(uint8_t id)
{
#if CONFIG_KEY_ASSIGN
	if (id >= UI_SET_KEY_FIRST && id <= UI_SET_KEY_LAST) {	// not under setting_get_flash's frame: key_apply is deep
		return key_get(id);
	}
#endif
#if CONFIG_HOME_KEYS
	if (ui_home_fn_slot(id) >= 0) {
		return home_fn_get(id);
	}
#endif
	int32_t val = setting_get_radio(id);
	return val != INT32_MIN ? val : setting_get_flash(id);
}

#if CONFIG_NXDN
// The NXDN radio default (settings.h): stored, and into the radio's RAM settings at once. Read, change, write: the
// fields the default doesn't hold (unit ID, group squelch, emergency) stay as they are, and a change of rate or RAN
// keeps a temporary talk target. A debug link change between the read and the write is lost (accepted: a tool's)
static bool nxdn_default_set(uint8_t id, int32_t value)
{
	if (id == UI_SET_NXDN_RATE ? (value != 0 && value != 1) :
	    id == UI_SET_NXDN_TG ? (value <= 0 || (value > (int32_t)SETTINGS_NXDN_TG_MAX &&
						 value != (int32_t)SETTINGS_NXDN_TG_ALL)) :
	    (value < 0 || value > (int32_t)SETTINGS_NXDN_RAN_MAX))
		return false;
	if (id == UI_SET_NXDN_RATE && (radio_nxdn_fit(value != 0) & (AIR_FIT_RX | AIR_FIT_TX)) == 0)
		return false;	// the board's provider runs nothing at this rate
	radio_nxdn_settings_t n = { 0 };
	uint32_t target = radio_get_selected_vfo_memory(RADIO_MODE_NXDN, NULL);
	settings_t *st = target != 0 ? NULL : settings_begin();
	uint16_t fields;
	switch (id) {
	case UI_SET_NXDN_RATE:
		if (st != NULL)
			st->nxdn_flags = (uint8_t)(value ? st->nxdn_flags | SETTINGS_NXDN_9600 : st->nxdn_flags & ~SETTINGS_NXDN_9600);
		n.rate9600 = value != 0;
		fields = RADIO_AIR_FIELD(radio_nxdn_settings_t, rate9600);
		break;
	case UI_SET_NXDN_RX_RAN:
		if (st != NULL)
			st->nxdn_rx_ran = (uint8_t)value;
		n.rx_ran = (uint8_t)value;
		fields = RADIO_AIR_FIELD(radio_nxdn_settings_t, rx_ran);
		break;
	case UI_SET_NXDN_TX_RAN:
		if (st != NULL)
			st->nxdn_tx_ran = (uint8_t)value;
		n.tx_ran = (uint8_t)value;
		fields = RADIO_AIR_FIELD(radio_nxdn_settings_t, tx_ran);
		break;
	default:	// the talk group: what PTT calls from now on, a temporary target or unit call replaced
		if (st != NULL)
			st->nxdn_tg = (uint16_t)value;
		n.tx_dst = (uint16_t)value;
		n.unit_call = false;
		fields = RADIO_AIR_FIELD(radio_nxdn_settings_t, tx_dst) | RADIO_AIR_FIELD(radio_nxdn_settings_t, unit_call);
		break;
	}
	if (st != NULL)
		settings_end(hal_millis());
	radio_req_nxdn_settings(&n, target, fields | RADIO_AIR_SELECTED);
	return true;
}
#endif

#if CONFIG_P25
// The P25 radio default (settings.h, ADR 009 4): stored, and into the radio's RAM settings at once, as NXDN's. The NAC
// is sent and received; the talk group replaces a temporary target or unit call
static bool p25_default_set(uint8_t id, int32_t value)
{
	if (id == UI_SET_P25_NAC ? value < 0 || value > (int32_t)SETTINGS_P25_NAC_MAX : value < 1 || value > 0xFFFF)
		return false;
	radio_p25_settings_t p = { 0 };
	uint32_t target = radio_get_selected_vfo_memory(RADIO_MODE_P25, NULL);
	settings_t *st = target != 0 ? NULL : settings_begin();
	uint16_t fields;
	if (id == UI_SET_P25_NAC) {
		if (st != NULL)
			st->p25_nac = (uint16_t)value;
		p.rx_nac = p.tx_nac = (uint16_t)value;
		fields = RADIO_AIR_FIELD(radio_p25_settings_t, rx_nac) | RADIO_AIR_FIELD(radio_p25_settings_t, tx_nac);
	} else {
		if (st != NULL)
			st->p25_tg = (uint16_t)value;
		p.tx_dst = (uint32_t)value;
		p.unit_call = false;
		fields = RADIO_AIR_FIELD(radio_p25_settings_t, tx_dst) | RADIO_AIR_FIELD(radio_p25_settings_t, unit_call);
	}
	if (st != NULL)
		settings_end(hal_millis());
	radio_req_p25_settings(&p, target, fields | RADIO_AIR_SELECTED);
	return true;
}
#endif

#if CONFIG_YSF
// The VFO in YSF (settings_t ysf_vfo): stored, and into the radio's RAM settings at once (DG-IDs kept). VW is stored
// in a build without it too, so a codeplug-wide choice survives; the radio sends DN there (radio_ysf params)
static bool ysf_vfo_set(uint8_t id, int32_t value)
{
	if (id == UI_SET_YSF_VOICE ? value < YSF_CP_VOICE_DN || value > YSF_CP_VOICE_VD1 : value != 0 && value != 1)
		return false;
	radio_ysf_settings_t y = { 0 };
	uint32_t target = radio_get_selected_vfo_memory(RADIO_MODE_YSF, NULL);
	settings_t *st = target != 0 ? NULL : settings_begin();
	uint16_t fields;
	if (id == UI_SET_YSF_VOICE) {
		if (st != NULL)
			st->ysf_vfo = (uint8_t)((st->ysf_vfo & ~SETTINGS_YSF_VOICE) | (uint8_t)value);
		y.voice = (uint8_t)value;
		fields = RADIO_AIR_FIELD(radio_ysf_settings_t, voice);
	} else {
		if (st != NULL)
			st->ysf_vfo = (uint8_t)(value ? st->ysf_vfo | SETTINGS_YSF_NARROW : st->ysf_vfo & ~SETTINGS_YSF_NARROW);
		y.narrow = value != 0;
		fields = RADIO_AIR_FIELD(radio_ysf_settings_t, narrow);
	}
	if (st != NULL)
		settings_end(hal_millis());
	radio_req_ysf_settings(&y, target, fields | RADIO_AIR_SELECTED);
	return true;
}
#endif

#if CONFIG_M17
// The VFO in M17 (settings_t m17_vfo): stored, and into the radio's RAM settings at once (the destination kept)
static bool m17_vfo_set(uint8_t id, int32_t value)
{
	if (id == UI_SET_M17_CAN ? value < 0 || value > (int32_t)M17_CP_CAN_MAX : value != 0 && value != 1)
		return false;
	radio_m17_settings_t m = { 0 };
	uint32_t target = radio_get_selected_vfo_memory(RADIO_MODE_M17, NULL);
	settings_t *st = target != 0 ? NULL : settings_begin();
	uint16_t fields;
	if (id == UI_SET_M17_CAN) {
		if (st != NULL)
			st->m17_vfo = (uint8_t)((st->m17_vfo & ~SETTINGS_M17_CAN) | (uint8_t)value);
		m.can = (uint8_t)value;
		fields = RADIO_AIR_FIELD(radio_m17_settings_t, can);
	} else {
		if (st != NULL)
			st->m17_vfo = (uint8_t)(value ? st->m17_vfo | SETTINGS_M17_HEAR_ANY : st->m17_vfo & ~SETTINGS_M17_HEAR_ANY);
		m.hear_any = value != 0;
		fields = RADIO_AIR_FIELD(radio_m17_settings_t, hear_any);
	}
	if (st != NULL)
		settings_end(hal_millis());
	radio_req_m17_settings(&m, target, fields | RADIO_AIR_SELECTED);
	return true;
}

void ui_svc_m17_dest(char out[M17_CP_DEST_LEN + 1])
{
	radio_vfo_memory_t memory;
	if (radio_get_selected_vfo_memory(RADIO_MODE_M17, &memory) != 0) {
		memcpy(out, memory.air.m17.dest, sizeof memory.air.m17.dest);
		return;
	}
	uint8_t b[M17_CP_CHAN_LEN];
	m17_chan_t c;

	b[0] = 0;
	for (unsigned i = 0; i < M17_CP_DEST_LEN; i++)
		b[1 + i] = (uint8_t)settings_read_field(offsetof(settings_t, m17_dest) + i, 1);
	m17_chan_decode(b, sizeof b, &c);
	memcpy(out, c.dest, sizeof c.dest);
}

bool ui_svc_set_m17_dest(const char *dest)
{
	char d[M17_CP_DEST_LEN + 1];
	size_t n = strnlen(dest, sizeof d);

	if (n >= sizeof d)
		return false;
	for (size_t i = 0; i <= n; i++)
		d[i] = dest[i] >= 'a' && dest[i] <= 'z' ? (char)(dest[i] - 'a' + 'A') : dest[i];
	while (n > 0 && d[n - 1] == ' ')
		d[--n] = '\0';
	if (strcmp(d, "ALL") == 0 || strcmp(d, "@ALL") == 0)
		d[n = 0] = '\0';
	if (!m17_dest_ok(d))
		return false;
	radio_m17_settings_t m = { 0 };
	uint32_t target = radio_get_selected_vfo_memory(RADIO_MODE_M17, NULL);
	if (target == 0) {
		settings_t *st = settings_begin();
		memset(st->m17_dest, ' ', sizeof st->m17_dest);
		memcpy(st->m17_dest, d, n);
		settings_end(hal_millis());
	}
	memcpy(m.dest, d, n + 1);
	radio_req_m17_settings(&m, target, RADIO_AIR_FIELD(radio_m17_settings_t, dest) | RADIO_AIR_SELECTED);
	return true;
}
#endif

bool ui_svc_setting_set(uint8_t id, int32_t value)
{
	settings_t *st;
#if CONFIG_KEY_ASSIGN
	if (id >= UI_SET_KEY_FIRST && id <= UI_SET_KEY_LAST) {
		return key_set(id, value);
	}
#endif
#if CONFIG_HOME_KEYS
	if (ui_home_fn_slot(id) >= 0) {
		return home_fn_set(id, value);
	}
#endif
	switch (id) {
#if CONFIG_LCD_CLOCK
	case UI_SET_LCD_CLOCK:
		if (value != 0 && value != 1) return false;
		if (board.display == NULL || board.display->set_clock_slow == NULL) return false;
		st = settings_begin();
		st->net_flags = (uint8_t)((st->net_flags & ~SETTINGS_NET_LCD_CLOCK_MASK) |
					(value ? SETTINGS_NET_LCD_CLOCK_SLOW : 0));
		settings_end(hal_millis());
		board.display->set_clock_slow(value != 0);
		return true;
#endif
#if CONFIG_RX_AGC
	case UI_SET_RX_AGC_DMR:
	case UI_SET_RX_AGC_P25:
	case UI_SET_RX_AGC_NXDN:
	case UI_SET_RX_AGC_YSF:
	case UI_SET_RX_AGC_M17: {
		uint8_t mode = (uint8_t)ui_set_rx_agc_mode(id);
		uint8_t choice = value >= 0 && value < (int32_t)RX_AGC_TARGETS ? (uint8_t)value : 0;
		st = settings_begin();
		settings_set_rx_agc(st, mode, choice);
		bool manual = (st->agc_manual & SETTINGS_AGC_RX_MANUAL) != 0;
		settings_end(hal_millis());
		rx_agc_configure((rx_agc_mode_t)mode, dagc_rx(manual, choice, board.rx_agc_default_db));
		return true;
	}
	case UI_SET_AGC_RX_AUTO: {	// every mode's choice in force changes with it
		uint8_t stored[RX_AGC_MODES];
		st = settings_begin();
		st->agc_manual = (uint8_t)(value != 0 ? st->agc_manual & ~SETTINGS_AGC_RX_MANUAL :
					   st->agc_manual | SETTINGS_AGC_RX_MANUAL);
		for (unsigned mode = 0; mode < RX_AGC_MODES; mode++)
			stored[mode] = settings_rx_agc(st, mode);
		settings_end(hal_millis());
		for (unsigned mode = 0; mode < RX_AGC_MODES; mode++)
			rx_agc_configure((rx_agc_mode_t)mode, dagc_rx(value == 0, stored[mode], board.rx_agc_default_db));
		return true;
	}
	case UI_SET_RX_AUDIO_LEVELS:
		st = settings_begin();
		st->rx_audio_levels = value != 0;
		settings_end(hal_millis());
		return true;
#endif
	case UI_SET_KEY_TONES:
	case UI_SET_TONE_VOLUME:
	case UI_SET_TOT_S:
	case UI_SET_BACKLIGHT_S:
	case UI_SET_BATTERY_SAVER:
	case UI_SET_REPLY_S:
	case UI_SET_TALK_PERMIT:
	case UI_SET_SCAN_TONE:
#if !CONFIG_SIG_TONES
	case UI_SET_SIG_DMR ... UI_SET_SIG_STEP:	// nothing to set in this build (the menu has no row)
#endif
#if CONFIG_SFR
	case UI_SET_SFR_RX:
#endif
#if CONFIG_SFR_CWID
	case UI_SET_SFR_CWID:
#endif
#if CONFIG_DUAL_WATCH
	case UI_SET_DUAL_DELAY_MS:
#endif
#if CONFIG_BCAST_FM
	case UI_SET_BCAST_STEP:
#endif
#if CONFIG_SQL_TONE_HOLD
	case UI_SET_TONE_HOLD:
	case UI_SET_SQL_FLOOR_VHF:
	case UI_SET_SQL_FLOOR_UHF:
#endif
#if CONFIG_DMR_ROAMING
	case UI_SET_ROAM_SURVEY:
	case UI_SET_ROAM_BEACON_S:
	case UI_SET_ROAM_BEACON_LEN:
	case UI_SET_ROAM_PROBE:
#endif
		return true;	// ui_svc_apply hands it to the radio core, which saves it
#if CONFIG_MDC1200
	case UI_SET_MDC_ID:	// as those, in range only
		return value >= 0 && value <= 0xFFFF;
	case UI_SET_MDC_WHEN:
		return value >= 0 && value <= (int32_t)SETTINGS_MDC_WHEN_MASK;
	case UI_SET_MDC_ROGER:
		return value == 0 || value == 1;
#endif
#if CONFIG_VOICE_PROMPTS
	case UI_SET_VOICE_PROMPTS:	// as those, in range only
		return value >= 0 && value <= (int32_t)SETTINGS_VOICE_LEVEL;
	case UI_SET_CALLSIGNS:
		return value == 0 || value == 1;
#endif
#if CONFIG_SCAN
	case UI_SET_SCAN_DISPLAY:
		if (value != 0 && value != 1)
			return false;
		st = settings_begin();
		st->scan_last_caller = (uint8_t)value;
		settings_end(hal_millis());
		return true;
	case UI_SET_SCAN_DELAY_MS:	// as those, in range only: the menu offers 1 to 15 s, a value past the most is refused
		return value >= 0 && value <= (int32_t)RADIO_SCAN_DELAY_MAX_MS;
	case UI_SET_SCAN_RESUME:
		return value >= SCAN_RESUME_TIME && value <= SCAN_RESUME_STOP;
	case UI_SET_SCAN_HOLD_S:
		return value >= 0 && value <= (int32_t)RADIO_SCAN_HOLD_MAX_S;
#endif
	case UI_SET_LARGE_TEXT:
	case UI_SET_HINTS:
	case UI_SET_MESSAGE_TONE:
	case UI_SET_ALIAS_SHOW:
	case UI_SET_PTT_LOCKED:
	case UI_SET_HEAR_ALL_DEFAULT:
#if CONFIG_DUAL_WATCH
	case UI_SET_DUAL_TALK_BACK:
#endif
		st = settings_begin();
		st->ui_flags = (uint8_t)(value != 0 ? st->ui_flags | ui_flag(id) : st->ui_flags & ~ui_flag(id));
		settings_end(hal_millis());
		return true;
	case UI_SET_LABEL_FIRST:
		st = settings_begin();
		st->updown_home = (uint8_t)(value != 0 ? st->updown_home | SETTINGS_HOME_LABEL_FIRST :
					    st->updown_home & ~SETTINGS_HOME_LABEL_FIRST);
		settings_end(hal_millis());
		return true;
	case UI_SET_VIBRATE:
		st = settings_begin();
		st->ui_flags = (uint8_t)(value != 0 ? st->ui_flags & ~SETTINGS_UI_NO_VIBRATE :
					 st->ui_flags | SETTINGS_UI_NO_VIBRATE);
		settings_end(hal_millis());
		return true;
	case UI_SET_BLUETOOTH:
		st = settings_begin();
		st->sound_flags = (uint8_t)(value == 0 ? st->sound_flags | SETTINGS_BT_OFF : st->sound_flags & ~SETTINGS_BT_OFF);
		settings_end(hal_millis());
		return true;
	case UI_SET_THEME:
	case UI_SET_ACCENT:
	case UI_SET_STRIP:
	case UI_SET_UPDOWN_HOME:
	case UI_SET_LOW_BATTERY:
	case UI_SET_AUTO_OFF_MIN:
		st = settings_begin();
		if (id == UI_SET_THEME) {
			st->theme = (uint8_t)((st->theme & ~SETTINGS_SMALL_MASK) | clamp16(value, 0, 3));
		} else if (id == UI_SET_ACCENT) {
			st->accent = (uint8_t)((st->accent & ~SETTINGS_ACCENT_COLOR) |
					       clamp16(value, 0, SETTINGS_ACCENT_COLOR));
		} else if (id == UI_SET_STRIP) {
			st->accent = (uint8_t)(value ? st->accent & ~SETTINGS_ACCENT_PLAIN : st->accent | SETTINGS_ACCENT_PLAIN);
		} else if (id == UI_SET_UPDOWN_HOME) {
			st->updown_home = (uint8_t)((st->updown_home & ~SETTINGS_SMALL_MASK) | clamp16(value, 0, 2));
		} else if (id == UI_SET_LOW_BATTERY) {
			st->low_batt_pct = (uint8_t)clamp16(value, 0, 50);
		} else {
			st->auto_off_min = clamp16(value, 0, 24u * 60u);
		}
		settings_end(hal_millis());
		return true;
#if CONFIG_DMR_PRIVACY
	case UI_SET_PRIVACY_TYPE:
		privacy_store((uint8_t)clamp16(value, 0, DMR_PRIVACY_NUM_TYPES - 1),
			      (uint32_t)ui_svc_setting_get(UI_SET_PRIVACY_KEY));
		return true;
	case UI_SET_PRIVACY_KEY:
		privacy_store((uint8_t)ui_svc_setting_get(UI_SET_PRIVACY_TYPE), (uint32_t)clamp16(value, 0, 0xFFFF));
		return true;
	case UI_SET_PRIVACY_ON: {
		// To the radio (which finds the key, and writes privacy_active itself when it next saves), and stored now
		// so the row reads back at once
		if (!ui_svc_privacy(value != 0))
			return false;
		st = settings_begin();
		st->privacy_active = value != 0 ? 1 : 0;
		settings_end(hal_millis());
		return true;
	}
#endif
#if CONFIG_CRASH_REPORT
	case UI_SET_CRASH_MODE:
	case UI_SET_CRASH_CONTACT:
		st = settings_begin();
		if (id == UI_SET_CRASH_MODE)
			settings_set_crash_mode(st, (uint8_t)clamp16(value, UI_CRASH_SEND_OFF, UI_CRASH_SEND_AUTO));
		else
			settings_set_crash_contact(st, clamp16(value, 0, CODEPLUG_CONTACTS_MAX));
		settings_end(hal_millis());
		return true;
#endif
#if CONFIG_SIGNAL_METER
	case UI_SET_RSSI_VHF:
	case UI_SET_RSSI_UHF:
		if (value < -20 || value > 20)
			return false;
		st = settings_begin();
		st->rssi_correction[id - UI_SET_RSSI_VHF] = (int8_t)value;
		settings_end(hal_millis());
		return true;
#endif
	case UI_SET_MASTER_POWER:
		if (value < -1 || value >= board.power_count)
			return false;
		st = settings_begin();
		st->master_power = value < 0 ? SETTINGS_UNSET8 : (uint8_t)value;
		settings_end(hal_millis());
		radio_req_reload();
		return true;
	case UI_SET_REF_TRIM:
		st = settings_begin();
		st->ref_trim_ppb = ref_trim_clamp(value);
		settings_end(hal_millis());
		return true;
	case UI_SET_REF_TRIM_VHF:
		st = settings_begin();
		st->ref_trim_vhf_ppb = ref_trim_clamp(value);
		st->trim_flags |= SETTINGS_TRIM_VHF;
		settings_end(hal_millis());
		return true;
	case UI_SET_HOLD_UPDOWN:
		if (value < 0 || value > (int32_t)SETTINGS_HOLD_UPDOWN_NOTHING)
			return false;
		st = settings_begin();
		st->trim_flags = (uint8_t)((st->trim_flags & ~SETTINGS_HOLD_UPDOWN_MASK) |
					   ((uint8_t)value << SETTINGS_HOLD_UPDOWN_SHIFT));
		settings_end(hal_millis());
		return true;
	case UI_SET_CLICK_SUPPRESS:
		st = settings_begin();
		st->trim_flags = (uint8_t)(value != 0 ? (st->trim_flags & ~SETTINGS_NO_CLICK_SUPPRESS) :
						      (st->trim_flags | SETTINGS_NO_CLICK_SUPPRESS));
		settings_end(hal_millis());
		return true;
	case UI_SET_KNOB_HOME:
		if (value < 0 || value >= UI_KNOB_JOBS)
			return false;
		st = settings_begin();
		st->trim_flags = (uint8_t)((st->trim_flags & ~SETTINGS_KNOB_MASK) | ((unsigned)value << SETTINGS_KNOB_SHIFT));
		settings_end(hal_millis());
		return true;
	case UI_SET_KNOB_STICKY:
		st = settings_begin();
		st->nxdn_flags = (uint8_t)(value ? st->nxdn_flags | SETTINGS_KNOB_STICKY : st->nxdn_flags & ~SETTINGS_KNOB_STICKY);
		settings_end(hal_millis());
		return true;
	case UI_SET_KNOB_JOB:
		if (value < 0 || value >= UI_KNOB_JOBS)
			return false;
		st = settings_begin();
		st->nxdn_flags = (uint8_t)((st->nxdn_flags & ~SETTINGS_KNOB_JOB_MASK) |
					   ((unsigned)value << SETTINGS_KNOB_JOB_SHIFT));
		settings_end(hal_millis());
		return true;
#if CONFIG_HOME_KEYS
	case UI_SET_HOME_KEYS:
		st = settings_begin();
		st->nxdn_flags = (uint8_t)(value ? st->nxdn_flags | SETTINGS_HOME_KEYS : st->nxdn_flags & ~SETTINGS_HOME_KEYS);
		settings_end(hal_millis());
		return true;
#endif
#if MENU_GRID_ICONS
	case UI_SET_MENU_LIST:
		st = settings_begin();
		st->nxdn_flags = (uint8_t)(value ? st->nxdn_flags | SETTINGS_MENU_LIST : st->nxdn_flags & ~SETTINGS_MENU_LIST);
		settings_end(hal_millis());
		return true;
#endif
	case UI_SET_SPEAKER:
		if (value <= 0 || value > SPEAKER_ALL || hal_speaker_set(board.audio, (uint8_t)value) != (uint8_t)value)
			return false;	// empty, or a speaker this radio doesn't have
		st = settings_begin();
		st->trim_flags = (uint8_t)((st->trim_flags & ~SETTINGS_SPEAKER_MASK) | ((uint8_t)value << SETTINGS_SPEAKER_SHIFT));
		settings_end(hal_millis());
		return true;
	case UI_SET_FM_RX_LEVEL:
		if (!hal_fm_rx_level_ok(board.radio, value))
			return false;	// no such level on this radio
		st = settings_begin();
		st->fm_rx_level = (uint8_t)(value + 1);
		settings_end(hal_millis());
		return true;
	case UI_SET_MIC_GAIN:
	case UI_SET_AUTO_LOCK_S:
	case UI_SET_LONG_PRESS_MS:
	case UI_SET_REPEAT_MS:
	case UI_SET_GPS:
	case UI_SET_POS_FORMAT:
	case UI_SET_POS_SEND_S:
		st = settings_begin();
		if (id == UI_SET_MIC_GAIN) {
			st->mic_gain = (uint8_t)clamp16(value, 0, 10);
		} else if (id == UI_SET_AUTO_LOCK_S) {
			st->auto_lock_s = clamp16(value, 0, 3600);
		} else if (id == UI_SET_LONG_PRESS_MS) {
			st->long_press_ms = clamp16(value, 200, 3000);
		} else if (id == UI_SET_REPEAT_MS) {
			st->repeat_ms = clamp16(value, 40, 1000);
		} else if (id == UI_SET_GPS) {
			st->gps = value != 0;
		} else if (id == UI_SET_POS_FORMAT) {
			st->pos_format = (uint8_t)clamp16(value, UI_POS_DEGREES, UI_POS_FORMAT_MAX);
		} else {
			st->pos_send_s = clamp16(value, 0, 0xFFFF);
		}
		settings_end(hal_millis());
		return true;
	case UI_SET_LANGUAGE:
		if (value < 0 || value > 0xFFFF)
			return false;
		st = settings_begin();
		st->lang[0] = (char)(value >> 8);
		st->lang[1] = (char)value;
		settings_end(hal_millis());
		return true;
	case UI_SET_KNOB_WHEN_LOCKED:
		st = settings_begin();
		st->sound_flags = (uint8_t)(value == 0 ? st->sound_flags | SETTINGS_KNOB_LOCK :
							st->sound_flags & ~SETTINGS_KNOB_LOCK);
		settings_end(hal_millis());
		return true;
#if CONFIG_GPS && CONFIG_BEEP
	case UI_SET_GPS_FIX_BEEP:
		st = settings_begin();
		if (value)
			st->sound_flags |= SETTINGS_GPS_FIX_BEEP;
		else
			st->sound_flags &= (uint8_t)~SETTINGS_GPS_FIX_BEEP;
		settings_end(hal_millis());
		return true;
#endif
	case UI_SET_HANDSET_SPK:	// ui_svc_apply hands it to radio/speaker_out.h
		st = settings_begin();
		st->sound_flags = (uint8_t)(value != 0 ? st->sound_flags | SETTINGS_SOUND_HANDSET_SPK :
							st->sound_flags & ~SETTINGS_SOUND_HANDSET_SPK);
		settings_end(hal_millis());
		return true;
	case UI_SET_VOLUME:
		st = settings_begin();
		st->volume = radio_volume_stored((uint8_t)clamp16(value, 0, RADIO_VOLUME_MAX));
		settings_end(hal_millis());
		radio_req_volume((uint8_t)clamp16(value, 0, RADIO_VOLUME_MAX));	// in force now, not at the next reload
		return true;
	case UI_SET_P25_ID_LOOKUP:
		if (!CONFIG_P25_ID_LOOKUP)
			return false;
		st = settings_begin();
		st->caller_flags = (uint8_t)(value ? st->caller_flags | SETTINGS_CALLER_P25_DMR :
						st->caller_flags & ~SETTINGS_CALLER_P25_DMR);
		settings_end(hal_millis());
		return true;
#if CONFIG_P25_RX_SMOOTHING
	case UI_SET_P25_RX_SMOOTHING:
		st = settings_begin();
		st->caller_flags = (uint8_t)(value ? st->caller_flags | SETTINGS_P25_RX_SMOOTHING :
						st->caller_flags & ~SETTINGS_P25_RX_SMOOTHING);
		settings_end(hal_millis());
		p25VoiceSetRxSmoothing(value != 0);
		return true;
#endif
	case UI_SET_BRIGHTNESS:
		st = settings_begin();
		st->brightness = (uint8_t)(value < 10 ? 10 : value > 100 ? 100 : value);
		settings_end(hal_millis());
		return true;
	case UI_SET_SQUELCH:
		st = settings_begin();
		st->squelch = (uint8_t)(value < 0 ? 0 : value > 9 ? 9 : value);
		settings_end(hal_millis());
		radio_req_reload();	// the default squelch is a preference the radio core reads on reload
		return true;
#if CONFIG_SATELLITE_TLE
	case UI_SET_SAT_SQUELCH:
		if (value < 0 || value > (int32_t)SETTINGS_SAT_SQUELCH_NORMAL)
			return false;
		st = settings_begin();
		st->sat_squelch = (uint8_t)value;
		settings_end(hal_millis());
		radio_req_satellite_squelch((uint8_t)value);	// not a reload: that would end a tracking session
		return true;
#endif
#if CONFIG_RX_EXT
	case UI_SET_RX_EXT:
		st = settings_begin();
		st->cp_flags = (uint8_t)(value != 0 ? (st->cp_flags | SETTINGS_CP_RX_EXT) : (st->cp_flags & ~SETTINGS_CP_RX_EXT));
		settings_end(hal_millis());
		board_rx_ext_set(value != 0);
		radio_req_reload();	// a VFO past the table goes back in band when this goes off
		return true;
#endif
	case UI_SET_HOTSPOT_AUTO:
		st = settings_begin();
		st->hotspot_allowed = value != 0;
		settings_end(hal_millis());
#if CONFIG_HOSTLINK
		hostlink_set_hotspot_allowed(value != 0);
#endif
		return true;
	case UI_SET_TFTP_WRITE:
		st = settings_begin();
		st->net_flags = (uint8_t)(value != 0 ? (st->net_flags & ~SETTINGS_NET_TFTP_NO_WRITE) :
					  (st->net_flags | SETTINGS_NET_TFTP_NO_WRITE));
		settings_end(hal_millis());
#if CONFIG_TFTP
		tftp_codeplug_allow_write(value != 0);
#endif
		return true;
#if CONFIG_ZONE_SHARE
	case UI_SET_ZONE_OFFERS:
		if (value != 0 && value != 1)
			return false;
		st = settings_begin();
		st->zs_offers = value ? 1u : SETTINGS_ZS_OFF;
		settings_end(hal_millis());
		zone_share_set_offers(value ? ZS_OFFERS_ASK : ZS_OFFERS_OFF);
		return true;
#endif
#if CONFIG_DMR
	case UI_SET_DMR_ID:
		return dmr_id_post((uint32_t)value);
#endif
#if CONFIG_TX_MIC_LIMITER
	case UI_SET_TX_LEVEL_DMR:	// ui_svc_apply hands them on
	case UI_SET_TX_LEVEL_YSF:
	case UI_SET_MIC_INPUT:
		st = settings_begin();
		if (id == UI_SET_MIC_INPUT)
			st->mic_input = (int8_t)((value >= UI_MIC_INPUT_MIN && value <= UI_MIC_INPUT_MAX ? value : 0) +
						HAL_MIC_INPUT_DEFAULT);
		else if (id == UI_SET_TX_LEVEL_DMR)
			st->tx_level_dmr = (uint8_t)(value >= 0 && value < (int32_t)TX_LEVEL_CHOICES ? value : 0);
		else
			st->tx_level_ysf = (uint8_t)(value >= 0 && value < (int32_t)TX_LEVEL_CHOICES ? value : 0);
		settings_end(hal_millis());
		return true;
#endif
#if CONFIG_MIC_AUTO
	case UI_SET_MIC_AUTO:		// ui_svc_apply hands it on; the learned step stays
		st = settings_begin();
		st->mic_auto = settings_mic_auto_byte(value != 0, settings_mic_auto_step(st->mic_auto));
		settings_end(hal_millis());
		return true;
#endif
	case UI_SET_AGC_TX_AUTO:	// ui_svc_apply hands the targets on
		st = settings_begin();
		st->agc_manual = (uint8_t)(value != 0 ? st->agc_manual & ~SETTINGS_AGC_TX_MANUAL :
					   st->agc_manual | SETTINGS_AGC_TX_MANUAL);
		settings_end(hal_millis());
		return true;
	case UI_SET_TX_LEVEL_P25:
	case UI_SET_TX_LEVEL_NXDN: {
		uint8_t raw = (uint8_t)(value >= 0 && value < (int32_t)TX_LEVEL_CHOICES ? value + 1 : 1);
		st = settings_begin();
		if (id == UI_SET_TX_LEVEL_P25)
			st->tx_level_p25 = raw;
		else
			st->tx_level_nxdn = raw;
		settings_end(hal_millis());
		return true;
	}
#if CONFIG_NXDN
	case UI_SET_NXDN_RATE:
	case UI_SET_NXDN_RX_RAN:
	case UI_SET_NXDN_TX_RAN:
	case UI_SET_NXDN_TG:
		return nxdn_default_set(id, value);
#endif
#if CONFIG_P25
	case UI_SET_P25_NAC:
	case UI_SET_P25_TG:
		return p25_default_set(id, value);
#endif
#if CONFIG_YSF
	case UI_SET_YSF_VOICE:
	case UI_SET_YSF_NARROW:
		return ysf_vfo_set(id, value);
#endif
#if CONFIG_M17
	case UI_SET_M17_CAN:
	case UI_SET_M17_HEAR_ANY:
		return m17_vfo_set(id, value);
	case UI_SET_TX_LEVEL_M17:	// ui_svc_apply hands it on
		st = settings_begin();
		st->tx_level_m17 = (uint8_t)(value >= 0 && value < (int32_t)TX_LEVEL_CHOICES ? value + 1 : 1);
		settings_end(hal_millis());
		return true;
#endif
	case UI_SET_NOISE_REDUCTION:	// ui_svc_apply hands them to the vocoder
	case UI_SET_MIC_AGC: {
		// The stored bit is set for "on" with AGC, for "off" with noise reduction (0 = the defaults)
		uint8_t bit = id == UI_SET_MIC_AGC ? SETTINGS_AUDIO_AGC : SETTINGS_AUDIO_NO_NOISE_REDUCTION;
		bool set = (value != 0) == (id == UI_SET_MIC_AGC);
		st = settings_begin();
		st->accent = (uint8_t)(set ? (st->accent | bit) : (st->accent & ~bit));
		settings_end(hal_millis());
		return true;
	}
#if CONFIG_DMR_DATA_CORE
	case UI_SET_CHECK_REPLY:
	case UI_SET_ALERT_ANSWER:
	case UI_SET_POS_REPLY: {
		dmrDataSettings_t ds;
		dmr_data_get_settings(&ds);
		if (id == UI_SET_CHECK_REPLY)
			ds.radioCheckReply = value != 0;
		else if (id == UI_SET_ALERT_ANSWER)
			ds.callAlertAck = value != 0;
		else
			ds.lrrpReply = value != 0;
		dmr_data_set_settings(&ds);	// the radio core saves the data service's settings when they change
		return true;
	}
	case UI_SET_ARS_SERVER:
	case UI_SET_IP_GATEWAY:
		return data_id_post(data_row_key(id), (uint32_t)value);
#endif
#if CONFIG_SIG_TONES
	case UI_SET_SIG_DMR ... UI_SET_SIG_STEP:
		return sig_post(id, value);
#endif
	case UI_SET_CALL_END_TONE:
	case UI_SET_TOT_WARN_TONE:
	case UI_SET_BATTERY_TONE:
	case UI_SET_TX_DENY_TONE:
		return tone_post(tone_row_key(id), value != 0);
	case UI_SET_EMERGENCY_TONE: {
		dmr_emergency_settings_t es;
		dmr_emergency_get_settings(&es);
		es.rx_tone = value != 0;
		dmr_emergency_set_settings(&es);	// the radio core saves them when they change (em_flags)
		return CONFIG_DMR_EMERGENCY;
	}
	case UI_SET_MSG_FORMAT:
#if CONFIG_DMR_SMS
		if ((value != DMR_SMS_FORMAT_DEFAULT) && (value != DMR_SMS_FORMAT_ETSI_IP) && (value != DMR_SMS_FORMAT_ETSI) &&
		    !(CONFIG_DMR_TMS && (value == DMR_SMS_FORMAT_TMS)))
			return false;
		{
			dmrDataSettings_t ds;
			dmr_data_get_settings(&ds);
			ds.smsFormat = (uint8_t)value;
			dmr_data_set_settings(&ds);
		}
		return true;
#else
		return false;
#endif
#if CONFIG_USB_NETWORK && CONFIG_HOSTLINK
	case UI_SET_USB_BOOT_NET:
	case UI_SET_PC_ENDPOINT:
	case UI_SET_USB_FIXED_LINK:
		st = settings_begin();
		if (id == UI_SET_USB_BOOT_NET)
			st->usb_mode = value != 0;
		else if (CONFIG_DMR_CONTROL_STATION) {
			uint8_t bit = id == UI_SET_PC_ENDPOINT ? SETTINGS_NET_PASSTHROUGH : SETTINGS_NET_FIXED_LINK;
			st->net_flags = (uint8_t)(value ? (st->net_flags | bit) : (st->net_flags & ~bit));
		}
		settings_end(hal_millis());
		hostlink_settings_changed();
		return true;
#endif
	case UI_SET_VFO_STEP:
		return true;	// ui_svc_apply hands it to the radio core, which saves it
#if CONFIG_DUAL_WATCH
	case UI_SET_DUAL_B:
		st = settings_begin();
		st->dual_b = (uint16_t)clamp16(value & UI_DUAL_CODE, 0, UI_DUAL_B_VFO2);
		st->dual_state = (uint8_t)(((value & UI_DUAL_ON) ? SETTINGS_DUAL_ON : 0) |
					   ((value & UI_DUAL_B_SEL) ? SETTINGS_DUAL_B_SEL : 0));
		settings_end(hal_millis());
		return true;
#endif
#if CONFIG_POSITION
	case UI_SET_POS_SOURCE:
	case UI_SET_POS_FIXED_LAT:
	case UI_SET_POS_FIXED_LON:
	case UI_SET_POS_DMR_CALLS:
	case UI_SET_POS_YSF_CALLS: {
		position_cfg_t pc;
		position_get_cfg(&pc);
		if (id == UI_SET_POS_SOURCE) {
			if (value < 0 || value >= POSITION_PREF_COUNT)
				return false;
			pc.pref = (uint8_t)value;
		} else if (id == UI_SET_POS_FIXED_LAT) {
			if (value < -900000000 || value > 900000000)
				return false;
			pc.fix_lat = value;
		} else if (id == UI_SET_POS_FIXED_LON) {
			if (value < -1800000000 || value > 1800000000)
				return false;
			pc.fix_lon = value;
		} else if (id == UI_SET_POS_YSF_CALLS) {
			pc.ysf_pos = value != 0;
		} else {
			pc.dmr_gps = value != 0;
		}
		position_set_cfg(&pc, hal_millis());	// in use at once, and saved
		return true;
	}
#endif
	default:
		return ui_svc_ram_set(id, value);
	}
}

#if CONFIG_POSITION
// Both halves at once: set one after the other, a report between them would send half the old position
bool ui_svc_position_set_fixed(int32_t lat_e7, int32_t lon_e7)
{
	if (lat_e7 < -900000000 || lat_e7 > 900000000 || lon_e7 < -1800000000 || lon_e7 > 1800000000)
		return false;
	position_cfg_t pc;
	position_get_cfg(&pc);
	pc.fix_lat = lat_e7;
	pc.fix_lon = lon_e7;
	position_set_cfg(&pc, hal_millis());
	return true;
}
#endif

// --- Codeplug writes, on the housekeeping task (storage_job_post) ---

// why: a key (TRN). The UI shows it in the language in use (tr), so this task needs no language
static void save_failed(tr_id_t why)
{
	ui_event_t ev;
	memset(&ev, 0, sizeof ev);
	ev.kind = UI_EV_SAVE_FAILED;
	ev.why = why;
	ui_notify(&ev);
}

#if CONFIG_DMR
// A DMR channel's slot is its contact's timeslot override when the contact has one (dmr-voice.md 1). The override's
// slot when it masks the slot stored in ch, else 0: what was saved is then not what the radio uses
static uint8_t contact_masks_slot(const channel_t *ch)
{
	contact_t c;
	uint16_t talk;
	if (ch->mode != RADIO_MODE_DMR || (talk = codeplug_channel_talk_contact(ch)) == 0 || !codeplug_contact(talk, &c))
		return 0;
	return c.timeslot != 0 && c.timeslot != (ch->timeslot == 2 ? 2 : 1) ? c.timeslot : 0;
}

// The save went through, but the channel's contact sets another slot: say which one wins, so a TS2 memory that comes
// back on TS1 has a reason on the screen. Nothing else changes: the override may be what the CPS meant
static void slot_note(const channel_t *ch)
{
	uint8_t ts = contact_masks_slot(ch);
	if (ts == 0)
		return;
	ui_event_t ev;
	memset(&ev, 0, sizeof ev);
	ev.kind = UI_EV_SAVE_NOTE;
	ev.why = ts == 2 ? TRN(STORE_NOTE_CONTACT_TS2, "Saved, but the contact sets timeslot 2") :
		TRN(STORE_NOTE_CONTACT_TS1, "Saved, but the contact sets timeslot 1");
	ui_notify(&ev);
}
#endif

// A codeplug write that failed. While the storage area still holds another firmware's data (storage_region, docs/spec/
// settings-store.md 5) every write is refused: say so, since only a claim fixes it
static tr_id_t cp_write_text(void)
{
	if (storage_region() == STORAGE_REGION_FOREIGN)
		return TRN(STORE_ERR_STORAGE_FOREIGN, "Storage not set up: use the Codeplug Editor");
	return TRN(STORE_ERR_CODEPLUG_WRITE, "Couldn't write the codeplug: not saved");
}

// What the job writes: a copy of the radio's view taken when the UI asked (the job runs up to 100 ms later), and the
// talk target for a permanent one. Only the UI task fills it, and only while no job is pending
static struct {
	uint16_t channel;
	uint8_t temp;
	uint8_t power;
	uint8_t squelch;
	uint8_t held;		// a write held for the foreign codeplug question: cp_jobs[held - 1], 0 none (in padding)
	union {
		channel_t now;		// the channel as the radio has it now (temporary changes included)
#if CONFIG_CONTACT_EDIT
		contact_t contact;	// the contact editor's, at index channel (one job at a time: RAM is short)
#endif
		char name[CODEPLUG_NAME_LEN + 1];	// a name field's new text, UI_NAME_* in channel
#if CONFIG_HOME_KEYS
		uint8_t home_fn[UI_HOME_FN_SLOTS];	// the number keys' record
#endif
	};
	uint32_t id;		// the talk target's, or the radio's own DMR ID
	bool private_call;
#if UI_AIR_CONV
	bool air_set;		// write_channel_job: air is the channel's block
	ui_air_conv_t air;
#endif
} job;

// Another firmware's codeplug (codeplug_foreign, docs/spec/codeplug-native.md 2): the radio erases nothing of it on
// its own. The first codeplug write is held (job.held) and the UI asks (UI_EV_CODEPLUG_FOREIGN,
// ui_svc_codeplug_answer). While one is held no other write starts (job_busy), so the job struct keeps what the held
// write needs. An index into this table, not a pointer: no RAM of its own (some radios have none to spare)
static void save_channel_job(void *ctx);
#if CONFIG_DMR_AES && CONFIG_CHANNEL_EDIT
void ui_svc_next_aes_key(channel_t *c)
{
	// Step through system/PI key ID in numeric order. Read only the public record headers.
	uint32_t current = c->kind == CODEPLUG_KIND_DMR_AES ? (uint32_t)c->system * 256 + c->aes_ref : 0;
	uint32_t best = 0x10000u;
	codeplug_kv_cursor_t cursor;
	uint8_t hdr[CODEPLUG_TRAFFIC_HDR];
	uint16_t record;
	int len;
	codeplug_kv_begin(&cursor, CODEPLUG_KEY_TRAFFIC, CODEPLUG_KEY_TRAFFIC + 1023);
	while ((len = codeplug_kv_next(&cursor, &record, hdr, sizeof hdr)) >= 0) {
		if (len != CODEPLUG_TRAFFIC_HDR + DMR_AES_KEY_BYTES || hdr[0] == CODEPLUG_SYSTEM_NONE ||
		    hdr[1] != DMR_AES_ALG_AES256 || hdr[3] != 0)
			continue;
		uint32_t rank = (uint32_t)hdr[0] * 256 + hdr[2] + 1;
		if (rank > current && rank < best) {
			codeplug_system_t sys;
			uint8_t block[CODEPLUG_SYS_HDR];
			if (codeplug_system(hdr[0], &sys, block, 0) >= 0 && sys.type == CODEPLUG_SYSTYPE_DMR_AES)
				best = rank;
		}
	}
	c->kind = best == 0x10000u ? CODEPLUG_KIND_NONE : CODEPLUG_KIND_DMR_AES;
	c->system = best == 0x10000u ? CODEPLUG_SYSTEM_NONE : (uint8_t)((best - 1) >> 8);
	c->aes_ref = best == 0x10000u ? 0 : (uint16_t)(1u + ((best - 1) & 255));
}
#endif

static void write_channel_job(void *ctx);
static void name_job(void *ctx);
#if CONFIG_DMR
static void dmr_id_job(void *ctx);
static void save_target_job(void *ctx);
#endif
#if CONFIG_CONTACT_EDIT
static void write_contact_job(void *ctx);
#endif
#if CONFIG_ZONE_EDIT
static void zone_edit_job(void *ctx);
#endif
#if CONFIG_KEY_ASSIGN
static void key_write_job(void *ctx);
#endif
#if CONFIG_HOME_KEYS
static void home_fn_job(void *ctx);
#endif
static void (*const cp_jobs[])(void *ctx) = {
	save_channel_job, write_channel_job, name_job,
#if CONFIG_DMR
	dmr_id_job, save_target_job,
#endif
#if CONFIG_CONTACT_EDIT
	write_contact_job,
#endif
#if CONFIG_ZONE_EDIT
	zone_edit_job,
#endif
#if CONFIG_KEY_ASSIGN
	key_write_job,
#endif
#if CONFIG_HOME_KEYS
	home_fn_job,
#endif
};

static bool job_busy(void)
{
	return storage_job_busy() || job.held != 0;
}

// A codeplug write as a storage job, or held for the question
static bool cp_post(void (*fn)(void *ctx))
{
	if (job.held != 0) {
		return false;
	}
	if (!codeplug_foreign()) {
		return storage_job_post(fn, NULL);
	}
	const uint8_t n = (uint8_t)(sizeof(cp_jobs) / sizeof(cp_jobs[0]));
	uint8_t i = 0;
	while (i < n && cp_jobs[i] != fn) {
		i++;
	}
	if (i == n) {
		return false;
	}
	ui_event_t ev;
	memset(&ev, 0, sizeof ev);
	ev.kind = UI_EV_CODEPLUG_FOREIGN;
	job.held = (uint8_t)(i + 1u);
	if (!ui_notify(&ev)) {
		job.held = 0;
		return false;
	}
	return true;
}

#if CONFIG_ZONE_EDIT
static void zone_drop(void);
#endif
#if CONFIG_KEY_ASSIGN
static void key_reload(void);
#endif
#if CONFIG_HOME_KEYS
static void home_fn_reload(void);
#endif

// What a held write changed on the UI task alone goes back to the codeplug's: the side keys, the zone edits queued
static void cp_drop(void)
{
	job.held = 0;
#if CONFIG_KEY_ASSIGN
	key_reload();
#endif
#if CONFIG_HOME_KEYS
	home_fn_reload();
#endif
#if CONFIG_ZONE_EDIT
	zone_drop();
#endif
}

static void cp_answer_job(void *ctx)
{
	void (*fn)(void *ctx) = cp_jobs[job.held - 1u];
	if ((uintptr_t)ctx == UI_CP_USE) {
		codeplug_accept(true);		// app.c stores it
		codeplug_reload();		// the old codeplug's records shown; the write made on the built-in set dropped
		cp_drop();
	} else if (codeplug_start_new()) {
		job.held = 0;
		fn(NULL);
	} else {
		cp_drop();
		save_failed(cp_write_text());
	}
}

bool ui_svc_codeplug_answer(uint8_t answer)
{
	if (job.held == 0 || storage_job_busy()) {
		return false;
	}
	if (answer != UI_CP_NEW && answer != UI_CP_USE) {
		cp_drop();
		return true;
	}
	return storage_job_post(cp_answer_job, (void *)(uintptr_t)answer);	// the answer in ctx: no RAM of its own
}

#if CONFIG_DMR
// The radio's own DMR ID, written into the codeplug (Settings > My radio): the radio core takes it when
// codeplug_serial() changes, and a CPS read shows it
static void dmr_id_job(void *ctx)
{
	(void)ctx;
	if (!codeplug_set_dmr_id(job.id))
		save_failed(cp_write_text());
}

static bool dmr_id_post(uint32_t id)
{
	if (id == 0 || id > CODEPLUG_DMR_ID_MAX || job_busy())
		return false;
	job.id = id;
	return cp_post(dmr_id_job);
}
#endif

#if CONFIG_DMR_DATA_CORE
// The ARS server or the IP gateway (Settings > Connections > Data services), set as every keyed setting is
// (docs/spec/codeplug-settings.md 5): the key is written when the settings area can be, so a CPS read shows it, and
// the data service takes the setting, which the radio core saves as the radio's own. Not a codeplug write that asks
// about another firmware's codeplug: there the area can't be written and holds no key, so the setting is only the
// radio's own. Refused only when the codeplug has the key and it couldn't be updated (a CPS session holds the
// flash), since the key would put the old value back. The key in job.channel, the ID in job.id
static void data_id_job(void *ctx)
{
	(void)ctx;
	const codeplug_key_row_t *row = codeplug_keys_find(radio_keys, RADIO_KEYS_N, job.channel);
	dmrDataSettings_t was, set;
	dmr_data_get_settings(&set);
	was = set;
	codeplug_keys_set_field(row, &set, job.id);
	if (!codeplug_keys_store(radio_keys, RADIO_KEYS_N, &was, &set))
		save_failed(cp_write_text());
	else
		dmr_data_set_settings(&set);
}

static bool data_id_post(uint16_t key, uint32_t id)
{
	const codeplug_key_row_t *row = codeplug_keys_find(radio_keys, RADIO_KEYS_N, key);
	if (row == NULL || !codeplug_keys_valid(row, id) || job_busy())
		return false;
	job.channel = key;
	job.id = id;
	return storage_job_post(data_id_job, NULL);
}
#endif

// A Settings > Sound tone on or off, set as every keyed setting is (docs/spec/codeplug-settings.md 5.2, data_id_job):
// the key is written when the settings area can be, and the radio core takes the tone into its settings, which it
// saves as the radio's own. Refused only when the codeplug has the key and it couldn't be updated. The key in
// job.channel, on or off in job.temp
static void tone_job(void *ctx)
{
	(void)ctx;
	radio_settings_t rs;
	radio_get_settings(&rs);
	radio_tones_t was, now;
	radio_tones_unpack(rs.tones_off, &was);
	now = was;
	codeplug_keys_set_field(codeplug_keys_find(radio_tone_rows, RADIO_TONE_ROWS_N, job.channel), &now, job.temp);
	if (!codeplug_keys_store(radio_tone_rows, RADIO_TONE_ROWS_N, &was, &now)) {
		save_failed(cp_write_text());
		return;
	}
	// Read again after the write (a flash write can take a while): a setting the UI or the debug link changed
	// meanwhile stays, only this tone's bit changes
	uint8_t bit = (uint8_t)(1u << radio_tone_row(job.channel));
	radio_get_settings(&rs);
	rs.tones_off = (uint8_t)(job.temp != 0 ? rs.tones_off & ~bit : rs.tones_off | bit);
	radio_set_settings(&rs);
}

static bool tone_post(uint16_t key, bool on)
{
	if (codeplug_keys_find(radio_tone_rows, RADIO_TONE_ROWS_N, key) == NULL || job_busy())
		return false;
	job.channel = key;
	job.temp = on ? 1u : 0u;
	return storage_job_post(tone_job, NULL);
}

#if CONFIG_SIG_TONES
// A signaling tone setting (Settings > Signaling tones), set as every keyed setting is (docs/spec/codeplug-settings.md
// 5.2): the event's record is written when the settings area can be, and the radio core takes the change into its
// settings, which it saves as the radio's own. Refused only when the codeplug has the key and it couldn't be updated.
// The setting's id in job.channel, the value in job.id

// The event a setting belongs to, or SIG_EV_COUNT
static sig_event_t sig_event_of(uint8_t id, int32_t value)
{
	unsigned ev = SIG_EV_COUNT;
	if (id >= UI_SET_SIG_DMR && id <= UI_SET_SIG_DMR_LAST)
		ev = id - UI_SET_SIG_DMR;
	else if (id >= UI_SET_SIG_FM && id <= UI_SET_SIG_FM_LAST)
		ev = id - UI_SET_SIG_FM;
	else if (id >= UI_SET_SIG_HZ && id <= UI_SET_SIG_HZ_LAST)
		ev = (id - UI_SET_SIG_HZ) / SIG_STEPS;
	else if (id >= UI_SET_SIG_MS && id <= UI_SET_SIG_MS_LAST)
		ev = (id - UI_SET_SIG_MS) / SIG_STEPS;
	else if (id == UI_SET_SIG_STEP && ((uint32_t)value >> 19 & 15u) < SIG_STEPS)
		ev = (uint32_t)value >> 23 & 3u;
	return ev < SIG_EV_COUNT ? (sig_event_t)ev : SIG_EV_COUNT;
}

// The setting's change in its event's record
static void sig_change(sig_rec_t *r, uint8_t id, int32_t value)
{
	uint32_t x = (uint32_t)value;
	if (id >= UI_SET_SIG_DMR && id <= UI_SET_SIG_DMR_LAST) {
		r->dmr = (uint8_t)(x > 255u ? 255u : x);
	} else if (id >= UI_SET_SIG_FM && id <= UI_SET_SIG_FM_LAST) {
		r->fm = (uint8_t)(x > 255u ? 255u : x);
	} else if (id >= UI_SET_SIG_HZ && id <= UI_SET_SIG_HZ_LAST) {
		r->hz[(id - UI_SET_SIG_HZ) % SIG_STEPS] = (uint16_t)(x > 0xFFFFu ? 0xFFFFu : x);
	} else if (id >= UI_SET_SIG_MS && id <= UI_SET_SIG_MS_LAST) {
		r->ms10[(id - UI_SET_SIG_MS) % SIG_STEPS] = (uint8_t)(x / SIG_MS_UNIT > 255u ? 255u : x / SIG_MS_UNIT);
	} else if (id == UI_SET_SIG_STEP) {
		unsigned k = x >> 19 & 15u;
		if (x & UI_SIG_STEP_FILL)
			sig_standard((sig_event_t)(x >> 23 & 3u), r->hz, r->ms10);
		r->hz[k] = (uint16_t)(x & 0xFFFu);
		r->ms10[k] = (uint8_t)(x >> 12 & 0x7Fu);
	}
}

static void sig_job(void *ctx)
{
	(void)ctx;
	radio_settings_t rs;
	sig_event_t ev = sig_event_of((uint8_t)job.channel, (int32_t)job.id);
	if (ev == SIG_EV_COUNT)
		return;
	radio_get_settings(&rs);
	sig_rec_t was, now;
	uint8_t a[SIG_REC_LEN], b[SIG_REC_LEN];
	radio_sig_get(&rs, ev, &was);
	now = was;
	sig_change(&now, (uint8_t)job.channel, (int32_t)job.id);
	sig_rec_encode(&was, a);
	sig_rec_encode(&now, b);
	if (!codeplug_keys_write_record((uint16_t)(CODEPLUG_KEY_SIG_BEGIN + ev), a, b, SIG_REC_LEN)) {
		save_failed(cp_write_text());
		return;
	}
	// Read again after the write (a flash write can take a while): only this event's record changes
	radio_get_settings(&rs);
	radio_sig_put(&rs, ev, &now);
	radio_set_settings(&rs);
}

static bool sig_post(uint8_t id, int32_t value)
{
	radio_settings_t rs;
	sig_rec_t r;
	uint8_t b[SIG_REC_LEN];
	sig_event_t ev = sig_event_of(id, value);
	if (ev == SIG_EV_COUNT || job_busy())
		return false;
	radio_get_settings(&rs);
	radio_sig_get(&rs, ev, &r);
	sig_change(&r, id, value);
	sig_rec_encode(&r, b);
	if (!sig_rec_decode(b, SIG_REC_LEN, ev, &r))
		return false;	// a value the setting can't take
	job.channel = id;
	job.id = (uint32_t)value;
	return storage_job_post(sig_job, NULL);
}
#endif

static channel_t job_ch;	// the job's working copy of the stored channel

#if CONFIG_P25
// A plain channel in P25 (the VFO, a mode changed for now) made a stored P25 channel from the radio's P25 settings
// (p25-codeplug.md 2.3): its NACs, the squelch, the talk target's stored contact (none: talk group 1), talkaround
// on or automatic; the NACs and squelch from conv instead when given (the channel editor's). Uses job_ch
static bool p25_save_now(uint16_t number, const channel_t *ch, const p25_conv_t *given)
{
	radio_p25_settings_t s;
	radio_p25_settings(&s, false);
	p25_conv_t conv = { .rx_nac = s.rx_nac, .tx_nac = s.tx_nac,
			    .squelch = s.rx_tgid != 0 ? P25_SQUELCH_SELECTIVE : P25_SQUELCH_NORMAL };
	if (given != NULL)
		conv = *given;
	if (ch != &job_ch)
		job_ch = *ch;
#if CONFIG_DMR
	job_ch.contact = codeplug_contact_find_index(s.tx_dst, !s.unit_call, NULL);
#else
	job_ch.contact = 0;
#endif
	job_ch.dmo = s.talkaround == RADIO_P25_TA_ON;
	return p25_conv_save(number, &job_ch, &conv);
}
#endif

#if CONFIG_NXDN
// A plain channel in NXDN (the VFO, a mode changed for now) made a stored NXDN channel from the radio's NXDN settings
// (nxdn-codeplug.md 2.2): the rate, the RANs, the squelch, the talk target's stored contact (none: group 1); the
// block from conv instead when given (the channel editor's). Uses job_ch
static bool nxdn_save_now(uint16_t number, const channel_t *ch, const nxdn_conv_t *given)
{
	radio_nxdn_settings_t s;
	radio_nxdn_settings(&s, false);
	nxdn_conv_t conv = { .rate9600 = s.rate9600, .rx_ran = s.rx_ran, .tx_ran = s.tx_ran,
			     .squelch = s.rx_gid != 0 ? NXDN_SQUELCH_SELECTIVE : NXDN_SQUELCH_RAN };
	if (given != NULL)
		conv = *given;
	if (ch != &job_ch)
		job_ch = *ch;
	job_ch.contact = codeplug_contact_find_index(s.tx_dst, !s.unit_call, NULL);	// CONFIG_NXDN needs CONFIG_DMR
	return nxdn_conv_save(number, &job_ch, &conv);
}
#endif

#if CONFIG_YSF
// A plain channel in YSF (the VFO, a mode changed for now) made a stored YSF channel from the radio's YSF settings
// (ysf-codeplug.md 2.2): the DG-IDs; the block from given instead when given (the channel editor's). Uses job_ch
static bool ysf_save_now(uint16_t number, const channel_t *ch, const ysf_chan_t *given)
{
	radio_ysf_settings_t s;
	radio_ysf_settings(&s, false);
	ysf_chan_t yc = { .tx_dgid = s.tx_dgid, .rx_dgid = s.rx_dgid, .voice = s.voice, .narrow = s.narrow };
	if (given != NULL)
		yc = *given;
	if (ch != &job_ch)
		job_ch = *ch;
	return ysf_chan_save(number, &job_ch, &yc);
}
#endif

#if CONFIG_M17
// A plain channel in M17 made a stored M17 channel from the radio's M17 settings (the VFO's CAN, hear every CAN and
// destination), or from given (the channel editor's). Uses job_ch
static bool m17_save_now(uint16_t number, const channel_t *ch, const m17_chan_t *given)
{
	radio_m17_settings_t s;
	m17_chan_t mc;

	radio_m17_settings(&s, false);
	mc.can = s.can;
	mc.hear_any = s.hear_any;
	memcpy(mc.dest, s.dest, sizeof mc.dest);
	if (given != NULL)
		mc = *given;
	if (ch != &job_ch)
		job_ch = *ch;
	return m17_chan_save(number, &job_ch, &mc);
}
#endif

// A plain channel in an air mode written as a stored channel of its kind (the VFO, a mode changed for now); false in
// *ok's place when it isn't one: the caller writes it as a plain channel
static bool air_save_now(uint16_t number, const channel_t *ch, bool *ok)
{
	if (ch->kind != CODEPLUG_KIND_NONE)
		return false;
#if CONFIG_P25
	if (ch->mode == RADIO_MODE_P25) {
		*ok = p25_save_now(number, ch, NULL);
		return true;
	}
#endif
#if CONFIG_NXDN
	if (ch->mode == RADIO_MODE_NXDN) {
		*ok = nxdn_save_now(number, ch, NULL);
		return true;
	}
#endif
#if CONFIG_YSF
	if (ch->mode == RADIO_MODE_YSF) {
		*ok = ysf_save_now(number, ch, NULL);
		return true;
	}
#endif
#if CONFIG_M17
	if (ch->mode == RADIO_MODE_M17) {
		*ok = m17_save_now(number, ch, NULL);
		return true;
	}
#endif
	(void)number;
	(void)ok;
	return false;
}

// Power, bandwidth, tones, mode, color code and timeslot go into the channel; the squelch is radio-wide (the default
// squelch preference), unless the FM channel has its own (codeplug byte 0x37), which it then replaces: else the clear
// below would put the channel's back. The radio core re-reads the channel (codeplug_serial), and the clear makes the remaining
// flags follow the new values
static void save_channel_job(void *ctx)
{
	(void)ctx;
	if (!codeplug_channel(job.channel, &job_ch)) {
		save_failed(TRN(STORE_ERR_CHANNEL_READ, "Couldn't read the channel: not saved"));
		return;
	}
	if (job.temp & RADIO_TEMP_POWER)
		job_ch.power = job.power;
	if (job.temp & RADIO_TEMP_BW)
		job_ch.bw = job.now.bw;
	if (job.temp & RADIO_TEMP_TX_TONE)
		job_ch.tx_tone = job.now.tx_tone;
	if (job.temp & RADIO_TEMP_RX_TONE)
		job_ch.rx_tone = job.now.rx_tone;
	if (job.temp & RADIO_TEMP_MODE)
		job_ch.mode = job.now.mode;
	if (job.temp & RADIO_TEMP_CC)
		job_ch.color_code = job.now.color_code;
	if (job.temp & RADIO_TEMP_TS)
		job_ch.timeslot = job.now.timeslot;
	bool own_squelch = job_ch.mode == RADIO_MODE_FM && job_ch.squelch != CODEPLUG_SQUELCH_DEFAULT &&
			   job_ch.squelch <= CODEPLUG_SQUELCH_OPEN;
	if ((job.temp & RADIO_TEMP_SQUELCH) && own_squelch)	// the radio's 0-9 on the codeplug's scale: n back to n
		job_ch.squelch = job.squelch == 0 ? CODEPLUG_SQUELCH_OPEN : (uint8_t)(job.squelch * 2u);
	bool ok;
	if (!air_save_now(job.channel, &job_ch, &ok))
		ok = codeplug_set_channel(job.channel, &job_ch);
	if (!ok) {
		save_failed(cp_write_text());
		return;
	}
	if ((job.temp & RADIO_TEMP_SQUELCH) && !own_squelch) {
		settings_t *st = settings_begin();
		st->squelch = job.squelch;
		settings_end(hal_millis());
	}
#if CONFIG_DMR
	if (job.temp & RADIO_TEMP_TS)
		slot_note(&job_ch);	// a slot for now beats the override; stored, it doesn't
#endif
	radio_req_clear_temporary();
}

// Whether the radio is on a stored channel (its view in ui_svc_view)
static bool take_channel(void)
{
	if (job_busy()) {
		return false;	// the last write is still going on
	}
	radio_get_view(&ui_svc_view);
	if (ui_svc_view.vfo || ui_svc_view.channel_number == 0 || ui_svc_view.hotspot) {
		return false;
	}
	job.channel = ui_svc_view.channel_number;
	job.temp = ui_svc_view.temp;
	job.power = ui_svc_view.power;
	job.squelch = ui_svc_view.squelch;
	job.now = ui_svc_view.ch;
	return true;
}

bool ui_svc_save_channel(void)
{
	return take_channel() && cp_post(save_channel_job);
}

#if UI_AIR_CONV
// The channel editor's P25, NXDN or YSF channel with its block: a plain one in that mode becomes a stored one as in
// air_save_now; one of the kind is written with the block over its tag's, the rest of the tag kept. A copy (from: the
// source, another number) takes the source's tag first, so it keeps the same; where that fails its tag is new. False
// in *ok's place when ch is neither: the caller writes it as usual
static bool air_conv_save(uint16_t number, uint16_t from, const channel_t *ch, const ui_air_conv_t *conv, bool *ok)
{
	bool plain = ch->kind == CODEPLUG_KIND_NONE;
	bool p25 = false, nxdn = false, ysf = false, m17 = false;
#if CONFIG_P25
	p25 = plain ? ch->mode == RADIO_MODE_P25 : ch->kind == CODEPLUG_KIND_P25;
#endif
#if CONFIG_NXDN
	nxdn = plain ? ch->mode == RADIO_MODE_NXDN : ch->kind == CODEPLUG_KIND_NXDN;
#endif
#if CONFIG_YSF
	ysf = plain ? ch->mode == RADIO_MODE_YSF : ch->kind == CODEPLUG_KIND_YSF;
#endif
#if CONFIG_M17
	m17 = plain ? ch->mode == RADIO_MODE_M17 : ch->kind == CODEPLUG_KIND_M17;
#endif
	if (!p25 && !nxdn && !ysf && !m17)
		return false;
	if (!plain && from != 0 && from != number && codeplug_set_channel(number, ch))
		(void)codeplug_tag_copy(from, number, ch);
#if CONFIG_P25
	if (p25)
		*ok = plain ? p25_save_now(number, ch, &conv->p25) : p25_conv_save(number, ch, &conv->p25);
#endif
#if CONFIG_NXDN
	if (nxdn)
		*ok = plain ? nxdn_save_now(number, ch, &conv->nxdn) : nxdn_conv_save(number, ch, &conv->nxdn);
#endif
#if CONFIG_YSF
	if (ysf)
		*ok = plain ? ysf_save_now(number, ch, &conv->ysf) : ysf_chan_save(number, ch, &conv->ysf);
#endif
#if CONFIG_M17
	if (m17)
		*ok = plain ? m17_save_now(number, ch, &conv->m17) : m17_chan_save(number, ch, &conv->m17);
#endif
	return true;
}
#endif

// The channel editor's whole channel (ui.md 2.1). Writing the channel in use drops its temporary changes: the radio
// core re-reads it (codeplug_serial), and the edited values are what the user wants now. Whether it is the channel in
// use is decided here on the UI task: the job runs on the housekeeping task, which must not touch ui_svc_view. A copy
// of a channel of a kind takes its source's tag (job.id: the source); a plain channel in P25 or NXDN becomes a stored
// one of that kind
static void write_channel_job(void *ctx)
{
	(void)ctx;
	bool ok = false;
	uint16_t from = (uint16_t)job.id;
	bool done = false;
#if CONFIG_DMR
	// Only a write that sets the slot or the contact says why the slot isn't in effect: an override the CPS set on
	// purpose stays quiet when the user renames the channel. Any channel, not only the one in use
	bool slot_set = !codeplug_channel(job.channel, &job_ch) || job_ch.timeslot != job.now.timeslot ||
			job_ch.contact != job.now.contact || job_ch.listen_list != job.now.listen_list ||
			job_ch.mode != job.now.mode;
#endif
#if UI_AIR_CONV
	done = job.air_set && air_conv_save(job.channel, from, &job.now, &job.air, &ok);
#endif
	if (!done && !air_save_now(job.channel, &job.now, &ok))
		ok = codeplug_set_channel(job.channel, &job.now) &&
		     (job.now.kind == CODEPLUG_KIND_NONE ||
#if CONFIG_DMR_AES
		      (job.now.kind == CODEPLUG_KIND_DMR_AES && job.now.aes_ref) ||
#endif
		      from == 0 || from == job.channel ||
		      codeplug_tag_copy(from, job.channel, &job.now));
	if (!ok) {
		save_failed(cp_write_text());
		return;
	}
#if CONFIG_DMR
	if (slot_set)
		slot_note(&job.now);
#endif
	if (job.temp != 0) {
		radio_req_clear_temporary();
	}
}

// conv: the block of a P25, NXDN or YSF channel (the channel editor's), NULL: none given
static bool write_channel_post(uint16_t number, const channel_t *ch, uint16_t from, const void *conv)
{
	if (number == 0 || number > CODEPLUG_CHANNELS_MAX || job_busy()) {
		return false;
	}
	radio_get_view(&ui_svc_view);
	job.channel = number;
	job.temp = !ui_svc_view.vfo && ui_svc_view.channel_number == number && ui_svc_view.temporary;	// here: drop the temporary changes after it
	job.now = *ch;
	job.id = from;
#if UI_AIR_CONV
	job.air_set = conv != NULL;	// before the post: the job may run at once on its own task
	if (conv != NULL)
		job.air = *(const ui_air_conv_t *)conv;
#else
	(void)conv;
#endif
	return cp_post(write_channel_job);
}

bool ui_svc_write_channel(uint16_t number, const channel_t *ch, uint16_t from)
{
	return write_channel_post(number, ch, from, NULL);
}

#if UI_AIR_CONV
bool ui_svc_write_channel_air(uint16_t number, const channel_t *ch, uint16_t from, const ui_air_conv_t *conv)
{
	return write_channel_post(number, ch, from, conv);
}
#endif

#if CONFIG_CONTACT_EDIT
// The contact editor's contact (ui.md 2.4). The radio core's name cache follows codeplug_serial()

static void write_contact_job(void *ctx)
{
	(void)ctx;
	if (!codeplug_set_contact(job.channel, &job.contact)) {
		save_failed(cp_write_text());
	}
}

bool ui_svc_write_contact(uint16_t index, const contact_t *c)
{
	if (index == 0 || index > CODEPLUG_CONTACTS_MAX || job_busy()) {
		return false;
	}
	job.channel = index;
	job.contact = *c;
	return cp_post(write_contact_job);
}
#endif

#if CONFIG_ZONE_EDIT
// The zone editor's changes (ui.md 2.2), queued: Move up pressed again while the last move is still being written
// waits its turn instead of being refused. The UI task adds at zq_head, the job takes from zq_tail. A new zone ahead
// of others or a deleted zone moves zone indexes: the radio core and dual watch follow them through zone_edit's log
// when they see the codeplug change, so the job only writes
#define ZONE_QUEUE	4u
static zone_op_t zq[ZONE_QUEUE];
static volatile uint8_t zq_head, zq_tail;

static tr_id_t zone_edit_text(zone_edit_result_t r)
{
	switch (r) {
	case ZONE_EDIT_FULL: return TRN(STORE_ERR_ZONE_FULL, "Zone full: not saved");
	case ZONE_EDIT_ZONES_FULL: return TRN(ZONE_ERR_NO_ROOM, "No room for another zone");
	case ZONE_EDIT_IN_ZONE: return TRN(STORE_ERR_ALREADY_IN_ZONE, "Already in this zone");
	case ZONE_EDIT_NO_FREE: return TRN(TOAST_NO_FREE_CHANNEL, "No free channel");
	case ZONE_EDIT_NO_NAME: return TRN(TOAST_NAME_FIRST, "Give it a name first");
	case ZONE_EDIT_EDGE: return TRN(STORE_ERR_ALREADY_AT_END, "Already at the end");
	case ZONE_EDIT_NO_ZONE: return TRN(STORE_ERR_ZONE_GONE, "That zone is gone");
	case ZONE_EDIT_NO_CHANNEL: return TRN(STORE_ERR_CHANNEL_GONE, "That channel is gone");
	default: return cp_write_text();
	}
}

// A refusal drops the changes queued after it: they were made on the zone as the UI saw it with this one done
static void zone_edit_job(void *ctx)
{
	(void)ctx;
	while (zq_tail != zq_head) {
		zone_edit_result_t r = zone_edit_apply(&zq[zq_tail % ZONE_QUEUE], NULL);
		if (r != ZONE_EDIT_OK) {
			save_failed(zone_edit_text(r));
			zq_tail = zq_head;
			break;
		}
		zq_tail = (uint8_t)(zq_tail + 1u);
	}
}

// The job, unless one (this or another write) is running: then ui_svc_zone_poll posts it later
static void zone_kick(void)
{
	if (zq_tail != zq_head && !job_busy()) {
		cp_post(zone_edit_job);
	}
}

// The edits queued, dropped with the held write (cp_drop)
static void zone_drop(void)
{
	zq_tail = zq_head;
}

bool ui_svc_zone_edit(const zone_op_t *op)
{
	if ((uint8_t)(zq_head - zq_tail) >= ZONE_QUEUE) {
		return false;
	}
	zq[zq_head % ZONE_QUEUE] = *op;
	zq_head = (uint8_t)(zq_head + 1u);
	zone_kick();
	return true;
}

void ui_svc_zone_poll(void)
{
	zone_kick();
}

bool ui_svc_zone_pending(void)
{
	return zq_tail != zq_head;
}
#endif

#if CONFIG_DMR
typedef struct {
	uint32_t id;
	bool group;
	uint8_t ts;		// the channel's slot
	uint16_t index;		// the best so far
	uint8_t rank;		// its rank: 3 no override, 2 the channel's slot as override, 1 another slot
} target_find_t;

static bool target_find_one(uint16_t index, const contact_t *c, void *ctx)
{
	target_find_t *f = ctx;
	if (c == NULL || c->id != f->id || (c->type != CONTACT_PRIVATE) != f->group)
		return true;
	uint8_t rank = c->timeslot == 0 ? 3 : c->timeslot == f->ts ? 2 : 1;
	if (rank > f->rank) {
		f->rank = rank;
		f->index = index;
	}
	return rank < 3;	// none better than no override: the first of those
}

// A stored contact with this ID and kind becomes the channel's talk target. The target for now used the channel's
// slot (no contact, no override), so one that keeps it is taken first: no override, else the channel's slot as the
// override, else the first found (its override then moves the slot: the radio says so). Two contacts for one
// talkgroup, one with a TS1 override, made a TS2 memory come back on TS1 after the save. Searching the contacts reads
// up to 1024 records, so it is part of the job too. Until it is done the target is a temporary one (ui_svc_talk_to)
static void save_target_job(void *ctx)
{
	(void)ctx;
	if (!codeplug_channel(job.channel, &job_ch)) {
		save_failed(TRN(STORE_ERR_TARGET_CHANNEL_READ, "Couldn't read the channel: for now only"));
		return;
	}
	// A contact record that couldn't be read counts as not stored: nothing is written then
	target_find_t f = { .id = job.id, .group = !job.private_call, .ts = job_ch.timeslot == 2 ? 2 : 1 };
	if (!codeplug_contacts_each(target_find_one, &f)) {
		// A block not read may hold the better contact: write nothing, the target stays for now
		save_failed(TRN(STORE_ERR_TARGET_NOT_WRITTEN, "Codeplug not written: for now only"));
		return;
	}
	uint16_t found = f.index;
	if (found == 0) {
		save_failed(TRN(STORE_ERR_TARGET_NOT_STORED, "Not a stored contact: for now only"));
		return;
	}
	job_ch.contact = found;
	if (!codeplug_set_channel(job.channel, &job_ch)) {
		save_failed(TRN(STORE_ERR_TARGET_NOT_WRITTEN, "Codeplug not written: for now only"));
		return;
	}
	slot_note(&job_ch);
	radio_req_dmr_target_clear();	// the channel's own target is this one now
}

bool ui_svc_save_talk_target(uint32_t id, bool private_call)
{
	if (id == 0)
		return false;
	radio_get_view(&ui_svc_view);
	if (ui_svc_view.state == RS_TX)
		return false;	// the radio refuses a target change during an over: the codeplug would disagree with it
	if (ui_svc_view.vfo) {
		if (!CONFIG_VFO_DMR || ui_svc_view.hotspot)
			return false;
		radio_req_dmr_target(id, private_call);	// the VFO's own target: kept with its settings, nothing to write
		return true;
	}
	if (!take_channel())
		return false;
	job.id = id;
	job.private_call = private_call;
	if (!cp_post(save_target_job))
		return false;
	radio_req_dmr_target(id, private_call);	// in effect at once; the job makes it the channel's
	return true;
}
#endif

// Factory reset: the settings back to the defaults (saved at once), the native area emptied when it holds our data
// or nothing (storage_native_erase leaves another firmware's data alone), then a restart so every task starts from
// the defaults. Never the open-firmware codeplug, the calibration, or the settings ring and journal as raw flash (the
// defaults go in as a new record, through the foreign region guard)
static void factory_reset_job(void *ctx)
{
	(void)ctx;
	settings_t *st = settings_begin();
	uint32_t aes_mi_res = st->aes_mi_res;
	uint32_t aes_migration = st->aes_migration;
	settings_defaults(st);	// cp_flags too: "Use anyway" doesn't outlive a reset
	// AES keys in the open codeplug stay, so the counter and any recovery requirement must stay too.
	st->aes_mi_res = aes_mi_res;
	st->aes_migration = aes_migration;
	board_rx_ext_set(false);
	settings_end(hal_millis());
	codeplug_accept(false);
	bool saved = settings_flush();
	// A detour's hold saves nothing (settings_flush false): no erase then, never half a reset
	storage_native_t n = settings_held() ? STORAGE_NATIVE_FAILED : storage_native_erase();
	if (!saved && storage_ready()) {
		save_failed(TRN(STORE_ERR_RESET_SETTINGS, "Reset: the settings couldn't be saved"));
		return;
	}
	if (n == STORAGE_NATIVE_FAILED && storage_ready()) {
		save_failed(TRN(STORE_ERR_RESET_ERASE, "Reset: native area couldn't be erased"));
		return;
	}
	if (board.system != NULL && board.system->reboot != NULL) {
		(void)crash_reboot(board.system, HAL_REBOOT_NORMAL, CRASH_WHY_SETTINGS_RESET);	// returns only when it failed
	}
	radio_req_reload();	// no restart: the radio core takes the defaults now
}

bool ui_svc_factory_reset(void)
{
	return storage_job_post(factory_reset_job, NULL);
}

#if CONFIG_UI_SETTINGS && CONFIG_DMR_AES
bool ui_svc_aes_migration_required(void)
{
	return settings_aes_migration_required();
}

bool ui_svc_aes_keep_reservation_allowed(void)
{
	return settings_aes_keep_reservation_allowed();
}

static void aes_recover_job(void *ctx)
{
	settings_t *st = settings_begin();
	uint32_t aes_migration = st->aes_migration;
	uint32_t aes_mi_res = st->aes_mi_res;
	bool changed = aes_migration != SETTINGS_AES_READY && settings_aes_recover(st, ctx != NULL);
	settings_end(hal_millis());
	if (!changed) {
		save_failed(TRN(TOAST_SAVE_FAILED, "Couldn't save: try again"));
		return;
	}
	if (!settings_flush()) {
		// A failed write leaves the old decision available for retry.
		st = settings_begin();
		st->aes_migration = aes_migration;
		st->aes_mi_res = aes_mi_res;
		settings_end(hal_millis());
		save_failed(TRN(TOAST_SAVE_FAILED, "Couldn't save: try again"));
		return;
	}
	board.system->reboot(HAL_REBOOT_NORMAL);
}

bool ui_svc_aes_recover(bool keep_reservation)
{
	return storage_ready() && board.system != NULL && board.system->reboot != NULL &&
	       settings_aes_migration_required() && (!keep_reservation || settings_aes_keep_reservation_allowed()) &&
	       storage_job_post(aes_recover_job, (void *)(uintptr_t)keep_reservation);
}
#endif

void ui_svc_boot_text(char line1[17], char line2[17])
{
	codeplug_boot_text(line1, line2);
}

void ui_svc_name_get(uint8_t which, char out[17])
{
	char other[CODEPLUG_NAME_LEN + 1];
	if (which == UI_NAME_RADIO)
		codeplug_radio_name(out);
	else if (which == UI_NAME_BOOT1)
		codeplug_boot_text(out, other);
	else if (which == UI_NAME_BOOT2)
		codeplug_boot_text(other, out);
#if CONFIG_YSF
	else if (which == UI_NAME_YSF_CALL) {
		ysf_radio_t r;

		ysf_radio_load(&r);	// as stored; "" when the radio name gives it
		memcpy(out, r.callsign, sizeof r.callsign);
	}
#endif
#if CONFIG_M17
	else if (which == UI_NAME_M17_CALL) {
		m17_radio_t r;

		m17_radio_load(&r);	// as stored; "" when the YSF record or the radio name gives it
		memcpy(out, r.callsign, sizeof r.callsign);
	}
#endif
#if CONFIG_DSTAR
	else if (which == UI_NAME_DSTAR_CALL || which == UI_NAME_DSTAR_SUFFIX) {
		dstar_radio_t r;

		dstar_radio_load(&r);	// as stored; MY "" when the YSF record gives it
		strcpy(out, which == UI_NAME_DSTAR_CALL ? r.my : r.suffix);	// 8 or 4 characters
	}
#endif
	else
		out[0] = '\0';
}

// The boot lines are one record: the line not changed is read again here, so a CPS write since stays
static void name_job(void *ctx)
{
	(void)ctx;
	char l1[CODEPLUG_NAME_LEN + 1], l2[CODEPLUG_NAME_LEN + 1];
	bool ok;
	if (job.channel == UI_NAME_RADIO) {
		ok = codeplug_set_radio_name(job.name);
#if CONFIG_YSF
	} else if (job.channel == UI_NAME_YSF_CALL) {
		// The YSF record (ysf-codeplug.md 1): the callsign, upper case; empty removes it (the radio name gives one)
		ysf_radio_t r;
		uint8_t rec[YSF_CP_CALL_LEN];
		uint16_t key = (uint16_t)(CODEPLUG_KEY_MODE_SET + CODEPLUG_KIND_YSF);

		memset(&r, 0, sizeof r);
		for (uint8_t i = 0; i < YSF_CP_CALL_LEN && job.name[i]; i++)
			r.callsign[i] = (char)(job.name[i] >= 'a' && job.name[i] <= 'z' ? job.name[i] - 'a' + 'A' : job.name[i]);
		ysf_radio_encode(&r, rec);
		ok = r.callsign[0] ? codeplug_kv_set(key, rec, sizeof rec) : (codeplug_kv_remove(key), true);
#endif
#if CONFIG_M17
	} else if (job.channel == UI_NAME_M17_CALL) {
		// The M17 record (m17-codeplug.md 2), as the YSF one: empty removes it (the YSF record or radio name gives one)
		m17_radio_t r;
		uint8_t rec[M17_CP_CALL_LEN];
		uint16_t key = (uint16_t)(CODEPLUG_KEY_MODE_SET + CODEPLUG_KIND_M17);

		memset(&r, 0, sizeof r);
		for (uint8_t i = 0; i < M17_CP_CALL_LEN && job.name[i]; i++)
			r.callsign[i] = (char)(job.name[i] >= 'a' && job.name[i] <= 'z' ? job.name[i] - 'a' + 'A' : job.name[i]);
		m17_radio_encode(&r, rec);
		ok = r.callsign[0] ? codeplug_kv_set(key, rec, sizeof rec) : (codeplug_kv_remove(key), true);
#endif
#if CONFIG_DSTAR
	} else if (job.channel == UI_NAME_DSTAR_CALL || job.channel == UI_NAME_DSTAR_SUFFIX) {
		dstar_radio_t r;

		dstar_radio_load(&r);	// the rest of the record kept: the message and D-PRS
		char *f = job.channel == UI_NAME_DSTAR_CALL ? r.my : r.suffix;
		size_t max = job.channel == UI_NAME_DSTAR_CALL ? DSTAR_CALL_CHARS : DSTAR_SUFFIX_CHARS;
		size_t i = 0;
		for (; i < max && job.name[i]; i++)
			f[i] = (char)(job.name[i] >= 'a' && job.name[i] <= 'z' ? job.name[i] - 'a' + 'A' : job.name[i]);
		f[i] = '\0';
		ok = dstar_radio_save(&r);
#endif
	} else {
		codeplug_boot_text(l1, l2);
		ok = codeplug_set_boot_text(job.channel == UI_NAME_BOOT1 ? job.name : l1,
					    job.channel == UI_NAME_BOOT2 ? job.name : l2);
	}
	if (!ok)
		save_failed(cp_write_text());
}

#if CONFIG_DSTAR
void ui_svc_dstar_callsign(char out[DSTAR_CALL_CHARS + 1])
{
	dstar_callsign(out);
}

bool ui_svc_dstar_dprs(void)
{
	dstar_radio_t r;

	dstar_radio_load(&r);
	return r.dprs;
}

// job.id: bit 0 the setting's new value, bit 1 which setting (0 Show D-PRS, 1 Send D-PRS)
static void dstar_dprs_job(void *ctx)
{
	(void)ctx;
	dstar_radio_t r;

	dstar_radio_load(&r);
	if (job.id & 2u)
		r.dprs_tx = (job.id & 1u) != 0u;
	else
		r.dprs = (job.id & 1u) != 0u;
	if (!dstar_radio_save(&r))
		save_failed(cp_write_text());
}

bool ui_svc_set_dstar_dprs(bool on)
{
	if (job_busy())
		return false;
	job.id = on ? 1u : 0u;
	return cp_post(dstar_dprs_job);
}

#if CONFIG_DSTAR_TX
bool ui_svc_dstar_dprs_tx(void)
{
	dstar_radio_t r;

	dstar_radio_load(&r);
	return r.dprs_tx;
}

bool ui_svc_set_dstar_dprs_tx(bool on)
{
	if (job_busy())
		return false;
	job.id = 2u | (on ? 1u : 0u);
	return cp_post(dstar_dprs_job);
}
#endif
#endif

bool ui_svc_name_set(uint8_t which, const char *text)
{
	if (which >= UI_NAME_COUNT || job_busy())
		return false;
	job.channel = which;
	strncpy(job.name, text, CODEPLUG_NAME_LEN);
	job.name[CODEPLUG_NAME_LEN] = '\0';
	return cp_post(name_job);
}

#if CONFIG_NXDN
uint16_t ui_svc_nxdn_unit_id(void)
{
	return nxdn_radio_unit_id_stored();
}

static void nxdn_unit_job(void *ctx)
{
	(void)ctx;
	uint8_t rec[NXDN_CP_RADIO_LEN];
	uint16_t key = (uint16_t)(CODEPLUG_KEY_MODE_SET + CODEPLUG_KIND_NXDN);
	bool ok = true;

	if (job.id != 0u) {
		nxdn_unit_id_encode((uint16_t)job.id, rec);
		ok = codeplug_kv_set(key, rec, sizeof rec);
	} else {
		codeplug_kv_remove(key);	// the DMR ID's again
	}
	if (!ok)
		save_failed(cp_write_text());
}

bool ui_svc_set_nxdn_unit_id(uint16_t id)
{
	if (id > NXDN_CP_UNIT_MAX || job_busy())
		return false;
	job.id = id;
	return cp_post(nxdn_unit_job);
}
#endif

#if CONFIG_P25
uint32_t ui_svc_p25_unit_id(void)
{
	return p25_radio_unit_id_stored();
}

static void p25_unit_job(void *ctx)
{
	(void)ctx;
	uint8_t rec[P25_CP_RADIO_LEN];
	uint16_t key = (uint16_t)(CODEPLUG_KEY_MODE_SET + CODEPLUG_KIND_P25);
	bool ok = true;

	if (job.id != 0u) {
		p25_unit_id_encode(job.id, rec);
		ok = codeplug_kv_set(key, rec, sizeof rec);
	} else {
		codeplug_kv_remove(key);	// the DMR ID's again
	}
	if (!ok)
		save_failed(cp_write_text());
}

bool ui_svc_set_p25_unit_id(uint32_t id)
{
	if (id > P25_CP_UNIT_MAX || job_busy())
		return false;
	job.id = id;
	return cp_post(p25_unit_job);
}
#endif

#if CONFIG_KEY_ASSIGN
// --- Side keys (core/input/keyassign.h): the codeplug's quick-key slots, a copy here (UI task only), the key map
// built from them handed to the input task. A codeplug a CPS wrote is read again; a change made in Settings is
// written by a storage job, and until it lands the copy here is the one that counts ---

_Static_assert(UI_KEY_ROLES == KEYASSIGN_ROLES, "a setting pair per role");
static uint16_t key_slots[KEYASSIGN_SLOTS];
static uint16_t key_job_slots[KEYASSIGN_SLOTS];	// what the job writes (filled only while no job is pending)
static uint32_t key_serial;
static bool key_loaded, key_dirty;

static void key_apply(void)
{
	keymap_entry_t map[INPUT_KEYS_MAX];
	uint8_t n = board.keymap_len > INPUT_KEYS_MAX ? INPUT_KEYS_MAX : board.keymap_len;
	keyassign_build(board.keymap, n, board.side_keys, board.side_key_count, key_slots, map);
	keyassign_build_home(map, n, board.home_keys, board.home_key_count, board.side_key_count, key_slots);
	input_set_keymap(map);
}

static void key_load(void)
{
	key_serial = codeplug_serial();
	(void)codeplug_quick_keys(key_slots);	// none stored: all 0, no marker, the board's key map
	key_loaded = true;
	key_apply();
}

// The slots read again at the next poll (the UI task's): a held write of them was dropped
static void key_reload(void)
{
	key_loaded = false;
}

static void key_write_job(void *ctx)
{
	(void)ctx;
	if (!codeplug_set_quick_keys(key_job_slots)) {
		save_failed(TRN(STORE_ERR_KEYS_NOT_SAVED, "Couldn't save the keys: for now only"));
	}
}

void ui_svc_keys_poll(void)
{
	if (!key_loaded) {
		key_load();
	}
	if (key_dirty) {
		if (job_busy()) {
			return;
		}
		memcpy(key_job_slots, key_slots, sizeof(key_job_slots));
		if (cp_post(key_write_job)) {
			key_dirty = false;
		}
		return;
	}
	if (!job_busy() && codeplug_serial() != key_serial) {
		key_load();	// a CPS or TFTP write, or our own job, landed
	}
}

static int32_t key_get(uint8_t id)
{
	if (!key_loaded) {
		key_load();
	}
	uint8_t k = (uint8_t)(id - UI_SET_KEY_FIRST);
	uint8_t fn = keyassign_get(key_slots, k / 2u, (k & 1u) != 0);
	// A home key's slot holding what it can't do (Monitor, Tone burst from a CPS) reads as Default, as it acts
	if (k / 2u >= board.side_key_count && !keyassign_home_allowed(fn, (k & 1u) != 0)) {
		return KEYFN_DEFAULT;
	}
	return fn;
}

uint8_t ui_svc_home_key(uint8_t action, uint8_t gesture, bool home)
{
	if (action < ACT_HOME_KEY_1) {
		return action;
	}
	if (!key_loaded) {
		key_load();
	}
	uint8_t n = board.keymap_len > INPUT_KEYS_MAX ? INPUT_KEYS_MAX : board.keymap_len;
	return keyassign_home_event(action, gesture, home, board.keymap, n, board.home_keys, board.home_key_count,
				    board.side_key_count, key_slots);
}

bool ui_svc_home_key_moves(uint8_t action, bool hold)
{
	if (board.home_key_count == 0) {
		return false;
	}
	if (!key_loaded) {
		key_load();
	}
	uint8_t n = board.keymap_len > INPUT_KEYS_MAX ? INPUT_KEYS_MAX : board.keymap_len;
	return keyassign_home_moves(board.keymap, n, board.home_keys, board.home_key_count, board.side_key_count,
				    key_slots, action, hold);
}

bool ui_svc_key_press_sends(uint8_t action)
{
	if (!key_loaded) {
		key_load();
	}
	uint8_t n = board.keymap_len > INPUT_KEYS_MAX ? INPUT_KEYS_MAX : board.keymap_len;
	return keyassign_press_sends(board.keymap, n, board.side_keys, board.side_key_count, board.home_keys,
				     board.home_key_count, key_slots, action);
}

bool ui_svc_key_offered(uint8_t id, int32_t value)
{
	uint8_t k = (uint8_t)(id - UI_SET_KEY_FIRST);
	if (id < UI_SET_KEY_FIRST || id > UI_SET_KEY_LAST || value < 0 || value >= KEYFN_COUNT) {
		return false;
	}
	if (k / 2u < board.side_key_count) {
		return keyassign_allowed((uint8_t)value, (k & 1u) != 0);
	}
	return k / 2u < board.side_key_count + board.home_key_count &&
	       keyassign_home_allowed((uint8_t)value, (k & 1u) != 0);
}

static bool key_set(uint8_t id, int32_t value)
{
	if (!ui_svc_key_offered(id, value)) {
		return false;
	}
	uint8_t k = (uint8_t)(id - UI_SET_KEY_FIRST);
	if (!key_loaded) {
		key_load();
	}
	keyassign_set(key_slots, k / 2u, (k & 1u) != 0, (uint8_t)value);
	key_apply();
	key_dirty = true;
	return true;
}
#endif

#if CONFIG_HOME_KEYS
// --- Home's number keys (Settings > Keys): the settings area's CODEPLUG_KEY_HOME_FN, a copy here (UI task only). A
// change is written by a storage job, and until it lands the copy is the one that counts, as for the side keys ---
static uint8_t home_fn[UI_HOME_FN_SLOTS];
static uint8_t home_fn_serial;		// codeplug_kv_serial() at the last load
static bool home_fn_loaded, home_fn_dirty;

__attribute__((noinline)) static void home_fn_load(void)
{
	if (home_fn_loaded && (home_fn_dirty || home_fn_serial == codeplug_kv_serial() || job_busy())) {
		return;
	}
	uint8_t rec[UI_HOME_FN_SLOTS];
	home_fn_serial = codeplug_kv_serial();
	home_fn_loaded = true;
	home_fn_dirty = false;
	int len = codeplug_kv_get(CODEPLUG_KEY_HOME_FN, rec, sizeof rec);
	for (int i = 0; i < UI_HOME_FN_SLOTS; i++) {	// a record of presses only has no holds
		uint8_t fn = i < len && rec[i] < UI_HOME_FN_COUNT ? rec[i] : ui_home_fn_default(i);
		home_fn[i] = ui_home_fn_built(fn) ? fn : UI_HOME_FN_NONE;
	}
}

// The codeplug's read again: a held write of ours was dropped
static void home_fn_reload(void)
{
	home_fn_loaded = false;
}

static void home_fn_job(void *ctx)
{
	(void)ctx;
	if (!codeplug_kv_set(CODEPLUG_KEY_HOME_FN, job.home_fn, UI_HOME_FN_SLOTS)) {
		save_failed(TRN(STORE_ERR_KEYS_NOT_SAVED, "Couldn't save the keys: for now only"));
	}
}

void ui_svc_home_keys_poll(void)
{
	if (!home_fn_dirty || job_busy()) {
		return;
	}
	memcpy(job.home_fn, home_fn, sizeof home_fn);	// the job's own bytes: home_fn may change before it runs
	home_fn_dirty = !cp_post(home_fn_job);
}

static int32_t home_fn_get(uint8_t id)
{
	home_fn_load();
	return home_fn[ui_home_fn_slot(id)];
}

static bool home_fn_set(uint8_t id, int32_t value)
{
	if (!ui_home_fn_built(value)) {
		return false;
	}
	home_fn_load();
	home_fn[ui_home_fn_slot(id)] = (uint8_t)value;
	home_fn_dirty = true;
	return true;
}
#endif
