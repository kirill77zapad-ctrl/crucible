// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// The settings store (settings.h, docs/spec/settings-store.md 2). The settings area is a ring of sectors, each split
// into SLOT_SIZE slots:
//   0   u32 magic "OSET"     4  u32 sequence number     8  u16 layout     10  u16 payload length n
//   12  n bytes payload      12+n  u32 CRC-32 of bytes 0 .. 11+n
//   SLOT_SIZE-4  u32 commit word: programmed to 0 last; an erased (0xFFFFFFFF) commit word means "not finished"
// The layout field holds the page in bits 12-15: settings_t is stored as SETTINGS_PAGES records of up to
// SETTINGS_PAGE_BYTES. A save writes every page, the last pages first and page 0 last, each with the next sequence
// number. The set in force is the newest valid page 0 record and, for each other page, the newest valid record of that
// page older than it (the one its save wrote just before). A save goes to the next free slot after the newest record;
// when its sector is full, the next sector of the ring is erased and used (it only holds older records).
#include <stddef.h>
#include <string.h>
#include "config.h"
#include "hal_radio.h"
#include "settings/settings.h"
#include "storage/storage.h"

#define SLOT_SIZE	STORAGE_SLOT_SIZE	// the record format is storage.h's (the foreign region guard knows it)
#define SLOTS		(STORAGE_SECTOR / SLOT_SIZE)
#define HDR		STORAGE_SLOT_HDR
#define COMMIT		STORAGE_SLOT_COMMIT
#define PAYLOAD_MAX	STORAGE_SLOT_PAYLOAD_MAX
#define MAGIC		STORAGE_SLOT_MAGIC
#define RETRIES		4		// slots tried when a write doesn't read back
// The longest record RadioFoundry (upstream) writes: settings_t up to aes_mi_res. Every Crucible release wrote more
// (420 bytes and up), which tells a Crucible record with mic_input at 399 from upstream's aprs_cp_freq there (ADR 004).
// If upstream grows past this, a record cross-flashed from it reads byte 399 as a clamped Mic input and the APRS
// frequency is taken from the codeplug once more
#define UPSTREAM_BYTES	412u

_Static_assert(SETTINGS_PAGE_BYTES == PAYLOAD_MAX, "a page is a slot's payload");
_Static_assert(SETTINGS_PAGES <= SETTINGS_PAGES_MAX, "settings_t outgrew its pages");
_Static_assert(sizeof(settings_t) % 4 == 0, "settings_t has tail padding");
_Static_assert(offsetof(settings_t, dual_b) == SETTINGS_PAGE_BYTES, "page 1 starts at its first field");
_Static_assert(offsetof(settings_t, ref_trim_ppb) % 2 == 0, "ref_trim_ppb is aligned");
_Static_assert(offsetof(settings_t, ref_trim_vhf_ppb) == 458, "ref_trim_vhf_ppb: the P25 block's reserved bytes");
_Static_assert(offsetof(settings_t, fm_rx_level) == 460, "FM receive level offset (Crucible)");
_Static_assert(offsetof(settings_t, mic_auto) == 461, "Mic input Auto offset (Crucible)");
_Static_assert(SETTINGS_MIC_AUTO_STEP_BIAS == -HAL_MIC_INPUT_MIN && HAL_MIC_INPUT_MAX + SETTINGS_MIC_AUTO_STEP_BIAS <=
	       (int)SETTINGS_MIC_AUTO_STEP_MASK, "Mic input Auto step range");
_Static_assert(offsetof(settings_t, scan_last_caller) == 462, "Scan display offset (Crucible)");
_Static_assert(offsetof(settings_t, fm_flags) == 463, "FM flags offset (Crucible): byte 463 is free in 0.10.0 too");
_Static_assert(offsetof(settings_t, aes_mi_res) == 408, "legacy AES reservation offset");
_Static_assert(offsetof(settings_t, aes_migration) == 416, "AES migration marker offset");
_Static_assert(offsetof(settings_t, agc_marker) == 424, "Digital AGC block offset (Crucible)");
_Static_assert(offsetof(settings_t, nxdn_marker) == 428, "NXDN radio default block offset (Crucible)");
_Static_assert(offsetof(settings_t, nxdn_tg) == 432, "NXDN talk group offset (Crucible)");
_Static_assert(offsetof(settings_t, p25_marker) == 452, "P25 radio default block offset (Crucible)");
_Static_assert(offsetof(settings_t, p25_nac) == 454 && offsetof(settings_t, p25_tg) == 456, "P25 block fields");
_Static_assert(offsetof(settings_t, mic_input) == 434, "Mic input offset (Crucible)");
_Static_assert(offsetof(settings_t, ysf_vfo) == 435, "YSF VFO offset (Crucible)");
_Static_assert(offsetof(settings_t, sat_squelch) == 436, "Pass squelch offset (Crucible)");
_Static_assert(offsetof(settings_t, m17_vfo) == 437, "M17 VFO offset (Crucible)");
_Static_assert(offsetof(settings_t, tx_level_m17) == 447, "M17 TX level offset (Crucible)");
_Static_assert(offsetof(settings_t, rx_agc_m17) == 448, "M17 RX AGC offset (Crucible)");
_Static_assert(offsetof(settings_t, aprs_cp_freq) == 399, "upstream's APRS codeplug frequency mark offset");
_Static_assert(offsetof(settings_t, aes_mi_res) + sizeof(uint32_t) == UPSTREAM_BYTES, "upstream's record ends after aes_mi_res");
_Static_assert(offsetof(settings_t, mdc_id) == 464 && offsetof(settings_t, mdc_when) == 466, "MDC-1200 block (Crucible)");
_Static_assert(offsetof(settings_t, sql_floor) == 468, "the squelch floors (Crucible)");
_Static_assert(offsetof(settings_t, vfo_memory) == 472, "copied VFO settings start on page 2");
_Static_assert(sizeof(radio_nxdn_memory_t) == 16 && sizeof(radio_p25_settings_t) == 16 &&
	       sizeof(radio_ysf_settings_t) == 10 && sizeof(radio_m17_settings_t) == 12 &&
	       sizeof(radio_vfo_memory_t) == 20, "copied VFO settings must have the same size in every build");
_Static_assert(offsetof(settings_t, pa_profile) == 512 && sizeof(settings_t) == 572,
               "power profiles on the settings journal's optional page");

enum { VFO_MEMORY_PAGE = 2, PA_PROFILE_PAGE = 3 };
static uint32_t pa_save_mark(uint32_t seq)
{
	return 0x80000000u | ((seq ^ 0x50414C56u) & 0x7FFFFFFFu);
}

// The legacy VFO page must stay exactly 40 bytes. The old, ignored DMR ID in page 0 binds the
// separate PA page to this save, so an older writer cannot commit an orphan from a torn save.

static uint16_t vfo_memory_stamp(uint32_t sequence)
{
	return 0x8000u | (sequence & 0x7FFFu);
}

static settings_t live;			// under the quick lock
static uint32_t vfo_import_serial;	// CPS writes to VFO A, under the quick lock
static settings_t saved;		// what the newest record holds (or the defaults)
static settings_t before;		// live at settings_begin
static bool have_flash;
static bool dirty;
static uint32_t changed_ms;
static settings_stats_t stats;
static bool inited;			// live holds the defaults or a loaded record
static uint16_t sectors;		// ring length
#if CONFIG_RADIO_DETOUR
static bool held;			// settings_hold: nothing is saved until settings_release
#else
#define held	false
#endif

// The FM flags before the user chooses (byte 463): the board's Experimental squelch default, marked as set
static uint8_t fm_flags_default(void)
{
	return (uint8_t)(SETTINGS_FM_SET | (board.sql_tone_hold_default ? SETTINGS_FM_TONE_HOLD : 0u));
}

static uint8_t p25_rx_smoothing_default(void)
{
	return board.p25_rx_smoothing_default ? SETTINGS_P25_RX_SMOOTHING : 0u;
}

void settings_defaults(settings_t *s)
{
	memset(s, 0, sizeof(*s));
	s->squelch = SETTINGS_UNSET8;
	s->vfo_power = SETTINGS_UNSET8;
	s->vfo_ts = 1;
	s->vfo_cc = 1;
	s->brightness = 100;
	s->backlight_s = SETTINGS_UNSET8;
	s->beeps = 1;
	s->hotspot_allowed = 1;
	s->master_power = SETTINGS_UNSET8;
	s->rs_reply_s = SETTINGS_UNSET8;
	s->mic_gain = 5;
	s->ui_flags = SETTINGS_UI_HINTS | SETTINGS_UI_MESSAGE_TONE | SETTINGS_UI_ALIAS | SETTINGS_UI_PTT_LOCKED;
	s->low_batt_pct = 15;
	s->roam_beacon_s = 60;		// ROAM_BEACON_DEFAULT_S
	s->roam_beacon_len_s = 4;	// ROAM_BEACON_LEN_DEFAULT
	s->roam_survey = 1;		// ROAM_SURVEY_SYNC
	s->gps = 1;			// powered only on radios where a module was heard (board_t.gps)
	s->vfo2_power = SETTINGS_UNSET8;
	s->vfo2_cc = 1;
	s->vfo2_ts = 1;
	s->satellite_index = SETTINGS_UNSET8;
	s->power_levels = board.power_count;
	s->aes_migration = SETTINGS_AES_READY;
	s->fm_flags = fm_flags_default();
	s->agc_marker = SETTINGS_AGC_MARKER;	// both switches On; marked, so a manual value saved later is kept
	s->nxdn_marker = SETTINGS_NXDN_MARKER;	// 4800 bit/s, RX any RAN, TX RAN 1, group 1
	s->nxdn_tx_ran = SETTINGS_NXDN_TX_RAN;
	s->nxdn_tg = SETTINGS_NXDN_TG;
	s->p25_marker = SETTINGS_P25_MARKER;	// NAC 0x293, talk group 1
	s->p25_nac = SETTINGS_P25_NAC;
	s->p25_tg = SETTINGS_P25_TG;
	s->caller_flags = SETTINGS_P25_RX_SMOOTHING_SET | p25_rx_smoothing_default();
	s->trim_flags = SETTINGS_TRIM_VHF;	// both trims 0
	s->mic_input = HAL_MIC_INPUT_DEFAULT;
	s->mic_auto = settings_mic_auto_byte(CONFIG_MIC_AUTO, HAL_MIC_INPUT_DEFAULT);
}

// A stored level of a record with old_count levels, on a board with power_bytes (board.h): through the byte it had on
// the ten-step scale, spread over the old levels, to the highest new level not above it. SETTINGS_UNSET8 stays
static uint8_t power_remap(uint8_t level, uint8_t old_count)
{
	if (level == SETTINGS_UNSET8 || level >= old_count) {
		return SETTINGS_UNSET8;
	}
	return board_power_level(board_power_spread_byte(level, old_count));
}

// Power levels stored against another level count (an older record, or a board whose levels changed) may name a
// higher power now than the one chosen. A board that set power_bytes for its old levels keeps each choice at the
// same power or the next lower one; any other goes back to the defaults, which the radio shows, instead of a guess
static void power_levels_check(settings_t *s)
{
	if (s->power_levels == board.power_count) {
		return;
	}
	uint8_t old = s->power_levels;
	if (board.power_bytes != NULL && old != 0u && old <= 10u) {
		s->vfo_power = power_remap(s->vfo_power, old);
		s->vfo2_power = power_remap(s->vfo2_power, old);
		s->master_power = power_remap(s->master_power, old);
		uint8_t a = s->aprs_power == 0u ? SETTINGS_UNSET8 : power_remap((uint8_t)(s->aprs_power - 1u), old);
		s->aprs_power = a == SETTINGS_UNSET8 ? 0u : (uint8_t)(a + 1u);
		s->power_levels = board.power_count;
		return;
	}
	s->vfo_power = SETTINGS_UNSET8;
	s->vfo2_power = SETTINGS_UNSET8;
	s->master_power = SETTINGS_UNSET8;
	s->aprs_power = 0u;	// the radio's current level
	s->power_levels = board.power_count;
}

static uint16_t page_len(unsigned k)
{
	if (k == VFO_MEMORY_PAGE)
		return sizeof(live.vfo_memory);
	if (k == PA_PROFILE_PAGE)
		return sizeof(live.pa_profile);
	return SETTINGS_PAGE_BYTES;
}

static uint8_t *page_data(settings_t *settings, unsigned k)
{
	if (k == PA_PROFILE_PAGE)
		return (uint8_t *)settings->pa_profile;
	return (uint8_t *)settings + k * SETTINGS_PAGE_BYTES;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t slot_addr(uint16_t sector, uint16_t slot)
{
	return storage_map()->settings_addr + (uint32_t)sector * STORAGE_SECTOR + (uint32_t)slot * SLOT_SIZE;
}

typedef enum { SLOT_FREE, SLOT_VALID, SLOT_BAD } slot_state_t;

// Read a slot; for a valid one, its sequence number and payload (r holds the whole slot)
static slot_state_t read_slot(uint16_t sector, uint16_t slot, uint8_t *r)
{
	if (!board.flash->read(slot_addr(sector, slot), r, SLOT_SIZE)) {
		return SLOT_BAD;
	}
	switch (storage_slot_check(r)) {
	case STORAGE_SLOT_FREE:
		return SLOT_FREE;
	case STORAGE_SLOT_VALID:
		return SLOT_VALID;
	default:
		return SLOT_BAD;
	}
}

static bool have_newest;		// stats.sector / stats.slot point at the newest valid record (or a slot past it that failed)
// Sectors no save may erase, a bit each: those holding a page of the set in force (valid_mask), and those this save
// wrote a page to so far (save_mask)
static uint32_t valid_mask, save_mask;
#define SECTORS_MAX	32u
static uint32_t next_seq;		// the next record's sequence number: past every record in the ring
// The slot buffer, used only under the storage lock (kept off the small housekeeping and start-up task stacks). One is
// enough: next_slot's scan is over before put_record reads its record back, and settings_init calls neither. The
// record put_record builds has its own
static uint8_t slot_buf[SLOT_SIZE];

static uint16_t rec_page(const uint8_t *r) { return (uint16_t)((r[8] | (r[9] << 8)) >> SETTINGS_PAGE_SHIFT); }
static uint16_t rec_layout(const uint8_t *r) { return (uint16_t)((r[8] | (r[9] << 8)) & 0x0FFFu); }

// A TX level choice of the 2 dB list (-32 + 2c dBFS, c 1..10) as the same dB in the 1 dB list (tx_level.h: dB + 41).
// Off stays Off; a byte past the old list reads Off, as the range check would have read it
static uint8_t tx_level_from_2db(uint8_t c)
{
	return c == 0 || c > 10u ? 0u : (uint8_t)(2u * c + 9u);	// (-32 + 2c) + 41
}
// The same for a byte holding a choice + 1 (tx_level_p25, _nxdn, _m17): 0 (unset) stays, past the old list unset
static uint8_t tx_level_raw_from_2db(uint8_t r)
{
	return r == 0 || r > 11u ? 0u : (uint8_t)(tx_level_from_2db((uint8_t)(r - 1u)) + 1u);
}

// The Digital AGC block (settings.h) of a record without this firmware's marker: the defaults, marked in RAM so the
// next ordinary save carries it (no save is forced). Every record from before holds its TX levels as choices of the
// 2 dB list: each is moved to the same dB in the 1 dB list, the block's own too when it carries the 2 dB marker
static void agc_block_check(settings_t *s, size_t bytes)
{
	bool block = bytes >= offsetof(settings_t, agc_marker) + 4u;
	if (block && s->agc_marker == SETTINGS_AGC_MARKER)
		return;
	s->tx_level_dmr = tx_level_from_2db(s->tx_level_dmr);
	s->tx_level_ysf = tx_level_from_2db(s->tx_level_ysf);
	s->tx_level_m17 = tx_level_raw_from_2db(s->tx_level_m17);	// read only with the NXDN block's marker
	if (block && s->agc_marker == SETTINGS_AGC_MARKER_2DB) {
		s->agc_marker = SETTINGS_AGC_MARKER;
		s->tx_level_p25 = tx_level_raw_from_2db(s->tx_level_p25);
		s->tx_level_nxdn = tx_level_raw_from_2db(s->tx_level_nxdn);
		return;
	}
	s->agc_marker = SETTINGS_AGC_MARKER;
	s->agc_manual = 0;
	s->tx_level_p25 = 0;
	s->tx_level_nxdn = 0;
}

static int8_t mic_input_in_range(int8_t v)
{
	return v >= HAL_MIC_INPUT_MIN && v <= HAL_MIC_INPUT_MAX ? v : HAL_MIC_INPUT_DEFAULT;
}

// The M17 bytes' defaults (settings.h): the VFO on CAN 0 hearing only it, BROADCAST, both levels Off
static void m17_vfo_default(settings_t *s)
{
	s->m17_vfo = 0;
	memset(s->m17_dest, 0, sizeof s->m17_dest);
	s->tx_level_m17 = 0;
	s->rx_agc_m17 = 0;
}

// The NXDN radio default block (settings.h): a record without this firmware's marker reads the defaults, marked in
// RAM like the Digital AGC block; a marked one has each value out of range read as its default. mic_input moved here
// from offset 399 when upstream took that byte for aprs_cp_freq (ADR 004). Upstream's records are at most
// UPSTREAM_BYTES long and every Crucible release wrote more, so a longer record without this marker was written by a
// Crucible release that kept mic_input at 399: it comes across and the APRS mark reads none yet
static void nxdn_block_check(settings_t *s, size_t bytes)
{
	if (bytes < offsetof(settings_t, ysf_vfo) + sizeof s->ysf_vfo ||
	    s->nxdn_marker != SETTINGS_NXDN_MARKER) {
		int8_t mic = HAL_MIC_INPUT_DEFAULT;
		if (bytes > UPSTREAM_BYTES) {
			mic = (int8_t)s->aprs_cp_freq;
			s->aprs_cp_freq = 0;
		}
		s->nxdn_marker = SETTINGS_NXDN_MARKER;
		s->nxdn_flags = 0;
		s->nxdn_rx_ran = 0;
		s->nxdn_tx_ran = SETTINGS_NXDN_TX_RAN;
		s->nxdn_tg = SETTINGS_NXDN_TG;
		s->mic_input = mic_input_in_range(mic);
		s->ysf_vfo = 0;
		s->sat_squelch = SETTINGS_SAT_SQUELCH_OPEN;
		m17_vfo_default(s);
		memset(s->fw_build, 0, sizeof s->fw_build);	// another firmware's bytes: no build seen
		return;
	}
	if (!CONFIG_YSF_POSITION || !settings_ysf_position(s))
		settings_ysf_position_set(s, false);	// a stray value is cleared
	if ((s->ysf_vfo & SETTINGS_YSF_VOICE) == SETTINGS_YSF_VOICE)
		s->ysf_vfo &= (uint8_t)~SETTINGS_YSF_VOICE;	// 3 is no mode: DN
	s->nxdn_flags &= SETTINGS_NXDN_9600 | SETTINGS_KNOB_STICKY | SETTINGS_KNOB_JOB_MASK | SETTINGS_HOME_KEYS |
			SETTINGS_MENU_LIST;
	if (s->nxdn_rx_ran > SETTINGS_NXDN_RAN_MAX)
		s->nxdn_rx_ran = 0;
	if (s->nxdn_tx_ran > SETTINGS_NXDN_RAN_MAX)
		s->nxdn_tx_ran = SETTINGS_NXDN_TX_RAN;
	if (s->nxdn_tg == 0 || (s->nxdn_tg > SETTINGS_NXDN_TG_MAX && s->nxdn_tg != SETTINGS_NXDN_TG_ALL))
		s->nxdn_tg = SETTINGS_NXDN_TG;
	s->mic_input = mic_input_in_range(s->mic_input);
	// Appended after the block's first eight bytes: a record from before it (436 bytes) reads Open
	if (bytes < offsetof(settings_t, sat_squelch) + sizeof s->sat_squelch ||
	    s->sat_squelch > SETTINGS_SAT_SQUELCH_NORMAL)
		s->sat_squelch = SETTINGS_SAT_SQUELCH_OPEN;
	// The M17 bytes, appended after it: a record from before them (440 bytes) reads the defaults
	if (bytes < offsetof(settings_t, rx_agc_m17) + sizeof s->rx_agc_m17) {
		m17_vfo_default(s);
		return;
	}
	s->m17_vfo &= SETTINGS_M17_CAN | SETTINGS_M17_HEAR_ANY;
	for (unsigned i = 0; i < sizeof s->m17_dest; i++) {
		char c = s->m17_dest[i];
		if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || c == '-' || c == '/' || c == '.' || c == ' ' ||
		      c == '#' || c == '@' || c == '\0')) {
			memset(s->m17_dest, 0, sizeof s->m17_dest);	// a character out of the set: BROADCAST
			break;
		}
	}
}

// The P25 radio default block (settings.h, ADR 009 4): a record without this firmware's marker reads the defaults,
// marked in RAM as the NXDN block; a marked one has each value out of range read as its default
static void p25_block_check(settings_t *s, size_t bytes)
{
	// An unmarked record uses the board's default. Keep On from an earlier test build.
	if ((s->caller_flags & (SETTINGS_P25_RX_SMOOTHING | SETTINGS_P25_RX_SMOOTHING_SET)) == 0u)
		s->caller_flags |= p25_rx_smoothing_default();
	s->caller_flags |= SETTINGS_P25_RX_SMOOTHING_SET;
	if (bytes < offsetof(settings_t, fm_rx_level) + sizeof s->fm_rx_level || s->p25_marker != SETTINGS_P25_MARKER) {
		s->fm_rx_level = 0;	// FM receive level: none chosen (before it, or another firmware's byte)
	}
	if (bytes <= offsetof(settings_t, scan_last_caller) || s->p25_marker != SETTINGS_P25_MARKER ||
	    s->scan_last_caller != 1)
		s->scan_last_caller = 0;
	if (bytes < offsetof(settings_t, mic_auto) + sizeof s->mic_auto || s->p25_marker != SETTINGS_P25_MARKER)
		s->mic_auto = 0;
#if CONFIG_MIC_AUTO
	// Mic input Auto: unmarked (before it, or the marked block's byte written 0) is Auto when Mic input was left at
	// the board's level; a step chosen by hand stays fixed. Bits past the step are dropped
	if (!(s->mic_auto & SETTINGS_MIC_AUTO_MARK))
		s->mic_auto = settings_mic_auto_byte(s->mic_input == 0 || bytes <= UPSTREAM_BYTES, HAL_MIC_INPUT_DEFAULT);
	else
		s->mic_auto = settings_mic_auto_byte((s->mic_auto & SETTINGS_MIC_AUTO_ON) != 0,
						     settings_mic_auto_step(s->mic_auto));
#else
	// Return to the default after using Auto. Keep manually chosen hardware steps.
	if ((s->mic_auto & (SETTINGS_MIC_AUTO_MARK | SETTINGS_MIC_AUTO_ON)) ==
	    (SETTINGS_MIC_AUTO_MARK | SETTINGS_MIC_AUTO_ON))
		s->mic_input = HAL_MIC_INPUT_DEFAULT;
	s->mic_auto = settings_mic_auto_byte(false, HAL_MIC_INPUT_DEFAULT);
#endif
	if (bytes < offsetof(settings_t, fm_flags) + sizeof s->fm_flags || s->p25_marker != SETTINGS_P25_MARKER) {
		s->fm_flags = 0;	// before it, or another firmware's byte
	}
	if (!(s->fm_flags & SETTINGS_FM_SET)) {
		s->fm_flags = fm_flags_default();	// a record from before the setting: the board's default, once
	}
	s->fm_flags &= SETTINGS_FM_SET | SETTINGS_FM_TONE_HOLD | SETTINGS_FM_FLOOR_MANUAL | SETTINGS_FM_VOICE_MASK;	// bits this firmware doesn't know read 0
	if (bytes < offsetof(settings_t, ref_trim_vhf_ppb) + sizeof s->ref_trim_vhf_ppb ||
	    s->p25_marker != SETTINGS_P25_MARKER) {
		s->p25_marker = SETTINGS_P25_MARKER;
		s->trim_flags = 0;
		s->p25_nac = SETTINGS_P25_NAC;
		s->p25_tg = SETTINGS_P25_TG;
	} else {
		if (s->p25_nac > SETTINGS_P25_NAC_MAX)
			s->p25_nac = SETTINGS_P25_NAC;
		if (s->p25_tg == 0)
			s->p25_tg = SETTINGS_P25_TG;
	}
	// The VHF trim (radio-features.md 6.1): a record from before it had one trim for every band, which VHF keeps.
	// Hold Up/Down keeps its bits (3 reads as Scan), Click suppress, Speaker and Knob their own
	s->trim_flags = (uint8_t)((s->trim_flags & (SETTINGS_TRIM_VHF | SETTINGS_NO_CLICK_SUPPRESS | SETTINGS_SPEAKER_MASK |
						  SETTINGS_KNOB_MASK)) |
				  (settings_hold_updown_of(s->trim_flags) << SETTINGS_HOLD_UPDOWN_SHIFT));
	if (!(s->trim_flags & SETTINGS_TRIM_VHF)) {
		s->ref_trim_vhf_ppb = s->ref_trim_ppb;
		s->trim_flags |= SETTINGS_TRIM_VHF;
	}
}

static void aes_migration_check(settings_t *s, size_t bytes)
{
	const size_t marker = offsetof(settings_t, aes_migration);
	const size_t reservation = offsetof(settings_t, aes_mi_res);
	if (bytes >= marker + sizeof s->aes_migration &&
	    (s->aes_migration == SETTINGS_AES_READY || s->aes_migration == SETTINGS_AES_BLOCKED ||
	     s->aes_migration == SETTINGS_AES_REKEY)) {
		return;
	}
	// Prior layout-1 writers could put four audio preferences where others put AES reservation state.
	// Preserve every reservation byte and block AES if the data may have been used or is incomplete.
	memset(s->rx_agc, 0, sizeof s->rx_agc);
	s->rx_agc_ysf = 0;
	s->rx_audio_levels = 0;
	if (bytes > reservation && bytes < reservation + sizeof s->aes_mi_res) {
		s->aes_migration = SETTINGS_AES_REKEY;
	} else {
		s->aes_migration = s->aes_mi_res || bytes > marker ? SETTINGS_AES_BLOCKED : SETTINGS_AES_READY;
	}
}

// The commit this firmware was built from (the Makefile passes it to the files that name it; 0 in a build without git)
#ifndef RFOUNDRY_GIT_ID
#define RFOUNDRY_GIT_ID 0u
#endif

// The record's first start by another build than its own: the record takes the build, and our position in YSF calls goes
// Off. An unknown build (0) can't tell one: Off at its every start. Whether it is another build
static bool fw_build_new(settings_t *s, uint32_t build)
{
	uint32_t seen = (uint32_t)s->fw_build[0] | (uint32_t)s->fw_build[1] << 8 | (uint32_t)s->fw_build[2] << 16;

	build = settings_fw_build(build);
	if (build == seen && build != 0)
		return false;
	settings_ysf_position_set(s, false);
	if (build == 0)
		return false;
	s->fw_build[0] = (uint8_t)build;
	s->fw_build[1] = (uint8_t)(build >> 8);
	s->fw_build[2] = (uint8_t)(build >> 16);
	return true;
}

// Crucible: a firmware change sets the three audio switches On (settings_fw_build_check) and our position in YSF calls
// Off. Whether live changed
static bool fw_update_defaults(void)
{
#if CONFIG_AUDIO_AGC_ON_UPDATE
	bool pos = settings_ysf_position(&live);
	return settings_fw_build_check(&live, RFOUNDRY_GIT_ID) || pos != settings_ysf_position(&live);
#elif CONFIG_YSF_POSITION
	bool pos = settings_ysf_position(&live);
	return fw_build_new(&live, RFOUNDRY_GIT_ID) || pos != settings_ysf_position(&live);
#else
	return false;
#endif
}

settings_load_t settings_init(void)
{
	const hal_flash_map_t *m = storage_map();
	uint8_t *r = slot_buf;

	memset(&stats, 0, sizeof(stats));
	settings_defaults(&live);
	inited = true;
	have_newest = false;
	valid_mask = 0;
	have_flash = storage_ready() && m != NULL && m->settings_size >= 2u * STORAGE_SECTOR;
	if (!have_flash) {
		fw_update_defaults();
		saved = live;
		stats.load = storage_region() == STORAGE_REGION_FOREIGN ? SETTINGS_FOREIGN : SETTINGS_RAM;
		return (settings_load_t)stats.load;
	}
	sectors = (uint16_t)(m->settings_size / STORAGE_SECTOR);
	if (sectors > SECTORS_MAX) {
		sectors = SECTORS_MAX;	// the masks' width; a larger area leaves the rest unused
	}
	// First pass: the newest record of any page (where the next save follows) and the newest page 0 (the set)
	bool have0 = false;
	uint32_t seq0 = 0, seq_any = 0;
	uint16_t sec0 = 0, sl0 = 0;
	storage_lock();
	for (uint16_t sec = 0; sec < sectors; sec++) {
		for (uint16_t sl = 0; sl < SLOTS; sl++) {
			slot_state_t st = read_slot(sec, sl, r);
			if (st == SLOT_BAD) {
				stats.skipped++;
				continue;
			}
			if (st != SLOT_VALID) {
				continue;
			}
			uint32_t q = get32(&r[4]);
			if (!have_newest || (int32_t)(q - seq_any) > 0) {
				have_newest = true;
				seq_any = q;
				stats.sector = sec;
				stats.slot = sl;
			}
			if (rec_page(r) == 0 && (!have0 || (int32_t)(q - seq0) > 0)) {
				have0 = true;
				seq0 = q;
				sec0 = sec;
				sl0 = sl;
			}
		}
	}
	stats.load = SETTINGS_DEFAULTS;
	stats.seq = seq0;
	next_seq = seq_any + 1u;
	if (have0) {
		valid_mask = 1u << sec0;
	}
	if (have0 && read_slot(sec0, sl0, r) == SLOT_VALID && rec_layout(r) == SETTINGS_LAYOUT) {
		uint16_t n = (uint16_t)(r[10] | (r[11] << 8));
		memcpy(&live, &r[HDR], n < page_len(0) ? n : page_len(0));
		bool whole = n == page_len(0);
		uint16_t page1_bytes = 0;
		// Second pass: each other page, the newest of it older than page 0 (an older firmware's save wrote
		// page 0 alone: the page from before it, else the defaults)
		bool same_save_stamp = false;
		bool has_profiles = live.unused_dmr_id == pa_save_mark(seq0);
		for (unsigned k = 1; k < SETTINGS_PAGES; k++) {
			// A two-page save can follow a torn three-page save. The page 1 stamp says whether this save
			// wrote a page 2, even when the torn page immediately precedes the committed ones in the ring.
			if ((k == VFO_MEMORY_PAGE && !same_save_stamp) || (k == PA_PROFILE_PAGE && !has_profiles))
				break;
			bool found = false;
			uint32_t qk = 0;
			uint16_t sk = 0, lk = 0;
			for (uint16_t sec = 0; sec < sectors; sec++) {
				for (uint16_t sl = 0; sl < SLOTS; sl++) {
					if (read_slot(sec, sl, r) != SLOT_VALID || rec_page(r) != k ||
					    rec_layout(r) != SETTINGS_LAYOUT) {
						continue;
					}
					uint32_t q = get32(&r[4]);
					if ((int32_t)(seq0 - q) > 0 && (!found || (int32_t)(q - qk) > 0)) {
						found = true;
						qk = q;
						sk = sec;
						lk = sl;
					}
				}
			}
			if (found && read_slot(sk, lk, r) == SLOT_VALID) {
				uint16_t nk = (uint16_t)(r[10] | (r[11] << 8));
				if (k >= VFO_MEMORY_PAGE && (qk != seq0 - k || nk != page_len(k))) {
					whole = false;
					continue;
				}
				memcpy(page_data(&live, k), &r[HDR], nk < page_len(k) ? nk : page_len(k));
				if (k == 1) {
					page1_bytes = nk;
					same_save_stamp = qk == seq0 - 1u && nk == page_len(k) &&
							  live.vfo_memory_stamp == vfo_memory_stamp(seq0);
				}
				whole = whole && nk == page_len(k) && qk == seq0 - k;
				valid_mask |= 1u << sk;	// part of the set in force: saves must not erase it either
			} else {
				whole = false;
			}
		}
		live.vfo_memory_stamp = 0;	// encoding only, never an in-memory setting
		live.unused_dmr_id = 0;
		stats.load = whole ? SETTINGS_LOADED : SETTINGS_UPGRADED;
		aes_migration_check(&live, SETTINGS_PAGE_BYTES + page1_bytes);
		agc_block_check(&live, SETTINGS_PAGE_BYTES + page1_bytes);
		nxdn_block_check(&live, SETTINGS_PAGE_BYTES + page1_bytes);
		p25_block_check(&live, SETTINGS_PAGE_BYTES + page1_bytes);
		live.mdc_when &= SETTINGS_MDC_WHEN_MASK;	// a shorter record left the defaults: none, off
		live.mdc_roger = live.mdc_roger == 1u;	// 0 before it: off
		for (unsigned b = 0; b < 2; b++) {	// a shorter record left 0: not set
			if (live.sql_floor[b] < SETTINGS_SQL_FLOOR_LO || live.sql_floor[b] > SETTINGS_SQL_FLOOR_HI) {
				live.sql_floor[b] = 0;
			}
		}
	}
	uint8_t levels = live.power_levels;	// as loaded (settings_power_levels_loaded reads it from saved)
	power_levels_check(&live);	// the defaults hold the board's count: nothing to do
	storage_unlock();
	saved = live;
	// The board's count goes into the next save: until then each start would read the record as of the old count
	saved.power_levels = levels;
	bool fw = fw_update_defaults();	// saved once, so the store holds what the radio runs
	dirty = fw || levels != live.power_levels;
	return (settings_load_t)stats.load;
}

bool settings_fw_build_check(settings_t *s, uint32_t build)
{
	if (!fw_build_new(s, build))
		return false;
	s->accent |= SETTINGS_AUDIO_AGC;
	s->agc_manual &= (uint8_t)~(SETTINGS_AGC_RX_MANUAL | SETTINGS_AGC_TX_MANUAL);
	s->privacy_active = 0;	// DMR basic privacy off once, the key kept (ADR 009 6)
	// Speaker back to none chosen: the board's default set (hal_speaker_set; radio-features.md 4.6). Nothing changes on
	// a board with one speaker
	s->trim_flags &= (uint8_t)~SETTINGS_SPEAKER_MASK;
	return true;
}

uint8_t settings_power_levels_loaded(void)
{
	storage_quick_lock();
	uint8_t n = saved.power_levels;	// the stored record's until a save writes the board's
	storage_quick_unlock();
	return n;
}

void settings_power_levels_keep_loaded(void)
{
	storage_quick_lock();
	live.power_levels = saved.power_levels;	// saves keep the old count, so the next start migrates again
	dirty = memcmp(&live, &saved, sizeof(live)) != 0;
	storage_quick_unlock();
}

// Before settings_init: the defaults
static void ensure(void)
{
	if (!inited) {
		settings_defaults(&live);
		saved = live;
		inited = true;
	}
}

void settings_read(settings_t *out)
{
	storage_quick_lock();
	ensure();
	*out = live;
	storage_quick_unlock();
}

uint32_t settings_read_field(size_t offset, size_t size)
{
	uint32_t v = 0;
	if ((size != 1 && size != 2 && size != 4) || offset > sizeof(live) || size > sizeof(live) - offset) {
		return 0;
	}
	storage_quick_lock();
	ensure();
	const uint8_t *p = (const uint8_t *)&live + offset;
	if (size == 1) {
		v = *p;
	} else if (size == 2) {
		uint16_t h;
		memcpy(&h, p, sizeof h);
		v = h;
	} else {
		memcpy(&v, p, sizeof v);
	}
	storage_quick_unlock();
	return v;
}

bool settings_u32_is_saved(size_t offset, uint32_t value)
{
	if (offset > sizeof(live) - sizeof(value)) {
		return false;
	}
	storage_quick_lock();
	ensure();
	bool match = have_flash &&
		memcmp((const uint8_t *)&live + offset, &value, sizeof(value)) == 0 &&
		memcmp((const uint8_t *)&saved + offset, &value, sizeof(value)) == 0;
	storage_quick_unlock();
	return match;
}

bool settings_aes_migration_required(void)
{
	return SETTINGS_FIELD(aes_migration) != SETTINGS_AES_READY;
}

bool settings_aes_keep_reservation_allowed(void)
{
	return SETTINGS_FIELD(aes_migration) == SETTINGS_AES_BLOCKED;
}

bool settings_aes_recover(settings_t *s, bool keep_reservation)
{
	if (keep_reservation && s->aes_migration != SETTINGS_AES_BLOCKED) {
		return false;
	}
	if (!keep_reservation) {
		s->aes_mi_res = 0;
	}
	s->aes_migration = SETTINGS_AES_READY;
	return true;
}

settings_t *settings_begin(void)
{
	storage_quick_lock();
	ensure();
	before = live;
	return &live;
}

void settings_vfo_imported(void) { vfo_import_serial++; }
uint32_t settings_vfo_import_serial(void) { return vfo_import_serial; }

void settings_end(uint32_t now_ms)
{
	if (memcmp(&live, &before, sizeof(live)) != 0) {
		changed_ms = now_ms;	// the save waits until changes rest
	}
	dirty = memcmp(&live, &saved, sizeof(live)) != 0;	// false when changed back to what is stored
	storage_quick_unlock();
}

// Where the next record goes: the first free slot after the newest one in its sector, else slot 0 of the next sector
// that holds no page of the set in force or of this save (erased first). False when every sector does
static bool next_slot(uint16_t *sector, uint16_t *slot, bool *erase)
{
	uint8_t *r = slot_buf;
	uint16_t sec = have_newest ? stats.sector : 0;
	uint16_t sl = have_newest ? (uint16_t)(stats.slot + 1u) : 0;

	for (; sl < SLOTS; sl++) {
		if (read_slot(sec, sl, r) == SLOT_FREE) {
			*sector = sec;
			*slot = sl;
			*erase = false;
			return true;
		}
	}
	*slot = 0;
	*erase = true;
	for (uint16_t i = 0; i < sectors; i++) {
		*sector = have_newest ? (uint16_t)((sec + 1u + i) % sectors) : i;
		if (((valid_mask | save_mask) & (1u << *sector)) == 0) {
			return true;
		}
	}
	return false;
}

// One record (page `page`, n bytes of payload) to the next free slot, retried past slots that don't read back
static bool put_record(uint16_t page, const uint8_t *payload, uint16_t n)
{
	static uint8_t r[SLOT_SIZE];
	uint32_t seq = next_seq;
	uint16_t layout = (uint16_t)(SETTINGS_LAYOUT | (page << SETTINGS_PAGE_SHIFT));

	memset(r, 0xFF, sizeof(r));
	put32(&r[0], MAGIC);
	put32(&r[4], seq);
	r[8] = (uint8_t)layout;
	r[9] = (uint8_t)(layout >> 8);
	r[10] = (uint8_t)n;
	r[11] = (uint8_t)(n >> 8);
	memcpy(&r[HDR], payload, n);
	put32(&r[HDR + n], storage_crc32(0, r, HDR + n));

	for (int attempt = 0; attempt < RETRIES; attempt++) {
		uint16_t sec, sl;
		bool erase;
		if (!next_slot(&sec, &sl, &erase)) {
			return false;
		}
		uint32_t a = slot_addr(sec, sl);
		if (erase) {
			if (!board.flash->erase(slot_addr(sec, 0))) {
				return false;
			}
			stats.erases++;
		}
		// The record, then the commit word: a cut in between leaves an unfinished slot, which load skips
		static const uint8_t commit[4] = { 0, 0, 0, 0 };
		uint8_t *back = slot_buf;
		bool written = board.flash->write(a, r, HDR + n + 4u) && board.flash->write(a + COMMIT, commit, 4) &&
			       read_slot(sec, sl, back) == SLOT_VALID && get32(&back[4]) == seq;
		// Whatever happened, this slot is used now: the next attempt (or record) goes past it
		stats.sector = sec;
		stats.slot = sl;
		have_newest = true;
		if (written) {
			next_seq = seq + 1u;
			save_mask |= 1u << sec;
			return true;
		}
	}
	return false;
}

// Every page, the last first and page 0 last: page 0's commit makes the set the one in force
static bool save(settings_t *s)
{
	bool ok = true;
	bool profiles = false;
	for (unsigned i = 0; i < SETTINGS_PA_PROFILES; i++) {
		profiles = profiles || s->pa_profile[i].hz != 0u;
	}
	bool extra = profiles || s->vfo_memory[0].mode || s->vfo_memory[1].mode;
	unsigned pages = profiles ? SETTINGS_PAGES : extra ? PA_PROFILE_PAGE : VFO_MEMORY_PAGE;

	storage_lock();
	save_mask = 0;
	uint32_t commit_seq = next_seq + pages - 1u;
	s->vfo_memory_stamp = extra ? vfo_memory_stamp(commit_seq) : 0;
	s->unused_dmr_id = profiles ? pa_save_mark(commit_seq) : 0;
	for (unsigned k = pages; ok && k-- > 0;)
		ok = put_record((uint16_t)k, page_data(s, k), page_len(k));
	if (ok) {
		valid_mask = save_mask;
		stats.seq = next_seq - 1u;
	}
	s->vfo_memory_stamp = 0;
	s->unused_dmr_id = 0;
	save_mask = 0;
	storage_unlock();
	if (ok) {
		stats.saves++;
	} else {
		stats.failures++;
	}
	return ok;
}

static bool save_pending(void)
{
	settings_t copy;

	storage_quick_lock();
	copy = live;
	bool need = dirty;
	storage_quick_unlock();
	if (!need) {
		return true;
	}
	if (!have_flash) {
		return false;
	}
	if (!save(&copy)) {
		return false;
	}
	storage_quick_lock();
	saved = copy;
	dirty = memcmp(&live, &saved, sizeof(live)) != 0;	// changed again meanwhile: saved later
	storage_quick_unlock();
	return true;
}

static bool save_now(void)
{
	storage_lock();
	bool ok = save_pending();
	storage_unlock();
	return ok;
}

// After a claim (storage.h): the settings area is ours and blank now; what the radio runs with is saved there
static void attach(uint32_t now_ms)
{
	const hal_flash_map_t *m = storage_map();
	if (!storage_ready() || m == NULL || m->settings_size < 2u * STORAGE_SECTOR) {
		return;
	}
	storage_quick_lock();
	ensure();
	sectors = (uint16_t)(m->settings_size / STORAGE_SECTOR);
	if (sectors > SECTORS_MAX) {
		sectors = SECTORS_MAX;
	}
	have_newest = false;
	valid_mask = 0;
	next_seq = 1;
	stats.seq = 0;
	stats.sector = 0;
	stats.slot = 0;
	stats.skipped = 0;
	stats.load = SETTINGS_DEFAULTS;
	// Nothing stored: unlike anything live holds, so the first poll saves. Under a hold, saved is the state the
	// release goes back to: kept, and the release leaves the blank area to be saved (settings_release)
	if (!held) {
		memset(&saved, 0xFF, sizeof(saved));
	}
	dirty = true;
	changed_ms = now_ms - SETTINGS_SAVE_DELAY_MS;
	have_flash = true;
	storage_quick_unlock();
}

void settings_poll(uint32_t now_ms)
{
	if (storage_claim_pending() && storage_claim()) {
		attach(now_ms);
	}
	if (dirty && have_flash && !held && (now_ms - changed_ms) >= SETTINGS_SAVE_DELAY_MS) {
		save_now();
	}
}

bool settings_flush(void)
{
	if (held) {
		return false;	// nothing is saved: what is stored is the state before the hold, the one the radio returns to
	}
	return save_now() && !dirty;
}

#if CONFIG_RADIO_DETOUR
bool settings_hold(void)
{
	storage_quick_lock();
	ensure();
	// Unsaved changes would be dropped with the hold's: the caller waits for the save. Without a flash nothing is
	// ever saved: the hold's start is the state a release goes back to
	bool ok = !dirty || !have_flash;
	if (ok) {
		if (!have_flash) {
			saved = live;
			dirty = false;
		}
		held = true;
	}
	storage_quick_unlock();
	return ok;
}

void settings_release(bool discard)
{
	storage_quick_lock();
	if (held && discard) {
		live = saved;
		dirty = have_flash && !have_newest;	// an area claimed during the hold holds no record yet
	}
	held = false;
	storage_quick_unlock();
}

bool settings_held(void)
{
	return held;
}
#endif

#if CONFIG_PA_LEVEL_GUIDE
uint16_t settings_pa_drive(uint32_t hz, uint8_t level)
{
	if (hz == 0u || level >= SETTINGS_PA_LEVELS)
		return 0u;
	uint16_t drive = 0u;
	storage_quick_lock();
	for (unsigned i = 0; i < SETTINGS_PA_PROFILES; i++) {
		if (saved.pa_profile[i].hz == hz) {
			drive = saved.pa_profile[i].drive[level];
			break;
		}
	}
	storage_quick_unlock();
	return drive;
}

void settings_pa_profile(uint32_t hz, settings_pa_profile_t *profile)
{
	*profile = (settings_pa_profile_t){ .hz = hz };
	if (hz == 0u)
		return;
	storage_quick_lock();
	for (unsigned i = 0; i < SETTINGS_PA_PROFILES; i++) {
		if (saved.pa_profile[i].hz == hz) {
			*profile = saved.pa_profile[i];
			break;
		}
	}
	storage_quick_unlock();
}

bool settings_pa_slots(settings_pa_profile_t slots[SETTINGS_PA_PROFILES])
{
	storage_quick_lock();
	bool available = have_flash && !held;
	if (available)
		memcpy(slots, saved.pa_profile, sizeof(saved.pa_profile));
	storage_quick_unlock();
	return available;
}

static bool pa_store(unsigned slot, const settings_pa_profile_t *profile,
		     const settings_pa_profile_t *expected, uint32_t now_ms)
{
	storage_lock();
	if (profile->hz == 0u || held || !have_flash) {
		storage_unlock();
		return false;
	}
	bool remove = true;
	for (unsigned i = 0; i < SETTINGS_PA_LEVELS; i++)
		remove = remove && profile->drive[i] == 0u;

	settings_t *s = settings_begin();
	bool selected = slot < SETTINGS_PA_PROFILES;
	for (unsigned i = 0; i < SETTINGS_PA_PROFILES; i++) {
		if (s->pa_profile[i].hz == profile->hz) {
			if (selected && i != slot) {
				settings_end(0);
				storage_unlock();
				return false;
			}
			slot = i;
			break;
		}
		if (slot == SETTINGS_PA_PROFILES && s->pa_profile[i].hz == 0u && !remove)
			slot = i;
	}
	const settings_pa_profile_t empty = {0};
	const settings_pa_profile_t *current = slot < SETTINGS_PA_PROFILES ? &s->pa_profile[slot] : &empty;
	bool same_drives = memcmp(current->drive, expected->drive, sizeof(empty.drive)) == 0;
	bool same_hz = current->hz == expected->hz;
	if (!same_drives || (selected && (!same_hz || (remove && profile->hz != current->hz))) ||
	    slot == SETTINGS_PA_PROFILES) {
		bool unchanged = !selected && remove && same_drives;
		settings_end(0);
		storage_unlock();
		return unchanged;
	}
	if (!remove && current->hz == profile->hz &&
	    memcmp(current->drive, profile->drive, sizeof(empty.drive)) == 0) {
		settings_end(0);
		storage_unlock();
		return true;
	}
	settings_pa_profile_t previous = s->pa_profile[slot];
	s->pa_profile[slot] = remove ? (settings_pa_profile_t){0} : *profile;
	settings_end(now_ms);
	bool ok = save_pending();
	if (!ok) {
		s = settings_begin();
		s->pa_profile[slot] = previous;
		settings_end(now_ms);
	}
	storage_unlock();
	return ok;
}

bool settings_pa_store(const settings_pa_profile_t *profile, const uint16_t *expected, uint32_t now_ms)
{
	settings_pa_profile_t prior = {0};
	memcpy(prior.drive, expected, sizeof(prior.drive));
	return pa_store(SETTINGS_PA_PROFILES, profile, &prior, now_ms);
}

bool settings_pa_store_slot(uint8_t slot, const settings_pa_profile_t *profile,
			    const settings_pa_profile_t *expected, uint32_t now_ms)
{
	return slot < SETTINGS_PA_PROFILES && pa_store(slot, profile, expected, now_ms);
}
#endif

void settings_get_stats(settings_stats_t *s)
{
	storage_quick_lock();
	*s = stats;
	s->dirty = dirty;
	storage_quick_unlock();
}
