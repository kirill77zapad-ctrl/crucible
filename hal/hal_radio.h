// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// Radio: what the core asks of the RF side, whatever chips the board has.
// The board composes its RF chip, modem / audio chip, band and PA switching and calibration behind this.
#ifndef HAL_RADIO_H
#define HAL_RADIO_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "hal_traits.h"

// RADIO_MODE_P25, RADIO_MODE_NXDN, RADIO_MODE_YSF, RADIO_MODE_M17 and RADIO_MODE_DSTAR are a channel's modes only (the
// radio core runs them with the board in RADIO_MODE_DMR, its modem chip's digital mode, docs/spec/p25.md 7,
// docs/spec/nxdn.md 6, docs/spec/ysf.md 5, docs/spec/m17.md 6, docs/spec/dstar.md 9): set_mode never gets them
typedef enum {
	RADIO_MODE_FM, RADIO_MODE_DMR, RADIO_MODE_P25, RADIO_MODE_NXDN, RADIO_MODE_YSF, RADIO_MODE_M17, RADIO_MODE_DSTAR
} radio_mode_t;
typedef enum { RADIO_BW_12K5, RADIO_BW_25K } radio_bw_t;
// hal_radio_t.mic_input's hardware range and Crucible's default, relative to the board's original level.
#define HAL_MIC_INPUT_MIN	(-7)
#define HAL_MIC_INPUT_MAX	8
#define HAL_MIC_INPUT_DEFAULT	(-4)

typedef struct {
	uint32_t power;		// mean square with DC removed
	uint32_t detail;	// mean square of the half-amplitude difference over four 8 kHz samples
	uint16_t peak;		// largest raw magnitude
} hal_mic_level_t;

typedef enum { TONE_NONE, TONE_CTCSS, TONE_DCS, TONE_DCS_INV } tone_type_t;
// hal_radio_t.dmr_keying
typedef struct {
	bool last_direct;	// the last DMR burst was keyed straight from RX
	uint32_t direct, idle;	// bursts keyed straight from RX and through idle since boot
} hal_dmr_keying_t;

typedef struct {
	uint8_t type;		// tone_type_t
	uint16_t value;		// CTCSS: Hz x 10 (1000 = 100.0 Hz). DCS: the code as written, octal digits (023 -> 0x13 = 19 = 023 octal)
} subtone_t;

typedef struct {
	int16_t rssi_dbm;
	uint8_t noise;		// chip noise reading, larger = more noise (1 dB units where the chip allows); UINT8_MAX when it can't hear
	bool carrier;		// the chip's own squelch says carrier (if it has one)
	bool pending;		// the strength passes, but the chip's own carrier test hasn't said yes yet (it lags a retune):
				// a scan never takes the stop for clearly empty. Left false by a board whose test is instant
	bool tone_ok;		// the RX sub-audio tone or code matches (true when none is set)
} radio_status_t;

// hal_radio_t.speaker_outputs / speaker_select: a speaker the radio has besides the one in its body, which the user
// turns on in Settings > Sound. A hand microphone's speaker is wired to the microphone connector and switched by the
// board; the body speaker keeps playing either way
#define SPK_OUT_HANDSET		(1u << 0)	// the hand microphone's speaker (a speaker microphone)

typedef struct {
	void (*init)(void);
	void (*set_mode)(radio_mode_t mode);
	// Tune and receive. Out-of-band frequencies are refused (false)
	bool (*rx)(uint32_t hz, radio_bw_t bw, const subtone_t *rx_tone);
	// Transmit FM (or key up for DMR) on hz at a board power level index. False: not allowed here
	bool (*tx)(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tx_tone);
	// Optional: key for an operator's PTT, so a board can distinguish a one-shot calibration test from automatic TX.
	bool (*tx_ptt)(uint32_t hz, radio_bw_t bw, uint8_t power, const subtone_t *tx_tone);
	// Back to receive with the last rx() settings
	void (*tx_off)(void);
	// Optional (DMR): the end of a DMR transmission, once the stack is off the air. Ends it as tx_off() does, but
	// leaves the receiver as the last burst's switch left it when that is on the last rx() settings: a reply can come
	// 30 ms after our terminator, in our own timeslot, and a receive set-up then misses it. The modem glue implements
	// it (hrc_dmr_tx_end, stm32_hrc_dmr_tx_end). False: nothing done, the core calls tx_off(). NULL = always tx_off()
	bool (*dmr_tx_end)(void);
	// Optional (DMR): for a board whose tx() leaves the receiver deaf between bursts (RF chips held on the transmit
	// frequency). true: a repeater wake-up burst has gone, or a key-up waits for the modem's slot_verified: receive on
	// the last rx() settings; false: back to the transmit set-up of the last tx(), for the next burst. true while not
	// keyed (just before tx(), through a repeater): that tx() only arms and the receiver stays on until false.
	// NULL: the modem switches between bursts by itself.
	// Called only where board.mk says BOARD_PACKET_MODEM := y (hal_traits.h)
	void (*dmr_wake_listen)(bool listen);
	void (*status)(radio_status_t *st);
	// Optional (CONFIG_SQL_TONE_HOLD): true when the receiver flagged, since the last call, the end of the RX tone a
	// sender sends as it unkeys: a 55 Hz tail tone, a CTCSS phase reversal (reverse burst) or the DCS turn-off code.
	// The read clears it. The Experimental squelch closes at once on it. NULL: it closes on the carrier and the tone
	// alone (radio-features.md 3.5)
	bool (*rx_tone_tail)(void);
	// Optional: a check of the receiver between status polls, for a board that watches it faster than the squelch runs
	// (one that shuts its speaker the moment an FM carrier goes). The radio task calls it again after the ms it returns,
	// 0 = at its next tick (RADIO_TICK_MS). Short; NULL = none
	uint8_t (*rx_watch)(void);
	// Speaker path (amp and mute) for received audio
	void (*audio)(bool on);
	// Optional: keep the speaker silent while audio() stays on, for a mute that must not stop the FM receive audio
	// reaching a decoder. A board whose decoder reads that audio through the path audio() gates (an I2S tap behind the
	// FM feed-through) needs it; without it the core mutes with audio(false)
	void (*speaker_mute)(bool mute);
	// Optional: speakers the radio has besides its own, which the user switches on beside it (SPK_OUT_* above). The
	// radio's own speaker is never in the set and always plays. 0 with speaker_select NULL: only its own speaker
	uint8_t speaker_outputs;
	// With speaker_outputs: the ones that play now, a subset of it. Called from the UI and at start-up, and the board
	// drives them from its own speaker path, so a sound already playing moves without a gap
	void (*speaker_select)(uint8_t outputs);
	// Optional: receive audio from a signal is open: FM squelch open or monitor, or a DMR, P25, NXDN or YSF call playing
	// (the green LED's state). Local beeps don't set it. For a board whose own noise reaches the audio only with a
	// carrier present, such as backlight PWM through the synthesizer
	void (*rx_open)(bool on);
	// Optional: received audio level 0..100 % (radios whose volume knob is read by the MCU, not wired to the amp)
	void (*volume)(uint8_t percent);
	// With volume: true when that level also scales the PCM speaker path (beeps, DMR voice). False: beeps on the PCM
	// path would ignore it, so the core caps each beep at the volume percent (radio_beep_level)
	bool volume_pcm;
	// Optional, for a board without PCM speaker audio (board.audio NULL): sound a beep tone of hz at level 1..100 to
	// the speaker, whatever the squelch; 0 = off. Level 0 with hz: the tone runs but stays off the speaker
	// (beep_lead_ms). The core times each tone to the millisecond. Ignored while the radio transmits. Used only where
	// config.mk says BOARD_NO_PCM := y (hal_traits.h)
	void (*beep_tone)(uint16_t hz, uint8_t level);
	// With beep_tone: ms each tone runs silent before it sounds, for a tone that takes time to settle (a pattern's
	// shorter gap before a tone is stretched to it); 0 = none
	uint8_t beep_lead_ms;
	// Optional, with volume_pcm: the gain volume(percent) gives the PCM path at the speaker, in tenths of a dB from
	// any fixed point (percent 1..100). Without volume, on a radio whose analog knob the MCU reads
	// (hal_power_t.volume): the gain the knob gives the PCM path at that position. The core plays a beep softer above
	// volume step RADIO_BEEP_VOLUME_STEP by the gain added over that step's, so beeps stop getting louder there while
	// voice still does (radio_beep_pcm_level). NULL: beeps follow the volume to the top
	int16_t (*volume_db10)(uint8_t percent);
	// Optional: a gain the board adds to FM receive audio in an output stage of its own, on top of the volume (Settings >
	// Sound > FM receive level, radio-features.md 4.7). The board offers 0 dB up to fm_rx_level_max_db in steps of
	// fm_rx_level_step_db (0 = 1 dB), fm_rx_level_default_db before a person chose one (0 dB unless the board sets a
	// level it offers). The UI calls fm_rx_level(db) at start-up and on each change (hal_fm_rx_level). 0 / NULL: no setting
	int8_t fm_rx_level_max_db;
	uint8_t fm_rx_level_step_db;
	int8_t fm_rx_level_default_db;
	void (*fm_rx_level)(int8_t db);
	// Optional, with fm_rx_level: the level in force, dB (debug link audio.fm_rx_db)
	int8_t (*fm_rx_level_now)(void);
	// Optional: during FM TX, send a single audio tone of hz instead of the microphone (1750 Hz burst, roger beep);
	// 0 = the microphone again. False when the board can't (not in FM TX)
	bool (*tx_tone)(uint16_t hz);
	// Optional, with tx_tone: key the tone on and off without giving the microphone back (Morse keying, the hotspot's
	// CW ID): false = a silent carrier, true = the tone again. Only while a tone set with tx_tone runs. Without it the
	// core keys with tx_tone(hz) / tx_tone(0), which lets the microphone through in the gaps
	bool (*tx_tone_key)(bool down);
	// Optional, with tx_tone: the tone being sent is also heard on the speaker (the modem's sidetone) while on is true.
	// The core turns it on with the FM start tone on air, off when that tone ends or the transmission does. A board
	// without it plays the start tone's speaker copy with the beep engine
	void (*tx_tone_side)(bool on);
	// Optional (CONFIG_DTMF): during FM TX, send the DTMF pair of digit ('0'-'9', '*', '#', 'A'-'D'; hal_dtmf.h)
	// instead of the microphone until called again; 0 = the microphone again. A new digit replaces the one sounding.
	// False when the board can't (not in FM TX, not a digit). The core never mixes it with tx_tone
	bool (*tx_dtmf)(char digit);
	// Optional: the turn-off tail of the TX tone tx() set, at the end of an FM transmission (DCS: the 134.4 Hz tone that
	// closes the receivers' squelch before the carrier drops). on: start it; false when there is none (no DCS, or the
	// chip can't), and the core unkeys at once. off: stop it, still keyed. The core keeps the carrier up
	// RADIO_SUBTONE_TAIL_MS between the two, then calls tx_off(), which also ends a tail still running. PTT is up for
	// the tail, so the microphone is off from on until off or tx_off()
	bool (*tx_tail)(bool on);
	// Optional: on a radio with two generators for the FM sub-audio (CTCSS, DCS), the one the next transmissions use,
	// for an A/B check on the air (debug link RADIO op 47). source 0 the board's default, 1 the baseband chip's, 2 the
	// other; level 0 the board's deviation, else the chip's deviation register (the board's own units); flags bit 0
	// the other DCS polarity on the chip. RAM only, from the next tx(). False for a source or flag the board doesn't know
	bool (*tx_subtone_src)(uint8_t source, uint8_t level, uint8_t flags);
	// Optional: receiver power saving. true = receiver off (no status until woken), false = receive again with the
	// last rx() settings
	void (*rx_sleep)(bool sleep);
	// rx_sleep also works on a DMR channel (a trunked system's power save, dmr-trunking.md 7.13): the modem keeps
	// running, the receiver is off; waking tunes back and the core restarts the modem's receive
	bool rx_sleep_dmr;
	// The DMR keying takes the receiver: from tx() to tx_off() nothing is heard, between bursts too. The hotspot then
	// keys for each transmission of the modem instead of staying armed between them
	bool dmr_tx_deaf;
	// Optional (CAP_AM_RX): tune and receive AM (the air band) instead of FM. Receive only: the core never calls tx()
	// while AM is on. The board leaves AM at the next rx() or set_mode(). No sub-audio in AM (the core takes
	// tone_ok as true). In AM status() reports noise on the squelch's scale (larger = weaker) from whichever of its
	// receiver's readings tells a carrier from an empty channel in AM, with its own scale and receiver gain taken into
	// account. False: out of band or the board can't. NULL = no AM on this radio
	bool (*rx_am)(uint32_t hz, radio_bw_t bw);
	// Optional: DMR microphone gain in dB relative to the board's own level (core/radio/mic_gain.h).
	// Store it for the next transmission, so any task may call it. NULL: DMR scales the PCM before the vocoder.
	void (*mic_gain)(int8_t db);
	// Optional: FM microphone gain in dB relative to the board's own level. Store it for the next transmission.
	// Uses the manual Mic gain setting even while the vocoder's Mic AGC is enabled. NULL: FM has no Mic gain control.
	void (*fm_mic_gain)(int8_t db);
	// Optional: apply a digital microphone gain offset immediately, for P25 TX and local PCM diagnostics in receive.
	// Uses the digital TX reference and leaves mic_gain's stored offset alone. Supply this hook if mic_gain's
	// offset would also affect P25 TX. P25 applies manual gain in software when this hook is NULL. Radio task only.
	void (*pcm_mic_gain)(int8_t db);
	// Optional: route the transmit microphone to the PCM ADC without arming RF. Restore receive routing on false.
	void (*pcm_mic_route)(bool on);
	// Optional: the microphone's analog input gain, in the chip's own steps either side of the board's level for the
	// mode in force (the Mic input setting or the step Mic input Auto learned, HAL_MIC_INPUT_MIN..MAX): FM's level
	// plus steps in FM, the digital level plus steps in DMR and the voice the air interface frames. It sets how hot
	// the samples reach the shared chain (mic_pcm_db, gain, leveler), so a mic that clips before it can be turned
	// down. Applied now when that mode's mic path is live, a transmission included, else at the next mode entry or
	// transmit start. Radio task only. NULL = no such gain
	void (*mic_input)(int8_t steps);
	// Optional, with mic_input: dB one step moves, for Mic input Auto's dead band (core/audio/mic_auto.h). 0 reads
	// as 1
	uint8_t mic_input_db;
	// Optional, with mic_input: the FM transmit microphone as Mic input auto sees it (core/audio/mic_auto.h), where FM
	// sends no voice stream. Returns the samples (8 kHz) measured since the call before, 0 when none. Averages the
	// power and detail of the blocks and reports the largest peak after mic_input gain. The first call may only start the
	// meter. Radio task only, polled during FM transmit. NULL = the loop holds in FM
	unsigned (*fm_mic_level)(hal_mic_level_t *level);
	// Optional: fixed AMBE microphone PCM calibration in dB, combined with the manual software gain before
	// the shared peak limiter. Zero keeps the board's delivered level. P25 ignores this codec-specific offset.
	int8_t mic_pcm_db;
	// Optional: dB of gain on decoded digital voice (DMR, NXDN, P25) before it reaches the speaker, for a board whose
	// speaker path plays it quieter than its FM: a call's speech decodes well under full scale. The core applies it with
	// a peak limiter (radio/voice_gain.h), so loud speech isn't clipped; beeps mixed in afterwards keep their level.
	// 0 = as decoded
	int8_t spk_voice_db;
	// Optional: the reference oscillator trim, parts per billion (the Freq trim setting, -10000..+10000 in steps of
	// 10; core/radio/ref_trim.h). Positive raises the reference. It moves receive and transmit together, FM and DMR. Any task may call it. The board applies
	// it now (false) or at the next tune (true: the caller asks the radio task for one, radio_req_retune). NULL = the
	// radio has no trim
	bool (*ref_trim)(int16_t ppb);
	// Optional, with ref_trim: what a trim of ppb moves a transmit carrier at hz by, in Hz, after the board's own
	// rounding (its synthesizer word's or its reference control's step), for the Freq trim page and the debug link.
	// Pure: no hardware access, any task. NULL = the exact share (ref_trim_shift_hz)
	int32_t (*ref_trim_hz)(uint32_t hz, int16_t ppb);
	// Optional, both or neither: the PA drive, in the board's own units (its power control DAC counts), for transmit
	// power calibration with a wattmeter (docs/testing/power-calibration.md). tx_drive_level: the drive the board uses
	// for a power level at a transmit frequency, 0 when it has none (no calibration, out of band). tx_drive: the drive
	// for the next transmission instead of its level's, from the next tx() until tx_off() (one transmission); 0 = the
	// level's again. False: over the board's hardware limit. Any task may call it
	// Optional mapping to the physical PA level when several selections share its setting.
	uint8_t (*tx_drive_alias)(uint32_t hz, uint8_t level);
	uint16_t (*tx_drive_level)(uint32_t hz, uint8_t level);
	bool (*tx_drive)(uint16_t drive);
	// Optional: the radio core gives the board, once at start, a question to ask as it keys each DMR burst: does an SFR
	// repeat right now (a channel's or the VFO's repeater role, or the hotspot's SFR mode)? While it does, the board may
	// key straight from RX, keeping the synthesizer locked for the inbound slot, at the cost of a carrier error it
	// corrects only roughly; otherwise it keys every burst its normal way. The answer is read from the state itself at
	// that moment, nothing is copied to the board, so it can't go stale. The question is a few reads of single flags,
	// safe from an interrupt. NULL = no such mode
	void (*dmr_direct_query)(bool (*sfr_repeats)(void));
	// Optional: how the board keyed DMR bursts, for the debug link's view and HIL tests: the last one straight from RX
	// (dmr_direct_query), and the bursts keyed each way since boot
	void (*dmr_keying)(hal_dmr_keying_t *k);
	// Optional, for the PA drive sweep (radio/pa_sweep.h; needs tx_drive_level). tx_drive_top: during an FM
	// transmission, the drive of the board's highest power level at its frequency (the sweep's ceiling counts from it);
	// 0 otherwise, which refuses the sweep. tx_drive_now: during an FM transmission, the PA drive at once (0: the PA
	// off, the exciter on); false otherwise or over the board's hardware limit. tx_mark: a small step of the carrier's
	// frequency, -1, 0 (none) or +1, the sweep's timing marker; NULL: the sweep runs without one. Called from the
	// debug link's task while the radio task keeps the transmission
	uint16_t (*tx_drive_top)(void);
	bool (*tx_drive_now)(uint16_t drive);
	bool (*tx_mark)(int8_t step);
	// Optional, for the receive tone search (CONFIG_TONE_SEARCH, radio/tone_search.h; the board sets CAP_TONE_SEARCH
	// with it): point the FM receiver's tone detector at one tone or code on the frequency it is tuned to, without a
	// retune, so status() reports tone_ok for that one. Returns how long the detector needs before its verdict holds,
	// in ms, or 0 when it can't now (not FM receive, asleep, transmitting). The core calls it again with the channel's
	// own RX tone when the search ends. Radio task
	uint16_t (*rx_tone_test)(const subtone_t *tone);
	// Optional minimum time from retune for a scan to decode CTCSS on a carrier, in ms, when the board needs more than
	// the core's RADIO_SCAN_CTCSS_MIN_MS (core/radio/radio_sm.h). Zero, or less, uses the core's
	uint16_t scan_ctcss_min_ms;
} hal_radio_t;

// Whether the board has an FM receive level (hal_radio_t.fm_rx_level)
static inline bool hal_fm_rx_level_offered(const hal_radio_t *r)
{
	return r != NULL && r->fm_rx_level != NULL && r->fm_rx_level_max_db > 0;
}

// Whether db is one of the board's FM receive levels: 0 to the top, in its steps
static inline bool hal_fm_rx_level_ok(const hal_radio_t *r, int db)
{
	int step = r != NULL && r->fm_rx_level_step_db != 0 ? r->fm_rx_level_step_db : 1;
	return hal_fm_rx_level_offered(r) && db >= 0 && db <= r->fm_rx_level_max_db && db % step == 0;
}

// The FM receive level in force for a stored choice in dB (-1: none chosen yet): that level if the board offers it,
// else its default (0 dB when the default isn't one it offers); 0 on a board without the setting
static inline int8_t hal_fm_rx_level(const hal_radio_t *r, int chosen)
{
	if (!hal_fm_rx_level_offered(r))
		return 0;
	if (hal_fm_rx_level_ok(r, chosen))
		return (int8_t)chosen;
	return (int8_t)(hal_fm_rx_level_ok(r, r->fm_rx_level_default_db) ? r->fm_rx_level_default_db : 0);
}

#endif
