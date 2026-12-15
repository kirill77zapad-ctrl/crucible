// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Transmit power tuning on the debug link (DL_CMD_PATUNE, docs/spec/debuglink.md 3.31, hal/hal_pa_tune.h): the
// tuning's description, a band's factory, own and level drive values, a band's own values stored, or all of them
// removed. A band's table is bigger than a request (DL_REQ_MAX), so it comes a row at a time (ROW) and is stored by
// COMMIT once every row is here. Only carries values: the board checks them (range, rising rows) and stores them. A
// radio without tuning answers status 4.
#include "config.h"
#include "board.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "debuglink/dl_fmt.h"
#include "radio/radio.h"
#include "settings/settings.h"
#include "hal_time.h"

static size_t status(uint8_t *out, uint8_t st)
{
	out[0] = st;
	return 1;
}

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static uint16_t get16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static void info(const hal_pa_tune_t *pt, dl_text_t *t)
{
	char key[24];
	dl_text_kv_str(t, "patune.unit", pt->unit);
	dl_text(t, "patune.rows=%u\npatune.levels=%u\npatune.bands=%u\n", pt->rows, pt->levels, pt->band_count);
	dl_text(t, "patune.fixed=");
	for (uint8_t l = 0, n = 0; pt->level_fixed != NULL && l < pt->levels; l++) {
		if (pt->level_fixed(l)) {
			dl_text(t, n++ ? "|%u" : "%u", l);
		}
	}
	dl_text(t, "\n");
	if (pt->guided != NULL) {
		dl_text(t, "patune.guided=");
		for (uint8_t i = 0; i < pt->guided->count; i++) {
			dl_text(t, i ? "|%lu" : "%lu", (unsigned long)pt->guided->points[i].hz);
		}
		dl_text(t, "\n");
		for (uint8_t i = 0; i < pt->guided->count; i++) {
			const pa_tune_guide_point_t *p = &pt->guided->points[i];
			dl_text(t, "patune.guide.%u.range=%lu|%lu\n", i, (unsigned long)p->low_hz, (unsigned long)p->high_hz);
		}
		if (pt->guided->bench_max != 0u) {
			dl_text(t, "patune.guide.bench_max=%u\n", pt->guided->bench_max);
		}
	}
	if (pt->unordered_rows != 0u) {
		dl_text(t, "patune.unordered=");
		for (uint8_t r = 0, n = 0; r < pt->rows; r++) {
			if ((pt->unordered_rows & (1u << r)) != 0u) {
				dl_text(t, n++ ? "|%u" : "%u", r);
			}
		}
		dl_text(t, "\n");
	}
	for (uint8_t r = 0; r < pt->rows; r++) {
		(void)dl_fmt(key, sizeof(key), "patune.row.%u.name", r);
		dl_text_kv_str(t, key, pt->row_names[r]);
	}
	for (uint8_t b = 0; b < pt->band_count; b++) {
		const pa_tune_band_t *band = &pt->bands[b];
		(void)dl_fmt(key, sizeof(key), "patune.%u.name", b);
		dl_text_kv_str(t, key, band->name);
		dl_text(t, "patune.%u.points=%u\npatune.%u.hz=", b, band->points, b);
		for (uint8_t i = 0; i < band->points; i++) {
			dl_text(t, i ? "|%lu" : "%lu", (unsigned long)band->point_hz[i]);
		}
		dl_text(t, "\npatune.%u.min=%u\npatune.%u.max=%u\npatune.%u.ignored=%u\n", b, band->min, b, band->max, b,
			pt->ignored != NULL && pt->ignored(b) ? 1u : 0u);
		if (band->first_min > band->min) {
			dl_text(t, "patune.%u.first_min=%u\n", b, band->first_min);
		}
		if (pt->row_used != NULL) {	// only from a board with rows no level uses
			dl_text(t, "patune.%u.unused=", b);
			for (uint8_t r = 0, n = 0; r < pt->rows; r++) {
				if (!pt->row_used(b, r)) {
					dl_text(t, n++ ? "|%u" : "%u", r);
				}
			}
			dl_text(t, "\n");
		}
	}
}

static size_t get(const hal_pa_tune_t *pt, uint8_t b, uint8_t *out, size_t cap)
{
	const pa_tune_band_t *band = &pt->bands[b];
	size_t n = 1u + 2u * ((size_t)pt->rows * band->points * 2u + (size_t)pt->levels * band->points);
	if (n > cap) {
		return status(out, DL_ST_BAD_ARG);
	}
	uint8_t *p = out + 1;
	for (uint8_t r = 0; r < pt->rows; r++) {
		for (uint8_t i = 0; i < band->points; i++, p += 2) {
			put16(p, pt->factory(b, r, i));
		}
	}
	for (uint8_t r = 0; r < pt->rows; r++) {
		for (uint8_t i = 0; i < band->points; i++, p += 2) {
			put16(p, pt->own(b, r, i));
		}
	}
	for (uint8_t l = 0; l < pt->levels; l++) {
		for (uint8_t i = 0; i < band->points; i++, p += 2) {
			put16(p, pt->level_drive(b, i, l));
		}
	}
	out[0] = DL_ST_OK;
	return n;
}

// The rows of one band's SET as they arrive: row-major, rows x the band's points. Another band's ROW, a COMMIT or a
// CLEAR starts over
static struct {
	uint8_t band;		// 0xFF: none held
	uint8_t have;		// bit r: row r is here
	uint16_t values[PA_TUNE_ROWS_MAX * PA_TUNE_POINTS_MAX];
} held = { .band = 0xFFu };

static size_t row(const hal_pa_tune_t *pt, const uint8_t *req, uint16_t len, uint8_t *out)
{
	uint8_t b = req[1], r = req[2];
	const pa_tune_band_t *band = &pt->bands[b];
	if (r >= pt->rows || pt->rows > PA_TUNE_ROWS_MAX || band->points > PA_TUNE_POINTS_MAX ||
	    len != 3u + 2u * band->points) {
		return status(out, DL_ST_BAD_ARG);
	}
	if (held.band != b) {
		held.band = b;
		held.have = 0;
	}
	for (uint8_t i = 0; i < band->points; i++) {
		held.values[r * band->points + i] = (uint16_t)(req[3u + 2u * i] | (req[4u + 2u * i] << 8));
	}
	held.have |= (uint8_t)(1u << r);
	return status(out, DL_ST_OK);
}

static uint8_t set_status(pa_tune_result_t result)
{
	switch (result) {
	case PA_TUNE_OK:
		return DL_ST_OK;
	case PA_TUNE_RANGE:
	case PA_TUNE_ORDER:
		return DL_ST_BAD_ARG;
	default:
		return DL_ST_REFUSED;
	}
}

static size_t commit(const hal_pa_tune_t *pt, uint8_t b, uint8_t *out)
{
	bool whole = held.band == b && held.have == (uint8_t)((1u << pt->rows) - 1u);
	held.band = 0xFFu;
	return status(out, whole ? set_status(pt->set(b, held.values)) : DL_ST_BAD_ARG);
}

static size_t guided(const hal_pa_tune_t *pt, const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	const pa_tune_guided_t *g = pt->guided;
	if (g == NULL) {
		return status(out, DL_ST_UNAVAILABLE);
	}
	if (len < 6u || req[1] >= g->count || pt->levels > PA_TUNE_LEVELS_MAX) {
		return status(out, DL_ST_BAD_ARG);
	}
	uint8_t point = req[1];
	uint32_t hz = get16(req + 2) | ((uint32_t)get16(req + 4) << 16);
	uint16_t values[PA_TUNE_LEVELS_MAX];
	if (req[0] == DL_PATUNE_OP_GUIDED_GET && len == 6u && cap >= 8u + 2u * pt->levels) {
		bool tested, saved;
		uint16_t max = g->get(point, &hz, values, &tested, &saved);
		out[0] = DL_ST_OK;
		put16(out + 1, (uint16_t)hz);
		put16(out + 3, (uint16_t)(hz >> 16));
		put16(out + 5, max);
		out[7] = (tested ? 1u : 0u) | (saved ? 2u : 0u);
		for (uint8_t l = 0; l < pt->levels; l++) {
			put16(out + 8u + 2u * l, values[l]);
		}
		return 8u + 2u * pt->levels;
	}
	if (req[0] == DL_PATUNE_OP_GUIDED_TEST && len == 9u && req[8] <= 1u) {
		uint16_t step = get16(req + 6);
		bool dmr = req[8] != 0u;
		if (step != 0u) {
			channel_t ch;
			radio_get_channel_profile(&ch);
			if (radio_get_state() != RS_IDLE || ch.rx_only || (dmr && !CONFIG_DMR) ||
			    ch.mode != (dmr ? RADIO_MODE_DMR : RADIO_MODE_FM) || ch.rx_hz != ch.tx_hz || ch.tx_hz != hz) {
				(void)g->test(point, hz, 0u, false, hal_millis());
				return status(out, DL_ST_REFUSED);
			}
		}
		return status(out, g->test(point, hz, step, dmr, hal_millis()) ? DL_ST_OK : DL_ST_BAD_ARG);
	}
	if (req[0] == DL_PATUNE_OP_GUIDED_SET && len == 6u + 2u * pt->levels) {
		if (radio_get_state() == RS_TX) {
			return status(out, DL_ST_REFUSED);
		}
		for (uint8_t l = 0; l < pt->levels; l++) {
			values[l] = get16(req + 6u + 2u * l);
		}
		return status(out, set_status(g->set(point, hz, values)));
	}
	return status(out, DL_ST_BAD_ARG);
}

#if CONFIG_PA_LEVEL_GUIDE
static bool level_supported(void)
{
	return CONFIG_FM && board.radio != NULL && board.radio->tx_drive_level != NULL && board.radio->tx_drive != NULL &&
	       board.power_count > 0u && board.power_count <= SETTINGS_PA_LEVELS;
}

static size_t level_info(uint8_t *out, size_t cap)
{
	channel_t ch;
	radio_get_channel_profile(&ch);
	settings_pa_profile_t profile;
	settings_pa_profile(ch.tx_hz, &profile);
	uint16_t trial = radio_pa_trial_status();
	dl_text_t t;
	dl_text_init(&t, (char *)out + 1, cap - 1);
	dl_text(&t, "hz=%lu\nready=%u\nlevels=%u\ntrial=%u\ntoken=%u\npulse_ms=%u\n",
		(unsigned long)ch.tx_hz, ch.mode == RADIO_MODE_FM && ch.rx_hz == ch.tx_hz && !ch.rx_only &&
		ch.tx_hz != 0u && ch.tx_tone.type == TONE_NONE, board.power_count, trial & 255u, trial >> 8, RADIO_PA_PULSE_MS);
	for (uint8_t l = 0; l < board.power_count; l++) {
		uint16_t drive = 0, min = 0, max = 0;
		(void)radio_pa_drive_bounds(ch.tx_hz, l, &drive, &min, &max);
		dl_text(&t, "level.%u=%u|%u|%u|%u|%s\n", l, drive, min, max, profile.drive[l],
			board_power_name(l, ch.tx_hz));
		uint8_t alias = radio_pa_drive_alias(ch.tx_hz, l);
		if (alias != l)
			dl_text(&t, "alias.%u=%u\n", l, alias);
	}
	out[0] = DL_ST_OK;
	return 1 + t.len;
}

static size_t slot_list(uint8_t *out, size_t cap)
{
	settings_pa_profile_t slots[SETTINGS_PA_PROFILES];
	const size_t bytes = SETTINGS_PA_PROFILES * (4u + 2u * SETTINGS_PA_LEVELS);
	if (cap < 1u + bytes || !settings_pa_slots(slots))
		return status(out, DL_ST_UNAVAILABLE);
	uint8_t *p = out + 1;
	for (unsigned i = 0; i < SETTINGS_PA_PROFILES; i++) {
		put16(p, (uint16_t)slots[i].hz);
		put16(p + 2, (uint16_t)(slots[i].hz >> 16));
		p += 4;
		for (unsigned l = 0; l < SETTINGS_PA_LEVELS; l++, p += 2)
			put16(p, slots[i].drive[l]);
	}
	out[0] = DL_ST_OK;
	return 1u + bytes;
}

static size_t level_request(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	if (!level_supported())
		return status(out, DL_ST_UNAVAILABLE);
	if (req[0] == DL_PATUNE_OP_LEVEL_INFO) {
		if (len == 2u && req[1] != 0u)
			radio_req_pa_keepalive(req[1]);
		else if (len != 1u)
			return status(out, DL_ST_BAD_ARG);
		return level_info(out, cap);
	}
	if (req[0] == DL_PATUNE_OP_SLOT_LIST)
		return len == 1u ? slot_list(out, cap) : status(out, DL_ST_BAD_ARG);
	bool selected = req[0] == DL_PATUNE_OP_SLOT_STORE;
	if (selected && (len != 10u + 4u * SETTINGS_PA_LEVELS || req[1] >= SETTINGS_PA_PROFILES))
		return status(out, DL_ST_BAD_ARG);
	if (len < 5u)
		return status(out, DL_ST_BAD_ARG);
	const uint8_t *freq = req + (selected ? 2 : 1);
	uint32_t hz = get16(freq) | ((uint32_t)get16(freq + 2) << 16);
	if (req[0] == DL_PATUNE_OP_LEVEL_TRIAL && len == 10u && req[5] < board.power_count &&
	    req[8] != 0u && req[9] <= 1u) {
		bool queued = radio_req_pa_trial(hz, req[5], get16(req + 6), req[8], req[9] != 0u);
		return status(out, queued ? DL_ST_OK : DL_ST_REFUSED);
	}
	if (!selected && (req[0] != DL_PATUNE_OP_LEVEL_STORE || len != 5u + 4u * board.power_count))
		return status(out, DL_ST_BAD_ARG);
	channel_t ch;
	radio_get_channel_profile(&ch);
	uint8_t trial = (uint8_t)radio_pa_trial_status();
	if (hz == 0u || ch.rx_hz != hz || ch.tx_hz != hz || ch.mode != RADIO_MODE_FM || ch.rx_only ||
	    ch.tx_tone.type != TONE_NONE || radio_get_state() != RS_IDLE || trial == RADIO_PA_ARMED || trial == RADIO_PA_KEYED)
		return status(out, DL_ST_REFUSED);

	settings_pa_profile_t profile = { .hz = hz };
	settings_pa_profile_t expected = { .hz = selected ? get16(req + 6) | ((uint32_t)get16(req + 8) << 16) : 0u };
	const uint8_t *values = req + (selected ? 10 : 5);
	unsigned count = selected ? SETTINGS_PA_LEVELS : board.power_count;
	uint16_t previous = 0, previous_base = 0;
	for (uint8_t l = 0; l < count; l++) {
		uint16_t step = get16(values + 2u * l);
		uint16_t prior = get16(values + 2u * (l + count));
		if (selected)
			expected.drive[l] = prior;
		if (l >= board.power_count) {
			if (step != 0u)
				return status(out, DL_ST_BAD_ARG);
			continue;
		}
		uint16_t base = 0, min = 0, max = 0;
		bool valid = radio_pa_drive_bounds(hz, l, &base, &min, &max);
		if (step != 0u && (!valid || step < min || step > max))
			return status(out, DL_ST_BAD_ARG);
		if (radio_pa_drive_alias(hz, l) != l) {
			if (selected && step != 0u)
				return status(out, DL_ST_BAD_ARG);
			continue;
		}
		uint16_t effective = step != 0u ? step : base;
		if (l != 0u && base >= previous_base && effective < previous)
			return status(out, DL_ST_BAD_ARG);
		profile.drive[l] = step;
		expected.drive[l] = prior;
		previous = effective;
		previous_base = base;
	}
	if (!radio_pa_store_begin(hz))
		return status(out, DL_ST_REFUSED);
	bool stored = selected ? settings_pa_store_slot(req[1], &profile, &expected, hal_millis()) :
		settings_pa_store(&profile, expected.drive, hal_millis());
	radio_pa_store_end();
	return status(out, stored ? DL_ST_OK : DL_ST_REFUSED);
}
#endif

size_t debuglink_cmd_patune(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	const hal_pa_tune_t *pt = board.pa_tune;
#if CONFIG_PA_LEVEL_GUIDE
	if (len != 0u && req[0] >= DL_PATUNE_OP_LEVEL_INFO)
		return level_request(req, len, out, cap);
	if (len == 1u && req[0] == DL_PATUNE_OP_INFO && level_supported()) {
		dl_text_t t;
		out[0] = DL_ST_OK;
		dl_text_init(&t, (char *)out + 1, cap - 1);
		dl_text(&t, "patune.level_guide=1\npatune.level_slots=1\n");
		if (pt != NULL)
			info(pt, &t);
		return 1 + t.len;
	}
#endif
	if (pt == NULL) {
		return status(out, DL_ST_UNAVAILABLE);
	}
	if (len != 0u && req[0] >= DL_PATUNE_OP_GUIDED_GET && req[0] <= DL_PATUNE_OP_GUIDED_SET) {
		return guided(pt, req, len, out, cap);
	}
	if (len == 1 && req[0] == DL_PATUNE_OP_INFO) {
		dl_text_t t;
		out[0] = DL_ST_OK;
		dl_text_init(&t, (char *)out + 1, cap - 1);
		info(pt, &t);
		return 1 + t.len;
	}
	if (len == 2 && req[0] == DL_PATUNE_OP_GET) {
		return req[1] < pt->band_count ? get(pt, req[1], out, cap) : status(out, DL_ST_BAD_ARG);
	}
	if (len == 1 && req[0] == DL_PATUNE_OP_CLEAR) {
		held.band = 0xFFu;
		if (radio_get_state() == RS_TX) {	// never change the drive under a transmission
			return status(out, DL_ST_REFUSED);
		}
		return status(out, pt->clear() ? DL_ST_OK : DL_ST_REFUSED);
	}
	if (len >= 3 && req[0] == DL_PATUNE_OP_ROW) {
		return req[1] < pt->band_count ? row(pt, req, len, out) : status(out, DL_ST_BAD_ARG);
	}
	if (len == 2 && req[0] == DL_PATUNE_OP_COMMIT) {
		if (req[1] >= pt->band_count) {
			held.band = 0xFFu;
			return status(out, DL_ST_BAD_ARG);
		}
		if (radio_get_state() == RS_TX) {
			held.band = 0xFFu;
			return status(out, DL_ST_REFUSED);
		}
		return commit(pt, req[1], out);
	}
	return status(out, DL_ST_BAD_ARG);
}
