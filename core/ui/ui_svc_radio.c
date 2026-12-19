// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// The ui_svc.h calls the radio core answers: the talk target and the one-shot target of the focused row
// (docs/spec/dmr-voice.md), the temporary channel changes (timeslot, color code, mode), the hear all, monitor and VOX
// latches, privacy with the stored key, scan, key beeps and the radio's settings (docs/spec/radio-features.md).
// These are the strong definitions; ui_svc_stub.c keeps the weak ones for what other packages still have to provide.
#include "ui_svc.h"
#include "board.h"
#include "hal_time.h"
#include "radio/speaker_out.h"
#include "radio/radio.h"
#include "radio/beep.h"
#include "radio/vibe.h"
#include "radio/mic_gain.h"
#include "radio/ref_trim.h"
#include "radio/radio_cwid.h"
#include "radio/radio_bcast.h"
#include "codeplug/codeplug_modes.h"	// channel kinds: a trunked one is never watched
#include "input/input.h"
#include "settings/settings.h"
#include "fmt.h"
#if CONFIG_VOICE_PROMPTS
#include "voice/voice_play.h"
#endif
#include "radio/digital_agc.h"
#include "audio/mic_auto.h"
#include <string.h>
#include "config.h"
#if CONFIG_POSITION
#include "position/position.h"
#endif
#if CONFIG_DMR_PRIVACY
#include "dmr/dmrPrivacy.h"
#endif
#if CONFIG_DMR
#include "dmr/ambe/ambeVoice.h"
#include "dsp/tx_level.h"
#endif
#if CONFIG_NXDN
#include "radio/radio_nxdn.h"
#endif
#if CONFIG_YSF
#include "radio/radio_ysf.h"
#endif
#if CONFIG_P25
#include "radio/radio_p25.h"
#include "p25/p25Voice.h"
#endif
#if CONFIG_M17
#include "radio/radio_m17.h"
#endif
#if CONFIG_DSTAR
#include "radio/radio_dstar.h"
#endif


uint32_t ui_svc_feat_voice(void)
{
	uint32_t f = CONFIG_FM ? UI_FEAT_MONITOR_LATCH : 0;
	if (CONFIG_VOX) {
		f |= UI_FEAT_VOX;
	}
	if (CONFIG_DMR) {
		f |= UI_FEAT_TALK_TARGET | UI_FEAT_TIMESLOT | UI_FEAT_COLOR_CODE | UI_FEAT_HEAR_ALL;
		if (CONFIG_FM) {
			f |= UI_FEAT_MODE;
		}
		if (CONFIG_DMR_PRIVACY) {
			f |= UI_FEAT_PRIVACY;
		}
	}
	return f;
}

// The radio core's settings, read again for every change so one made elsewhere (the debug link, a host, the radio
// core) is kept. radio_get_settings answers with the last ones set until the radio task has taken them in, so a run
// of changes (ui_svc_apply, ui_svc_vox) never reads back a value from before its own last one. Static: off the UI
// task's stack
static radio_settings_t rs;

static radio_settings_t *rs_copy(void)
{
	radio_get_settings(&rs);
	return &rs;
}

static void rs_send(const radio_settings_t *was)
{
	if (memcmp(was, &rs, sizeof rs) != 0) {
		radio_set_settings(&rs);
	}
}

#if CONFIG_FM
// FM monitor latch: the squelch held open until off (a press of the MONITOR key ends it too)
bool ui_svc_monitor(bool on)
{
	radio_req_monitor(on);
	return true;
}
#endif

#if CONFIG_VOX
// VOX on every FM channel, or off (radio_settings_t.vox; saved by the radio core). view.vox_on says whether it listens.
// False on a radio that can't measure the mic (no mic_level): the radio core would never key, so "VOX on" would be wrong
__attribute__((noinline)) bool ui_svc_vox(bool on)	// its copy of the settings stays off the Quick key's frame
{
	if (on && (board.power == NULL || board.power->mic_level == NULL)) {
		return false;
	}
	radio_settings_t was = *rs_copy();
	rs.vox = on ? RADIO_VOX_ALL : RADIO_VOX_OFF;
	if (on && rs.vox_level == 0) {
		rs.vox_level = 5;
	}
	rs_send(&was);
	return true;
}
#endif

// Outside the DMR block: an FM-only build has a VFO too, and the weak stub would refuse every copy as "no VFO"
uint8_t ui_svc_vfo_copy(const radio_view_t *v)
{
	radio_vfo_copy_t r = radio_vfo_copy_check(v);
	if (r == VFO_COPY_OK) {
		radio_req_vfo_copy();
	}
	return (uint8_t)r;
}

#if CONFIG_DMR
// Only changes go to the radio core (the UI calls this on every redraw of a list's focus)
void ui_svc_focus_target(uint32_t id, bool private_call)
{
	static uint32_t last_id;
	static bool last_private, sent;
	if (sent && id == last_id && private_call == last_private) {
		return;
	}
	sent = true;
	last_id = id;
	last_private = private_call;
	radio_req_dmr_focus(id, private_call);
}

bool ui_svc_dmr_timeslot(uint8_t ts)
{
	if (ts != 1 && ts != 2) {
		return false;
	}
	radio_req_dmr_timeslot(ts);
	return true;
}

bool ui_svc_dmr_color_code(uint8_t cc)
{
	if (cc > 15) {
		return false;
	}
	radio_req_dmr_color_code(cc);
	return true;
}

bool ui_svc_vfo_sfr(uint8_t a)
{
#if CONFIG_SFR
	radio_req_vfo_sfr(a);
	return true;
#else
	(void)a;
	return false;
#endif
}

#if CONFIG_YSF
void ui_svc_ysf_rid(char out[RADIO_YSF_RID_LEN + 1], bool *weak)
{
	radio_ysf_rid(out, weak);
}

bool ui_svc_ysf_wx(uint8_t cmd, uint32_t arg, const char *text)
{
	radio_get_view(&ui_svc_view);
	if (ui_svc_view.ch.mode != RADIO_MODE_YSF)
		return false;
	radio_req_ysf_wx(cmd, arg, text);
	return true;
}

void ui_svc_ysf_wx_state(radio_ysf_wx_t *out)
{
	radio_ysf_wx(out);
}

bool ui_svc_ysf_wx_room(uint8_t i, ysf_wx_room_t *out)
{
	return radio_ysf_wx_room(i, out);
}

bool ui_svc_ysf_dgid(uint8_t dgid, uint16_t chan)
{
	if (dgid > RADIO_YSF_DGID_MAX)
		return false;
	radio_ysf_settings_t s = { 0 };
	uint32_t target = radio_get_selected_vfo_memory(RADIO_MODE_YSF, NULL);
	uint32_t fields;
	if (chan == 0) {
		s.tx_dgid = dgid;
		s.rx_dgid = dgid;
		fields = RADIO_AIR_FIELD(radio_ysf_settings_t, tx_dgid) | RADIO_AIR_FIELD(radio_ysf_settings_t, rx_dgid);
	} else {
		s.temp_chan = chan;
		s.temp_dgid = dgid;
		fields = RADIO_AIR_FIELD(radio_ysf_settings_t, temp_chan) | RADIO_AIR_FIELD(radio_ysf_settings_t, temp_dgid);
	}
	radio_req_ysf_settings(&s, target, fields | RADIO_AIR_SELECTED | RADIO_AIR_TEMPORARY);
	return true;
}

__attribute__((noinline)) bool ui_svc_ysf_voice(uint8_t voice, uint16_t chan)
{
	if (voice > YSF_CP_VOICE_VD1 || (!CONFIG_YSF_VW && voice == YSF_CP_VOICE_VW))
		return false;
	if (chan == 0)
		return ui_svc_setting_set(UI_SET_YSF_VOICE, voice);
	radio_ysf_settings_t s = { .temp_voice_chan = chan, .temp_voice = voice };
	uint32_t target = radio_get_selected_vfo_memory(RADIO_MODE_YSF, NULL);
	uint32_t edit = RADIO_AIR_FIELD(radio_ysf_settings_t, temp_voice_chan) |
			RADIO_AIR_FIELD(radio_ysf_settings_t, temp_voice) | RADIO_AIR_SELECTED | RADIO_AIR_TEMPORARY;
	radio_req_ysf_settings(&s, target, edit);
	return true;
}

void ui_svc_ysf_callsign(char out[RADIO_YSF_CALL_LEN + 1])
{
	char name[CODEPLUG_NAME_LEN + 1];

	ui_svc_name_get(UI_NAME_RADIO, name);
	radio_ysf_callsign(name, out);
}
#endif

#if CONFIG_FM
bool ui_svc_mode(uint8_t mode)
{
	if (mode != RADIO_MODE_FM && mode != RADIO_MODE_DMR && !(mode == RADIO_MODE_P25 && CONFIG_P25) &&
	    !(mode == RADIO_MODE_NXDN && CONFIG_NXDN) && !(mode == RADIO_MODE_YSF && CONFIG_YSF) &&
	    !(mode == RADIO_MODE_M17 && CONFIG_M17) && !(mode == RADIO_MODE_DSTAR && CONFIG_DSTAR)) {
		return false;
	}
	radio_req_mode(mode);
	return true;
}
#endif

bool ui_svc_hear_all(bool on)
{
	radio_req_dmr_hear_all(on);
	return true;
}

bool ui_svc_hear_all_side(uint8_t side)
{
	radio_req_dual_hear_all(side);
	return true;
}

#if CONFIG_DMR_PRIVACY
// On: the key slot in use (settings_t.privacy_active), else the first slot holding a valid key. False when no slot
// does (the UI says to add one). Off keeps the key in its slot (settings-store.md 3.1)
bool ui_svc_privacy(bool on)
{
	if (!on) {
		radio_req_dmr_privacy(DMR_PRIVACY_OFF, 0);
		return true;
	}
	static settings_t st;	// too big for the UI task's stack
	settings_read(&st);
	for (int pass = 0; pass < 2; pass++) {
		for (uint8_t i = 0; i < SETTINGS_PRIVACY_KEYS; i++) {
			if (pass == 0 && i + 1u != st.privacy_active) {
				continue;
			}
			uint8_t type = st.privacy_type[i];
			uint16_t key = (uint16_t)st.privacy_key[i];
			if (type != DMR_PRIVACY_OFF && type < DMR_PRIVACY_NUM_TYPES && st.privacy_key[i] <= 0xFFFFu &&
					dmrPrivacyKeyIsValid((dmrPrivacyType_t)type, key)) {
				radio_req_dmr_privacy(type, key);
				return true;
			}
		}
	}
	return false;
}
#endif
#endif

#if CONFIG_M17
void ui_svc_m17_callsign(char out[M17_CP_CALL_LEN + 1])
{
	char name[CODEPLUG_NAME_LEN + 1];

	ui_svc_name_get(UI_NAME_RADIO, name);
	m17_callsign(name, out);
}
#endif

#if CONFIG_DMR_ROAMING
bool ui_svc_roam(uint8_t cmd)
{
	radio_req_roam(cmd);
	return true;
}
#endif

uint32_t ui_svc_feat_radio(void)
{
	bool motor = CONFIG_VIBRATE && board.power != NULL && board.power->vibrate != NULL;
	bool knob = radio_volume_follows_knob();
	return (CONFIG_SCAN ? UI_FEAT_SCAN : 0) | (CONFIG_DMR_ROAMING ? UI_FEAT_ROAMING : 0) |
	       (motor ? UI_FEAT_VIBRATE : 0) | (radio_volume_soft() ? UI_FEAT_VOLUME : 0) |
	       (knob ? UI_FEAT_VOLUME_KNOB : 0) |
	       (radio_bcast_capable() ? UI_FEAT_BCAST : 0) | (CONFIG_POSITION && board_has_gps() ? UI_FEAT_GPS : 0) |
	       (ref_trim_available() ? UI_FEAT_REF_TRIM : 0) |
	       (speaker_out_available() != 0 ? UI_FEAT_SPEAKER_SELECT : 0) |
#if CONFIG_P25
	       (radio_p25_fits() ? UI_FEAT_P25 : 0) |
#endif
#if CONFIG_NXDN
	       (radio_nxdn_fits() ? UI_FEAT_NXDN : 0) |
#endif
#if CONFIG_YSF
	       (radio_ysf_fits() ? UI_FEAT_YSF : 0) |
#endif
#if CONFIG_M17
	       (radio_m17_fits() ? UI_FEAT_M17 : 0) |
#endif
#if CONFIG_DSTAR
	       (radio_dstar_fits() ? UI_FEAT_DSTAR : 0) |
#endif
	       0;
}

#if CONFIG_NXDN
// The talk target in NXDN on the radio's settings (ui_nxdn_on_settings): the RAM settings' call. TEMPORARY sets it
// (the UI counts it temporary while it isn't the stored talk group); PERMANENT makes a group the stored talk group (a
// unit stays a call for now: the radio default holds a group); DEFAULT goes back to the stored talk group
static bool nxdn_talk_to(uint32_t id, bool private_call, uint8_t life)
{
	radio_vfo_memory_t memory;
	radio_nxdn_settings_t n = { 0 };
	uint16_t dst;

	uint32_t target = radio_get_selected_vfo_memory(RADIO_MODE_NXDN, &memory);
	uint32_t edit = RADIO_AIR_FIELD(radio_nxdn_settings_t, tx_dst) |
			RADIO_AIR_FIELD(radio_nxdn_settings_t, unit_call) | RADIO_AIR_SELECTED | RADIO_AIR_TEMPORARY;
	if (life == UI_TALK_DEFAULT) {
		n.tx_dst = target != 0 ? memory.air.nxdn.settings.tx_dst : (uint16_t)ui_svc_setting_get(UI_SET_NXDN_TG);
		n.unit_call = target != 0 && memory.air.nxdn.settings.unit_call;
		radio_req_nxdn_settings(&n, target, edit);
		return true;
	}
	if ((life != UI_TALK_TEMPORARY && life != UI_TALK_PERMANENT) || !ui_nxdn_talk_id(id, &dst))
		return false;
	if (life == UI_TALK_PERMANENT && !private_call)
		return ui_svc_setting_set(UI_SET_NXDN_TG, dst);	// stored, and in force at once
	n.tx_dst = dst;
	n.unit_call = private_call;
	radio_req_nxdn_settings(&n, target, edit);
	return true;
}
#endif

#if CONFIG_P25
// The talk target in conventional P25 on the radio's settings (ui_p25_on_settings), as nxdn_talk_to: TEMPORARY sets
// the RAM settings' call, PERMANENT makes a group the stored talk group (a unit stays a call for now), DEFAULT goes
// back to the stored talk group (ADR 009 3.7, 7)
static bool p25_talk_to(uint32_t id, bool private_call, uint8_t life)
{
	radio_vfo_memory_t memory;
	radio_p25_settings_t p = { 0 };
	uint32_t dst;

	uint32_t target = radio_get_selected_vfo_memory(RADIO_MODE_P25, &memory);
	uint32_t edit = RADIO_AIR_FIELD(radio_p25_settings_t, tx_dst) |
			RADIO_AIR_FIELD(radio_p25_settings_t, unit_call) | RADIO_AIR_SELECTED | RADIO_AIR_TEMPORARY;
	if (life == UI_TALK_DEFAULT) {
		p.tx_dst = target != 0 ? memory.air.p25.tx_dst : (uint32_t)ui_svc_setting_get(UI_SET_P25_TG);
		p.unit_call = target != 0 && memory.air.p25.unit_call;
		radio_req_p25_settings(&p, target, edit);
		return true;
	}
	if ((life != UI_TALK_TEMPORARY && life != UI_TALK_PERMANENT) || !ui_p25_talk_id(id, private_call, &dst))
		return false;
	if (dst == UI_P25_TG_ALL)
		private_call = false;	// everyone is a group call
	if (life == UI_TALK_PERMANENT && !private_call)
		return ui_svc_setting_set(UI_SET_P25_TG, (int32_t)dst);	// stored, and in force at once
	p.tx_dst = dst;
	p.unit_call = private_call;
	radio_req_p25_settings(&p, target, edit);
	return true;
}
#endif

#if CONFIG_DMR
bool ui_svc_talk_to(uint32_t id, bool private_call, uint8_t life)
{
#if CONFIG_NXDN || CONFIG_P25
	radio_get_view(&ui_svc_view);
#endif
#if CONFIG_NXDN
	if (ui_nxdn_on_settings(&ui_svc_view))
		return nxdn_talk_to(id, private_call, life);
	if (ui_nxdn_stored_channel(&ui_svc_view))
		return false;	// its own record's target (the UI says so)
#endif
#if CONFIG_P25
	if (ui_p25_on_settings(&ui_svc_view))
		return p25_talk_to(id, private_call, life);
	if (ui_p25_stored_channel(&ui_svc_view))
		return false;	// as NXDN's
#endif
	switch (life) {
	case UI_TALK_TEMPORARY:
		radio_req_dmr_target(id, private_call);
		return true;
	case UI_TALK_DEFAULT:
		radio_req_dmr_target_clear();
		return true;
	case UI_TALK_PERMANENT:
		// In effect at once as a temporary target; the housekeeping job writes it into the channel and then
		// clears the temporary one (or tells the UI it stays for now only)
		return ui_svc_save_talk_target(id, private_call);
	default:
		return false;
	}
}
#endif

#if CONFIG_SCAN
// The UI only asks for "on" when its copy of view.scan says the radio isn't scanning, so TOGGLE starts the zone
// scan (or the VFO band scan in the VFO) the way the radio core chooses
bool ui_svc_scan(bool on)
{
	radio_req_scan(on ? RSCAN_TOGGLE : RSCAN_STOP);
	return true;
}

bool ui_svc_scan_direction(int direction)
{
	radio_req_scan(direction >= 0 ? RSCAN_UP : RSCAN_DOWN);
	return true;
}

bool ui_svc_scan_skip(void)
{
	radio_req_scan(RSCAN_NUISANCE);
	return true;
}

void ui_svc_scan_last_heard(void)
{
	radio_req_scan(RSCAN_LAST_HEARD);
}
#endif

#if CONFIG_DUAL_WATCH
// The radio core alternates the one receiver between the two channels (radio-features.md 2.1). The same pair again
// only changes the selection there, so this is cheap to call on every change. Refused here, where the answer is
// needed now (the request itself is queued): the same channel twice, a channel that can't be read
bool ui_svc_dual(const ui_dual_ref_t ref[2], uint8_t sel)
{
	if (ref == NULL) {
		radio_req_dual(NULL, 0);
		return true;
	}
	static zone_t z;	// static: not on the UI task's stack
	static channel_t ch;
	radio_dual_ref_t r[2];
	for (uint8_t i = 0; i < 2; i++) {
		r[i] = (radio_dual_ref_t){ ref[i].vfo, ref[i].vfo ? 0 : ref[i].zone,
					   ref[i].vfo ? (uint16_t)(ref[i].pos & 1u) : ref[i].pos };	// a VFO: which
		if (r[i].vfo) {
			if (!(CONFIG_VFO_FM || CONFIG_VFO_DMR))
				return false;
		} else if (r[i].pos >= CODEPLUG_ZONE_MAX || !codeplug_zone(r[i].zone, &z) || r[i].pos >= z.count ||
			   !codeplug_channel(z.channels[r[i].pos], &ch) || codeplug_kind_trunked(ch.kind)) {
			return false;	// a trunked channel (P25 or Tier III) follows its system: not one to watch
		}
	}
	if (sel > 1 || (r[0].vfo == r[1].vfo && r[0].zone == r[1].zone && r[0].pos == r[1].pos))
		return false;
	radio_req_dual(r, sel);
	return true;
}

bool ui_svc_dual_get(ui_dual_ref_t ref[2], uint8_t *sel)
{
	radio_dual_ref_t r[2];
	uint8_t at;
	if (!radio_get_dual(r, sel, &at))
		return false;
	for (uint8_t i = 0; i < 2; i++)
		ref[i] = (ui_dual_ref_t){ r[i].vfo, r[i].zone, r[i].pos };
	return true;
}

// Two with a second receiver (board.rx2: the radio core gives it the channel not selected), else one: dual watch
// alternates
uint8_t ui_svc_receivers(void)
{
	return board.rx2 != NULL ? 2 : 1;
}

// Each pane's own receiver: the main one on the selected pane, the second on the other. False while the second
// receiver doesn't have its channel (down, or not yet): the screens then show the main receiver alone. The main
// receiver's state comes from the UI task's own copy of the view (v), not a fresh one: a second copy here is 700 bytes
// of RAM, and the UI's is renewed at every view change
bool ui_svc_dual_rx(const radio_view_t *v, uint8_t pane, ui_dual_rx_t *out)
{
	radio_dual_ref_t ref[2];
	uint8_t sel, at;
	memset(out, 0, sizeof(*out));
	if (board.rx2 == NULL || pane > 1 || !radio_get_dual(ref, &sel, &at) || !v->rx2) {
		return false;
	}
	if (pane == sel) {
		out->active = out->heard = v->state == RS_RX;
		out->rssi_dbm = v->rssi_dbm;
#if CONFIG_SIGNAL_METER
		out->rssi_dbm = v->display_rssi_dbm;
		out->rssi_valid = v->display_rssi_hz == v->ch.rx_hz && v->display_rssi_dbm != 0 &&
			(uint32_t)(hal_millis() - v->display_rssi_ms) < 2000u;
#endif
		out->dmr = v->ch.mode == RADIO_MODE_DMR;
#if CONFIG_DMR
		if (out->dmr) {
			out->active = v->state == RS_RX && v->dmr.state == RDMR_RX;
			out->heard = out->active && v->dmr.codec;
			out->src = v->dmr.call.src;
			out->dst = v->dmr.call.dst;
			out->group = v->dmr.call.group;
			strncpy(out->src_name, v->dmr.call.src_name, sizeof out->src_name - 1);
		}
#endif
#if CONFIG_P25
		if (v->ch.mode == RADIO_MODE_P25) {
			out->dmr = false;
			out->active = v->state == RS_RX && (v->p25.flags & RADIO_P25_RX) != 0;
			out->heard = out->active && (v->p25.flags & RADIO_P25_PLAYED) != 0;
			out->src = v->p25.src;
			out->dst = v->p25.dst;
			out->group = (v->p25.flags & RADIO_P25_UNIT) == 0;
		}
#endif
		return true;
	}
	rx2_status_t st;
	board.rx2->status(&st);
	out->active = st.tuned && st.active;
	out->heard = out->active && st.heard;
	out->dmr = st.dmr;
	out->group = st.group;
	out->rssi_dbm = st.rssi_dbm;
#if CONFIG_SIGNAL_METER
	out->rssi_valid = st.tuned && st.rssi_dbm != 0;
#endif
	out->src = st.src;
	out->dst = st.dst;
	return true;
}

bool ui_svc_vfo_get(uint8_t index, channel_t *out)
{
	return radio_get_vfo(index, out);
}
#endif

#if CONFIG_BEEP
void ui_svc_say(uint8_t what)
{
	radio_req_say(what, 0);
}
#endif

#if CONFIG_VOICE_PROMPTS
void ui_svc_say_text(uint32_t seq)
{
	radio_req_say(RADIO_SAY_TEXT, seq);
}

void ui_svc_say_stop(void)
{
	if (voice_busy()) {
		voice_stop();
	}
}

bool ui_svc_voice_pack(char *out, size_t len)
{
	const voice_pack_t *p = voice_play_pack();
	if (p == NULL) {
		return false;
	}
	sbuf_t b;
	sb_init(&b, out, len);
	sb_str(&b, p->lang);
	sb_chr(&b, ' ');
	sb_u32(&b, p->version, 1);
	return true;
}

void ui_svc_beep(uint8_t beep)
{
	static const uint8_t map[] = {
		[UI_BEEP_KEY] = BEEP_KEY, [UI_BEEP_ERROR] = BEEP_ERROR, [UI_BEEP_MESSAGE] = BEEP_MESSAGE,
		[UI_BEEP_BATTERY_LOW] = BEEP_BATTERY_LOW, [UI_BEEP_CALL_ALERT] = BEEP_CALL_ALERT,
	};
	radio_req_beep(beep < sizeof map ? map[beep] : BEEP_KEY);
}
#endif

#if CONFIG_VIBRATE
void ui_svc_vibrate(uint8_t vibe)
{
	static const uint8_t map[] = {
		[UI_VIBE_MESSAGE] = VIBE_MESSAGE, [UI_VIBE_CALL] = VIBE_CALL, [UI_VIBE_EMERGENCY] = VIBE_EMERGENCY,
	};
	if (vibe < sizeof map) {
		radio_req_vibrate(map[vibe]);
	}
}
#endif

void ui_svc_ptt_block(bool blocked)
{
	input_set_ptt_block(blocked);
}

void ui_svc_dtmf_block(bool blocked)
{
	input_set_dtmf_block(blocked);
}

void ui_svc_volume_hold(bool hold)
{
	radio_req_volume_hold(hold);
}

// The reply window the Settings screen shows: the radio's setting, else the codeplug's group hang time, else the
// call stack's 10 s
int32_t ui_svc_reply_shown(const radio_settings_t *s)
{
	if (s->reply_s <= 30u) {
		return s->reply_s;
	}
#if CONFIG_DMR
	codeplug_dmr_settings_t gs;
	if (codeplug_dmr_settings(&gs) && gs.group_hang_ms != 0) {
		int32_t sec = (int32_t)((gs.group_hang_ms + 999u) / 1000u);
		return sec > 30 ? 30 : sec;
	}
#endif
	return 10;
}

// M17 transmit's leveling (ADR 006 8): the Digital AGC switch On levels to the radio's default target, as the AMBE
// modes; Off takes the M17 TX level row, whose Off sends the mic with its gain and only the peak limit
static void m17_tx_level_apply(void)
{
#if CONFIG_M17
	bool manual = ui_svc_setting_get(UI_SET_AGC_TX_AUTO) == 0;
	uint8_t stored = (uint8_t)ui_svc_setting_get(UI_SET_TX_LEVEL_M17);

	radio_m17_set_tx_level(tx_level_choice_rms(dagc_tx(DAGC_TX_M17, manual, stored, board.tx_level_default_db)),
			       radio_mic_pcm_q8());
#endif
}

static void apply_mic_gain(int32_t step, bool agc)
{
	if (step < 0)
		step = 0;
	if (step > (int32_t)MIC_GAIN_STEPS)
		step = MIC_GAIN_STEPS;
	radio_set_mic_gain_with_agc((uint8_t)step, agc);
	m17_tx_level_apply();
}

// The board's mic input step (hal_radio_t.mic_input): the one Mic input Auto learned while it is on, else Mic input's,
// once at start-up and after either row changes. The loop starts from it and asks the radio task for each step it moves
#if CONFIG_TX_MIC_LIMITER
static void mic_input_apply(void)
{
	if (board.radio == NULL || board.radio->mic_input == NULL)
		return;
	bool on = CONFIG_MIC_AUTO && ui_svc_setting_get(UI_SET_MIC_AUTO) != 0;
	int8_t step = (int8_t)(ui_svc_setting_get(UI_SET_MIC_INPUT) + HAL_MIC_INPUT_DEFAULT);
#if CONFIG_MIC_AUTO
	if (on)
		step = settings_mic_auto_step(SETTINGS_FIELD(mic_auto));
	mic_auto_set_apply(radio_req_mic_input);
	mic_auto_config(on, step, board.radio->mic_input_db);
#endif
	(void)on;
	radio_req_mic_input(step);
}
#endif

int8_t ui_svc_mic_level(int8_t *avg_db, bool *have_avg)
{
	mic_auto_view_t v;
	mic_auto_view(&v);
	*avg_db = v.avg_db;
	*have_avg = v.have_avg;
	return v.on ? (int8_t)(v.step - HAL_MIC_INPUT_DEFAULT) : (int8_t)ui_svc_setting_get(UI_SET_MIC_INPUT);
}

#if CONFIG_MIC_AUTO
static void mic_auto_store(int8_t step)
{
	settings_t *st = settings_begin();
	st->mic_auto = settings_mic_auto_byte((st->mic_auto & SETTINGS_MIC_AUTO_ON) != 0, step);
	settings_end(hal_millis());
}
#endif

void ui_svc_mic_auto_poll(bool transmitting)
{
#if CONFIG_MIC_AUTO
	// The loop moves the step in RAM during the transmission; the store sees it once, after the transmission
	if (transmitting || !mic_auto_on())
		return;
	int8_t step = mic_auto_step();
	if (step != settings_mic_auto_step(SETTINGS_FIELD(mic_auto)))
		mic_auto_store(step);
#else
	(void)transmitting;
#endif
}

void ui_svc_mic_auto_reset(void)
{
#if CONFIG_MIC_AUTO
	mic_auto_store(HAL_MIC_INPUT_DEFAULT);
	mic_input_apply();
#endif
}

// Digital AGC (radio/digital_agc.h): each transmit profile's target in force, after the switch or a TX level row
// changed and once at start-up. The rows keep the user's values; with the switch On the radio's defaults apply
static void agc_apply_tx(void)
{
	bool manual = ui_svc_setting_get(UI_SET_AGC_TX_AUTO) == 0;
	int8_t db = board.tx_level_default_db;
#if CONFIG_TX_MIC_LIMITER
	static const struct { uint8_t id, mode, profile; } ambe[] = {
		{ UI_SET_TX_LEVEL_DMR, DAGC_TX_DMR, AMBE_TX_DMR },
		{ UI_SET_TX_LEVEL_NXDN, DAGC_TX_NXDN, AMBE_TX_NXDN },
		{ UI_SET_TX_LEVEL_YSF, DAGC_TX_YSF, AMBE_TX_YSF },
	};
	for (unsigned i = 0; i < sizeof ambe / sizeof ambe[0]; i++) {
		uint8_t stored = (uint8_t)ui_svc_setting_get(ambe[i].id);
		ambeVoiceSetTxTarget((ambe_tx_profile_t)ambe[i].profile,
				     tx_level_choice_rms(dagc_tx((dagc_tx_mode_t)ambe[i].mode, manual, stored, db)));
	}
#endif
#if CONFIG_P25 && CONFIG_IMBE && CONFIG_P25_TX_AGC
	uint8_t p25 = (uint8_t)ui_svc_setting_get(UI_SET_TX_LEVEL_P25);
	p25VoiceSetTxTarget(tx_level_choice_rms(dagc_tx(DAGC_TX_P25, manual, p25, db)));
#endif
	m17_tx_level_apply();
	(void)manual;
	(void)db;
}

// The UI's settings that live in radio_settings_t. The radio core saves them (settings store) and restores them at
// start-up, so ui_svc_setting_get reads them back from it (ui_svc_storage.c) and a value it already has is not sent
// again. Only the field the setting names changes (rs_copy)
void ui_svc_apply(uint8_t id, int32_t value)
{
	radio_settings_t was = *rs_copy();
	uint16_t v16 = (uint16_t)(value < 0 ? 0 : value > 0xFFFF ? 0xFFFF : value);
	switch (id) {
	case UI_SET_KEY_TONES:
		rs.key_beep = value != 0;
		break;
	case UI_SET_TALK_PERMIT:
		rs.talk_permit = value != 0;
		break;
	case UI_SET_SCAN_TONE:
		rs.scan_beep = value != 0;
		break;
	case UI_SET_SIG_DMR ... UI_SET_SIG_STEP:	// a job in ui_svc_storage.c (the settings area's record), which sets them
		return;
	case UI_SET_VFO_STEP:		// 10 Hz units; 833 is the exact 8.33 kHz grid
		radio_req_vfo_step_size(value == 833 ? 8333u : value > 0 && value <= 100000 ? (uint32_t)value * 10u : 0u);
		return;
	case UI_SET_MIC_GAIN:		// the board's gain (FM and DMR) or DMR's sample scaling (radio/mic_gain.h)
		apply_mic_gain(value, ui_svc_setting_get(UI_SET_MIC_AGC) != 0);
#if CONFIG_MIC_TEST
		if (radio_mic_test_state() == MIC_TEST_ON)
			(void)radio_req_mic_test(RADIO_MIC_TEST_GAIN);	// the tester's reading follows the new gain
#endif
		return;
	case UI_SET_AGC_TX_AUTO:	// the leveling targets of the profiles (ambeVoice.h, p25Voice.h); 0 = the manual gain
	case UI_SET_TX_LEVEL_DMR:
	case UI_SET_TX_LEVEL_YSF:
	case UI_SET_TX_LEVEL_NXDN:
	case UI_SET_TX_LEVEL_P25:
	case UI_SET_TX_LEVEL_M17:
		agc_apply_tx();
		return;
#if CONFIG_TX_MIC_LIMITER
	case UI_SET_MIC_INPUT:		// the board's analog input gain (hal_radio_t.mic_input), in the radio task
	case UI_SET_MIC_AUTO:		// ... or the step Mic input Auto learned
		mic_input_apply();
		return;
#endif
	case UI_SET_REF_TRIM:		// the board's reference, receive and transmit (radio/ref_trim.h)
		if (radio_set_ref_trim(value))
			radio_req_retune();	// a board that applies it when it tunes
		return;
	case UI_SET_CLICK_SUPPRESS:	// the board's amplifier mute (hal_audio_t.click_suppress)
		if (board.audio != NULL && board.audio->click_suppress != NULL)
			board.audio->click_suppress(value != 0);
		return;
	case UI_SET_SPEAKER:		// the board's speaker enables (hal_audio_t.speaker_route)
		if (board.audio != NULL && board.audio->speaker_route != NULL)
			board.audio->speaker_route(hal_speaker_set(board.audio, (uint8_t)value));
		return;
	case UI_SET_FM_RX_LEVEL:	// the board's FM output stage (hal_radio_t.fm_rx_level)
		if (hal_fm_rx_level_offered(board.radio))
			board.radio->fm_rx_level(hal_fm_rx_level(board.radio, value));
		return;
	case UI_SET_REF_TRIM_VHF:	// the same below 300 MHz
		if (radio_set_ref_trim_vhf(value))
			radio_req_retune();
		return;
#if CONFIG_SPEAKER_SELECT
	case UI_SET_HANDSET_SPK:	// the hand microphone's speaker beside the radio's own (radio/speaker_out.h)
		radio_set_speaker_out(value != 0 ? SPK_OUT_HANDSET : 0u);
		return;
#endif
#if CONFIG_DMR
	case UI_SET_MIC_AGC:
	case UI_SET_NOISE_REDUCTION: {	// tone frames stay on (no setting)
		bool nr = (id == UI_SET_NOISE_REDUCTION ? value : ui_svc_setting_get(UI_SET_NOISE_REDUCTION)) != 0;
		bool agc = (id == UI_SET_MIC_AGC ? value : ui_svc_setting_get(UI_SET_MIC_AGC)) != 0;
		ambeVoiceSetEncodeOptions(VOCODER_OPT_TONE_FRAMES | (nr ? VOCODER_OPT_NOISE_REDUCTION : 0u) |
					  (agc ? VOCODER_OPT_AGC : 0u));
		if (id == UI_SET_MIC_AGC) {
			apply_mic_gain(ui_svc_setting_get(UI_SET_MIC_GAIN), agc);
#if CONFIG_MIC_TEST
			if (radio_mic_test_state() == MIC_TEST_ON)
				(void)radio_req_mic_test(RADIO_MIC_TEST_GAIN);
#endif
		}
		return;
	}
#endif
	case UI_SET_TONE_VOLUME:		// 0..10
		rs.beep_level = (uint8_t)(v16 > 10 ? 100 : v16 * 10u);
		break;
	case UI_SET_TOT_S:
		rs.tot_s = v16;
		break;
#if CONFIG_MDC1200
	case UI_SET_MDC_ID:		// in range: ui_svc_setting_set
		rs.fm_mdc_id = v16;
		break;
	case UI_SET_MDC_WHEN:
		rs.fm_mdc_when = (uint8_t)(v16 & SETTINGS_MDC_WHEN_MASK);
		break;
	case UI_SET_MDC_ROGER:
		rs.fm_mdc_roger = value != 0;
		break;
#endif
#if CONFIG_VOICE_PROMPTS
	case UI_SET_VOICE_PROMPTS:	// in range: ui_svc_setting_set
		rs.voice_level = (uint8_t)value;
		break;
	case UI_SET_CALLSIGNS:
		rs.voice_phonetic = value != 0;
		break;
#endif
#if CONFIG_BCAST_FM
	case UI_SET_BCAST_STEP:
		rs.bcast_step = value == 100 ? RADIO_BCAST_STEP_100 : RADIO_BCAST_STEP_200_ODD;
		break;
#endif
#if CONFIG_SQL_TONE_HOLD
	case UI_SET_TONE_HOLD:	// the radio core clamps, and fills an On-Manual floor not set yet
		rs.tone_hold = (uint8_t)value;
		break;
	case UI_SET_SQL_FLOOR_VHF:
	case UI_SET_SQL_FLOOR_UHF:
		rs.sql_floor_dbm[id - UI_SET_SQL_FLOOR_VHF] = (int16_t)(value < RADIO_FLOOR_MIN_DBM ? RADIO_FLOOR_MIN_DBM :
								      value > RADIO_FLOOR_MAX_DBM ? RADIO_FLOOR_MAX_DBM : value);
		break;
#endif
#if CONFIG_DUAL_WATCH
	case UI_SET_DUAL_DELAY_MS:	// the radio core clamps
		rs.dual_delay_ms = v16;
		break;
#endif
#if CONFIG_SCAN
	case UI_SET_SCAN_DELAY_MS:	// checked by ui_svc_setting_set; a running scan takes it at once
		rs.scan_delay_ms = v16;
		break;
	case UI_SET_SCAN_RESUME:	// as the delay, and the hold
		rs.scan_resume = (uint8_t)v16;
		break;
	case UI_SET_SCAN_HOLD_S:
		rs.scan_hold_s = (uint8_t)v16;
		break;
#endif
	case UI_SET_BACKLIGHT_S:		// dims after this, goes off after four times as long (0 = always on; < 0: dims
		if (value < 0) {		// after -value, never goes off)
			rs.backlight_dim_s = (uint16_t)(value < -0xFFFF ? 0xFFFF : -value);
			rs.backlight_off_s = 0;
			break;
		}
		rs.backlight_dim_s = v16;
		rs.backlight_off_s = (uint16_t)(v16 > 0x3FFF ? 0xFFFF : v16 * 4u);
		break;
	case UI_SET_BATTERY_SAVER:
		rs.rx_save = value != 0 ? (rs.rx_save != 0 ? rs.rx_save : 1) : 0;
		break;
	case UI_SET_REPLY_S:		// 0..30 s. The value shown for "the codeplug's" (at start-up) keeps it so
		if (value != ui_svc_reply_shown(&rs)) {
			rs.reply_s = value >= 0 && value <= 30 ? (uint8_t)value : RADIO_REPLY_CODEPLUG;
		}
		break;
#if CONFIG_SFR
	case UI_SET_SFR_RX:		// the radio core clamps (dual-path RX only with CONFIG_SFR_DUALPATH_RX)
		rs.sfr_rx = (uint8_t)(v16 > 2 ? 0 : v16);
		break;
#endif
#if CONFIG_SFR_CWID
	case UI_SET_SFR_CWID:		// off, 5, 10, 15 or 30 min (radio_cwid.h)
		rs.sfr_cwid = (uint8_t)(v16 >= RADIO_CWID_CODES ? 0 : v16);
		break;
#endif
#if CONFIG_DMR_ROAMING
	case UI_SET_ROAM_SURVEY:
		rs.roam_survey = (uint8_t)(v16 > 2 ? 1 : v16);
		break;
	case UI_SET_ROAM_BEACON_S:	// the radio core clamps (0, 10..600)
		rs.roam_beacon_s = v16;
		break;
	case UI_SET_ROAM_BEACON_LEN:
		rs.roam_beacon_len_s = (uint8_t)(v16 > 10 ? 10 : v16);
		break;
	case UI_SET_ROAM_PROBE:
		rs.roam_probe = value != 0;
		break;
#endif
	case UI_SET_BLUETOOTH:		// use the Bluetooth module or ignore it, now (not a radio core setting)
		board_bt_enable(value != 0);
		return;
	case UI_SET_GPS:		// the module's power and the position sources, now (not a radio core setting)
		board_gps_enable(value != 0);
#if CONFIG_GPS
		position_gps_enable(value != 0);
#endif
		return;
	case UI_SET_LONG_PRESS_MS:	// the input layer's gesture timing (not a radio core setting)
	case UI_SET_REPEAT_MS: {
		static uint16_t long_ms, repeat_ms;
		if (id == UI_SET_LONG_PRESS_MS) {
			long_ms = v16;
		} else {
			repeat_ms = v16;
		}
		input_set_timing(long_ms, repeat_ms);
		return;
	}
	default:
		return;
	}
	rs_send(&was);
}

#if CONFIG_MIC_TEST
bool ui_svc_mic_test(uint8_t command) { return radio_req_mic_test(command); }
uint8_t ui_svc_mic_test_state(void) { return radio_mic_test_state(); }
void ui_svc_mic_test_view(mic_test_view_t *out) { mic_test_view(out); }
#endif

#if CONFIG_P25_PARROT
bool ui_svc_p25_parrot(uint8_t command, bool agc, int8_t target)
{
	return radio_req_p25_parrot(command, agc, target);
}
bool ui_svc_codec_diagnostic(uint8_t command, bool agc, int8_t target, uint8_t mode, bool dc)
{
	return radio_req_codec_diagnostic(command, agc, target, mode, dc);
}
uint8_t ui_svc_p25_parrot_state(void) { return radio_p25_parrot_state(); }
void ui_svc_p25_parrot_view(p25_parrot_view_t *out)
{
	uint8_t state = radio_p25_parrot_state();
	if (state == P25_PARROT_READY) {
		p25VoiceParrotView(out);
	} else {
		memset(out, 0, sizeof *out);
		out->state = state;
		out->input_db10 = out->encoder_db10 = out->output_db10 = out->conditioned_db10 = -960;
	}
}
#endif

#if CONFIG_DSTAR
bool ui_svc_dstar_last(radio_dstar_last_t *out)
{
	return radio_dstar_last(out);
}
#endif
