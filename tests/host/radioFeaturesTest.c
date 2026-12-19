// SPDX-License-Identifier: MIT AND GPL-3.0-or-later
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// Copyright (c) 2026 lyra XE1POC (changes)
// The radio core's everyday features (docs/spec/radio-features.md): the scan, beep and battery modules on their own,
// then scan, TX time-out warning, busy channel lockout, roger beep, 1750 Hz burst, VOX, battery monitor, receiver
// battery saving and the DMR beeps through radio_sm.c, against a fake board whose receiver hears signals per frequency
#include <stdio.h>
#include <math.h>
#include <string.h>
// The caps change at run time here (a radio without a battery): defined writable, the core sees it const
#define board board_as_declared
#include "board.h"
#undef board
#include "radio/radio_sm.h"
#include "radio/radio_deadline.h"
#include "radio/scan.h"
#include "radio/beep.h"
#include "radio/vibe.h"
#include "usbaudio/audio_mux.h"
#include "audio/mic_auto.h"
#include "radio/battery.h"
#include "dmr/call/dmr_call.h"
#include "dmr/call/dmr_lc.h"
#include "dmr/ambe/ambeVoice.h"
#include "sim/dmr_sim_modem.h"
#include "settings/settings.h"
#include "radio/tx_limit.h"
#include "codeplug/codeplug_kv.h"	// the settings area fakes
#include "radio/radio_keys.h"
#include "rf/subaudio/subaudio_rx.h"
#if CONFIG_VOICE_PROMPTS
#include "voice/voice_play.h"
#include "voice_test_pack.h"
#include "voice/voice_area.h"
#include "voice/voice_text.h"
#endif

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---- fake board: signals on frequencies ----
#define MAX_SIG 4
#define SOFT_TONE_RATE 2287u
#define SOFT_TONE_BLOCK 16u
typedef struct {
	uint32_t hz;
	uint8_t noise;
	subtone_t tone;		// the sub-audio the transmitter sends
	bool tdma;		// DMR direct mode: on air every other 30 ms slot (the noise reading drops between bursts)
	int16_t dbm;		// the strength reading on it (0 = -80)
	bool pending;		// the chip's own carrier test hasn't decided yet (radio_status_t.pending)
} sig_t;

static uint32_t now;
uint32_t hal_micros(void) { return now * 1000u; }	// radio_sm.c: a scan stop's retune time

static struct {
	uint32_t rx_hz;
	int16_t floor_dbm;	// the strength reading with no signal (0 = -125)
	uint32_t rx_ms;		// when rx() last tuned
	subtone_t rx_tone;
	bool soft_ctcss;
	uint32_t tone_sample;
	subaudio_rx_t tone_detector;
	int rx_calls;
	int tx_calls, tx_ptt_calls;
	uint32_t tx_hz;
	int tx_off_calls;
	bool audio;
	bool led[3];
	uint16_t tone_hz;	// tx_tone
	bool side;		// tx_tone_side
	bool key_down;		// tx_tone_key: the tone is on (a tx_tone call turns it on), false = a silent carrier
	int key_calls;
	unsigned side_calls;
	int tone_calls;
	uint16_t tone_log[16];
	bool asleep;
	int sleeps, wakes;
	int status_asleep;	// status() calls while the receiver sleeps (must stay 0)
	sig_t sig[MAX_SIG];
	uint16_t battery_mv;
	uint8_t mic;
	bool has_tx_tone;
	bool has_tail;		// tx_tail starts one (the board's TX tone is DCS)
	bool tail_on;
	int tail_starts;
	int vibes;		// vibrate() calls
	uint16_t vibe_ms[8];	// their lengths
	uint32_t vibe_at[8];	// and when
	char dtmf;		// tx_dtmf: the digit sounding
	int dtmf_calls;
	char dtmf_log[32];	// the digits started, in order
	uint32_t dtmf_on[32];	// when each started
	uint32_t dtmf_off[32];	// and ended (tx_dtmf(0))
	int dtmf_n;
	int mixed;		// a DTMF digit and the sub-audio tail on the air together
} hw;

static bool same_tone(subtone_t a, subtone_t b)
{
	return a.type == b.type && (a.type == TONE_NONE || a.value == b.value);
}

static void r_init(void) {}
static void r_set_mode(radio_mode_t m) { (void)m; }
static bool r_rx(uint32_t hz, radio_bw_t bw, const subtone_t *t)
{
	(void)bw;
	hw.rx_hz = hz;
	hw.rx_ms = now;
	hw.rx_tone = *t;
	if (hw.soft_ctcss) {
		hw.tone_sample = 0;
		subaudio_rx_set(&hw.tone_detector, t->type == TONE_CTCSS ? SUBAUDIO_CTCSS : SUBAUDIO_NONE, t->value, false);
	}
	hw.rx_calls++;
	hw.asleep = false;
	return true;
}
static bool r_tx(uint32_t hz, radio_bw_t bw, uint8_t p, const subtone_t *t)
{
	(void)bw;
	(void)p;
	(void)t;
	hw.tx_calls++;
	hw.tx_hz = hz;
	return true;
}
static bool r_tx_ptt(uint32_t hz, radio_bw_t bw, uint8_t p, const subtone_t *t)
{
	hw.tx_ptt_calls++;
	return r_tx(hz, bw, p, t);
}
static void r_tx_off(void) { hw.tx_off_calls++; hw.tone_hz = 0; hw.tail_on = false; }
static bool r_tx_tail(bool on)
{
	if (on && !hw.has_tail) {
		return false;
	}
	hw.tail_starts += on;
	hw.tail_on = on;
	hw.mixed += on && hw.dtmf != 0;
	return true;
}
// Model the single-ended ADC feeding a software detector in DMA blocks between radio polls.
static bool software_tone_match(uint16_t hz_x10)
{
	uint32_t samples = (now - hw.rx_ms) * SOFT_TONE_RATE / 1000u;
	samples -= samples % SOFT_TONE_BLOCK;
	for (; hw.tone_sample < samples; hw.tone_sample++) {
		double phase = 6.28318530718 * hz_x10 * hw.tone_sample / (10.0 * SOFT_TONE_RATE);
		subaudio_rx_feed(&hw.tone_detector, (int16_t)(16384 + 1000 * sin(phase)));
	}
	return subaudio_rx_match(&hw.tone_detector);
}

static void r_status(radio_status_t *st)
{
	if (hw.asleep) {
		hw.status_asleep++;
	}
	st->noise = 120;
	st->rssi_dbm = hw.floor_dbm != 0 ? hw.floor_dbm : -125;
	st->carrier = false;
	st->pending = false;
	st->tone_ok = hw.rx_tone.type == TONE_NONE;
	uint16_t ctcss = 0;
	for (int i = 0; i < MAX_SIG; i++) {
		if (hw.sig[i].hz != 0 && hw.sig[i].hz == hw.rx_hz && !(hw.sig[i].tdma && (now / 30u) % 2u != 0)) {
			st->noise = hw.sig[i].noise;
			st->rssi_dbm = hw.sig[i].dbm != 0 ? hw.sig[i].dbm : -80;
			st->pending = hw.sig[i].pending;
			st->tone_ok = hw.rx_tone.type == TONE_NONE || same_tone(hw.rx_tone, hw.sig[i].tone);
			ctcss = hw.sig[i].tone.type == TONE_CTCSS ? hw.sig[i].tone.value : 0;
		}
	}
	if (hw.soft_ctcss && hw.rx_tone.type == TONE_CTCSS) {
		st->tone_ok = software_tone_match(ctcss);
	}
}
static void r_audio(bool on) { hw.audio = on; }
static bool r_tx_tone(uint16_t hz)
{
	if (!hw.has_tx_tone) {
		return false;
	}
	hw.tone_hz = hz;
	hw.key_down = hz != 0;
	if (hw.tone_calls < 16) {
		hw.tone_log[hw.tone_calls] = hz;
	}
	hw.tone_calls++;
	return true;
}
static bool r_tx_tone_key(bool down)
{
	hw.key_calls++;
	hw.key_down = down;
	return hw.tone_hz != 0;
}
static bool r_tx_dtmf(char digit)
{
	hw.dtmf_calls++;
	hw.mixed += digit != 0 && hw.tail_on;
	if (digit == 0) {
		if (hw.dtmf != 0 && hw.dtmf_n > 0) {
			hw.dtmf_off[hw.dtmf_n - 1] = now;
		}
	} else if (hw.dtmf_n < 32) {
		hw.dtmf_log[hw.dtmf_n] = digit;
		hw.dtmf_on[hw.dtmf_n++] = now;
	}
	hw.dtmf = digit;
	return true;
}
static void r_tx_tone_side(bool on) { hw.side = on; hw.side_calls++; }
static void r_rx_sleep(bool sleep)
{
	hw.asleep = sleep;
	if (sleep) {
		hw.sleeps++;
	} else {
		hw.wakes++;
	}
}
static const hal_radio_t fake_radio = {
	.init = r_init, .set_mode = r_set_mode, .rx = r_rx, .tx = r_tx, .tx_off = r_tx_off, .status = r_status,
	.tx_ptt = r_tx_ptt,
	.audio = r_audio, .tx_tone = r_tx_tone, .tx_dtmf = r_tx_dtmf, .rx_sleep = r_rx_sleep, .tx_tail = r_tx_tail,
};
static const hal_radio_t fake_radio_no_dtmf = {
	.init = r_init, .set_mode = r_set_mode, .rx = r_rx, .tx = r_tx, .tx_off = r_tx_off, .status = r_status,
	.audio = r_audio, .tx_tone = r_tx_tone, .rx_sleep = r_rx_sleep, .tx_tail = r_tx_tail,
};

static void p_led(uint8_t which, bool on) { hw.led[which] = on; }
static uint16_t p_battery_mv(void) { return hw.battery_mv; }
static uint8_t p_battery_pct(void) { return hw.battery_mv >= 7400 ? 50 : 5; }
static uint8_t p_mic(void) { return hw.mic; }
static void p_vibrate(uint16_t ms)
{
	if (hw.vibes < 8) {
		hw.vibe_ms[hw.vibes] = ms;
		hw.vibe_at[hw.vibes] = now;
	}
	hw.vibes++;
}
static const hal_power_t fake_power = {
	.led = p_led, .battery_mv = p_battery_mv, .battery_pct = p_battery_pct, .mic_level = p_mic,
	.vibrate = p_vibrate,
};
// A mobile that measures its DC input (supply_mv) and has no battery; the battery hooks stay to show they aren't read
static uint16_t p_supply_mv(void) { return hw.battery_mv; }
static const hal_power_t fake_supply_power = {
	.led = p_led, .battery_mv = p_battery_mv, .battery_pct = p_battery_pct, .mic_level = p_mic,
	.vibrate = p_vibrate, .supply_mv = p_supply_mv,
};

static struct {
	int starts, stops;
	bool streaming;
	bool pcm;
	audio_block_cb_t cb;
} aud;
static bool a_start_fails;	// the codec clock check fails after the callback already ran once
static bool a_start(audio_block_cb_t cb, void *ctx)
{
	aud.starts++;
	if (a_start_fails) {
		int16_t m[AUDIO_BLOCK_SAMPLES] = { 0 }, s[AUDIO_BLOCK_SAMPLES];
		cb(m, s, ctx);
		return false;
	}
	aud.cb = cb;
	aud.streaming = true;
	return true;
}
static void a_stop(void) { aud.streaming = false; aud.cb = NULL; aud.stops++; }
static void a_pcm(bool on) { aud.pcm = on; }
static const hal_audio_t fake_audio = { .start = a_start, .stop = a_stop, .speaker_pcm = a_pcm };

// The amplifier hang hook (hal_audio_t.speaker_warm)
static int warm_calls;
static bool warm_state;
static void a_warm(bool on)
{
	warm_calls++;
	warm_state = on;
}

// FM transmit audio from the MCU (hal_audio_tap_t.fm_tx_inject): what the radio core asked for
static struct {
	bool ok;		// the board accepts
	int calls;
	audio_tap_pull_t pull;	// the source it was given (NULL: the microphone)
} tap_hw;
static bool t_inject(audio_tap_pull_t pull, audio_tap_mode_t mode)
{
	(void)mode;
	tap_hw.calls++;
	if (!tap_hw.ok) {
		return false;
	}
	tap_hw.pull = pull;
	return true;
}
static const hal_audio_tap_t fake_tap = { .caps = AUDIO_TAP_FM_RX | AUDIO_TAP_FM_TX, .fm_tx_inject = t_inject };

static bool v_present(void) { return true; }
static void v_reset(void) {}
static unsigned v_enc_blocks, v_enc_tone;	// frames encoded, and those whose samples are not the (silent) mic's: a tone
static unsigned v_enc_first, v_enc_last;	// the first and last of them, 1 + their index among the frames (0: none)
static void v_encode(const int16_t *pcm, uint8_t *bits)
{
	bool sound = false;
	for (int i = 0; i < VOCODER_FRAME_SAMPLES; i++) {
		sound = sound || pcm[i] != 0;
	}
	v_enc_blocks++;
	v_enc_tone += sound;
	if (sound) {
		v_enc_first = v_enc_first != 0 ? v_enc_first : v_enc_blocks;
		v_enc_last = v_enc_blocks;
	}
	memset(bits, 0, VOCODER_BITS);
}
static void v_decode(const uint8_t *bits, int16_t *pcm) { (void)bits; memset(pcm, 0, VOCODER_FRAME_SAMPLES * 2); }
static const hal_vocoder_t fake_vocoder = { v_present, v_reset, v_encode, v_decode, NULL, NULL, NULL, NULL, NULL };

static const band_t bands[] = {
	{ 136000000, 174000000, true },
	{ 400000000, 480000000, true },
};
static const char *const power_names[] = { "L", "M", "H" };

board_t board = {
	.name = "fake",
	.bands = bands,
	.band_count = 2,
	.power_count = 3,
	.power_names = power_names,
	.power_default = 1,
	.radio = &fake_radio,
	.power = &fake_power,
	.dmr = &sim_modem,
	.audio = &fake_audio,
	.audio_tap = &fake_tap,
	.vocoder = &fake_vocoder,
	.battery_low_mv = 6400,
	.battery_critical_mv = 6000,
};

// ---- fake codeplug: one zone of 7 channels ----
#define NCH 8
static channel_t chans[NCH + 1];
static bool used[NCH + 1];
static zone_t zone;

codeplug_source_t codeplug_source(void) { return CODEPLUG_OPENFW; }
uint32_t codeplug_serial(void) { return 1; }
// The settings store runs from RAM here (no flash map); its locks are no-ops
void storage_lock(void) {}
void storage_unlock(void) {}
void storage_quick_lock(void) {}
void storage_quick_unlock(void) {}
uint16_t codeplug_channel_count(void) { return NCH; }
bool codeplug_channel(uint16_t n, channel_t *out)
{
	if (n < 1 || n > NCH || !used[n]) {
		return false;
	}
	*out = chans[n];
	return true;
}
static zone_t zone2;		// dual watch: a second zone when nzones is 2
static uint16_t nzones;
uint16_t codeplug_zone_count(void) { return nzones; }
bool codeplug_zones_stored(void) { return true; }
bool codeplug_zone(uint16_t i, zone_t *out)
{
	if (i == CODEPLUG_ZONE_ALL) {	// All channels: the virtual zone (codeplug_all_fake.h)
		memset(out, 0, sizeof(*out));
		strcpy(out->name, "All channels");
		out->all = true;
		return true;
	}
	if (i >= nzones) {
		return false;
	}
	*out = i == 0 ? zone : zone2;
	return true;
}
#include "sim/codeplug_all_fake.h"
static const contact_t contacts[] = { { "Local", 9, CONTACT_GROUP, 0 }, { "Net", 99, CONTACT_GROUP, 0 } };
uint32_t codeplug_dmr_id(void) { return 9996543; }
// The settings area holds only the Settings > Sound tone keys here: one-byte bools, -1 absent (kv_tone_set)
static int16_t kv_tone[CODEPLUG_KEY_TX_DENY_TONE - CODEPLUG_KEY_CALL_END_TONE + 1] = { -1, -1, -1, -1 };
static uint8_t kv_serial;
int codeplug_kv_get(uint16_t key, void *buf, uint16_t max)
{
	if (key < CODEPLUG_KEY_CALL_END_TONE || key > CODEPLUG_KEY_TX_DENY_TONE || kv_tone[key - CODEPLUG_KEY_CALL_END_TONE] < 0) {
		return -1;
	}
	if (max > 0) {
		*(uint8_t *)buf = (uint8_t)kv_tone[key - CODEPLUG_KEY_CALL_END_TONE];
	}
	return 1;
}
bool codeplug_kv_write(const codeplug_kv_op_t *ops, uint8_t n) { (void)ops; (void)n; return false; }
static void kv_tone_set(uint16_t key, int16_t v)
{
	kv_tone[key - CODEPLUG_KEY_CALL_END_TONE] = v;
	kv_serial++;	// as codeplug_kv_write: the radio core reads the keys again
}
void codeplug_kv_begin(codeplug_kv_cursor_t *c, uint16_t lo, uint16_t hi)
{
	c->at = lo < CODEPLUG_KEY_CALL_END_TONE ? CODEPLUG_KEY_CALL_END_TONE : lo;
	c->hi = hi > CODEPLUG_KEY_TX_DENY_TONE ? CODEPLUG_KEY_TX_DENY_TONE : hi;
}
// No settings area to write: the radio core writes no tag
bool codeplug_kv_set(uint16_t key, const void *value, uint16_t len) { (void)key; (void)value; (void)len; return false; }
bool codeplug_kv_remove(uint16_t key) { (void)key; return false; }
int codeplug_kv_next(codeplug_kv_cursor_t *c, uint16_t *key, void *buf, uint16_t max)
{
	for (; c->at <= c->hi; c->at++) {
		int16_t v = kv_tone[c->at - CODEPLUG_KEY_CALL_END_TONE];
		if (v >= 0) {
			*key = c->at++;
			if (max > 0) {
				*(uint8_t *)buf = (uint8_t)v;
			}
			return 1;
		}
	}
	return -1;
}
uint8_t codeplug_kv_serial(void) { return kv_serial; }
bool codeplug_contact(uint16_t index, contact_t *out)
{
	if (index < 1 || index > sizeof(contacts) / sizeof(contacts[0])) {
		return false;
	}
	*out = contacts[index - 1];
	return true;
}
// RX group list 1: Local and Net
bool codeplug_listen_list(uint16_t index, listen_list_t *out)
{
	if (index != 1) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	strcpy(out->name, "Both");
	out->count = 2;
	out->contacts[0] = 1;
	out->contacts[1] = 2;
	return true;
}
bool codeplug_contact_find(uint32_t id, bool group, contact_t *out)
{
	if (group && id == 9) {
		*out = contacts[0];
		return true;
	}
	return false;
}
bool codeplug_dmr_settings(codeplug_dmr_settings_t *out)
{
	*out = (codeplug_dmr_settings_t){ "Q0TEST", 0, 0 };
	return true;
}
bool dmr_iddb_lookup(uint32_t id, char *out, size_t len) { (void)id; (void)out; (void)len; return false; }

static void add(uint16_t n, const char *name, uint32_t hz, uint8_t mode)
{
	memset(&chans[n], 0, sizeof(chans[n]));
	strcpy(chans[n].name, name);
	chans[n].rx_hz = chans[n].tx_hz = hz;
	chans[n].mode = mode;
	chans[n].power = CODEPLUG_POWER_DEFAULT;
	chans[n].color_code = 1;
	chans[n].timeslot = 1;
	used[n] = true;
}

// Zone positions: 0 ch1 Home 146.520, 1 ch2 Tone 146.940 (CTCSS 100.0 both ways), 2 ch3 Skip 147.000 (scan skip),
// 3 (empty slot 4), 4 ch5 Other 145.500, 5 ch6 DMR 438.500 (CC 1, TS 1, TG 9), 6 ch7 Last 146.580 (TOT 30 s)
static void setup_codeplug(void)
{
	memset(used, 0, sizeof(used));
	add(1, "Home", 146520000, RADIO_MODE_FM);
	add(2, "Tone", 146940000, RADIO_MODE_FM);
	chans[2].rx_tone = chans[2].tx_tone = (subtone_t){ TONE_CTCSS, 1000 };
	add(3, "Skip", 147000000, RADIO_MODE_FM);
	chans[3].scan_skip = true;
	add(5, "Other", 145500000, RADIO_MODE_FM);
	add(6, "DMR", 438500000, RADIO_MODE_DMR);
	chans[6].contact = 1;
	add(7, "Last", 146580000, RADIO_MODE_FM);
	chans[7].tot_s = 30;
	nzones = 1;
	memset(&zone, 0, sizeof(zone));
	strcpy(zone.name, "Z");
	zone.count = 7;
	for (int i = 0; i < 7; i++) {
		zone.channels[i] = (uint16_t)(i + 1);
	}
}

static radio_sm_t sm;

static void req2(uint8_t type, int32_t arg, uint32_t arg2)
{
	radio_req_t r = { .type = type, .arg = arg, .arg2 = arg2 };
	radio_sm_request(&sm, &r, now);
}
static void req(uint8_t type, int32_t arg) { req2(type, arg, 0); }

// 5 ms steps: modem slots every 30 ms, the stack tick every 10 ms, the status poll every 25 ms; and the audio
// callback every 20 ms while a stream runs (so beeps play out and the own stream stops)
static int16_t spk[AUDIO_BLOCK_SAMPLES];
static int16_t mic[AUDIO_BLOCK_SAMPLES];
static void air_burst(void);
static void kept_timing(void);
static struct {
	bool on;		// a DMR voice call in progress (no header: it started before the radio came by)
	uint32_t hz;
	uint32_t t0;		// burst A of a superframe was on air then (bursts every 60 ms)
	uint32_t dst;		// the talkgroup
	uint8_t lc_at;		// the modem hands over the embedded LC at the F of this superframe after it joined (1:
				// the first complete one; 2: the next, as with a sticky LC equal to this call's)
	bool joined;
	uint32_t join_rx_ms;	// the tune it joined on
	uint8_t sf;		// superframes delivered since it joined
} air;

static void run(uint32_t ms)
{
	for (uint32_t t = 0; t < ms; t += 5) {
		now += 5;
		if (now % 30 == 0) {
			sim_slot();
		}
		kept_timing();
		if (air.on && now >= air.t0 && (now - air.t0) % 60u == 0) {
			air_burst();
		}
		if (now % RADIO_TICK_MS == 0) {
			radio_sm_tick(&sm, now);
		}
		if (now % RADIO_POLL_MS == 0) {
			radio_sm_poll(&sm, now);
		}
		if (now % 20 == 0 && aud.streaming && aud.cb != NULL) {
			aud.cb(mic, spk, NULL);
		}
	}
}

static void signal_on(int i, uint32_t hz, uint8_t noise, subtone_t tone)
{
	hw.sig[i].hz = hz;
	hw.sig[i].noise = noise;
	hw.sig[i].tone = tone;
}

static const subtone_t no_tone = { TONE_NONE, 0 };

static void start(void)
{
	memset(&air, 0, sizeof(air));
	ambeVoiceStop();
	memset(&aud, 0, sizeof(aud));
	sim_reset();
	memset(&hw, 0, sizeof(hw));
	hw.battery_mv = 8000;
	hw.has_tx_tone = true;
	v_enc_blocks = v_enc_tone = v_enc_first = v_enc_last = 0;
	beep_reset_stats();
	setup_codeplug();
	now = 1000;
	settings_init();	// no flash: the defaults again (the last test's settings were "saved" in RAM)
	radio_sm_init(&sm, now);
	run(100);
}

// The audio mux back to its start-up state. The DMR voice stream keeps the mux's wrapped HAL (its `aud`) from the
// first voice of a DMR channel until the radio leaves DMR, so it stops first: audio_mux_reset() zeroes that HAL, and
// start()'s ambeVoiceStop() would then call its NULL stop
static void mux_reset(void)
{
	ambeVoiceStop();
	audio_mux_reset();
}

static void settings(void (*edit)(radio_settings_t *))
{
	radio_settings_t s = sm.set;
	edit(&s);
	radio_sm_set_settings(&sm, &s, now);
}

static void set_resume_time(radio_settings_t *s);
static void set_resume_stop(radio_settings_t *s);
static void set_resume_carrier(radio_settings_t *s);
static void set_priority(radio_settings_t *s);
static void set_tot(radio_settings_t *s);

// ---- the scan engine on its own ----

static bool all_usable(uint16_t pos, void *ctx) { (void)ctx; return pos != 3; }

// Each call is a channel read from the codeplug on the radio: count them, and the positions read
static unsigned usable_reads, usable_origin_reads;
static bool counted_usable(uint16_t pos, void *ctx)
{
	usable_reads++;
	if (pos == *(const uint16_t *)ctx)
		usable_origin_reads++;
	return pos != 3;
}

// Without priority, a step reads only the channels it passes, not the start channel too
static void test_scan_step_reads(void)
{
	scan_t s;
	memset(&s, 0, sizeof(s));
	scan_cfg_t cfg = { .dwell_ms = 150, .probe_ms = 300, .hold_ms = 5000, .delay_ms = 2000,
			   .resume = SCAN_RESUME_CARRIER };
	s.origin_pos = 1;
	scan_begin(&s, SCAN_ZONE, &cfg, 0);
	uint16_t origin = 1;
	usable_reads = usable_origin_reads = 0;
	CHECK(scan_next_pos(&s, 6, counted_usable, &origin) == 2);
	CHECK(usable_reads == 1 && usable_origin_reads == 0);
	usable_reads = 0;
	CHECK(scan_next_pos(&s, 6, counted_usable, &origin) == 4);	// 3 is unusable: two reads
	CHECK(usable_reads == 2 && usable_origin_reads == 0);
	// the sweep still reaches the start channel in its turn
	CHECK(scan_next_pos(&s, 6, counted_usable, &origin) == 5);
	CHECK(scan_next_pos(&s, 6, counted_usable, &origin) == 0);
	CHECK(scan_next_pos(&s, 6, counted_usable, &origin) == 1 && usable_origin_reads == 1);
	// with priority on, the start channel is checked for its revisit
	cfg.priority = true;
	scan_begin(&s, SCAN_ZONE, &cfg, 0);
	usable_reads = usable_origin_reads = 0;
	CHECK(scan_next_pos(&s, 6, counted_usable, &origin) == 2);
	CHECK(usable_origin_reads == 1);
}

// A zone's priority channel (scan_watch): revisits go to it, not the start channel, first of all and after every
// SCAN_PRIORITY_EVERY others; a hold elsewhere is due a look every SCAN_PEEK_MS, and the hold's time carries on after
static void test_scan_watch_engine(void)
{
	scan_t s;
	memset(&s, 0, sizeof(s));
	scan_cfg_t cfg = { .dwell_ms = 150, .probe_ms = 300, .hold_ms = 5000, .delay_ms = 2000,
			   .resume = SCAN_RESUME_TIME };
	s.origin_pos = 0;
	scan_begin(&s, SCAN_ZONE, &cfg, 0);
	CHECK(!s.watch && s.priority_pos == 0 && s.peek_from == SCAN_NO_PEEK);
	scan_watch(&s, 4);
	CHECK(s.watch && s.cfg.priority);
	static const int order[] = { 4, 1, 2, 4, 5, 0, 4, 1 };	// 3 is unusable
	for (unsigned i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
		CHECK(scan_next_pos(&s, 6, all_usable, NULL) == order[i]);
	}

	// Held on position 1: no look until SCAN_PEEK_MS after its retune, none on the priority channel itself
	scan_tuned(&s, 1000);
	CHECK(scan_poll(&s, 1100, true, true, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_HOLD);
	uint32_t held = s.phase_ms;
	CHECK(!scan_peek_due(&s, 1, 1000 + SCAN_PEEK_MS - 1) && scan_peek_due(&s, 1, 1000 + SCAN_PEEK_MS));
	CHECK(!scan_peek_due(&s, 4, 1000 + SCAN_PEEK_MS));
	scan_peek_begin(&s, 1);
	CHECK(s.peek_from == 1 && s.since_priority == 0 && s.peeks == 1 && !scan_peek_due(&s, 1, 9000));
	scan_tuned(&s, 3000);		// on the priority channel
	CHECK(s.phase == SCAN_PH_LISTEN);
	scan_tuned(&s, 3060);		// quiet: back on 1
	scan_peek_back(&s);
	CHECK(s.peek_from == SCAN_NO_PEEK && s.phase == SCAN_PH_HOLD && s.phase_ms == held);
	// The signal back after a gap (a DMR late entry): held with the first hold's time, which runs out on time
	CHECK(scan_poll(&s, 3120, false, false, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_RESUME);
	CHECK(scan_poll(&s, 3400, true, true, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_HOLD && s.phase_ms == held);
	CHECK(scan_poll(&s, held + 5000, true, true, false) == SCAN_ACT_NEXT);
	// A call found by the look holds there: the look is over
	scan_tuned(&s, 7000);
	CHECK(scan_poll(&s, 7100, true, true, false) == SCAN_ACT_NONE);
	scan_peek_begin(&s, 1);
	scan_tuned(&s, 9100);
	CHECK(scan_poll(&s, 9200, true, true, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_HOLD &&
	      s.peek_from == SCAN_NO_PEEK);
	// Monitor or a transmission during a look: the scan stays where the user is
	scan_peek_begin(&s, 1);
	scan_pause(&s, true, 9300);
	CHECK(s.peek_from == SCAN_NO_PEEK);
	scan_pause(&s, false, 9400);
	scan_peek_begin(&s, 1);
	scan_talked(&s, 9500);
	CHECK(s.peek_from == SCAN_NO_PEEK);
	// A nuisance-deleted priority channel is never looked at
	scan_tuned(&s, 10000);
	CHECK(scan_poll(&s, 10100, true, true, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_HOLD);
	CHECK(scan_nuisance_pos(&s, 4) && !scan_peek_due(&s, 1, 10000 + SCAN_PEEK_MS));
}

// Reverse zone and VFO scans: the same bounds, skip list and wrap rules apply in the other direction.
static void test_scan_reverse_engine(void)
{
	scan_t s;
	memset(&s, 0, sizeof(s));
	scan_cfg_t cfg = { .dwell_ms = 150, .probe_ms = 300, .delay_ms = 2000, .resume = SCAN_RESUME_CARRIER };
	s.origin_pos = 1;
	scan_begin(&s, SCAN_ZONE, &cfg, 0);
	CHECK(s.direction == 1); // existing scans remain forward by default
	s.direction = -1;
	static const int reverse[] = { 0, 5, 4, 2, 1 };
	for (unsigned i = 0; i < sizeof(reverse) / sizeof(reverse[0]); i++) {
		CHECK(scan_next_pos(&s, 6, all_usable, NULL) == reverse[i]);
	}
	CHECK(scan_nuisance_pos(&s, 5));
	CHECK(scan_next_pos(&s, 6, all_usable, NULL) == 0);
	CHECK(scan_next_pos(&s, 6, all_usable, NULL) == 4); // skipped 5 and unusable 3

	memset(&s, 0, sizeof(s));
	s.lo_hz = 146000000;
	s.hi_hz = 146100000;
	scan_begin(&s, SCAN_VFO, &cfg, 0);
	s.direction = -1;
	CHECK(scan_next_hz(&s, 146100000, 25000) == 146075000);
	CHECK(scan_next_hz(&s, 146000000, 25000) == 146100000); // wrap to the top
	CHECK(scan_next_hz(&s, 146025000, 25000) == 146000000);
	CHECK(scan_nuisance_hz(&s, 146075000));
	CHECK(scan_next_hz(&s, 146100000, 25000) == 146050000); // skipped frequency
}


// Direction requests start a reverse scan and change an active scan without stopping it.
static void test_scan_reverse_requests(void)
{
	start();
	req(RREQ_SCAN, RSCAN_DOWN);
	CHECK(sm.view.scan == SCAN_ZONE && sm.scan.direction == -1);
	req(RREQ_SCAN, RSCAN_UP);
	CHECK(sm.view.scan == SCAN_ZONE && sm.scan.direction == 1);
	req(RREQ_SCAN, RSCAN_STOP);
	CHECK(sm.view.scan == SCAN_OFF);
}

// The radio task's deadlines (radio_deadline.h): on time, the polls keep their cadence; a run of polls that each
// outlast the period (a scan's slow retunes) still leaves a whole period idle after each one for the lower priority
// tasks, instead of polling back to back; tick counts wrap
static void test_radio_deadlines(void)
{
	const uint32_t P = RADIO_POLL_MS;
	CHECK(radio_deadline_next(100, P, 104) == 100 + P);	// on time: the cadence holds
	CHECK(radio_deadline_next(100, P, 100 + P) == 100 + 2 * P);	// finished just as the next was due
	// the task loop with every poll taking 35 ms: time other tasks get between polls
	uint32_t t = 1000, due = t, idle_min = UINT32_MAX;
	for (int i = 0; i < 100; i++) {
		if ((int32_t)(t - due) < 0) {
			uint32_t idle = due - t;	// the task waits: the others run
			if (idle < idle_min) {
				idle_min = idle;
			}
			t = due;
		}
		t += 35;	// the poll
		due = radio_deadline_next(due, P, t);
	}
	CHECK(idle_min == P);
	// across the wrap
	CHECK(radio_deadline_next(UINT32_MAX - 19, P, UINT32_MAX - 3) == (uint32_t)(UINT32_MAX - 19 + P));
	CHECK(radio_deadline_next(UINT32_MAX - 19, P, 9) == 9 + P);
}

static void test_scan_engine(void)
{
	scan_t s;
	memset(&s, 0, sizeof(s));
	scan_cfg_t cfg = { .dwell_ms = 150, .probe_ms = 300, .hold_ms = 5000, .delay_ms = 2000,
			   .resume = SCAN_RESUME_CARRIER };
	s.origin_pos = 1;
	scan_begin(&s, SCAN_ZONE, &cfg, 0);
	CHECK(scan_on(&s) && s.phase == SCAN_PH_LISTEN && s.sweep_pos == 1);

	// Positions: 3 is unusable; the sweep wraps
	CHECK(scan_next_pos(&s, 6, all_usable, NULL) == 2);
	CHECK(scan_next_pos(&s, 6, all_usable, NULL) == 4);
	CHECK(scan_next_pos(&s, 6, all_usable, NULL) == 5);
	CHECK(scan_next_pos(&s, 6, all_usable, NULL) == 0);
	CHECK(scan_next_pos(&s, 6, all_usable, NULL) == 1);
	CHECK(scan_nuisance_pos(&s, 2) && !scan_nuisance_pos(&s, 2) && s.skipped == 1);
	CHECK(scan_next_pos(&s, 6, all_usable, NULL) == 4);

	// Timing: settle, dwell, nothing heard -> next
	scan_tuned(&s, 1000);
	CHECK(scan_poll(&s, 1025, true, true, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_LISTEN);	// settling
	CHECK(scan_poll(&s, 1100, false, false, false) == SCAN_ACT_NONE);
	CHECK(scan_poll(&s, 1150, false, false, false) == SCAN_ACT_NEXT);
	// A carrier at the end of the dwell: probe, then give up after probe_ms
	scan_tuned(&s, 2000);
	CHECK(scan_poll(&s, 2150, false, true, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_PROBE);
	CHECK(scan_poll(&s, 2300, false, true, false) == SCAN_ACT_NONE);
	CHECK(scan_poll(&s, 2450, false, true, false) == SCAN_ACT_NEXT);
	// ... or the carrier goes away
	scan_tuned(&s, 3000);
	scan_poll(&s, 3150, false, true, false);
	CHECK(scan_poll(&s, 3175, false, false, false) == SCAN_ACT_NEXT);
	// Hold on a signal, resume delay after it ends, back to hold if it returns
	scan_tuned(&s, 4000);
	CHECK(scan_poll(&s, 4075, true, true, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_HOLD && s.holds == 1);
	CHECK(scan_poll(&s, 20000, true, true, false) == SCAN_ACT_NONE);	// carrier mode: no hold limit
	CHECK(scan_poll(&s, 20025, false, false, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_RESUME);
	CHECK(scan_poll(&s, 21000, true, true, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_HOLD);
	scan_poll(&s, 21025, false, false, false);
	CHECK(scan_poll(&s, 23000, false, false, false) == SCAN_ACT_NONE);
	CHECK(scan_poll(&s, 23025, false, false, false) == SCAN_ACT_NEXT);
	// Time mode: moves on while the signal lasts
	s.cfg.resume = SCAN_RESUME_TIME;
	scan_tuned(&s, 30000);
	scan_poll(&s, 30075, true, true, false);
	CHECK(scan_poll(&s, 35000, true, true, false) == SCAN_ACT_NONE);
	CHECK(scan_poll(&s, 35075, true, true, false) == SCAN_ACT_NEXT);
	// Stop mode: the first signal ends the scan
	s.cfg.resume = SCAN_RESUME_STOP;
	scan_tuned(&s, 40000);
	CHECK(scan_poll(&s, 40075, true, true, false) == SCAN_ACT_STOP);
	// Paused: nothing moves; resuming listens afresh
	s.cfg.resume = SCAN_RESUME_CARRIER;
	scan_tuned(&s, 50000);
	scan_pause(&s, true, 50050);
	CHECK(scan_poll(&s, 60000, false, false, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_PAUSED);
	scan_pause(&s, false, 60000);
	CHECK(scan_poll(&s, 60100, false, false, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_LISTEN);
	CHECK(scan_poll(&s, 60150, false, false, false) == SCAN_ACT_NEXT);
	// DMR: a carrier seen in the last carrier_hold_ms still counts (direct mode is on air every other slot) ...
	s.cfg.probe_ms = 700;
	s.cfg.sync_ms = 1500;
	s.cfg.carrier_hold_ms = 150;
	uint32_t probes = s.probes;
	scan_tuned(&s, 70000);
	CHECK(scan_poll(&s, 70075, false, true, false) == SCAN_ACT_NONE);
	CHECK(scan_poll(&s, 70150, false, false, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_PROBE);
	CHECK(s.probes == probes + 1);
	CHECK(scan_poll(&s, 70200, false, false, false) == SCAN_ACT_NONE);
	CHECK(scan_poll(&s, 70250, false, false, false) == SCAN_ACT_NEXT);	// nothing for 175 ms
	// ... a flickering carrier keeps the probe for probe_ms
	scan_tuned(&s, 80000);
	scan_act_t a = SCAN_ACT_NONE;
	uint32_t t = 80050;
	for (; t <= 82000 && a == SCAN_ACT_NONE; t += 25) {
		a = scan_poll(&s, t, false, (t / 25) % 2 == 0, false);
	}
	CHECK(a == SCAN_ACT_NEXT && t - 25 == 80150 + 700);
	// ... and sync (bursts with the channel's color code) extends it to sync_ms
	scan_tuned(&s, 90000);
	a = SCAN_ACT_NONE;
	for (t = 90050; t <= 93000 && a == SCAN_ACT_NONE; t += 25) {
		a = scan_poll(&s, t, false, (t / 25) % 2 == 0, t >= 90500);
	}
	CHECK(a == SCAN_ACT_NEXT && t - 25 == 90150 + 1500 && s.stats_synced == 1);
	s.cfg.sync_ms = s.cfg.carrier_hold_ms = 0;
	scan_end(&s);
	CHECK(!scan_on(&s) && s.skipped == 0 && !scan_pos_skipped(&s, 2));

	// Priority: the start channel after every SCAN_PRIORITY_EVERY others, not in the sweep itself
	memset(&s, 0, sizeof(s));
	cfg.priority = true;
	s.origin_pos = 0;
	scan_begin(&s, SCAN_ZONE, &cfg, 0);
	int seq[8];
	for (int i = 0; i < 8; i++) {
		seq[i] = scan_next_pos(&s, 6, all_usable, NULL);
	}
	CHECK(seq[0] == 1 && seq[1] == 2 && seq[2] == 0 && seq[3] == 4 && seq[4] == 5 && seq[5] == 0);
	CHECK(seq[6] == 1 && seq[7] == 2);

	// Our own transmission (dual watch goes on through PTT): marked every poll while it lasts, then the stop waits
	// the delay as after a signal, and a reply holds it
	memset(&s, 0, sizeof(s));
	cfg.priority = false;
	scan_begin(&s, SCAN_DUAL, &cfg, 0);
	scan_talked(&s, 1000);
	CHECK(s.phase == SCAN_PH_RESUME);
	scan_talked(&s, 5000);
	CHECK(scan_poll(&s, 5025, false, false, false) == SCAN_ACT_NONE);
	CHECK(scan_poll(&s, 6975, false, false, false) == SCAN_ACT_NONE);
	CHECK(scan_poll(&s, 7000, false, false, false) == SCAN_ACT_NEXT);
	scan_talked(&s, 8000);
	CHECK(scan_poll(&s, 8100, true, true, false) == SCAN_ACT_NONE && s.phase == SCAN_PH_HOLD);

	// Nothing usable
	memset(&s, 0, sizeof(s));
	scan_begin(&s, SCAN_ZONE, &cfg, 0);
	for (uint16_t p = 0; p < 6; p++) {
		scan_nuisance_pos(&s, p);
	}
	CHECK(scan_next_pos(&s, 6, all_usable, NULL) == -1);

	// VFO: steps, wraps, skips nuisance frequencies
	memset(&s, 0, sizeof(s));
	s.lo_hz = 146000000;
	s.hi_hz = 146100000;
	scan_begin(&s, SCAN_VFO, &cfg, 0);
	CHECK(scan_next_hz(&s, 146000000, 25000) == 146025000);
	CHECK(scan_next_hz(&s, 146100000, 25000) == 146000000);
	CHECK(scan_next_hz(&s, 146090000, 25000) == 146000000);	// no room for a step: wrap
	CHECK(scan_next_hz(&s, 145000000, 25000) == 146000000);	// outside: the low end
	CHECK(scan_nuisance_hz(&s, 146050000) && !scan_nuisance_hz(&s, 146050000));
	CHECK(scan_next_hz(&s, 146025000, 25000) == 146075000);
	for (uint32_t hz = 146000000; hz <= 146100000; hz += 25000) {
		scan_nuisance_hz(&s, hz);
	}
	CHECK(scan_next_hz(&s, 146000000, 25000) == 0);

	// Early exit: quiet polls count only past the settle, any other poll starts the count again, and a carrier heard
	// once on the stop keeps the full dwell
	scan_t q;
	memset(&q, 0, sizeof(q));
	scan_cfg_t qc = { .dwell_ms = 150, .probe_ms = 300, .delay_ms = 2000, .quiet_polls = 3 };
	scan_begin(&q, SCAN_ZONE, &qc, 0);
	scan_tuned(&q, 1000);
	scan_quiet(&q, 1025, true);	// settling: not counted
	CHECK(q.quiet == 0 && scan_poll(&q, 1025, false, false, false) == SCAN_ACT_NONE);
	scan_quiet(&q, 1050, true);
	CHECK(scan_poll(&q, 1050, false, false, false) == SCAN_ACT_NONE);
	scan_quiet(&q, 1075, false);	// not quiet: the count starts again
	CHECK(q.quiet == 0 && scan_poll(&q, 1075, false, false, false) == SCAN_ACT_NONE);
	scan_quiet(&q, 1100, true);
	scan_quiet(&q, 1125, true);
	CHECK(scan_poll(&q, 1125, false, false, false) == SCAN_ACT_NONE);
	scan_quiet(&q, 1149, true);
	CHECK(scan_poll(&q, 1149, false, false, false) == SCAN_ACT_NEXT && q.quiet_exits == 1);
	scan_tuned(&q, 2000);
	CHECK(q.quiet == 0);
	scan_quiet(&q, 2050, false);
	CHECK(scan_poll(&q, 2050, false, true, false) == SCAN_ACT_NONE);	// a carrier: heard on this stop
	for (uint32_t ms = 2075; ms < 2150; ms += 25) {
		scan_quiet(&q, ms, true);
		CHECK(scan_poll(&q, ms, false, false, false) == SCAN_ACT_NONE);
	}
	CHECK(q.quiet_exits == 1);
	qc.quiet_polls = 0;	// off: the full dwell
	scan_begin(&q, SCAN_ZONE, &qc, 3000);
	scan_tuned(&q, 3000);
	for (uint32_t ms = 3050; ms < 3150; ms += 25) {
		scan_quiet(&q, ms, true);
		CHECK(scan_poll(&q, ms, false, false, false) == SCAN_ACT_NONE);
	}
	CHECK(scan_poll(&q, 3150, false, false, false) == SCAN_ACT_NEXT && q.quiet_exits == 0);
}

// ---- the battery monitor on its own ----

static void test_battery_module(void)
{
	batt_t b;
	batt_init(&b);
	CHECK(batt_update(&b, 7800, 6400, 6000, 1000) == BATT_EV_NONE && b.level == BATT_OK);
	CHECK(batt_update(&b, 0, 6400, 6000, 2000) == BATT_EV_NONE && b.mv == 7800);	// no reading
	// One sag is not a flat battery; three in a row are
	CHECK(batt_update(&b, 6300, 6400, 6000, 3000) == BATT_EV_NONE);
	CHECK(batt_update(&b, 6500, 6400, 6000, 4000) == BATT_EV_NONE && b.level == BATT_OK);
	batt_update(&b, 6300, 6400, 6000, 5000);
	batt_update(&b, 6300, 6400, 6000, 6000);
	CHECK(batt_update(&b, 6300, 6400, 6000, 7000) == BATT_EV_LOW && b.level == BATT_LOW);
	CHECK(batt_update(&b, 6300, 6400, 6000, 8000) == BATT_EV_NONE);
	CHECK(batt_update(&b, 6300, 6400, 6000, 7000 + BATT_LOW_REPEAT_MS) == BATT_EV_LOW);	// repeats
	// Hysteresis: 6500 isn't enough to leave low, 6600 is
	CHECK(batt_update(&b, 6500, 6400, 6000, 200000) == BATT_EV_NONE && b.level == BATT_LOW);
	batt_update(&b, 6600, 6400, 6000, 201000);
	CHECK(b.level == BATT_OK);
	// Straight to critical
	for (int i = 0; i < 3; i++) {
		batt_update(&b, 5900, 6400, 6000, 300000 + (uint32_t)i * 1000);
	}
	CHECK(b.level == BATT_CRITICAL && batt_critical_for(&b, 312000) == 10000);
	CHECK(batt_update(&b, 5900, 6400, 6000, 302000 + BATT_CRIT_REPEAT_MS) == BATT_EV_CRITICAL);
	// A charger: critical -> low (still below low + hysteresis) -> ok
	batt_update(&b, 6300, 6400, 6000, 400000);
	CHECK(b.level == BATT_LOW && batt_critical_for(&b, 400000) == 0);
	batt_update(&b, 7000, 6400, 6000, 401000);
	CHECK(b.level == BATT_OK);
	// No thresholds: never warns
	batt_init(&b);
	for (int i = 0; i < 5; i++) {
		CHECK(batt_update(&b, 5000, 0, 0, (uint32_t)i * 1000) == BATT_EV_NONE);
	}

	// Backlight
	CHECK(batt_backlight_pct(80, 30, 120, 0, BATT_OK) == 80);
	CHECK(batt_backlight_pct(80, 30, 120, 30000, BATT_OK) == 16);
	CHECK(batt_backlight_pct(10, 30, 120, 30000, BATT_OK) == 5);
	CHECK(batt_backlight_pct(80, 30, 120, 120000, BATT_OK) == 0);
	CHECK(batt_backlight_pct(80, 0, 0, 999999, BATT_OK) == 80);
	CHECK(batt_backlight_pct(80, 30, 120, 0, BATT_LOW) == BATT_DIM_PCT);
	// The keypad light: only at the set brightness
	CHECK(batt_key_light(80, 80));
	CHECK(!batt_key_light(16, 80));
	CHECK(!batt_key_light(0, 80));
	CHECK(!batt_key_light(BATT_DIM_PCT, 80));
	CHECK(batt_key_light(100, 255));
	CHECK(!batt_key_light(0, 0));
}

// ---- the beep engine on its own ----

// Tones without PCM audio (beep_init_tone): each segment's tone for its whole polls, then off
static uint16_t tone_hz[16];
static uint8_t tone_lvl[16];
static int tone_calls;
static void fake_tone(uint16_t hz, uint8_t level)
{
	if (tone_calls < 16) {
		tone_hz[tone_calls] = hz;
		tone_lvl[tone_calls] = level;
	}
	tone_calls++;
}

static void test_beep_tone(void)
{
	beep_init(NULL);
	beep_init_tone(fake_tone, 0);
	CHECK(beep_tone_route() && !beep_has_hang());	// the view's beep.tone 1, no beep.warm
	beep_reset_stats();
	tone_calls = 0;
	beep_play(BEEP_KEY, 0, false);
	CHECK(tone_calls == 0 && !beep_busy());

	// The key beep, 25 ms, timed to the millisecond from the radio task's next pass (beep_tone_run)
	beep_play(BEEP_KEY, 70, false);
	CHECK(tone_calls == 0 && beep_busy() && beep_tone_wait(1000) == 0);
	beep_tone_run(1000);
	CHECK(tone_calls == 1 && tone_hz[0] == 1000 && tone_lvl[0] == 70);
	CHECK(beep_tone_wait(1010) == 15);
	beep_tone_run(1024);
	CHECK(tone_calls == 1 && beep_busy());
	beep_tone_run(1025);
	CHECK(tone_calls == 2 && tone_hz[1] == 0 && !beep_busy() && beep_tone_wait(1025) == -1);
	beep_tone_run(1100);
	CHECK(tone_calls == 2);

	// A pattern with a gap, the GPS fix: 1200 Hz 45 ms, a 30 ms gap, 1800 Hz 80 ms (Crucible's call end has no gap)
	tone_calls = 0;
	beep_play(BEEP_GPS_FIX, 100, false);
	beep_tone_run(2000);
	CHECK(tone_calls == 1 && tone_hz[0] == 1200);
	beep_tone_run(2045);			// the gap, silent
	CHECK(tone_calls == 2 && tone_hz[1] == 0 && tone_lvl[1] == 0 && beep_busy());
	beep_tone_run(2075);			// the 1800 Hz tone, to 2155
	CHECK(tone_calls == 3 && tone_hz[2] == 1800 && tone_lvl[2] == 100);
	beep_tone_run(2154);
	CHECK(tone_calls == 3 && beep_busy());
	beep_service(false, 2155);		// beep_service runs the tones too
	CHECK(tone_calls == 4 && tone_hz[3] == 0 && !beep_busy());

	// A late pass makes every change due, in order
	tone_calls = 0;
	beep_play(BEEP_GPS_FIX, 100, false);
	beep_tone_run(3000);
	beep_tone_run(3200);
	CHECK(tone_calls == 4 && tone_hz[1] == 0 && tone_hz[2] == 1800 && tone_hz[3] == 0 && !beep_busy());

	// Crucible's call end, two notes back to back: 640 Hz 100 ms, then 950 Hz 50 ms with no gap
	tone_calls = 0;
	beep_play(BEEP_CALL_END, 100, false);
	beep_tone_run(3500);
	CHECK(tone_calls == 1 && tone_hz[0] == 640 && tone_lvl[0] == 100);
	beep_tone_run(3600);
	CHECK(tone_calls == 2 && tone_hz[1] == 950 && tone_lvl[1] == 100 && beep_busy());
	beep_tone_run(3650);
	CHECK(tone_calls == 3 && tone_hz[2] == 0 && !beep_busy());

	// A lead: each tone runs silent (level 0) that long first; a gap before a tone runs that tone silent, at least the
	// lead long
	beep_init_tone(fake_tone, 40);
	tone_calls = 0;
	beep_play(BEEP_KEY, 70, false);
	beep_tone_run(4000);
	CHECK(tone_calls == 1 && tone_hz[0] == 1000 && tone_lvl[0] == 0 && beep_tone_wait(4000) == 40);
	beep_tone_run(4040);
	CHECK(tone_calls == 2 && tone_hz[1] == 1000 && tone_lvl[1] == 70);
	beep_tone_run(4064);
	CHECK(tone_calls == 2);
	beep_tone_run(4065);
	CHECK(tone_calls == 3 && tone_hz[2] == 0 && !beep_busy());
	tone_calls = 0;
	beep_play(BEEP_GPS_FIX, 100, false);
	beep_tone_run(5000);			// 1200 Hz silent to 5040, sounding to 5085
	beep_tone_run(5040);
	CHECK(tone_calls == 2 && tone_hz[1] == 1200 && tone_lvl[1] == 100);
	beep_tone_run(5085);			// the 30 ms gap, stretched to the lead: 1800 Hz silent to 5125
	CHECK(tone_calls == 3 && tone_hz[2] == 1800 && tone_lvl[2] == 0);
	beep_tone_run(5124);
	CHECK(tone_calls == 3);
	beep_tone_run(5125);
	CHECK(tone_calls == 4 && tone_hz[3] == 1800 && tone_lvl[3] == 100);
	beep_tone_run(5204);
	CHECK(tone_calls == 4 && beep_busy());
	beep_tone_run(5205);
	CHECK(tone_calls == 5 && tone_hz[4] == 0 && !beep_busy());

	// A new pattern replaces one still sounding
	beep_init_tone(fake_tone, 0);
	tone_calls = 0;
	beep_play(BEEP_TX_DENY, 50, false);
	beep_tone_run(6000);
	beep_play(BEEP_KEY, 50, false);
	beep_tone_run(6010);
	CHECK(tone_calls == 2 && tone_hz[1] == 1000);
	beep_tone_run(6035);
	CHECK(tone_calls == 3 && tone_hz[2] == 0 && !beep_busy());
	beep_stats_t bs;
	beep_get_stats(&bs);
	CHECK(bs.played == 8 && bs.no_stream == 0);	// the eight patterns above with a level

	// No hook: dropped, as before
	beep_init_tone(NULL, 0);
	CHECK(!beep_tone_route());
	beep_play(BEEP_KEY, 50, false);
	beep_get_stats(&bs);
	CHECK(bs.no_stream == 1 && !beep_busy());

	// The sweep: a tone hook plays fixed pitches, so it is dropped (counted in no_stream), never a 1 Hz "tone"
	beep_init_tone(fake_tone, 0);
	tone_calls = 0;
	beep_play(BEEP_SWEEP, 70, false);
	beep_tone_run(7000);
	beep_get_stats(&bs);
	CHECK(tone_calls == 0 && !beep_busy() && bs.no_stream == 2);
}

// The speaker test's sweep (BEEP_SWEEP): silence with the route up, then a rising tone with no jump between samples, from
// BEEP_SWEEP_LO_HZ to BEEP_SWEEP_HI_HZ, then silence again
static void test_beep_sweep(void)
{
	memset(&aud, 0, sizeof(aud));
	beep_init(&fake_audio);
	const beep_seg_t *segs;
	CHECK(beep_pattern(BEEP_SWEEP, &segs) == 3 && segs[0].hz == 0 && segs[1].hz == BEEP_HZ_SWEEP && segs[2].hz == 0);
	uint32_t total = 0;
	for (int i = 0; i < 3; i++) {
		total += segs[i].ms;
	}
	beep_play(BEEP_SWEEP, 100, false);
	static int16_t out[(4600 / 20 + 20) * AUDIO_BLOCK_SAMPLES];
	int n = 0;
	int16_t blk[AUDIO_BLOCK_SAMPLES];
	while (beep_busy() && n + AUDIO_BLOCK_SAMPLES <= (int)(sizeof out / sizeof out[0])) {
		beep_audio_block(mic, blk, NULL);
		memcpy(&out[n], blk, sizeof blk);
		n += AUDIO_BLOCK_SAMPLES;
	}
	CHECK(!beep_busy() && aud.pcm);
	CHECK(n >= (int)(total * 8) && n <= (int)(total * 8) + 20 * AUDIO_BLOCK_SAMPLES);	// its length and the lead-in
	// The first sound: after the lead-in and the 400 ms of silence
	int first = 0;
	while (first < n && out[first] == 0) {
		first++;
	}
	CHECK(first >= 400 * 8 && first < 400 * 8 + 11 * AUDIO_BLOCK_SAMPLES);
	// Zero crossings in 20 ms near each end: about 2 x 20 ms x the frequency there
	int lo = 0, hi = 0;
	int a = first + 400, b = first + 4000 * 8 - 600;
	for (int i = a; i < a + 160; i++) {
		lo += (out[i] < 0) != (out[i + 1] < 0);
	}
	for (int i = b; i < b + 160; i++) {
		hi += (out[i] < 0) != (out[i + 1] < 0);
	}
	CHECK(lo >= 5 && lo <= 9);		// near 160 Hz
	CHECK(hi >= 145 && hi <= 155);		// near 3780 Hz
	// Phase continuous: each sample follows from the two before it as a sine at the sweep's frequency there would
	// (x[n+1] = 2 cos(w) x[n] - x[n-1]), within the sine table's
	// interpolation error
	double worst = 0;
	for (int i = first + 16 + 1; i < first + 4000 * 8 - 16; i++) {
		double f = BEEP_SWEEP_LO_HZ + (double)(BEEP_SWEEP_HI_HZ - BEEP_SWEEP_LO_HZ) * (i - first) / (4000 * 8);
		double pred = 2 * cos(2 * M_PI * f / 8000) * out[i] - out[i - 1];
		double e = fabs(out[i + 1] - pred);
		worst = e > worst ? e : worst;
	}
	CHECK(worst < 1500);	// about 450 at the top of the sweep; a jump misses by up to twice the amplitude
}

// A pattern handed over as steps (beep_play_custom): plays its length, in order; no tone, no play; a second one while
// the first plays leaves the first's copy alone and plays in full after it replaces it
static int crossings_of(const int16_t *p, int n)
{
	int c = 0;
	for (int i = 1; i < n; i++) {
		c += (p[i - 1] < 0) != (p[i] < 0);
	}
	return c;
}

static void test_beep_custom(void)
{
	memset(&aud, 0, sizeof(aud));
	beep_init(&fake_audio);
	beep_reset_stats();
	beep_seg_t a[] = { { 0, 40 }, { 1000, 80 }, { 2000, 80 } };
	beep_play_custom(a, 3, 100, false);
	CHECK(beep_busy());
	a[1].hz = 3000;		// the copy is the beep's: changing the caller's array changes nothing
	static int16_t out[60 * AUDIO_BLOCK_SAMPLES];
	int n = 0;
	int16_t blk[AUDIO_BLOCK_SAMPLES];
	while (beep_busy() && n + AUDIO_BLOCK_SAMPLES <= (int)(sizeof out / sizeof out[0])) {
		beep_audio_block(mic, blk, NULL);
		memcpy(&out[n], blk, sizeof blk);
		n += AUDIO_BLOCK_SAMPLES;
	}
	CHECK(!beep_busy());
	int first = 0;
	while (first < n && out[first] == 0) {
		first++;
	}
	// 40 ms of silence after the lead-in, then 1 kHz for 80 ms, then 2 kHz for 80 ms
	CHECK(first >= 40 * 8 && first < 40 * 8 + 11 * AUDIO_BLOCK_SAMPLES);
	int c1 = crossings_of(&out[first + 40], 80 * 8 - 120);
	int c2 = crossings_of(&out[first + 80 * 8 + 40], 80 * 8 - 120);
	CHECK(c1 >= 2 * 1000 * (80 * 8 - 120) / 8000 - 3 && c1 <= 2 * 1000 * (80 * 8 - 120) / 8000 + 3);
	CHECK(c2 >= 2 * 2000 * (80 * 8 - 120) / 8000 - 3 && c2 <= 2 * 2000 * (80 * 8 - 120) / 8000 + 3);

	// a list with no tone in it, an empty list and the sweep's marker value play nothing
	uint32_t played = 0;
	beep_stats_t st;
	beep_get_stats(&st);
	played = st.played;
	beep_seg_t quiet[] = { { 0, 100 }, { 1000, 0 }, { BEEP_HZ_SWEEP, 100 } };
	beep_play_custom(quiet, 3, 100, false);
	beep_play_custom(quiet, 0, 100, false);
	beep_play_custom(a, 3, 0, false);	// level 0
	beep_get_stats(&st);
	CHECK(st.played == played && !beep_busy());

	// a second pattern while the first plays replaces it (as any beep does), and plays in full
	beep_seg_t b1[] = { { 1000, 100 } };
	beep_seg_t b2[] = { { 1500, 60 } };
	beep_play_custom(b1, 1, 100, false);
	beep_audio_block(mic, blk, NULL);
	beep_audio_block(mic, blk, NULL);
	beep_play_custom(b2, 1, 100, false);
	n = 0;
	while (beep_busy() && n + AUDIO_BLOCK_SAMPLES <= (int)(sizeof out / sizeof out[0])) {
		beep_audio_block(mic, blk, NULL);
		memcpy(&out[n], blk, sizeof blk);
		n += AUDIO_BLOCK_SAMPLES;
	}
	first = 0;
	while (first < n && out[first] == 0) {
		first++;
	}
	int c = crossings_of(&out[first + 20], 60 * 8 - 60);
	CHECK(c >= 2 * 1500 * (60 * 8 - 60) / 8000 - 3 && c <= 2 * 1500 * (60 * 8 - 60) / 8000 + 3);
}

// The mic's echo of a beep (beep_mic_echo, the mic gate's: radio-features.md 4) lasts until the board has played all
// of the beep (hal_audio_t.spk_pending) and BEEP_ECHO_BLOCKS more. A beep on its own stream counts too, and what is
// left of its tail when that stream stops runs on in the voice stream's blocks: the talk permit played before keying
static bool echo_pending;
static bool e_pending(void) { return echo_pending; }

static void test_beep_echo(void)
{
	static const hal_audio_t held = { .start = a_start, .stop = a_stop, .speaker_pcm = a_pcm, .spk_pending = e_pending };
	int16_t blk[AUDIO_BLOCK_SAMPLES] = { 0 };
	memset(&aud, 0, sizeof(aud));
	beep_init(&held);
	for (int i = 0; i < 20; i++) {
		beep_mix(blk);
	}
	CHECK(!beep_mic_echo());

	// Mixed: the board still holds the beep's last blocks for three more (its buffers): the tail starts after them
	beep_play(BEEP_KEY, 50, true);
	CHECK(beep_mix(blk) && beep_mix(blk) && beep_mic_echo());	// 25 ms: two blocks
	echo_pending = true;
	for (int i = 0; i < 3; i++) {	// quiet blocks, the route held (BEEP_ROUTE_HOLD_BLOCKS) while the board plays them
		CHECK(beep_mix(blk) && beep_mic_echo());
	}
	echo_pending = false;
	for (int i = 0; i < BEEP_ECHO_BLOCKS; i++) {
		CHECK(beep_mic_echo());
		beep_mix(blk);
	}
	CHECK(!beep_mic_echo());
	// Speaker audio queued with no beep before it (a call's voice) holds nothing
	echo_pending = true;
	beep_mix(blk);
	CHECK(!beep_mic_echo());
	echo_pending = false;

	// Its own stream: the echo from the block after the first tone block; the stream stops with the tail not over,
	// and the voice stream that starts next (the transmission) mutes the rest of it, then opens
	beep_play(BEEP_KEY, 100, false);
	CHECK(aud.streaming);
	beep_audio_block(mic, blk, NULL);	// lead-in: silence
	CHECK(!beep_mic_echo());
	beep_audio_block(mic, blk, NULL);
	CHECK(beep_mic_echo());
	beep_audio_block(mic, blk, NULL);	// the tone ends
	beep_audio_block(mic, blk, NULL);	// one block of its tail
	int left = 0;
	for (; left < 20 && beep_mic_echo(); left++) {
		beep_mix(blk);
	}
	CHECK(left == BEEP_ECHO_BLOCKS - 1);
	CHECK(!beep_mic_echo());
	for (int i = 0; i < 8; i++) {
		beep_audio_block(mic, blk, NULL);
		beep_service(false, 0);
	}
	CHECK(!aud.streaming && !beep_mic_echo());
	beep_init(&fake_audio);
}

static void test_beep_module(void)
{
	memset(&aud, 0, sizeof(aud));
	beep_init(&fake_audio);
	beep_reset_stats();
	const beep_seg_t *segs;
	CHECK(beep_pattern(BEEP_KEY, &segs) == 1 && segs[0].hz == 1000 && segs[0].ms == 25);
	CHECK(beep_pattern(BEEP_NONE, &segs) == 0 && beep_pattern(BEEP_COUNT, &segs) == 0);
	for (int b = BEEP_KEY; b < BEEP_COUNT; b++) {
		uint8_t n = beep_pattern((beep_t)b, &segs);
		CHECK(n >= 1 && n <= BEEP_SEGS_MAX && (segs[0].hz != 0 || b == BEEP_SWEEP || b == BEEP_TX_PERMIT || b == BEEP_TX_PERMIT_SHORT));	// the sweep and the permit start silent
	}

	// Level 0 or BEEP_NONE: nothing
	beep_play(BEEP_KEY, 0, false);
	beep_play(BEEP_NONE, 50, false);
	CHECK(aud.starts == 0 && !beep_busy());

	// Own stream: started, one silent block with the speaker routed (the route settles), the pattern for its length
	// (25 ms = 200 samples: two blocks), the route held through four silent blocks, then the stream stops
	beep_play(BEEP_KEY, 100, false);
	CHECK(aud.starts == 1 && aud.streaming && beep_busy());
	int16_t blk[AUDIO_BLOCK_SAMPLES];
	beep_audio_block(mic, blk, NULL);
	CHECK(aud.pcm && blk[0] == 0 && blk[80] == 0 && blk[159] == 0 && beep_busy());
	beep_audio_block(mic, blk, NULL);
	int peak = 0;
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		int v = blk[i] < 0 ? -blk[i] : blk[i];
		peak = v > peak ? v : peak;
	}
	CHECK(aud.pcm && peak > 14000 && peak <= 16100 && blk[0] == 0);	// level 100: about half scale, faded in
	// A 1 kHz tone at 8 kHz: 8 samples per period -> sign changes every 4 samples
	int crossings = 0;
	for (int i = 40; i < 120; i++) {
		if ((blk[i] < 0) != (blk[i + 1] < 0)) {
			crossings++;
		}
	}
	CHECK(crossings >= 18 && crossings <= 22);
	beep_audio_block(mic, blk, NULL);	// samples 160..199, then silence
	CHECK(blk[100] == 0 && blk[159] == 0 && aud.pcm);
	for (int i = 0; i < 3; i++) {
		beep_audio_block(mic, blk, NULL);
		beep_service(false, 0);
		CHECK(aud.pcm && aud.streaming && !beep_busy() && blk[0] == 0);	// held: the queued tail plays out
	}
	beep_audio_block(mic, blk, NULL);
	CHECK(!aud.pcm);
	beep_service(false, 0);
	CHECK(!aud.streaming && aud.stops == 1);

	// The stream's clock stops after one block (a codec that goes quiet): the beep gives the stream and the speaker
	// route up after STALL_POLLS polls instead of holding the PCM route on until a reboot
	beep_play(BEEP_KEY, 100, false);
	CHECK(aud.starts == 2 && aud.streaming);
	beep_audio_block(mic, blk, NULL);
	CHECK(aud.pcm && beep_busy());
	beep_service(false, 0);			// sees the block
	for (int i = 0; i < 7; i++) {
		beep_service(false, 0);
	}
	CHECK(aud.streaming && aud.pcm);	// 7 polls (175 ms) without a block: still waiting
	beep_service(false, 0);
	CHECK(!aud.streaming && !aud.pcm && !beep_busy() && aud.stops == 2);
	beep_stats_t bs;
	beep_get_stats(&bs);
	CHECK(bs.stalls == 1);
	// A healthy stream is never given up: a block between polls resets the count. The beep after a give-up still
	// gets its silent lead-in block (the stall left the lead counter at its end)
	beep_play(BEEP_ERROR, 100, false);
	beep_audio_block(mic, blk, NULL);
	bool lead_silent = true;
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		lead_silent &= blk[i] == 0;
	}
	CHECK(lead_silent && aud.pcm && beep_busy());
	beep_service(false, 0);
	for (int i = 0; i < 12; i++) {
		beep_audio_block(mic, blk, NULL);
		beep_service(false, 0);
	}
	beep_get_stats(&bs);
	CHECK(bs.stalls == 1);
	while (aud.streaming) {
		beep_audio_block(mic, blk, NULL);
		beep_service(false, 0);
	}
	CHECK(!aud.pcm && aud.stops == 3);

	// A start that fails after one block already played part of the beep: stopped, route back, not busy
	a_start_fails = true;
	beep_play(BEEP_KEY, 100, false);
	a_start_fails = false;
	CHECK(aud.starts == 4 && aud.stops == 4 && !aud.pcm && !beep_busy());

	// Shared (the voice stream runs): no stream started; beep_mix adds into the block
	beep_play(BEEP_TX_PERMIT, 50, true);
	CHECK(aud.starts == 4);	// no stream of its own
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		blk[i] = 1000;
	}
	// The speaker isn't routed for a beep yet: one silent lead-in block first (a board may drop what is queued as the
	// route turns on: the tone's start was cut on an NXDN channel)
	CHECK(beep_mix(blk) && blk[20] == 1000 && !beep_mic_echo());
	// Then the pattern: 40 ms of silence first (two blocks: still the beep's), then the notes: 200 ms = 1600
	// samples = 10 blocks; the eleventh is quiet
	CHECK(beep_mix(blk) && blk[0] == 1000 && blk[20] == 1000 && blk[159] == 1000);
	CHECK(beep_mix(blk) && blk[20] == 1000);
	CHECK(beep_mix(blk));
	CHECK(blk[0] == 1000 && blk[20] != 1000);
	// The notes' last 7 blocks; the next is quiet, the speaker held routed BEEP_ROUTE_HOLD_BLOCKS more (a board's
	// route off drops the tail still queued: a key beep was never heard on an NXDN channel)
	for (int i = 0; i < 7; i++) {
		CHECK(beep_mix(blk));
	}
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		blk[i] = 1000;
	}
	// The mic hears it: from the block after the first until BEEP_ECHO_BLOCKS after the last tone (the eleventh was the
	// first of them)
	for (int i = 0; i < BEEP_ROUTE_HOLD_BLOCKS; i++) {
		CHECK(beep_mix(blk) && blk[42] == 1000);
		CHECK(beep_mic_echo() == (i + 1 < BEEP_ECHO_BLOCKS));
	}
	CHECK(!beep_mix(blk));
	CHECK(!beep_mic_echo());
	// The call end: one lead-in block, then 100+50 ms = 1200 samples, so the ninth block is half the second note (and
	// its fade); then the speaker held routed BEEP_ROUTE_HOLD_BLOCKS more, which the mic's echo doesn't outlast
	beep_play(BEEP_CALL_END, 50, true);
	for (int i = 0; i < 9 + BEEP_ROUTE_HOLD_BLOCKS; i++) {
		CHECK(beep_mix(blk));
	}
	CHECK(!beep_mix(blk));
	CHECK(!beep_mic_echo());
	// Saturation
	beep_play(BEEP_ERROR, 100, true);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		blk[i] = 30000;
	}
	beep_mix(blk);
	beep_mix(blk);
	bool clipped = false;
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		clipped |= blk[i] == 32767;
	}
	CHECK(clipped);
	// No audio: counted as dropped
	beep_init(NULL);
	beep_play(BEEP_KEY, 50, false);
	beep_stats_t st;
	beep_get_stats(&st);
	CHECK(st.no_stream == 2 && st.played == 6);	// the call end check above is the sixth
	beep_init(&fake_audio);

	// A beep inside the hold: no second lead-in, the tone starts in the first block
	beep_play(BEEP_KEY, 100, false);
	beep_audio_block(mic, blk, NULL);	// lead-in
	beep_audio_block(mic, blk, NULL);
	beep_audio_block(mic, blk, NULL);	// the tone ends
	beep_audio_block(mic, blk, NULL);	// held
	beep_play(BEEP_KEY, 100, false);	// held, not idle long enough to stop
	CHECK(aud.pcm);
	beep_audio_block(mic, blk, NULL);
	CHECK(blk[0] == 0 && blk[42] != 0);
	for (int i = 0; i < 8; i++) {
		beep_audio_block(mic, blk, NULL);
		beep_service(false, 0);
	}
	CHECK(!aud.pcm && !aud.streaming);

	// A board whose amplifier unmutes slowly (speaker_lead_ms 50): three silent blocks with the speaker routed, then
	// the whole tone
	static const hal_audio_t slow_amp = { .start = a_start, .stop = a_stop, .speaker_pcm = a_pcm, .speaker_lead_ms = 50 };
	beep_init(&slow_amp);
	beep_play(BEEP_KEY, 100, false);
	for (int b = 0; b < 3; b++) {
		beep_audio_block(mic, blk, NULL);
		bool silent = true;
		for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
			silent &= blk[i] == 0;
		}
		CHECK(silent && aud.pcm && beep_busy());
	}
	beep_audio_block(mic, blk, NULL);
	CHECK(blk[0] == 0 && blk[42] != 0);	// the tone from the block's start, faded in
	for (int i = 0; i < 10; i++) {
		beep_audio_block(mic, blk, NULL);
		beep_service(false, 0);
	}
	CHECK(!aud.pcm && !aud.streaming);
	// The voice stream takes a beep over during its hold (DMR transmit right after a beep): the next beep on the
	// beep stream still gets the whole lead-in, not the count the last one left
	beep_play(BEEP_KEY, 100, false);
	for (int b = 0; b < 4; b++) {
		beep_audio_block(mic, blk, NULL);
	}
	a_stop();
	for (int b = 0; b < 8; b++) {	// the voice stream runs on past the hold
		beep_mix(blk);
	}
	CHECK(!beep_busy());
	beep_play(BEEP_KEY, 100, false);
	for (int b = 0; b < 3; b++) {
		beep_audio_block(mic, blk, NULL);
		bool silent = true;
		for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
			silent &= blk[i] == 0;
		}
		CHECK(silent && aud.pcm);
	}
	beep_audio_block(mic, blk, NULL);
	CHECK(blk[42] != 0);
	for (int i = 0; i < 10; i++) {
		beep_audio_block(mic, blk, NULL);
		beep_service(false, 0);
	}
	CHECK(!aud.pcm && !aud.streaming);

	// The amplifier hang (speaker_warm, 2 s): a key at 1000 ms powers it, a beep at once still takes the full lead
	// (the amplifier only just came up), one after the lead takes one block, and the hang ends 2 s after the last event
	warm_calls = 0;
	warm_state = false;
	static const hal_audio_t hang_amp = { .start = a_start, .stop = a_stop, .speaker_pcm = a_pcm, .speaker_lead_ms = 50,
					      .speaker_warm = a_warm, .speaker_hang_s = 2 };
	beep_init(&hang_amp);
	CHECK(beep_has_hang() && !beep_tone_route());
	beep_service(false, 1000);
	CHECK(!beep_warm_on() && !warm_state);
	beep_warm(1000);
	CHECK(beep_warm_on() && warm_state && warm_calls == 1);
	beep_warm(1010);	// again: held, not powered twice
	CHECK(warm_calls == 1);
	beep_reset_stats();
	beep_play(BEEP_KEY, 100, false);
	for (int i = 0; i < 12; i++) {
		beep_audio_block(mic, blk, NULL);
		beep_service(false, 1010);
	}
	beep_stats_t ws;
	beep_get_stats(&ws);
	CHECK(ws.leads == 3);
	beep_service(false, 1100);	// 100 ms warm: past the 50 ms lead
	beep_play(BEEP_KEY, 100, false);
	beep_audio_block(mic, blk, NULL);
	beep_audio_block(mic, blk, NULL);
	beep_get_stats(&ws);
	CHECK(ws.leads == 4 && blk[42] != 0);	// one silent block, then the tone
	for (int i = 0; i < 10; i++) {
		beep_audio_block(mic, blk, NULL);
		beep_service(false, 1200);
	}
	CHECK(beep_warm_on());		// the beep at 1100 holds it until 3100
	beep_service(false, 3099);
	CHECK(beep_warm_on() && warm_state);
	beep_service(false, 3100);
	CHECK(!beep_warm_on() && !warm_state && warm_calls == 2);
	// Shared (a DMR call left the voice stream running) with the amplifier cold: the same lead-in, mixed in as silence
	// with the speaker routed, then the tone; warm past the lead, one block of lead-in (the route turns on), and none
	// for a beep inside the route's hold
	beep_reset_stats();
	beep_play(BEEP_KEY, 100, true);		// powers the amplifier at 3100: the full lead
	for (int b = 0; b < 4; b++) {
		for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
			blk[i] = 1000;
		}
		bool sounds = beep_mix(blk);
		CHECK(sounds && beep_busy() && (b < 3 ? blk[42] == 1000 : blk[42] != 1000));
	}
	while (beep_mix(blk)) {
	}
	beep_get_stats(&ws);
	CHECK(!beep_busy() && ws.leads == 3);
	beep_service(true, 3200);		// 100 ms warm
	beep_play(BEEP_KEY, 100, true);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		blk[i] = 1000;
	}
	CHECK(beep_mix(blk) && blk[42] == 1000);
	CHECK(beep_mix(blk) && blk[42] != 1000);
	beep_play(BEEP_KEY, 100, true);			// within the hold: the tone at once
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		blk[i] = 1000;
	}
	CHECK(beep_mix(blk) && blk[42] != 1000);
	while (beep_mix(blk)) {
	}
	beep_get_stats(&ws);
	CHECK(ws.leads == 4);
	beep_service(true, 5200);
	CHECK(!beep_warm_on() && !warm_state);
	// A board without the hook or with no hang: never warm
	beep_init(&fake_audio);
	CHECK(!beep_has_hang());
	beep_warm(4000);
	CHECK(!beep_warm_on());
}

// ---- through the radio core ----

// The vibration pattern player alone, with a recording motor and without one
static void test_vibe_module(void)
{
	vibe_reset();
	memset(&hw, 0, sizeof(hw));
	const vibe_pulse_t *p;
	CHECK(vibe_pattern(VIBE_NONE, &p) == 0 && p == NULL && vibe_pattern(VIBE_COUNT, &p) == 0);
	for (int v = VIBE_MESSAGE; v < VIBE_COUNT; v++) {
		uint8_t n = vibe_pattern((vibe_t)v, &p);
		CHECK(n >= 1 && n <= VIBE_PULSES_MAX && p[0].on_ms >= 100 && p[n - 1].off_ms == 0);
	}
	CHECK(vibe_pattern(VIBE_CALL, &p) == 1 && p[0].on_ms == 500);

	// Nothing asked: the motor stays still
	vibe_service(0, p_vibrate);
	CHECK(hw.vibes == 0 && !vibe_busy());
	vibe_play(VIBE_NONE);
	vibe_play(VIBE_COUNT);
	vibe_service(0, p_vibrate);
	CHECK(hw.vibes == 0 && !vibe_busy() && vibe_played() == 0);

	// A message: two 150 ms pulses, the second 300 ms after the first started
	vibe_play(VIBE_MESSAGE);
	CHECK(vibe_busy());
	vibe_service(1000, p_vibrate);
	CHECK(hw.vibes == 1 && hw.vibe_ms[0] == 150 && vibe_busy() && vibe_played() == 1);
	vibe_service(1275, p_vibrate);
	CHECK(hw.vibes == 1);
	vibe_service(1300, p_vibrate);
	CHECK(hw.vibes == 2 && hw.vibe_ms[1] == 150 && !vibe_busy());
	vibe_service(2000, p_vibrate);
	CHECK(hw.vibes == 2 && vibe_played() == 1);

	// A new alert replaces the one still running, from its first pulse
	vibe_play(VIBE_EMERGENCY);
	vibe_service(3000, p_vibrate);
	CHECK(hw.vibes == 3 && hw.vibe_ms[2] == 400 && vibe_busy());
	vibe_play(VIBE_CALL);
	vibe_service(3100, p_vibrate);
	CHECK(hw.vibes == 4 && hw.vibe_ms[3] == 500 && !vibe_busy() && vibe_played() == 3);

	// The clock wrapping around between pulses
	vibe_play(VIBE_MESSAGE);
	vibe_service(0xFFFFFF00u, p_vibrate);
	vibe_service(0x00000010u, p_vibrate);
	CHECK(hw.vibes == 5 && vibe_busy());
	vibe_service(0x0000002Cu, p_vibrate);
	CHECK(hw.vibes == 6 && !vibe_busy());

	// No motor on this radio: the pattern is dropped, nothing counted
	vibe_play(VIBE_EMERGENCY);
	vibe_service(5000, NULL);
	CHECK(!vibe_busy() && vibe_played() == 4);
	vibe_reset();
	CHECK(vibe_played() == 0);
}

// Through the radio core: RREQ_VIBRATE plays on board.power->vibrate from the poll, and isn't user activity
static void test_vibrate(void)
{
	start();
	vibe_reset();
	run(1000);
	uint32_t act = sm.activity_ms;
	uint32_t t0 = now;
	req(RREQ_VIBRATE, VIBE_EMERGENCY);
	CHECK(sm.activity_ms == act);
	run(3000);
	CHECK(hw.vibes == 4 && vibe_played() == 1 && !vibe_busy());
	for (int i = 0; i < 4 && i < hw.vibes; i++) {
		CHECK(hw.vibe_ms[i] == 400);
		// The first pulse at the next poll, the rest 600 ms apart (within one poll)
		uint32_t want = t0 + (uint32_t)i * 600u;
		CHECK(hw.vibe_at[i] >= want && hw.vibe_at[i] <= want + 2u * RADIO_POLL_MS);
	}
	req(RREQ_VIBRATE, 99);		// out of range: nothing
	req(RREQ_VIBRATE, VIBE_MESSAGE);
	run(500);
	CHECK(hw.vibes == 6 && hw.vibe_ms[5] == 150);
}

static void test_zone_scan(void)
{
	start();
	CHECK(sm.view.zone_pos == 0 && sm.view.scan == SCAN_OFF);
	// Nothing heard: every usable channel in turn, skipping the scan-skip one and the empty slot
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.view.scan == SCAN_ZONE && sm.view.zone_pos == 1);
	req(RREQ_SCAN, RSCAN_LAST_HEARD);
	CHECK(sm.view.scan == SCAN_ZONE && sm.view.zone_pos == 1 && sm.view.scan_heard.number == 0);
	uint16_t seen[12];
	int n = 0;
	seen[n++] = sm.view.zone_pos;
	for (int i = 0; i < 400 && n < 12; i++) {
		run(25);
		if (sm.view.zone_pos != seen[n - 1]) {
			seen[n++] = sm.view.zone_pos;
		}
	}
	CHECK(n == 12);
	CHECK(seen[0] == 1 && seen[1] == 4 && seen[2] == 5 && seen[3] == 6 && seen[4] == 0 && seen[5] == 1);
	CHECK(sm.scan.steps >= 11);

	// A signal on "Other": the scan holds there with the squelch open
	signal_on(0, 145500000, 30, no_tone);
	for (int i = 0; i < 200 && !(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(25);
	}
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.state == RS_RX && hw.audio);
	CHECK(sm.view.scan_heard.number == sm.view.channel_number && sm.view.scan_heard.pos == 4 &&
	      strcmp(sm.view.scan_heard.channel, "Other") == 0 && sm.view.scan_heard.caller_id == 0 &&
	      sm.view.scan_heard.caller[0] == '\0');
	run(10000);
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD);	// carrier mode: stays while it lasts
	// The signal ends: the resume delay, then on
	hw.sig[0].hz = 0;
	run(RADIO_SCAN_DELAY_MS - 500);
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_RESUME);
	run(700);
	CHECK(sm.view.zone_pos != 4);
	CHECK(sm.view.scan_heard.pos == 4 && strcmp(sm.view.scan_heard.channel, "Other") == 0);

	// Nuisance delete: back on Other, delete it, it is never visited again
	hw.sig[0].hz = 145500000;
	for (int i = 0; i < 200 && sm.view.scan_phase != SCAN_PH_HOLD; i++) {
		run(25);
	}
	CHECK(sm.view.zone_pos == 4);
	req(RREQ_SCAN, RSCAN_NUISANCE);
	CHECK(sm.view.zone_pos == 5 && sm.view.scan_skipped == 1 && sm.view.scan_phase == SCAN_PH_LISTEN);
	bool visited = false;
	for (int i = 0; i < 200; i++) {
		run(25);
		visited |= sm.view.zone_pos == 4;
	}
	CHECK(!visited);
	hw.sig[0].hz = 0;

	// Monitor pauses the stepping
	// (on an FM stop: on DMR the key toggles digital monitor instead)
	for (int i = 0; i < 200 && sm.view.ch.mode != RADIO_MODE_FM; i++) {
		run(5);
	}
	req(RREQ_MONITOR, 1);
	uint16_t at = sm.view.zone_pos;
	run(2000);
	CHECK(sm.view.zone_pos == at && sm.view.scan_phase == SCAN_PH_PAUSED);
	req(RREQ_MONITOR, 0);
	run(500);
	CHECK(sm.view.zone_pos != at);

	// Cancel: back to where it started (Home); the nuisance list is gone with the scan
	req(RREQ_SCAN, RSCAN_CANCEL);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_pos == 0 && sm.view.scan_skipped == 0);
	// Stop: stays where it is
	req(RREQ_SCAN, RSCAN_ZONE);
	run(400);
	for (int i = 0; i < 200 && sm.view.zone_pos == 0; i++) {
		run(5);
	}
	at = sm.view.zone_pos;
	req(RREQ_SCAN, RSCAN_STOP);
	run(1000);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_pos == at && at != 0);
	// Toggle starts and stops
	req(RREQ_SCAN, RSCAN_TOGGLE);
	CHECK(sm.view.scan == SCAN_ZONE);
	req(RREQ_SCAN, RSCAN_TOGGLE);
	CHECK(sm.view.scan == SCAN_OFF);
	// A channel change by the user stops it
	req(RREQ_SCAN, RSCAN_ZONE);
	req(RREQ_CH_STEP, 1);
	CHECK(sm.view.scan == SCAN_OFF);
}

static void set_resume_time5(radio_settings_t *s) { s->scan_resume = SCAN_RESUME_TIME; s->scan_hold_s = 5; }

// A zone's priority channel (zone_t.priority, set on the radio or in the editor): the scan visits it first and after
// every 2 others whatever the Priority setting, and looks at it every 2 s while another channel holds. A quiet look
// comes back within about 50 ms, a call there holds it, and Cancel still goes back to the start
static void test_zone_priority_watch(void)
{
	start();
	zone.priority = sm.zone.priority = 2;	// "Tone", position 1; the scan starts on Home (0)
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.scan.watch && sm.scan.priority_pos == 1 && sm.view.zone_pos == 1);
	uint16_t seen[8];
	int n = 0;
	seen[n++] = sm.view.zone_pos;
	for (int i = 0; i < 400 && n < 8; i++) {
		run(5);
		if (sm.view.zone_pos != seen[n - 1]) {
			seen[n++] = sm.view.zone_pos;
		}
	}
	// 1 4 5 | 1 6 0 | 1 4: the priority channel, then two others (the sweep leaves it out)
	CHECK(n == 8 && seen[1] == 4 && seen[2] == 5 && seen[3] == 1 && seen[4] == 6 && seen[5] == 0 && seen[6] == 1);

	// Held on "Other": a look at "Tone" every 2 s, away from the call for at most 60 ms each time
	signal_on(0, 145500000, 30, no_tone);
	for (int i = 0; i < 400 && !(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(5);
	}
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD);
	uint32_t peeks0 = sm.scan.peeks, away = 0, longest = 0;
	for (int i = 0; i < 1300; i++) {	// 6.5 s
		run(5);
		away = sm.view.zone_pos == 4 ? 0 : away + 5;
		longest = away > longest ? away : longest;
	}
	CHECK(sm.scan.peeks - peeks0 == 3 && longest > 0 && longest <= 60);
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.state == RS_RX);
	CHECK(sm.view.scan_heard.pos == 4 && sm.view.scan_heard.number == sm.view.channel_number);

	// A call on the priority channel: the next look finds it and holds there
	signal_on(1, 146940000, 30, (subtone_t){ TONE_CTCSS, 1000 });
	for (int i = 0; i < 600 && sm.view.zone_pos != 1; i++) {
		run(5);
	}
	run(500);
	CHECK(sm.view.zone_pos == 1 && sm.view.scan_phase == SCAN_PH_HOLD && sm.scan.peek_from == SCAN_NO_PEEK);
	CHECK(sm.view.scan_heard.pos == 1 && sm.view.scan_heard.number == sm.view.channel_number);
	uint32_t peeks1 = sm.scan.peeks;
	run(5000);
	CHECK(sm.view.zone_pos == 1 && sm.scan.peeks == peeks1);	// no look away from the priority channel
	// It ends: the resume delay there, then the sweep on (Other still on air holds again)
	hw.sig[1].hz = 0;
	run(RADIO_SCAN_DELAY_MS - 500);
	CHECK(sm.view.zone_pos == 1 && sm.view.scan_phase == SCAN_PH_RESUME);
	for (int i = 0; i < 400 && sm.view.zone_pos != 4; i++) {
		run(5);
	}
	CHECK(sm.view.zone_pos == 4);
	// Cancel: back to where the scan started, not the priority channel
	req(RREQ_SCAN, RSCAN_CANCEL);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_pos == 0);

	// The user's resume setting stays: with a 5 s hold the looks don't restart it
	settings(set_resume_time5);
	req(RREQ_SCAN, RSCAN_ZONE);
	for (int i = 0; i < 400 && !(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(5);
	}
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD);
	uint32_t t = 0;
	peeks0 = sm.scan.peeks;
	for (; t < 8000 && (sm.view.zone_pos == 4 || sm.scan.peek_from != SCAN_NO_PEEK); t += 5) {
		run(5);
	}
	CHECK(sm.scan.peeks - peeks0 == 2 && t >= 4900 && t <= 5100);
	req(RREQ_SCAN, RSCAN_CANCEL);
	hw.sig[0].hz = 0;

	// Started on the priority channel: the others first, and the scan doesn't end there
	req(RREQ_CH_STEP, 1);
	CHECK(sm.view.zone_pos == 1);
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.view.scan == SCAN_ZONE && sm.scan.watch && sm.view.zone_pos == 4);
	req(RREQ_SCAN, RSCAN_CANCEL);

	// A priority channel the scan can't stop on (scan skip): no watch, the scan as without one
	zone.priority = sm.zone.priority = 3;
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.view.scan == SCAN_ZONE && !sm.scan.watch && !sm.scan.cfg.priority);
	req(RREQ_SCAN, RSCAN_CANCEL);
	zone.priority = sm.zone.priority = 0;
}

static uint16_t scan_delay_set;
static void set_scan_delay(radio_settings_t *s) { s->scan_delay_ms = scan_delay_set; }

// The carrier is present on arrival. Its ADC bias must not consume the scan's window for a valid RX tone.
static void test_scan_software_ctcss(void)
{
	start();
	hw.soft_ctcss = true;
	subaudio_rx_init(&hw.tone_detector, SOFT_TONE_RATE, 8.0f * 8);
	chans[2].rx_tone = (subtone_t){ TONE_CTCSS, 1514 };
	signal_on(0, 146940000, 30, chans[2].rx_tone);
	req(RREQ_ZONE_POS, 1);
	run(1000);
	CHECK(sm.view.state == RS_RX && sm.view.tone_ok && hw.audio);

	req(RREQ_ZONE_POS, 0);
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.view.zone_pos == 1);
	run(RADIO_SCAN_DWELL_MS + RADIO_SCAN_FM_PROBE_MS);
	CHECK(sm.view.zone_pos == 1 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.tone_ok && hw.audio);

	// A radio can take longer than the dwell and FM probe to decode a tone after a retune: every radio gets
	// RADIO_SCAN_CTCSS_MIN_MS from the retune (no board value needed). The carrier is already present while the tone
	// path settles, and the longer window should still end early if the carrier goes away.
	req(RREQ_SCAN, RSCAN_CANCEL);
	CHECK(RADIO_SCAN_CTCSS_MIN_MS == 700 && fake_radio.scan_ctcss_min_ms == 0);
	signal_on(0, 146940000, 30, no_tone);
	req(RREQ_SCAN, RSCAN_ZONE);
	run(350);
	CHECK(sm.view.zone_pos == 1 && sm.view.scan_phase == SCAN_PH_PROBE && !hw.audio);
	hw.sig[0].tone = chans[2].rx_tone;
	run(350);
	CHECK(sm.view.zone_pos == 1 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.tone_ok && hw.audio);

	req(RREQ_SCAN, RSCAN_CANCEL);
	hw.sig[0].tone = (subtone_t){ TONE_CTCSS, 1000 };
	req(RREQ_SCAN, RSCAN_ZONE);
	run(600);
	CHECK(sm.view.zone_pos == 1 && sm.view.scan_phase == SCAN_PH_PROBE && !hw.audio);
	run(150);
	CHECK(sm.view.zone_pos != 1);

	req(RREQ_SCAN, RSCAN_CANCEL);
	req(RREQ_SCAN, RSCAN_ZONE);
	run(210);
	hw.sig[0].hz = 0;
	run(100);
	CHECK(sm.view.zone_pos != 1);

	// A board asking for more than the core's minimum gets it; one asking for less keeps the core's
	req(RREQ_SCAN, RSCAN_CANCEL);
	hal_radio_t soft_radio = fake_radio;
	soft_radio.scan_ctcss_min_ms = 900;
	board.radio = &soft_radio;
	signal_on(0, 146940000, 30, (subtone_t){ TONE_CTCSS, 1000 });
	req(RREQ_SCAN, RSCAN_ZONE);
	run(850);
	CHECK(sm.view.zone_pos == 1 && sm.view.scan_phase == SCAN_PH_PROBE);
	run(150);
	CHECK(sm.view.zone_pos != 1);
	req(RREQ_SCAN, RSCAN_CANCEL);
	soft_radio.scan_ctcss_min_ms = 300;
	req(RREQ_SCAN, RSCAN_ZONE);
	run(600);
	CHECK(sm.view.zone_pos == 1 && sm.view.scan_phase == SCAN_PH_PROBE);
	board.radio = &fake_radio;
}

// The scan delay (Settings > Talk & listen > Scan delay; radio-features.md 1): RADIO_SCAN_DELAY_MS by default, a change
// in force at once (in a scan already running too), stored with the radio core's settings and read back at start-up
static void test_scan_delay(void)
{
	start();
	CHECK(sm.set.scan_delay_ms == RADIO_SCAN_DELAY_MS && RADIO_SCAN_DELAY_MS == 5000);
	settings_t st;
	settings_read(&st);
	CHECK(st.rs_stored != 1);	// a new radio: nothing stored, the default applies
	// A signal on "Other" holds the scan; the delay goes to 1 s meanwhile: the wait after the signal is the new one
	req(RREQ_SCAN, RSCAN_ZONE);
	signal_on(0, 145500000, 30, no_tone);
	for (int i = 0; i < 200 && !(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(25);
	}
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD);
	scan_delay_set = 1000;
	settings(set_scan_delay);
	CHECK(sm.set.scan_delay_ms == 1000 && sm.scan.cfg.delay_ms == 1000);
	hw.sig[0].hz = 0;
	run(600);
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_RESUME);
	run(700);
	CHECK(sm.view.zone_pos != 4 && sm.view.scan == SCAN_ZONE);
	// 15 s, the longest choice: still waiting after 10 s
	scan_delay_set = 15000;
	settings(set_scan_delay);
	hw.sig[0].hz = 145500000;
	for (int i = 0; i < 400 && !(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(25);
	}
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD);
	hw.sig[0].hz = 0;
	run(10000);
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_RESUME);
	run(5500);
	CHECK(sm.view.zone_pos != 4);
	req(RREQ_SCAN, RSCAN_STOP);
	// Stored, and read back at start-up
	settings_read(&st);
	CHECK(st.rs_stored == 1 && st.rs_scan_delay_ms == 15000);
	radio_sm_init(&sm, now);
	CHECK(sm.set.scan_delay_ms == 15000);
	// A record that already holds the radio core's settings keeps its delay (an update from 2 s keeps 2 s); one
	// that never held them gets the default
	settings_t *w = settings_begin();
	w->rs_scan_delay_ms = 2000;
	settings_end(now);
	radio_sm_init(&sm, now);
	CHECK(sm.set.scan_delay_ms == 2000);
	w = settings_begin();
	w->rs_stored = 0;
	settings_end(now);
	radio_sm_init(&sm, now);
	CHECK(sm.set.scan_delay_ms == RADIO_SCAN_DELAY_MS);
}

static uint8_t scan_resume_set, scan_hold_set;
static void set_scan_resume_hold(radio_settings_t *s)
{
	s->scan_resume = scan_resume_set;
	s->scan_hold_s = scan_hold_set;
}

// Scan resume and Scan hold (Settings > Talk & listen; radio-features.md 1): carrier and 5 s by default; time mode moves
// on after the hold while the signal lasts; stop ends the scan on a signal; a change reaches a scan already running;
// both are stored with the radio core's settings and read back at start-up
static void test_scan_resume_hold(void)
{
	start();
	CHECK(sm.set.scan_resume == SCAN_RESUME_CARRIER && sm.set.scan_hold_s == RADIO_SCAN_HOLD_S &&
	      RADIO_SCAN_HOLD_S == 5);
	// Carrier: a signal on "Other" holds the scan for as long as it lasts, past the 5 s hold
	req(RREQ_SCAN, RSCAN_ZONE);
	signal_on(0, 145500000, 30, no_tone);
	for (int i = 0; i < 200 && !(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(25);
	}
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD);
	run(6000);
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD);
	// Time with a 10 s hold, set while holding: the scan running takes it, and 10 s on the signal moves it on
	scan_resume_set = SCAN_RESUME_TIME;
	scan_hold_set = 10;
	settings(set_scan_resume_hold);
	CHECK(sm.scan.cfg.resume == SCAN_RESUME_TIME && sm.scan.cfg.hold_ms == 10000);
	run(3500);
	CHECK(sm.view.zone_pos == 4);
	run(600);
	CHECK(sm.view.zone_pos != 4 && sm.view.scan == SCAN_ZONE);
	// Back on it with a 3 s hold: on after 3 s, though the signal goes on
	scan_hold_set = 3;
	settings(set_scan_resume_hold);
	for (int i = 0; i < 400 && !(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(25);
	}
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD);
	run(2800);
	CHECK(sm.view.zone_pos == 4);
	run(300);
	CHECK(sm.view.zone_pos != 4 && sm.view.scan == SCAN_ZONE && hw.sig[0].hz == 145500000);
	// Stop, set while scanning: the next signal ends the scan there
	scan_resume_set = SCAN_RESUME_STOP;
	settings(set_scan_resume_hold);
	CHECK(sm.scan.cfg.resume == SCAN_RESUME_STOP);
	for (int i = 0; i < 400 && sm.view.scan != SCAN_OFF; i++) {
		run(25);
	}
	CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_pos == 4 && sm.view.state == RS_RX);
	hw.sig[0].hz = 0;
	// Out of range: a hold past the most is clamped (16-bit ms in the engine), an unknown mode is carrier
	scan_resume_set = 7;
	scan_hold_set = 200;
	settings(set_scan_resume_hold);
	CHECK(sm.set.scan_resume == SCAN_RESUME_CARRIER && sm.set.scan_hold_s == RADIO_SCAN_HOLD_MAX_S);
	// Stored, and read back at start-up
	scan_resume_set = SCAN_RESUME_TIME;
	scan_hold_set = 15;
	settings(set_scan_resume_hold);
	settings_t st;
	settings_read(&st);
	CHECK(st.rs_stored == 1 && st.rs_scan_resume == SCAN_RESUME_TIME && st.rs_scan_hold_s == 15);
	radio_sm_init(&sm, now);
	CHECK(sm.set.scan_resume == SCAN_RESUME_TIME && sm.set.scan_hold_s == 15);
	// A record that never held the radio core's settings: the defaults
	settings_t *w = settings_begin();
	w->rs_stored = 0;
	settings_end(now);
	radio_sm_init(&sm, now);
	CHECK(sm.set.scan_resume == SCAN_RESUME_CARRIER && sm.set.scan_hold_s == RADIO_SCAN_HOLD_S);
}

// The scan's dwell is the board's (RADIO_SCAN_DWELL_MS), not the stored setting: a board's measured value reaches a
// radio whose settings were saved before it (radio-features.md 2)
static void test_scan_board_dwell(void)
{
	start();
	sm.set.scan_dwell_ms = 1000;		// a stored value from before the board measured its own
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.view.scan == SCAN_ZONE);
	CHECK(sm.scan.cfg.dwell_ms == RADIO_SCAN_DWELL_MS);
	uint32_t steps = sm.scan.steps;
	run(10 * (RADIO_SCAN_DWELL_MS + 25));	// at the board's dwell: ten stops, where the stored one gives one
	CHECK(sm.scan.steps - steps >= 8);
	CHECK(sm.set.scan_dwell_ms == 1000);	// the setting itself is kept
	req(RREQ_SCAN, RSCAN_CANCEL);
	// Dual watch keeps its own dwell: the board's is for scan stops only
	req(RREQ_ZONE_POS, 0);
	req2(RREQ_SCAN, RSCAN_DUAL, 6);
	CHECK(sm.view.scan == SCAN_DUAL && sm.scan.cfg.dwell_ms == RADIO_DUAL_DWELL_MS);
	req(RREQ_SCAN, RSCAN_STOP);
}

static void test_scan_ptt_and_modes(void)
{
	start();
	// PTT while still searching: back to the start channel, transmit there
	req(RREQ_SCAN, RSCAN_ZONE);
	run(300);
	CHECK(sm.view.zone_pos != 0);
	req(RREQ_PTT, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_pos == 0 && sm.view.state == RS_TX && hw.tx_hz == 146520000);
	req(RREQ_PTT, 0);

	// PTT while held on a signal: talk back on it
	signal_on(0, 145500000, 30, no_tone);
	req(RREQ_SCAN, RSCAN_ZONE);
	for (int i = 0; i < 200 && sm.view.scan_phase != SCAN_PH_HOLD; i++) {
		run(25);
	}
	hw.sig[0].hz = 0;
	run(100);			// the signal ended: resume delay
	CHECK(sm.view.scan_phase == SCAN_PH_RESUME);
	req(RREQ_PTT, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_pos == 4 && hw.tx_hz == 145500000);
	req(RREQ_PTT, 0);

	// Tone channel: a carrier without our tone is probed, then left; with the tone it holds
	req(RREQ_ZONE_POS, 0);
	signal_on(0, 146940000, 30, (subtone_t){ TONE_CTCSS, 1230 });
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.view.zone_pos == 1);
	run(250);
	CHECK(sm.view.zone_pos == 1 && sm.view.scan_phase == SCAN_PH_PROBE);
	run(RADIO_SCAN_CTCSS_MIN_MS - 250 + 25);	// the CTCSS window from the retune, and a poll
	CHECK(sm.view.zone_pos != 1);
	hw.sig[0].tone = (subtone_t){ TONE_CTCSS, 1000 };
	for (int i = 0; i < 400 && !(sm.view.zone_pos == 1 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(25);
	}
	CHECK(sm.view.zone_pos == 1 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.tone_ok);
	req(RREQ_SCAN, RSCAN_STOP);
	hw.sig[0].hz = 0;

	// Time mode: moves on after the hold time while the signal lasts
	settings(set_resume_time);
	signal_on(0, 145500000, 30, no_tone);
	req(RREQ_ZONE_POS, 0);
	req(RREQ_SCAN, RSCAN_ZONE);
	for (int i = 0; i < 200 && sm.view.scan_phase != SCAN_PH_HOLD; i++) {
		run(25);
	}
	CHECK(sm.view.zone_pos == 4);
	run(1900);
	CHECK(sm.view.zone_pos == 4);
	run(200);
	CHECK(sm.view.zone_pos != 4);
	req(RREQ_SCAN, RSCAN_STOP);

	// Stop mode: the scan ends on the first signal
	settings(set_resume_stop);
	req(RREQ_ZONE_POS, 0);
	req(RREQ_SCAN, RSCAN_ZONE);
	for (int i = 0; i < 200 && sm.view.scan != SCAN_OFF; i++) {
		run(25);
	}
	CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_pos == 4 && sm.view.state == RS_RX);
	hw.sig[0].hz = 0;

	// Squelch fully open: an empty channel isn't a signal (stops need a carrier)
	settings(set_resume_carrier);
	req(RREQ_SQUELCH, -9);
	CHECK(sm.view.squelch == 0);
	req(RREQ_ZONE_POS, 0);
	req(RREQ_SCAN, RSCAN_ZONE);
	run(2000);
	CHECK(sm.view.scan == SCAN_ZONE && sm.scan.holds == 0 && sm.scan.steps > 5);
	req(RREQ_SCAN, RSCAN_CANCEL);
	req(RREQ_SQUELCH, 5);

	// Priority: Home between every two others
	settings(set_priority);
	req(RREQ_ZONE_POS, 0);
	req(RREQ_SCAN, RSCAN_ZONE);
	uint16_t seq[7];
	int n = 0;
	seq[n++] = sm.view.zone_pos;
	for (int i = 0; i < 400 && n < 7; i++) {
		run(25);
		if (sm.view.zone_pos != seq[n - 1] || sm.scan.steps != (uint32_t)n) {
			if (sm.scan.steps == (uint32_t)n + 1) {
				seq[n++] = sm.view.zone_pos;
			}
		}
	}
	CHECK(n == 7 && seq[0] == 1 && seq[1] == 4 && seq[2] == 0 && seq[3] == 5 && seq[4] == 6 && seq[5] == 0);
	req(RREQ_SCAN, RSCAN_CANCEL);

	// Dual watch (the debug link's request): Home and Last, nothing else; it starts listening where it is
	req(RREQ_ZONE_POS, 0);
	req2(RREQ_SCAN, RSCAN_DUAL, 6);
	CHECK(sm.view.scan == SCAN_DUAL && sm.view.zone_pos == 0);
	bool other = false;
	int home = 0, last = 0;
	for (int i = 0; i < 120; i++) {
		run(25);
		other |= sm.view.zone_pos != 0 && sm.view.zone_pos != 6;
		home += sm.view.zone_pos == 0;
		last += sm.view.zone_pos == 6;
	}
	CHECK(!other && home > 20 && last > 20);
	req(RREQ_SCAN, RSCAN_STOP);
	// Dual watch with itself, or in the VFO: refused
	req(RREQ_ZONE_POS, 0);
	req2(RREQ_SCAN, RSCAN_DUAL, 0);
	CHECK(sm.view.scan == SCAN_OFF);
}

static void set_resume_time(radio_settings_t *s) { s->scan_resume = SCAN_RESUME_TIME; s->scan_hold_s = 2; }
static void set_resume_stop(radio_settings_t *s) { s->scan_resume = SCAN_RESUME_STOP; }
static void set_resume_carrier(radio_settings_t *s) { s->scan_resume = SCAN_RESUME_CARRIER; s->scan_priority = false; }
static void set_priority(radio_settings_t *s) { s->scan_priority = true; }

static void test_vfo_scan(void)
{
	start();
	req(RREQ_VFO_SET, 146000000);
	CHECK(sm.view.vfo && sm.view.ch.rx_hz == 146000000 && sm.view.vfo_step_hz == 12500);
	req2(RREQ_SCAN_VFO, 146000000, 146100000);
	CHECK(sm.view.scan == SCAN_VFO && sm.view.ch.rx_hz == 146012500);
	signal_on(0, 146050000, 30, no_tone);
	for (int i = 0; i < 200 && sm.view.scan_phase != SCAN_PH_HOLD; i++) {
		run(25);
	}
	CHECK(sm.view.ch.rx_hz == 146050000 && sm.view.state == RS_RX);
	req(RREQ_SCAN, RSCAN_NUISANCE);
	CHECK(sm.view.ch.rx_hz == 146062500);
	// Wraps at the top, never stops on the deleted frequency
	bool wrapped = false, hit = false;
	for (int i = 0; i < 200; i++) {
		run(25);
		wrapped |= sm.view.ch.rx_hz == 146000000;
		hit |= sm.view.ch.rx_hz == 146050000;
		CHECK(sm.view.ch.rx_hz >= 146000000 && sm.view.ch.rx_hz <= 146100000);
	}
	CHECK(wrapped && !hit);
	req(RREQ_SCAN, RSCAN_CANCEL);
	CHECK(sm.view.ch.rx_hz == 146000000 && sm.view.ch.tx_hz == 146000000 && sm.view.scan == SCAN_OFF);
	// The whole band by default; a range across bands or out of band is refused; a zone scan in the VFO is refused
	req(RREQ_SCAN, RSCAN_VFO);
	CHECK(sm.view.scan == SCAN_VFO && sm.scan.lo_hz == 136000000 && sm.scan.hi_hz == 174000000);
	CHECK(sm.scan.cfg.settle_ms == SCAN_SETTLE_MS);	// the zone scan's faster step is not the VFO's
	req(RREQ_SCAN, RSCAN_STOP);
	req2(RREQ_SCAN_VFO, 170000000, 410000000);
	CHECK(sm.view.scan == SCAN_OFF);
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.view.scan == SCAN_OFF);
	req(RREQ_SCAN, RSCAN_TOGGLE);
	CHECK(sm.view.scan == SCAN_VFO);
	req(RREQ_SCAN, RSCAN_STOP);
	hw.sig[0].hz = 0;
}

static void test_vfo_scan_split(void)
{
	const uint32_t rx = 173975000, tx = 174000000, stop = 173987500;
	start();
#if CONFIG_DUAL_WATCH
	req(RREQ_VFO_SET, 446000000);
	req(RREQ_VFO_TX, 445000000);
	req(RREQ_VFO_SWAP, 0);
	CHECK(sm.view.vfo_index == 1);
#endif
	req(RREQ_VFO_SET, rx);
	req(RREQ_VFO_TX, tx);
	req2(RREQ_SCAN_VFO, rx, tx);
	// Carrying the offset to the first stop would exceed the transmit band.
	CHECK(sm.view.scan == SCAN_VFO && sm.view.ch.rx_hz == stop && sm.view.ch.tx_hz == stop);
	req(RREQ_SCAN, RSCAN_CANCEL);
	CHECK(sm.view.scan == SCAN_OFF && hw.rx_hz == rx && sm.view.ch.tx_hz == tx);
	settings_t saved;
	settings_read(&saved);
#if CONFIG_DUAL_WATCH
	CHECK(saved.vfo2_rx_hz == rx && saved.vfo2_tx_hz == tx);
	CHECK(saved.vfo_rx_hz == 446000000 && saved.vfo_tx_hz == 445000000);
#else
	CHECK(saved.vfo_rx_hz == rx && saved.vfo_tx_hz == tx);
#endif

	req(RREQ_VFO_TX, tx);
	req2(RREQ_SCAN_VFO, rx, tx);
	req(RREQ_PTT, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.ch.rx_hz == rx && sm.view.state == RS_TX && hw.tx_hz == tx);
	req(RREQ_PTT, 0);

	// The scan can return to the original RX by itself while the original TX is still lost.
	req(RREQ_VFO_TX, tx);
	req2(RREQ_SCAN_VFO, rx, tx);
	for (int i = 0; i < 40 && sm.view.ch.rx_hz != rx; i++) {
		run(25);
	}
	CHECK(sm.view.scan == SCAN_VFO && sm.view.ch.rx_hz == rx && sm.view.ch.tx_hz == rx);
	int tunes = hw.rx_calls;
	req(RREQ_SCAN, RSCAN_CANCEL);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.ch.rx_hz == rx && sm.view.ch.tx_hz == tx && hw.rx_calls == tunes);

	req(RREQ_VFO_TX, tx);
	req2(RREQ_SCAN_VFO, rx, tx);
	req(RREQ_SCAN, RSCAN_STOP);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.ch.rx_hz == stop && sm.view.ch.tx_hz == stop);
	req(RREQ_VFO_SET, rx);
	req(RREQ_VFO_TX, tx);
	req2(RREQ_SCAN_VFO, rx, tx);
	req(RREQ_VFO_TX, rx);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.ch.rx_hz == stop && sm.view.ch.tx_hz == rx);

	// Held and resume PTT both talk back on the stop. Stop on first signal keeps the stop too.
	for (int i = 0; i < 3; i++) {
		settings(i == 2 ? set_resume_stop : set_resume_carrier);
		req(RREQ_VFO_SET, rx);
		req(RREQ_VFO_TX, tx);
		signal_on(0, stop, 30, no_tone);
		req2(RREQ_SCAN_VFO, rx, tx);
		for (int t = 0; t < 40 && sm.view.scan_phase != SCAN_PH_HOLD && sm.view.scan != SCAN_OFF; t++) {
			run(25);
		}
		CHECK(i == 2 ? sm.view.scan == SCAN_OFF : sm.view.scan_phase == SCAN_PH_HOLD);
		if (i == 1) {
			hw.sig[0].hz = 0;
			run(100);
			CHECK(sm.view.scan_phase == SCAN_PH_RESUME);
		}
		req(RREQ_PTT, 1);
		CHECK(sm.view.scan == SCAN_OFF && sm.view.ch.rx_hz == stop && hw.tx_hz == stop);
		req(RREQ_PTT, 0);
		hw.sig[0].hz = 0;
	}

#if CONFIG_DUAL_WATCH
	req(RREQ_VFO_SET, rx);
	req(RREQ_VFO_TX, tx);
	req2(RREQ_SCAN_VFO, rx, tx);
	req(RREQ_VFO_SWAP, 0);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.vfo_index == 0 && sm.view.ch.rx_hz == 446000000 &&
	      sm.view.ch.tx_hz == 445000000);
	req(RREQ_VFO_SET, rx);
	req(RREQ_VFO_TX, tx);
	req2(RREQ_SCAN_VFO, rx, tx);
	req(RREQ_SCAN, RSCAN_CANCEL);
	CHECK(sm.view.vfo_index == 0 && sm.view.ch.rx_hz == rx && sm.view.ch.tx_hz == tx);
	req(RREQ_VFO_SWAP, 0);
	CHECK(sm.view.vfo_index == 1 && sm.view.ch.rx_hz == stop && sm.view.ch.tx_hz == stop);
#endif

	start();
	req(RREQ_VFO_SET, rx);
	req(RREQ_MODE, RADIO_MODE_DMR);
	req(RREQ_VFO_TX, tx);
	CHECK(sm.view.ch.mode == RADIO_MODE_DMR && sm.view.dmr.rmo);
	req2(RREQ_SCAN_VFO, rx, tx);
	for (int i = 0; i < 80 && sm.view.ch.rx_hz != rx; i++) {
		run(25);
	}
	CHECK(sm.view.scan == SCAN_VFO && sm.view.ch.rx_hz == rx && sm.view.ch.tx_hz == rx && !sm.view.dmr.rmo);
	tunes = hw.rx_calls;
	req(RREQ_SCAN, RSCAN_CANCEL);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.ch.tx_hz == tx && sm.view.dmr.rmo && hw.rx_calls == tunes);
}

// ---- DMR on the simulated modem (as in radioCoreTest.c) ----

static bool lc_private;		// hear_call: a private call to dst rather than a group call
static void mk_lc(uint8_t lc[9], uint32_t dst, uint32_t src)
{
	dmr_lc_t l = { .flco = lc_private ? DMR_FLCO_UNIT_VOICE : DMR_FLCO_GROUP_VOICE, .dst = dst, .src = src };
	dmr_lc_pack(&l, lc);
}

static void burst_lc(const uint8_t lc[9], uint8_t cc, bool terminator)
{
	dmr_burst_t b;
	memset(&b, 0, sizeof(b));
	b.kind = terminator ? DMR_BURST_TERMINATOR_LC : DMR_BURST_VOICE_LC_HEADER;
	b.sync = DMR_SYNC_MS;
	b.cc = cc;
	b.crc_ok = true;
	b.in_step = true;
	b.len = 12;
	dmr_lc_encode_full(lc, terminator ? DMR_RS_MASK_TERMINATOR : DMR_RS_MASK_VOICE_HEADER, b.payload);
	sim_rx(&b);
}

static void burst_voice(uint8_t index, uint8_t cc, const uint8_t *lc)
{
	dmr_burst_t b;
	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_VOICE;
	b.voice_index = index;
	b.sync = index == 0 ? DMR_SYNC_MS : DMR_SYNC_NONE;
	b.cc = cc;
	b.crc_ok = true;
	b.in_step = true;
	b.len = 27;
	for (int f = 0; f < 3; f++) {
		memcpy(&b.payload[f * 9], dmr_ambe_silence, 9);
	}
	if (lc != NULL) {
		b.lc_valid = true;
		memcpy(b.lc, lc, 9);
	}
	sim_rx(&b);
}

static void hear_call(uint32_t dst, uint8_t cc, int superframes, bool end)
{
	uint8_t lc[9];
	mk_lc(lc, dst, 9995555);
	for (int h = 0; h < 3; h++) {
		burst_lc(lc, cc, false);
		run(60);
	}
	for (int sf = 0; sf < superframes; sf++) {
		for (int i = 0; i < 6; i++) {
			burst_voice((uint8_t)i, cc, i == 5 ? lc : NULL);
			run(60);
		}
	}
	if (end) {
		burst_lc(lc, cc, true);
		run(100);
	}
}

// u62: an empty stop costs the dwell from its retune to the next, counted by the mode it came from (the debug link's
// scan.t_same and scan.t_change). The zone mixes FM and DMR channels, so both kinds are seen; a paused stop, or one
// with a signal, is not counted
static void test_scan_stop_times(void)
{
	start();
	req(RREQ_ZONE_POS, 0);
	req(RREQ_SCAN, RSCAN_ZONE);
	run(6000);
	const radio_scan_time_t *same = &sm.view.scan_t[SCAN_T_SAME], *chg = &sm.view.scan_t[SCAN_T_CHANGE];
	printf("# scan stops: same %u avg %u max %u ms; change %u avg %u max %u ms\n", same->n, same->stop_ms,
	       same->stop_max_ms, chg->n, chg->stop_ms, chg->stop_max_ms);
	CHECK(same->n > 0 && chg->n > 0);
	// Early exit: a zone scan's FM stops leave at 25 ms, DMR ones at 50 once the floor has 4 stops (150 before)
	CHECK(same->stop_ms < RADIO_SCAN_DWELL_MS && same->stop_max_ms <= RADIO_SCAN_DWELL_MS);
	CHECK(chg->stop_ms < RADIO_SCAN_DWELL_MS && chg->stop_max_ms <= RADIO_SCAN_DWELL_MS);
	CHECK(sm.view.scan_quiet > 0 && sm.view.scan_quiet <= same->n + chg->n);
	CHECK(same->tune_us == 0 && chg->tune_us == 0);	// the sim's retune takes no time on its clock
	// A new scan starts the count again. A carrier on one channel: that stop is probed, not counted
	req(RREQ_SCAN, RSCAN_STOP);
	req(RREQ_ZONE_POS, 0);
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.view.scan_t[SCAN_T_SAME].n == 0 && sm.view.scan_t[SCAN_T_CHANGE].n == 0);
	signal_on(0, 438500000, 30, no_tone);
	run(6000);
	CHECK(sm.view.scan_t[SCAN_T_SAME].stop_max_ms <= RADIO_SCAN_DWELL_MS &&
	      sm.view.scan_t[SCAN_T_CHANGE].stop_max_ms <= RADIO_SCAN_DWELL_MS);
	req(RREQ_SCAN, RSCAN_STOP);
	hw.sig[0].hz = 0;
}

// How long the zone scan's next stop at pos lasts, from its retune to the next (ms; 0 if it never got there or never left)
static uint32_t stop_ms_at(uint16_t pos)
{
	for (int i = 0; i < 2000 && sm.view.zone_pos != pos; i++) {
		run(5);
	}
	if (sm.view.zone_pos != pos) {
		return 0;
	}
	uint32_t t0 = sm.scan.tuned_ms;
	for (int i = 0; i < 2000 && sm.view.zone_pos == pos; i++) {
		run(5);
	}
	return sm.view.zone_pos != pos ? sm.scan.tuned_ms - t0 : 0;
}

// Early exit (radio-features.md 2, early exit): a clearly empty stop leaves before the dwell, any carrier the usual
// tests hear keeps its full listen and probe
static void test_scan_early_exit(void)
{
	start();
	req(RREQ_ZONE_POS, 0);
	req(RREQ_SCAN, RSCAN_ZONE);
	// A zone scan: FM leaves after one quiet poll past its 25 ms settle. DMR: the full dwell until 4 stops have a floor,
	// then the extra reading on the modem tick and two quiet polls (50 ms)
	CHECK(stop_ms_at(4) == RADIO_SCAN_ZONE_SETTLE_MS);
	CHECK(stop_ms_at(5) == RADIO_SCAN_DWELL_MS);
	run(4000);
	CHECK(scan_floor_stops(&sm.scan) >= SCAN_QUIET_FLOOR_STOPS);
	CHECK(stop_ms_at(5) == 50);
	uint16_t quiet = sm.view.scan_quiet;
	CHECK(quiet > 0);

	// FM: a weak carrier, its noise under the open line + 6 dB, keeps the full dwell; one above the line holds
	uint8_t line = radio_squelch_open_below(sm.view.squelch != 0 ? sm.view.squelch : RADIO_SQUELCH_DEFAULT);
	signal_on(0, 145500000, (uint8_t)(line + RADIO_SCAN_QUIET_NOISE_DB - 1), no_tone);
	CHECK(stop_ms_at(4) == RADIO_SCAN_DWELL_MS);
	hw.sig[0].noise = (uint8_t)(line + RADIO_SCAN_QUIET_NOISE_DB);
	CHECK(stop_ms_at(4) == RADIO_SCAN_ZONE_SETTLE_MS);
	// The same reading while the chip's own carrier test is still deciding (a BK4819's squelch lags the retune): the
	// full dwell, so the verdict can come in. It left after 25 ms and the scan passed every carrier
	hw.sig[0].pending = true;
	CHECK(stop_ms_at(4) == RADIO_SCAN_DWELL_MS);
	hw.sig[0].pending = false;
	hw.sig[0].noise = (uint8_t)(line - 1);
	for (int i = 0; i < 2000 && !(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(5);
	}
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD);
	hw.sig[0].hz = 0;
	for (int i = 0; i < 2000 && sm.view.zone_pos == 4; i++) {
		run(5);
	}

	// DMR whose noise reading doesn't follow the signal (gotchas 17.3): a carrier 1 dB over the floor + 6 dB, under
	// the strength test's line, keeps the full dwell
	signal_on(0, 438500000, 120, no_tone);
	hw.sig[0].dbm = (int16_t)(-125 + RADIO_SCAN_QUIET_FLOOR_DB + 1);
	CHECK(stop_ms_at(5) == RADIO_SCAN_DWELL_MS);
	// ... at the floor + 6 dB: clearly empty
	hw.sig[0].dbm = (int16_t)(-125 + RADIO_SCAN_QUIET_FLOOR_DB);
	CHECK(stop_ms_at(5) == 50);
	// A carrier the strength test hears, there from the retune: the full dwell, then the probe
	hw.sig[0].dbm = -95;
	CHECK(stop_ms_at(5) == RADIO_SCAN_DWELL_MS + RADIO_SCAN_DMR_PROBE_MS);
	// Direct mode: bursts 30 ms in every 60 and nothing between them: still heard and probed
	// Several visits, so the bursts fall at other offsets from the retune: the extra reading and the polls at 25
	// and 50 ms leave no 30 ms gap, so each one is heard
	hw.sig[0].tdma = true;
	for (int v = 0; v < 6; v++) {
		CHECK(stop_ms_at(5) == RADIO_SCAN_DWELL_MS + RADIO_SCAN_DMR_PROBE_MS);
	}
	hw.sig[0].tdma = false;
	// Something heard by the extra reading only (gone by the first poll): the stop takes the third poll, 75 ms
	hw.sig[0].dbm = (int16_t)(-125 + RADIO_SCAN_QUIET_FLOOR_DB + 1);
	for (int i = 0; i < 2000 && sm.view.zone_pos != 5; i++) {
		run(5);
	}
	{
		uint32_t t5 = sm.scan.tuned_ms;
		while (now - t5 < RADIO_SCAN_ZONE_EARLY_MAX_MS) {
			run(5);
		}
		CHECK(sm.scan.early == -1);
		hw.sig[0].hz = 0;
		for (int i = 0; i < 2000 && sm.view.zone_pos == 5; i++) {
			run(5);
		}
		CHECK(sm.scan.tuned_ms - t5 == 75);
	}
	hw.sig[0].hz = 438500000;
	hw.sig[0].dbm = -95;
	// A carrier that keys up after a quiet poll: heard before the third, so the stop stays
	hw.sig[0].hz = 0;
	for (int i = 0; i < 2000 && sm.view.zone_pos != 5; i++) {
		run(5);
	}
	run(RADIO_SCAN_ZONE_SETTLE_MS + 5);
	hw.sig[0].hz = 438500000;
	uint32_t t0 = sm.scan.tuned_ms;
	for (int i = 0; i < 2000 && sm.view.zone_pos == 5; i++) {
		run(5);
	}
	CHECK(sm.scan.tuned_ms - t0 == RADIO_SCAN_DWELL_MS + RADIO_SCAN_DMR_PROBE_MS);
	hw.sig[0].hz = 0;
	hw.sig[0].dbm = 0;

	// A busy band: the floor learned high (-90 dBm on every stop). The lines move up with it: a carrier the strength
	// test hears still probes, one under the test's line keeps the full dwell, and only the floor itself leaves early
	req(RREQ_SCAN, RSCAN_STOP);
	hw.floor_dbm = -90;
	req(RREQ_ZONE_POS, 0);
	req(RREQ_SCAN, RSCAN_ZONE);
	run(5000);
	int16_t fl;
	CHECK(scan_floor(&sm.scan, &fl) && fl == -90 && scan_floor_stops(&sm.scan) >= SCAN_QUIET_FLOOR_STOPS);
	CHECK(stop_ms_at(5) == 50);
	signal_on(0, 438500000, 120, no_tone);
	hw.sig[0].dbm = -60;
	CHECK(stop_ms_at(5) == RADIO_SCAN_DWELL_MS + RADIO_SCAN_DMR_PROBE_MS);
	hw.sig[0].dbm = (int16_t)(-90 + RADIO_SCAN_QUIET_FLOOR_DB + 1);
	CHECK(stop_ms_at(5) == RADIO_SCAN_DWELL_MS);
	hw.sig[0].hz = 0;
	hw.sig[0].dbm = 0;
	hw.floor_dbm = 0;

	// Dual watch keeps the full dwell
	req(RREQ_SCAN, RSCAN_STOP);
	CHECK(sm.view.scan_quiet >= quiet);	// the last scan's count stays after it
	req(RREQ_ZONE_POS, 0);
	req2(RREQ_SCAN, RSCAN_DUAL, 4);
	CHECK(sm.view.scan == SCAN_DUAL && sm.scan.cfg.settle_ms == SCAN_SETTLE_MS);
	run(2000);
	CHECK(sm.scan.quiet_exits == 0 && sm.scan.steps > 4);
	req(RREQ_SCAN, RSCAN_STOP);
}

static void test_mixed_scan(void)
{
	start();
	// A carrier on the DMR channel but no call: probed for the DMR probe time, then left
	signal_on(0, 438500000, 30, no_tone);
	req(RREQ_ZONE_POS, 4);
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.view.zone_pos == 5 && sm.view.ch.mode == RADIO_MODE_DMR && sim.started);
	run(300);
	CHECK(sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_PROBE);
	for (int i = 0; i < 160 && sm.view.zone_pos == 5; i++) {
		run(5);
	}
	CHECK(sm.view.zone_pos != 5 && !sim.started);	// back on FM: the stack let go of the modem
	// Next time round a call is on: the scan holds on it
	for (int i = 0; i < 200 && sm.view.zone_pos != 5; i++) {
		run(25);
	}
	CHECK(sm.view.zone_pos == 5);
	hear_call(9, 1, 1, false);
	CHECK(sm.view.dmr.state == RDMR_RX && sm.view.scan_phase == SCAN_PH_HOLD);
	hear_call(9, 1, 2, true);
	CHECK(sm.view.zone_pos == 5);
	run(1000);
	CHECK(sm.view.scan_phase == SCAN_PH_RESUME);
	run(RADIO_SCAN_DELAY_MS - 1200);
	CHECK(sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_RESUME);
	// The delay ends: on (the carrier stays, so the sweep comes back here soon: look as it leaves)
	for (int i = 0; i < 160 && sm.view.zone_pos == 5; i++) {
		run(5);
	}
	CHECK(sm.view.zone_pos != 5);
	req(RREQ_SCAN, RSCAN_STOP);
	hw.sig[0].hz = 0;
}

// The modem on the call's frequency (as the HR_C6000 slot engine does it): nothing for AIR_LOCK_MS after a retune
// (the receiver restarts and searches), then voice from the first burst A on, with the embedded LC at the lc_at-th F
#define AIR_LOCK_MS	90

// A modem that keeps the slot timing it took (the HR_C7000, modem-hrc7000.md 5.3): on a frequency with a DMR signal
// the chip takes that transmitter's timing, and it keeps it over a retune until the receiver is restarted
// (hal_dmr_modem_t.rx_restart). Meanwhile another transmitter's bursts don't decode. The engine drops a timing it takes
// nothing from after 600 ms (RX_IDLE_TICKS); kept.hz's signal is in a color code no channel has, so nothing is taken
static struct {
	bool on;
	uint32_t hz;		// the DMR signal in the other color code
	bool held;		// the chip has its slot timing
	uint32_t since;		// taken then
	unsigned restarts;	// sim.rx_restarts when last looked at
} kept;

static void kept_timing(void)
{
	if (!kept.on) {
		return;
	}
	if (sim.rx_restarts != kept.restarts) {
		kept.restarts = sim.rx_restarts;
		kept.held = false;
	}
	if (kept.held && now - kept.since >= 600) {
		kept.held = false;
	}
	bool dmr = sm.view.ch.mode == RADIO_MODE_DMR && sim.started;
	if (!kept.held && dmr && hw.rx_hz == kept.hz && now >= hw.rx_ms + AIR_LOCK_MS) {
		kept.held = true;
		kept.since = now;
	}
}

static void air_burst(void)
{
	uint8_t idx = (uint8_t)(((now - air.t0) / 60u) % 6u);
	bool tuned = hw.rx_hz == air.hz && sm.view.ch.mode == RADIO_MODE_DMR && sim.started;
	if (!tuned || now < hw.rx_ms + AIR_LOCK_MS || (kept.held && kept.hz != air.hz)) {
		air.joined = false;
		return;
	}
	if (!air.joined || air.join_rx_ms != hw.rx_ms) {
		if (idx != 0) {
			air.joined = false;
			return;
		}
		air.joined = true;
		air.join_rx_ms = hw.rx_ms;
		air.sf = 0;
	}
	if (idx == 0) {
		air.sf++;
	}
	uint8_t lc[9];
	mk_lc(lc, air.dst, 9995555);
	burst_voice(idx, 1, idx == 5 && air.sf >= air.lc_at ? lc : NULL);
}

// Every channel but the scan-skip one a DMR channel (CC 1, TS 1, TG 9), as the HIL zone (all DMR): the retunes keep
// the stack running
static void all_dmr(void)
{
	static const uint16_t n[] = { 1, 2, 5, 7 };
	for (unsigned i = 0; i < sizeof(n) / sizeof(n[0]); i++) {
		chans[n[i]].mode = RADIO_MODE_DMR;
		chans[n[i]].rx_tone = chans[n[i]].tx_tone = no_tone;
		chans[n[i]].contact = 1;
	}
}

// RadioFoundry #1515: skip a DMR stop during its reply window. The stack kept the window across the retune to the
// next stop, the same repeater and talk group, so the answer on the skipped stop's talk group held the scan there for
// the whole resume delay. Leaving a stop ends its reply window: the answer is not heard where nothing listens to it.
// With Crucible's 5 s default delay and a user's 30 s one; a reply window of 0 s has nothing to end
static uint8_t skip_reply_s;
static uint32_t skip_delay_ms;
static void set_skip_reply(radio_settings_t *s)
{
	s->scan_delay_ms = skip_delay_ms;
	s->reply_s = skip_reply_s;
}

// A DMR voice call to dst at 438.500 (CC 1, TS 1), on air from now + t0_ms
static void air_call(uint32_t dst, uint32_t t0_ms)
{
	signal_on(0, 438500000, 30, no_tone);
	hw.sig[0].tdma = true;
	air.on = true;
	air.hz = 438500000;
	air.joined = false;
	air.sf = 0;
	air.t0 = now + t0_ms;
	air.dst = dst;
	air.lc_at = 1;
}

static void air_off(void)
{
	air.on = false;
	hw.sig[0].hz = 0;
}

// The FM monitor latch (Quick > Monitor on an FM channel: the squelch held open) stays on across a channel change. On a
// DMR channel it made the stack hear every talkgroup, any color code and slot, while digital monitor read Off, and
// turning digital monitor off changed nothing. DMR hears all only with digital monitor (the hear all latch), as P25,
// NXDN and YSF do (from lyra XE1POC's fork, CREDITS.md)
static void test_fm_monitor_latch_not_dmr_hear_all(void)
{
	for (int dmon = 0; dmon <= 1; dmon++) {
		start();
		CHECK(sm.view.ch.mode == RADIO_MODE_FM);
		req(RREQ_MONITOR, 1);		// Quick > Monitor: the FM squelch latched open
		CHECK(sm.view.monitor);
		req(RREQ_ZONE_POS, 5);		// the DMR channel: talk group 9, no RX group list
		run(100);
		CHECK(sm.view.ch.mode == RADIO_MODE_DMR && !sm.view.dmr.hear_all_latch && !sm.view.dmr.hear_all);
		if (dmon) {
			req(RREQ_DMR_HEAR_ALL, 1);
			CHECK(sm.view.dmr.hear_all_latch && sm.view.dmr.hear_all);
		}
		air_call(99, 300);		// a talkgroup the channel doesn't listen to
		bool played = false, other = false;
		for (int i = 0; i < 200; i++) {
			run(25);
			played |= sm.view.dmr.state == RDMR_RX;
			other |= sm.view.dmr.state == RDMR_RX_OTHER;
		}
		CHECK(played == (dmon != 0) && other == !dmon);
		air_off();
	}
}

static void test_scan_skip_reply_window(void)
{
	static const uint32_t delays[] = { RADIO_SCAN_DELAY_MS, 30000 };
	for (unsigned d = 0; d < sizeof(delays) / sizeof(delays[0]); d++) {
		for (skip_reply_s = 0; skip_reply_s <= 10; skip_reply_s += 10) {
			skip_delay_ms = delays[d];
			start();
			all_dmr();
			chans[6].listen_list = 1;		// position 5 also hears talk group 99
			chans[7].rx_hz = chans[7].tx_hz = 438500000;	// position 6: the same repeater, talk group 9 only
			settings(set_skip_reply);
			CHECK(sm.set.scan_delay_ms == skip_delay_ms && sm.set.reply_s == skip_reply_s);
			air_call(99, 300);
			req(RREQ_ZONE_POS, 6);
			req(RREQ_SCAN, RSCAN_ZONE);
			for (int i = 0; i < 400 && !(sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
				run(25);
			}
			CHECK(sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.dmr.state == RDMR_RX);
			run(2000);
			air_off();
			run(1000);
			CHECK(sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_RESUME);
			CHECK(sm.view.dmr.reply_active == (skip_reply_s != 0));
			req(RREQ_SCAN, RSCAN_NUISANCE);
			CHECK(sm.view.zone_pos == 6 && sm.view.scan_phase == SCAN_PH_LISTEN);
			run(20);	// the stack's view follows at its next tick
			CHECK(!sm.view.dmr.reply_active);
			// The answer on talk group 99, 3 s long: nothing left in the scan listens to it
			run(500);
			air_call(99, 100);
			uint32_t stopped = 0;
			bool visited = false;
			for (int i = 0; i < 1600; i++) {
				run(25);
				if (i == 120) {
					air_off();
				}
				stopped += sm.view.scan_phase >= SCAN_PH_HOLD ? 25u : 0u;
				visited |= sm.view.zone_pos == 5;
			}
			CHECK(stopped == 0 && !visited && sm.view.scan == SCAN_ZONE);
			req(RREQ_SCAN, RSCAN_STOP);
		}
	}
	skip_delay_ms = 30000;
}

// The zone-priority look (CONFIG_ZONE_PRIORITY) leaves the held stop for about 50 ms and comes back to it through the
// scan's step. That return is not leaving the stop: a held call that ends during the look starts its reply window,
// and the look's return keeps it. The priority channel has the same color code, slot and talk target, so the look
// itself does not end the window (dmr_call_configure); only the step could
static void test_zone_priority_reply_window(void)
{
#if CONFIG_ZONE_PRIORITY
	skip_reply_s = 10;
	skip_delay_ms = 30000;
	start();
	all_dmr();
	chans[6].listen_list = 1;			// position 5 also hears talk group 99
	zone.priority = sm.zone.priority = 5;		// "Other", position 4: DMR, CC 1, TS 1, TG 9 as position 5
	settings(set_skip_reply);
	air_call(99, 300);
	req(RREQ_ZONE_POS, 6);
	req(RREQ_SCAN, RSCAN_ZONE);
	for (int i = 0; i < 1600 && !(sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(5);
	}
	CHECK(sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.dmr.state == RDMR_RX);
	CHECK(!sm.view.dmr.reply_active);
	// The next look; the call's terminator comes while the radio is on the priority channel
	for (int i = 0; i < 1000 && sm.scan.peek_from == SCAN_NO_PEEK; i++) {
		run(5);
	}
	CHECK(sm.scan.peek_from == 5 && sm.view.zone_pos == 4);
	air_off();
	uint8_t lc[9];
	mk_lc(lc, 99, 9995555);
	burst_lc(lc, 1, true);
	for (int i = 0; i < 40 && sm.scan.peek_from != SCAN_NO_PEEK; i++) {
		run(5);
	}
	CHECK(sm.scan.peek_from == SCAN_NO_PEEK && sm.view.zone_pos == 5 && sm.view.scan == SCAN_ZONE);
	run(20);	// the stack's view follows at its next tick
	// Back on the held stop: the reply window runs, and PTT goes to the call's talk group
	CHECK(sm.view.zone_pos == 5 && sm.view.dmr.reply_active);
	CHECK(sm.view.dmr.target_id == 99 && !sm.view.dmr.target_private);
	req(RREQ_SCAN, RSCAN_STOP);
	zone.priority = sm.zone.priority = 0;
#endif
}

// The same in a VFO scan in DMR: a private call to us holds a frequency, and moving on from it (a skip) ends the reply
// window to its caller, though the VFO's color code, slot and talk target stay the same
static void test_vfo_scan_skip_reply_window(void)
{
#if CONFIG_VFO_DMR
	skip_reply_s = 10;
	skip_delay_ms = 30000;
	start();
	settings(set_skip_reply);
	req(RREQ_VFO_SET, 438450000);
	req(RREQ_MODE, RADIO_MODE_DMR);
	CHECK(sm.view.vfo && sm.view.ch.mode == RADIO_MODE_DMR);
	lc_private = true;
	air_call(9996543, 300);
	req2(RREQ_SCAN_VFO, 438450000, 438600000);
	for (int i = 0; i < 400 && !(sm.view.ch.rx_hz == 438500000 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(25);
	}
	CHECK(sm.view.ch.rx_hz == 438500000 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.dmr.state == RDMR_RX);
	run(2000);
	air_off();
	run(1000);
	lc_private = false;
	CHECK(sm.view.scan_phase == SCAN_PH_RESUME && sm.view.dmr.reply_active && sm.view.dmr.target_private &&
	      sm.view.dmr.target_id == 9995555);
	req(RREQ_SCAN, RSCAN_NUISANCE);
	CHECK(sm.view.ch.rx_hz == 438512500 && sm.view.scan == SCAN_VFO);
	run(20);	// the stack's view follows at its next tick
	CHECK(!sm.view.dmr.reply_active && !sm.view.dmr.target_private && sm.view.dmr.target_id == 9);
	req(RREQ_SCAN, RSCAN_STOP);
#endif
}

// HIL 2026-10-10 (test_scan_stops_on_dmr_call): the zone scan visited the bench's DMR channel every 2.5 s during a
// 20-superframe call (voice only by then: sync in burst A every 360 ms) and never held. A direct mode signal is on
// air 30 ms in every 60, so the noise reading at the end of the dwell, or any poll in the probe, often missed it and
// the probe ended at once; and the probe (700 ms) was shorter than a late entry that takes its LC from the second
// superframe. Now: a carrier seen in the last 150 ms counts, and bursts with the channel's color code extend the
// probe to 1.5 s. The call must hold the scan on the first visit, whatever the superframe phase
static void test_scan_dmr_mid_call(void)
{
	for (uint8_t lc_at = 1; lc_at <= 2; lc_at++) {
		for (uint32_t phase = 0; phase < 360; phase += 60) {
			start();
			all_dmr();
			signal_on(0, 438500000, 30, no_tone);
			hw.sig[0].tdma = true;
			air.on = true;
			air.hz = 438500000;
			air.t0 = now + 300 + phase;
			air.dst = 9;
			air.lc_at = lc_at;
			req(RREQ_ZONE_POS, 6);
			req(RREQ_SCAN, RSCAN_ZONE);
			uint32_t arrived = 0, held_ms = 0;
			bool left = false;
			for (int i = 0; i < 240 && held_ms == 0; i++) {
				run(25);
				if (sm.view.zone_pos == 5 && arrived == 0) {
					arrived = now;
				}
				left |= arrived != 0 && sm.view.zone_pos != 5;
				if (sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.dmr.state == RDMR_RX) {
					held_ms = now - arrived;
				}
			}
			if (held_ms == 0 || left) {
				printf("  mid-call DMR scan: LC at F %u, phase %u ms: held %u ms after arriving, left %d\n",
				       lc_at, (unsigned)phase, (unsigned)held_ms, left);
			}
			CHECK(arrived != 0 && held_ms != 0 && !left && held_ms <= 1650);
			req(RREQ_SCAN, RSCAN_STOP);
		}
	}

	// Nothing on the air: the scan still moves on at the dwell time
	start();
	all_dmr();
	req(RREQ_ZONE_POS, 6);
	req(RREQ_SCAN, RSCAN_ZONE);
	uint32_t steps = sm.scan.steps;
	run(1500);
	CHECK(sm.scan.steps - steps >= 9);
	req(RREQ_SCAN, RSCAN_STOP);

	// A call to a talkgroup we don't listen to: no hold, and the scan goes on soon after it is known
	start();
	all_dmr();
	signal_on(0, 438500000, 30, no_tone);
	hw.sig[0].tdma = true;
	air.on = true;
	air.hz = 438500000;
	air.t0 = now + 300;
	air.dst = 99;
	air.lc_at = 1;
	req(RREQ_ZONE_POS, 6);
	req(RREQ_SCAN, RSCAN_ZONE);
	bool held = false;
	uint32_t on5 = 0, max5 = 0;
	for (int i = 0; i < 200; i++) {
		run(25);
		held |= sm.view.scan_phase == SCAN_PH_HOLD;
		on5 = sm.view.zone_pos == 5 ? on5 + 25 : 0;
		max5 = on5 > max5 ? on5 : max5;
	}
	CHECK(!held && max5 > 0 && max5 <= 1300);
	req(RREQ_SCAN, RSCAN_STOP);
	hw.sig[0].hz = 0;
}

// #595: digital monitor on when the scan starts stays on at every stop. A call to a talkgroup we don't listen to then
// holds the scan, the channel the scan ends on keeps digital monitor, and turning it off mid-scan ends it for the scan.
// Turned on mid-scan with the monitor key (a short press on a DMR stop), it holds for the rest of the scan the same way.
// Asked for on an FM channel (the UI's Monitor by default, as a zone scan starts), it waits for the digital stops:
// the view shows it only there
static void test_scan_dmr_digital_monitor(void)
{
	enum { LATCHED, OFF_MID_SCAN, KEY_MID_SCAN, FROM_FM };
	for (int how = LATCHED; how <= FROM_FM; how++) {
		start();
		if (how != FROM_FM)
			all_dmr();
		signal_on(0, 438500000, 30, no_tone);
		hw.sig[0].tdma = true;
		air.on = true;
		air.hz = 438500000;
		air.t0 = now + 1500;
		air.dst = 99;
		air.lc_at = 1;
		req(RREQ_ZONE_POS, 6);
		if (how != KEY_MID_SCAN) {
			req(RREQ_DMR_HEAR_ALL, 1);
			CHECK(sm.hear_all_latch && sm.view.dmr.hear_all_latch == (how != FROM_FM));
			CHECK(sm.view.ch.mode == (how == FROM_FM ? RADIO_MODE_FM : RADIO_MODE_DMR));
		}
		req(RREQ_SCAN, RSCAN_ZONE);
		run(100);
		CHECK(sm.view.zone_pos != 6 && sm.view.dmr.hear_all_latch == (how != KEY_MID_SCAN &&
		      sm.view.ch.mode == RADIO_MODE_DMR));
		if (how == OFF_MID_SCAN) {
			req(RREQ_DMR_HEAR_ALL, 0);
			CHECK(!sm.view.dmr.hear_all_latch);
		} else if (how == KEY_MID_SCAN) {
			CHECK(sm.view.ch.mode == RADIO_MODE_DMR && sm.view.scan == SCAN_ZONE);
			req(RREQ_MONITOR, 1);
			req(RREQ_MONITOR, 0);
			CHECK(sm.view.dmr.hear_all_latch && sm.view.dmr.hear_all);
		}
		bool held = false;
		for (int i = 0; i < 300 && !held; i++) {
			run(25);
			held = sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.dmr.state == RDMR_RX;
		}
		CHECK(held == (how != OFF_MID_SCAN));
		req(RREQ_SCAN, RSCAN_STOP);
		run(25);
		CHECK(sm.view.scan == SCAN_OFF);
		if (how != OFF_MID_SCAN) {
			CHECK(sm.view.zone_pos == 5 && sm.hear_all_latch && sm.view.dmr.hear_all_latch && sm.view.dmr.hear_all);
		} else {
			CHECK(!sm.view.dmr.hear_all_latch && !sm.view.dmr.hear_all);
		}
		air.on = false;
		hw.sig[0].hz = 0;
	}

	// Without it, the same call doesn't hold (test_scan_dmr_mid_call) and nothing is latched where the scan stops
	start();
	all_dmr();
	req(RREQ_ZONE_POS, 6);
	req(RREQ_SCAN, RSCAN_ZONE);
	run(1000);
	CHECK(!sm.view.dmr.hear_all_latch);
	req(RREQ_SCAN, RSCAN_STOP);
	run(25);
	CHECK(!sm.hear_all_latch && !sm.view.dmr.hear_all_latch);
}

// HIL (test_scan_digital_monitor_any_talkgroup[key_mid_scan]): the monitor key went down on a DMR stop and came up
// on the next stop, an FM one (a stop is shorter than a press), and digital monitor stayed off for the scan. A press
// that starts on DMR toggles digital monitor on its release, wherever the scan is by then. Off a scan, a release on
// an FM channel doesn't
static void test_scan_monitor_press_across_stops(void)
{
	start();	// one DMR channel (position 5), FM around it
	req(RREQ_SCAN, RSCAN_ZONE);
	int i;
	for (i = 0; i < 400 && sm.view.ch.mode != RADIO_MODE_DMR; i++) {
		run(5);
	}
	CHECK(sm.view.ch.mode == RADIO_MODE_DMR && sm.view.scan == SCAN_ZONE);
	req(RREQ_MONITOR, 1);
	for (i = 0; i < 400 && sm.view.ch.mode == RADIO_MODE_DMR; i++) {
		run(5);
	}
	CHECK(sm.view.ch.mode != RADIO_MODE_DMR && sm.view.scan == SCAN_ZONE);
	req(RREQ_MONITOR, 0);
	CHECK(!sm.view.monitor);
	for (i = 0; i < 400 && sm.view.ch.mode != RADIO_MODE_DMR; i++) {
		run(5);
	}
	CHECK(sm.view.ch.mode == RADIO_MODE_DMR && sm.view.dmr.hear_all_latch && sm.view.dmr.hear_all);
	// A second press across stops turns it off again
	req(RREQ_MONITOR, 1);
	for (i = 0; i < 400 && sm.view.ch.mode == RADIO_MODE_DMR; i++) {
		run(5);
	}
	req(RREQ_MONITOR, 0);
	for (i = 0; i < 400 && sm.view.ch.mode != RADIO_MODE_DMR; i++) {
		run(5);
	}
	CHECK(sm.view.ch.mode == RADIO_MODE_DMR && !sm.view.dmr.hear_all_latch && !sm.view.dmr.hear_all);
	req(RREQ_SCAN, RSCAN_STOP);
	run(25);

	// No scan: down on a DMR channel, up after a change to an FM one: nothing latched there
	start();
	req(RREQ_ZONE_POS, 5);
	run(25);
	CHECK(sm.view.ch.mode == RADIO_MODE_DMR);
	req(RREQ_MONITOR, 1);
	req(RREQ_ZONE_POS, 0);
	run(25);
	CHECK(sm.view.ch.mode != RADIO_MODE_DMR);
	req(RREQ_MONITOR, 0);
	run(25);
	CHECK(!sm.hear_all_latch && !sm.view.dmr.hear_all_latch && !sm.view.monitor);
}

// HIL (test_scan_digital_monitor_any_talkgroup): a zone with an FM channel and a DMR channel on the call's frequency.
// The DMR bursts opened the FM squelch, so the scan held the FM stop for the whole call, hold and resume with the
// bursts, and never reached the DMR channel. Now an FM stop about to hold first checks the zone's DMR channel of that
// frequency: a DMR call plays there; an FM signal (nothing of DMR heard) goes back to the FM stop, which holds
static void test_scan_mixed_frequency(void)
{
	enum { CALL, CALL_HEAR_ALL, FM_SIGNAL };
	for (int how = CALL; how <= FM_SIGNAL; how++) {
		start();
		all_dmr();
		// Position 6 is FM with the same name and receive frequency as the DMR record at position 5.
		add(7, chans[6].name, 438500000, RADIO_MODE_FM);
		signal_on(0, 438500000, 30, no_tone);
		if (how != FM_SIGNAL) {
			hw.sig[0].tdma = true;
			air.on = true;
			air.hz = 438500000;
			air.t0 = now + 300;
			air.dst = how == CALL ? 9 : 99;
			air.lc_at = 1;
		}
		req(RREQ_ZONE_POS, 5);
		if (how == CALL_HEAR_ALL) {
			req(RREQ_DMR_HEAR_ALL, 1);
		}
		req(RREQ_SCAN, RSCAN_ZONE);
		bool fm_held = false, dmr_held = false;
		bool fm_recorded = false;
		uint32_t fm_ms = 0;
		for (int i = 0; i < 160; i++) {
			run(25);
			bool hold = sm.view.scan_phase == SCAN_PH_HOLD || sm.view.scan_phase == SCAN_PH_RESUME;
			fm_held |= hold && sm.view.zone_pos == 6;
			dmr_held |= hold && sm.view.zone_pos == 5 && sm.view.dmr.state == RDMR_RX;
			fm_recorded |= sm.view.scan_heard.number == 7;
			fm_ms = hold && sm.view.zone_pos == 6 ? fm_ms + 25 : 0;
		}
		if (how == FM_SIGNAL) {
			// Held on the FM stop to the end, after one check of the DMR channel
			CHECK(!dmr_held && fm_ms >= 3000 && sm.view.zone_pos == 6 && fm_recorded);
		} else {
			if (fm_held || !dmr_held) {
				printf("  mixed frequency, %s: FM stop held %d, DMR call held %d\n",
				       how == CALL ? "call" : "hear all", fm_held, dmr_held);
			}
			CHECK(!fm_held && !fm_recorded && dmr_held && sm.view.zone_pos == 5);
			CHECK(sm.view.scan_heard.number == 6 && sm.view.scan_heard.caller_id == 9995555);
		}
		uint16_t heard_pos = sm.view.zone_pos;
		air.on = false;
		hw.sig[0].hz = 0;
		for (int i = 0; i < 320 && sm.view.zone_pos == heard_pos; i++) {
			run(25);
		}
		CHECK(sm.view.zone_pos != heard_pos && sm.view.scan_heard.pos == heard_pos);
		req(RREQ_SCAN, RSCAN_LAST_HEARD);
		CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_pos == heard_pos &&
		      sm.view.channel_number == heard_pos + 1 && hw.tx_calls == 0);
		req(RREQ_SCAN, RSCAN_ZONE);
		CHECK(sm.view.scan == SCAN_ZONE && sm.view.scan_heard.number == 0);
		req(RREQ_SCAN, RSCAN_STOP);
	}
}

// Field report on an HR_C7000 radio (build b0b69d2): "the scan does not stop on DMR channels, even with a
// transmission". The chip keeps the slot timing of the last DMR signal it heard over a retune (kept_timing), and a
// retune to another DMR frequency did not restart the receiver: the HR_C6000 boards restart it in their own rx(), the
// HR_C7000 ones did not. Here the stop before the call carries DMR in a color code no channel has: the chip takes its
// timing there and, on the call's channel, decodes nothing until its own stale restart, up to 600 ms of the stop.
// The core now restarts DMR reception at every new frequency: the modem searches from the retune, and the call holds
// the scan by the LC's superframe after the first burst A (gotchas 17.2). With the noise reading showing the carrier
// the probe outlasted the stale timing anyway, only later; a noise reading blind to the DMR carrier left the stop at
// the dwell on every visit
// The status LED on a board that asks for it (radio-features.md 5.7): green flashes while the scan runs, solid or cyan
// once a signal holds it; the other boards keep a dark LED, and dual watch never flashes
static void test_scan_led(void)
{
	start();
	req(RREQ_SCAN, RSCAN_ZONE);
	bool lit = false;
	for (int i = 0; i < 40; i++) {
		run(25);
		lit |= hw.led[LED_GREEN];
	}
	CHECK(!lit);		// no flag: nothing changes
	req(RREQ_SCAN, RSCAN_STOP);

	board.caps |= CAP_LED_SCAN_FLASH | CAP_LED_RGB;
	start();
	req(RREQ_SCAN, RSCAN_ZONE);
	int ons = 0, offs = 0, flips = 0;
	bool was = hw.led[LED_GREEN];
	for (int i = 0; i < 80; i++) {		// 2 s: four periods
		run(25);
		bool g = hw.led[LED_GREEN];
		CHECK(g == ((sm.view.leds & RADIO_LED_GREEN) != 0) && !hw.led[LED_RED] && !hw.led[LED_BLUE]);
		ons += g;
		offs += !g;
		flips += g != was;
		was = g;
	}
	CHECK(flips >= 6 && flips <= 9 && ons >= 30 && offs >= 30);

	// Stopped: dark, and no timed output left running
	req(RREQ_SCAN, RSCAN_STOP);
	run(600);
	CHECK(sm.view.scan == SCAN_OFF && !hw.led[LED_GREEN] && !sm.led_timed);

	// A digital call that holds the scan: cyan, steady
	start();
	all_dmr();
	signal_on(0, 438500000, 30, no_tone);
	hw.sig[0].tdma = true;
	air.on = true;
	air.hz = 438500000;
	air.t0 = now + 300;
	air.dst = 9;
	air.lc_at = 1;
	req(RREQ_ZONE_POS, 6);
	req(RREQ_SCAN, RSCAN_ZONE);
	bool cyan = false;
	for (int i = 0; i < 240 && !cyan; i++) {
		run(25);
		cyan = sm.view.dmr.state == RDMR_RX && sm.view.state == RS_RX && sm.view.scan_phase == SCAN_PH_HOLD;
	}
	CHECK(cyan);
	CHECK(hw.led[LED_GREEN] && hw.led[LED_BLUE] && !hw.led[LED_RED]);
	CHECK((sm.view.leds & (RADIO_LED_GREEN | RADIO_LED_BLUE)) == (RADIO_LED_GREEN | RADIO_LED_BLUE));
	air.on = false;
	req(RREQ_SCAN, RSCAN_STOP);
	run(600);
	CHECK(!hw.led[LED_BLUE]);
	board.caps &= ~(CAP_LED_SCAN_FLASH | CAP_LED_RGB);
}

static void test_scan_dmr_kept_timing(void)
{
	// Every stop on a DMR frequency restarts the receiver; the same frequency again doesn't (a repeater's timing stays)
	start();
	all_dmr();
	req(RREQ_ZONE_POS, 0);
	unsigned r0 = sim.rx_restarts;
	req(RREQ_ZONE_POS, 1);
	CHECK(sim.rx_restarts == r0 + 1);
	req(RREQ_ZONE_POS, 1);
	CHECK(sim.rx_restarts == r0 + 1);

	for (uint8_t lc_at = 1; lc_at <= 2; lc_at++) {
		// The restart, the lock, burst A at most a superframe later, then lc_at superframes to the LC, and a poll
		uint32_t bound = AIR_LOCK_MS + 360u * (1u + lc_at) + 100u;
		for (uint32_t phase = 0; phase < 360; phase += 30) {
			start();
			all_dmr();
			signal_on(0, 438500000, 30, no_tone);
			hw.sig[0].tdma = true;
			signal_on(1, 145500000, 30, no_tone);	// the stop before: DMR in another color code
			hw.sig[1].tdma = true;
			memset(&kept, 0, sizeof(kept));
			kept.on = true;
			kept.hz = 145500000;
			air.on = true;
			air.hz = 438500000;
			air.t0 = now + 300 + phase;
			air.dst = 9;
			air.lc_at = lc_at;
			req(RREQ_ZONE_POS, 6);
			req(RREQ_SCAN, RSCAN_ZONE);
			uint32_t arrived = 0, held_ms = 0;
			bool left = false;
			for (int i = 0; i < 400 && held_ms == 0; i++) {
				run(25);
				if (sm.view.zone_pos == 5 && arrived == 0) {
					arrived = now;
				}
				left |= arrived != 0 && sm.view.zone_pos != 5;
				if (sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.dmr.state == RDMR_RX) {
					held_ms = now - arrived;
				}
			}
			if (held_ms == 0 || left || held_ms > bound) {
				printf("  kept-timing DMR scan: LC at F %u, phase %u ms: held %u ms after arriving, left %d\n",
				       lc_at, (unsigned)phase, (unsigned)held_ms, left);
			}
			CHECK(arrived != 0 && held_ms != 0 && !left && held_ms <= bound);
			req(RREQ_SCAN, RSCAN_STOP);
			kept.on = false;
			hw.sig[1].hz = 0;
		}
	}
	hw.sig[0].hz = 0;
}

static void test_scan_dmr_noise_deaf(void)
{
	// A receiver whose noise reading stays at its idle level on a DMR signal (gotchas 17.3): the signal strength
	// alone makes the stop probe, and the call holds the scan
	uint32_t bound = AIR_LOCK_MS + 360u * 2u + 100u;
	for (uint32_t phase = 0; phase < 360; phase += 30) {
		start();
		all_dmr();
		signal_on(0, 438500000, 120, no_tone);	// 120: the idle reading, as on an empty channel
		hw.sig[0].tdma = true;
		air.on = true;
		air.hz = 438500000;
		air.t0 = now + 300 + phase;
		air.dst = 9;
		air.lc_at = 1;
		req(RREQ_ZONE_POS, 6);
		req(RREQ_SCAN, RSCAN_ZONE);
		uint32_t arrived = 0, held_ms = 0;
		bool left = false;
		for (int i = 0; i < 400 && held_ms == 0; i++) {
			run(25);
			if (sm.view.zone_pos == 5 && arrived == 0) {
				arrived = now;
			}
			left |= arrived != 0 && sm.view.zone_pos != 5;
			if (sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.dmr.state == RDMR_RX) {
				held_ms = now - arrived;
			}
		}
		if (held_ms == 0 || left || held_ms > bound) {
			printf("  noise-deaf DMR scan: phase %u ms: held %u ms after arriving, left %d\n", (unsigned)phase,
			       (unsigned)held_ms, left);
		}
		CHECK(arrived != 0 && held_ms != 0 && !left && held_ms <= bound);
		req(RREQ_SCAN, RSCAN_STOP);
	}
	hw.sig[0].hz = 0;
}

// HIL 2026-11-14 (test_scan_stops_on_dmr_call, gotchas 17.4): a receiver whose strength reading isn't calibrated read
// -91 dBm on every empty channel, above the DMR scan's strength scale (-100 dBm at the default level), so every stop
// probed for 700 ms instead of listening 150 ms, and a sweep of the zone took longer than the bench's call. The scale
// now also sits above the floor read on the stops before. Empty channels: one probe at most (the first stop, with no
// floor yet), then the dwell; a call 20 dB over that floor still holds the scan, through the noise reading or, on a
// receiver whose noise reading doesn't follow DMR, through the strength alone
static void test_scan_dmr_high_floor(void)
{
	start();
	all_dmr();
	hw.floor_dbm = -91;
	req(RREQ_ZONE_POS, 6);
	req(RREQ_SCAN, RSCAN_ZONE);
	uint32_t steps = sm.scan.steps;
	run(3000);
	CHECK(sm.scan.steps - steps >= 12);
	CHECK(sm.scan.probes <= 1);
	req(RREQ_SCAN, RSCAN_STOP);

	for (int deaf = 0; deaf <= 1; deaf++) {
		for (uint32_t phase = 0; phase < 360; phase += 90) {
			start();
			all_dmr();
			hw.floor_dbm = -91;
			signal_on(0, 438500000, deaf ? 120 : 2, no_tone);
			hw.sig[0].tdma = true;
			hw.sig[0].dbm = -71;
			air.on = true;
			air.hz = 438500000;
			air.t0 = now + 300 + phase;
			air.dst = 9;
			air.lc_at = 1;
			req(RREQ_ZONE_POS, 6);
			req(RREQ_SCAN, RSCAN_ZONE);
			uint32_t arrived = 0, held_ms = 0;
			bool left = false;
			for (int i = 0; i < 400 && held_ms == 0; i++) {
				run(25);
				if (sm.view.zone_pos == 5 && arrived == 0) {
					arrived = now;
				}
				left |= arrived != 0 && sm.view.zone_pos != 5;
				if (sm.view.zone_pos == 5 && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.dmr.state == RDMR_RX) {
					held_ms = now - arrived;
				}
			}
			if (held_ms == 0 || left) {
				printf("  high-floor DMR scan: deaf %d, phase %u ms: held %u ms after arriving, left %d\n", deaf,
				       (unsigned)phase, (unsigned)held_ms, left);
			}
			CHECK(arrived != 0 && held_ms != 0 && !left);
			req(RREQ_SCAN, RSCAN_STOP);
		}
	}
	hw.floor_dbm = 0;
	hw.sig[0].hz = 0;
	hw.sig[0].dbm = 0;
}

// ---- Dual watch (CONFIG_DUAL_WATCH): two channels of any zone or the VFO, PTT on the selected one ----
#if CONFIG_DUAL_WATCH
static void dual(radio_dual_ref_t a, radio_dual_ref_t b, uint8_t sel)
{
	req2(RREQ_DUAL, (int32_t)radio_dual_arg(&a, sel == 0), radio_dual_arg(&b, sel != 0));
}
static void dual_stop(void) { req2(RREQ_DUAL, 0, 0); }

static bool on_ref(radio_dual_ref_t r)
{
	return r.vfo ? sm.view.vfo : !sm.view.vfo && sm.view.zone_index == r.zone && sm.view.zone_pos == r.pos;
}

// Run until the receiver is on r (at most ms); false if it never got there
static bool wait_on(radio_dual_ref_t r, uint32_t ms)
{
	for (uint32_t t = 0; t < ms && !on_ref(r); t += 25) {
		run(25);
	}
	return on_ref(r);
}

static void test_standalone_vfo_swap(void)
{
	start();
	req(RREQ_VFO_SWAP, 0);
	CHECK(!sm.view.vfo && sm.view.vfo_index == 0);
	req(RREQ_VFO_SET, 146520000);
	req(RREQ_VFO_TX, 147120000);
	req(RREQ_VFO_SWAP, 0);
	CHECK(sm.view.vfo && sm.view.vfo_index == 1 && sm.view.scan == SCAN_OFF);
	req(RREQ_VFO_SET, 446000000);
	req(RREQ_VFO_TX, 445000000);
	req(RREQ_VFO_SWAP, 0);
	CHECK(sm.view.vfo_index == 0 && sm.view.ch.rx_hz == 146520000 && sm.view.ch.tx_hz == 147120000);
	req(RREQ_VFO_SWAP, 0);
	CHECK(sm.view.vfo_index == 1 && sm.view.ch.rx_hz == 446000000 && sm.view.ch.tx_hz == 445000000);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX);
	req(RREQ_VFO_SWAP, 0);
	CHECK(sm.view.vfo_index == 1 && sm.view.state == RS_TX);
	req(RREQ_PTT, 0);
	sm.hotspot = true;
	req(RREQ_VFO_SWAP, 0);
	CHECK(sm.view.vfo_index == 1);
	sm.hotspot = false;
	req(RREQ_SCAN, RSCAN_VFO);
	CHECK(sm.view.scan == SCAN_VFO);
	req(RREQ_VFO_SWAP, 0);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.vfo_index == 0 && sm.view.ch.rx_hz == 146520000);
	dual((radio_dual_ref_t){ true, 0, 0 }, (radio_dual_ref_t){ true, 0, 1 }, 1);
	CHECK(sm.view.scan == SCAN_DUAL);
	req(RREQ_VFO_SWAP, 0);
	CHECK(sm.view.scan == SCAN_DUAL && sm.dual_sel == 1);
	dual_stop();
}

static void test_dual_watch(void)
{
	start();
	// Zone 1 "Far": position 0 ch8 Far 445.900 FM, position 1 ch5 Other
	add(8, "Far", 445900000, RADIO_MODE_FM);
	memset(&zone2, 0, sizeof(zone2));
	strcpy(zone2.name, "Far zone");
	zone2.count = 2;
	zone2.channels[0] = 8;
	zone2.channels[1] = 5;
	nzones = 2;
	const radio_dual_ref_t home = { false, 0, 0 }, far = { false, 1, 0 }, other = { false, 0, 4 };
	const radio_dual_ref_t vfo = { true, 0, 0 }, bad = { false, 1, 5 };

	// Refused: the same channel twice, a channel that isn't there, a zone that isn't there
	req(RREQ_ZONE_POS, 0);
	dual(home, home, 0);
	CHECK(sm.view.scan == SCAN_OFF);
	dual(home, bad, 0);
	CHECK(sm.view.scan == SCAN_OFF);
	dual(home, (radio_dual_ref_t){ false, 7, 0 }, 1);
	CHECK(sm.view.scan == SCAN_OFF && on_ref(home));

	// Across zones: the view reports the tuned channel's zone and position, nothing else is visited
	dual(home, far, 0);
	CHECK(sm.view.scan == SCAN_DUAL && on_ref(home));
	bool stray = false;
	int at_home = 0, at_far = 0;
	for (int i = 0; i < 120; i++) {
		run(25);
		stray |= !on_ref(home) && !on_ref(far);
		at_home += on_ref(home);
		at_far += on_ref(far);
		if (on_ref(far)) {
			CHECK(hw.rx_hz == 445900000 && strcmp(sm.view.zone_name, "Far zone") == 0);
			CHECK(sm.view.zone_size == 2);
		}
	}
	CHECK(!stray && at_home > 20 && at_far > 20 && sm.view.scan == SCAN_DUAL);

	// Asked again: the same pair changes nothing but the selection (no retune)
	CHECK(wait_on(far, 500));
	int rx = hw.rx_calls;
	dual(home, far, 0);
	dual(far, home, 1);
	CHECK(hw.rx_calls == rx && on_ref(far) && sm.dual_sel == 1);
	CHECK(!sm.dual[1].vfo && sm.dual[1].zone == 0 && sm.dual[1].pos == 0);
	dual(home, far, 0);

	// PTT with the receiver on the other channel: back to the selected one, transmit there, the watch goes on
	CHECK(wait_on(far, 500));
	req(RREQ_PTT, 1);
	CHECK(on_ref(home) && sm.view.state == RS_TX && hw.tx_hz == 146520000 && sm.view.scan == SCAN_DUAL);
	run(3000);
	CHECK(on_ref(home) && sm.view.scan == SCAN_DUAL);
	req(RREQ_PTT, 0);
	// After it: the wait on the selected channel (a reply is heard there), then the watch again
	run(850);
	CHECK(on_ref(home) && sm.view.scan == SCAN_DUAL && sm.view.scan_phase == SCAN_PH_RESUME);
	CHECK(wait_on(far, 300) && sm.view.scan == SCAN_DUAL);

	// B selected, the receiver on A: PTT retunes to B, in the other zone
	dual(home, far, 1);
	CHECK(wait_on(home, 500));
	req(RREQ_PTT, 1);
	CHECK(on_ref(far) && hw.tx_hz == 445900000 && sm.view.scan == SCAN_DUAL);
	req(RREQ_PTT, 0);
	CHECK(wait_on(home, 1300) && sm.view.scan == SCAN_DUAL);

	// A call holds the receiver on its channel, the watch goes on after the delay
	signal_on(0, 445900000, 30, no_tone);
	CHECK(wait_on(far, 500));
	run(3000);
	CHECK(on_ref(far) && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.state == RS_RX);
	hw.sig[0].hz = 0;
	run(850);
	CHECK(on_ref(far) && sm.view.scan_phase == SCAN_PH_RESUME);
	CHECK(wait_on(home, 500));

	// Stop: on the selected channel (B here), wherever the receiver was
	CHECK(wait_on(home, 500));
	dual_stop();
	CHECK(sm.view.scan == SCAN_OFF && on_ref(far));

	// A new pair keeps the receiver where it is when that channel is still one of the two
	dual(far, home, 0);
	CHECK(on_ref(far));
	dual(other, far, 0);
	CHECK(sm.view.scan == SCAN_DUAL && on_ref(far) && sm.dual_at == 1);
	// ... and starts on the selected one when it isn't
	dual(home, other, 0);
	CHECK(sm.view.scan == SCAN_DUAL && on_ref(home));

	// A channel change by the user ends the watch, from the selected channel
	dual(home, far, 0);
	CHECK(wait_on(far, 500));
	req(RREQ_CH_STEP, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_index == 0 && sm.view.zone_pos == 1);

	// The VFO as A, with its own settings: the receiver alternates with Other
	req(RREQ_VFO_SET, 146000000);
	CHECK(sm.view.vfo);
	req(RREQ_VFO, 0);
	CHECK(!sm.view.vfo);
	dual(vfo, other, 0);
	CHECK(sm.view.scan == SCAN_DUAL && wait_on(vfo, 500) && sm.view.ch.rx_hz == 146000000 && hw.rx_hz == 146000000);
	CHECK(wait_on(other, 500) && hw.rx_hz == 145500000);
	req(RREQ_PTT, 1);
	CHECK(sm.view.vfo && hw.tx_hz == 146000000 && sm.view.scan == SCAN_DUAL);
	req(RREQ_PTT, 0);
	// The VFO as B, in the other zone's company
	dual(far, vfo, 1);
	CHECK(wait_on(far, 2500));
	// A frequency request while A is tuned changes the selected B VFO, then the watch can resume with that VFO.
	req(RREQ_VFO_SET, 146550000);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.vfo && sm.view.ch.rx_hz == 146550000 && hw.rx_hz == 146550000);
	dual(far, vfo, 1);
	CHECK(sm.view.scan == SCAN_DUAL && wait_on(far, 2500) && wait_on(vfo, 2500));
	CHECK(sm.view.ch.rx_hz == 146550000 && hw.rx_hz == 146550000);
	req(RREQ_PTT, 1);
	CHECK(sm.view.vfo && hw.tx_hz == 146550000 && sm.view.scan == SCAN_DUAL);
	req(RREQ_PTT, 0);
	CHECK(wait_on(far, 2500) && sm.view.scan == SCAN_DUAL);
	dual_stop();
	CHECK(sm.view.scan == SCAN_OFF && sm.view.vfo);

	// The stop resume mode doesn't end dual watch on a signal; it holds as carrier
	settings(set_resume_stop);
	req(RREQ_VFO, 0);
	req(RREQ_ZONE, 0);
	dual(home, far, 0);
	signal_on(0, 445900000, 30, no_tone);
	CHECK(wait_on(far, 500));
	run(1000);
	CHECK(sm.view.scan == SCAN_DUAL && sm.view.scan_phase == SCAN_PH_HOLD && on_ref(far));
	hw.sig[0].hz = 0;
	dual_stop();
	settings(set_resume_carrier);

	// DMR: the reply window after a call (a private one here) holds the selected channel; on the other one the
	// watch goes on
	const radio_dual_ref_t dmr = { false, 0, 5 };
	signal_on(0, 438500000, 30, no_tone);
	dual(dmr, home, 0);
	CHECK(wait_on(dmr, 500));
	lc_private = true;
	hear_call(9996543, 1, 1, false);
	CHECK(sm.view.dmr.state == RDMR_RX && sm.view.scan_phase == SCAN_PH_HOLD);
	hear_call(9996543, 1, 2, true);
	lc_private = false;
	hw.sig[0].hz = 0;
	CHECK(sm.view.dmr.reply_active);
	run(4000);
	CHECK(on_ref(dmr) && sm.view.dmr.reply_active);
	dual(dmr, home, 1);		// Home selected: the reply window no longer holds the DMR channel
	CHECK(wait_on(home, 2500));
	dual_stop();

	// Monitor with B (FM) selected and the receiver on A (DMR): the squelch opens on B, not digital monitor on A, and
	// the watch waits there while the key is held, then goes on
	dual(dmr, far, 1);
	CHECK(wait_on(dmr, 2500));
	bool latch = sm.hear_all_latch;
	req(RREQ_MONITOR, 1);
	CHECK(on_ref(far) && sm.view.monitor && sm.view.scan == SCAN_DUAL);
	run(3000);
	CHECK(on_ref(far) && sm.view.monitor && sm.view.scan_phase == SCAN_PH_PAUSED && hw.audio);
	req(RREQ_MONITOR, 0);
	CHECK(!sm.view.monitor && sm.hear_all_latch == latch);
	CHECK(wait_on(dmr, 2500) && sm.view.scan == SCAN_DUAL);
	// Already on the selected channel: it stays there
	CHECK(wait_on(far, 2500));
	req(RREQ_MONITOR, 1);
	run(2000);
	CHECK(on_ref(far) && sm.view.monitor);
	req(RREQ_MONITOR, 0);
	dual_stop();

	// Changes for now stay with their channel while the receiver hops: B's bandwidth (a retuning change: the UI starts
	// the watch again), and power and squelch asked for with the receiver on the other channel go to the selected one
	req(RREQ_ZONE, 0);
	dual(home, far, 1);
	CHECK(wait_on(far, 2500));
	uint8_t bw = sm.view.ch.bw == RADIO_BW_25K ? RADIO_BW_12K5 : RADIO_BW_25K;
	req(RREQ_BANDWIDTH, bw);
	CHECK(on_ref(far) && sm.view.ch.bw == bw && (sm.view.temp & RADIO_TEMP_BW));
	dual(home, far, 1);
	CHECK(sm.view.scan == SCAN_DUAL);
	CHECK(wait_on(home, 2500));
	uint8_t pw = sm.view.power;
	req(RREQ_POWER, 1);
	CHECK(on_ref(far) && sm.view.ch.bw == bw && sm.view.power != pw && sm.view.scan == SCAN_DUAL);
	uint8_t far_pw = sm.view.power;
	CHECK(wait_on(home, 2500) && sm.view.power == pw && sm.view.temp == 0);
	dual(home, far, 0);
	CHECK(wait_on(far, 2500));
	uint8_t sq = sm.view.squelch;
	req(RREQ_SQUELCH, sq > 0 ? -1 : 1);
	CHECK(on_ref(home) && sm.view.squelch != sq && sm.view.temp == RADIO_TEMP_SQUELCH);
	uint8_t home_sq = sm.view.squelch;
	for (int i = 0; i < 3; i++) {
		CHECK(wait_on(far, 2500) && sm.view.ch.bw == bw && sm.view.power == far_pw);
		CHECK(sm.view.temp == (RADIO_TEMP_BW | RADIO_TEMP_POWER) && sm.view.squelch == sq);
		CHECK(wait_on(home, 2500) && sm.view.squelch == home_sq && sm.view.temp == RADIO_TEMP_SQUELCH);
	}
	// Stopped by the user: the selected channel keeps its changes for now, the other's are gone
	dual_stop();
	CHECK(on_ref(home) && sm.view.temp == RADIO_TEMP_SQUELCH);
	dual(home, far, 0);
	CHECK(wait_on(far, 2500) && sm.view.temp == 0 && sm.view.ch.bw != bw);
	// The same for a stop over the debug link (the UI asks for nothing after it)
	dual(home, far, 1);
	req(RREQ_POWER, 1);
	CHECK(on_ref(far) && (sm.view.temp & RADIO_TEMP_POWER));
	CHECK(wait_on(home, 2500));
	req(RREQ_SCAN, RSCAN_STOP);
	CHECK(sm.view.scan != SCAN_DUAL);
	dual(home, far, 0);
	CHECK(wait_on(far, 2500) && sm.view.temp == 0);
	// A new channel in a pane doesn't inherit the old one's
	dual(home, far, 1);
	req(RREQ_POWER, 1);
	CHECK(on_ref(far) && (sm.view.temp & RADIO_TEMP_POWER));
	dual(home, other, 1);
	dual(home, far, 1);
	CHECK(wait_on(far, 2500) && sm.view.temp == 0);
	// Talkaround stays with its channel over the hops, and so does a tone chosen for now under it (radio-features.md
	// 6.3)
	chans[8].tx_hz = 440900000;
	dual(home, other, 1);
	dual(home, far, 1);
	CHECK(wait_on(far, 2500) && sm.view.split_ok);
	req(RREQ_SPLIT, RADIO_SPLIT_TALKAROUND);
	subtone_t t885 = { TONE_CTCSS, 885 };
	req(RREQ_TONE, radio_tone_arg(RADIO_TONE_TX, t885));
	CHECK(on_ref(far) && sm.view.split == RADIO_SPLIT_TALKAROUND && sm.view.ch.tx_tone.value == 885);
	dual(home, far, 1);
	for (int i = 0; i < 2; i++) {
		CHECK(wait_on(home, 2500) && sm.view.split == RADIO_SPLIT_OFF);
		CHECK(wait_on(far, 2500) && sm.view.split == RADIO_SPLIT_TALKAROUND && sm.view.ch.tx_hz == 445900000);
		CHECK(sm.view.ch.tx_tone.type == TONE_CTCSS && sm.view.ch.tx_tone.value == 885);
	}
	chans[8].tx_hz = chans[8].rx_hz;	// the channel made simplex meanwhile: no split comes back on it
	CHECK(wait_on(home, 2500));
	CHECK(wait_on(far, 2500) && !sm.view.split_ok && sm.view.split == RADIO_SPLIT_OFF);
	dual_stop();
	req(RREQ_CLEAR_TEMP, 0);
	dual(home, other, 1);
	dual(home, far, 1);
	CHECK(wait_on(far, 2500) && sm.view.temp == 0 && !sm.view.temporary);
	// A talk target for now on the DMR channel, chosen while the receiver is on the other: set there, kept over hops
	dual(dmr, home, 0);
	CHECK(wait_on(home, 2500));
	req(RREQ_DMR_TARGET, 2345);
	CHECK(on_ref(dmr) && sm.view.dmr.target_manual && sm.view.dmr.target_id == 2345);
	CHECK(wait_on(home, 2500) && wait_on(dmr, 2500));
	CHECK(sm.view.dmr.target_manual && sm.view.dmr.target_id == 2345);
	dual_stop();
}

// Dual watch on one receiver, the wait after a signal (dual_delay_ms): the receiver stays for the reply and looks at the
// other channel in between. A signal there is shown (view.dual_busy), never played or held, until the wait ends
static void set_dual_delay_3s(radio_settings_t *s) { s->dual_delay_ms = 3000; }
static void set_dual_delay_0(radio_settings_t *s) { s->dual_delay_ms = 0; }

// The wait after a call on far ends: how often the receiver looked at home, and whether it played or held there
static void dual_wait_watch(radio_dual_ref_t home, uint32_t ms, int *looks, bool *played, bool *held)
{
	bool was = false;
	*looks = 0;
	*played = *held = false;
	for (uint32_t t = 0; t < ms; t += 25) {
		run(25);
		bool here = on_ref(home);
		*looks += here && !was;
		*played |= here && (hw.audio || sm.view.state == RS_RX);
		*held |= here && sm.view.scan_phase == SCAN_PH_HOLD;
		was = here;
	}
}

// A call on far (445.900): held and played there, then it ends
static bool far_call(radio_dual_ref_t far)
{
	signal_on(0, 445900000, 30, no_tone);
	for (int t = 0; t < 160 && !(on_ref(far) && sm.view.scan_phase == SCAN_PH_HOLD); t++) {
		run(25);
	}
	bool ok = on_ref(far) && sm.view.scan_phase == SCAN_PH_HOLD && hw.audio;
	run(100);
	hw.sig[0].hz = 0;
	return ok;
}

// Dual watch is always carrier: with Scan resume Time and a short hold, a long call on one channel keeps the watch
// there (it doesn't move on after the hold), started after the choice as at a restart
static void test_dual_resume_time(void)
{
	start();
	add(8, "Far", 445900000, RADIO_MODE_FM);
	memset(&zone2, 0, sizeof(zone2));
	strcpy(zone2.name, "Far zone");
	zone2.count = 1;
	zone2.channels[0] = 8;
	nzones = 2;
	const radio_dual_ref_t home = { false, 0, 0 }, far = { false, 1, 0 };
	scan_resume_set = SCAN_RESUME_TIME;
	scan_hold_set = 3;
	settings(set_scan_resume_hold);
	dual(home, far, 0);
	CHECK(sm.scan.kind == SCAN_DUAL && sm.scan.cfg.resume == SCAN_RESUME_CARRIER &&
	      sm.scan.cfg.delay_ms == RADIO_DUAL_DELAY_MS);
	signal_on(0, 146520000, 30, no_tone);
	CHECK(wait_on(home, 500));
	for (int i = 0; i < 40 && sm.view.scan_phase != SCAN_PH_HOLD; i++) {
		run(25);
	}
	CHECK(on_ref(home) && sm.view.scan_phase == SCAN_PH_HOLD);
	bool left = false;
	for (int i = 0; i < 180; i++) {	// 4.5 s of the call, past the 3 s hold
		run(25);
		left |= !on_ref(home);
	}
	CHECK(!left && on_ref(home) && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.scan == SCAN_DUAL);
	hw.sig[0].hz = 0;
	dual_stop();
}

static void test_dual_wait(void)
{
	start();
	add(8, "Far", 445900000, RADIO_MODE_FM);
	memset(&zone2, 0, sizeof(zone2));
	strcpy(zone2.name, "Far zone");
	zone2.count = 1;
	zone2.channels[0] = 8;
	nzones = 2;
	const radio_dual_ref_t home = { false, 0, 0 }, far = { false, 1, 0 };
	int looks;
	bool played, held;
	CHECK(sm.set.dual_delay_ms == RADIO_DUAL_DELAY_MS && sm.set.dual_delay_ms == 1000);

	// A call on far (B) ends while home (A, selected) has a signal: the looks find it, show it, don't play it
	dual(home, far, 0);
	// The scan delay is not dual watch's: a change leaves the watch's wait as it is
	scan_delay_set = 500;
	settings(set_scan_delay);
	CHECK(sm.scan.kind == SCAN_DUAL && sm.scan.cfg.delay_ms == RADIO_DUAL_DELAY_MS && sm.set.scan_delay_ms == 500);
	// Nor are scan resume and hold: a signal holds dual watch, never ends it, and stays while it lasts
	scan_resume_set = SCAN_RESUME_STOP;
	scan_hold_set = 3;
	settings(set_scan_resume_hold);
	CHECK(sm.scan.kind == SCAN_DUAL && sm.scan.cfg.resume == SCAN_RESUME_CARRIER);
	signal_on(0, 445900000, 30, no_tone);
	CHECK(wait_on(far, 500));
	run(300);
	CHECK(on_ref(far) && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.dual_busy == 0);
	signal_on(1, 146520000, 30, no_tone);
	hw.sig[0].hz = 0;
	dual_wait_watch(home, 900, &looks, &played, &held);
	CHECK(looks >= 2 && !played && !held && sm.view.dual_busy == 1);
	CHECK(sm.view.scan == SCAN_DUAL && sm.view.scan_phase == SCAN_PH_RESUME && on_ref(far));
	// The wait ends: the watch goes to home, which holds and plays; the mark goes
	run(300);
	CHECK(on_ref(home) && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.state == RS_RX && hw.audio);
	CHECK(sm.view.dual_busy == 0);
	hw.sig[1].hz = 0;

	// Home quiet: the looks find nothing, and no mark
	CHECK(far_call(far));
	dual_wait_watch(home, 900, &looks, &played, &held);
	CHECK(looks >= 2 && sm.view.dual_busy == 0 && on_ref(far));

	// A mark from one look goes at the next look that hears nothing
	CHECK(far_call(far));
	signal_on(1, 146520000, 30, no_tone);
	for (int t = 0; t < 40 && sm.view.dual_busy == 0; t++) {
		run(25);
	}
	CHECK(sm.view.dual_busy == 1);
	hw.sig[1].hz = 0;
	for (int t = 0; t < 40 && sm.view.dual_busy != 0 && sm.view.scan_phase == SCAN_PH_RESUME; t++) {
		run(25);
	}
	CHECK(sm.view.dual_busy == 0);

	// The reply on far during the wait: back there within a look, held and played
	CHECK(far_call(far));
	for (int t = 0; t < 40 && on_ref(far); t++) {
		run(25);	// to the first look
	}
	CHECK(on_ref(home) && !hw.audio);
	signal_on(0, 445900000, 30, no_tone);
	run(300);
	CHECK(on_ref(far) && sm.view.scan_phase == SCAN_PH_HOLD && sm.view.state == RS_RX && hw.audio);
	hw.sig[0].hz = 0;

	// PTT during a look: transmits on the selected channel (home here), the look is over
	CHECK(far_call(far));
	for (int t = 0; t < 40 && on_ref(far); t++) {
		run(25);
	}
	CHECK(on_ref(home));
	req(RREQ_PTT, 1);
	CHECK(on_ref(home) && sm.view.state == RS_TX && hw.tx_hz == 146520000);
	run(500);
	req(RREQ_PTT, 0);
	// The wait after it is home's: the looks are at far
	dual_wait_watch(far, 800, &looks, &played, &held);
	CHECK(looks >= 1 && !held && on_ref(home) && sm.view.scan_phase == SCAN_PH_RESUME);

	// The setting: 3 s waits longer, with more looks
	settings(set_dual_delay_3s);
	CHECK(far_call(far));
	dual_wait_watch(home, 2700, &looks, &played, &held);
	CHECK(looks >= 7 && !played && !held && sm.view.scan_phase == SCAN_PH_RESUME);	// still waiting (maybe in a look)
	// 0: no wait, no looks: the watch goes on at once
	settings(set_dual_delay_0);
	CHECK(far_call(far));
	CHECK(wait_on(home, 200) && sm.view.scan_phase == SCAN_PH_LISTEN);
	dual_stop();
	CHECK(sm.view.scan == SCAN_OFF && sm.view.dual_busy == 0);

	// Stored with the settings (page 1), and read back: 0 is kept as 0, the default for a store without it
	settings_t st;
	settings_read(&st);
	CHECK(st.rs_dual_delay == 1);
	settings(set_dual_delay_3s);
	settings_read(&st);
	CHECK(st.rs_dual_delay == 31);
	radio_sm_init(&sm, now);
	CHECK(sm.set.dual_delay_ms == 3000);
	st.rs_dual_delay = 0;
	settings_t *w = settings_begin();
	w->rs_dual_delay = 0;
	settings_end(now);
	radio_sm_init(&sm, now);
	CHECK(sm.set.dual_delay_ms == RADIO_DUAL_DELAY_MS);
}

// A reply that opens the squelch on the poll before a look is due holds the receiver: the look must not retune away from
// it before scan_poll sees the reception (from lyra XE1POC's fork, CREDITS.md). Checked at the first look and a later one
static void test_dual_fm_reply_before_look(void)
{
	for (uint8_t revisit = 0; revisit < 2; revisit++) {
		start();
		add(8, "Far", 445900000, RADIO_MODE_FM);
		memset(&zone2, 0, sizeof(zone2));
		strcpy(zone2.name, "Far zone");
		zone2.count = 1;
		zone2.channels[0] = 8;
		nzones = 2;
		const radio_dual_ref_t home = { false, 0, 0 }, far = { false, 1, 0 };
		dual(home, far, 0);
		CHECK(far_call(far));
		if (revisit) {
			CHECK(wait_on(home, 500));
			CHECK(wait_on(far, 500));
		}
		// To the poll after which a look is one poll away
		bool edge = false;
		for (uint32_t elapsed = 0; elapsed < 500; elapsed += RADIO_POLL_MS) {
			uint32_t tuned_age = now - sm.scan.tuned_ms, phase_age = now - sm.scan.phase_ms;
			uint32_t age = tuned_age < phase_age ? tuned_age : phase_age;
			edge = on_ref(far) && !sm.dual_peek && sm.scan.phase == SCAN_PH_RESUME &&
			       age + 2u * RADIO_POLL_MS == sm.scan.cfg.dwell_ms;
			if (edge)
				break;
			run(RADIO_POLL_MS);
		}
		CHECK(edge);
		signal_on(0, 445900000, 30, no_tone);
		run(RADIO_POLL_MS);
		CHECK(on_ref(far) && sm.view.state == RS_RX && hw.audio);
		int rx_calls = hw.rx_calls;
		for (uint32_t elapsed = 0; elapsed < 500; elapsed += RADIO_POLL_MS) {
			run(RADIO_POLL_MS);
			CHECK(on_ref(far) && sm.view.state == RS_RX && hw.audio && !sm.dual_peek);
		}
		CHECK(hw.rx_calls == rx_calls && sm.scan.phase == SCAN_PH_HOLD);
		hw.sig[0].hz = 0;
		CHECK(wait_on(home, 500));
		dual_stop();
	}
}

// Squelch 0 plays noise with no carrier: only a real reply stops the looks, noise alone does not
static void test_dual_fm_open_squelch_wait(void)
{
	const radio_dual_ref_t home = { false, 0, 0 }, other = { false, 0, 4 };
	for (uint8_t carrier = 0; carrier < 2; carrier++) {
		start();
		dual(home, other, 0);
		req(RREQ_SQUELCH, -RADIO_SQUELCH_MAX);
		CHECK(on_ref(home) && sm.view.squelch == 0);
		req(RREQ_PTT, 1);
		run(300);
		CHECK(sm.view.state == RS_TX);
		req(RREQ_PTT, 0);
		if (carrier)
			signal_on(0, 146520000, 30, no_tone);
		run(RADIO_POLL_MS);
		CHECK(on_ref(home) && sm.view.squelch == 0 && sm.view.state == RS_RX && hw.audio);
		if (carrier) {
			int rx_calls = hw.rx_calls;
			run(500);
			CHECK(on_ref(home) && hw.audio && sm.scan.phase == SCAN_PH_HOLD && !sm.dual_peek);
			CHECK(hw.rx_calls == rx_calls);
		} else {
			CHECK(wait_on(other, 500));
			CHECK(sm.dual_peek && sm.scan.phase == SCAN_PH_RESUME);
			CHECK(wait_on(home, 500) && sm.view.squelch == 0);
		}
		dual_stop();
	}
	req(RREQ_SQUELCH, RADIO_SQUELCH_DEFAULT);
}

// A look at a DMR channel in the wait after a call: a receiver whose noise reading stays up on a DMR signal shows it
// by its strength only. The look counts the strength too, as a scan stop does, so the channel shows Busy
static void test_dual_digital_busy(void)
{
	start();
	const radio_dual_ref_t home = { false, 0, 0 }, dmr = { false, 0, 5 };
	dual(home, dmr, 0);
	CHECK(wait_on(home, 500));
	signal_on(0, 146520000, 30, no_tone);
	run(300);
	CHECK(on_ref(home) && sm.view.scan_phase == SCAN_PH_HOLD);
	signal_on(1, 438500000, 120, no_tone);	// the noise reading doesn't drop; the strength (-80 dBm) rises
	hw.sig[1].tdma = true;
	hw.sig[0].hz = 0;
	CHECK(wait_on(dmr, 500) && sm.dual_peek);
	CHECK(wait_on(home, 300) && sm.view.scan_phase == SCAN_PH_RESUME);
	CHECK(sm.view.dual_busy == 2);
	// Gone: the next look clears the mark
	hw.sig[1].hz = 0;
	CHECK(wait_on(dmr, 300) && sm.dual_peek);
	CHECK(wait_on(home, 300) && sm.view.dual_busy == 0);
	dual_stop();
}

// Dual watch keeps the DMR reply window (scan_reply_leave): it holds the selected channel, where PTT talks, for as
// long as it runs, and the watch goes on to the other channel only after it
static void test_dual_reply_window_kept(void)
{
	skip_reply_s = 10;
	skip_delay_ms = 30000;
	start();
	all_dmr();
	chans[6].listen_list = 1;			// position 5 also hears talk group 99
	settings(set_skip_reply);
	const radio_dual_ref_t dmr = { false, 0, 5 }, pos6 = { false, 0, 6 };	// both CC 1, TS 1, TG 9
	dual(dmr, pos6, 0);
	CHECK(wait_on(dmr, 500));
	signal_on(0, 438500000, 30, no_tone);
	hear_call(99, 1, 2, true);
	hw.sig[0].hz = 0;
	run(20);
	CHECK(sm.view.scan == SCAN_DUAL && sm.view.dmr.reply_active && sm.view.dmr.target_id == 99);
	bool held = true;
	for (int i = 0; i < 320; i++) {			// 8 s of the 10 s window
		run(25);
		held = held && on_ref(dmr) && sm.view.dmr.reply_active && sm.view.dmr.target_id == 99;
	}
	CHECK(held && sm.view.scan == SCAN_DUAL);
	CHECK(wait_on(pos6, 5000) && !sm.view.dmr.reply_active);	// over: the watch goes on
	dual_stop();
}

// What the debug link sends during the watch (radio-features.md 2.1): a position, a zone or a frequency acts on the
// selected channel; a scan stop ends the watch and says so (view.dual_stops), so the UI doesn't start it again
// One receiver: a DMR call that starts during a look at the other channel is not played (no voice, no RX) and the
// look ends on time. A watch stopped during a look leaves DMR voice playing again
static void test_dual_look_mutes_dmr(void)
{
	start();
	const radio_dual_ref_t home = { false, 0, 0 }, dmr = { false, 0, 5 };
	uint8_t lc[9];
	mk_lc(lc, 9, 9995555);
	dual(home, dmr, 0);
	CHECK(wait_on(home, 500));
	signal_on(0, 146520000, 30, no_tone);
	run(300);
	hw.sig[0].hz = 0;
	CHECK(wait_on(dmr, 500) && sm.dual_peek);
	run(25);
	burst_lc(lc, 1, false);
	burst_voice(0, 1, NULL);
	run(25);
	bool pcm = aud.pcm, rx = sm.view.state == RS_RX;
	for (uint8_t b = 1; b < 6 && on_ref(dmr); b++) {
		burst_voice(b, 1, b == 5 ? lc : NULL);
		run(20);
		pcm |= aud.pcm;
		rx |= sm.view.state == RS_RX && on_ref(dmr);
	}
	CHECK(!pcm);	// no voice from a call during a look
	CHECK(!rx);	// nor a reception
	CHECK(wait_on(home, 500) && !sm.dual_peek && sm.view.scan == SCAN_DUAL);
	// stopped during the next look: the watch is over, and a DMR call plays
	CHECK(wait_on(dmr, 500) && sm.dual_peek);
	dual_stop();
	req(RREQ_ZONE_POS, 5);
	CHECK(sm.view.ch.mode == RADIO_MODE_DMR && sm.view.scan == SCAN_OFF);
	signal_on(0, 438500000, 30, no_tone);
	hear_call(9, 1, 1, false);
	CHECK(aud.pcm && sm.view.state == RS_RX);	// DMR voice is not left muted
	hw.sig[0].hz = 0;
}

static void test_dual_requests(void)
{
	start();
	add(8, "Far", 445900000, RADIO_MODE_FM);
	memset(&zone2, 0, sizeof(zone2));
	strcpy(zone2.name, "Far zone");
	zone2.count = 2;
	zone2.channels[0] = 8;
	zone2.channels[1] = 5;
	nzones = 2;
	const radio_dual_ref_t home = { false, 0, 0 }, far = { false, 1, 0 };

	// B selected in the other zone, the receiver on A: a position is B's zone's
	req(RREQ_ZONE_POS, 0);
	dual(home, far, 1);
	CHECK(wait_on(home, 1500));
	req(RREQ_ZONE_POS, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_index == 1 && sm.view.zone_pos == 1);

	// A zone: from the selected channel, to that zone's first channel
	req(RREQ_ZONE, 0);
	dual(home, far, 1);
	CHECK(wait_on(home, 1500));
	req(RREQ_ZONE, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_index == 1 && sm.view.zone_pos == 0);

	// A frequency with the other channel on a VFO: the selected one gets the VFO the other isn't on
	req(RREQ_VFO_SET, 146000000);
	uint8_t other_vfo = sm.view.vfo_index;
	req(RREQ_VFO, 0);
	req(RREQ_ZONE, 0);
	const radio_dual_ref_t v = { true, 0, other_vfo };
	dual(home, v, 0);
	CHECK(sm.view.scan == SCAN_DUAL);
	req(RREQ_VFO_SET, 145000000);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.vfo && sm.view.vfo_index != other_vfo && sm.view.ch.rx_hz == 145000000);
	CHECK(sm.vfo_other.ch.rx_hz == 146000000);	// the other channel's VFO kept its frequency
	req(RREQ_VFO, 0);
	req(RREQ_ZONE, 0);

	// A scan stop ends the watch on the selected channel and counts it
	uint8_t stops = sm.view.dual_stops;
	dual(home, far, 1);
	CHECK(wait_on(home, 1500));
	req(RREQ_SCAN, RSCAN_STOP);
	CHECK(sm.view.scan == SCAN_OFF && on_ref(far) && sm.view.dual_stops == (uint8_t)(stops + 1u));
	// ... the UI's own stop (RREQ_DUAL) and a channel change don't count
	dual(home, far, 0);
	dual_stop();
	dual(home, far, 0);
	req(RREQ_CH_STEP, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.dual_stops == (uint8_t)(stops + 1u));
	// ... nor does a stop with no watch running
	req(RREQ_SCAN, RSCAN_STOP);
	CHECK(sm.view.dual_stops == (uint8_t)(stops + 1u));
	// Cancel ends it too (on the selected channel)
	dual(home, far, 1);
	CHECK(wait_on(home, 1500));
	req(RREQ_SCAN, RSCAN_CANCEL);
	CHECK(sm.view.scan == SCAN_OFF && on_ref(far) && sm.view.dual_stops == (uint8_t)(stops + 2u));
}

// A second receiver (board.rx2): the main one stays on the selected channel, the second has the other; it falls back to
// alternating while the second one is down or won't take its channel
static struct {
	bool up, refuse, deaf, on, audio;	// deaf: takes settings but never says it's on them
	bool active;
	bool sense;				// it only senses its channel (rx2_status_t.sense)
	rx2_tune_t t;
	int tunes, stops;
} r2;
static bool r2_tune(const rx2_tune_t *t)
{
	if (!r2.up || r2.refuse) {
		return false;
	}
	if (!r2.on || memcmp(&r2.t, t, sizeof(*t)) != 0) {
		r2.tunes++;
	}
	r2.t = *t;
	r2.on = true;
	return true;
}
static void r2_stop(void) { r2.on = false; r2.audio = false; r2.stops++; }
static void r2_status(rx2_status_t *st)
{
	memset(st, 0, sizeof(*st));
	st->up = r2.up;
	st->tuned = r2.up && r2.on && !r2.deaf;
	st->active = st->tuned && r2.active;
	st->heard = st->active && r2.audio && !r2.sense;
	st->sense = r2.sense;
	st->rssi_dbm = -80;
}
static void r2_audio(bool on) { r2.audio = on; }
static const hal_rx2_t fake_rx2 = { .tune = r2_tune, .stop = r2_stop, .status = r2_status, .audio = r2_audio };

static void test_dual_rx2(void)
{
	start();
	memset(&r2, 0, sizeof(r2));
	r2.up = true;
	board.rx2 = &fake_rx2;
	const radio_dual_ref_t home = { false, 0, 0 }, tone = { false, 0, 1 }, other = { false, 0, 4 };
	const radio_dual_ref_t dmr = { false, 0, 5 };

	// Start: the main receiver on the selected channel, the second on the other, and they stay there
	dual(home, tone, 0);
	CHECK(sm.view.scan == SCAN_DUAL && sm.view.rx2 && on_ref(home) && r2.on && r2.tunes == 1);
	CHECK(r2.t.rx_hz == 146940000 && r2.t.mode == RADIO_MODE_FM && r2.t.rx_tone.type == TONE_CTCSS &&
	      r2.t.rx_tone.value == 1000 && r2.t.squelch == sm.view.squelch);
	int rx = hw.rx_calls;
	bool moved = false;
	for (int i = 0; i < 200; i++) {
		run(25);
		moved |= !on_ref(home);
	}
	CHECK(!moved && hw.rx_calls == rx && sm.view.scan == SCAN_DUAL);
	CHECK(r2.tunes == 1);		// sent again every 2 s, but nothing changed

	// Audio: the second receiver has the speaker while the selected channel is quiet; a signal there takes it
	r2.active = true;
	run(50);
	CHECK(r2.audio);
	signal_on(0, 146520000, 30, no_tone);
	run(200);
	CHECK(sm.view.state == RS_RX && hw.audio && !r2.audio && on_ref(home));
	hw.sig[0].hz = 0;
	run(300);
	CHECK(r2.audio && !hw.audio);
	// ... and PTT mutes it; the transmission is on the selected channel, with no retune
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && hw.tx_hz == 146520000 && !r2.audio && sm.view.scan == SCAN_DUAL && r2.on);
	req(RREQ_PTT, 0);
	run(100);
	CHECK(r2.audio && on_ref(home) && sm.view.rx2);
	r2.active = false;

	// A new selection swaps the receivers' channels
	dual(home, tone, 1);
	CHECK(on_ref(tone) && r2.t.rx_hz == 146520000 && sm.view.rx2 && sm.dual_at == 1);
	// A new pair
	dual(other, tone, 1);
	CHECK(on_ref(tone) && r2.t.rx_hz == 145500000);

	// DMR on the second receiver: color code, timeslot, our ID, the talk group
	dual(dmr, home, 1);
	CHECK(on_ref(home) && r2.t.mode == RADIO_MODE_DMR && r2.t.rx_hz == 438500000 && r2.t.color_code == 1 &&
	      r2.t.timeslot == 1 && r2.t.own_id == 9996543 && r2.t.talk_group == 9);

	// It goes down: the main receiver alternates; back up, it is given the channel again within the retry time
	dual(home, tone, 0);
	r2.up = false;
	r2.on = false;
	run(100);
	CHECK(!sm.view.rx2 && sm.view.scan == SCAN_DUAL);
	CHECK(wait_on(tone, 1000) && wait_on(home, 1000));
	r2.up = true;
	int tunes = r2.tunes;
	run(RADIO_RX2_RETRY_MS + 200);
	CHECK(sm.view.rx2 && r2.on && r2.tunes == tunes + 1 && on_ref(home));

	// It refuses the channel: alternating at once
	r2.refuse = true;
	dual(home, other, 0);
	CHECK(!sm.view.rx2 && sm.view.scan == SCAN_DUAL);
	CHECK(wait_on(other, 1000));
	r2.refuse = false;
	run(RADIO_RX2_RETRY_MS + 200);
	CHECK(sm.view.rx2 && on_ref(home));

	// It takes the settings but never says it's on them: alternating after RADIO_RX2_TUNE_MS
	r2.deaf = true;
	dual(home, tone, 0);
	CHECK(sm.view.rx2);
	run(RADIO_RX2_TUNE_MS - 200);
	CHECK(sm.view.rx2 && on_ref(home));
	run(400);
	CHECK(!sm.view.rx2 && sm.view.scan == SCAN_DUAL);
	CHECK(wait_on(tone, 1000));
	r2.deaf = false;

	// The watch ends: the second receiver stops, audio off
	int stops = r2.stops;
	run(RADIO_RX2_RETRY_MS + 200);
	CHECK(sm.view.rx2);
	r2.active = true;
	run(100);
	CHECK(r2.audio);
	dual_stop();
	CHECK(sm.view.scan == SCAN_OFF && !sm.view.rx2 && r2.stops == stops + 1 && !r2.on && !r2.audio);

	// A user channel change ends it too
	dual(home, tone, 0);
	CHECK(sm.view.rx2);
	req(RREQ_CH_STEP, 1);
	CHECK(sm.view.scan == SCAN_OFF && !sm.view.rx2 && !r2.on);
	r2.active = false;
	board.rx2 = NULL;
}

// A second receiver that only senses its DMR channel (rx2_status_t.sense): on its carrier, with the selected channel
// quiet, the main receiver goes there to decode, holds the call, and comes back after the wait
static void test_dual_rx2_sense(void)
{
	start();
	memset(&r2, 0, sizeof(r2));
	r2.up = true;
	r2.sense = true;
	board.rx2 = &fake_rx2;
	const radio_dual_ref_t home = { false, 0, 0 }, dmr = { false, 0, 5 };
	dual(dmr, home, 1);
	CHECK(sm.view.rx2 && on_ref(home) && r2.on && r2.t.mode == RADIO_MODE_DMR);
	bool moved = false;
	for (int i = 0; i < 80; i++) {
		run(25);
		moved |= !on_ref(home);
	}
	CHECK(!moved);

	// A call there: the main receiver goes, plays it and holds it
	signal_on(0, 438500000, 30, no_tone);
	hw.sig[0].tdma = true;
	memset(&air, 0, sizeof(air));
	air.on = true;
	air.hz = 438500000;
	air.t0 = now + 100;
	air.dst = 9;
	air.lc_at = 1;
	r2.active = true;
	uint32_t went = 0, played = 0, t0 = now;
	for (int i = 0; i < 160; i++) {
		run(25);
		if (went == 0 && on_ref(dmr)) {
			went = now - t0;
		}
		if (played == 0 && on_ref(dmr) && sm.view.dmr.state == RDMR_RX) {
			played = now - t0;
		}
	}
	CHECK(went != 0 && went <= 100 && played != 0 && on_ref(dmr) && sm.view.rx2 &&
	      sm.view.scan_phase == SCAN_PH_HOLD && sm.view.dmr.state == RDMR_RX);
	// It ends: back on the selected channel after the wait
	air.on = false;
	hw.sig[0].hz = 0;
	r2.active = false;
	CHECK(wait_on(home, RADIO_DUAL_DELAY_MS + 3000));
	CHECK(sm.view.rx2 && sm.view.scan == SCAN_DUAL);

	// The selected channel has a signal: it keeps the main receiver
	signal_on(0, 146520000, 30, no_tone);
	hw.sig[0].tdma = false;
	run(300);
	CHECK(sm.view.state == RS_RX && on_ref(home));
	r2.active = true;
	moved = false;
	for (int i = 0; i < 40; i++) {
		run(25);
		moved |= !on_ref(home);
	}
	CHECK(!moved);
	hw.sig[0].hz = 0;

	// A carrier with no call for us: one look, and the next only after RADIO_RX2_RELOOK_MS
	int looks = 0;
	bool was = false;
	for (uint32_t t = 0; t < RADIO_RX2_RELOOK_MS; t += 25) {
		run(25);
		looks += on_ref(dmr) && !was;
		was = on_ref(dmr);
	}
	CHECK(looks == 1 && on_ref(home));
	// ... or once its carrier dropped and came back
	r2.active = false;
	run(100);
	r2.active = true;
	CHECK(wait_on(dmr, 200));
	CHECK(wait_on(home, 4000));

	// A look that played a call: the next goes at once, though the carrier stayed up (a repeater's hang, the reply)
	r2.active = false;
	run(100);
	signal_on(0, 438500000, 30, no_tone);
	hw.sig[0].tdma = true;
	memset(&air, 0, sizeof(air));
	air.on = true;
	air.hz = 438500000;
	air.t0 = now + 100;
	air.dst = 9;
	air.lc_at = 1;
	r2.active = true;
	CHECK(wait_on(dmr, 200));
	bool call = false;
	for (int i = 0; i < 80; i++) {
		run(25);
		call |= on_ref(dmr) && sm.view.dmr.state == RDMR_RX;
	}
	CHECK(call);
	air.on = false;
	hw.sig[0].hz = 0;
	CHECK(wait_on(home, RADIO_DUAL_DELAY_MS + 3000));
	CHECK(wait_on(dmr, 200));
	CHECK(wait_on(home, 4000));

	dual_stop();
	r2.active = false;
	board.rx2 = NULL;
}

// Talking on either channel when the second receiver only receives (radio-features.md 2.2): PTT always goes out on the
// selected channel, where the main receiver already is, and the second receiver is never asked to transmit (hal_rx2_t
// has no transmit call). A new selection, the user's or talk back's after a call on the other channel, moves the main
// receiver there and gives the second the old one. With the second receiver down, the main one alternates (2.1) and
// PTT still goes out on the selected channel
static void test_dual_rx2_talk(void)
{
	start();
	chans[2].tx_hz = 146340000;	// Tone: a repeater pair, so its transmit frequency is its own
	memset(&r2, 0, sizeof(r2));
	r2.up = true;
	board.rx2 = &fake_rx2;
	const radio_dual_ref_t home = { false, 0, 0 }, tone = { false, 0, 1 };

	dual(home, tone, 0);
	CHECK(sm.view.rx2 && on_ref(home) && r2.t.rx_hz == 146940000);

	// A call on the second receiver's channel: it has the speaker while the selected channel is quiet
	r2.active = true;
	run(100);
	CHECK(r2.audio && !hw.audio && on_ref(home));
	// The call ends and the selection moves to its channel (talk back, or the user): the main receiver retunes there
	// and the second receiver gets the old channel
	r2.active = false;
	run(100);
	int rx = hw.rx_calls;
	dual(home, tone, 1);
	CHECK(on_ref(tone) && hw.rx_calls > rx && hw.rx_hz == 146940000 && sm.view.rx2);
	CHECK(r2.on && r2.t.rx_hz == 146520000);
	// PTT answers there, on that channel's transmit frequency. The second receiver is muted and stays on its channel
	r2.active = true;
	run(100);
	CHECK(r2.audio);
	int tunes = r2.tunes, stops = r2.stops;
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && hw.tx_hz == 146340000 && !r2.audio && r2.on && r2.t.rx_hz == 146520000);
	run(1000);
	CHECK(sm.view.state == RS_TX && !r2.audio && r2.tunes == tunes && r2.stops == stops && sm.view.rx2);
	req(RREQ_PTT, 0);
	run(100);
	CHECK(sm.view.state != RS_TX && on_ref(tone) && r2.audio && sm.view.rx2 && r2.t.rx_hz == 146520000);
	r2.active = false;
	run(100);

	// The selection goes back (talk back's time is up): the receivers swap again and PTT goes out on the first channel
	dual(home, tone, 0);
	CHECK(on_ref(home) && r2.t.rx_hz == 146940000 && sm.view.rx2);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && hw.tx_hz == 146520000);
	req(RREQ_PTT, 0);
	run(100);

	// The second receiver goes down with the other channel selected: the main receiver alternates, and PTT taken
	// while it is on the first channel goes back to the selected one
	dual(home, tone, 1);
	CHECK(sm.view.rx2 && on_ref(tone));
	r2.up = false;
	r2.on = false;
	run(100);
	CHECK(!sm.view.rx2 && sm.view.scan == SCAN_DUAL);
	CHECK(wait_on(home, 1500));
	req(RREQ_PTT, 1);
	CHECK(on_ref(tone) && sm.view.state == RS_TX && hw.tx_hz == 146340000 && sm.view.scan == SCAN_DUAL);
	req(RREQ_PTT, 0);
	// ... and a new selection while it alternates: PTT on the first channel
	dual(home, tone, 0);
	CHECK(wait_on(tone, 2500));
	req(RREQ_PTT, 1);
	CHECK(on_ref(home) && sm.view.state == RS_TX && hw.tx_hz == 146520000);
	req(RREQ_PTT, 0);
	// Back up: it has the other channel again
	r2.up = true;
	run(RADIO_RX2_RETRY_MS + 200);
	CHECK(sm.view.rx2 && on_ref(home) && r2.on && r2.t.rx_hz == 146940000);
	dual_stop();
	CHECK(!sm.view.rx2 && !r2.on);
	board.rx2 = NULL;
}
#else
// Without it: the debug link's dual watch in the current zone, which PTT ends as any scan; radio_req_dual does nothing
static void test_dual_watch(void)
{
	start();
	req(RREQ_VFO_SET, 146520000);
	req(RREQ_VFO_SWAP, 0);
	CHECK(sm.view.vfo && sm.view.ch.rx_hz == 146520000);
	req(RREQ_VFO, 0);
	req(RREQ_ZONE_POS, 0);
	radio_dual_ref_t a = { false, 0, 0 }, b = { false, 0, 4 };
	req2(RREQ_DUAL, (int32_t)radio_dual_arg(&a, true), radio_dual_arg(&b, false));
	CHECK(sm.view.scan == SCAN_OFF);
	req2(RREQ_SCAN, RSCAN_DUAL, 4);
	CHECK(sm.view.scan == SCAN_DUAL);
	for (int i = 0; i < 40 && sm.view.zone_pos != 4; i++) {
		run(25);
	}
	CHECK(sm.view.zone_pos == 4);
	req(RREQ_PTT, 1);		// still searching: back to the start channel, the watch ends
	CHECK(sm.view.scan == SCAN_OFF && sm.view.zone_pos == 0 && hw.tx_hz == 146520000);
	req(RREQ_PTT, 0);
}
#endif

static void test_tot_and_beeps(void)
{
	start();
	// The codeplug's TOT (30 s on Last), the warning 10 s before with a beep on its own stream
	req(RREQ_ZONE_POS, 6);
	CHECK(sm.view.tot_s == 30);
	req(RREQ_ZONE_POS, 0);
	CHECK(sm.view.tot_s == 180);
	req(RREQ_ZONE_POS, 6);
	beep_stats_t b0, b1;
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(19900);
	CHECK(sm.view.state == RS_TX && !sm.view.tot_warning);
	run(200);
	beep_get_stats(&b1);
	CHECK(sm.view.tot_warning && b1.played == b0.played + 1 && aud.starts >= 1);
	run(10000);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_TIMEOUT && !sm.view.tot_warning);
	beep_get_stats(&b0);
	CHECK(b0.played == b1.played + 1);	// the deny beep
	req(RREQ_PTT, 0);
	run(500);
	CHECK(!aud.streaming);			// the own stream stopped after the beeps
	// Settings: the default TOT for "default" channels follows, the warning can be off
	settings(set_tot);
	req(RREQ_ZONE_POS, 0);
	CHECK(sm.view.tot_s == 60);
	// Key beeps only when enabled
	beep_get_stats(&b0);
	req(RREQ_BEEP, BEEP_KEY);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played);
	req(RREQ_BEEP, BEEP_ERROR);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played + 1);
	// A beep for later (the debug link's delay, a speaker test): nothing now, once when its time comes, and a second
	// request before then replaces the first
	run(500);
	beep_get_stats(&b0);
	req2(RREQ_BEEP, BEEP_TX_DENY, 3000);
	req2(RREQ_BEEP, BEEP_ERROR, 2000);
	run(1900);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played);
	run(200);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played + 1);
	run(3000);
	beep_get_stats(&b0);
	CHECK(b0.played == b1.played);
}

static void set_tot(radio_settings_t *s) { s->tot_s = 60; s->tot_warn_s = 0; s->key_beep = false; }

// On DMR the warning beep (tx_timer, from the PTT press) and the call stack's cut count from the same moment: with a
// talk permit hold before keying, the cut still comes tot_warn_s after the warning, within one superframe (the
// last one, started before the time-out). Before RadioFoundry #1550's time-out rework the stack counted from its voice
// start and cut at the next boundary after that, later by the hold plus up to a superframe
static void set_tot15_warn5(radio_settings_t *s) { s->tot_s = 15; s->tot_warn_s = 5; }

static void test_dmr_tot_warning(void)
{
	beep_stats_t b0, b1;
	uint32_t caps = board.caps, ptt_at, warn_at = 0, cut_at = 0;

	board.caps |= CAP_BEEP_NOT_ON_AIR;	// the talk permit plays in a hold before keying
	start();
	settings(set_tot15_warn5);
	req(RREQ_ZONE_POS, 5);
	run(50);
	CHECK(sm.view.ch.mode == RADIO_MODE_DMR && sm.view.tot_s == 15);
	ptt_at = now;
	req(RREQ_PTT, 1);
	run(10);
	CHECK(sm.view.dmr.state == RDMR_TX_PERMIT);
	run(700);
	CHECK(sm.view.dmr.state == RDMR_TX);
	beep_get_stats(&b0);
	while (now - ptt_at < 17000u && !cut_at) {
		run(5);
		beep_get_stats(&b1);
		if (!warn_at && b1.played != b0.played) {
			warn_at = now;
			CHECK(b1.last == BEEP_TOT_WARN && sm.view.tot_warning);
		}
		for (unsigned i = 0; i < sim.air_count && !cut_at; i++)
			if (sim.air[i].kind == DMR_BURST_TERMINATOR_LC)
				cut_at = now;
	}
	printf("# DMR TOT: warning %u ms after PTT, terminator %u ms after the warning\n", warn_at - ptt_at,
	       cut_at - warn_at);
	CHECK(warn_at != 0 && cut_at != 0 && warn_at - ptt_at >= 10000u && warn_at - ptt_at < 10000u + 30u);
	CHECK(cut_at - warn_at + 30u >= 5000u && cut_at - warn_at <= 5000u + 360u + 30u);
	run(500);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_TIMEOUT);
	req(RREQ_PTT, 0);
	run(1000);
	board.caps = caps;
}

// A beep's peak sample: the error beep (400 Hz, 150 ms) played out on its own stream
static int beep_peak(void)
{
	req(RREQ_BEEP, BEEP_ERROR);
	int peak = 0;
	for (int i = 0; i < 12 && aud.cb != NULL; i++) {
		aud.cb(mic, spk, NULL);
		for (int k = 0; k < AUDIO_BLOCK_SAMPLES; k++) {
			int v = spk[k] < 0 ? -spk[k] : spk[k];
			peak = v > peak ? v : peak;
		}
	}
	run(500);	// the own stream stops
	return peak;
}

static uint8_t soft_vol = 255;
static void r_volume(uint8_t percent) { soft_vol = percent; }
static int8_t p_no_knob(void) { return -1; }
static void set_beep_80(radio_settings_t *s) { s->beep_level = 80; }

// A test after a DMR transmission resets the audio mux: the voice stream still running from that call must not be
// left holding the zeroed HAL (a NULL stop in the next start(), when the beep tests ran after a DMR test)
static void test_mux_reset_after_dmr(void)
{
	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	CHECK(sm.view.ch.mode == RADIO_MODE_DMR);
	req(RREQ_PTT, 1);
	run(2000);
	req(RREQ_PTT, 0);
	run(1000);
	CHECK(ambeVoiceStreaming());	// the stream stays up while the channel is DMR
	mux_reset();
	CHECK(!ambeVoiceStreaming());
	start();
	req(RREQ_ZONE_POS, 6);
	run(100);
	CHECK(sm.view.state == RS_IDLE && !ambeVoiceStreaming());
}

// Beeps follow the soft volume up to beep_level (radio_beep_level), unless the board's volume already scales the PCM
// path (volume_pcm), and radios without the hook (an analog knob) keep beep_level as it is
static void test_beep_follows_volume(void)
{
	CHECK(radio_beep_level(50, -1) == 50 && radio_beep_level(50, 100) == 50 && radio_beep_level(50, 50) == 50);
	CHECK(radio_beep_level(50, 25) == 25 && radio_beep_level(50, 0) == 0 && radio_beep_level(0, 80) == 0);

	mux_reset();	// an earlier test's stream may still count as running
	start();
	req(RREQ_ZONE_POS, 6);	// FM: the beep starts its own stream
	int analog = beep_peak();	// no volume hook: beep_level 50 whatever the volume
	CHECK(analog > 7000 && analog <= 8100);

	hal_radio_t soft_radio = fake_radio;
	hal_power_t soft_power = fake_power;
	soft_radio.volume = r_volume;
	soft_power.volume = p_no_knob;
	board.radio = &soft_radio;
	board.power = &soft_power;
	mux_reset();
	start();
	req(RREQ_ZONE_POS, 6);
	settings(set_beep_80);
	req(RREQ_VOLUME, RADIO_VOLUME_MAX / 4);	// 25 %
	run(100);
	CHECK(soft_vol == 25);
	int quiet = beep_peak();
	CHECK(quiet > 3500 && quiet <= 4100);	// level 25
	req(RREQ_VOLUME, RADIO_VOLUME_MAX);
	run(100);
	int loud = beep_peak();
	CHECK(soft_vol == 100 && loud > 11500 && loud <= 12900);	// capped at beep_level 80
	beep_stats_t b0, b1;
	req(RREQ_VOLUME, 0);
	run(100);
	beep_get_stats(&b0);
	req(RREQ_BEEP, BEEP_ERROR);
	beep_get_stats(&b1);
	CHECK(soft_vol == 0 && b1.played == b0.played);	// muted: no beep
	run(500);

	soft_radio.volume_pcm = true;	// the board's volume reaches the beeps itself
	req(RREQ_VOLUME, RADIO_VOLUME_MAX / 4);
	run(100);
	int pcm = beep_peak();
	CHECK(pcm > 11500 && pcm <= 12900);
	req(RREQ_VOLUME, RADIO_VOLUME_MAX);
	run(100);
	pcm = beep_peak();
	CHECK(pcm > 11500 && pcm <= 12900);	// no volume_db10: the beep follows the volume to the top

	board.radio = &fake_radio;
	board.power = &fake_power;
}

// A beep's peak, with the level the board's volume had while it played (vol_during, -1 if it changed meanwhile) and
// once it is over (vol_after)
static int beep_peak_vol(int *vol_during, int *vol_after)
{
	req(RREQ_BEEP, BEEP_ERROR);
	*vol_during = soft_vol;		// before the beep's first block
	int peak = 0;
	for (int i = 0; i < 12 && aud.cb != NULL; i++) {
		aud.cb(mic, spk, NULL);
		for (int k = 0; k < AUDIO_BLOCK_SAMPLES; k++) {
			int v = spk[k] < 0 ? -spk[k] : spk[k];
			peak = v > peak ? v : peak;
		}
		run(20);
		if (soft_vol != *vol_during) {
			*vol_during = -1;
		}
	}
	run(500);	// the own stream stops
	*vol_after = soft_vol;
	return peak;
}

// The HR_C6000 boards' curve (radio_uvf.c): 0..100 % over gain steps -31..+31, the speaker level of each step measured
static const int16_t t_gain_db10[63] = {
	-243, -235, -227, -219, -211, -203, -195, -188, -180,
	-172, -164, -156, -148, -141, -133, -125, -117, -109,
	-101, -93, -86, -78, -70, -62, -54, -47, -39,
	-31, -23, -16, -8, 0, 9, 16, 24, 32,
	40, 48, 55, 62, 70, 78, 86, 93, 101,
	108, 116, 123, 131, 139, 146, 154, 162, 169,
	179, 186, 193, 201, 208, 216, 223, 231, 238,
};
static int16_t r_volume_db10(uint8_t percent) { return t_gain_db10[(int)percent * 62 / 100]; }

// The level a beep at level should have at percent: softer by the table's gain over the cap step's, at least 1
static int beep_level_expected(int level, uint8_t percent)
{
	int d = r_volume_db10(percent) - r_volume_db10(radio_volume_percent(RADIO_BEEP_VOLUME_STEP));
	if (d <= 0) {
		return level;
	}
	int v = (int)lround(level * pow(10.0, -d / 200.0));
	return v < 1 ? 1 : v;
}

// On a radio whose volume scales the PCM path, beeps stop getting louder above RADIO_BEEP_VOLUME_STEP: each beep's
// samples are softer by the gain the board's curve (volume_db10) adds over that step's. The board's volume never
// changes for a beep, so voice never dips, and steps up to the cap play beep_level as before
static void test_beep_volume_cap(void)
{
	CHECK(radio_beep_pcm_level(60, -40, -40) == 60 && radio_beep_pcm_level(60, -100, -40) == 60);
	CHECK(radio_beep_pcm_level(60, 0, -40) == 38);		// 4 dB down
	CHECK(radio_beep_pcm_level(100, 160, -40) == 10);	// 20 dB down
	CHECK(radio_beep_pcm_level(100, -35, -40) == 94);	// 0.5 dB down
	CHECK(radio_beep_pcm_level(60, 310, -40) == 1);		// 35 dB
	CHECK(radio_beep_pcm_level(0, 310, -40) == 0);
	CHECK(radio_beep_pcm_level(255, 0, -40) == 161);	// the top of uint8_t: no overflow on the way

	hal_radio_t pcm_radio = fake_radio;
	hal_power_t soft_power = fake_power;
	pcm_radio.volume = r_volume;
	pcm_radio.volume_pcm = true;
	pcm_radio.volume_db10 = r_volume_db10;
	soft_power.volume = p_no_knob;
	board.radio = &pcm_radio;
	board.power = &soft_power;
	mux_reset();
	start();
	req(RREQ_ZONE_POS, 6);
	settings(set_beep_80);
	CHECK(radio_volume_percent(RADIO_BEEP_VOLUME_STEP) == 44);
	int during, after;
	// Steps 1 to the cap: beep_level 80 as it is, the volume left alone
	for (uint8_t step = 1; step <= RADIO_BEEP_VOLUME_STEP; step++) {
		req(RREQ_VOLUME, step);
		run(100);
		int v = radio_volume_percent(step);
		int pk = beep_peak_vol(&during, &after);
		CHECK(during == v && after == v && pk > 11500 && pk <= 12900);
	}
	// Above it, every step: the volume still left alone, the beep's peak the table's level (AMP_PER_LEVEL 160)
	for (uint8_t step = RADIO_BEEP_VOLUME_STEP + 1; step <= RADIO_VOLUME_MAX; step++) {
		req(RREQ_VOLUME, step);
		run(100);
		int v = radio_volume_percent(step);
		int lv = beep_level_expected(80, (uint8_t)v);
		CHECK(lv < 80);
		int pk = beep_peak_vol(&during, &after);
		CHECK(during == v && after == v);
		CHECK(pk > lv * 160 * 9 / 10 && pk <= lv * 160 + 20);
	}
	// The top step against the cap step: 26.9 dB, level 80 -> 4
	CHECK(beep_level_expected(80, 100) == 4);
	// Volume 0 stays 0: no beep, nothing sent
	req(RREQ_VOLUME, 0);
	run(100);
	beep_peak_vol(&during, &after);
	CHECK(during == 0 && after == 0);

	board.radio = &fake_radio;
	board.power = &fake_power;
}

// An analog knob the MCU only reads (no volume hook, hal_power_t.volume gives its position) with the knob's gain
// curve (volume_db10): the knob scales the beep in the speaker path, so the core softens the beep past the cap step's
// position by the gain the knob adds there; up to the cap, beep_level as it is
static int8_t knob_pos = -1;
static int8_t p_knob(void) { return knob_pos; }

static void test_beep_knob_cap(void)
{
	hal_radio_t knob_radio = fake_radio;
	hal_power_t knob_power = fake_power;
	knob_radio.volume_db10 = r_volume_db10;
	knob_power.volume = p_knob;
	board.radio = &knob_radio;
	board.power = &knob_power;
	mux_reset();
	start();
	req(RREQ_ZONE_POS, 6);
	settings(set_beep_80);
	knob_pos = -1;			// not read yet: beep_level
	run(100);
	int pk = beep_peak();
	CHECK(pk > 11500 && pk <= 12900);
	knob_pos = 30;			// under the cap step's 44 %
	run(100);
	pk = beep_peak();
	CHECK(pk > 11500 && pk <= 12900);
	knob_pos = 100;
	run(100);
	int lv = beep_level_expected(80, 100);
	pk = beep_peak();
	CHECK(pk > lv * 160 * 9 / 10 && pk <= lv * 160 + 20);
	knob_radio.volume_db10 = NULL;	// no curve: beep_level at any position
	pk = beep_peak();
	CHECK(pk > 11500 && pk <= 12900);
	knob_pos = -1;
	board.radio = &fake_radio;
	board.power = &fake_power;
}

// rx_open (hal_radio_t): receive audio from a signal, which a board's backlight follows (#544). A beep alone, with no
// carrier, never sets it; an open FM squelch and a DMR call do, and it clears when they end
static int rx_open_calls;
static bool rx_open_on;
static bool rx_open_audio_at;	// the FM speaker path when rx_open last changed: closed at both edges
static void r_rx_open(bool on) { rx_open_on = on; rx_open_audio_at = hw.audio; rx_open_calls++; }

static void test_rx_open(void)
{
	hal_radio_t open_radio = fake_radio;
	open_radio.rx_open = r_rx_open;
	board.radio = &open_radio;
	rx_open_calls = 0;
	rx_open_on = true;
	start();
	CHECK(rx_open_calls == 1 && !rx_open_on);	// the first state goes to the board
	// FM, squelch closed: a key beep plays PCM without opening receive audio
	beep_stats_t b0, b1;
	beep_get_stats(&b0);
	req(RREQ_BEEP, BEEP_KEY);
	bool during = rx_open_on;
	run(500);
	beep_get_stats(&b1);
	CHECK(b1.played > b0.played && !during && !rx_open_on && rx_open_calls == 1);
	// FM squelch opens: on, a beep over the open audio changes nothing, and it closes with the squelch
	signal_on(0, 146520000, 30, no_tone);
	run(100);
	CHECK(sm.view.state == RS_RX && hw.audio && rx_open_on && rx_open_calls == 2);
	CHECK(!rx_open_audio_at);	// on before the speaker opens
	req(RREQ_BEEP, BEEP_KEY);
	run(500);
	CHECK(rx_open_on && rx_open_calls == 2);
	hw.sig[0].hz = 0;
	run(1000);
	CHECK(sm.view.state != RS_RX && !hw.audio && !rx_open_on && rx_open_calls == 3);
	CHECK(!rx_open_audio_at);	// off after the speaker closes
	// The monitor: on, then off
	req(RREQ_MONITOR, 1);
	run(100);
	CHECK(rx_open_on);
	req(RREQ_MONITOR, 0);
	run(100);
	CHECK(!rx_open_on);
	// Transmitting is the board's own (tx()), not receive audio
	req(RREQ_PTT, 1);
	run(100);
	CHECK(sm.view.state == RS_TX && !rx_open_on);
	req(RREQ_PTT, 0);
	run(500);
	CHECK(!rx_open_on);
	// DMR: a call plays, then ends
	signal_on(0, 438500000, 30, no_tone);
	req(RREQ_ZONE_POS, 5);
	run(100);
	CHECK(!rx_open_on);
	hear_call(9, 1, 1, false);
	CHECK(sm.view.dmr.state == RDMR_RX && rx_open_on);
	hear_call(9, 1, 0, true);
	run(1000);
	CHECK(sm.view.dmr.state == RDMR_IDLE && !rx_open_on);
	hw.sig[0].hz = 0;

	board.radio = &fake_radio;
}

static void set_bcl_carrier(radio_settings_t *s) { s->bcl = RADIO_BCL_CARRIER; }
static void set_bcl_tone(radio_settings_t *s) { s->bcl = RADIO_BCL_WRONG_TONE; }
static void set_inhibit(radio_settings_t *s) { s->tx_inhibit = true; }
static void clear_inhibit(radio_settings_t *s) { s->tx_inhibit = false; }

static void test_vfo_scan_tx_checks(void)
{
	const uint32_t rx = 173975000, tx = 174000000, stop = 173987500;
	start();
	req(RREQ_VFO_SET, rx);
	req(RREQ_VFO_TX, tx);
	settings(set_inhibit);
	req2(RREQ_SCAN_VFO, rx, tx);
	req(RREQ_PTT, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.ch.tx_hz == tx && sm.view.tx_deny == TXDENY_INHIBIT && hw.tx_calls == 0);
	req(RREQ_PTT, 0);
	settings(clear_inhibit);

	// A supported RX range can have TX disabled by the active band table.
	static const band_t listen_bands[] = { { 136000000, 174000000, false }, { 400000000, 480000000, true } };
	board.bands = listen_bands;
	req2(RREQ_SCAN_VFO, rx, tx);
	req(RREQ_PTT, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.ch.tx_hz == tx && sm.view.tx_deny == TXDENY_BAND && hw.tx_calls == 0);
	req(RREQ_PTT, 0);
	board.bands = bands;

	settings(set_bcl_carrier);
	signal_on(0, stop, 30, no_tone);
	req2(RREQ_SCAN_VFO, rx, tx);
	for (int i = 0; i < 40 && sm.view.scan_phase != SCAN_PH_HOLD; i++) {
		run(25);
	}
	CHECK(sm.view.scan_phase == SCAN_PH_HOLD);
	req(RREQ_PTT, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.ch.tx_hz == stop && sm.view.tx_deny == TXDENY_BUSY && hw.tx_calls == 0);
	req(RREQ_PTT, 0);

	chans[1].rx_hz = rx;
	chans[1].tx_hz = tx;
	chans[1].rx_only = true;
	req(RREQ_VFO, 0);
	req(RREQ_VFO_COPY, 0);
	CHECK(sm.view.vfo && sm.view.ch.rx_only);
	req2(RREQ_SCAN_VFO, rx, tx);
	req(RREQ_PTT, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.ch.tx_hz == tx && sm.view.tx_deny == TXDENY_RX_ONLY && hw.tx_calls == 0);
	req(RREQ_PTT, 0);

	// PTT while searching after a wrap keeps the existing CTCSS match for wrong-tone BCL.
	start();
	settings(set_bcl_tone);
	req(RREQ_VFO_SET, rx);
	req(RREQ_VFO_TX, tx);
	const subtone_t wanted = { TONE_CTCSS, 1000 };
	req(RREQ_TONE, radio_tone_arg(RADIO_TONE_RX, wanted));
	signal_on(0, rx, 30, wanted);
	req2(RREQ_SCAN_VFO, rx, tx);
	for (int i = 0; i < 40 && sm.view.ch.rx_hz != rx; i++) {
		run(25);
	}
	CHECK(sm.view.scan == SCAN_VFO && sm.view.ch.rx_hz == rx && sm.view.ch.tx_hz == rx);
	run(50);
	CHECK(sm.view.scan_phase == SCAN_PH_LISTEN && sm.view.state == RS_RX && sm.view.tone_ok);
	req(RREQ_PTT, 1);
	CHECK(sm.view.scan == SCAN_OFF && sm.view.state == RS_TX && hw.tx_hz == tx);
	req(RREQ_PTT, 0);
}

// A DMR call that plays: PTT refused as busy is quiet (no deny tone, no call end tone), the call plays on
static void test_dmr_busy_quiet(void)
{
	start();
	signal_on(0, 438500000, 30, no_tone);
	req(RREQ_ZONE_POS, 5);
	run(100);
	hear_call(9, 1, 1, false);
	CHECK(sm.view.dmr.state == RDMR_RX);
	beep_stats_t b0, b1;
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	hear_call(9, 1, 1, false);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_BUSY);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played);
	req(RREQ_PTT, 0);
	hear_call(9, 1, 1, false);
	CHECK(sm.view.dmr.state == RDMR_RX);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played);
	hear_call(9, 1, 0, true);
	run(1000);
	CHECK(sm.view.dmr.state == RDMR_IDLE);
	hw.sig[0].hz = 0;
}

static void test_bcl_inhibit(void)
{
	start();
	settings(set_bcl_carrier);
	signal_on(0, 146520000, 30, no_tone);
	run(100);
	CHECK(sm.view.state == RS_RX && hw.audio);
	beep_stats_t b0, b1;
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_BUSY && hw.tx_calls == 0);
	// A busy refusal is quiet and the call plays on through it, and after PTT is let go
	run(200);
	beep_get_stats(&b1);
	CHECK(hw.audio && b1.played == b0.played && sm.view.state == RS_TX_DENIED);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_RX && hw.audio);
	// The call ends while PTT is held: its audio stops then, the refusal stays until the release
	req(RREQ_PTT, 1);
	CHECK(sm.view.tx_deny == TXDENY_BUSY && hw.audio);
	hw.sig[0].hz = 0;
	run(300);
	CHECK(sm.view.state == RS_TX_DENIED && !hw.audio);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_IDLE && !hw.audio);
	run(100);
	// The squelch holds open a little above the line it opens at. A reception whose last noise reading is in
	// between is still a busy channel
	hw.sig[0].hz = 146520000;
	run(100);
	hw.sig[0].noise = (uint8_t)(radio_squelch_open_below(sm.view.squelch) + 1);
	run(200);
	CHECK(sm.view.state == RS_RX && hw.audio);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_BUSY && hw.tx_calls == 0 && hw.audio);
	run(100);
	beep_get_stats(&b1);
	CHECK(hw.audio && b1.played == b0.played);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_RX && hw.audio);
	hw.sig[0].hz = 0;
	hw.sig[0].noise = 30;
	run(300);
	CHECK(sm.view.state == RS_IDLE);
	// Squelch level 0 is always open: it is no sign of a carrier, the noise reading alone decides
	uint8_t sq = sm.view.squelch;
	int keyed = hw.tx_calls;
	req(RREQ_SQUELCH, -9);
	run(100);
	CHECK(sm.view.squelch == 0 && sm.view.state == RS_RX);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && hw.tx_calls == keyed + 1);
	req(RREQ_PTT, 0);
	run(600);
	req(RREQ_SQUELCH, sq);
	run(300);
	CHECK(sm.view.squelch == sq && sm.view.state == RS_IDLE);
	// Inhibit takes priority even when carrier lockout would refuse an active reception
	signal_on(0, 146520000, 30, no_tone);
	run(100);
	CHECK(sm.view.state == RS_RX);
	settings(set_inhibit);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	CHECK(sm.view.tx_deny == TXDENY_INHIBIT && hw.tx_calls == keyed + 1);
	run(50);
	beep_get_stats(&b1);
	CHECK(b1.played > b0.played);
	req(RREQ_PTT, 0);
	hw.sig[0].hz = 0;
	run(600);
	settings(clear_inhibit);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX);
	req(RREQ_PTT, 0);
	// Wrong tone: our group (CTCSS 100.0) talking is fine to talk over... rather, only another group locks out
	settings(set_bcl_tone);
	req(RREQ_ZONE_POS, 1);
	signal_on(0, 146940000, 30, (subtone_t){ TONE_CTCSS, 1230 });
	run(400);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_BUSY && !hw.audio);
	// Nothing playing (the squelch stays shut on the wrong tone): the tone is the only sign of the refusal
	run(50);
	beep_get_stats(&b1);
	CHECK(b1.played > b0.played);
	req(RREQ_PTT, 0);
	hw.sig[0].tone = (subtone_t){ TONE_CTCSS, 1000 };
	run(400);
	CHECK(sm.view.state == RS_RX);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX);
	req(RREQ_PTT, 0);
	hw.sig[0].hz = 0;
	// Wrong-tone lockout allows PTT on a channel with no receive tone
	req(RREQ_ZONE_POS, 0);
	signal_on(0, 146520000, 30, no_tone);
	run(100);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX);
	req(RREQ_PTT, 0);
	hw.sig[0].hz = 0;
	// TX inhibit
	settings(set_inhibit);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_INHIBIT);
	req(RREQ_PTT, 0);
}

static void test_bcl_open_channel(void)
{
	start();
	chans[2].squelch = CODEPLUG_SQUELCH_OPEN;
	chans[2].rx_tone = no_tone;
	req(RREQ_ZONE_POS, 1);
	uint8_t line = radio_squelch_open_below(RADIO_SQUELCH_DEFAULT);
	signal_on(0, 146940000, line - 1, no_tone);
	run(100);
	CHECK(sm.view.squelch == 0 && sm.view.state == RS_RX && hw.audio);
	req(RREQ_PTT, 1);	// BCL Off allows a transmission even with a carrier
	CHECK(sm.view.state == RS_TX && hw.tx_calls == 1);
	req(RREQ_PTT, 0);
	run(600);

	settings(set_bcl_carrier);
	req(RREQ_PTT, 1);
	CHECK(sm.view.tx_deny == TXDENY_BUSY && hw.tx_calls == 1);
	req(RREQ_PTT, 0);
	hw.sig[0].noise = line;	// Open alone is not carrier. The default threshold excludes equality
	run(100);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && hw.tx_calls == 2);
	req(RREQ_PTT, 0);

	chans[5].rx_only = true;
	req(RREQ_ZONE_POS, 4);
	signal_on(0, 145500000, 30, no_tone);
	run(100);
	CHECK(sm.view.state == RS_RX && sm.view.ch.rx_only);
	req(RREQ_PTT, 1);
	CHECK(sm.view.tx_deny == TXDENY_RX_ONLY && hw.tx_calls == 2);
	req(RREQ_PTT, 0);
}

// The test TX limit (tx_limit.h): block refuses PTT as the inhibit does, a list lets only its frequencies key, off is
// no limit; the inhibit setting is never touched
static void test_tx_limit(void)
{
#if CONFIG_DEBUGLINK
	static const uint32_t pos0[] = { 146520000 }, many[TX_LIMIT_MAX + 1] = { 0 };
	tx_limit_info_t l;
	start();
	settings(set_bcl_carrier);
	signal_on(0, 146520000, 30, no_tone);
	run(100);
	CHECK(sm.view.state == RS_RX);
	CHECK(tx_limit_set(true, NULL, 0));
	tx_limit_get(&l, NULL, 0);
	uint32_t refused = l.refused;
	int calls = hw.tx_calls;
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_INHIBIT && hw.tx_calls == calls);
	tx_limit_get(&l, NULL, 0);
	CHECK(l.refused == refused + 1 && l.last_hz == 146520000);	// a refused PTT counts
	req(RREQ_PTT, 0);
	CHECK(!sm.set.tx_inhibit);
	hw.sig[0].hz = 0;
	run(300);
	CHECK(tx_limit_set(false, pos0, 1));
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && hw.tx_hz == 146520000);
	req(RREQ_PTT, 0);
	req(RREQ_ZONE_POS, 1);		// 146.940: not on the list
	calls = hw.tx_calls;
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_INHIBIT && hw.tx_calls == calls);
	req(RREQ_PTT, 0);
	CHECK(!tx_limit_set(false, many, TX_LIMIT_MAX + 1));	// too many: refused, the list stays
	tx_limit_get(&l, NULL, 0);
	CHECK(l.on && !l.block && l.n == 1);
	CHECK(tx_limit_set(false, NULL, 0));	// off
	tx_limit_get(&l, NULL, 0);
	CHECK(!l.on);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && hw.tx_hz == 146940000);
	req(RREQ_PTT, 0);
	req(RREQ_ZONE_POS, 0);
#endif
}

static void set_roger(radio_settings_t *s) { s->roger_beep = true; }

// The DCS turn-off tail (hal_radio_t.tx_tail): after PTT release (and after the roger beep), the carrier stays up
// RADIO_SUBTONE_TAIL_MS; PTT again cancels it and the transmission goes on; the time-out ends it
static void set_tot5(radio_settings_t *s) { s->tot_s = 5; s->tot_warn_s = 0; }

static void test_subtone_tail(void)
{
	start();
	// No tail (no DCS on the board's side): plain unkey
	req(RREQ_PTT, 1);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_IDLE && hw.tx_off_calls == 1 && hw.tail_starts == 0);
	hw.has_tail = true;
	req(RREQ_PTT, 1);
	run(500);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_TX && hw.tail_on && hw.tail_starts == 1 && hw.tx_off_calls == 1);
	radio_view_t shown = sm.view;
	radio_view_for_screen(&shown);
	CHECK(shown.state == RS_IDLE);	// the screen follows the key
	run(RADIO_SUBTONE_TAIL_MS - 50);
	CHECK(sm.view.state == RS_TX && hw.tail_on);
	run(100);
	CHECK(sm.view.state == RS_IDLE && !hw.tail_on && hw.tx_off_calls == 2);
	// Pressed again during the tail: the tail stops, the transmission goes on, and the next release tails again
	req(RREQ_PTT, 1);
	req(RREQ_PTT, 0);
	run(100);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && !hw.tail_on && hw.tx_off_calls == 2);
	run(1000);
	CHECK(sm.view.state == RS_TX);
	req(RREQ_PTT, 0);
	CHECK(hw.tail_on && hw.tail_starts == 3);
	run(RADIO_SUBTONE_TAIL_MS + 50);
	CHECK(sm.view.state == RS_IDLE && !hw.tail_on && hw.tx_off_calls == 3);
	// After the roger beep
	settings(set_roger);
	req(RREQ_PTT, 1);
	run(200);
	req(RREQ_PTT, 0);
	CHECK(sm.view.roger && !hw.tail_on);
	run(2 * RADIO_ROGER_STEP_MS + 20);
	CHECK(sm.view.state == RS_TX && !sm.view.roger && hw.tail_on && hw.tone_hz == 0);
	run(RADIO_SUBTONE_TAIL_MS + 50);
	CHECK(sm.view.state == RS_IDLE && !hw.tail_on && hw.tx_off_calls == 4);
	// The time-out during the tail (after the roger beep, still on) ends it with the transmission
	settings(set_tot5);
	req(RREQ_PTT, 1);
	run(4600);
	req(RREQ_PTT, 0);
	run(2 * RADIO_ROGER_STEP_MS + 20);
	CHECK(sm.view.state == RS_TX && hw.tail_on);
	run(250);
	CHECK(sm.view.state != RS_TX && !hw.tail_on && hw.tx_off_calls == 5);
	run(1000);
	CHECK(sm.view.state != RS_TX && hw.tx_off_calls == 5);
}

static void test_roger_burst(void)
{
	start();
	// No roger beep by default
	req(RREQ_PTT, 1);
	req(RREQ_PTT, 0);
	CHECK(hw.tx_off_calls == 1 && hw.tone_calls == 0);
	settings(set_roger);
	req(RREQ_PTT, 1);
	run(500);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_TX && sm.view.roger && hw.tone_hz == RADIO_ROGER_HZ1 && hw.tx_off_calls == 1);
	run(110);
	CHECK(hw.tone_hz == RADIO_ROGER_HZ2 && sm.view.state == RS_TX);
	run(100);
	CHECK(sm.view.state == RS_IDLE && !sm.view.roger && hw.tx_off_calls == 2 && hw.tone_hz == 0);
	// Pressed again during the roger beep: the transmission continues
	req(RREQ_PTT, 1);
	req(RREQ_PTT, 0);
	run(50);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && !sm.view.roger && hw.tone_hz == 0);
	run(500);
	CHECK(sm.view.state == RS_TX && hw.tx_off_calls == 2);
	req(RREQ_PTT, 0);
	run(300);
	CHECK(sm.view.state == RS_IDLE && hw.tx_off_calls == 3);
	// A board without tx_tone: plain unkey
	hw.has_tx_tone = false;
	req(RREQ_PTT, 1);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_IDLE && hw.tx_off_calls == 4);
	hw.has_tx_tone = true;

	// 1750 Hz burst from receive: keys up, sends the tone, unkeys on release with no roger beep
	int tx = hw.tx_calls;
	req(RREQ_TONE_BURST, 1);
	CHECK(sm.view.state == RS_TX && sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ && hw.tx_calls == tx + 1);
	run(1000);
	req(RREQ_TONE_BURST, 0);
	CHECK(sm.view.state == RS_IDLE && !sm.view.tone_burst && hw.tx_off_calls == 5 && hw.tone_hz == 0);
	// During PTT: the tone, then the microphone again, still on air
	req(RREQ_PTT, 1);
	req(RREQ_TONE_BURST, 1);
	CHECK(hw.tone_hz == RADIO_BURST_HZ);
	req(RREQ_TONE_BURST, 0);
	CHECK(sm.view.state == RS_TX && hw.tone_hz == 0);
	req(RREQ_PTT, 0);
	run(300);
	// PTT pressed during a burst takes over: releasing the burst keeps transmitting
	req(RREQ_TONE_BURST, 1);
	req(RREQ_PTT, 1);
	req(RREQ_TONE_BURST, 0);
	CHECK(sm.view.state == RS_TX);
	req(RREQ_PTT, 0);
	run(300);
	CHECK(sm.view.state == RS_IDLE);
	// A burst with a time limit and no "off" (the host went away): it unkeys by itself when the time is up
	int off = hw.tx_off_calls;
	req2(RREQ_TONE_BURST, 1, 2000);
	run(1800);
	CHECK(sm.view.state == RS_TX && sm.view.tone_burst);
	run(400);
	CHECK(sm.view.state == RS_IDLE && !sm.view.tone_burst && hw.tone_hz == 0 && hw.tx_off_calls == off + 1);
	req(RREQ_TONE_BURST, 0);	// the late "off": nothing more
	CHECK(sm.view.state == RS_IDLE && hw.tx_off_calls == off + 1);
	// The same during PTT: the tone ends, PTT keeps the transmission
	req(RREQ_PTT, 1);
	req2(RREQ_TONE_BURST, 1, 500);
	run(700);
	CHECK(sm.view.state == RS_TX && !sm.view.tone_burst && hw.tone_hz == 0);
	req(RREQ_PTT, 0);
	run(300);
	CHECK(sm.view.state == RS_IDLE);
	// The explicit debug-link request takes over the roger tail until burst off.
	req(RREQ_PTT, 1);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_TX && sm.view.roger && !sm.ptt);
	req(RREQ_TONE_BURST, 1);
	CHECK(sm.ptt && sm.burst_keyed && !sm.view.roger && sm.view.tone_burst);
	run(300);
	CHECK(sm.view.state == RS_TX && hw.tone_hz == RADIO_BURST_HZ);
	req(RREQ_TONE_BURST, 0);
	CHECK(sm.view.state == RS_IDLE && !sm.ptt && !sm.view.tone_burst && hw.tone_hz == 0);

	// Refused explicit bursts beep without keying: DMR, hotspot, no tone hook.
	hal_radio_t radio_no_tone = fake_radio;
	radio_no_tone.tx_tone = NULL;
	for (unsigned refusal = 0; refusal < 3; refusal++) {
		start();
		if (refusal == 0) {
			req(RREQ_ZONE_POS, 5);
			run(50);
		} else if (refusal == 1) {
			sm.hotspot = true;
		} else {
			board.radio = &radio_no_tone;
		}
		beep_reset_stats();
		req(RREQ_TONE_BURST, 1);
		beep_stats_t stats;
		beep_get_stats(&stats);
		CHECK(stats.played == 1 && hw.tx_calls == 0);
		CHECK(sm.view.state != RS_TX && !sm.view.tone_burst);
		CHECK(!sm.burst_timed && !sm.burst_held && sm.burst_ms == 0 && sm.burst_end_ms == 0);
		req(RREQ_TONE_BURST, 0);
		board.radio = &fake_radio;
	}
}

#if CONFIG_TONE_SEARCH
// Receive tone search (radio-features.md 2.3): the core steps the board's detector (rx_tone_test) through the tones
// while a carrier is heard, shows the result, and puts the channel's own RX tone back; PTT and a retune end it
static uint16_t r_rx_tone_test(const subtone_t *t)
{
	hw.rx_tone = *t;
	return 100;
}

static void test_tone_search(void)
{
	hal_radio_t ts_radio = fake_radio;
	ts_radio.rx_tone_test = r_rx_tone_test;
	start();
	// Without the board's flag: refused
	req(RREQ_TONE_SEARCH, RADIO_TONE_SEARCH_CTCSS);
	CHECK(sm.view.tone_search == TONE_SEARCH_IDLE);
	board.radio = &ts_radio;
	board.caps |= CAP_TONE_SEARCH;

	// Found: 123.0 Hz on the Home channel (no RX tone), then the detector is the channel's again
	req(RREQ_ZONE_POS, 0);
	run(100);
	req(RREQ_TONE_SEARCH, RADIO_TONE_SEARCH_CTCSS);
	CHECK(sm.view.tone_search == TONE_SEARCH_WAIT);
	run(500);
	CHECK(sm.view.tone_search == TONE_SEARCH_WAIT);		// nothing heard: nothing tried
	signal_on(0, 146520000, 30, (subtone_t){ TONE_CTCSS, 1230 });
	for (int i = 0; i < 2000 && sm.view.tone_search != TONE_SEARCH_FOUND; i++)
		run(25);
	CHECK(sm.view.tone_search == TONE_SEARCH_FOUND);
	CHECK(sm.view.tone_search_found.type == TONE_CTCSS && sm.view.tone_search_found.value == 1230);
	CHECK(hw.rx_tone.type == TONE_NONE);
	CHECK(!hw.audio);					// the speaker stayed closed while searching
	// Use for RX: a temporary RX tone
	req(RREQ_TONE_SEARCH, RADIO_TONE_SEARCH_USE);
	run(50);
	CHECK(sm.view.tone_search == TONE_SEARCH_IDLE);
	CHECK(sm.view.ch.rx_tone.type == TONE_CTCSS && sm.view.ch.rx_tone.value == 1230 && sm.view.temporary);

	// PTT ends a running search without keying up; the channel's tone goes back on the detector
	req(RREQ_TONE_SEARCH, RADIO_TONE_SEARCH_DCS);
	run(300);
	CHECK(sm.view.tone_search == TONE_SEARCH_CHECK);
	int tx = hw.tx_calls;
	req(RREQ_PTT, 1);
	CHECK(sm.view.tone_search == TONE_SEARCH_IDLE && hw.tx_calls == tx && sm.view.state != RS_TX);
	CHECK(hw.rx_tone.type == TONE_CTCSS && hw.rx_tone.value == 1230);
	req(RREQ_PTT, 0);

	// A retune ends it too
	req(RREQ_TONE_SEARCH, RADIO_TONE_SEARCH_CTCSS);
	run(100);
	CHECK(sm.view.tone_search != TONE_SEARCH_IDLE);
	req(RREQ_ZONE_POS, 4);
	run(50);
	CHECK(sm.view.tone_search == TONE_SEARCH_IDLE);
	// Not on DMR
	req(RREQ_ZONE_POS, 5);
	run(50);
	req(RREQ_TONE_SEARCH, RADIO_TONE_SEARCH_CTCSS);
	CHECK(sm.view.tone_search == TONE_SEARCH_IDLE);

	hw.sig[0].hz = 0;
	board.caps &= ~(uint32_t)CAP_TONE_SEARCH;
	board.radio = &fake_radio;
}
#endif

// A channel with its tone burst on: each PTT key-up opens with one timed burst, then the microphone (channel_t.tone_burst)
static void test_channel_burst(void)
{
	start();
	// Off (the default): PTT keys with no tone
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && !sm.view.tone_burst && hw.tone_hz == 0);
	req(RREQ_PTT, 0);
	run(300);
	CHECK(sm.view.state == RS_IDLE);

	chans[1].tone_burst = true;
	req(RREQ_ZONE_POS, 0);
	run(50);
	CHECK(sm.view.ch.tone_burst);
	int tx = hw.tx_calls;
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && sm.ptt && sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ && hw.tx_calls == tx + 1);
	CHECK(!sm.burst_keyed);	// the PTT owns the carrier, not the burst
	run(RADIO_BURST_MIN_MS - 20);
	CHECK(sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ);
	run(40);
	CHECK(sm.view.state == RS_TX && sm.ptt && !sm.view.tone_burst && hw.tone_hz == 0);	// the microphone follows
	run(2000);
	CHECK(sm.view.state == RS_TX && hw.tone_hz == 0);	// once per key-up
	req(RREQ_PTT, 0);
	run(300);
	CHECK(sm.view.state == RS_IDLE);
	// Released during the burst: unkeys at once, the tone with it
	req(RREQ_PTT, 1);
	run(100);
	CHECK(sm.view.tone_burst);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_IDLE && !sm.view.tone_burst && hw.tone_hz == 0 && !sm.burst_timed);
	run(300);
	// The next key-up has it again
	req(RREQ_PTT, 1);
	CHECK(sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ);
	req(RREQ_PTT, 0);
	run(300);
	// Talkaround and reverse leave the repeater: no access burst (radio-features.md 6.3)
	chans[1].tx_hz = 147120000;
	req(RREQ_ZONE_POS, 0);
	run(50);
	CHECK(sm.view.split_ok);
	for (uint8_t s = RADIO_SPLIT_TALKAROUND; s <= RADIO_SPLIT_REVERSE; s++) {
		req(RREQ_SPLIT, s);
		CHECK(sm.view.split == s);
		req(RREQ_PTT, 1);
		run(50);
		CHECK(sm.view.state == RS_TX && !sm.view.tone_burst && hw.tone_hz == 0);
		req(RREQ_PTT, 0);
		run(300);
	}
	req(RREQ_SPLIT, RADIO_SPLIT_OFF);
	req(RREQ_PTT, 1);
	CHECK(sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ);	// the repeater's own: the burst again
	req(RREQ_PTT, 0);
	run(300);
	chans[1].tx_hz = chans[1].rx_hz;
	req(RREQ_ZONE_POS, 0);
	run(50);

	// The tone refused: the error beep warns that the repeater may not open, and the PTT's transmission goes on
	hw.has_tx_tone = false;
	beep_stats_t b0, b1;
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && sm.ptt && !sm.view.tone_burst);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played + 1);
	req(RREQ_PTT, 0);
	run(300);
	hw.has_tx_tone = true;

	// Host audio (USRP): the host sends its own tones, so no burst over them
	tap_hw = (typeof(tap_hw)){ .ok = true };
	int16_t pcm[AUDIO_BLOCK_SAMPLES] = { 0 };
	req(RREQ_PTT, 2);
	CHECK(sm.view.state == RS_TX && sm.host_audio && !sm.view.tone_burst && hw.tone_hz == 0);
	for (int i = 0; i < 10; i++) {
		audio_mux_host_push(pcm, AUDIO_BLOCK_SAMPLES);
		run(20);
	}
	CHECK(sm.view.state == RS_TX && !sm.view.tone_burst && hw.tone_hz == 0);
	req(RREQ_PTT, 0);
	run(300);
	CHECK(sm.view.state == RS_IDLE);

	// Never on DMR, whatever the record holds
	chans[6].tone_burst = true;
	req(RREQ_ZONE_POS, 5);
	run(50);
	req(RREQ_PTT, 1);
	run(50);
	CHECK(!sm.view.tone_burst && hw.tone_hz == 0);
	req(RREQ_PTT, 0);
	run(1000);
	chans[1].tone_burst = chans[6].tone_burst = false;
}

// The side key owns a minimum duration; the debug link still has explicit on/off control.
static void test_burst_key(void)
{
	start();
	req(RREQ_TONE_BURST_KEY, 1);
	CHECK(sm.view.state == RS_TX && hw.tone_hz == 1750);
	run(100);
	req(RREQ_TONE_BURST_KEY, 0);
	run(RADIO_BURST_MIN_MS - 110);
	CHECK(sm.view.state == RS_TX && sm.view.tone_burst);
	run(10);
	CHECK(sm.view.state == RS_IDLE && !sm.view.tone_burst && hw.tone_hz == 0);
	CHECK(hw.tx_calls == 1 && hw.tx_off_calls == 1);

	req(RREQ_TONE_BURST_KEY, 1);
	run(3000);
	CHECK(sm.view.state == RS_TX && hw.tone_hz == 1750);
	req(RREQ_TONE_BURST_KEY, 0);
	CHECK(sm.view.state == RS_IDLE && hw.tone_hz == 0 && hw.tx_off_calls == 2);

	req(RREQ_PTT, 1);
	req(RREQ_TONE_BURST_KEY, 1);
	run(100);
	req(RREQ_TONE_BURST_KEY, 0);
	run(900);
	CHECK(sm.view.state == RS_TX && sm.ptt && hw.tone_hz == 0 && !sm.view.tone_burst);
	// Even with roger beep enabled, releasing PTT cuts a burst short and unkeys.
	settings(set_roger);
	req(RREQ_TONE_BURST_KEY, 1);
	run(100);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_IDLE && hw.tone_hz == 0 && !sm.burst_timed);
	req(RREQ_TONE_BURST_KEY, 0);
	run(1000);
	CHECK(sm.view.state == RS_IDLE);

	// Taking over a burst with PTT retains the mic after the minimum duration.
	req(RREQ_TONE_BURST_KEY, 1);
	req(RREQ_PTT, 1);
	req(RREQ_TONE_BURST_KEY, 0);
	run(1000);
	CHECK(sm.view.state == RS_TX && sm.ptt && hw.tone_hz == 0);
	req(RREQ_PTT, 0);
	run(300);

	// A burst during the roger beep takes ownership of the carrier and still unkeys.
	req(RREQ_PTT, 1);
	req(RREQ_PTT, 0);
	CHECK(sm.view.roger && !sm.ptt);
	req(RREQ_TONE_BURST_KEY, 1);
	CHECK(sm.burst_keyed && !sm.view.roger && hw.tone_hz == 1750);
	req(RREQ_TONE_BURST_KEY, 0);
	run(1000);
	CHECK(sm.view.state == RS_IDLE && hw.tone_hz == 0);

	// A board that refuses the tone must not leave a carrier keyed.
	hw.has_tx_tone = false;
	req(RREQ_TONE_BURST_KEY, 1);
	CHECK(sm.view.state == RS_IDLE && !sm.ptt && hw.tone_hz == 0);
	req(RREQ_TONE_BURST_KEY, 0);
	hw.has_tx_tone = true;

	req(RREQ_ZONE_POS, 5);
	run(50);
	beep_reset_stats();
	int tx = hw.tx_calls;
	req(RREQ_TONE_BURST_KEY, 1);
	beep_stats_t stats;
	beep_get_stats(&stats);
	CHECK(sm.view.ch.mode == RADIO_MODE_DMR && hw.tx_calls == tx && !sm.view.tone_burst);
	CHECK(stats.played == 1);
	CHECK(!sm.burst_timed && !sm.burst_held && sm.burst_ms == 0 && sm.burst_end_ms == 0);
	req(RREQ_TONE_BURST_KEY, 0);
}

static void test_burst_deadlines(void)
{
	// Every exit clears both clocks before a burst from the other source starts.
	for (unsigned side_key = 0; side_key <= 1; side_key++) {
		for (unsigned end = 0; end < 5; end++) {
			start();
			settings(set_tot5);
			uint8_t source = side_key ? RREQ_TONE_BURST_KEY : RREQ_TONE_BURST;
			req2(source, 1, end == 3 ? 10000 : 2000);
			run(100);
			CHECK(sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ);
			CHECK(side_key ? sm.burst_timed && sm.burst_end_ms == 0 :
				!sm.burst_timed && !sm.burst_held && sm.burst_ms == 0 && sm.burst_end_ms != 0);
			switch (end) {
			case 0: req(RREQ_TONE_BURST, 0); break;
			case 1:
				req(RREQ_PTT, 1);	// take ownership before releasing PTT
				req(RREQ_PTT, 0);
				break;
			case 2: req(RREQ_POWER_OFF, 0); break;
			case 3: run(5000); break;
			case 4:
				if (side_key) {
					req(source, 0);
				}
				run(2000);
				break;
			}
			CHECK(!sm.view.tone_burst && hw.tone_hz == 0 && hw.tx_off_calls == 1);
			CHECK(!sm.burst_timed && !sm.burst_held && sm.burst_ms == 0 && sm.burst_end_ms == 0);
			CHECK(sm.view.state == (end == 3 ? RS_TX_DENIED : RS_IDLE));
			req(source, 0);	// the release clears a time-out denial
			CHECK(sm.view.state == RS_IDLE && !sm.burst_keyed);
			if (end == 2) {
				req(RREQ_POWER_OFF, 1);
			}
			if (side_key) {
				// A host burst outlasts the side key's old minimum, then obeys max_ms.
				req2(RREQ_TONE_BURST, 1, 2000);
				run(1500);
				CHECK(sm.view.tone_burst && !sm.burst_timed && sm.burst_ms == 0);
				run(600);
			} else {
				// A held side key outlasts the old host deadline; a release after 1 s ends it.
				req(RREQ_TONE_BURST_KEY, 1);
				run(3000);
				CHECK(sm.view.tone_burst && sm.burst_timed && sm.burst_held && sm.burst_end_ms == 0);
				req(RREQ_TONE_BURST_KEY, 0);
			}
			CHECK(sm.view.state == RS_IDLE && !sm.view.tone_burst && hw.tone_hz == 0);
			CHECK(!sm.burst_timed && !sm.burst_held && sm.burst_ms == 0 && sm.burst_end_ms == 0);
		}
	}

	// A second source's down/on leaves an active burst's original timing intact.
	start();
	req2(RREQ_TONE_BURST, 1, 500);
	run(100);
	uint32_t deadline = sm.burst_end_ms;
	req(RREQ_TONE_BURST_KEY, 1);
	CHECK(!sm.burst_timed && !sm.burst_held && sm.burst_end_ms == deadline);
	run(500);
	CHECK(sm.view.state == RS_IDLE && !sm.view.tone_burst);
	req(RREQ_TONE_BURST_KEY, 0);
	req(RREQ_TONE_BURST_KEY, 1);
	run(100);
	req(RREQ_TONE_BURST_KEY, 0);
	req2(RREQ_TONE_BURST, 1, 200);
	CHECK(sm.burst_timed && !sm.burst_held && sm.burst_end_ms == 0);
	run(800);
	CHECK(sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ);
	run(100);
	CHECK(sm.view.state == RS_IDLE && !sm.view.tone_burst);
}

static void test_burst_key_host_overlap(void)
{
	start();
	req2(RREQ_TONE_BURST, 1, 500);
	run(100);
	uint32_t deadline = sm.burst_end_ms;
	req(RREQ_TONE_BURST_KEY, 1);
	run(100);
	req(RREQ_TONE_BURST_KEY, 0);
	CHECK(sm.view.state == RS_TX && sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ);
	CHECK(sm.ptt && sm.burst_keyed && sm.burst_end_ms == deadline && hw.tx_off_calls == 0);
	run(275);
	CHECK(sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ);
	run(50);
	CHECK(sm.view.state == RS_IDLE && !sm.view.tone_burst && hw.tone_hz == 0);
	CHECK(!sm.ptt && hw.tx_off_calls == 1);
}

static void test_burst_key_denied(void)
{
	start();
	settings(set_inhibit);
	req(RREQ_TONE_BURST_KEY, 1);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_INHIBIT);
	CHECK(sm.ptt && sm.burst_keyed && !sm.view.tone_burst && !sm.burst_timed);
	CHECK(hw.tx_calls == 0 && hw.tone_hz == 0);
	req(RREQ_TONE_BURST_KEY, 0);
	CHECK(sm.view.state == RS_IDLE && sm.view.tx_deny == TXDENY_NONE);
	CHECK(!sm.ptt && !sm.burst_keyed && hw.tx_calls == 0);
}

static void test_burst_power_off(void)
{
	for (unsigned held = 0; held <= 1; held++) {
		start();
		settings(set_roger);
		hw.has_tail = true;
		req(RREQ_TONE_BURST_KEY, 1);
		run(100);
		if (!held) {
			req(RREQ_TONE_BURST_KEY, 0);
		}
		CHECK(sm.view.tone_burst && sm.burst_timed);
		req(RREQ_PTT, 0);
		req(RREQ_POWER_OFF, 0);
		CHECK(sm.view.state == RS_IDLE && !sm.ptt && hw.tx_off_calls == 1);
		CHECK(!sm.view.tone_burst && !sm.view.roger && hw.tone_hz == 0 && !hw.tail_on);
		CHECK(!sm.burst_timed && !sm.burst_held && !sm.burst_keyed);
		req(RREQ_TONE_BURST_KEY, 0);
		run(3000);
		CHECK(sm.view.state == RS_IDLE && hw.tx_calls == 1 && hw.tone_hz == 0);
	}
}

static void test_burst_stray_up(void)
{
	start();
	req(RREQ_TONE_BURST_KEY, 0);
	CHECK(sm.view.state == RS_IDLE && !sm.ptt && hw.tx_calls == 0 && hw.tone_calls == 0);
	req(RREQ_PTT, 1);
	req(RREQ_TONE_BURST_KEY, 0);
	CHECK(sm.view.state == RS_TX && sm.ptt && hw.tx_off_calls == 0 && hw.tone_calls == 0);
	req(RREQ_PTT, 0);
}

static void set_vox_all(radio_settings_t *s) { s->vox = RADIO_VOX_ALL; s->vox_level = 5; s->vox_tail_ms = 1000; }
static void set_vox_channel(radio_settings_t *s) { s->vox = RADIO_VOX_CHANNEL; }
static void set_vox_off(radio_settings_t *s) { s->vox = RADIO_VOX_OFF; }

static void test_vox_burst(void)
{
	for (unsigned held = 0; held <= 1; held++) {
		start();
		settings(set_vox_all);
		hw.mic = 90;
		run(100);
		CHECK(sm.view.state == RS_TX && sm.view.vox_keyed);
		hw.mic = 0;
		run(900);	// Most of the VOX tail elapsed before the burst starts.
		req(RREQ_TONE_BURST_KEY, 1);
		run(100);
		if (!held) {
			req(RREQ_TONE_BURST_KEY, 0);
		}
		run(RADIO_BURST_MIN_MS - 110);
		CHECK(sm.view.state == RS_TX && sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ);
		run(10);
		if (held) {
			run(2000);
			CHECK(sm.view.state == RS_TX && sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ);
			req(RREQ_TONE_BURST_KEY, 0);
		}
		CHECK(sm.view.state == RS_TX && sm.view.vox_keyed && !sm.view.tone_burst && hw.tone_hz == 0);
		run(sm.set.vox_tail_ms - 10);
		CHECK(sm.view.state == RS_TX && sm.view.vox_keyed);
		run(10 + RADIO_POLL_MS);
		CHECK(sm.view.state == RS_IDLE && !sm.view.vox_keyed && hw.tx_off_calls == 1);
	}
}

static void test_vox(void)
{
	start();
	hw.mic = 90;
	run(200);
	CHECK(sm.view.state == RS_IDLE);	// off by default
	settings(set_vox_all);
	hw.mic = 30;
	run(200);
	CHECK(sm.view.state == RS_IDLE);
	hw.mic = 70;				// threshold 100 - 8 x 5 = 60
	run(100);
	CHECK(sm.view.state == RS_TX && sm.view.vox_keyed && hw.tx_ptt_calls == 0);
	hw.mic = 20;
	run(900);
	CHECK(sm.view.state == RS_TX);
	hw.mic = 70;				// talking again within the tail
	run(100);
	hw.mic = 20;
	run(900);
	CHECK(sm.view.state == RS_TX);
	run(200);
	CHECK(sm.view.state == RS_IDLE && !sm.view.vox_keyed);
	// Not keyed by received audio, nor just after it
	signal_on(0, 146520000, 30, no_tone);
	hw.mic = 90;
	run(500);
	CHECK(sm.view.state == RS_RX);
	hw.sig[0].hz = 0;
	run(300);
	CHECK(sm.view.state == RS_IDLE);
	run(500);
	CHECK(sm.view.state == RS_TX);
	// PTT takes a VOX transmission over: VOX no longer unkeys it
	req(RREQ_PTT, 1);
	hw.mic = 0;
	run(3000);
	CHECK(sm.view.state == RS_TX && !sm.view.vox_keyed);
	req(RREQ_PTT, 0);
	run(100);
	CHECK(sm.view.state == RS_IDLE);
	// Per channel: the codeplug flag decides
	settings(set_vox_channel);
	hw.mic = 90;
	run(300);
	CHECK(sm.view.state == RS_IDLE);
	hw.mic = 0;
	chans[7].vox = true;
	req(RREQ_ZONE_POS, 6);
	hw.mic = 90;
	run(300);
	CHECK(sm.view.state == RS_TX && sm.view.vox_keyed);
	// Turned off while keyed: unkeys
	settings(set_vox_off);
	CHECK(sm.view.state == RS_IDLE && !sm.view.vox_keyed);
	hw.mic = 0;
	chans[7].vox = false;
	// A fresh operator PTT uses the board's trial hook. VOX and a PTT takeover did not.
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && hw.tx_ptt_calls == 1);
	req(RREQ_PTT, 0);
}

static void set_batt_off(radio_settings_t *s) { s->battery_off_s = 60; }

static void test_battery(void)
{
	start();
	run(1500);
	CHECK(sm.view.battery == RADIO_BATT_OK && sm.view.battery_mv == 8000 && sm.view.battery_pct == 50);
	// A change of a tenth of a volt is published (Tools > Diagnostics shows it); a smaller one is only recorded
	uint32_t serial = sm.serial;
	hw.battery_mv = 8030;
	run(2000);
	CHECK(sm.view.battery_mv == 8030 && sm.serial == serial);
	hw.battery_mv = 8060;
	run(2000);
	CHECK(sm.view.battery_mv == 8060 && sm.serial != serial);
	hw.battery_mv = 8000;
	run(2000);
	beep_stats_t b0, b1;
	beep_get_stats(&b0);
	hw.battery_mv = 6300;
	run(3500);
	beep_get_stats(&b1);
	CHECK(sm.view.battery == RADIO_BATT_LOW && b1.played == b0.played + 1);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX);		// low: still transmits
	// No readings while transmitting and for a while after
	hw.battery_mv = 5800;
	run(5000);
	CHECK(sm.view.battery == RADIO_BATT_LOW && sm.view.battery_mv == 6300);
	req(RREQ_PTT, 0);
	run(2500);
	CHECK(sm.view.battery_mv == 6300);
	run(4000);
	CHECK(sm.view.battery == RADIO_BATT_CRITICAL && sm.view.battery_mv == 5800);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_BATTERY);
	req(RREQ_PTT, 0);
	// No switch-off by default; with battery_off_s, after that long critical
	run(70000);
	CHECK(!sm.view.power_off);
	settings(set_batt_off);
	run(2000);
	CHECK(sm.view.power_off);
	hw.battery_mv = 7800;
	run(2000);
	CHECK(!sm.view.power_off && sm.view.battery == RADIO_BATT_OK);
}

// CAP_NO_BATTERY: the monitor never reads the board, never warns, never refuses a transmission and never asks for
// power off, whatever the (here absurdly low) reading says
static void test_no_battery(void)
{
	board.caps |= CAP_NO_BATTERY;
	start();
	hw.battery_mv = 100;
	settings(set_batt_off);
	beep_stats_t b0, b1;
	beep_get_stats(&b0);
	run(80000);
	beep_get_stats(&b1);
	CHECK(sm.view.battery == RADIO_BATT_OK && sm.view.battery_mv == 0 && sm.view.battery_pct == 0);
	CHECK(b1.played == b0.played && !sm.view.power_off && sm.view.supply_mv == 0);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX);
	req(RREQ_PTT, 0);
	board.caps &= ~CAP_NO_BATTERY;
}

// A supply reading (CAP_NO_BATTERY with hal_power_t.supply_mv): the view carries the reading, and nothing
// battery-only acts on it: no level, percentage, warning beep, TX refusal or power off, however low it reads
// (test_no_battery: without supply_mv the radio measures nothing)
static void test_supply_voltage(void)
{
	board.caps |= CAP_NO_BATTERY;
	board.power = &fake_supply_power;
	start();
	hw.battery_mv = 13800;
	run(3000);
	CHECK(sm.view.supply_mv == 13800 && sm.view.battery_mv == 0 && sm.view.battery_pct == 0);
	hw.battery_mv = 100;
	settings(set_batt_off);
	beep_stats_t b0, b1;
	beep_get_stats(&b0);
	run(80000);
	beep_get_stats(&b1);
	CHECK(sm.view.supply_mv == 100 && sm.view.battery == RADIO_BATT_OK && b1.played == b0.played &&
	      !sm.view.power_off);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX);
	req(RREQ_PTT, 0);
	board.power = &fake_power;
	board.caps &= ~CAP_NO_BATTERY;
}

static void set_save(radio_settings_t *s) { s->rx_save = 2; s->rx_save_idle_s = 5; }

static void test_battery_save(void)
{
	start();
	run(20000);
	CHECK(hw.sleeps == 0);			// off by default
	settings(set_save);
	run(4000);
	CHECK(hw.sleeps == 0);			// the settings change counts as activity
	run(1200);
	CHECK(hw.sleeps >= 1);
	// Cycles: awake 125 ms, asleep 400 ms
	int s0 = hw.sleeps;
	run(5000);
	CHECK(hw.sleeps - s0 >= 9 && hw.sleeps - s0 <= 11 && hw.status_asleep == 0);
	// A signal is found at the next wake and stops the saving
	signal_on(0, 146520000, 30, no_tone);
	run(600);
	CHECK(sm.view.state == RS_RX && !hw.asleep && !sm.view.rx_sleeping);
	int s1 = hw.sleeps;
	run(3000);
	CHECK(hw.sleeps == s1);
	hw.sig[0].hz = 0;
	// A request wakes the receiver at once (the PTT tunes the transmitter anyway)
	run(8000);
	CHECK(hw.asleep || sm.view.rx_sleeping || hw.sleeps > s1);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX);
	req(RREQ_PTT, 0);
	run(50);
	CHECK(!sm.view.rx_sleeping);
	run(3000);
	int s2 = hw.sleeps;
	// No saving on a no-eco channel, nor on DMR
	chans[1].no_eco = true;
	req(RREQ_ZONE_POS, 0);
	run(10000);
	CHECK(hw.sleeps == s2);
	chans[1].no_eco = false;
	req(RREQ_ZONE_POS, 5);
	run(10000);
	CHECK(hw.sleeps == s2);
}

// A squelch open for a moment (a transmitter keying up) counts as activity: the receiver stays awake the idle time
// after it closes, so the call that follows isn't missed while it sleeps
static void test_battery_save_brief_open(void)
{
	start();
	settings(set_save);
	run(8000);
	CHECK(hw.sleeps >= 1);
	signal_on(0, 146520000, 30, no_tone);
	for (int i = 0; i < 200 && sm.view.state != RS_RX; i++) {
		run(5);
	}
	CHECK(sm.view.state == RS_RX);
	hw.sig[0].hz = 0;
	for (int i = 0; i < 200 && sm.view.state != RS_IDLE; i++) {
		run(5);
	}
	CHECK(sm.view.state == RS_IDLE);
	int s0 = hw.sleeps;
	run(4000);				// under rx_save_idle_s (5 s)
	CHECK(hw.sleeps == s0 && !sm.view.rx_sleeping);
	run(2000);
	CHECK(hw.sleeps > s0);
}

// A carrier on only one TDMA slot of two (a DMR portable: 30 ms on, 30 ms off) wakes a saving receiver within a
// cycle whatever its phase: a wake whose readings all fell in the gaps would miss it, and with a cycle a multiple of
// 60 ms every later wake too
static void set_save_short(radio_settings_t *s) { s->rx_save = 1; s->rx_save_idle_s = 3; }

static void test_battery_save_slotted(void)
{
	for (uint32_t phase = 0; phase < 60; phase += 5) {
		start();
		settings(set_save_short);
		run(8000);
		CHECK(hw.sleeps >= 1);
		uint32_t t0 = now + phase;
		uint32_t ms = 0;
		while (ms < 1200 && sm.view.state != RS_RX) {
			hw.sig[0].hz = now >= t0 && (now - t0) % 60u < 30u ? 146520000 : 0;
			if (hw.sig[0].hz != 0) {
				hw.sig[0].noise = 30;
				hw.sig[0].tone = no_tone;
			}
			run(5);
			ms += 5;
		}
		CHECK(sm.view.state == RS_RX);
		if (sm.view.state != RS_RX) {
			printf("# slotted carrier at phase %u ms: not heard in 1.2 s\n", (unsigned)phase);
		}
		hw.sig[0].hz = 0;
	}
}

static void test_dmr_beeps(void)
{
	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	beep_stats_t b0, b1;
	// A call heard and ended: the call end beep, mixed into the voice stream (no own stream started)
	hear_call(9, 1, 1, true);
	run(200);
	CHECK(ambeVoiceStreaming());
	beep_get_stats(&b0);
	CHECK(b0.played >= 1);
	int starts = aud.starts;
	// PTT: talk permit once on air. The mic hears the speaker (issue 532): the blocks the permit plays in and its
	// echo after it go to the encoder as silence, the voice around them as it is
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		mic[i] = (int16_t)(i & 1 ? 1000 : -1000);
	}
	v_enc_blocks = v_enc_tone = v_enc_first = v_enc_last = 0;
	req(RREQ_PTT, 1);
	run(600);
	beep_get_stats(&b1);
	CHECK(sm.view.dmr.state == RDMR_TX && b1.played == b0.played + 1 && aud.starts == starts);
	ambe_voice_stats_t vs;
	ambeVoiceGetStats(&vs);
	// The permit is 10 blocks (BEEP_TX_PERMIT, 200 ms): muted from the block after the first to BEEP_ECHO_BLOCKS
	// after the last
	CHECK(vs.tx_mic_muted == 9 + BEEP_ECHO_BLOCKS);
	CHECK(v_enc_blocks - v_enc_tone == vs.tx_mic_muted && v_enc_blocks > vs.tx_mic_muted + 10);
	CHECK(v_enc_first == 1 && v_enc_last == v_enc_blocks);
	req(RREQ_PTT, 0);
	run(1000);
	// A host audio session's samples in place of the mic never hear the speaker: nothing is muted
	audio_mux_host_tx(true, true);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(600);
	beep_get_stats(&b1);
	ambeVoiceGetStats(&vs);
	CHECK(sm.view.dmr.state == RDMR_TX && b1.played == b0.played + 1 && vs.tx_mic_muted == 0);
	req(RREQ_PTT, 0);
	run(1000);
	audio_mux_host_tx(false, false);
	memset(mic, 0, sizeof mic);
	// No-beep channel
	chans[6].no_beep = true;
	req(RREQ_ZONE_POS, 0);
	req(RREQ_ZONE_POS, 5);
	run(50);
	beep_get_stats(&b0);
	hear_call(9, 1, 1, true);
	run(200);
	req(RREQ_PTT, 1);
	run(600);
	req(RREQ_PTT, 0);
	run(1000);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played);
	chans[6].no_beep = false;
}

// Settings > Sound: a tone key of the codeplug's settings area at 0 silences its beeps, at 1 or absent they play
// (codeplug-settings.md 3), and the radio core takes a key written without a codeplug reload
static void set_tones_off(radio_settings_t *s) { s->tones_off = RADIO_TONES_MASK; }

static void test_tone_keys(void)
{
	beep_stats_t b0, b1;
	settings_t st;
	static const struct { uint16_t key; uint8_t beep; } rows[] = {
		{ CODEPLUG_KEY_TOT_WARN_TONE, BEEP_TOT_WARN }, { CODEPLUG_KEY_BATTERY_TONE, BEEP_BATTERY_LOW },
		{ CODEPLUG_KEY_BATTERY_TONE, BEEP_BATTERY_CRIT }, { CODEPLUG_KEY_TX_DENY_TONE, BEEP_TX_DENY },
	};

	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	// The call end tone, from a call heard
	kv_tone_set(CODEPLUG_KEY_CALL_END_TONE, 0);
	run(50);
	beep_get_stats(&b0);
	hear_call(9, 1, 1, true);
	run(200);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played);
	kv_tone_set(CODEPLUG_KEY_CALL_END_TONE, 1);
	run(3000);
	beep_get_stats(&b0);
	hear_call(9, 1, 1, true);
	run(200);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played + 1);
	kv_tone_set(CODEPLUG_KEY_CALL_END_TONE, -1);
	run(3000);
	// The others, as the radio core plays them; each key silences only its own
	for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		kv_tone_set(rows[i].key, 0);
		run(50);
		beep_get_stats(&b0);
		req(RREQ_BEEP, rows[i].beep);
		run(1000);
		beep_get_stats(&b1);
		CHECK(b1.played == b0.played);
		req(RREQ_BEEP, BEEP_ERROR);
		run(1000);
		beep_get_stats(&b1);
		CHECK(b1.played == b0.played + 1);
		kv_tone_set(rows[i].key, 1);
		run(50);
		beep_get_stats(&b0);
		req(RREQ_BEEP, rows[i].beep);
		run(1000);
		beep_get_stats(&b1);
		CHECK(b1.played == b0.played + 1);
		kv_tone_set(rows[i].key, -1);
	}
	// The radio's own copy (docs/spec/codeplug-settings.md 5.2) follows a key and is saved: with the key removed and
	// after a reboot the tone stays off
	kv_tone_set(CODEPLUG_KEY_TX_DENY_TONE, 0);
	run(50);
	kv_tone_set(CODEPLUG_KEY_TX_DENY_TONE, -1);
	run(50);
	settings_read(&st);
	CHECK(sm.set.tones_off == 0x08u && settings_tones_off(&st) == 0x08u);
	radio_sm_init(&sm, now);
	run(100);
	beep_get_stats(&b0);
	req(RREQ_BEEP, BEEP_TX_DENY);
	run(1000);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played && sm.set.tones_off == 0x08u);
	// A key that is present holds against a settings change made another way; an absent one lets it through
	kv_tone_set(CODEPLUG_KEY_TX_DENY_TONE, 0);
	kv_tone_set(CODEPLUG_KEY_CALL_END_TONE, 1);
	run(50);
	settings(set_tones_off);
	settings_read(&st);
	CHECK(sm.set.tones_off == (RADIO_TONES_MASK & ~0x01u) && settings_tones_off(&st) == sm.set.tones_off);
	kv_tone_set(CODEPLUG_KEY_TX_DENY_TONE, -1);
	kv_tone_set(CODEPLUG_KEY_CALL_END_TONE, -1);
}

static void set_no_permit(radio_settings_t *s) { s->talk_permit = false; }

// A chain (sigtone.h) into an event's settings: n steps of hz[] and ms[], the rest ends it
static void sig_chain_put(radio_settings_t *s, sig_event_t ev, const uint16_t *hz, const uint16_t *ms, int n)
{
	for (int k = 0; k < 5; k++) {
		s->sig_hz[ev][k] = k < n ? hz[k] : 0;
		s->sig_ms[ev][k] = k < n ? (uint8_t)(ms[k] / SIG_MS_UNIT) : 0;
	}
}
static const uint16_t c5_hz[] = { 0, 1570, 1050, 1570, 1320 }, c5_ms[] = { 40, 40, 40, 40, 40 };	// a CPS call tone
static const uint16_t blip_hz[] = { 1500 }, blip_ms[] = { 60 };
static const uint16_t chirp_hz[] = { 1000, 1400, 1800 }, chirp_ms[] = { 40, 40, 40 };
static const uint16_t roger_hz[] = { 1200, 900 }, roger_ms[] = { 100, 100 };
static const uint16_t idle_hz[] = { 2000 }, idle_ms[] = { 100 };

// A board whose beeps can't sound on air (CAP_BEEP_NOT_ON_AIR): the short talk permit plays in a hold before keying,
// while the radio still receives, and none plays once on air. With the permit off it keys at once
// Signaling tones on an FM channel (sigtone.h): the end of transmission tone on air as a sequence (replacing the roger
// beep), off (no roger beep even when it is on), speaker only (no tone on air, a beep after the unkey), the start of
// transmission tone on the speaker, and the idle tone when the squelch closes
static void set_sig_end_air_call5(radio_settings_t *s)
{
	s->sig_fm[SIG_EV_END] = SIG_OUT_AIR;
	sig_chain_put(s, SIG_EV_END, c5_hz, c5_ms, 5);
}
static void set_sig_end_off_roger(radio_settings_t *s)
{
	s->roger_beep = true;
	s->sig_fm[SIG_EV_END] = SIG_OUT_OFF;
}
static void set_sig_end_local(radio_settings_t *s)
{
	s->roger_beep = true;
	s->sig_fm[SIG_EV_END] = SIG_OUT_LOCAL;
	sig_chain_put(s, SIG_EV_END, blip_hz, blip_ms, 1);
}
static void set_sig_end_both_roger(radio_settings_t *s)
{
	s->sig_fm[SIG_EV_END] = SIG_OUT_BOTH;
	sig_chain_put(s, SIG_EV_END, roger_hz, roger_ms, 2);
}
static void set_sig_begin_local(radio_settings_t *s)
{
	s->sig_fm[SIG_EV_BEGIN] = SIG_OUT_LOCAL;
}
static void set_sig_begin_air(radio_settings_t *s)
{
	s->sig_fm[SIG_EV_BEGIN] = SIG_OUT_AIR;
	sig_chain_put(s, SIG_EV_BEGIN, chirp_hz, chirp_ms, 3);
}
static void set_sig_begin_both(radio_settings_t *s)
{
	s->sig_fm[SIG_EV_BEGIN] = SIG_OUT_BOTH;
	sig_chain_put(s, SIG_EV_BEGIN, blip_hz, blip_ms, 1);
}
static void set_sig_begin_both_chirp(radio_settings_t *s)
{
	s->sig_fm[SIG_EV_BEGIN] = SIG_OUT_BOTH;
	sig_chain_put(s, SIG_EV_BEGIN, chirp_hz, chirp_ms, 3);
}
static void set_sig_idle_local(radio_settings_t *s)
{
	s->sig_fm[SIG_EV_IDLE] = SIG_OUT_LOCAL;
	sig_chain_put(s, SIG_EV_IDLE, idle_hz, idle_ms, 1);
}

static void test_sig_fm(void)
{
	beep_stats_t b0, b1;

	// On air, five steps of 40 ms (the first silent): the tone log has the steps with a tone, in order, and the
	// carrier drops after the last one (200 ms)
	start();
	settings(set_sig_end_air_call5);
	req(RREQ_PTT, 1);
	run(500);
	hw.tone_calls = 0;
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_TX && sm.view.roger && hw.tx_off_calls == 0);
	// A step starts at the first poll (25 ms) after its time, so each is sampled 30 ms into its own
	run(30);
	CHECK(hw.tone_hz == 0 && sm.view.state == RS_TX);		// the silent first step
	run(40);
	CHECK(hw.tone_hz == 1570);
	run(40);
	CHECK(hw.tone_hz == 1050);
	run(40);
	CHECK(hw.tone_hz == 1570);
	run(40);
	CHECK(hw.tone_hz == 1320 && sm.view.state == RS_TX);
	run(60);
	CHECK(sm.view.state == RS_IDLE && !sm.view.roger && hw.tone_hz == 0 && hw.tx_off_calls == 1);

	// The same on a board that can key a silent carrier (tx_tone_key): a pause is not tx_tone(0), which gives the
	// microphone back on the HR_C7000, so no zero reaches tx_tone until the chain ends. The silent first step starts
	// the first tone and keys it off
	hal_radio_t radio_key = fake_radio;
	radio_key.tx_tone_key = r_tx_tone_key;
	board.radio = &radio_key;
	start();
	settings(set_sig_end_air_call5);
	req(RREQ_PTT, 1);
	run(500);
	hw.tone_calls = 0;
	hw.key_calls = 0;
	req(RREQ_PTT, 0);
	run(30);
	CHECK(hw.tone_hz == 1570 && !hw.key_down && hw.key_calls == 1 && sm.view.state == RS_TX);	// silent carrier
	run(40);
	CHECK(hw.tone_hz == 1570 && hw.key_down);
	run(40);
	CHECK(hw.tone_hz == 1050 && hw.key_down);
	run(120);
	CHECK(sm.view.state == RS_IDLE && hw.tone_hz == 0 && hw.tx_off_calls >= 1);
	for (int i = 0; i + 1 < hw.tone_calls && i < 15; i++) {
		CHECK(hw.tone_log[i] != 0);	// no tx_tone(0) in the middle of the chain
	}
	CHECK(hw.tone_calls <= 16 && hw.tone_log[hw.tone_calls - 1] == 0);
	board.radio = &fake_radio;

	// The roger preset on air is the roger beep (the same pitches and lengths), roger_beep off or on
	start();
	settings(set_sig_end_both_roger);
	req(RREQ_PTT, 1);
	run(200);
	beep_get_stats(&b0);
	req(RREQ_PTT, 0);
	CHECK(sm.view.roger && hw.tone_hz == 1200);
	run(110);
	CHECK(hw.tone_hz == 900 && sm.view.state == RS_TX);
	run(100);
	CHECK(sm.view.state == RS_IDLE && hw.tone_hz == 0);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played + 1);		// and the speaker copy once the transmitter is off

	// Off: no roger beep although it is on
	start();
	settings(set_sig_end_off_roger);
	req(RREQ_PTT, 1);
	run(200);
	beep_get_stats(&b0);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_IDLE && !sm.view.roger && hw.tone_calls == 0);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played);

	// Speaker only: no roger beep on air, a beep after the unkey
	start();
	settings(set_sig_end_local);
	req(RREQ_PTT, 1);
	run(200);
	beep_get_stats(&b0);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_IDLE && !sm.view.roger && hw.tone_calls == 0);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played + 1);

	// A board without tx_tone: no tone on air, and the transmission still ends
	start();
	settings(set_sig_end_air_call5);
	hw.has_tx_tone = false;
	req(RREQ_PTT, 1);
	run(200);
	req(RREQ_PTT, 0);
	run(300);
	CHECK(sm.view.state == RS_IDLE && !sm.view.roger);

	// The start tone on air: right after keying the three steps go out as tone, then the microphone is live (tone 0) and the
	// transmission goes on; a release during it ends the transmission as usual
	start();
	settings(set_sig_begin_air);
	hw.tone_calls = 0;
	req(RREQ_PTT, 1);
	run(5);
	CHECK(sm.view.state == RS_TX && hw.tone_hz == 1000 && !sm.view.roger && sm.roger_lead);
	run(50);
	CHECK(hw.tone_hz == 1400);
	run(50);
	CHECK(hw.tone_hz == 1800);
	run(30);
	CHECK(hw.tone_hz == 0 && sm.view.state == RS_TX && hw.tx_off_calls == 0 && !sm.roger_lead);
	run(300);
	CHECK(sm.view.state == RS_TX && hw.tone_hz == 0);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_IDLE && hw.tx_off_calls == 1);
	// Released during the start tone: the tone stops and the transmission ends
	start();
	settings(set_sig_begin_air);
	req(RREQ_PTT, 1);
	run(30);
	CHECK(hw.tone_hz != 0 && sm.roger_lead);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_IDLE && hw.tone_hz == 0 && !sm.roger_lead && hw.tx_off_calls == 1);
	// ... and the roger beep after a start tone still ends the transmission (the lead flag is not left set)
	start();
	settings(set_sig_end_both_roger);
	settings(set_sig_begin_air);
	req(RREQ_PTT, 1);
	run(300);
	req(RREQ_PTT, 0);
	CHECK(sm.view.roger && !sm.roger_lead);
	run(300);
	CHECK(sm.view.state == RS_IDLE && hw.tone_hz == 0);
	// Speaker + air: the speaker copy too; a no-beep channel has neither; a board without tx_tone sends none
	start();
	settings(set_sig_begin_both);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(100);
	beep_get_stats(&b1);
	CHECK(sm.view.state == RS_TX && b1.played == b0.played + 1 && hw.tone_calls > 0);
	req(RREQ_PTT, 0);
	start();
	settings(set_sig_begin_air);
	hw.has_tx_tone = false;
	req(RREQ_PTT, 1);
	run(200);
	CHECK(sm.view.state == RS_TX && !sm.roger_lead);
	req(RREQ_PTT, 0);

	// The start of transmission tone on the speaker
	start();
	settings(set_sig_begin_local);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(50);
	beep_get_stats(&b1);
	CHECK(sm.view.state == RS_TX && b1.played == b0.played + 1);
	req(RREQ_PTT, 0);
	run(100);
	// A board with a sidetone: speaker + air is the tone on air with the sidetone on, no beep and no wait, and the
	// sidetone is off when the tone ends
	hal_radio_t radio_side = fake_radio;
	radio_side.tx_tone_side = r_tx_tone_side;
	board.radio = &radio_side;
	start();
	settings(set_sig_begin_both_chirp);
	hw.side = false;
	hw.side_calls = 0;
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(50);
	beep_get_stats(&b1);
	CHECK(sm.view.state == RS_TX && b1.played == b0.played && hw.side && hw.tone_calls > 0);
	run(30);
	CHECK(hw.side && hw.tone_calls >= 2);		// still on through the steps
	run(600);
	CHECK(!hw.side && sm.view.state == RS_TX && !sm.roger_lead);
	req(RREQ_PTT, 0);
	run(300);
	// Air only: no sidetone. Speaker only: the beep
	start();
	settings(set_sig_begin_air);
	hw.side_calls = 0;
	req(RREQ_PTT, 1);
	run(100);
	CHECK(hw.side_calls == 0 && !hw.side);
	req(RREQ_PTT, 0);
	run(300);
	board.radio = &fake_radio;
	// ... and on a board whose DMR beeps can't sound on air too: that limit is the DMR engine's, FM keys no such gate
	uint32_t caps = board.caps;
	board.caps |= CAP_BEEP_NOT_ON_AIR;
	start();
	settings(set_sig_begin_local);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(50);
	beep_get_stats(&b1);
	CHECK(sm.view.state == RS_TX && b1.played == b0.played + 1);
	req(RREQ_PTT, 0);
	run(100);
	board.caps = caps;
	// ... and not on a no-beep channel
	start();
	settings(set_sig_begin_local);
	chans[1].no_beep = true;
	req(RREQ_ZONE_POS, 0);
	run(50);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(50);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played);
	req(RREQ_PTT, 0);
	run(100);
	chans[1].no_beep = false;

	// The idle tone: the squelch closes after a reception
	start();
	settings(set_sig_idle_local);
	req(RREQ_ZONE_POS, 0);
	run(50);
	signal_on(0, 146520000, 30, no_tone);
	run(300);
	CHECK(sm.view.state == RS_RX);
	beep_get_stats(&b0);
	signal_on(0, 0, 0, no_tone);
	run(600);
	beep_get_stats(&b1);
	CHECK(sm.view.state == RS_IDLE && b1.played == b0.played + 1);
	// by default none
	start();
	req(RREQ_ZONE_POS, 0);
	run(50);
	signal_on(0, 146520000, 30, no_tone);
	run(300);
	beep_get_stats(&b0);
	signal_on(0, 0, 0, no_tone);
	run(600);
	beep_get_stats(&b1);
	CHECK(sm.view.state == RS_IDLE && b1.played == b0.played);
}

// Signaling tones on a DMR channel (sigtone.h), speaker side: the start tone replaces the talk permit (off: none; the
// speaker setting: its sequence), the end tone sounds once the transmission is over, the idle tone replaces the call
// end beep
static void set_sig_dmr_begin_off(radio_settings_t *s) { s->sig_dmr[SIG_EV_BEGIN] = SIG_OUT_OFF; }
static void set_sig_dmr_begin_local(radio_settings_t *s)
{
	s->sig_dmr[SIG_EV_BEGIN] = SIG_OUT_LOCAL;
	sig_chain_put(s, SIG_EV_BEGIN, chirp_hz, chirp_ms, 3);
}
static void set_sig_dmr_begin_air(radio_settings_t *s) { s->sig_dmr[SIG_EV_BEGIN] = SIG_OUT_AIR; }
static void set_sig_dmr_end_local(radio_settings_t *s) { s->sig_dmr[SIG_EV_END] = SIG_OUT_LOCAL; }
static void set_sig_dmr_idle_off(radio_settings_t *s) { s->sig_dmr[SIG_EV_IDLE] = SIG_OUT_OFF; }
static void set_sig_dmr_idle_local(radio_settings_t *s)
{
	s->sig_dmr[SIG_EV_IDLE] = SIG_OUT_LOCAL;
	sig_chain_put(s, SIG_EV_IDLE, idle_hz, idle_ms, 1);
}

// PTT on and off on the DMR channel: the beeps played from the press to the end of the transmission
static uint32_t dmr_tx_beeps(void)
{
	beep_stats_t b0, b1;
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(600);
	req(RREQ_PTT, 0);
	run(1500);
	beep_get_stats(&b1);
	return b1.played - b0.played;
}

static void test_sig_dmr(void)
{
	// The default: the talk permit
	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	CHECK(dmr_tx_beeps() == 1);
	// Off: none, although the talk permit is on
	settings(set_sig_dmr_begin_off);
	CHECK(dmr_tx_beeps() == 0);
	// On the speaker: the one tone of the sequence in the talk permit's place
	settings(set_sig_dmr_begin_local);
	CHECK(dmr_tx_beeps() == 1);
	// A stored on air: digital tones are local only, so on the speaker (docs/crucible/signaling-tones-digital.md 3.2)
	settings(set_sig_dmr_begin_air);
	CHECK(dmr_tx_beeps() == 1);
	// The end tone on the speaker (the permit is the default again): the permit and the end tone
	settings(set_sig_dmr_begin_off);
	settings(set_sig_dmr_end_local);
	CHECK(dmr_tx_beeps() == 1);

	// The call end beep after a call heard: replaced by the idle tone, or silenced
	beep_stats_t b0, b1;
	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	beep_get_stats(&b0);
	hear_call(9, 1, 1, true);
	run(300);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played + 1);	// the call end beep
	settings(set_sig_dmr_idle_off);
	beep_get_stats(&b0);
	hear_call(9, 1, 1, true);
	run(300);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played);
	settings(set_sig_dmr_idle_local);
	beep_get_stats(&b0);
	hear_call(9, 1, 1, true);
	run(300);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played + 1);

	// Before keying on a board whose beeps can't sound on air: the start tone plays in the hold (the stack waits for
	// it), and with it off nothing holds
	uint32_t caps = board.caps;
	board.caps |= CAP_BEEP_NOT_ON_AIR;
	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	settings(set_sig_dmr_begin_local);
	beep_get_stats(&b0);
	unsigned begins = sim.tx_begins;
	req(RREQ_PTT, 1);
	run(10);
	beep_get_stats(&b1);
	CHECK(sm.view.dmr.state == RDMR_TX_PERMIT && sim.tx_begins == begins && b1.played == b0.played + 1);
	run(700);
	CHECK(sm.view.dmr.state == RDMR_TX && sim.tx_begins == begins + 1);
	req(RREQ_PTT, 0);
	run(1000);
	settings(set_sig_dmr_begin_off);
	run(50);
	begins = sim.tx_begins;
	req(RREQ_PTT, 1);
	run(10);
	CHECK(sm.view.dmr.state != RDMR_TX_PERMIT && sim.tx_begins == begins + 1);
	req(RREQ_PTT, 0);
	run(1000);
	board.caps = caps;
}

// A board whose audio path is gated while the engine sends its last burst: the end tone on the speaker waits for the
// gate (what is queued while it is closed is dropped when it opens, and the tone was heard half)
static bool gate_closed;
static bool a_blocked(void) { return gate_closed; }
static void test_sig_dmr_end_gate(void)
{
	static const hal_audio_t gated = { .start = a_start, .stop = a_stop, .speaker_pcm = a_pcm, .speaker_blocked = a_blocked };
	const hal_audio_t *saved = board.audio;
	board.audio = &gated;
	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	settings(set_sig_dmr_begin_off);
	settings(set_sig_dmr_end_local);
	beep_stats_t b0, b1;
	for (int stuck = 0; stuck < 2; stuck++) {
		req(RREQ_PTT, 1);
		run(600);
		gate_closed = true;
		beep_get_stats(&b0);
		req(RREQ_PTT, 0);
		for (int t = 0; t < 400 && sm.view.dmr.state == RDMR_TX; t++) {
			run(10);			// the stack's tail hold runs out
		}
		run(150);
		beep_get_stats(&b1);
		CHECK(sm.view.dmr.state != RDMR_TX);
		CHECK(b1.played == b0.played);		// the gate is closed: nothing queued to be dropped
		if (stuck == 0) {
			gate_closed = false;
			run(100);
			beep_get_stats(&b1);
			CHECK(b1.played == b0.played + 1);	// played whole once it opened
		} else {
			run(600);			// a gate that never opens: the tone is not lost for good
			beep_get_stats(&b1);
			CHECK(b1.played == b0.played + 1);
			gate_closed = false;
		}
		run(1000);
	}
	board.audio = saved;
}

// The DMR mic gate holds a beep's echo off the air unless the board's audio path drops the speaker audio while DMR is
// on air (speaker_blocked). CAP_BEEP_NOT_ON_AIR alone doesn't lift it: that board's speaker may only be quiet in TX
static void test_dmr_mic_gate_board(void)
{
	static const hal_audio_t gated = { .start = a_start, .stop = a_stop, .speaker_pcm = a_pcm, .speaker_blocked = a_blocked };
	const hal_audio_t *saved = board.audio;
	uint32_t caps = board.caps;
	start();
	ambe_voice_mic_gate_t gate = ambeVoiceMicGate();
	CHECK(gate != NULL);
	if (gate == NULL) {
		return;
	}
	int16_t blk[AUDIO_BLOCK_SAMPLES] = { 0 };
	beep_play(BEEP_KEY, 50, true);
	CHECK(beep_mix(blk));
	CHECK(beep_mix(blk));
	CHECK(beep_mic_echo());		// the beep's echo: muted
	CHECK(gate());
	board.caps |= CAP_BEEP_NOT_ON_AIR;
	CHECK(gate());			// a speaker only quiet in DMR TX: still muted
	board.audio = &gated;
	CHECK(!gate());			// the speaker audio is dropped on air: nothing to hear
	board.audio = saved;
	board.caps = caps;
	for (int i = 0; i < 50 && (beep_mix(blk) || beep_mic_echo()); i++) {
	}
	CHECK(!beep_mic_echo());
}

// Signaling tones on air in DMR: the start tone is the first voice of the transmission, the end tone goes after the last
// and holds the over open until the call stack has it all (the mic in this test is silent: a block that isn't is a tone)
static void set_sig_dmr_begin_air_blip(radio_settings_t *s)
{
	s->sig_dmr[SIG_EV_BEGIN] = SIG_OUT_AIR;
	sig_chain_put(s, SIG_EV_BEGIN, blip_hz, blip_ms, 1);
}
static void set_sig_dmr_end_air_chirp(radio_settings_t *s)
{
	s->sig_dmr[SIG_EV_END] = SIG_OUT_AIR;
	sig_chain_put(s, SIG_EV_END, chirp_hz, chirp_ms, 3);
}
static void set_sig_dmr_both_air(radio_settings_t *s)
{
	s->sig_dmr[SIG_EV_BEGIN] = SIG_OUT_BOTH;
	sig_chain_put(s, SIG_EV_BEGIN, blip_hz, blip_ms, 1);
	s->sig_dmr[SIG_EV_END] = SIG_OUT_BOTH;
	sig_chain_put(s, SIG_EV_END, chirp_hz, chirp_ms, 3);
}

// Digital tones are local only (docs/crucible/signaling-tones-digital.md 3.2): an on air or speaker + air output
// stored by older firmware or another tool plays on the speaker, and no tone is encoded into the voice
static void test_sig_dmr_air(void)
{
	beep_stats_t b0, b1;
	// Nothing by default: the mic's silence is all that is encoded
	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	req(RREQ_PTT, 1);
	run(600);
	req(RREQ_PTT, 0);
	run(1500);
	CHECK(v_enc_blocks > 10 && v_enc_tone == 0);

	// The start tone on air: on the speaker instead, in the talk permit's place; nothing encoded
	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	settings(set_sig_dmr_begin_air_blip);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(600);
	beep_get_stats(&b1);
	CHECK(sm.view.dmr.state == RDMR_TX && v_enc_tone == 0 && b1.played == b0.played + 1);
	req(RREQ_PTT, 0);
	run(1500);
	CHECK(sm.view.state == RS_IDLE && v_enc_tone == 0);

	// The end tone on air: the talk permit, then the end tone on the speaker after PTT is up; nothing encoded
	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	settings(set_sig_dmr_end_air_chirp);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(600);
	req(RREQ_PTT, 0);
	run(2000);
	beep_get_stats(&b1);
	CHECK(sm.view.state == RS_IDLE && v_enc_tone == 0 && b1.played == b0.played + 2);

	// Both: the speaker's copies only
	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	settings(set_sig_dmr_both_air);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(600);
	req(RREQ_PTT, 0);
	run(2000);
	beep_get_stats(&b1);
	CHECK(v_enc_tone == 0 && b1.played == b0.played + 2);

	// A no-beep channel plays none
	start();
	chans[6].no_beep = true;
	req(RREQ_ZONE_POS, 5);
	run(50);
	settings(set_sig_dmr_both_air);
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(600);
	req(RREQ_PTT, 0);
	run(2000);
	beep_get_stats(&b1);
	CHECK(v_enc_tone == 0 && b1.played == b0.played);
	chans[6].no_beep = false;
}

static void test_dmr_permit_before_key(void)
{
	beep_stats_t b0, b1;
	uint32_t caps = board.caps;

	board.caps |= CAP_BEEP_NOT_ON_AIR;
	start();
	req(RREQ_ZONE_POS, 5);
	run(50);
	beep_get_stats(&b0);
	unsigned begins = sim.tx_begins;
	req(RREQ_PTT, 1);
	run(10);
	beep_get_stats(&b1);
	CHECK(sm.view.dmr.state == RDMR_TX_PERMIT && sim.tx_begins == begins && b1.played == b0.played + 1);
	run(600);
	beep_get_stats(&b1);
	CHECK(sm.view.dmr.state == RDMR_TX && sim.tx_begins == begins + 1 && b1.played == b0.played + 1);
	req(RREQ_PTT, 0);
	run(1000);
	CHECK(sm.view.state == RS_IDLE);

	// Talk permit off (the stack is configured again): no hold, no beep
	settings(set_no_permit);
	run(50);
	beep_get_stats(&b0);
	begins = sim.tx_begins;
	req(RREQ_PTT, 1);
	run(10);
	CHECK(sm.view.dmr.state != RDMR_TX_PERMIT && sim.tx_begins == begins + 1);
	run(600);
	beep_get_stats(&b1);
	CHECK(sm.view.dmr.state == RDMR_TX && b1.played == b0.played);
	req(RREQ_PTT, 0);
	run(1000);
	board.caps = caps;
}

// A short PTT press through a repeater: the wake-up goes on after the release, and the user hears the talk permit when
// the repeater answers (the call would have gone through) or the deny tone when none ever does
static void test_dmr_short_press_wake(void)
{
	beep_stats_t b0, b1;

	start();
	chans[6].tx_hz = 443500000;	// split: through a repeater
	req(RREQ_ZONE_POS, 0);
	req(RREQ_ZONE_POS, 5);
	run(50);
	CHECK(sm.view.dmr.rmo);
	sim.wake_repeater_on_csbk = true;
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(10);
	req(RREQ_PTT, 0);
	run(2000);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played + 1);	// the talk permit
	CHECK(sm.view.state == RS_IDLE && sm.view.dmr.state == RDMR_IDLE);

	start();
	chans[6].tx_hz = 443500000;
	req(RREQ_ZONE_POS, 0);
	req(RREQ_ZONE_POS, 5);
	run(50);
	sim.wake_repeater_on_csbk = false;
	beep_get_stats(&b0);
	req(RREQ_PTT, 1);
	run(10);
	req(RREQ_PTT, 0);
	run(4000);
	beep_get_stats(&b1);
	CHECK(b1.played == b0.played + 1);	// the deny tone, once
	CHECK(sm.view.state == RS_IDLE);

	chans[6].tx_hz = 438500000;
}

// DTMF on FM (radio-features.md 3.7): a key's tone lasts at least RADIO_DTMF_MIN_MS and as long as it is held, digits
// are RADIO_DTMF_GAP_MS apart, one digit waits in a rollover, and nothing sends outside an FM transmission PTT holds
static void dtmf(char d, bool down) { req(RREQ_DTMF, (uint8_t)d | (down ? 0x100 : 0)); }

#if CONFIG_MIC_AUTO
// Mic input auto in FM transmit (radio_sm fm_mic_auto): the board's FM mic reading feeds the loop each RADIO_FM_MIC_MS
// while an FM channel transmits; the first reading of a transmission only starts the meter; tones on the air hold it;
// receive, a digital channel and Off never read it
static struct {
	unsigned reads;
	hal_mic_level_t level;	// what the next readings say
	int8_t applied;
	unsigned applies;
} fmm;
static unsigned r_fm_mic(hal_mic_level_t *level)
{
	fmm.reads++;
	*level = fmm.level;
	return 160;
}
static void r_mic_input(int8_t steps) { (void)steps; }
static void fmm_apply(int8_t step)
{
	fmm.applied = step;
	fmm.applies++;
}
static const hal_radio_t fake_radio_fm_mic = {
	.init = r_init, .set_mode = r_set_mode, .rx = r_rx, .tx = r_tx, .tx_off = r_tx_off, .status = r_status,
	.audio = r_audio, .tx_tone = r_tx_tone, .tx_dtmf = r_tx_dtmf, .rx_sleep = r_rx_sleep, .tx_tail = r_tx_tail,
	.mic_input = r_mic_input, .mic_input_db = 1, .fm_mic_level = r_fm_mic,
};

static void test_fm_mic_auto(void)
{
	board.radio = &fake_radio_fm_mic;
	start();
	memset(&fmm, 0, sizeof(fmm));
	mic_auto_set_apply(fmm_apply);
	mic_auto_config(true, HAL_MIC_INPUT_DEFAULT, 1);
	// Receive: no reading
	run(500);
	CHECK(fmm.reads == 0);
	// FM transmit, a clipping talker: the first reading starts the meter, the next ones step down
	fmm.level = (hal_mic_level_t){ .peak = 32767, .power = 0x10000000u };
	req(RREQ_PTT, 1);
	run(RADIO_TICK_MS);
	CHECK(sm.view.state == RS_TX && fmm.reads == 1 && fmm.applies == 0);
	run(1000);
	CHECK(fmm.reads >= 45 && fmm.reads <= 52);		// one each 20 ms
	CHECK(fmm.applies == HAL_MIC_INPUT_DEFAULT - HAL_MIC_INPUT_MIN && fmm.applied == HAL_MIC_INPUT_MIN);
	// A DTMF tone on the air, from step 0 again: its readings clip but are dropped
	mic_auto_config(true, 0, 1);
	unsigned applies = fmm.applies;
	dtmf('5', true);
	run(200);
	CHECK(sm.view.dtmf == '5' && fmm.applies == applies);
	dtmf('5', false);
	run(RADIO_DTMF_MIN_MS);
	req(RREQ_PTT, 0);
	run(100);
	unsigned reads = fmm.reads;
	run(500);
	CHECK(fmm.reads == reads);				// back in receive: no more readings
	// Off: nothing read in FM transmit
	mic_auto_config(false, 0, 1);
	req(RREQ_PTT, 1);
	run(500);
	CHECK(fmm.reads == reads);
	req(RREQ_PTT, 0);
	run(100);
	// A digital channel transmits without the FM reading
	mic_auto_config(true, 0, 1);
	req(RREQ_ZONE_POS, 5);
	run(200);
	req(RREQ_PTT, 1);
	run(500);
	CHECK(sm.view.ch.mode == RADIO_MODE_DMR && fmm.reads == reads);
	req(RREQ_PTT, 0);
	run(500);
	mic_auto_set_apply(NULL);
	board.radio = &fake_radio;
}
#endif

static void test_dtmf(void)
{
	start();
	// Not transmitting: not ready, a key sends nothing
	CHECK(!sm.view.dtmf_ready);
	dtmf('5', true);
	dtmf('5', false);
	run(100);
	CHECK(hw.dtmf_calls == 0 && sm.view.dtmf_sent == 0);
	// PTT held on FM: ready at the next poll
	req(RREQ_PTT, 1);
	run(50);
	CHECK(sm.view.state == RS_TX && sm.view.dtmf_ready && sm.view.dtmf == 0);
	// A tap: the tone at once, held to the shortest length
	dtmf('5', true);
	CHECK(hw.dtmf == '5' && sm.view.dtmf == '5' && strcmp(sm.view.dtmf_digits, "5") == 0 && sm.view.dtmf_sent == 1);
	dtmf('5', false);
	run(RADIO_DTMF_MIN_MS - 30);
	CHECK(hw.dtmf == '5');
	run(30);
	CHECK(hw.dtmf == 0 && sm.view.dtmf == 0 && hw.dtmf_off[0] - hw.dtmf_on[0] >= RADIO_DTMF_MIN_MS &&
	      hw.dtmf_off[0] - hw.dtmf_on[0] < RADIO_DTMF_MIN_MS + RADIO_POLL_MS);
	CHECK(sm.view.state == RS_TX);
	// Held: as long as the key, ending with its release
	run(200);
	dtmf('1', true);
	run(400);
	CHECK(hw.dtmf == '1');
	dtmf('1', false);
	CHECK(hw.dtmf == 0 && hw.dtmf_off[1] - hw.dtmf_on[1] == 400);
	// The same digit again at once: it waits for the gap, so it decodes as two
	dtmf('1', true);
	CHECK(hw.dtmf == 0);
	dtmf('1', false);
	run(RADIO_DTMF_GAP_MS + RADIO_POLL_MS);
	CHECK(hw.dtmf_n == 3 && hw.dtmf_log[2] == '1' && hw.dtmf_on[2] - hw.dtmf_off[1] >= RADIO_DTMF_GAP_MS);
	run(200);
	CHECK(hw.dtmf == 0);
	// Rollover: a second key ends the first (after its shortest length) and follows after the gap; a third is dropped
	dtmf('3', true);
	run(150);
	dtmf('4', true);
	CHECK(hw.dtmf == 0);
	dtmf('6', true);
	run(RADIO_DTMF_GAP_MS + RADIO_POLL_MS);
	CHECK(hw.dtmf == '4');
	dtmf('3', false);
	dtmf('6', false);
	run(200);
	CHECK(hw.dtmf == '4');
	dtmf('4', false);
	CHECK(hw.dtmf == 0 && strcmp(sm.view.dtmf_digits, "51134") == 0 && sm.view.dtmf_sent == 5);
	// Not digits: nothing
	run(100);
	dtmf('E', true);
	dtmf('x', true);
	run(100);
	CHECK(hw.dtmf == 0 && sm.view.dtmf_sent == 5);
	// The view keeps the newest RADIO_DTMF_SHOWN
	const char *seq = "*#ABCD07";
	for (int i = 0; seq[i] != 0; i++) {
		dtmf(seq[i], true);
		dtmf(seq[i], false);
		run(RADIO_DTMF_MIN_MS + RADIO_DTMF_GAP_MS + RADIO_POLL_MS);
	}
	CHECK(strcmp(sm.view.dtmf_digits, "*#ABCD07") == 0 && sm.view.dtmf_sent == 13);
	// PTT released with a key held: the tone stops with the transmission, the digits go
	dtmf('9', true);
	CHECK(hw.dtmf == '9');
	req(RREQ_PTT, 0);
	CHECK(hw.dtmf == 0 && !sm.view.dtmf_ready && sm.view.dtmf_digits[0] == 0);
	dtmf('9', false);
	run(300);
	CHECK(sm.view.state == RS_IDLE && hw.dtmf == 0);

	// During a 1750 Hz burst: not ready; a burst starting while a digit sounds takes the air
	req(RREQ_PTT, 1);
	run(50);
	dtmf('2', true);
	CHECK(hw.dtmf == '2');
	req(RREQ_TONE_BURST, 1);
	CHECK(hw.dtmf == 0 && hw.tone_hz == RADIO_BURST_HZ);
	run(50);
	CHECK(!sm.view.dtmf_ready);
	dtmf('2', false);
	dtmf('3', true);
	run(50);
	CHECK(hw.dtmf == 0 && hw.dtmf_n == 15);
	dtmf('3', false);
	req(RREQ_TONE_BURST, 0);
	run(50);
	CHECK(sm.view.dtmf_ready);
	req(RREQ_PTT, 0);
	run(300);

	// The time-out with a key held: the tone goes with the transmitter
	settings(set_tot5);
	req(RREQ_PTT, 1);
	run(50);
	dtmf('8', true);
	run(5200);
	CHECK(sm.view.state == RS_TX_DENIED && hw.dtmf == 0 && !sm.view.dtmf_ready);
	dtmf('8', false);
	req(RREQ_PTT, 0);
	run(300);
	CHECK(sm.view.state == RS_IDLE);

	// A DMR channel: never ready
	req(RREQ_ZONE_POS, 5);
	run(50);
	req(RREQ_PTT, 1);
	run(100);
	CHECK(sm.view.state == RS_TX && !sm.view.dtmf_ready);
	int n = hw.dtmf_n;
	dtmf('1', true);
	run(50);
	CHECK(hw.dtmf_n == n);
	dtmf('1', false);
	req(RREQ_PTT, 0);
	run(300);

	// A board without tx_dtmf: never ready
	board.radio = &fake_radio_no_dtmf;
	req(RREQ_ZONE_POS, 0);
	run(50);
	req(RREQ_PTT, 1);
	run(100);
	CHECK(sm.view.state == RS_TX && !sm.view.dtmf_ready);
	req(RREQ_PTT, 0);
	run(300);
	board.radio = &fake_radio;
}

// DTMF and the DCS turn-off tail: the board's tone generator plays either, never both. A digit held through PTT release
// stops before the tail starts; keys during the tail send nothing; PTT again during the tail brings DTMF back
static void test_dtmf_tail(void)
{
	start();
	hw.has_tail = true;
	req(RREQ_PTT, 1);
	run(50);
	dtmf('7', true);
	CHECK(hw.dtmf == '7' && sm.view.dtmf_ready);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_TX && hw.tail_on && hw.dtmf == 0 && !sm.view.dtmf_ready && hw.mixed == 0);
	// A key during the tail (the held one let go, another pressed): nothing sends, the tail runs out
	dtmf('7', false);
	dtmf('8', true);
	run(RADIO_SUBTONE_TAIL_MS / 2);
	CHECK(sm.view.state == RS_TX && hw.tail_on && hw.dtmf == 0 && hw.dtmf_n == 1 && !sm.view.dtmf_ready);
	dtmf('8', false);
	run(RADIO_SUBTONE_TAIL_MS);
	CHECK(sm.view.state == RS_IDLE && !hw.tail_on && hw.dtmf == 0 && hw.dtmf_n == 1 && hw.mixed == 0);
	// PTT again during the tail: the tail stops and digits send again
	req(RREQ_PTT, 1);
	run(50);
	req(RREQ_PTT, 0);
	CHECK(hw.tail_on);
	run(50);
	req(RREQ_PTT, 1);
	run(50);
	CHECK(sm.view.state == RS_TX && !hw.tail_on && sm.view.dtmf_ready);
	dtmf('9', true);
	CHECK(hw.dtmf == '9' && hw.dtmf_n == 2);
	dtmf('9', false);
	run(RADIO_DTMF_MIN_MS + RADIO_POLL_MS);
	req(RREQ_PTT, 0);
	run(RADIO_SUBTONE_TAIL_MS + 50);
	CHECK(sm.view.state == RS_IDLE && !hw.tail_on && hw.mixed == 0);
	// With the roger beep: digit off, then the beep, then the tail
	settings(set_roger);
	req(RREQ_PTT, 1);
	run(50);
	dtmf('1', true);
	req(RREQ_PTT, 0);
	CHECK(hw.dtmf == 0 && sm.view.roger && !hw.tail_on);
	dtmf('1', false);
	run(2 * RADIO_ROGER_STEP_MS + 20);
	CHECK(hw.tail_on && hw.dtmf == 0);
	run(RADIO_SUBTONE_TAIL_MS + 50);
	CHECK(sm.view.state == RS_IDLE && hw.mixed == 0);
}

// The TX time-out while a tone is on the air: a 1750 Hz burst held past it, a roger beep running into it. And
// settings out of range (another firmware's record, a host tool) clamped when they arrive
static void set_tot5_roger(radio_settings_t *s) { s->tot_s = 5; s->tot_warn_s = 0; s->roger_beep = true; }

static void test_tot_tones_and_clamps(void)
{
	start();
	settings(set_tot5_roger);
	// The burst held: cut at the time-out, the tone off with the transmitter, denied until released
	int off = hw.tx_off_calls;
	req(RREQ_TONE_BURST, 1);
	CHECK(sm.view.state == RS_TX && hw.tone_hz == RADIO_BURST_HZ);
	run(5200);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_TIMEOUT);
	CHECK(!sm.view.tone_burst && hw.tone_hz == 0 && hw.tx_off_calls == off + 1);
	req(RREQ_TONE_BURST, 0);
	run(100);
	CHECK(sm.view.state == RS_IDLE);
	// PTT released just before the time-out: the roger beep starts and runs into it; nothing holds the deny
	req(RREQ_PTT, 1);
	run(4950);
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_TX && sm.view.roger);
	run(300);
	CHECK(sm.view.state != RS_TX && !sm.view.roger && hw.tone_hz == 0);
	run(300);
	CHECK(sm.view.state == RS_IDLE && hw.tx_off_calls == off + 2);

	radio_settings_t r = sm.set;
	r.beep_level = 250;
	r.vox_level = 40;
	r.rx_save = 9;
	r.reply_s = 99;
	r.roam_rssi_dbm = -127;
	r.roam_hyst_db = 0;
	r.roam_probe = 7;
	r.roam_check_s = 5;
	r.roam_beacon_s = 3;
	r.roam_beacon_len_s = 0;
	r.roam_survey = 9;
	radio_sm_set_settings(&sm, &r, now);
	CHECK(sm.set.beep_level == 100 && sm.set.vox_level == 10 && sm.set.rx_save == 3 && sm.set.reply_s == 30);
	CHECK(sm.set.roam_rssi_dbm == -125 && sm.set.roam_hyst_db == 1 && sm.set.roam_probe == 1);
	CHECK(sm.set.roam_check_s == 30 && sm.set.roam_beacon_s == 10 && sm.set.roam_beacon_len_s == 1 &&
	      sm.set.roam_survey == 1);
	r.reply_s = RADIO_REPLY_CODEPLUG;
	r.roam_rssi_dbm = -20;
	r.roam_hyst_db = 90;
	r.roam_check_s = 9000;
	r.roam_beacon_s = 9000;
	r.roam_beacon_len_s = 60;
	radio_sm_set_settings(&sm, &r, now);
	CHECK(sm.set.reply_s == RADIO_REPLY_CODEPLUG && sm.set.roam_rssi_dbm == -60 && sm.set.roam_hyst_db == 30);
	CHECK(sm.set.roam_check_s == 3600 && sm.set.roam_beacon_s == 600 && sm.set.roam_beacon_len_s == 10);
}

// A host audio session's PTT (USRP, docs/spec/usb-audio.md): the board's MCU audio path instead of the microphone, no
// roger beep, and an unkey of its own when the host's audio stops coming
static void test_host_audio(void)
{
	start();
	tap_hw = (typeof(tap_hw)){ .ok = true };
	settings(set_roger);
	int16_t pcm[AUDIO_BLOCK_SAMPLES] = { 0 };
	req(RREQ_PTT, 2);
	CHECK(sm.view.state == RS_TX && hw.tx_calls == 1 && tap_hw.calls == 1 && tap_hw.pull == audio_mux_fm_pull);
	for (int i = 0; i < 50; i++) {
		audio_mux_host_push(pcm, AUDIO_BLOCK_SAMPLES);
		run(20);
	}
	CHECK(sm.view.state == RS_TX);
	// Local PTT pressed and released meanwhile: the transmission keeps the host's source
	req(RREQ_PTT, 1);
	CHECK(sm.host_audio);
	// Released by the host: no roger beep (the host sends its own audio)
	req(RREQ_PTT, 0);
	CHECK(sm.view.state == RS_IDLE && hw.tx_off_calls == 1 && hw.tone_calls == 0);

	// The host's audio stops coming (its link switched away mid-transmission): unkeyed after a second
	req(RREQ_PTT, 2);
	CHECK(sm.view.state == RS_TX);
	run(AUDIO_MUX_HOST_STALE_MS - 100);
	CHECK(sm.view.state == RS_TX);
	run(200);
	CHECK(sm.view.state == RS_IDLE && hw.tx_off_calls == 2 && hw.tone_calls == 0);

	// A board that refuses the MCU audio: not keyed with the microphone instead
	tap_hw.ok = false;
	req(RREQ_PTT, 2);
	CHECK(sm.view.state == RS_TX_DENIED && sm.view.tx_deny == TXDENY_MODE && hw.tx_off_calls == 3);
	req(RREQ_PTT, 0);
	tap_hw.ok = true;

	// The local PTT afterwards is the microphone's again
	int calls = tap_hw.calls;
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && !sm.host_audio && tap_hw.calls == calls);
	req(RREQ_PTT, 0);
	run(500);
}

#if CONFIG_VOICE_PROMPTS
// Voice prompts' requests (voice-prompts.md 10): a key from the debug link, Say status's sentence, Say again stopping
// the sentence playing, a key the pack lacks giving the error beep, and nothing while transmitting. The pack is in
// RAM; the player plays through the beep path
static uint8_t vp_pack[4096];
static uint32_t vp_size;
static bool vp_read(void *ctx, uint32_t off, void *out, uint32_t n)
{
	(void)ctx;
	if (off > vp_size || n > vp_size - off) {
		return false;
	}
	memcpy(out, vp_pack + off, n);
	return true;
}
static void set_voice_off(radio_settings_t *s) { s->voice_level = 0; }

// The radio task's load (VOICE_AREA_LOAD): the RAM pack, counted
static unsigned vp_loads;
voice_pack_err_t radio_voice_area_test_load(void)
{
	vp_loads++;
	return voice_play_load_from(vp_read, NULL, sizeof vp_pack, true);
}

static void test_voice_requests(void)
{
	static const char *const keys[] = { "VOICE_LETTER_F", "VOICE_LETTER_M", "VOICE_BATTERY", "VOICE_NATO_A" };
	audio_mux_reset();
	start();
	settings(set_voice_off);		// explicit requests speak at every level, Off included
	vp_size = voice_test_pack(vp_pack, keys, 4);
	CHECK(voice_play_load_from(vp_read, NULL, sizeof vp_pack, true) == VOICE_PACK_OK);
	voice_stats_t v0, v1;
	beep_stats_t b0, b1;
	voice_get_stats(&v0);
	req2(RREQ_SAY, RADIO_SAY_KEY, voice_key_hash("VOICE_NATO_A"));
	CHECK(voice_busy() && voice_say_first() == voice_key_hash("VOICE_NATO_A"));
	run(1000);
	voice_get_stats(&v1);
	CHECK(!voice_busy() && v1.sentences == v0.sentences + 1);
	// Say status on FM channel Home: its letters (the pack has only M), then "F M" and the battery
	req2(RREQ_SAY, RADIO_SAY_STATUS, 0);
	const voice_clip_t *q;
	CHECK(voice_busy() && voice_say_first() == voice_key_hash("VOICE_LETTER_M") && voice_say_queue(&q) >= 3);
	// Say again while it speaks: stops it
	req2(RREQ_SAY, RADIO_SAY_AGAIN, 0);
	run(100);
	CHECK(!voice_busy());
	// Then Say again plays the last sentence once more
	req2(RREQ_SAY, RADIO_SAY_AGAIN, 0);
	CHECK(voice_busy() && voice_say_first() == voice_key_hash("VOICE_LETTER_M"));
	run(2000);
	// A key the pack lacks: an error beep, nothing to play
	beep_get_stats(&b0);
	req2(RREQ_SAY, RADIO_SAY_KEY, voice_key_hash("VOICE_NO_SUCH"));
	beep_get_stats(&b1);
	CHECK(!voice_busy() && b1.played == b0.played + 1);
	run(500);
	// Transmitting: nothing
	req(RREQ_PTT, 1);
	run(100);
	req2(RREQ_SAY, RADIO_SAY_KEY, voice_key_hash("VOICE_NATO_A"));
	CHECK(!voice_busy());
	req(RREQ_PTT, 0);
	run(500);
	voice_stop();
}

static void set_voice_1(radio_settings_t *s) { s->voice_level = 1; }
static void set_voice_2(radio_settings_t *s) { s->voice_level = 2; }
static void set_voice_3(radio_settings_t *s) { s->voice_level = 3; }
static uint32_t vp_sentences(void)
{
	voice_stats_t v;
	voice_get_stats(&v);
	return v.sentences;
}

// Runs until a new sentence starts (true) or ms pass
static bool vp_wait(uint32_t from, uint32_t ms)
{
	for (uint32_t t = 0; t < ms && vp_sentences() == from; t += 25) {
		run(25);
	}
	return vp_sentences() != from;
}

static unsigned vp_zero_calls;
static bool vp_zero(int16_t *pcm, unsigned count)
{
	memset(pcm, 0, count * sizeof(pcm[0]));
	return ++vp_zero_calls < 3u;
}

// The prompts the radio starts by itself, by level (voice-prompts.md 10): a channel's number at 1, its name or the
// VFO frequency at 2, the mode on a mode change, the scan's channel once the call is over, the caller at 3; and the
// DMR voice stream ducked 12 dB under a prompt
static void test_voice_levels(void)
{
	static const char *const keys[] = {
		"VOICE_DIGIT_1", "VOICE_DIGIT_2", "VOICE_DIGIT_5", "VOICE_DIGIT_9", "VOICE_WORD_TONE", "VOICE_WORD_OTHER",
		"VOICE_LETTER_D", "VOICE_LETTER_M", "VOICE_LETTER_R", "VOICE_POINT", "VOICE_MEGAHERTZ",
	};
	audio_mux_reset();
	start();
	vp_size = voice_test_pack(vp_pack, keys, 11);
	CHECK(voice_play_load_from(vp_read, NULL, sizeof vp_pack, true) == VOICE_PACK_OK);
	const voice_clip_t *q;

	// Off: a channel step says nothing
	settings(set_voice_off);
	uint32_t n0 = vp_sentences();
	req(RREQ_CH_STEP, 1);
	CHECK(sm.view.zone_pos == 1 && !voice_busy() && vp_sentences() == n0);
	// Level 1: the channel's number in its zone ("Home" is 1, "Tone" 2), not its name
	req(RREQ_ZONE_POS, 0);
	settings(set_voice_1);
	req(RREQ_CH_STEP, 1);
	CHECK(voice_busy() && voice_say_first() == voice_key_hash("VOICE_DIGIT_2") && voice_say_queue(&q) == 1);
	run(1000);
	// A mode change on the same channel: the mode's letters
	req(RREQ_MODE, RADIO_MODE_DMR);
	CHECK(sm.view.ch.mode == RADIO_MODE_DMR);
	CHECK(voice_busy() && voice_say_first() == voice_key_hash("VOICE_LETTER_D") && voice_say_queue(&q) == 3);
	run(1000);
	req(RREQ_MODE, RADIO_MODE_FM);
	run(1000);
	// Level 2: the name; the zone's name only when the zone changed
	settings(set_voice_2);
	req(RREQ_ZONE_POS, 4);
	CHECK(voice_busy() && voice_say_first() == voice_key_hash("VOICE_WORD_OTHER") && voice_say_queue(&q) == 1);
	run(1000);
	// The VFO: its frequency, with the point and the unit
	n0 = vp_sentences();
	req(RREQ_VFO, 1);
	CHECK(sm.view.vfo && vp_sentences() == n0 + 1u && voice_say_queue(&q) >= 2);
	run(3000);
	req(RREQ_VFO, 0);
	run(3000);
	// A request that moves nothing (the same position): nothing
	n0 = vp_sentences();
	req(RREQ_ZONE_POS, sm.view.zone_pos);
	CHECK(vp_sentences() == n0);
	// Transmitting: nothing
	req(RREQ_PTT, 1);
	run(100);
	req(RREQ_CH_STEP, 1);
	CHECK(!voice_busy());
	req(RREQ_PTT, 0);
	run(1000);

	// Level 2, the scan: it holds on "Other"; nothing while the call is heard, the name once it ended
	req(RREQ_ZONE_POS, 0);
	run(1000);
	signal_on(0, 145500000, 30, no_tone);
	req(RREQ_SCAN, RSCAN_ZONE);
	for (int i = 0; i < 200 && !(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD); i++) {
		run(25);
	}
	CHECK(sm.view.zone_pos == 4 && sm.view.scan_phase == SCAN_PH_HOLD);
	n0 = vp_sentences();
	run(2000);
	CHECK(vp_sentences() == n0 && !voice_busy());
	hw.sig[0].hz = 0;
	CHECK(vp_wait(n0, 2000) && voice_say_first() == voice_key_hash("VOICE_WORD_OTHER"));
	CHECK(sm.view.scan_phase == SCAN_PH_RESUME);
	run(RADIO_SCAN_DELAY_MS + 500);
	// ... and dropped when the scan was stopped before the call ended
	hw.sig[0].hz = 145500000;
	for (int i = 0; i < 400 && sm.view.scan_phase != SCAN_PH_HOLD; i++) {
		run(25);
	}
	CHECK(sm.view.scan_phase == SCAN_PH_HOLD);
	req(RREQ_SCAN, RSCAN_STOP);
	n0 = vp_sentences();
	hw.sig[0].hz = 0;
	CHECK(!vp_wait(n0, 3000));

	// Level 3: the DMR caller once the call is over; no ID database here, so its number (9995555)
	start();
	CHECK(voice_play_status() == VOICE_PACK_OK);
	settings(set_voice_3);
	req(RREQ_ZONE_POS, 5);
	run(2000);
	signal_on(0, 438500000, 30, no_tone);
	hw.sig[0].tdma = true;
	air.on = true;
	air.hz = 438500000;
	air.t0 = now + 300;
	air.dst = 9;
	air.lc_at = 1;
	for (int i = 0; i < 200 && sm.view.dmr.state != RDMR_RX; i++) {
		run(25);
	}
	CHECK(sm.view.dmr.state == RDMR_RX);
	n0 = vp_sentences();
	run(1000);
	CHECK(vp_sentences() == n0);
	air.on = false;
	hw.sig[0].hz = 0;
	CHECK(vp_wait(n0, 4000) && voice_say_first() == voice_key_hash("VOICE_DIGIT_9") && voice_say_queue(&q) == 7);
	run(4000);

	// Ducking: a prompt mixed into the voice stream leaves the stream at a quarter (-12 dB)
	int16_t blk[AUDIO_BLOCK_SAMPLES];
	vp_zero_calls = 0;
	beep_play_pcm(vp_zero, 100, true);
	bool mixed = false;
	for (int k = 0; k < 20 && !mixed; k++) {
		for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
			blk[i] = 4000;
		}
		beep_mix(blk);
		mixed = blk[0] != 4000;
	}
	bool quarter = mixed;
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		quarter &= blk[i] == 1000;
	}
	CHECK(quarter);
	for (int k = 0; k < 20; k++) {
		beep_mix(blk);
	}
	// A tone beep is not ducked
	beep_play(BEEP_KEY, 50, true);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		blk[i] = 4000;
	}
	beep_mix(blk);
	CHECK(blk[0] == 4000 || blk[0] > 2000);
	for (int k = 0; k < 20; k++) {
		beep_mix(blk);
	}
	voice_stop();
}

// A sentence the UI wrote in the text slot (RADIO_SAY_TEXT, voice-prompts.md 10.2): only at a level; a text by its
// clip, a value as a number and its unit, a name in words and letters; a miss silent but counted; an old seq dropped
static void say_text_post(const char *const *text, const uint8_t *kind, unsigned n)
{
	voice_text_t *t = voice_text_begin();
	for (unsigned p = 0; p < n; p++) {
		t->kind[p] = kind[p];
		snprintf(t->text[p], VOICE_TEXT_LEN, "%s", text[p]);
	}
	req2(RREQ_SAY, RADIO_SAY_TEXT, voice_text_commit());
}

// The queued clip i is the one stored under hash
static bool vp_is(const voice_clip_t *q, unsigned i, uint32_t hash)
{
	voice_clip_t c;
	return voice_pack_find(voice_play_pack(), hash, &c) && q[i].at == c.at;
}

static void test_voice_text(void)
{
	// Text clips are stored under their lower-case text's hash (voice_text_hash folds case)
	static const char *const keys[] = { "settings", "voice prompts", "VOICE_DIGIT_5", "VOICE_DIGIT_0",
					     "VOICE_WATTS", "VOICE_LETTER_K", "s", "talk to" };
	// The radio as test_voice_levels left it, idle
	vp_size = voice_test_pack(vp_pack, keys, 8);
	CHECK(voice_play_load_from(vp_read, NULL, sizeof vp_pack, true) == VOICE_PACK_OK);
	const voice_clip_t *q = NULL;
	static const char *const row[] = { "Settings", "Voice prompts", "50 s" };
	static const uint8_t row_kind[] = { VOICE_PART_PHRASE, VOICE_PART_PHRASE, VOICE_PART_VALUE };

	// Off: nothing, though the UI asked
	settings(set_voice_off);
	uint32_t n0 = vp_sentences();
	say_text_post(row, row_kind, 3);
	CHECK(!voice_busy() && vp_sentences() == n0);
	// Level 1: the title, the row, then "5 0" and the unit
	settings(set_voice_1);
	say_text_post(row, row_kind, 3);
	CHECK(voice_busy() && voice_say_queue(&q) == 5 && voice_say_first() == voice_text_hash("Settings"));
	CHECK(vp_is(q, 1, voice_text_hash("voice prompts")) && vp_is(q, 2, voice_key_hash("VOICE_DIGIT_5")) &&
	      vp_is(q, 4, voice_text_hash("s")));
	run(3000);
	// A label that is a value: the number and a unit with a VOICE_ key ("5W")
	static const char *const pw[] = { "5W" };
	static const uint8_t pw_kind[] = { VOICE_PART_PHRASE };
	say_text_post(pw, pw_kind, 1);
	CHECK(voice_busy() && voice_say_queue(&q) == 2 && vp_is(q, 1, voice_key_hash("VOICE_WATTS")));
	run(2000);
	// A miss: silent, no error beep, counted in vprompt.missing; a name is spelled
	static const char *const miss[] = { "Not in the pack", "K" };
	static const uint8_t miss_kind[] = { VOICE_PART_PHRASE, VOICE_PART_NAME };
	voice_stats_t v0, v1;
	beep_stats_t b0, b1;
	voice_get_stats(&v0);
	beep_get_stats(&b0);
	say_text_post(miss, miss_kind, 1);
	voice_get_stats(&v1);
	beep_get_stats(&b1);
	CHECK(!voice_busy() && b1.played == b0.played && v1.missing == v0.missing + 1u);
	say_text_post(miss, miss_kind, 2);
	CHECK(voice_busy() && voice_say_queue(&q) == 1 && voice_say_first() == voice_key_hash("VOICE_LETTER_K"));
	run(2000);
	// A composed row: the longest start the pack has ("Talk to"), then the rest as a name ("K5", spelled)
	static const char *const talk[] = { "Talk to  K5" };
	static const uint8_t talk_kind[] = { VOICE_PART_PHRASE };
	voice_get_stats(&v0);
	say_text_post(talk, talk_kind, 1);
	voice_get_stats(&v1);
	CHECK(voice_busy() && voice_say_queue(&q) == 3 && voice_say_first() == voice_text_hash("talk to") &&
	      vp_is(q, 1, voice_key_hash("VOICE_LETTER_K")) && vp_is(q, 2, voice_key_hash("VOICE_DIGIT_5")) &&
	      v1.missing == v0.missing);
	run(2000);
	// An old seq (the UI wrote a newer sentence before the radio task took this one): dropped
	voice_text_t *t = voice_text_begin();
	t->kind[0] = VOICE_PART_PHRASE;
	snprintf(t->text[0], VOICE_TEXT_LEN, "Settings");
	uint32_t old = voice_text_commit();
	(void)voice_text_begin();
	(void)voice_text_commit();
	n0 = vp_sentences();
	req2(RREQ_SAY, RADIO_SAY_TEXT, old);
	CHECK(!voice_busy() && vp_sentences() == n0);
	// The radio mirrors its level for the UI
	CHECK(voice_text_level() == 1u);
	settings(set_voice_off);
	CHECK(voice_text_level() == 0u);
	voice_stop();
}

// No pack loaded, as on a radio fresh from an update (Crucible builds have voice prompts on; releases carry no pack
// yet): at level 3 the prompts the radio starts, the menus' sentences and the caller say nothing and beep nothing.
// Only a Say key the user pressed answers with its one error beep (voice-prompts.md 10). Nothing is queued
static void test_voice_no_pack(void)
{
	start();
	memset(vp_pack, 0xFF, sizeof vp_pack);	// the erased voice area
	vp_size = sizeof vp_pack;
	CHECK(voice_play_load_from(vp_read, NULL, sizeof vp_pack, true) == VOICE_PACK_NONE && voice_play_pack() == NULL);
	settings(set_voice_3);
	uint32_t n0 = vp_sentences();
	beep_stats_t b0, b1;
	beep_get_stats(&b0);
	req(RREQ_ZONE_POS, 0);
	req(RREQ_CH_STEP, 1);
	run(500);
	req(RREQ_MODE, RADIO_MODE_DMR);
	run(500);
	static const char *const row[] = { "Voice prompts", "3" };
	static const uint8_t row_kind[] = { VOICE_PART_PHRASE, VOICE_PART_VALUE };
	say_text_post(row, row_kind, 2);
	run(500);
	beep_get_stats(&b1);
	CHECK(!voice_busy() && vp_sentences() == n0);
	CHECK(b1.played == b0.played);		// silent: no error beep for a prompt nobody asked for
	// Say status pressed: the one error beep, still no sentence
	req2(RREQ_SAY, RADIO_SAY_STATUS, 0);
	run(500);
	beep_get_stats(&b1);
	CHECK(!voice_busy() && vp_sentences() == n0 && b1.played == b0.played + 1);
	req(RREQ_MODE, RADIO_MODE_FM);
	run(500);
	settings(set_voice_off);
}

// A pack loaded over CPS-fast (voice-prompts.md 7.1): the pack closed while its area is written, opened and checked
// after, Voice prompts turned on at 1 from Off and saved, a level already set kept, a damaged pack leaving them Off
static void test_voice_area_load(void)
{
	static const char *const keys[] = { "VOICE_DIGIT_1", "VOICE_DIGIT_2" };
	start();
	settings(set_voice_off);
	vp_size = voice_test_pack(vp_pack, keys, 2);
	CHECK(voice_play_load_from(vp_read, NULL, sizeof vp_pack, true) == VOICE_PACK_OK);
	unsigned loads = vp_loads;
	voice_area_writing();
	run(50);
	CHECK(voice_play_pack() == NULL && voice_play_status() == VOICE_PACK_NONE && vp_loads == loads);
	CHECK(sm.set.voice_level == 0u);
	voice_area_written();
	run(50);
	CHECK(vp_loads == loads + 1u && voice_play_pack() != NULL);
	CHECK(sm.set.voice_level == 1u && voice_text_level() == 1u);
	settings_t st;
	settings_read(&st);
	CHECK((settings_voice_flags(&st) & SETTINGS_VOICE_LEVEL) == 1u);	// saved
	run(50);
	CHECK(vp_loads == loads + 1u);	// once per load

	// A level already chosen stays
	settings(set_voice_2);
	voice_area_writing();
	voice_area_written();
	run(50);
	CHECK(vp_loads == loads + 2u && sm.set.voice_level == 2u);

	// A pack whose body fails its check: no pack, Voice prompts stay Off
	settings(set_voice_off);
	vp_pack[vp_size - 1u] ^= 0x55u;
	voice_area_writing();
	voice_area_written();
	run(50);
	CHECK(vp_loads == loads + 3u && voice_play_pack() == NULL && sm.set.voice_level == 0u);
	vp_pack[vp_size - 1u] ^= 0x55u;
	settings_init();	// the saved level gone: later tests start from the defaults
}
#endif

int main(void)
{
#if CONFIG_TONE_SEARCH
	test_tone_search();
#endif
#if CONFIG_VOICE_PROMPTS
	test_voice_requests();
	test_voice_levels();
	test_voice_text();
	test_voice_no_pack();
	test_voice_area_load();
#endif
	test_radio_deadlines();
	test_scan_engine();
	test_scan_reverse_engine();
	test_scan_reverse_requests();
	test_scan_step_reads();
	test_scan_watch_engine();
	test_battery_module();
	test_beep_module();
	test_beep_echo();
	test_beep_tone();
	test_beep_sweep();
	test_beep_custom();
	test_vibe_module();
	test_zone_scan();
	test_scan_software_ctcss();
	test_zone_priority_watch();
	test_scan_delay();
	test_scan_resume_hold();
	test_scan_board_dwell();
	test_scan_ptt_and_modes();
	test_vfo_scan();
	test_vfo_scan_split();
	test_vfo_scan_tx_checks();
	test_scan_stop_times();
	test_scan_early_exit();
	test_mixed_scan();
	test_scan_dmr_mid_call();
	test_scan_skip_reply_window();
	test_vfo_scan_skip_reply_window();
	test_zone_priority_reply_window();
	test_scan_led();
	test_scan_dmr_digital_monitor();
	test_fm_monitor_latch_not_dmr_hear_all();
	test_scan_monitor_press_across_stops();
	test_scan_mixed_frequency();
	test_scan_dmr_kept_timing();
	test_scan_dmr_noise_deaf();
	test_scan_dmr_high_floor();
	test_dual_watch();
#if CONFIG_DUAL_WATCH
	test_standalone_vfo_swap();
	test_dual_wait();
	test_dual_digital_busy();
	test_dual_fm_reply_before_look();
	test_dual_fm_open_squelch_wait();
	test_dual_resume_time();
	test_dual_look_mutes_dmr();
	test_dual_reply_window_kept();
	test_dual_requests();
	test_dual_rx2();
	test_dual_rx2_sense();
	test_dual_rx2_talk();
#endif
	test_tot_and_beeps();
	test_dmr_tot_warning();
	test_mux_reset_after_dmr();
	test_beep_follows_volume();
	test_beep_volume_cap();
	test_beep_knob_cap();
	test_bcl_inhibit();
	test_bcl_open_channel();
	test_dmr_busy_quiet();
	test_rx_open();
	test_tx_limit();
	test_roger_burst();
	test_burst_key();
	test_channel_burst();
	test_burst_deadlines();
	test_burst_key_host_overlap();
	test_burst_key_denied();
	test_burst_power_off();
	test_burst_stray_up();
	test_dtmf();
#if CONFIG_MIC_AUTO
	test_fm_mic_auto();
#endif
	test_subtone_tail();
	test_dtmf_tail();
	test_tot_tones_and_clamps();
	test_vox();
	test_vox_burst();
	test_battery();
	test_no_battery();
	test_supply_voltage();
	test_battery_save();
	test_battery_save_brief_open();
	test_battery_save_slotted();
	test_dmr_beeps();
	test_dmr_permit_before_key();
	test_sig_fm();
	test_sig_dmr();
	test_sig_dmr_end_gate();
	test_dmr_mic_gate_board();
	test_sig_dmr_air();
	test_tone_keys();
	test_dmr_short_press_wake();
	test_vibrate();
	test_host_audio();
	printf("# radioFeaturesTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures != 0;
}
