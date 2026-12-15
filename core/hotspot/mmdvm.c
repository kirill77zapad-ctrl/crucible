// SPDX-License-Identifier: MIT AND GPL-3.0-or-later
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Henri Lavikainen OH6HL (changes)
// Copyright (c) 2026 David Behnke
// The MMDVM modem protocol: framer and responder (see mmdvm.h)
#include <string.h>
#include "hotspot/mmdvm.h"
#include "hotspot/hotspot.h"
#include "product.h"		// the name users see (Crucible)
#if CONFIG_HOTSPOT_AIR
#include "hotspot/hotspotAir.h"
#endif

#define DESCRIPTION_MAX		96	// any build ID plus an extension suffix fits (docs/spec/gotchas.md 8.11)
// a modem doesn't acknowledge DMR data frames (it only NAKs a refused one); hosts don't wait for an answer
#define ACK_DMR_DATA		0
#define MODES_KNOWN		(MMDVM_MODE_BIT_DMR | MMDVM_MODE_BIT_POCSAG)	// enable bits we keep (and report)

// ---- Framer ----

void mmdvm_framer_reset(mmdvm_framer_t *f)
{
	f->len = 0;
	f->need = 0;
	f->skip = 0;
}

uint16_t mmdvm_framer_byte(mmdvm_framer_t *f, uint8_t b)
{
	if (f->skip > 0) {
		f->skip--;
		return 0;
	}
	if (f->len == 0) {
		if (b != MMDVM_FRAME_START) {
			f->junk++;
			return 0;
		}
		f->buf[f->len++] = b;
		return 0;
	}
	if (f->len == 1) {
		if (b == 0) {
			// Protocol 2 long frame: E0 00 <length - 255> ...: not for us, skip it whole
			f->buf[f->len++] = b;
			return 0;
		}
		if (b < 3) {
			// Not a frame; this byte may start the next one
			f->skipped++;
			f->len = 0;
			return mmdvm_framer_byte(f, b);
		}
		f->need = b;
		f->buf[f->len++] = b;
		return 0;
	}
	if ((f->len == 2) && (f->need == 0)) {
		f->skipped++;
		f->skip = (uint16_t)(b + 255 - 3);
		f->len = 0;
		return 0;
	}
	f->buf[f->len++] = b;
	if (f->len < f->need) {
		return 0;
	}
	uint16_t n = f->len;
	f->len = 0;
	f->need = 0;
	return n;
}

// ---- Responder ----

static const mmdvm_io_t *io;
static const mmdvm_ext_t *ext;
#if CONFIG_HOTSPOT_SPLIT
static const mmdvm_ext_t *ext_prio;	// the split duplex extension

// The SFR's extension, unless a split role owns the session (then the SFR's trigger and hooks stay out)
static const mmdvm_ext_t *sfr_ext(void)
{
	if ((ext_prio != NULL) && (ext_prio->owns != NULL) && ext_prio->owns()) {
		return NULL;
	}
	return ext;
}
#define EXT	(sfr_ext())
#else
#define EXT	ext
#endif
static uint32_t last_frame_ms;
static bool trial;		// mmdvm_trial_begin: no modem until a second host-like frame
static bool trial_heard;	// the trial's first host-like frame came (answered, modem not taken)
static uint8_t state = MMDVM_MODE_IDLE;
static uint8_t modes = MMDVM_MODE_BIT_DMR;
static bool simplex = true;
static uint32_t rx_hz, tx_hz;

void mmdvm_send(uint8_t command, const uint8_t *payload, uint8_t len)
{
	uint8_t frame[MMDVM_FRAME_MAX];

	if ((io == NULL) || (len > (MMDVM_FRAME_MAX - 3))) {
		return;
	}
	frame[0] = MMDVM_FRAME_START;
	frame[1] = (uint8_t)(len + 3);
	frame[2] = command;
	if (len > 0) {
		memcpy(frame + 3, payload, len);
	}
	io->write(frame, (size_t)len + 3);
}

static void ack(uint8_t command)
{
	mmdvm_send(MMDVM_ACK, &command, 1);
}

static void nak(uint8_t command, uint8_t reason)
{
	uint8_t p[2] = { command, reason };

	mmdvm_send(MMDVM_NAK, p, 2);
}

// The enable bits SET_CONFIG keeps: a raw air mode's only where the board's provider can carry it
static uint8_t modes_known(void)
{
	uint8_t k = MODES_KNOWN;

#if CONFIG_HOTSPOT_AIR
	for (uint8_t i = 0; hotspot_air_mode_at(i) != NULL; i++) {
		if (hotspot_air_available(hotspot_air_mode_at(i))) {
			k |= hotspot_air_mode_at(i)->mode_bit;
		}
	}
#endif
	return k;
}

#if CONFIG_HOTSPOT_AIR
// The raw air mode the host enabled for state st (NULL: none)
static const hotspot_air_mode_t *air_enabled(uint8_t st)
{
	const hotspot_air_mode_t *m = hotspot_air_by_mode(st);

	return (m != NULL) && (modes & m->mode_bit) ? m : NULL;
}

// The enabled raw air modes' bits
static uint8_t air_bits(void)
{
	uint8_t b = 0;

	for (uint8_t i = 0; hotspot_air_mode_at(i) != NULL; i++) {
		b |= hotspot_air_mode_at(i)->mode_bit;
	}
	return modes & b;
}

// The enabled raw modes whose space is past the protocol 1 base status, where the SFR's debug bytes go (M17's at frame
// offset 13). NXDN's, YSF's and D-Star's are inside the base (frame offsets 11, 9 and 6) and leave the SFR alone
static uint8_t air_bits_past_base(void)
{
	uint8_t b = 0;

	for (uint8_t i = 0; hotspot_air_mode_at(i) != NULL; i++) {
		if (hotspot_air_mode_at(i)->status_at >= (MMDVM_STATUS_BASE_LEN - 3)) {
			b |= hotspot_air_mode_at(i)->mode_bit;
		}
	}
	return modes & b;
}

// Who holds the radio (docs/spec/hotspot-air.md 4): the mode of the host's state; in idle, without DMR, the first raw
// mode enabled (one listens at a time: the radio has one receiver). DMR and a raw mode together listen for DMR in idle;
// RF of the raw mode is heard only in its state
static void air_select(void)
{
	const hotspot_air_mode_t *on = air_enabled(state);

	if ((on == NULL) && (state == MMDVM_MODE_IDLE) && !(modes & MMDVM_MODE_BIT_DMR)) {
		for (uint8_t i = 0; (on == NULL) && (hotspot_air_mode_at(i) != NULL); i++) {
			on = air_enabled(hotspot_air_mode_at(i)->mode);
		}
	}
	if ((on == NULL) && (state == MMDVM_MODE_POCSAG) && !(modes & MMDVM_MODE_BIT_DMR)) {
		for (uint8_t i = 0; (on == NULL) && (hotspot_air_mode_at(i) != NULL); i++) {
			on = air_enabled(hotspot_air_mode_at(i)->mode);	// received, not passed up
		}
	}
#if CONFIG_HOTSPOT_SPLIT
	if ((ext_prio != NULL) && (ext_prio->owns != NULL) && ext_prio->owns()) {
		on = NULL;	// a split role has the modem
	}
#endif
	hotspot_air_set_uplink(state != MMDVM_MODE_POCSAG);
	hotspot_air_want(on);
}

// The SFR and a raw air mode whose space is past the base status exclude each other: the space is in the bytes the
// SFR's debug bytes would take (M17's at offset 13), so the SFR is never turned on while one is enabled. A mode inside
// the base runs with the SFR (docs/spec/hotspot-air.md 3)
#define SFR_SIMPLEX	(simplex || (air_bits_past_base() != 0))
#else
#define SFR_SIMPLEX	simplex
#endif

void mmdvm_init(const mmdvm_io_t *i)
{
	io = i;
	mmdvm_end();
}

void mmdvm_set_ext(const mmdvm_ext_t *e)
{
	ext = e;
}

#if CONFIG_HOTSPOT_SPLIT
void mmdvm_set_ext_priority(const mmdvm_ext_t *e)
{
	ext_prio = e;
}

void mmdvm_ext_refresh(void)
{
	if ((EXT != NULL) && (EXT->config_changed != NULL)) {
		EXT->config_changed(SFR_SIMPLEX, rx_hz, tx_hz);
	}
}
#endif

void mmdvm_end(void)
{
#if CONFIG_HOTSPOT_SPLIT
	if ((ext_prio != NULL) && (ext_prio->end != NULL)) {
		ext_prio->end();	// a split role ends with the session (split-duplex.md 2)
	}
#endif
	hotspot_stop();
	last_frame_ms = 0;
	trial = false;
	trial_heard = false;
	state = MMDVM_MODE_IDLE;
	modes = MMDVM_MODE_BIT_DMR;
	simplex = true;
	rx_hz = 0;
	tx_hz = 0;
#if CONFIG_HOTSPOT_AIR
	hotspot_air_want(NULL);
#endif
	if ((EXT != NULL) && (EXT->config_changed != NULL)) {
		EXT->config_changed(SFR_SIMPLEX, rx_hz, tx_hz);	// a new session starts without the extension's mode
	}
}

void mmdvm_trial_begin(void)
{
	trial = true;
	trial_heard = false;
}

bool mmdvm_in_trial(void)
{
	return trial;
}

// A frame a host could send first, with the payload length its command takes (spec 2, 3.1)
static bool host_like(uint8_t command, const uint8_t *p, uint8_t plen)
{
	switch (command) {
	case MMDVM_GET_VERSION:
	case MMDVM_GET_STATUS:
		return plen == 0;
	case MMDVM_SET_MODE:
#if CONFIG_HOTSPOT_AIR
		if ((plen == 1) && (hotspot_air_by_mode(p[0]) != NULL)) {
			return true;
		}
#endif
		return (plen == 1) && ((p[0] == MMDVM_MODE_IDLE) || (p[0] == MMDVM_MODE_DMR) || (p[0] == MMDVM_MODE_POCSAG));
	case MMDVM_SET_FREQ:
		return plen >= 9;
	case MMDVM_SET_CONFIG:
		return plen >= 7;
#if CONFIG_HOTSPOT_SPLIT
	case MMDVM_RFOUNDRY_SPLIT:
		return plen >= 1;	// its subcommand
#endif
	default:
		return false;
	}
}

uint32_t mmdvm_last_frame_ms(void)
{
	return last_frame_ms;
}

static void get_version(void)
{
	uint8_t p[1 + DESCRIPTION_MAX];
	uint8_t n = 0;
	const char *d = (io->description != NULL) ? io->description : RFOUNDRY_PRODUCT;

	p[0] = MMDVM_PROTOCOL_VERSION;
	while ((d[n] != '\0') && (n < DESCRIPTION_MAX)) {
		p[1 + n] = (uint8_t)d[n];
		n++;
	}
	if ((ext != NULL) && (ext->version_suffix != NULL) && (n < DESCRIPTION_MAX)) {
		char suffix[DESCRIPTION_MAX];
		uint8_t s = ext->version_suffix(suffix, (uint8_t)(DESCRIPTION_MAX - n));

		for (uint8_t i = 0; (i < s) && (n < DESCRIPTION_MAX); i++) {
			p[1 + n++] = (uint8_t)suffix[i];
		}
	}
#if CONFIG_HOTSPOT_AIR
	// A raw mode's marker: the text its hosts look for before they use it (M17: hotspot-m17.md 2)
	for (uint8_t i = 0; hotspot_air_mode_at(i) != NULL; i++) {
		const hotspot_air_mode_t *am = hotspot_air_mode_at(i);

		for (const char *m = am->marker; (m != NULL) && hotspot_air_available(am) && (*m != '\0') &&
		     (n < DESCRIPTION_MAX); m++) {
			p[1 + n++] = (uint8_t)*m;
		}
	}
#endif
#if CONFIG_HOTSPOT_SPLIT
	if ((ext_prio != NULL) && (ext_prio->version_suffix != NULL) && (n < DESCRIPTION_MAX)) {
		char suffix[DESCRIPTION_MAX];	// " SPLIT1", announced role or not (split-duplex.md 3.7)
		uint8_t s = ext_prio->version_suffix(suffix, (uint8_t)(DESCRIPTION_MAX - n));

		for (uint8_t i = 0; (i < s) && (n < DESCRIPTION_MAX); i++) {
			p[1 + n++] = (uint8_t)suffix[i];
		}
	}
#endif
	mmdvm_send(MMDVM_GET_VERSION, p, (uint8_t)(1 + n));
}

static void get_status(void)
{
	uint8_t p[MMDVM_STATUS_BASE_LEN - 3 + MMDVM_STATUS_EXTRA_MAX];
	uint8_t n = MMDVM_STATUS_BASE_LEN - 3;
	uint8_t flags = 0;
	bool dmr = hotspot_running() && (modes & MMDVM_MODE_BIT_DMR);
#if CONFIG_HOTSPOT_AIR
	dmr = dmr && (hotspot_air_on() == NULL);	// a raw mode holds the radio: no DMR frames now
#endif
	uint8_t slot1 = 0, slot2 = dmr ? hotspot_space() : 0;

	memset(p, 0, sizeof(p));
	if (hotspot_transmitting()) {
		flags |= MMDVM_STATUS_TX;
	}
	if (hotspot_rx_overflow()) {
		flags |= MMDVM_STATUS_RX_OVERFLOW;
	}
	if (hotspot_tx_overflow()) {
		flags |= MMDVM_STATUS_TX_OVERFLOW;
	}
	if (hotspot_carrier()) {
		flags |= MMDVM_STATUS_CD;
	}
#if CONFIG_HOTSPOT_AIR
	if (hotspot_air_transmitting()) {
		flags |= MMDVM_STATUS_TX;
	} else if (hotspot_air_carrier()) {
		flags |= MMDVM_STATUS_CD;
	}
	if (hotspot_air_rx_overflow()) {
		flags |= MMDVM_STATUS_RX_OVERFLOW;
	}
	if (hotspot_air_tx_overflow()) {
		flags |= MMDVM_STATUS_TX_OVERFLOW;
	}
#endif
	if ((EXT != NULL) && (EXT->status_flags != NULL)) {
		flags |= EXT->status_flags();
	}
	if ((EXT != NULL) && (EXT->space != NULL)) {
		EXT->space(&slot1, &slot2);	// SFR: both carry the outbound slot's space (spec 6.2)
	}
#if CONFIG_HOTSPOT_SPLIT
	if ((ext_prio != NULL) && (ext_prio->status_flags != NULL)) {
		flags |= ext_prio->status_flags();
	}
	if ((ext_prio != NULL) && (ext_prio->space != NULL)) {
		ext_prio->space(&slot1, &slot2);	// a split TX half: both slots' space (split-duplex.md 4.1)
	}
#endif
	if (hotspot_guard_cooling()) {
		slot1 = slot2 = 0;	// the transmit guard's cool-down: whichever mode said otherwise (mmdvm-protocol.md 2.15)
	}
	p[0] = modes & modes_known();
	p[1] = state;
	p[2] = flags;
	p[4] = slot1;		// DMR slot 1: 0 in simplex (the spec allows 0 or 10; the host then never writes DATA1)
	p[5] = slot2;		// DMR slot 2: frames the host may send
	p[9] = 0;		// POCSAG space: 0, the host never writes pages (spec 2.6)
#if CONFIG_HOTSPOT_AIR
	if (air_bits() != 0) {
		// Each enabled raw mode's space at its offset, while it can take frames: in idle or its own state. A host
		// reads M17's (13) in any status of 14 bytes or more, so the SFR's bytes never follow one past the base (the
		// SFR is off then, SFR_SIMPLEX)
		for (uint8_t i = 0; hotspot_air_mode_at(i) != NULL; i++) {
			const hotspot_air_mode_t *am = hotspot_air_mode_at(i);

			if (!(modes & am->mode_bit) || (am->status_at >= sizeof(p))) {
				continue;
			}
			bool can = hotspot_running() && ((state == MMDVM_MODE_IDLE) || (state == am->mode));

			p[am->status_at] = can ? hotspot_air_space(am) : 0;
			if (n <= am->status_at) {
				n = (uint8_t)(am->status_at + 1);
			}
		}
	}
	bool sfr_bytes = (air_bits_past_base() == 0);	// no raw mode's space where the SFR's bytes would go
#else
	bool sfr_bytes = true;
#endif
	if (sfr_bytes && (EXT != NULL) && (EXT->status_extra != NULL)) {
		n = (uint8_t)(n + EXT->status_extra(p + n, MMDVM_STATUS_EXTRA_MAX));
	}
	mmdvm_send(MMDVM_GET_STATUS, p, n);
}

static void set_config(const uint8_t *p, uint8_t len)
{
	if (len < 7) {
		nak(MMDVM_SET_CONFIG, MMDVM_NAK_INVALID);
		return;
	}
	bool state_ok = (p[3] == MMDVM_MODE_IDLE) || (p[3] == MMDVM_MODE_DMR) || (p[3] == MMDVM_MODE_POCSAG);

#if CONFIG_HOTSPOT_AIR
	// A raw mode's state, with its bit enabled and its provider able. (Its own TX level and hang, such as M17's at
	// offsets 21 and 22, are not used: the deviation is its profile's, and a simplex modem has no TX hang)
	const hotspot_air_mode_t *am = hotspot_air_by_mode(p[3]);

	state_ok = state_ok || ((am != NULL) && (p[1] & modes_known() & am->mode_bit));
#endif
	if (!state_ok) {
		nak(MMDVM_SET_CONFIG, MMDVM_NAK_INVALID);
		return;
	}
	if (p[6] > 15) {
		nak(MMDVM_SET_CONFIG, MMDVM_NAK_INVALID);	// color code
		return;
	}
	simplex = (p[0] & MMDVM_CONFIG_SIMPLEX) != 0;
	modes = p[1] & modes_known();	// other modes asked for are simply not enabled
	state = p[3];
	hotspot_set_uplink(state != MMDVM_MODE_POCSAG);
	hotspot_config(p[6], simplex, (uint16_t)(p[2] * 10));
	if ((EXT != NULL) && (EXT->config_changed != NULL)) {
		EXT->config_changed(SFR_SIMPLEX, rx_hz, tx_hz);
	}
#if CONFIG_HOTSPOT_AIR
	hotspot_air_config(p, len);	// a mode's own settings (YSF: low deviation), before the mode is chosen
	air_select();
#endif
	ack(MMDVM_SET_CONFIG);
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void set_freq(const uint8_t *p, uint8_t len)
{
	if (len < 9) {
		nak(MMDVM_SET_FREQ, MMDVM_NAK_INVALID);
		return;
	}
	uint32_t rx = le32(p + 1);
	uint32_t tx = le32(p + 5);
	uint8_t level = (len >= 10) ? p[9] : 255;	// p[10..13]: the POCSAG frequency, not used

	if (!hotspot_set_freq(rx, tx, level)) {
		nak(MMDVM_SET_FREQ, MMDVM_NAK_INVALID);
		return;
	}
	rx_hz = rx;
	tx_hz = tx;
	if ((EXT != NULL) && (EXT->config_changed != NULL)) {
		EXT->config_changed(SFR_SIMPLEX, rx_hz, tx_hz);
	}
	ack(MMDVM_SET_FREQ);
}

// POCSAG (06) is accepted so a Pi-Star style host with DAPNET on gets no NAK: DMR keeps being received but isn't passed
// up while in it, and no page is ever sent (status POCSAG space 0, POCSAG_DATA NAK 2; spec 2.6)
static void set_mode(const uint8_t *p, uint8_t len)
{
	bool known = (len >= 1) && ((p[0] == MMDVM_MODE_IDLE) || (p[0] == MMDVM_MODE_DMR) || (p[0] == MMDVM_MODE_POCSAG));

#if CONFIG_HOTSPOT_AIR
	// A raw mode's state: taken once the mode is enabled; NAK 4 otherwise, as the reference modems answer
	known = known || ((len >= 1) && (air_enabled(p[0]) != NULL));
#endif
	if (!known) {
		nak(MMDVM_SET_MODE, MMDVM_NAK_INVALID);
		return;
	}
	if ((p[0] == MMDVM_MODE_DMR) && !(modes & MMDVM_MODE_BIT_DMR)) {
		nak(MMDVM_SET_MODE, MMDVM_NAK_WRONG_MODE);
		return;
	}
	if ((p[0] == MMDVM_MODE_IDLE) && (state != MMDVM_MODE_IDLE)) {
		hotspot_net_idle();	// a call on air ends with its terminator, the queue is dropped (spec 2.6)
	}
	state = p[0];
	hotspot_set_uplink(state != MMDVM_MODE_POCSAG);
#if CONFIG_HOTSPOT_AIR
	air_select();
#endif
	ack(MMDVM_SET_MODE);
}

// SEND_CWID (spec 2.11): only in idle with nothing on air, else NAK 5. Accepted requests are ACKed at once (the SDR
// bench waits 1 s for it and treats a NAK as an error) and handed to the radio core's cw_id op. On a radio without CW keying
// the ACK still goes out but no ID is sent; hotspot_stats_t counts it (cwid_unsent). An operator who relies on the
// modem's CW ID for licensing must identify another way there (SDR bench: leave cwid unset)
static void send_cwid(const uint8_t *p, uint8_t len)
{
	if ((state != MMDVM_MODE_IDLE) || hotspot_transmitting()) {
		nak(MMDVM_SEND_CWID, MMDVM_NAK_FULL);
		return;
	}
	ack(MMDVM_SEND_CWID);
	hotspot_cwid(p, len);
}

static void dmr_data(uint8_t command, const uint8_t *p, uint8_t len, uint32_t now_ms)
{
#if CONFIG_HOTSPOT_AIR
	if (hotspot_air_on() != NULL) {
		nak(command, MMDVM_NAK_WRONG_MODE);	// a raw mode holds the radio (its state, or being given back)
		return;
	}
#endif
	if (hotspot_alt_active() && (len == (1 + MMDVM_DMR_FRAME_LEN)) && (modes & MMDVM_MODE_BIT_DMR) &&
	    (state != MMDVM_MODE_POCSAG)) {
		// SFR (spec 6.2): either slot's command carries the outbound slot's stream
		if (state == MMDVM_MODE_IDLE) {
			state = MMDVM_MODE_DMR;
		}
		uint8_t r = hotspot_alt_net_frame(command, p[0], p + 1, now_ms);

		if (r != 0) {
			nak(command, r);
		} else {
			ack(command);	// each frame ACKed or NAKed in SFR mode (spec 6.2)
		}
		return;
	}
	if (command == MMDVM_DMR_DATA1) {
		nak(command, MMDVM_NAK_WRONG_MODE);	// simplex: slot 2 only
		return;
	}
	if (len != (1 + MMDVM_DMR_FRAME_LEN)) {
		nak(command, MMDVM_NAK_INVALID);	// exactly 37 bytes (spec 2.8)
		return;
	}
	if (!hotspot_running() || !(modes & MMDVM_MODE_BIT_DMR) || (state == MMDVM_MODE_POCSAG)) {
		nak(command, MMDVM_NAK_WRONG_MODE);
		return;
	}
	if (state == MMDVM_MODE_IDLE) {
		state = MMDVM_MODE_DMR;		// as a modem does when DMR traffic starts
	}
	uint8_t r = hotspot_net_frame(p[0], p + 1, now_ms);

	if (r != 0) {
		nak(command, r);
	} else if (ACK_DMR_DATA) {
		ack(command);
	}
}

#if CONFIG_HOTSPOT_AIR
// A raw mode's data from the host (M17_LINK_SETUP, M17_STREAM, M17_PACKET, M17_EOT ...): 00 and one frame of on-air
// bits, all queued alike (the sync word inside says what it is). Nothing on success; NAK 4 for a bad length, 2 for the
// mode not enabled or another state, 5 for a full buffer. Data in idle switches to the mode, as the reference modems do
// (hotspot-air.md 5)
static void air_data(const hotspot_air_mode_t *am, uint8_t command, const uint8_t *p, uint8_t len, uint32_t now_ms)
{
	if (!hotspot_air_available(am)) {
		nak(command, MMDVM_NAK_WRONG_MODE);
		return;
	}
	if ((am->net_slots != NULL) ? (am->net_slots(command, len) == 0) : (len != (1 + am->frame_bytes))) {
		nak(command, MMDVM_NAK_INVALID);
		return;
	}
	if (!hotspot_running() || !(modes & am->mode_bit) || ((state != MMDVM_MODE_IDLE) && (state != am->mode))) {
		nak(command, MMDVM_NAK_WRONG_MODE);
		return;
	}
	bool switched = (state == MMDVM_MODE_IDLE);

	if (switched) {
		state = am->mode;	// its data in idle switches to it, as the reference modems do ...
		air_select();
	}
	uint8_t r = hotspot_air_net_cmd(am, command, p, len, now_ms);

	if (r != 0) {
		if (switched && (r == MMDVM_NAK_WRONG_MODE)) {
			state = MMDVM_MODE_IDLE;	// ... only when the frame is taken (DMR still on air: try again)
			air_select();
		}
		nak(command, r);
	}
}
#endif

bool mmdvm_frame(const uint8_t *frame, uint16_t len, uint32_t now_ms)
{
	if ((len < 3) || (frame[0] != MMDVM_FRAME_START) || (frame[1] != len)) {
		return true;
	}
	uint8_t command = frame[2];
	const uint8_t *p = frame + 3;
	uint8_t plen = (uint8_t)(len - 3);
	bool hold = false;		// answer, but don't take the modem yet

	if (trial) {
		if (!host_like(command, p, plen)) {
			return false;	// noise that framed by chance: no reply, no modem
		}
		if (!trial_heard) {
			trial_heard = true;
			hold = true;	// a host waits for this reply (GET_VERSION) before its next command
		} else {
			trial = false;	// two in a row: a host
		}
	}
	last_frame_ms = (now_ms != 0) ? now_ms : 1;
#if CONFIG_HOTSPOT_SPLIT && CONFIG_HOTSPOT_AIR
	// A raw mode holds the radio (its state, or being given back): the DMR modem is stopped, so no split role can start
	// or pass DMR frames until the mode has given it back (docs/spec/hotspot-air.md 4). air_select() keeps a role that
	// came first from being taken over; this keeps a role from coming second
	if ((ext_prio != NULL) && (hotspot_air_on() != NULL)) {
		if (command == MMDVM_RFOUNDRY_SPLIT) {
			nak(command, MMDVM_NAK_WRONG_MODE);	// the hotspot runs: a mode holds the radio
			return true;
		}
	} else
#endif
#if CONFIG_HOTSPOT_SPLIT
	if ((ext_prio != NULL) && (ext_prio->frame != NULL) && ext_prio->frame(command, p, plen, now_ms)) {
		if (!hold && !hotspot_running()) {
			hotspot_start(now_ms);
		}
		return true;	// command 0xD6, or a standard command a split role answers (split-duplex.md 3, 4)
	}
#endif

	// The command is answered first (GET_VERSION and GET_STATUS from what is known now); taking the modem comes after
	switch (command) {
	case MMDVM_GET_VERSION:
		get_version();
		break;
	case MMDVM_GET_STATUS:
		get_status();
		break;
	case MMDVM_SET_CONFIG:
		set_config(p, plen);
		break;
	case MMDVM_SET_FREQ:
		set_freq(p, plen);
		break;
	case MMDVM_SET_MODE:
		set_mode(p, plen);
		break;
	case MMDVM_DMR_DATA1:
	case MMDVM_DMR_DATA2:
		dmr_data(command, p, plen, now_ms);
		break;
	case MMDVM_DMR_ABORT:
		hotspot_net_abort();
		if (hotspot_alt_active()) {
			ack(command);	// SFR: the SDR bench waits for it (spec 6.2)
		}
		break;
	case MMDVM_DMR_START:
	case MMDVM_DMR_SHORTLC:
		// Taken silently: a standard host sends the short LC on every call even in simplex (spec 2.10). SFR: ACKed and
		// ignored, the radio owns its keying and sends no CACH (spec 6.2)
		if (hotspot_alt_active()) {
			ack(command);
		}
		break;
	case MMDVM_SEND_CWID:
		send_cwid(p, plen);
		break;

	case MMDVM_FM_PARAMS1:
	case MMDVM_FM_PARAMS2:
	case MMDVM_FM_PARAMS3:
	case MMDVM_FM_PARAMS4:
		ack(command);	// ignored, so a host configured with FM still starts (spec 2.14)
		break;
	case MMDVM_SERIAL:
	case MMDVM_TRANSPARENT:
	case MMDVM_QSO_INFO:
	case MMDVM_ACK:
	case MMDVM_NAK:
		break;		// dropped silently, never answered (spec 2.12)
	case MMDVM_RFOUNDRY_SFR_DEBUG:
		if ((EXT != NULL) && (EXT->vendor != NULL)) {
			uint8_t r = EXT->vendor(command, p, plen);

			if (r == 0) {
				ack(command);
			} else {
				nak(command, r);
			}
		} else {
			nak(command, MMDVM_NAK_UNKNOWN);
		}
		break;
	default:
#if CONFIG_HOTSPOT_AIR
		if (hotspot_air_by_cmd(command) != NULL) {
			air_data(hotspot_air_by_cmd(command), command, p, plen, now_ms);
			break;
		}
#endif
		// D-Star, YSF, P25, NXDN, POCSAG, FM, M17, calibration, serial passthrough ...
		nak(command, (command >= MMDVM_DSTAR_HEADER) && (command < MMDVM_ACK) ? MMDVM_NAK_WRONG_MODE
										       : MMDVM_NAK_UNKNOWN);
		break;
	}

	if (!hold && !hotspot_running()) {
		hotspot_start(now_ms);	// the first frame takes the modem; retried at most every HOTSPOT_ENTER_RETRY_MS
	}
	return true;
}

void mmdvm_poll(uint32_t now_ms)
{
	if ((last_frame_ms != 0) && !trial && !hotspot_running()) {
		hotspot_start(now_ms);	// still refused: try again while the host is there (rate limited)
	}
	hotspot_poll(now_ms);
}
