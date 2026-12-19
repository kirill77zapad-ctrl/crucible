// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// What the UI needs from packages it doesn't own, as thin calls. ui_svc_stub.c defines every one weakly with a
// harmless "not in this build" behavior, so the UI builds and runs alone; the owning package defines the real one
// (a strong definition replaces the weak one at link time). docs/spec/ui.md lists who owns what.
//
// All calls come from the UI task and must not block for long (queue a request and return).
#ifndef UI_SVC_H
#define UI_SVC_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "config.h"
#include "i18n.h"
#include "radio/radio.h"
#include "audio/rx_agc.h"
#include "audio/mic_test.h"

// The Mic input menu shows steps relative to the default and preserves the hardware's full range.
#define UI_MIC_INPUT_MIN	(HAL_MIC_INPUT_MIN - HAL_MIC_INPUT_DEFAULT)
#define UI_MIC_INPUT_MAX	(HAL_MIC_INPUT_MAX - HAL_MIC_INPUT_DEFAULT)
#include "codeplug/zone_edit.h"
#if CONFIG_SATELLITE_TLE
#include "satellite/store.h"
#endif
#if CONFIG_P25
#include "p25/p25_codeplug.h"
#include "p25/p25_parrot.h"
#endif
#if CONFIG_NXDN
#include "nxdn/nxdn_codeplug.h"
#include "codeplug/codeplug_modes.h"
#endif
#if CONFIG_YSF
#include "ysf/ysf_codeplug.h"
#endif
#if CONFIG_M17
#include "m17/m17_codeplug.h"
#endif
#if CONFIG_DSTAR
#include "dstar/dstar_codeplug.h"
#endif
// The channel editor writes a channel's own block for these modes (ui_air_conv_t)
#define UI_AIR_CONV	(CONFIG_P25 || CONFIG_NXDN || CONFIG_YSF || CONFIG_M17)

// Position format values stored in settings_t.pos_format
enum { UI_POS_DEGREES, UI_POS_DMS, UI_POS_GRID, UI_POS_UTM };
#define UI_POS_FORMAT_MAX (CONFIG_GPS_UTM ? UI_POS_UTM : UI_POS_GRID)

// The UI services' one radio view copy (the UI task's only; too big for its stack). A service fetches it with
// radio_get_view and reads it before returning: nothing may hold it across a call into another service
extern radio_view_t ui_svc_view;

// --- What is available (screens gray out what isn't, and say why on SELECT) ---
#define UI_FEAT_TALK_TARGET	(1u << 0)	// ui_svc_talk_to / ui_svc_focus_target (dmr-voice)
#define UI_FEAT_TIMESLOT	(1u << 1)	// ui_svc_dmr_timeslot (dmr-voice / radio core)
#define UI_FEAT_COLOR_CODE	(1u << 2)	// ui_svc_dmr_color_code
#define UI_FEAT_MODE		(1u << 3)	// ui_svc_mode: FM <-> DMR on a channel
#define UI_FEAT_HEAR_ALL	(1u << 4)	// ui_svc_hear_all latch
#define UI_FEAT_PRIVACY		(1u << 5)	// ui_svc_privacy
#define UI_FEAT_SCAN		(1u << 6)	// ui_svc_scan (radio-features)
#define UI_FEAT_VOX		(1u << 7)
#define UI_FEAT_SMS		(1u << 8)	// ui_svc_msg_* (dmr-data)
#define UI_FEAT_SIGNALING	(1u << 9)	// ui_svc_radio_check / ui_svc_call_alert (dmr-data)
#define UI_FEAT_SAVE_CHANNEL	(1u << 10)	// ui_svc_save_channel (storage-cps)
#define UI_FEAT_GPS		(1u << 11)	// ui_svc_position
#define UI_FEAT_EMERGENCY	(1u << 12)	// ui_svc_emergency
#define UI_FEAT_MONITOR_LATCH	(1u << 13)	// ui_svc_monitor latch (FM)
#define UI_FEAT_FACTORY_RESET	(1u << 14)	// ui_svc_factory_reset (storage-cps)
#define UI_FEAT_ROAMING		(1u << 15)	// ui_svc_roam (DMR repeater roaming, the radio core)
#define UI_FEAT_VIBRATE		(1u << 16)	// ui_svc_vibrate: CONFIG_VIBRATE and hal_power_t.vibrate
#define UI_FEAT_VOLUME		(1u << 17)	// the volume is the radio's to set: no knob (radio_volume_soft), VOL key + Settings
#define UI_FEAT_BCAST		(1u << 18)	// a broadcast FM receiver (radio_bcast_capable): its VFO step setting
#define UI_FEAT_ZONE_SHARE	(1u << 19)	// ui_svc_zone_* (zone sharing over DMR data, CONFIG_ZONE_SHARE)
#define UI_FEAT_VOLUME_KNOB	(1u << 21)	// the level follows a knob (radio_volume_follows_knob): Settings > Key lock > Knob when locked
#define UI_FEAT_REF_TRIM	(1u << 20)	// a reference trim (hal_radio_t.ref_trim, radio/ref_trim.h): Freq trim setting
#define UI_FEAT_P25		(1u << 22)	// P25 on this board (CONFIG_P25, radio_p25_fits): the VFO's mode tile offers it
#define UI_FEAT_NXDN		(1u << 23)	// NXDN on this board (CONFIG_NXDN, radio_nxdn_fits): the same
#define UI_FEAT_YSF		(1u << 24)	// YSF on this board (CONFIG_YSF, radio_ysf_fits): the same
#define UI_FEAT_M17		(1u << 25)	// M17 on this board (CONFIG_M17, radio_m17_fits): the same
#define UI_FEAT_DSTAR		(1u << 26)	// D-STAR receive on this board (CONFIG_DSTAR, radio_dstar_fits): the same
#define UI_FEAT_SPEAKER_SELECT	(1u << 27)	// a speaker besides the radio's own (speaker_out_available): its Sound row
uint32_t ui_svc_features(void);
// The parts of it each package reports (ui_svc_features ORs them): dmr-voice / radio core, dmr-data, storage-cps,
// radio-features
uint32_t ui_svc_feat_voice(void);
uint32_t ui_svc_feat_data(void);
uint32_t ui_svc_feat_storage(void);
uint32_t ui_svc_feat_radio(void);
// A package outside the four above that connects calls of its own (dmr-ext: UI_FEAT_EMERGENCY with its
// ui_svc_emergency); weak 0 until one does
uint32_t ui_svc_feat_ext(void);

// --- Talk target (dmr-voice; information-architecture.md 1, three lifetimes) ---
typedef enum {
	UI_TALK_TEMPORARY,	// until the channel changes or BACK on Home
	UI_TALK_PERMANENT,	// written to the channel (the codeplug)
	UI_TALK_DEFAULT,	// back to the channel's default (clears a temporary target)
} ui_talk_life_t;
bool ui_svc_talk_to(uint32_t id, bool private_call, uint8_t life);
#if CONFIG_NXDN
// In NXDN the talk target is the radio's NXDN settings' (docs/crucible/adr/004-nxdn-radio-default.md). They are in
// force in the VFO and on a channel whose mode was changed to NXDN for now; a stored NXDN channel runs on its own
// record, which the talk target doesn't change
static inline bool ui_nxdn_on_settings(const radio_view_t *v)
{
	return v->ch.mode == RADIO_MODE_NXDN && (v->vfo || v->ch.kind != CODEPLUG_KIND_NXDN);
}
static inline bool ui_nxdn_stored_channel(const radio_view_t *v)
{
	return v->ch.mode == RADIO_MODE_NXDN && !ui_nxdn_on_settings(v);
}
// PTT on this NXDN channel sends a RAN-only call: a stored channel with no contact calls the Null Group ID (talk 0,
// docs/spec/nxdn-codeplug.md 2); the radio default never calls 0
static inline bool ui_nxdn_ran_only(const radio_view_t *v)
{
	return v->ch.mode == RADIO_MODE_NXDN && v->nxdn.talk == 0 && (v->nxdn.flags & RADIO_NXDN_TALK_UNIT) == 0;
}
// A talk target's ID as NXDN calls it: DMR's all call is all groups or units (0xFFFF); 0 and the IDs past 65519 have
// no NXDN call (false)
#define UI_NXDN_ID_ALL	0xFFFFu
static inline bool ui_nxdn_talk_id(uint32_t id, uint16_t *out)
{
	if (id == 0xFFFFFFu) {
		*out = UI_NXDN_ID_ALL;
		return true;
	}
	if (id == 0 || id > RADIO_NXDN_UNIT_MAX)
		return false;
	*out = (uint16_t)id;
	return true;
}
#endif
// A channel's own record for an air mode (P25, NXDN, M17): a stored channel of that kind, which a quick tile or the
// talk target doesn't change (ADR 009 3.9). Elsewhere in that mode (the VFO, a mode changed for now) the radio
// default runs and the tiles change it
static inline bool ui_air_own_record(const radio_view_t *v, uint8_t mode, uint8_t kind)
{
	return v->ch.mode == mode && !v->vfo && v->ch.kind == kind;
}
#if CONFIG_P25
// In conventional P25 the talk target is the radio's P25 settings' where they run (as NXDN's, ADR 009 3.7)
static inline bool ui_p25_on_settings(const radio_view_t *v)
{
	return v->ch.mode == RADIO_MODE_P25 && !codeplug_kind_trunked(v->ch.kind) &&
	       !ui_air_own_record(v, RADIO_MODE_P25, CODEPLUG_KIND_P25);
}
static inline bool ui_p25_stored_channel(const radio_view_t *v)
{
	return ui_air_own_record(v, RADIO_MODE_P25, CODEPLUG_KIND_P25);
}
// A talk target's ID as P25 calls it: DMR's all call is the all talk group (0xFFFF); a group 1 to 65535, a unit 1 to
// 16777214. False: no P25 call
#define UI_P25_TG_ALL	0xFFFFu
#define UI_P25_UNIT_MAX	16777214u
static inline bool ui_p25_talk_id(uint32_t id, bool unit, uint32_t *out)
{
	if (id == 0xFFFFFFu) {
		*out = UI_P25_TG_ALL;
		return true;
	}
	if (id == 0 || id > (unit ? UI_P25_UNIT_MAX : 0xFFFFu))
		return false;
	*out = id;
	return true;
}
#endif
#if CONFIG_M17
// In M17 the CAN and destination are the radio default's where it runs (ADR 009 3.9)
static inline bool ui_m17_on_settings(const radio_view_t *v)
{
	return v->ch.mode == RADIO_MODE_M17 && !ui_air_own_record(v, RADIO_MODE_M17, CODEPLUG_KIND_M17);
}
#endif
// The target focused in a list now (0 = none): a PTT press while it is focused transmits to it once (one-shot) and
// keeps it for the reply window. The radio reads this at PTT down; the UI calls it on every focus change
void ui_svc_focus_target(uint32_t id, bool private_call);

// --- On-the-fly channel changes (temporary, P7) ---
bool ui_svc_dmr_timeslot(uint8_t ts);
bool ui_svc_dmr_color_code(uint8_t cc);
// The VFO's SFR role (CONFIG_SFR, sfr.md 4): a as a channel's SFR byte A; false: not in this build
bool ui_svc_vfo_sfr(uint8_t a);
bool ui_svc_mode(uint8_t mode);			// radio_mode_t: the VFO's mode (a channel's goes through Copy to VFO)
// A channel mode's name as the screens show it (radio_mode_t). A name, never translated
static inline const char *ui_mode_name(uint8_t mode)
{
	return mode == RADIO_MODE_DMR ? "DMR" : mode == RADIO_MODE_P25 ? "P25" : mode == RADIO_MODE_NXDN ? "NXDN" :
	       mode == RADIO_MODE_YSF ? "YSF" : mode == RADIO_MODE_M17 ? "M17" : mode == RADIO_MODE_DSTAR ? "D-STAR" : "FM";
}
// Copy to VFO: the channel on view into the VFO, which opens (CONFIG_VFO). Returns a radio_vfo_copy_t: VFO_COPY_OK
// when the request went to the radio core, else why nothing changed
uint8_t ui_svc_vfo_copy(const radio_view_t *v);
bool ui_svc_hear_all(bool on);			// on the selected channel in dual watch
bool ui_svc_hear_all_side(uint8_t side);	// dual watch: on channel side (0 A, 1 B) if the receiver is still on it
bool ui_svc_privacy(bool on);			// false also when there is no key: the UI says how to add one
bool ui_svc_monitor(bool on);			// FM monitor latch
bool ui_svc_vox(bool on);
// Make temporary channel changes permanent (storage-cps): false when busy, off a stored channel, or unavailable
bool ui_svc_save_channel(void);
// Store a whole channel (the channel editor, ui.md 2.1) at number 1..CODEPLUG_CHANNELS_MAX, as a storage job like
// ui_svc_save_channel. from: the stored channel ch is a copy of (number itself when edited in place), 0 = none; a
// copy of a channel of a kind takes its mode with it (channel-modes.md 2.4). false: a write is still going on, or no
// codeplug storage in this build
void ui_svc_next_aes_key(channel_t *ch);
bool ui_svc_write_channel(uint16_t number, const channel_t *ch, uint16_t from);
#if CONFIG_YSF
// This radio's YSF radio ID (radio_ysf_rid): five characters, made from the MCU's unique ID. weak (may be
// NULL): it comes from the fallback, so it may not be unique (docs/spec/ysf.md 6)
void ui_svc_ysf_rid(char out[RADIO_YSF_RID_LEN + 1], bool *weak);
// The callsign YSF sends: the codeplug's YSF record, else the radio name's; "" = none (PTT refused)
void ui_svc_ysf_callsign(char out[RADIO_YSF_CALL_LEN + 1]);
// Set the DG-ID both ways (0-99, 0 hears every one): in the VFO (chan 0) it stays; on stored channel chan it lasts
// until another channel is taken (radio_ysf_settings_t.temp_chan). False: out of range
bool ui_svc_ysf_dgid(uint8_t dgid, uint16_t chan);
// What PTT sends in YSF (ysf_cp_voice_t), from quick settings: chan 0 the VFO's, stored as Settings stores it; else
// channel chan's for now, until another channel (ysf.md 5). False: a mode this build doesn't send, or no YSF
bool ui_svc_ysf_voice(uint8_t voice, uint16_t chan);
// Rooms (docs/spec/ysf.md 9): send a command (radio_req_ysf_wx; false: not on a YSF channel), the node's state, a
// room of the page held
bool ui_svc_ysf_wx(uint8_t cmd, uint32_t arg, const char *text);
void ui_svc_ysf_wx_state(radio_ysf_wx_t *out);
bool ui_svc_ysf_wx_room(uint8_t i, ysf_wx_room_t *out);
#endif
#if CONFIG_M17
// The callsign M17 sends (m17_callsign): the codeplug's M17 record, else the YSF record's, else the radio name's;
// "" = none (PTT refused)
void ui_svc_m17_callsign(char out[M17_CP_CALL_LEN + 1]);
// The VFO's M17 destination (settings_t m17_dest; "" = BROADCAST), and setting it: stored, and to the radio at once.
// False: not an M17 destination (m17_dest_ok); lower case is taken as upper, "ALL" and "@ALL" as ""
void ui_svc_m17_dest(char out[M17_CP_DEST_LEN + 1]);
bool ui_svc_set_m17_dest(const char *dest);
#endif
#if CONFIG_DSTAR
// The callsign D-STAR names us by (dstar_callsign): the radio record's MY, else the YSF callsign when it fits; "" none
void ui_svc_dstar_callsign(char out[DSTAR_CALL_CHARS + 1]);
// The radio record's D-PRS setting (dstar.md 8.2: show a caller's position), and setting it: a storage job writes the
// record. False: a job is pending
bool ui_svc_dstar_dprs(void);
bool ui_svc_set_dstar_dprs(bool on);
// The last message and position heard, past their calls (radio_dstar_last; Tools > D-STAR heard)
bool ui_svc_dstar_last(radio_dstar_last_t *out);
#if CONFIG_DSTAR_TX
// ... and its Send D-PRS setting (dstar.md 11.4: send our position), the same way
bool ui_svc_dstar_dprs_tx(void);
bool ui_svc_set_dstar_dprs_tx(bool on);
#endif
#endif
#if CONFIG_NXDN
// The radio-wide NXDN unit ID (nxdn-codeplug.md 1) as stored, 0 = none (the DMR ID is used), and setting it: a
// storage job writes the codeplug's record, 0 removes it. False: above NXDN_CP_UNIT_MAX, or a job is pending
uint16_t ui_svc_nxdn_unit_id(void);
bool ui_svc_set_nxdn_unit_id(uint16_t id);
#endif
#if CONFIG_P25
// The radio-wide P25 unit ID (p25-codeplug.md 1; ADR 009 2) as stored, 0 = none (the DMR ID is used), and setting
// it as the NXDN one: 1 to 16777214, 0 removes it. False: above P25_CP_UNIT_MAX, or a job is pending
uint32_t ui_svc_p25_unit_id(void);
bool ui_svc_set_p25_unit_id(uint32_t id);
#endif
#if UI_AIR_CONV
// A P25, NXDN, YSF or M17 channel's own settings, its tag's parameter block (p25-codeplug.md 2, nxdn-codeplug.md 2,
// ysf-codeplug.md 2, m17-codeplug.md 1)
typedef union {
#if CONFIG_P25
	p25_conv_t p25;
#endif
#if CONFIG_NXDN
	nxdn_conv_t nxdn;
#endif
#if CONFIG_YSF
	ysf_chan_t ysf;
#endif
#if CONFIG_M17
	m17_chan_t m17;
#endif
} ui_air_conv_t;
// ui_svc_write_channel for a P25, NXDN or YSF channel (ch's kind, or a plain one in that mode) with conv as its block: the
// channel editor's NAC, RAN and rate. A plain channel takes its talk target and talkaround from the radio's settings
// as it does without conv
bool ui_svc_write_channel_air(uint16_t number, const channel_t *ch, uint16_t from, const ui_air_conv_t *conv);
#endif
#if CONFIG_CONTACT_EDIT
// Store a contact (the contact editor, ui.md 2.4) at index 1..CODEPLUG_CONTACTS_MAX, as a storage job. false: a write
// is still going on, or no codeplug storage in this build
bool ui_svc_write_contact(uint16_t index, const contact_t *c);
#endif
// The zone editor (ui.md 2.2): op is queued and runs as a storage job (zone_edit_apply), in order; the radio follows
// zone indexes it moves. A refusal in the job raises UI_EV_SAVE_FAILED and drops what was queued after it. false:
// the queue is full, or no codeplug storage in this build. ui_svc_zone_poll (every UI tick) starts the job when
// another write held it back; ui_svc_zone_pending: changes not yet written
bool ui_svc_zone_edit(const zone_op_t *op);
void ui_svc_zone_poll(void);
bool ui_svc_zone_pending(void);
// Write the talk target into the channel (UI_TALK_PERMANENT): false if it isn't a stored contact or can't be written
bool ui_svc_save_talk_target(uint32_t id, bool private_call);

// --- Scan (radio-features). Whether a scan runs is radio_view_t.scan ---
bool ui_svc_scan(bool on);
bool ui_svc_scan_direction(int direction);	// +1: forward, -1: reverse; start if off			// on: the zone (in the VFO: the band); off: stop where it is
bool ui_svc_scan_skip(void);			// nuisance delete of the channel that stopped the scan
void ui_svc_scan_last_heard(void);		// stop the zone scan on the last channel it heard
// Dual watch (docs/ux/dual-watch.md): two channels, each a channel of any zone or the VFO. ref[sel] is the selected
// one: PTT transmits on it (and the watch goes on after), keys and quick settings act on it. NULL refs stop the
// watch on the selected one. False: the radio can't watch this pair (today's radio core: two channels of one zone)
typedef struct {
	bool vfo;
	uint16_t zone, pos;	// a channel: zone index and position in it; a VFO: pos is which, 0 or 1
} ui_dual_ref_t;
bool ui_svc_dual(const ui_dual_ref_t ref[2], uint8_t sel);
// The radio's dual watch now: the pair and the selected one. False: it isn't watching
bool ui_svc_dual_get(ui_dual_ref_t ref[2], uint8_t *sel);
// How many channels the radio hears at once: 1 = dual watch alternates between them (no radio in the tree has more)
uint8_t ui_svc_receivers(void);
// On a radio with a receiver per dual watch channel (ui_svc_receivers() > 1): what pane's receiver hears. Both can
// receive at once; the audio is one of them (heard). False: no receiver of its own (one receiver alternates). v is
// the radio's view the UI task holds (radio_get_view, not the dual watch mix): the selected pane's call is read from it
typedef struct {
	bool active;		// a call or a signal now
	bool heard;		// its audio is the one playing
	bool dmr;
	bool group;
	int16_t rssi_dbm;
#if CONFIG_SIGNAL_METER
	bool rssi_valid;
#endif
	uint32_t src, dst;
	char src_name[24];
} ui_dual_rx_t;
bool ui_svc_dual_rx(const radio_view_t *v, uint8_t pane, ui_dual_rx_t *out);
// VFO `index`'s settings (0 or 1) while something else is on view (a dual watch pane). False: not known
bool ui_svc_vfo_get(uint8_t index, channel_t *out);

// --- DMR repeater roaming (the radio core, docs/spec/dmr-roaming.md). Its state is radio_view_t.roam ---
bool ui_svc_roam(uint8_t cmd);			// radio_roam_cmd_t: zone on / off, roam now, lock / unlock

#if CONFIG_DMR_TRUNK
// --- Trunked channels (docs/spec/dmr-trunking-codeplug.md 4). The system in use is radio_view_t.t3 ---
// The system of channel num, read as ch (-1: not a trunked channel; 0xFF: it names none); *usable (may be NULL): the
// system is set up
int ui_svc_t3_channel(uint16_t num, const channel_t *ch, bool *usable);
bool ui_svc_t3_name(uint8_t n, char *name);	// system n's name (CODEPLUG_NAME_LEN + 1); false: no such system
void ui_svc_t3_cancel(void);
void ui_svc_t3_reject(void);
void ui_svc_t3_poll(uint32_t id);	// poll an MS for its short data (radio_req_t3_poll)
// CONFIG_DMR_TRUNK_GW (else no-ops): the digits ("0-9*#", up to 16) the next call through a dialing gateway sends,
// and whether src is a dialing gateway on the system in use (false: no, or not this build); out: the caller's number
// it gave for its call being followed now, "" when it gave none
void ui_svc_t3_dial(const char *digits);
bool ui_svc_t3_cli(uint32_t gw, char *out, size_t len);
#endif

// --- Beeps (radio-features): the radio sounds key beeps only when its key_beep setting is on ---
typedef enum { UI_BEEP_KEY, UI_BEEP_ERROR, UI_BEEP_MESSAGE, UI_BEEP_BATTERY_LOW, UI_BEEP_CALL_ALERT } ui_beep_t;
void ui_svc_beep(uint8_t beep);
// A voice prompt the user asked for (CONFIG_VOICE_PROMPTS): radio_say_t RADIO_SAY_AGAIN or RADIO_SAY_STATUS. The radio
// task builds and plays it (radio_req_say), so the UI only posts
void ui_svc_say(uint8_t what);
// A key stops the prompt playing, at once and without a request: a flag the audio side reads (voice_stop)
void ui_svc_say_stop(void);
// A sentence the UI wrote in voice_text.h's slot, published as seq: the radio task says it (RADIO_SAY_TEXT)
void ui_svc_say_text(uint32_t seq);
// The voice pack in force for About: its language and version ("en 202612031"), false with no pack. Fields the pack
// holds in RAM since boot: no flash read in the UI task
bool ui_svc_voice_pack(char *out, size_t len);
// --- Vibration (radio-features 4.1): a pattern on the board's motor; the UI asks only when Settings > Sound >
// Vibrate is on. Weak no-op without CONFIG_VIBRATE ---
typedef enum { UI_VIBE_MESSAGE, UI_VIBE_CALL, UI_VIBE_EMERGENCY } ui_vibe_t;
void ui_svc_vibrate(uint8_t vibe);
// PTT while the keys are locked (Settings > Key lock > PTT when locked): blocked = the input layer doesn't hand PTT
// presses to the radio core (a PTT already held is still released). Weak no-op without the input layer
void ui_svc_ptt_block(bool blocked);
// Keys locked: DTMF keys send nothing during FM TX (radio-features.md 3.7). Weak no-op without the input layer
void ui_svc_dtmf_block(bool blocked);
// Keys locked with Settings > Key lock > Knob when locked Off: the radio holds its level and ignores the volume knob; false
// follows the knob again. Weak no-op without the radio core
void ui_svc_volume_hold(bool hold);

// --- Messages and signaling (dmr-data) ---
#define UI_MSG_TEXT_MAX	143
typedef struct {
	uint32_t src;		// sender (or, for sent ones, recipient)
	bool group;		// sent to a talkgroup
	bool unread;
	bool sent;		// one we sent
	uint32_t age_ms;	// how long ago
	char name[17];		// sender's name if known
	char text[UI_MSG_TEXT_MAX + 1];
} ui_msg_t;
uint16_t ui_svc_msg_count(void);		// inbox, newest first
uint16_t ui_svc_msg_unread(void);
uint16_t ui_svc_msg_get(uint16_t i, ui_msg_t *out);	// inbox ID, or zero; out may be NULL
int ui_svc_msg_find(uint16_t id, ui_msg_t *out, bool mark_read);	// current index or -1
// Only how long ago message i came: no copy of the message and no contact lookup (the Messages list sorts by it)
bool ui_svc_msg_age(uint16_t i, uint32_t *age_ms);
bool ui_svc_msg_delete(uint16_t id);
// Queue a text message; the result comes back as a ui_notify() event
bool ui_svc_msg_send(uint32_t dst, bool group, const char *text);
bool ui_svc_msg_reply(uint16_t id, const char *text);
bool ui_svc_radio_check(uint32_t id);
bool ui_svc_call_alert(uint32_t id);
// ARS registration with the presence server (Settings > Connections > Data services), as dmrArsState_t
enum { UI_ARS_OFF, UI_ARS_REGISTERING, UI_ARS_REGISTERED, UI_ARS_REFUSED, UI_ARS_NO_ANSWER };
uint8_t ui_svc_ars_state(void);

// --- Location ---
typedef struct {
	bool fix;
	uint8_t sats;		// used in the fix
	int32_t lat_e7, lon_e7;	// degrees x 1e7
	int16_t alt_m;
	bool alt_ok;
	uint8_t mode;		// 1 no fix, 2 2D, 3 3D, 0 unknown (CONFIG_GPS_SKY)
	uint8_t in_view;	// satellites the receiver reports: ui_svc_gps_sat 0 .. in_view - 1
	uint16_t hdop10;	// horizontal dilution x 10, 0xFFFF unknown
	uint16_t speed_kmh, course;	// 0xFFFF unknown
	uint32_t utc_hms;	// hhmmss, 0xFFFFFFFF unknown
} ui_position_t;
bool ui_svc_position(ui_position_t *out);	// false: no GPS on this radio (or off)
#if CONFIG_POSITION
// The fixed position's latitude and longitude together (1e-7 degree), one change and one save: false when out of
// range
bool ui_svc_position_set_fixed(int32_t lat_e7, int32_t lon_e7);
#endif
#if CONFIG_GPS && CONFIG_POSITION && CONFIG_SATELLITE_TLE
bool ui_svc_position_save_gps(void);	// save the current fresh board fix as the fixed-position fallback
#endif
#if CONFIG_CLOCK
// The UTC clock (core/clock/clock.h): false while it was never set. src is clock_src_t, age_s the seconds since it was
// last set. Setting is a time typed by hand (CLOCK_SRC_MANUAL); false: refused (before 2020)
bool ui_svc_clock_now(int64_t *utc_s, uint8_t *src, uint32_t *age_s);
bool ui_svc_clock_set(int64_t utc_s);
#endif
#if CONFIG_SATELLITE_TLE
uint8_t ui_svc_satellite_count(void);
bool ui_svc_satellite_get(uint8_t index, satellite_record_t *record);
bool ui_svc_satellite_summary(uint8_t index, satellite_record_brief_t *summary);
uint32_t ui_svc_satellite_generation(void);
bool ui_svc_satellite_tle_age(uint32_t epoch, uint16_t *age_days);
uint8_t ui_svc_satellite_selected(void);
bool ui_svc_satellite_select(uint8_t index);
bool ui_svc_satellite_track(bool enabled, uint8_t index);
void ui_svc_satellite_arm(void);
bool ui_svc_satellite_scan(bool enabled);
void ui_svc_satellite_poll(void);
void ui_svc_satellite_scan_state(uint8_t *status, uint8_t *completed, uint8_t *total, uint8_t *passes);
bool ui_svc_satellite_pass(uint8_t rank, radio_satellite_pass_t *pass);
bool ui_svc_satellite_pass_summary(uint8_t record_index, satellite_record_brief_t *summary);
bool ui_svc_satellite_oldest_tle_epoch(uint32_t *epoch);
bool ui_svc_satellite_view(radio_satellite_view_t *view);
bool ui_svc_satellite_path(satellite_path_view_t *path);
bool ui_svc_satellite_replace(uint8_t index, const satellite_tle_lines_t *lines);
bool ui_svc_satellite_update_busy(void);
#endif
// The radio's GPS for the status strip: none, or one with Settings > Location > GPS off or on, however it was set
enum { UI_GPS_POWER_NONE, UI_GPS_POWER_OFF, UI_GPS_POWER_ON };
uint8_t ui_svc_gps_power(void);
// One satellite for the GPS screen's sky plot and signal bars
enum { UI_GNSS_GPS, UI_GNSS_GLONASS, UI_GNSS_GALILEO, UI_GNSS_BEIDOU, UI_GNSS_QZSS, UI_GNSS_COUNT };
typedef struct {
	uint8_t sys;		// UI_GNSS_*
	uint8_t num;		// its number within the system
	uint8_t elev;		// degrees 0-90, 0xFF unknown
	uint8_t snr;		// dB-Hz, 0 not tracked
	uint16_t az;		// degrees, 0xFFFF unknown
	bool used;		// in the fix
} ui_gps_sat_t;
bool ui_svc_gps_sat(uint8_t i, ui_gps_sat_t *out);	// false past the last

// --- Emergency, reset ---
// Emergency is dmr-ext's: it defines ui_svc_emergency and reports UI_FEAT_EMERGENCY from ui_svc_feat_ext. Until
// then the weak stub says "not set up"
bool ui_svc_emergency(bool on);
// Our own emergency is going (alarm, hot mic or in emergency until canceled): the key then cancels it
bool ui_svc_emergency_active(void);
// dmr-ext: a new emergency alert heard becomes UI_EV_EMERGENCY (ok: an alarm, else a call); run from ui_svc_poll
void ui_svc_emergency_poll(void);
// Every UI pass: fire UI_EV_APRS_MESSAGE when a new message addressed to us arrives (CONFIG_APRS_RX; weak no-op without it)
void ui_svc_aprs_msg_poll(void);
// The emergency screen was acknowledged: the received alert is dismissed (weak no-op without dmr-ext)
void ui_svc_emergency_dismiss(void);
// The settings back to their defaults and the native codeplug area emptied (never the open-firmware codeplug or the
// calibration: those would need a second, explicit confirmation), then the radio restarts. Done by the housekeeping
// task, not the UI's; false if it can't be started (no flash, or a save still going on)
bool ui_svc_factory_reset(void);
#if CONFIG_UI_SETTINGS && CONFIG_DMR_AES
bool ui_svc_aes_migration_required(void);
bool ui_svc_aes_keep_reservation_allowed(void);
// The owner confirmed the old counter is valid or every previously used AES TX key was retired.
// Save that choice on the housekeeping task, then restart. False if the job could not be queued.
bool ui_svc_aes_recover(bool keep_reservation);
#endif
// Another firmware's codeplug (codeplug_foreign, docs/spec/codeplug-native.md 2): the codeplug write the UI asks for
// is held, not made, and UI_EV_CODEPLUG_FOREIGN asks the owner. The answer: UI_CP_CANCEL drops the write; UI_CP_NEW
// clears the old codeplug, starts a new one and makes the write; UI_CP_USE keeps the old codeplug as the radio's own,
// erasing nothing, and drops the write (it was made on the built-in channels shown until then). Storage jobs. false:
// nothing held, or a write still going on
enum { UI_CP_CANCEL, UI_CP_NEW, UI_CP_USE };
bool ui_svc_codeplug_answer(uint8_t answer);

// --- The crash log (CONFIG_CRASH_LOG) and its report (CONFIG_CRASH_REPORT; ui_svc_crash.c, docs/spec/crash-log.md) ---
typedef struct {
	bool seen;		// shown or answered before (no prompt after the restart)
	bool sent;		// the report went out
	uint8_t count;		// crashes in a row nobody looked at
	uint32_t uptime_ms;	// how long the radio had run
	uint32_t build;		// the commit's first 8 hex digits (0 unknown)
	char summary[48];	// "Fault 3 at 0802C4A9 in radio"
} ui_crash_t;
// What happens after a crash (UI_SET_CRASH_MODE)
enum { UI_CRASH_SEND_OFF, UI_CRASH_SEND_ASK, UI_CRASH_SEND_AUTO };
// The report's progress (the DMR data service's request states)
enum { UI_CRASH_TX_IDLE, UI_CRASH_TX_QUEUED, UI_CRASH_TX_SENDING, UI_CRASH_TX_OK, UI_CRASH_TX_FAILED };
// The record kept from before this start; false when there is none
bool ui_svc_crash_get(ui_crash_t *out);
// Shown or answered: no prompt for it after the next restart, and the next crash counts from 1 again
void ui_svc_crash_seen(void);
// Forget it
void ui_svc_crash_clear(void);
// Send the report to the target contact (UI_SET_CRASH_CONTACT) on the current channel. False: no record, no target
// (or the contact is gone), or one is still going
bool ui_svc_crash_send(void);
// UI_CRASH_TX_*: the last report's progress; OK also marks the record sent
uint8_t ui_svc_crash_tx_state(void);

// --- Zone sharing (CONFIG_ZONE_SHARE; ui_svc_zone.c, docs/spec/zone-share.md). Weak stubs say "not in this build" ---
// Send zone `zone`, or only its channel at position `pos` when one is true, to a contact or talkgroup on the channel
// in use. The channels that went (a zone may not fit whole; 0: nothing went: a send still going, no DMR channel, or
// it can't be read); *total, when not NULL, the zone's channels. The end comes as UI_EV_ZONE_SENT. With zone
// UI_ZONE_NONE and one, pos is a channel's number instead (the channel editor's Share channel to...)
#define UI_ZONE_NONE	0xFFFFu
uint8_t ui_svc_zone_send(uint16_t zone, uint16_t pos, bool one, uint32_t dst, bool group, uint8_t *total);
typedef struct {
	bool channel;		// one channel, not a zone
	uint32_t serial;	// which offer: the calls below act on this one only
	uint32_t src;		// the sender's DMR ID
	uint8_t channels;	// in the record
	uint8_t in_band;	// of them, the ones this radio can receive (the rest are left out)
	uint8_t unavailable;	// of those, channels on a system the radio doesn't have: they come in unavailable
	char name[17];		// the zone's (or channel's) name as sent
	char from[17];		// the sender's contact name, "" when not a contact
} ui_zone_offer_t;
// The offer waiting for the user (false: none). Opening it stops it from expiring
bool ui_svc_zone_offer(ui_zone_offer_t *out);
void ui_svc_zone_offer_open(uint32_t serial);
// Cheap, for every UI pass: an offer still waits (the banner about it stays while it does)
bool ui_svc_zone_offer_pending(void);
// Row i of the preview: name, receive frequency, DMR or FM, whether the radio can receive it
typedef struct {
	char name[17];
	uint32_t rx_hz;
	bool dmr;
	bool in_band;
	bool unavailable;	// on a system the radio doesn't have
} ui_zone_offer_ch_t;
bool ui_svc_zone_offer_channel(uint32_t serial, uint16_t i, ui_zone_offer_ch_t *out);
void ui_svc_zone_offer_reject(uint32_t serial);
// Import it (a storage job): a zone record becomes a zone, or updates the one an earlier send made; a channel record
// joins zone `zone`. False: a codeplug write is still going on. The end comes as UI_EV_ZONE_IMPORTED
bool ui_svc_zone_offer_import(uint32_t serial, uint16_t zone);

// UI_SET_DUAL_B: 0 none, a codeplug channel number 1..CODEPLUG_CHANNELS_MAX, or a VFO (UI_DUAL_B_VFO + 0 or 1); with
// UI_DUAL_ON when the watch runs (it comes back at power on), and UI_DUAL_B_SEL when B is selected: the code is then
// A's, the channel the radio isn't on at power on (settings_t.dual_b, dual_state)
// UI_SET_HOLD_UPDOWN's values (settings.h SETTINGS_HOLD_UPDOWN_*)
#define UI_HOLD_UPDOWN_SCAN	0
#define UI_HOLD_UPDOWN_FAST	1
#define UI_HOLD_UPDOWN_NOTHING	2
// UI_SET_KNOB_HOME's values
#define UI_KNOB_CHANNEL		0
#define UI_KNOB_VOLUME		1
#define UI_KNOB_ZONE		2
#define UI_KNOB_TALKGROUP	3	// DMR: the channel's talkgroup list (ADR 010 D1)
#define UI_KNOB_JOBS		4
#define UI_DUAL_B_VFO	(CODEPLUG_CHANNELS_MAX + 1)
#define UI_DUAL_B_VFO2	(UI_DUAL_B_VFO + 1)
#define UI_DUAL_CODE	0xFFFF
#define UI_DUAL_ON	0x10000
#define UI_DUAL_B_SEL	0x20000

#define UI_KEY_ROLES	9	// KEYASSIGN_ROLES (core/input/keyassign.h)

// What a number key does on Home with Number keys on Shortcuts (UI_SET_HOME_FN, UI_SET_HOME_HOLD): stored, so only
// appended. The key n pressed does n, held nothing, until it is changed. None may key the radio, and no new one may: a pocket presses these keys
enum {
	UI_HOME_FN_NONE, UI_HOME_FN_SCAN, UI_HOME_FN_POWER, UI_HOME_FN_TALK, UI_HOME_FN_ZONES, UI_HOME_FN_CHANNELS,
	UI_HOME_FN_CONTACTS, UI_HOME_FN_DUAL, UI_HOME_FN_MONITOR, UI_HOME_FN_SATELLITE, UI_HOME_FN_COUNT
};
#define UI_HOME_FN_KEYS	9	// the keys 1 to 9
#define UI_HOME_FN_SLOTS	(2 * UI_HOME_FN_KEYS)	// their presses, then their holds

// Whether this build has the function
static inline bool ui_home_fn_built(int32_t fn)
{
	return fn >= UI_HOME_FN_NONE && fn < UI_HOME_FN_COUNT && (fn != UI_HOME_FN_DUAL || CONFIG_DUAL_WATCH) &&
	       (fn != UI_HOME_FN_SATELLITE || CONFIG_SATELLITE_TLE) && (fn != UI_HOME_FN_CHANNELS || CONFIG_CHANNEL_LIST);
}

// --- Settings persistence (storage-cps). The stub keeps them in RAM (lost at power off) ---
typedef enum {
	UI_SET_KEY_TONES, UI_SET_TONE_VOLUME, UI_SET_TALK_PERMIT, UI_SET_VOICE_PROMPTS, UI_SET_MESSAGE_TONE,
	UI_SET_BRIGHTNESS, UI_SET_BACKLIGHT_S, UI_SET_THEME, UI_SET_LARGE_TEXT, UI_SET_HINTS,
	UI_SET_REPLY_S, UI_SET_TOT_S, UI_SET_SQUELCH, UI_SET_MIC_GAIN, UI_SET_HEAR_ALL_DEFAULT, UI_SET_ALIAS_SHOW,
	UI_SET_AUTO_LOCK_S, UI_SET_PTT_LOCKED,
	UI_SET_GPS, UI_SET_POS_FORMAT, UI_SET_POS_SEND_S, UI_SET_POS_REPLY,
	UI_SET_HOTSPOT_AUTO, UI_SET_CHECK_REPLY, UI_SET_ALERT_ANSWER,
	UI_SET_BATTERY_SAVER, UI_SET_AUTO_OFF_MIN, UI_SET_LOW_BATTERY,
	UI_SET_LONG_PRESS_MS, UI_SET_REPEAT_MS, UI_SET_UPDOWN_HOME,
	UI_SET_PRIVACY_TYPE, UI_SET_PRIVACY_KEY,	// key slot 1 (settings-store.md 3.1): dmrPrivacyType_t, key value
	// DMR roaming (Tools > Roaming, dmr-roaming.md 6.2): survey 0 off / 1 synced / 2 per site, the repeaters' beacon
	// interval s (0 none) and duration s, the wake probe 0 / 1
	UI_SET_ROAM_SURVEY, UI_SET_ROAM_BEACON_S, UI_SET_ROAM_BEACON_LEN, UI_SET_ROAM_PROBE,
	UI_SET_TFTP_WRITE,	// codeplug writes over TFTP allowed (CONFIG_TFTP; settings_t.net_flags)
	// Text messages (dmr-data.md 5): the format ours go in, dmr_sms_format_t (2 ETSI IP text, 1 ETSI short data, 0
	// Motorola TMS)
	UI_SET_MSG_FORMAT,
	// USB network (usb-network.md 1, 5): the network personality at power-on, control station passthrough (the PC
	// answers the radio's data), the fixed link pair (192.168.10.x) instead of the address by DMR ID
	UI_SET_USB_BOOT_NET, UI_SET_PC_ENDPOINT, UI_SET_USB_FIXED_LINK,
	// Reassignable keys (Settings > Keys, CONFIG_KEY_ASSIGN; core/input/keyassign.h): a KEYFN_* each, kept in the
	// codeplug's quick-key slots. Press and long press of board.side_keys[0], then [1], ...: UI_SET_KEY_FIRST + 2 *
	// role (+ 1 for the long press), UI_KEY_ROLES roles
	UI_SET_KEY_FIRST, UI_SET_KEY_LAST = UI_SET_KEY_FIRST + 2 * UI_KEY_ROLES - 1,
	UI_SET_VIBRATE,		// vibrate for alerts (Settings > Sound, CONFIG_VIBRATE; settings_t.ui_flags)
	UI_SET_ACCENT,		// the highlight color, UI_ACCENT_* (Settings > Display; settings_t.accent bits 0-2)
	UI_SET_STRIP,		// the status strip filled with it (Settings > Display; settings_t.accent bit 3)
	// The crash report (Settings > Advanced > Crash log, CONFIG_CRASH_REPORT; settings_crash_mode / settings_crash_contact):
	// after a crash UI_CRASH_SEND_*, the target's codeplug contact number (1-based, 0 none)
	UI_SET_CRASH_MODE, UI_SET_CRASH_CONTACT,
	UI_SET_VOLUME,		// speaker volume 0 (mute) .. RADIO_VOLUME_MAX of a radio without a knob (UI_FEAT_VOLUME; settings_t.volume)
	// Dual watch (CONFIG_DUAL_WATCH, docs/ux/dual-watch.md): after a call on the other channel, PTT talks there for a
	// while (settings_t.ui_flags); the last B, UI_DUAL_B_* (settings_dual_b)
	UI_SET_DUAL_TALK_BACK, UI_SET_DUAL_B,
	// The VFO's step (Settings > Talk, CONFIG_VFO; settings_t.vfo_step_hz) in 10 Hz units, 833 the 8.33 kHz air band
	// grid; 0 auto: the width's, 12.5 or 25 kHz
	UI_SET_VFO_STEP,
	// Dual watch on one receiver: the wait after a signal, ms (Settings > Talk; radio_settings_t.dual_delay_ms)
	UI_SET_DUAL_DELAY_MS,
	UI_SET_NOISE_REDUCTION,	// the vocoder's mic noise reduction on DMR TX (Settings > Talk & listen; accent bits 6-7)
	UI_SET_MIC_AGC,		// mic AGC for supported AMBE and P25 transmit paths (accent bits 6-7)
	UI_SET_SFR_RX,		// what an SFR user channel hears, dmr_sfr_rx_t (Settings > Talk, CONFIG_SFR; radio_settings_t.sfr_rx)
	UI_SET_SFR_CWID,	// the SFR repeater's CW ID interval code 0..4 (Settings > Talk, CONFIG_SFR_CWID; radio_settings_t.sfr_cwid)
	// The VFO's step in the broadcast band, whatever the VFO step (Settings > Talk, CONFIG_BCAST_FM;
	// radio_settings_t.bcast_step) in kHz: 200 (the odd tenths) or 100
	UI_SET_BCAST_STEP,
	UI_SET_ZONE_OFFERS,	// accept zone shares from other radios: 1 on (the default), 0 off (settings_t.zs_offers)
	UI_SET_DMR_ID,		// the radio's own DMR ID in the codeplug, 1..CODEPLUG_DMR_ID_MAX (a set is a codeplug write job)
	UI_SET_REF_TRIM,	// reference oscillator trim on UHF, ppb -10000..+10000 (Settings > Advanced; settings_t.ref_trim_ppb)
	UI_SET_LANGUAGE,	// the UI's language, i18n.h lang_value: "en" English, 0 never picked (Settings > Display; settings_t.lang)
	UI_SET_RX_EXT,		// receive past the band table (Settings > Advanced; settings_t.cp_flags, CONFIG_RX_EXT)
	// Knob when locked: 1 the volume knob works while the keys are locked (the default), 0 it does nothing
	// (UI_FEAT_VOLUME_KNOB; settings_t.sound_flags bit SETTINGS_KNOB_LOCK, stored inverted)
	UI_SET_KNOB_WHEN_LOCKED,
	// The position service's settings (Settings > Location, CONFIG_POSITION; core/position/position.h): where our
	// position comes from (position_pref_t), the fixed position in 1e-7 degree (both 0 = not set), our position
	// sent in DMR voice calls 0 / 1 (ETSI GPS Info, CONFIG_DMR_GPS)
	UI_SET_POS_SOURCE, UI_SET_POS_FIXED_LAT, UI_SET_POS_FIXED_LON, UI_SET_POS_DMR_CALLS,
	UI_SET_RAM_COUNT,	// the ids up to here have a slot in ui_svc_ram_get/set's table; those after live elsewhere only
	// Home's talk line: the talkgroup's name first, 1 on (Settings > Display; updown_home bit 7, ui_svc_storage.c)
	UI_SET_LABEL_FIRST = UI_SET_RAM_COUNT,
	// The ARS server's and the off-net IP gateway's DMR IDs, 0 = off (Settings > Connections > Data services,
	// CONFIG_DMR_ARS / CONFIG_DMR_IP_GATEWAY): the setting in force; a set is a codeplug write job (the settings area,
	// docs/spec/codeplug-settings.md), which the radio core takes when codeplug_kv_serial() moves on
	UI_SET_ARS_SERVER,
	UI_SET_IP_GATEWAY,
	// Settings > Sound, 1 on (the default), 0 off. Tones kept as keys of the settings area over the radio core's
	// radio_settings_t.tones_off (radio_keys.h radio_tone_rows), set as above
	UI_SET_CALL_END_TONE,	// digital modes: a call heard has ended
	UI_SET_TOT_WARN_TONE,	// the TX time-out is near
	UI_SET_BATTERY_TONE,	// low and critical battery
	UI_SET_TX_DENY_TONE,	// PTT refused, or a transmission cut by the time-out
	// ... and two kept where they already were: the scan stop tone (radio_settings_t.scan_beep, off by default) and
	// the emergency tone for an alert heard (dmr_emergency_settings_t.rx_tone, CONFIG_DMR_EMERGENCY)
	UI_SET_SCAN_TONE,
	UI_SET_EMERGENCY_TONE,
	// Signaling tones (Settings > Signaling tones; radio_settings_t.sig_dmr / sig_fm / sig_hz / sig_ms,
	// core/radio/sigtone.h): per event (start of a transmission, its end, a reception's end) where it sounds in DMR and
	// in FM (sig_out_t), then the event's chain of ten steps, a frequency in Hz and a length in ms (0 ends it). Each
	// group is the events in order: UI_SET_SIG_DMR + sig_event_t, UI_SET_SIG_HZ + 10 * event + step
	UI_SET_SIG_DMR, UI_SET_SIG_DMR_LAST = UI_SET_SIG_DMR + 2,
	UI_SET_SIG_FM, UI_SET_SIG_FM_LAST = UI_SET_SIG_FM + 2,
	UI_SET_SIG_HZ, UI_SET_SIG_HZ_LAST = UI_SET_SIG_HZ + 29,
	UI_SET_SIG_MS, UI_SET_SIG_MS_LAST = UI_SET_SIG_MS + 29,
	// One step of a chain, set whole (its frequency and length in one write of the settings area): the value is
	// UI_SIG_STEP(event, step, Hz, ms). Write only
	UI_SET_SIG_STEP,
	// Receive AGC per rx_agc_mode_t (UI_SET_RX_AGC_DMR + mode), then the levels row: one range, kept together
	UI_SET_RX_AGC_DMR, UI_SET_RX_AGC_P25, UI_SET_RX_AGC_NXDN, UI_SET_RX_AGC_YSF, UI_SET_RX_AUDIO_LEVELS,

	UI_SET_P25_ID_LOOKUP,	// optional P25 names from private contacts and the DMR ID database
	UI_SET_MASTER_POWER,	// -1 factory default, else a board power level for default channels
	UI_SET_RSSI_VHF, UI_SET_RSSI_UHF,
	// Transmit audio (CONFIG_TX_MIC_LIMITER; Settings > Talk & listen): the DMR and YSF leveling targets, a
	// tx_level_choice each (0 Off), and the board's mic input gain for digital voice (hal_radio_t.mic_input steps)
	UI_SET_TX_LEVEL_DMR, UI_SET_TX_LEVEL_YSF, UI_SET_MIC_INPUT,
	// Digital AGC (radio/digital_agc.h): the two switches (1 On: the radio's defaults), then the P25
	// (CONFIG_P25_TX_AGC) and NXDN leveling targets, a tx_level_choice each. Appended: the ids before keep their numbers
	UI_SET_AGC_RX_AUTO, UI_SET_AGC_TX_AUTO, UI_SET_TX_LEVEL_P25, UI_SET_TX_LEVEL_NXDN,
	// The NXDN radio default (CONFIG_NXDN; docs/crucible/adr/004-nxdn-radio-default.md): what the VFO and a channel in
	// NXDN for now run on. The rate (1: 9600 bit/s, 0: 4800), the RX RAN (0: any) and TX RAN (0 to 63), the talk group
	// (1 to 65519, or 0xFFFF: all). A change is stored and goes to the radio at once. Appended like the ones above
	UI_SET_NXDN_RATE, UI_SET_NXDN_RX_RAN, UI_SET_NXDN_TX_RAN, UI_SET_NXDN_TG,
	// Scan: the wait after a signal ends before the scan moves on, ms (Settings > Talk & listen, CONFIG_SCAN;
	// radio_settings_t.scan_delay_ms, 0 to RADIO_SCAN_DELAY_MAX_MS). Appended like the ones above
	UI_SET_SCAN_DELAY_MS,
	// Scan: the resume mode (scan_resume_t: 0 time, 1 carrier, 2 stop) and time mode's hold, s (0 to
	// RADIO_SCAN_HOLD_MAX_S); radio_settings_t.scan_resume and scan_hold_s, CONFIG_SCAN. Appended like the ones above
	UI_SET_SCAN_RESUME, UI_SET_SCAN_HOLD_S,
	// The VFO in YSF (CONFIG_YSF; ADR 005 6): the voice mode (ysf_cp_voice_t: 0 DN, 1 VW, 2 V/D mode 1) and Narrow
	// (1: half deviation) the VFO and a channel in YSF for now run on. Stored, and to the radio at once. Appended
	UI_SET_YSF_VOICE, UI_SET_YSF_NARROW,
	// Pass squelch (CONFIG_SATELLITE_TLE; satellite.md, Pass squelch): the FM squelch while a tracked satellite is
	// up, settings_t.sat_squelch: 0 Open, 1 to 9 a level, SETTINGS_SAT_SQUELCH_NORMAL the radio's own. Appended
	// like the ones above
	UI_SET_SAT_SQUELCH,
	// M17 (CONFIG_M17; docs/crucible/adr/006-m17.md 7-8): the VFO's CAN (0-15) and hear every CAN (1), stored and to
	// the radio at once (the destination is text: ui_svc_m17_dest); M17's TX level (a tx_level_choice) and RX AGC (an
	// rx_agc choice, ui_set_rx_agc's id for RX_AGC_M17), 0 Off. Appended like the ones above
	UI_SET_M17_CAN, UI_SET_M17_HEAR_ANY, UI_SET_TX_LEVEL_M17, UI_SET_RX_AGC_M17,
	// The P25 radio default (CONFIG_P25; docs/crucible/adr/009-quick-menu-and-identity.md 4): the NAC sent and
	// received (0 to 0xFFF) and the talk group (1 to 65535, 0xFFFF all) the VFO and a channel in P25 for now run on.
	// Stored, and to the radio at once. Appended like the ones above
	UI_SET_P25_NAC, UI_SET_P25_TG,
	// DMR basic privacy on or off (CONFIG_DMR_PRIVACY; ADR 009 6): settings_t.privacy_active, a setting now and no
	// longer a "for now" change. On needs a key (false without one); off once after a firmware change
	UI_SET_PRIVACY_ON,
	UI_SET_REF_TRIM_VHF,	// the same below 300 MHz (Settings > Advanced; settings_t.ref_trim_vhf_ppb)
	// What holding Up / Down on Home does (Settings > Keys > Hold Up/Down, CONFIG_SCAN; settings_t.trim_flags bits
	// 1-2): SETTINGS_HOLD_UPDOWN_SCAN (0, the default), _FAST (1), _NOTHING (2)
	UI_SET_HOLD_UPDOWN,
	// Click suppress (Settings > Sound; hal_audio_t.click_suppress, radio-features.md 4.5): 1 on (the default), 0 off.
	// Shown only on a board with the hook (settings_t.trim_flags SETTINGS_NO_CLICK_SUPPRESS, stored inverted)
	UI_SET_CLICK_SUPPRESS,
	// Speaker (Settings > Sound; hal_audio_t.speakers, radio-features.md 4.6): the SPEAKER_* set in force, 1 to 3.
	// Shown only on a board with more than one speaker (settings_t.trim_flags SETTINGS_SPEAKER_*)
	UI_SET_SPEAKER,
	// The knob's default job on Home (Settings > Keys > Knob): UI_KNOB_CHANNEL (0, the default), UI_KNOB_VOLUME,
	// UI_KNOB_ZONE or UI_KNOB_TALKGROUP. Shown only on a board with an encoder (CAP_ENCODER); Volume is offered only
	// where the radio sets the volume (UI_FEAT_VOLUME), Talkgroup only in a build with DMR, and each works only there
	// (settings_t.trim_flags SETTINGS_KNOB_*)
	UI_SET_KNOB_HOME,
	// Settings > Keys > Knob sticky: 1 keeps the job the Selector toggle key chose (UI_SET_KNOB_JOB, a UI_KNOB_* value
	// saved with each press) over Back and a power-off; 0 (the default) goes back to UI_SET_KNOB_HOME. Shown, and in
	// force, only while a key is set to Selector toggle (settings_t.nxdn_flags)
	UI_SET_KNOB_STICKY, UI_SET_KNOB_JOB,
	// FM receive level (Settings > Sound; hal_radio_t.fm_rx_level, radio-features.md 4.7): the gain in dB, one the
	// board offers (hal_fm_rx_level). Shown only on a board with the hook (settings_t.fm_rx_level)
	UI_SET_FM_RX_LEVEL,
	// The radio-wide MDC-1200 PTT ID (CONFIG_MDC1200; Settings > Talk & listen > MDC-1200, radio-features.md 3.8), for
	// the FM VFO and FM channels without an ID of their own: the unit ID (0 none, 1 to 0xFFFF, shown in hex) and when
	// it is sent (CODEPLUG_ANI_PRE | _POST, 0 off), and the MDC roger (1 on: the ID at the end in place of the
	// roger beep). The radio core holds them (radio_settings_t) and saves them
	UI_SET_MDC_ID, UI_SET_MDC_WHEN, UI_SET_MDC_ROGER,
	// Settings > Sound > Callsigns (CONFIG_VOICE_PROMPTS, voice-prompts.md 10): 0 letters, 1 the phonetic alphabet.
	// UI_SET_VOICE_PROMPTS is the level, 0 off .. 3. The radio core holds both (radio_settings_t) and saves them
	UI_SET_CALLSIGNS,
	// Mic input Auto (CONFIG_MIC_AUTO; Settings > Talk & listen, radio-features.md 3.6): 1 on, the board's mic input
	// step learned while transmitting (core/audio/mic_auto.h) in place of Mic input's. settings_t.mic_auto
	UI_SET_MIC_AUTO,
	// Settings > Talk & listen > Experimental squelch (CONFIG_SQL_TONE_HOLD; radio_settings_t.tone_hold): 0 Off (the
	// default), 1 On-Auto (the learned noise floors), 2 On-Manual (the two below)
	UI_SET_TONE_HOLD,
	// Its On-Manual VHF and UHF floors, dBm (radio_settings_t.sql_floor_dbm; shown only in On-Manual)
	UI_SET_SQL_FLOOR_VHF, UI_SET_SQL_FLOOR_UHF,
	UI_SET_SCAN_DISPLAY,	// Settings > Display: 0 Traditional, 1 Last caller (settings_t.scan_last_caller)
	UI_SET_P25_RX_SMOOTHING,	// Settings > Talk & listen: experimental P25 receive smoothing
	UI_SET_GPS_FIX_BEEP,	// Settings > Location: beep on the first GPS fix (settings_t.sound_flags)
	UI_SET_BLUETOOTH,	// use the Bluetooth module or ignore it, powered either way (CONFIG_BT_PTT; SETTINGS_BT_OFF, inverted)
	// Settings > Location: our position in YSF voice calls, 0 / 1 (CONFIG_YSF_POSITION; position_cfg_t.ysf_pos). Off
	// after every firmware change
	UI_SET_POS_YSF_CALLS,
	// Settings > Keys > Number keys (CONFIG_HOME_KEYS): 0 Search (the default), 1 Shortcuts (settings_t.nxdn_flags
	// SETTINGS_HOME_KEYS), and what the keys 1 to 9 then do, a UI_HOME_FN_* each (the codeplug's CODEPLUG_KEY_HOME_FN)
	UI_SET_HOME_KEYS,
	UI_SET_HOME_FN, UI_SET_HOME_FN_LAST = UI_SET_HOME_FN + UI_HOME_FN_KEYS - 1,
	// Settings > Display > Menu style (CONFIG_MENU_GRID, a color display): 0 Grid (the default), 1 List
	// (settings_t.nxdn_flags SETTINGS_MENU_LIST)
	UI_SET_MENU_LIST,
	// What the keys 1 to 9 do held, as UI_SET_HOME_FN
	UI_SET_HOME_HOLD, UI_SET_HOME_HOLD_LAST = UI_SET_HOME_HOLD + UI_HOME_FN_KEYS - 1,
	// Hand mic speaker: 1 the hand microphone's speaker plays beside the radio's own, 0 only the radio's
	// (UI_FEAT_SPEAKER_SELECT, CONFIG_SPEAKER_SELECT; settings_t.sound_flags bit SETTINGS_SOUND_HANDSET_SPK). Appended
	UI_SET_HANDSET_SPK,
	UI_SET_LCD_CLOCK,	// display-only clock, offered by the board (CONFIG_LCD_CLOCK)
	UI_SET_COUNT
} ui_setting_t;
_Static_assert(UI_SET_COUNT <= 255, "a setting's id is a byte");

// A number key setting's place in the stored record (UI_HOME_FN_SLOTS), or -1 for another setting
static inline int ui_home_fn_slot(uint8_t id)
{
	if (id >= UI_SET_HOME_FN && id <= UI_SET_HOME_FN_LAST)
		return id - UI_SET_HOME_FN;
	if (id >= UI_SET_HOME_HOLD && id <= UI_SET_HOME_HOLD_LAST)
		return UI_HOME_FN_KEYS + id - UI_SET_HOME_HOLD;
	return -1;
}

// What it is until the user changes it
static inline uint8_t ui_home_fn_default(int slot)
{
	return slot < UI_HOME_FN_KEYS && ui_home_fn_built(slot + 1) ? (uint8_t)(slot + 1) : UI_HOME_FN_NONE;
}

// The RX AGC row's id of an rx_agc_mode_t: DMR to YSF in their range, M17's appended
static inline uint8_t ui_set_rx_agc(unsigned mode)
{
	return (uint8_t)(mode == RX_AGC_M17 ? UI_SET_RX_AGC_M17 : UI_SET_RX_AGC_DMR + mode);
}
// ... and back: the rx_agc_mode_t of an RX AGC row's id
static inline unsigned ui_set_rx_agc_mode(uint8_t id)
{
	return id == UI_SET_RX_AGC_M17 ? RX_AGC_M17 : (unsigned)(id - UI_SET_RX_AGC_DMR);
}

// The value of UI_SET_SIG_STEP: the frequency in bits 0-11, the length in 10 ms units in 12-18, the step in 19-22, the event in 23-24
#define UI_SIG_STEP(ev, k, hz, ms)	((int32_t)(((hz) & 0xFFFu) | ((((ms) / 10u) & 0x7Fu) << 12) | (((k) & 15u) << 19) | (((ev) & 3u) << 23)))
// Or'd into a UI_SET_SIG_STEP value: the chain is first set to the event's standard sound (sig_standard), in the same
// write. The sig-chain screen sends it for the first step edited on an empty chain, which shows the standard steps
#define UI_SIG_STEP_FILL	(1 << 25)

// UI_SET_ACCENT values: the theme's own highlight (blue), or one of seven. Color displays only
enum {
	UI_ACCENT_DEFAULT, UI_ACCENT_RED, UI_ACCENT_ORANGE, UI_ACCENT_YELLOW, UI_ACCENT_TEAL, UI_ACCENT_BLUE,
	UI_ACCENT_PURPLE, UI_ACCENT_PINK, UI_ACCENT_COUNT
};
int32_t ui_svc_setting_get(uint8_t id);
bool ui_svc_setting_set(uint8_t id, int32_t value);
#if CONFIG_NXDN
// Back on Home restores the stored NXDN destination and call type.
static inline bool ui_nxdn_talk_temporary(const radio_view_t *v)
{
	if (!ui_nxdn_on_settings(v))
		return false;
	bool unit = (v->nxdn.flags & RADIO_NXDN_TALK_UNIT) != 0;
	uint16_t saved = v->nxdn.copied ? v->nxdn.saved_talk : (uint16_t)ui_svc_setting_get(UI_SET_NXDN_TG);
	return unit != v->nxdn.saved_unit || v->nxdn.talk != saved;
}
#endif
// The RAM table behind the stub (defaults until set): for the settings no package stores
int32_t ui_svc_ram_get(uint8_t id);
bool ui_svc_ram_set(uint8_t id, int32_t value);
// A setting has its value (at start-up for every one, then on each change): hand it to the package that acts on it
// (the radio core's radio_settings_t for time-out, key beeps, backlight, battery saver)
void ui_svc_apply(uint8_t id, int32_t value);
// The reply window value shown for the radio core's settings (ui_svc_radio.c; the codeplug's hang time when unset)
int32_t ui_svc_reply_shown(const radio_settings_t *s);

// --- Inbound: events other packages hand to the UI (any task; the UI picks them up on its next pass) ---
typedef enum {
	UI_EV_MESSAGE,		// a message arrived: index (inbox), id, name, text
	UI_EV_MESSAGE_SENT,	// ok = delivered (confirmed; index 1: sent, the format or a group has no confirmation) /
				// failed after retries (index 2: not sent, the channel's encryption has no form for text)
	UI_EV_CALL_ALERT,	// call alert received from id
	UI_EV_RADIO_CHECK,	// answer to our radio check: ok, ms
	UI_EV_PRIVATE_CALL,	// a private call to us from id started
	UI_EV_EMERGENCY,	// emergency received from id
	UI_EV_HOTSPOT_STARTED,	// the host started hotspot mode
	UI_EV_SCAN_STOPPED,	// the scan stopped on a channel
	UI_EV_CALL_ALERT_RESULT,	// our call alert: ok = the radio answered, else no answer after the retries
	UI_EV_SAVE_FAILED,	// a save to the codeplug the UI asked for failed later (why: what failed)
	UI_EV_POWER_OFF_FAILED,	// auto power off dropped the power latch but the radio is still on (the knob holds it)
	UI_EV_ZONE_OFFER,	// another radio (id, name) offers a zone or channel (index 1): text "Zone Club, 24 channels"
	UI_EV_ZONE_SENT,	// our zone to id (index 1: a talkgroup): ok = it went out whole
	UI_EV_ZONE_IMPORTED,	// the import ended: ok with name (the zone here), index (channels), id 1 for an update, ms
				// the channels of a kind that can't be used (their system isn't set up here); else why
				// says why
	UI_EV_CODEPLUG_FOREIGN,	// a codeplug write is held: ask what to do with another firmware's codeplug
	UI_EV_APRS_MESSAGE,	// an APRS message addressed to us: name = sender callsign, text = message text
	UI_EV_SAVE_NOTE,	// a save went through, but not all of it is in effect (why: what the user should know)
} ui_event_kind_t;

typedef struct {
	uint8_t kind;		// ui_event_kind_t
	bool ok;
	uint16_t index;
	uint32_t id;
	uint32_t ms;
	char name[17];
	union {
		char text[40];
		tr_id_t why;	// UI_EV_SAVE_FAILED, UI_EV_SAVE_NOTE, UI_EV_ZONE_IMPORTED: what failed, a key (TR_NONE: none)
	};
} ui_event_t;
// The owner's two boot screen lines from the codeplug (storage-cps); empty strings when there are none
void ui_svc_boot_text(char line1[17], char line2[17]);
// The codeplug's name fields (Settings > My radio): the radio name (8 characters; APRS takes its first word as the
// callsign) and the two boot screen lines (16 each). Set is a storage job: false while another one is pending
// YSF_CALL: CONFIG_YSF, M17_CALL: CONFIG_M17, DSTAR_*: CONFIG_DSTAR (the radio record's MY and its suffix)
enum { UI_NAME_RADIO, UI_NAME_BOOT1, UI_NAME_BOOT2, UI_NAME_YSF_CALL, UI_NAME_M17_CALL, UI_NAME_DSTAR_CALL,
       UI_NAME_DSTAR_SUFFIX, UI_NAME_COUNT };
void ui_svc_name_get(uint8_t which, char out[17]);
bool ui_svc_name_set(uint8_t which, const char *text);

// Queue an event for the UI (copies it). False when the queue is full (the event is dropped)
bool ui_notify(const ui_event_t *ev);
// Zone sharing (ui_svc_zone.c): ui_svc_data.c hands it the data service's zone events (DMR_DATA_EV_ZONE_*) to make
// into UI events; false: none
bool ui_svc_zone_event(uint8_t kind, uint32_t id, ui_event_t *ev);
// Every UI pass: a package whose state the UI polls (rather than one that calls ui_notify) turns changes into events
void ui_svc_poll(void);
// Every UI pass: the side key assignment follows a codeplug a CPS wrote, and a change made in Settings goes to the
// codeplug (CONFIG_KEY_ASSIGN)
void ui_svc_keys_poll(void);
void ui_svc_home_keys_poll(void);	// CONFIG_HOME_KEYS: the same for the number keys
// UI task only: poll deferred caller name lookups; true when cached presentation changed. The getter never reads flash.
bool ui_svc_caller_poll(const radio_view_t *v);
// UI task only, after poll: queue an uncached identity from a pane owned by another receiver.
void ui_svc_caller_request(uint8_t mode, uint32_t id);
const char *ui_svc_p25_name(uint32_t id);
// Cached full database text, or a private contact name; database identifies the callsign-first database format.
const char *ui_svc_caller_text(uint8_t mode, uint32_t id, bool *database);
// Optional played-audio input/output annotation. False: omit it (including when AGC is off).
bool ui_svc_rx_audio_text(uint8_t mode, char *out, size_t len);
// A home key's event (ACT_HOME_KEY_n, board.home_keys): the action it does now, its function on Home (home true) or
// the key's own action elsewhere; ACT_NONE for nothing. Any other action comes back as it is (CONFIG_KEY_ASSIGN)
uint8_t ui_svc_home_key(uint8_t action, uint8_t gesture, bool home);
// A home key whose own action is action (its press, or its long press with hold) does the user's function on Home
// instead, so no home key sends action there (keyassign_home_moves; CONFIG_KEY_ASSIGN)
bool ui_svc_home_key_moves(uint8_t action, bool hold);
// Whether a key sends action on a press on Home, with the functions set in Settings > Keys (keyassign_press_sends;
// without CONFIG_KEY_ASSIGN the key map's own presses)
bool ui_svc_key_press_sends(uint8_t action);
// Settings > Keys: value may go in the setting id's slot (a home key's role can't hold Monitor or Tone burst)
bool ui_svc_key_offered(uint8_t id, int32_t value);

// Mic input Auto (core/audio/mic_auto.h; CONFIG_MIC_AUTO): the step in force (learned while Auto is on, else Mic
// input's), and the latest transmission's speech level at the mic input, dBFS (false: none measured since start-up).
// After a transmission, poll saves a learned step that changed (UI task, not while transmitting). reset puts the
// learned step back to the board's level and saves it
int8_t ui_svc_mic_level(int8_t *avg_db, bool *have_avg);
void ui_svc_mic_auto_poll(bool transmitting);
void ui_svc_mic_auto_reset(void);

#if CONFIG_MIC_TEST
// The mic level tester (radio.h RADIO_MIC_TEST_*): a command, its request state (MIC_TEST_*) and its meter
bool ui_svc_mic_test(uint8_t command);
uint8_t ui_svc_mic_test_state(void);
void ui_svc_mic_test_view(mic_test_view_t *out);
#endif

#if CONFIG_P25_PARROT
bool ui_svc_p25_parrot(uint8_t command, bool agc, int8_t target);
bool ui_svc_codec_diagnostic(uint8_t command, bool agc, int8_t target, uint8_t mode, bool dc);
uint8_t ui_svc_p25_parrot_state(void);
void ui_svc_p25_parrot_view(p25_parrot_view_t *out);
#endif

#endif
