// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// Weak stand-ins for everything in ui_svc.h that another package owns. Each reports "not available", except the
// settings store, which keeps values in RAM so the Settings screens work before storage-cps lands. A package that
// owns one of these defines it without the weak attribute and the linker takes that one.
#include <stddef.h>
#include <string.h>
#include "ui_svc.h"
#include "ui_svc_aprs.h"
#include "audio/rx_agc.h"
#include "settings/settings.h"
#include "radio/digital_agc.h"
#include "radio/scan.h"
#include "board.h"

#define WEAK __attribute__((weak))

// What each package provides, ORed; a package defines its own ui_svc_feat_* when it connects its calls
WEAK uint32_t ui_svc_feat_voice(void) { return 0; }
WEAK void ui_svc_boot_text(char line1[17], char line2[17]) { line1[0] = line2[0] = '\0'; }
WEAK void ui_svc_name_get(uint8_t which, char out[17]) { (void)which; out[0] = '\0'; }
WEAK bool ui_svc_name_set(uint8_t which, const char *text) { (void)which; (void)text; return false; }
WEAK uint32_t ui_svc_feat_data(void) { return 0; }
WEAK uint32_t ui_svc_feat_storage(void) { return 0; }
WEAK uint32_t ui_svc_feat_radio(void) { return 0; }
WEAK uint32_t ui_svc_feat_ext(void) { return 0; }
WEAK uint32_t ui_svc_features(void)
{
	return ui_svc_feat_voice() | ui_svc_feat_data() | ui_svc_feat_storage() | ui_svc_feat_radio() |
		ui_svc_feat_ext();
}

WEAK bool ui_svc_talk_to(uint32_t id, bool private_call, uint8_t life) { (void)id; (void)private_call; (void)life; return false; }
WEAK void ui_svc_focus_target(uint32_t id, bool private_call) { (void)id; (void)private_call; }

WEAK bool ui_svc_dmr_timeslot(uint8_t ts) { (void)ts; return false; }
WEAK bool ui_svc_dmr_color_code(uint8_t cc) { (void)cc; return false; }
WEAK bool ui_svc_vfo_sfr(uint8_t a) { (void)a; return false; }
WEAK bool ui_svc_mode(uint8_t mode) { (void)mode; return false; }
WEAK uint8_t ui_svc_vfo_copy(const radio_view_t *v) { (void)v; return VFO_COPY_NO_VFO; }
WEAK bool ui_svc_hear_all(bool on) { (void)on; return false; }
WEAK bool ui_svc_hear_all_side(uint8_t side) { (void)side; return false; }
WEAK bool ui_svc_privacy(bool on) { (void)on; return false; }
WEAK bool ui_svc_monitor(bool on) { (void)on; return false; }
WEAK bool ui_svc_vox(bool on) { (void)on; return false; }
WEAK bool ui_svc_save_channel(void) { return false; }
WEAK void ui_svc_next_aes_key(channel_t *ch) { (void)ch; }
WEAK bool ui_svc_write_channel(uint16_t number, const channel_t *ch, uint16_t from) { (void)number; (void)ch; (void)from; return false; }
#if CONFIG_YSF
WEAK void ui_svc_ysf_rid(char out[RADIO_YSF_RID_LEN + 1], bool *weak)
{
	out[0] = '\0';
	if (weak)
		*weak = true;
}
WEAK void ui_svc_ysf_callsign(char out[RADIO_YSF_CALL_LEN + 1]) { out[0] = '\0'; }
WEAK bool ui_svc_ysf_dgid(uint8_t dgid, uint16_t chan) { (void)dgid; (void)chan; return false; }
WEAK bool ui_svc_ysf_voice(uint8_t voice, uint16_t chan) { (void)voice; (void)chan; return false; }
#endif
#if CONFIG_NXDN
WEAK uint16_t ui_svc_nxdn_unit_id(void) { return 0; }
WEAK bool ui_svc_set_nxdn_unit_id(uint16_t id) { (void)id; return false; }
#if CONFIG_P25
WEAK uint32_t ui_svc_p25_unit_id(void) { return 0; }
WEAK bool ui_svc_set_p25_unit_id(uint32_t id) { (void)id; return false; }
#endif
#endif
#if UI_AIR_CONV
WEAK bool ui_svc_write_channel_air(uint16_t number, const channel_t *ch, uint16_t from, const ui_air_conv_t *conv)
{
	(void)conv;
	return ui_svc_write_channel(number, ch, from);
}
#endif
#if CONFIG_CONTACT_EDIT
WEAK bool ui_svc_write_contact(uint16_t index, const contact_t *c) { (void)index; (void)c; return false; }
#endif
WEAK bool ui_svc_zone_edit(const zone_op_t *op) { (void)op; return false; }
WEAK void ui_svc_zone_poll(void) { }
WEAK bool ui_svc_zone_pending(void) { return false; }
WEAK bool ui_svc_save_talk_target(uint32_t id, bool private_call) { (void)id; (void)private_call; return false; }

WEAK bool ui_svc_scan(bool on) { (void)on; return false; }
WEAK bool ui_svc_scan_direction(int direction) { (void)direction; return false; }
WEAK bool ui_svc_roam(uint8_t cmd) { (void)cmd; return false; }
#if CONFIG_DMR_TRUNK
WEAK int ui_svc_t3_channel(uint16_t num, const channel_t *ch, bool *usable) { (void)num; (void)ch; (void)usable; return -1; }
WEAK bool ui_svc_t3_name(uint8_t n, char *name) { (void)n; name[0] = '\0'; return false; }
WEAK void ui_svc_t3_cancel(void) {}
WEAK void ui_svc_t3_reject(void) {}
WEAK void ui_svc_t3_poll(uint32_t id) { (void)id; }
WEAK void ui_svc_t3_dial(const char *digits) { (void)digits; }
WEAK bool ui_svc_t3_cli(uint32_t gw, char *out, size_t len) { (void)gw; (void)out; (void)len; return false; }
#endif
WEAK bool ui_svc_scan_skip(void) { return false; }
WEAK void ui_svc_scan_last_heard(void) {}
WEAK bool ui_svc_dual(const ui_dual_ref_t ref[2], uint8_t sel) { (void)ref; (void)sel; return false; }
WEAK bool ui_svc_dual_get(ui_dual_ref_t ref[2], uint8_t *sel) { (void)ref; (void)sel; return false; }
WEAK bool ui_svc_vfo_get(uint8_t index, channel_t *out) { (void)index; (void)out; return false; }
WEAK uint8_t ui_svc_receivers(void) { return 1; }
WEAK bool ui_svc_dual_rx(const radio_view_t *v, uint8_t pane, ui_dual_rx_t *out)
{
	(void)v;
	(void)pane;
	(void)out;
	return false;
}
WEAK void ui_svc_beep(uint8_t beep) { (void)beep; }
WEAK void ui_svc_say(uint8_t what) { (void)what; }
WEAK void ui_svc_say_stop(void) {}
WEAK void ui_svc_say_text(uint32_t seq) { (void)seq; }
WEAK bool ui_svc_voice_pack(char *out, size_t len) { (void)out; (void)len; return false; }
WEAK void ui_svc_vibrate(uint8_t vibe) { (void)vibe; }
WEAK void ui_svc_ptt_block(bool blocked) { (void)blocked; }
WEAK void ui_svc_dtmf_block(bool blocked) { (void)blocked; }
WEAK void ui_svc_volume_hold(bool hold) { (void)hold; }
WEAK void ui_svc_aprs_msg_poll(void) { }
WEAK bool ui_svc_aprs_view(aprs_view_t *v) { memset(v, 0, sizeof(*v)); return false; }
WEAK void ui_svc_poll(void)
{
#if CONFIG_APRS_RX
	ui_svc_aprs_msg_poll();
#endif
}
WEAK void ui_svc_keys_poll(void) { }
WEAK void ui_svc_home_keys_poll(void) { }
WEAK void ui_svc_caller_request(uint8_t mode, uint32_t id) { (void)mode; (void)id; }
WEAK bool ui_svc_caller_poll(const radio_view_t *v) { (void)v; return false; }
#if !CONFIG_RX_AGC
WEAK bool ui_svc_rx_audio_text(uint8_t mode, char *out, size_t len)
{ (void)mode; if (len) out[0] = 0; return false; }
#endif
WEAK const char *ui_svc_caller_text(uint8_t mode, uint32_t id, bool *database)
{ (void)mode; (void)id; *database = false; return ""; }
WEAK const char *ui_svc_p25_name(uint32_t id) { (void)id; return ""; }
// Without key assignment no home key sends ACT_HOME_KEY_n: every action is the key map's
WEAK uint8_t ui_svc_home_key(uint8_t action, uint8_t gesture, bool home) { (void)gesture; (void)home; return action; }
WEAK bool ui_svc_home_key_moves(uint8_t action, bool hold) { (void)action; (void)hold; return false; }
WEAK bool ui_svc_key_press_sends(uint8_t action)
{
	for (uint8_t i = 0; i < board.keymap_len; i++)
		if (board.keymap[i].short_action == action)
			return true;
	return false;
}
WEAK bool ui_svc_key_offered(uint8_t id, int32_t value) { (void)id; (void)value; return false; }
WEAK void ui_svc_apply(uint8_t id, int32_t value) { (void)id; (void)value; }

WEAK uint16_t ui_svc_msg_count(void) { return 0; }
WEAK uint16_t ui_svc_msg_unread(void) { return 0; }
WEAK uint16_t ui_svc_msg_get(uint16_t i, ui_msg_t *out) { (void)i; (void)out; return 0; }
WEAK int ui_svc_msg_find(uint16_t id, ui_msg_t *out, bool mark_read)
{ (void)id; (void)out; (void)mark_read; return -1; }
WEAK bool ui_svc_msg_age(uint16_t i, uint32_t *age_ms) { (void)i; (void)age_ms; return false; }
WEAK bool ui_svc_msg_delete(uint16_t id) { (void)id; return false; }
WEAK bool ui_svc_msg_send(uint32_t dst, bool group, const char *text) { (void)dst; (void)group; (void)text; return false; }
WEAK bool ui_svc_msg_reply(uint16_t id, const char *text) { (void)id; (void)text; return false; }
WEAK bool ui_svc_radio_check(uint32_t id) { (void)id; return false; }
WEAK bool ui_svc_call_alert(uint32_t id) { (void)id; return false; }
WEAK uint8_t ui_svc_ars_state(void) { return UI_ARS_OFF; }

WEAK bool ui_svc_position(ui_position_t *out) { (void)out; return false; }
#if CONFIG_POSITION
WEAK bool ui_svc_position_set_fixed(int32_t lat_e7, int32_t lon_e7) { (void)lat_e7; (void)lon_e7; return false; }
#endif
#if CONFIG_GPS && CONFIG_POSITION && CONFIG_SATELLITE_TLE
WEAK bool ui_svc_position_save_gps(void) { return false; }
#endif
#if CONFIG_CLOCK
WEAK bool ui_svc_clock_now(int64_t *utc_s, uint8_t *src, uint32_t *age_s) { (void)utc_s; (void)src; (void)age_s; return false; }
WEAK bool ui_svc_clock_set(int64_t utc_s) { (void)utc_s; return false; }
#endif
#if CONFIG_SATELLITE_TLE
WEAK uint8_t ui_svc_satellite_count(void) { return 0; }
WEAK bool ui_svc_satellite_get(uint8_t index, satellite_record_t *record)
{
	(void)index;
	(void)record;
	return false;
}
WEAK bool ui_svc_satellite_summary(uint8_t index, satellite_record_brief_t *summary)
{
	(void)index;
	(void)summary;
	return false;
}
WEAK bool ui_svc_satellite_tle_age(uint32_t epoch, uint16_t *age_days)
{
	(void)epoch;
	(void)age_days;
	return false;
}
WEAK uint32_t ui_svc_satellite_generation(void) { return 0u; }
WEAK uint8_t ui_svc_satellite_selected(void) { return SETTINGS_UNSET8; }
WEAK bool ui_svc_satellite_select(uint8_t index) { (void)index; return false; }
WEAK bool ui_svc_satellite_track(bool enabled, uint8_t index) { (void)enabled; (void)index; return false; }
WEAK void ui_svc_satellite_arm(void) { }
WEAK bool ui_svc_satellite_scan(bool enabled) { (void)enabled; return false; }
WEAK void ui_svc_satellite_poll(void) { }
WEAK void ui_svc_satellite_scan_state(uint8_t *status, uint8_t *completed, uint8_t *total, uint8_t *passes)
{
	if (status != NULL) *status = RADIO_SAT_SCAN_UNAVAILABLE;
	if (completed != NULL) *completed = 0u;
	if (total != NULL) *total = 0u;
	if (passes != NULL) *passes = 0u;
}
WEAK bool ui_svc_satellite_pass(uint8_t rank, radio_satellite_pass_t *pass)
{
	(void)rank;
	if (pass != NULL) *pass = (radio_satellite_pass_t){0};
	return false;
}

WEAK bool ui_svc_satellite_pass_summary(uint8_t record_index, satellite_record_brief_t *summary)
{
	(void)record_index;
	if (summary != NULL) *summary = (satellite_record_brief_t){0};
	return false;
}

WEAK bool ui_svc_satellite_oldest_tle_epoch(uint32_t *epoch)
{
	(void)epoch;
	return false;
}

WEAK bool ui_svc_satellite_view(radio_satellite_view_t *view)
{
	if (view != NULL) *view = (radio_satellite_view_t){0};
	return false;
}

WEAK bool ui_svc_satellite_path(satellite_path_view_t *path)
{
	if (path != NULL)
		*path = (satellite_path_view_t){0};
	return false;
}
WEAK bool ui_svc_satellite_replace(uint8_t index, const satellite_tle_lines_t *lines)
{
	(void)index;
	(void)lines;
	return false;
}
WEAK bool ui_svc_satellite_update_busy(void) { return false; }
#endif
WEAK uint8_t ui_svc_gps_power(void) { return UI_GPS_POWER_NONE; }
WEAK bool ui_svc_gps_sat(uint8_t i, ui_gps_sat_t *out) { (void)i; (void)out; return false; }
WEAK bool ui_svc_emergency(bool on) { (void)on; return false; }
WEAK void ui_svc_emergency_dismiss(void) { }
WEAK bool ui_svc_emergency_active(void) { return false; }
WEAK bool ui_svc_factory_reset(void) { return false; }
#if CONFIG_UI_SETTINGS && CONFIG_DMR_AES
WEAK bool ui_svc_aes_migration_required(void) { return false; }
WEAK bool ui_svc_aes_keep_reservation_allowed(void) { return false; }
WEAK bool ui_svc_aes_recover(bool keep_reservation) { (void)keep_reservation; return false; }
#endif
WEAK bool ui_svc_codeplug_answer(uint8_t answer) { (void)answer; return false; }

WEAK bool ui_svc_crash_get(ui_crash_t *out) { (void)out; return false; }
WEAK void ui_svc_crash_seen(void) { }
WEAK void ui_svc_crash_clear(void) { }
WEAK bool ui_svc_crash_send(void) { return false; }
WEAK uint8_t ui_svc_crash_tx_state(void) { return UI_CRASH_TX_IDLE; }
WEAK uint8_t ui_svc_zone_send(uint16_t zone, uint16_t pos, bool one, uint32_t dst, bool group, uint8_t *total)
{
	(void)zone; (void)pos; (void)one; (void)dst; (void)group;
	if (total != NULL)
		*total = 0;
	return 0;
}
WEAK bool ui_svc_zone_offer(ui_zone_offer_t *out) { (void)out; return false; }
WEAK void ui_svc_zone_offer_open(uint32_t serial) { (void)serial; }
WEAK bool ui_svc_zone_offer_pending(void) { return false; }
WEAK bool ui_svc_zone_offer_channel(uint32_t serial, uint16_t i, ui_zone_offer_ch_t *out) { (void)serial; (void)i; (void)out; return false; }
WEAK void ui_svc_zone_offer_reject(uint32_t serial) { (void)serial; }
WEAK bool ui_svc_zone_offer_import(uint32_t serial, uint16_t zone) { (void)serial; (void)zone; return false; }

// Safe defaults (P7): no auto-transmit feature on, tones on, hints on
static int32_t settings[UI_SET_RAM_COUNT] = {
	[UI_SET_KEY_TONES] = 1, [UI_SET_TONE_VOLUME] = 5, [UI_SET_TALK_PERMIT] = 1, [UI_SET_MESSAGE_TONE] = 1,
	[UI_SET_BRIGHTNESS] = 100, [UI_SET_BACKLIGHT_S] = 30, [UI_SET_HINTS] = 1,
	[UI_SET_REPLY_S] = 10, [UI_SET_TOT_S] = 180, [UI_SET_SQUELCH] = 5, [UI_SET_MIC_GAIN] = 5, [UI_SET_ALIAS_SHOW] = 1,
	[UI_SET_PTT_LOCKED] = 1, [UI_SET_LOW_BATTERY] = 15, [UI_SET_LONG_PRESS_MS] = 600, [UI_SET_REPEAT_MS] = 120,
	[UI_SET_ROAM_SURVEY] = 1, [UI_SET_ROAM_BEACON_S] = 60, [UI_SET_ROAM_BEACON_LEN] = 4, [UI_SET_TFTP_WRITE] = 1,
	[UI_SET_MSG_FORMAT] = 255,	// Automatic
	[UI_SET_VIBRATE] = 1, [UI_SET_VOLUME] = RADIO_VOLUME_DEFAULT, [UI_SET_DUAL_DELAY_MS] = RADIO_DUAL_DELAY_MS,
	[UI_SET_BCAST_STEP] = 200,
	[UI_SET_NOISE_REDUCTION] = 1,
};
// (ui_svc_storage.c keeps the ones settings_t has fields for: these are the defaults of the rest, and the UI's
// stand-ins in a build without the store)

#if CONFIG_RX_AGC
static uint8_t rx_audio_preferences[UI_SET_RX_AUDIO_LEVELS - UI_SET_RX_AGC_DMR + 1];
static uint8_t rx_agc_m17;	// M17's choice: its id came later, past the range
#endif
static int8_t tx_audio_preferences[UI_SET_MIC_INPUT - UI_SET_TX_LEVEL_DMR + 1];	// past the table: kept here
static int32_t mic_auto_chosen = 1;	// Mic input Auto: on, as a new radio starts
// Digital AGC (radio/digital_agc.h), past the table too, held as settings_t holds them: the switches as manual bits
// (0 = both On, as the store starts), P25 and NXDN as a choice + 1 (0 = unset)
static uint8_t agc_manual, agc_tx_p25, agc_tx_nxdn;
// The NXDN radio default, past the table too: the store's defaults (4800 bit/s, RX any RAN, TX RAN 1, group 1)
static int32_t nxdn_default[UI_SET_NXDN_TG - UI_SET_NXDN_RATE + 1] = { 0, 0, 1, 1 };
// The scan's wait after a signal, past the table too: the radio core's default
static int32_t scan_delay_ms = RADIO_SCAN_DELAY_MS;
static int32_t scan_resume = SCAN_RESUME_CARRIER, scan_hold_s = RADIO_SCAN_HOLD_S;	// and its resume mode and hold
static int32_t ysf_vfo[2];	// the VFO in YSF, past the table too: DN Wide
static int32_t m17_vfo[2];	// the VFO in M17, past the table too: CAN 0, only its own
static uint8_t tx_level_m17;	// M17 TX level, past the table too: a choice + 1, 0 = unset (DAGC_M17_TX_DB)
static int32_t sat_squelch = SETTINGS_SAT_SQUELCH_OPEN;	// Pass squelch, past the table too: the store's default
static int32_t p25_default[2] = { SETTINGS_P25_NAC, SETTINGS_P25_TG };	// the P25 radio default, past the table too
static int32_t hold_updown = UI_HOLD_UPDOWN_SCAN;	// Hold Up/Down, past the table too
static int32_t click_suppress = 1;	// Click suppress, past the table too
static int32_t knob_home = UI_KNOB_CHANNEL;	// Knob, past the table too
static int32_t knob_sticky, knob_job = UI_KNOB_CHANNEL;	// Knob sticky and its job, past the table too
static bool menu_list;		// Menu style, past the table too: Grid
static bool home_keys;		// Number keys, and what each does
static uint8_t home_fn[UI_HOME_FN_SLOTS] = { UI_HOME_FN_SCAN, UI_HOME_FN_POWER, UI_HOME_FN_TALK, UI_HOME_FN_ZONES,
	CONFIG_CHANNEL_LIST ? UI_HOME_FN_CHANNELS : UI_HOME_FN_NONE, UI_HOME_FN_CONTACTS,
	CONFIG_DUAL_WATCH ? UI_HOME_FN_DUAL : UI_HOME_FN_NONE, UI_HOME_FN_MONITOR,
	CONFIG_SATELLITE_TLE ? UI_HOME_FN_SATELLITE : UI_HOME_FN_NONE };
static int32_t callsigns_phonetic;	// Callsigns, past the table too: letters
static int32_t mdc_default[3];	// the radio-wide MDC-1200 ID, when it is sent and the MDC roger: none, off, off
static uint8_t speaker_chosen;		// Speaker, past the table too: 0 = the board's default
static int8_t fm_rx_chosen = -1;	// FM receive level, past the table too: -1 = the board's top
static int32_t tone_hold;		// Experimental squelch, past the table too: Off
static int32_t sql_floor[2] = { RADIO_FLOOR_SEED_DBM, RADIO_FLOOR_SEED_DBM };	// its On-Manual floors
#if CONFIG_RX_AGC
// The RX choice in force for every mode, after a row or the switch changed
static void agc_rx_configure(void)
{
	for (unsigned mode = 0; mode < RX_AGC_MODES; mode++)
		rx_agc_configure((rx_agc_mode_t)mode, dagc_rx((agc_manual & SETTINGS_AGC_RX_MANUAL) != 0,
			mode == RX_AGC_M17 ? rx_agc_m17 : rx_audio_preferences[mode], board.rx_agc_default_db));
}
#endif
int32_t ui_svc_ram_get(uint8_t id)
{
	if (id >= UI_SET_TX_LEVEL_DMR && id <= UI_SET_MIC_INPUT)
		return tx_audio_preferences[id - UI_SET_TX_LEVEL_DMR];
	if (id == UI_SET_AGC_RX_AUTO || id == UI_SET_AGC_TX_AUTO)
		return (agc_manual & (id == UI_SET_AGC_RX_AUTO ? SETTINGS_AGC_RX_MANUAL : SETTINGS_AGC_TX_MANUAL)) == 0;
	if (id == UI_SET_TX_LEVEL_P25)
		return dagc_tx_p25_stored(agc_tx_p25, board.tx_level_default_db);
	if (id == UI_SET_TX_LEVEL_NXDN)
		return dagc_tx_nxdn_stored(agc_tx_nxdn, (uint8_t)tx_audio_preferences[0]);
	if (id >= UI_SET_NXDN_RATE && id <= UI_SET_NXDN_TG)
		return nxdn_default[id - UI_SET_NXDN_RATE];
	if (id == UI_SET_SCAN_DELAY_MS)
		return scan_delay_ms;
	if (id == UI_SET_SCAN_RESUME)
		return scan_resume;
	if (id == UI_SET_SCAN_HOLD_S)
		return scan_hold_s;
	if (id == UI_SET_YSF_VOICE || id == UI_SET_YSF_NARROW)
		return ysf_vfo[id - UI_SET_YSF_VOICE];
	if (id == UI_SET_M17_CAN || id == UI_SET_M17_HEAR_ANY)
		return m17_vfo[id - UI_SET_M17_CAN];
	if (id == UI_SET_TX_LEVEL_M17)
		return dagc_tx_m17_stored(tx_level_m17);
	if (id == UI_SET_SAT_SQUELCH)
		return sat_squelch;
	if (id == UI_SET_P25_NAC || id == UI_SET_P25_TG)
		return p25_default[id - UI_SET_P25_NAC];
	if (id == UI_SET_HOLD_UPDOWN)
		return hold_updown;
	if (id == UI_SET_CLICK_SUPPRESS)
		return click_suppress;
	if (id == UI_SET_TONE_HOLD)
		return tone_hold;
	if (id == UI_SET_SQL_FLOOR_VHF || id == UI_SET_SQL_FLOOR_UHF)
		return sql_floor[id - UI_SET_SQL_FLOOR_VHF];
	if (id == UI_SET_KNOB_HOME)
		return knob_home;
	if (id == UI_SET_KNOB_STICKY)
		return knob_sticky;
	if (id == UI_SET_KNOB_JOB)
		return knob_job;
	if (id == UI_SET_HOME_KEYS)
		return home_keys;
	if (id == UI_SET_MENU_LIST)
		return menu_list;
	if (ui_home_fn_slot(id) >= 0)
		return home_fn[ui_home_fn_slot(id)];
	if (id >= UI_SET_MDC_ID && id <= UI_SET_MDC_ROGER)
		return mdc_default[id - UI_SET_MDC_ID];
	if (id == UI_SET_CALLSIGNS)
		return callsigns_phonetic;
	if (id == UI_SET_MIC_AUTO)
		return mic_auto_chosen;
	if (id == UI_SET_SPEAKER)
		return hal_speaker_set(board.audio, speaker_chosen);
	if (id == UI_SET_FM_RX_LEVEL)
		return hal_fm_rx_level(board.radio, fm_rx_chosen);
#if CONFIG_RX_AGC
	if (id >= UI_SET_RX_AGC_DMR && id <= UI_SET_RX_AUDIO_LEVELS)
		return rx_audio_preferences[id - UI_SET_RX_AGC_DMR];
	if (id == UI_SET_RX_AGC_M17)
		return rx_agc_m17;
#endif
	return id < UI_SET_RAM_COUNT ? settings[id] : 0;
}

bool ui_svc_ram_set(uint8_t id, int32_t value)
{
#if CONFIG_RX_AGC
	if (id >= UI_SET_RX_AGC_DMR && id <= UI_SET_RX_AUDIO_LEVELS) {
		uint8_t choice = id == UI_SET_RX_AUDIO_LEVELS ? value != 0 :
			value >= 0 && value < (int32_t)RX_AGC_TARGETS ? (uint8_t)value : 0;
		rx_audio_preferences[id - UI_SET_RX_AGC_DMR] = choice;
		if (id != UI_SET_RX_AUDIO_LEVELS)
			agc_rx_configure();
		return true;
	}
	if (id == UI_SET_RX_AGC_M17) {
		rx_agc_m17 = value >= 0 && value < (int32_t)RX_AGC_TARGETS ? (uint8_t)value : 0;
		agc_rx_configure();
		return true;
	}
#endif
	if (id == UI_SET_AGC_RX_AUTO || id == UI_SET_AGC_TX_AUTO) {
		uint8_t bit = id == UI_SET_AGC_RX_AUTO ? SETTINGS_AGC_RX_MANUAL : SETTINGS_AGC_TX_MANUAL;
		agc_manual = (uint8_t)(value != 0 ? agc_manual & ~bit : agc_manual | bit);
#if CONFIG_RX_AGC
		agc_rx_configure();
#endif
		return true;
	}
	if (id == UI_SET_TX_LEVEL_P25 || id == UI_SET_TX_LEVEL_NXDN) {
		uint8_t raw = (uint8_t)(value >= 0 && value < (int32_t)TX_LEVEL_CHOICES ? value + 1 : 1);
		*(id == UI_SET_TX_LEVEL_P25 ? &agc_tx_p25 : &agc_tx_nxdn) = raw;
		return true;
	}
	if (id >= UI_SET_TX_LEVEL_DMR && id <= UI_SET_MIC_INPUT) {
		tx_audio_preferences[id - UI_SET_TX_LEVEL_DMR] = (int8_t)value;
		return true;
	}
	if (id >= UI_SET_NXDN_RATE && id <= UI_SET_NXDN_TG) {
		nxdn_default[id - UI_SET_NXDN_RATE] = value;
		return true;
	}
	if (id == UI_SET_SCAN_DELAY_MS) {
		if (value < 0 || value > (int32_t)RADIO_SCAN_DELAY_MAX_MS)
			return false;
		scan_delay_ms = value;
		return true;
	}
	if (id == UI_SET_SCAN_RESUME) {
		if (value < SCAN_RESUME_TIME || value > SCAN_RESUME_STOP)
			return false;
		scan_resume = value;
		return true;
	}
	if (id == UI_SET_SCAN_HOLD_S) {
		if (value < 0 || value > (int32_t)RADIO_SCAN_HOLD_MAX_S)
			return false;
		scan_hold_s = value;
		return true;
	}
	if (id == UI_SET_YSF_VOICE || id == UI_SET_YSF_NARROW) {
		if (value < 0 || value > (id == UI_SET_YSF_VOICE ? 2 : 1))
			return false;
		ysf_vfo[id - UI_SET_YSF_VOICE] = value;
		return true;
	}
	if (id == UI_SET_P25_NAC || id == UI_SET_P25_TG) {
		if (id == UI_SET_P25_NAC ? value < 0 || value > (int32_t)SETTINGS_P25_NAC_MAX : value < 1 || value > 0xFFFF)
			return false;
		p25_default[id - UI_SET_P25_NAC] = value;
		return true;
	}
	if (id == UI_SET_M17_CAN || id == UI_SET_M17_HEAR_ANY) {
		if (value < 0 || value > (id == UI_SET_M17_CAN ? 15 : 1))
			return false;
		m17_vfo[id - UI_SET_M17_CAN] = value;
		return true;
	}
	if (id == UI_SET_TX_LEVEL_M17) {
		if (value < 0 || value >= (int32_t)TX_LEVEL_CHOICES)
			return false;
		tx_level_m17 = (uint8_t)(value + 1);
		return true;
	}
	if (id == UI_SET_SAT_SQUELCH) {
		if (value < 0 || value > (int32_t)SETTINGS_SAT_SQUELCH_NORMAL)
			return false;
		sat_squelch = value;
		return true;
	}
	if (id == UI_SET_HOLD_UPDOWN) {
		if (value < 0 || value > (int32_t)UI_HOLD_UPDOWN_NOTHING)
			return false;
		hold_updown = value;
		return true;
	}
	if (id == UI_SET_CLICK_SUPPRESS) {
		click_suppress = value != 0;
		return true;
	}
	if (id == UI_SET_TONE_HOLD) {
		if (value < RADIO_TSQ_OFF || value > RADIO_TSQ_MANUAL)
			return false;
		tone_hold = value;
		return true;
	}
	if (id == UI_SET_SQL_FLOOR_VHF || id == UI_SET_SQL_FLOOR_UHF) {
		if (value < RADIO_FLOOR_MIN_DBM || value > RADIO_FLOOR_MAX_DBM)
			return false;
		sql_floor[id - UI_SET_SQL_FLOOR_VHF] = value;
		return true;
	}
	if (id == UI_SET_KNOB_HOME) {
		if (value < 0 || value >= UI_KNOB_JOBS)
			return false;
		knob_home = value;
		return true;
	}
	if (id == UI_SET_KNOB_STICKY) {
		knob_sticky = value != 0;
		return true;
	}
	if (id == UI_SET_KNOB_JOB) {
		if (value < 0 || value >= UI_KNOB_JOBS)
			return false;
		knob_job = value;
		return true;
	}
	if (id == UI_SET_HOME_KEYS) {
		home_keys = value != 0;
		return true;
	}
	if (id == UI_SET_MENU_LIST) {
		menu_list = value != 0;
		return true;
	}
	if (ui_home_fn_slot(id) >= 0) {
		if (!ui_home_fn_built(value))
			return false;
		home_fn[ui_home_fn_slot(id)] = (uint8_t)value;
		return true;
	}
	if (id >= UI_SET_MDC_ID && id <= UI_SET_MDC_ROGER) {
		if (value < 0 || value > (id == UI_SET_MDC_ID ? 0xFFFF : id == UI_SET_MDC_WHEN ? 3 : 1))
			return false;
		mdc_default[id - UI_SET_MDC_ID] = value;
		return true;
	}
	if (id == UI_SET_CALLSIGNS) {
		if (value != 0 && value != 1)
			return false;
		callsigns_phonetic = value;
		return true;
	}
	if (id == UI_SET_MIC_AUTO) {
		mic_auto_chosen = value != 0;
		return true;
	}
	if (id == UI_SET_SPEAKER) {
		if (value <= 0 || value > SPEAKER_ALL || hal_speaker_set(board.audio, (uint8_t)value) != (uint8_t)value)
			return false;
		speaker_chosen = (uint8_t)value;
		return true;
	}
	if (id == UI_SET_FM_RX_LEVEL) {
		if (!hal_fm_rx_level_ok(board.radio, value))
			return false;
		fm_rx_chosen = (int8_t)value;
		return true;
	}
	if (id >= UI_SET_RAM_COUNT)
		return false;	// past the table (RAM is short): the codeplug's, set through ui_svc_storage.c
	settings[id] = value;
	return true;
}

static int32_t master_power = -1;
WEAK int32_t ui_svc_setting_get(uint8_t id) { return id == UI_SET_MASTER_POWER ? master_power : ui_svc_ram_get(id); }
WEAK bool ui_svc_setting_set(uint8_t id, int32_t value)
{
	if (id == UI_SET_MASTER_POWER) {
		master_power = value;
		return true;
	}
	return ui_svc_ram_set(id, value);
}

// Mic input Auto's stand-in: a learned step the UI can show and reset (ui_svc_mic_auto_learn sets one in a test)
static int8_t mic_auto_learned;
static int8_t mic_auto_avg = -96;
void ui_svc_mic_auto_learn(int8_t step, int8_t avg_db)
{
	mic_auto_learned = step;
	mic_auto_avg = avg_db;
}
WEAK int8_t ui_svc_mic_level(int8_t *avg_db, bool *have_avg)
{
	*avg_db = mic_auto_avg;
	*have_avg = mic_auto_avg > -96;
	return mic_auto_chosen ? mic_auto_learned : tx_audio_preferences[UI_SET_MIC_INPUT - UI_SET_TX_LEVEL_DMR];
}
WEAK void ui_svc_mic_auto_poll(bool transmitting) { (void)transmitting; }
WEAK void ui_svc_mic_auto_reset(void)
{
	mic_auto_learned = 0;
}

#if CONFIG_MIC_TEST
__attribute__((weak)) bool ui_svc_mic_test(uint8_t command) { return false; }
__attribute__((weak)) uint8_t ui_svc_mic_test_state(void) { return MIC_TEST_OFF; }
__attribute__((weak)) void ui_svc_mic_test_view(mic_test_view_t *out) { memset(out, 0, sizeof *out); }
#endif

#if CONFIG_P25_PARROT
__attribute__((weak)) bool ui_svc_p25_parrot(uint8_t command, bool agc, int8_t target) { return false; }
__attribute__((weak)) bool ui_svc_codec_diagnostic(uint8_t command, bool agc, int8_t target, uint8_t mode, bool dc) { return false; }
__attribute__((weak)) uint8_t ui_svc_p25_parrot_state(void) { return P25_PARROT_OFF; }
__attribute__((weak)) void ui_svc_p25_parrot_view(p25_parrot_view_t *out)
{
	memset(out, 0, sizeof *out);
	out->input_db10 = out->encoder_db10 = out->output_db10 = out->mic_ac_db10 = out->conditioned_db10 = -960;
}
#endif
