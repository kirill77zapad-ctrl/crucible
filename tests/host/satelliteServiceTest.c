// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
#include <stdio.h>
#include <string.h>
#include "position/position.h"
#include "satellite/pass.h"
#include "satellite/service.h"
#include "clock/clock.h"

static int failures, checks;
static bool fix_available, time_available, record_available, summary_available;
static uint8_t installed_count;
static uint32_t summary_reads, list_reads, store_generation;
static bool change_generation_on_summary, change_generation_on_record;
static satellite_record_t stored_record;
static satellite_record_summary_t stored_summary;
static satellite_record_summary_t second_summary;
static bool service_locked;
static satellite_service_t *store_reader;
static int64_t clock_offset_s;	// how far the clock has run since the start below
static const satellite_frequency_profile_t stored_profile = {
	.catalog_id = 5u, .rx_hz = 145800000u, .tx_hz = 437800000u,
};

#define CHECK(condition)                                                                                           \
	do {                                                                                                       \
		checks++;                                                                                          \
		if (!(condition)) {                                                                                \
			failures++;                                                                                \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                 \
		}                                                                                                  \
	} while (0)

static void set_service_locked(bool locked)
{
	CHECK(service_locked != locked);
	service_locked = locked;
}

bool satellite_store_get(uint8_t index, satellite_record_t *record)
{
	CHECK(!service_locked);
	if (index != 0u || !record_available || record == NULL)
		return false;
	*record = stored_record;
	if (change_generation_on_record) {
		change_generation_on_record = false;
		store_generation++;
	}
	if (store_reader != NULL) {
		satellite_path_view_t path;
		satellite_service_live_view_t live;
		set_service_locked(true);
		satellite_service_path_view(store_reader, &path);
		satellite_service_live_view(store_reader, &live);
		set_service_locked(false);
		CHECK(path.count == 0u);
		CHECK(!live.pass_valid && live.elevation_tenths == 0);
	}
	return true;
}

bool satellite_store_summary_get(uint8_t index, satellite_record_summary_t *summary)
{
	CHECK(!service_locked);
	summary_reads++;
	if (index > 1u || (index == 1u && installed_count < 2u) || !summary_available || summary == NULL)
		return false;
	*summary = index == 0u ? stored_summary : second_summary;
	if (change_generation_on_summary) {
		change_generation_on_summary = false;
		store_generation++;
	}
	return true;
}

uint8_t satellite_store_count(void)
{
	CHECK(!service_locked);
	return installed_count;
}

uint32_t satellite_store_generation(void)
{
	CHECK(!service_locked);
	return store_generation;
}

bool satellite_store_list(uint16_t start, uint8_t limit, satellite_record_summary_t *records, uint8_t *count)
{
	CHECK(!service_locked);
	list_reads++;
	if (count == NULL || (limit != 0u && records == NULL))
		return false;
	*count = 0u;
	if (start == 0u && installed_count != 0u && limit != 0u) {
		records[0] = stored_summary;
		*count = 1u;
	}
	return true;
}

bool satellite_store_profile_get(uint32_t catalog_id, satellite_frequency_profile_t *profile)
{
	CHECK(!service_locked);
	if (catalog_id != stored_profile.catalog_id || profile == NULL)
		return false;
	*profile = stored_profile;
	return true;
}

uint8_t position_fix_for_satellite(position_fix_t *out, uint32_t now_ms)
{
	(void)now_ms;
	if (!fix_available || out == NULL)
		return POSITION_SRC_NONE;
	*out = (position_fix_t){ .lat = 0, .lon = 0, .alt_m = 0 };
	return POSITION_SRC_FIXED;
}

// The clock (core/clock) the service reads its UTC from: 2000-06-27 18:50:19
bool clock_now(int64_t *utc_s, uint8_t *src, uint32_t now_ms)
{
	(void)now_ms;
	if (!time_available)
		return false;
	CHECK(satellite_utc_from_fields(270600u, 185019u, utc_s));
	*utc_s += clock_offset_s;
	if (src != NULL)
		*src = CLOCK_SRC_GPS;
	return true;
}

static void set_checksum(char line[70])
{
	unsigned sum = 0u;
	for (uint8_t i = 0u; i < 68u; i++) {
		if (line[i] >= '0' && line[i] <= '9')
			sum += (unsigned)(line[i] - '0');
		else if (line[i] == '-')
			sum++;
	}
	line[68] = (char)('0' + sum % 10u);
	line[69] = '\0';
}

static void set_line(char out[70], const char *text)
{
	memset(out, ' ', 69u);
	memcpy(out, text, strlen(text));
	set_checksum(out);
}

static void setup_record(void)
{
	stored_record = (satellite_record_t){ .catalog_id = 5u, .name_length = 3u };
	memcpy(stored_record.name, "ISS", 4u);
	set_line(stored_record.line1,
		 "1 00005U 58002B   00179.78495062  .00000023  00000-0  28098-4 0  4753");
	set_line(stored_record.line2,
		 "2 00005  34.2682 348.7242 1859667 331.7664  19.3264 10.82419157413667");
	uint16_t fraction_q16;
	int64_t epoch_s;
	if (satellite_tle_epoch(stored_record.line1, &epoch_s, &fraction_q16))
		stored_record.epoch = (uint32_t)epoch_s;
	stored_summary = (satellite_record_summary_t){
		.catalog_id = 5u, .epoch = stored_record.epoch, .name_length = 3u,
	};
	memcpy(stored_summary.name, "ISS", 4u);
}

static void test_tracking_request_lifecycle(void)
{
	satellite_service_t service;
	satellite_service_update_t update;
	satellite_service_channel_t channel = { .channel_number = 1u };
	satellite_service_init(&service);
	store_reader = &service;
	record_available = true;
	summary_available = true;
	satellite_service_tracking_request(&service, true, 0u, 100u, &channel, &update);
	CHECK(update.tracking && update.record_index == 0u);
	CHECK(update.status == SATELLITE_TRACKING_UNAVAILABLE);
	CHECK(update.nominal_rx_hz == stored_profile.rx_hz && update.nominal_tx_hz == stored_profile.tx_hz);
	CHECK(update.tx_tone_tenths == stored_profile.tx_tone_tenths);
	time_available = false;
	CHECK(satellite_service_tick(&service, 1100u, &channel, &update));
	CHECK(update.tracking && update.status == SATELLITE_TRACKING_UNAVAILABLE);
	channel.channel_number++;
	CHECK(satellite_service_tick(&service, 2100u, &channel, &update));
	CHECK(!update.tracking && update.status == SATELLITE_TRACKING_OFF);
	store_reader = NULL;
	summary_available = false;
	satellite_service_tracking_request(&service, true, 0u, 2200u, &channel, &update);
	CHECK(!update.tracking && update.status == SATELLITE_TRACKING_OFF);
}

static void test_service_init_caches_summaries(void)
{
	satellite_service_t service;
	installed_count = 1u;
	summary_available = true;
	summary_reads = 0u;
	list_reads = 0u;
	satellite_service_init(&service);
	CHECK(service.scan_total == 1u && summary_reads == 1u && list_reads == 0u);
	satellite_record_brief_t summary;
	CHECK(satellite_service_summary(&service, 0u, &summary));
	uint32_t epoch;
	CHECK(summary.catalog_id == 0u &&
	      strcmp(summary.name, "ISS") == 0 && summary_reads == 1u);
	CHECK(satellite_service_oldest_tle_epoch(&service, &epoch) && epoch == stored_summary.epoch);
	installed_count = 0u;
}

static void test_oldest_tle_epoch(void)
{
	satellite_service_t service;
	uint32_t epoch;
	installed_count = 2u;
	summary_available = true;
	second_summary = stored_summary;
	second_summary.epoch = stored_summary.epoch - 86400u;
	satellite_service_init(&service);
	CHECK(satellite_service_oldest_tle_epoch(&service, &epoch) && epoch == second_summary.epoch);
	second_summary.epoch = stored_summary.epoch + 86400u;
	store_generation++;
	satellite_service_scan_request(&service, false, 100u, NULL);
	CHECK(satellite_service_oldest_tle_epoch(&service, &epoch) && epoch == stored_summary.epoch);
	installed_count = 0u;
	store_generation++;
	satellite_service_scan_request(&service, false, 200u, NULL);
	CHECK(!satellite_service_oldest_tle_epoch(&service, &epoch));
}

static void test_scan_request_and_summary(void)
{
	satellite_service_t service;
	installed_count = 0u;
	summary_available = true;
	summary_reads = 0u;
	list_reads = 0u;
	satellite_service_init(&service);
	uint8_t status, completed, total, passes;
	int64_t start_utc_s;
	uint32_t start_ms;
	installed_count = 1u;
	list_reads = 0u;
	fix_available = false;
	time_available = false;
	CHECK(!satellite_service_scan_request(&service, true, 1000u, NULL));
	satellite_service_scan_state(&service, &status, &completed, &total, &passes, &start_utc_s, &start_ms);
	CHECK(status == SATELLITE_SERVICE_SCAN_NO_POSITION && total == 1u);	// the position is named first
	CHECK(list_reads == 0u && summary_reads == 1u);
	// A position without a time says the time is missing, so the pass list opens Date & time
	fix_available = true;
	CHECK(!satellite_service_scan_request(&service, true, 1100u, NULL));
	satellite_service_scan_state(&service, &status, &completed, &total, &passes, &start_utc_s, &start_ms);
	CHECK(status == SATELLITE_SERVICE_SCAN_NO_TIME && total == 1u);
	fix_available = false;
	satellite_record_brief_t summary;
	CHECK(satellite_service_summary(&service, 0u, &summary));
	CHECK(strcmp(summary.name, "ISS") == 0);

	fix_available = true;
	time_available = true;
	installed_count = 0u;
	CHECK(!satellite_service_scan_request(&service, true, 2000u, NULL));
	satellite_service_scan_state(&service, &status, &completed, &total, &passes, &start_utc_s, &start_ms);
	CHECK(status == SATELLITE_SERVICE_SCAN_COMPLETE && total == 0u && passes == 0u && start_ms == 2000u);
	// Each request predicts again: no cached result
	CHECK(!satellite_service_scan_request(&service, true, 3000u, NULL));
	satellite_service_scan_state(&service, &status, &completed, &total, &passes, NULL, &start_ms);
	CHECK(status == SATELLITE_SERVICE_SCAN_COMPLETE && start_ms == 3000u);

	installed_count = 1u;
	summary_reads = 0u;
	list_reads = 0u;
	CHECK(!satellite_service_scan_request(&service, true, 4000u, NULL));
	satellite_service_scan_state(&service, &status, &completed, &total, &passes, NULL, NULL);
	CHECK(status == SATELLITE_SERVICE_SCAN_RUNNING && total == 1u);
	CHECK(list_reads == 0u && summary_reads == 1u);
	satellite_service_scan_step(&service, 4000u);
	CHECK(service.scan_search_started);
	// Stopped before it finishes, the scan leaves the last list (the empty store's, at 3000) as the result
	CHECK(!satellite_service_scan_request(&service, false, 4001u, NULL));
	satellite_service_scan_state(&service, &status, NULL, NULL, NULL, NULL, NULL);
	CHECK(status == SATELLITE_SERVICE_SCAN_COMPLETE && service.list_valid);
}

static void test_store_generation_invalidates_cached_inventory(void)
{
	satellite_service_t service;
	installed_count = 0u;
	store_generation = 0u;
	summary_available = true;
	fix_available = true;
	time_available = true;
	list_reads = 0u;
	summary_reads = 0u;
	satellite_service_init(&service);
	CHECK(!satellite_service_scan_request(&service, true, 100u, NULL));
	CHECK(service.list_valid && service.scan_total == 0u);

	installed_count = 1u;
	store_generation++;
	CHECK(!satellite_service_scan_request(&service, true, 200u, NULL));
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_RUNNING && service.scan_total == 1u);
	CHECK(list_reads == 0u && summary_reads == 1u);
	satellite_record_brief_t summary;
	CHECK(satellite_service_summary(&service, 0u, &summary));
	CHECK(summary.catalog_id == 0u && strcmp(summary.name, "ISS") == 0);
}

static void test_inventory_failure_and_generation_race(void)
{
	satellite_service_t service;
	installed_count = 1u;
	summary_available = true;
	fix_available = true;
	time_available = true;
	satellite_service_init(&service);
	store_generation++;
	summary_available = false;
	CHECK(!satellite_service_scan_request(&service, true, 100u, NULL));
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_UNAVAILABLE && service.scan_total == 1u);

	summary_available = true;
	CHECK(!satellite_service_scan_request(&service, true, 200u, NULL));
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_RUNNING && service.scan_total == 1u);
	CHECK(!satellite_service_scan_request(&service, false, 201u, NULL));
	store_generation++;
	change_generation_on_summary = true;
	CHECK(!satellite_service_scan_request(&service, true, 300u, NULL));
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_UNAVAILABLE && service.scan_total == 1u);
	CHECK(!satellite_service_scan_request(&service, true, 400u, NULL));
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_RUNNING && service.scan_total == 1u);
	record_available = true;
	change_generation_on_record = true;
	store_reader = &service;
	satellite_service_scan_step(&service, 400u);
	store_reader = NULL;
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_UNAVAILABLE && service.scan_result_count == 0u);
}

static void test_tracking_rejects_bad_record(void)
{
	satellite_service_t service;
	satellite_service_update_t update;
	satellite_service_channel_t channel = { .channel_number = 1u };
	installed_count = 1u;
	summary_available = true;
	record_available = true;
	satellite_service_init(&service);
	char original = stored_record.line1[0];
	stored_record.line1[0] = 'X';
	store_reader = &service;
	satellite_service_tracking_request(&service, true, 0u, 100u, &channel, &update);
	store_reader = NULL;
	stored_record.line1[0] = original;
	CHECK(!service.tracking_requested && !update.tracking && update.status == SATELLITE_TRACKING_OFF);
	change_generation_on_record = true;
	satellite_service_tracking_request(&service, true, 0u, 200u, &channel, &update);
	CHECK(!service.tracking_requested && !update.tracking);
	satellite_service_tracking_request(&service, true, 0u, 300u, &channel, &update);
	CHECK(service.tracking_requested && update.tracking);
}

static void test_list_keeps_rank_and_record_index_together(void)
{
	satellite_service_t service = { 0 };
	service.scan_total = 18u;
	service.list_valid = true;
	service.list_utc_s = 1000;
	service.list_ms = 5000u;
	service.list_count = 3u;
	service.list_passes[0] = (satellite_service_pass_t){ .aos_offset_s = -60, .duration_s = 600u,
							     .record_index = 1u, .maximum_elevation_deg = 50u };
	service.list_passes[1] = (satellite_service_pass_t){ .aos_offset_s = 1000, .duration_s = 300u,
							     .record_index = 17u, .maximum_elevation_deg = 40u };
	service.list_passes[2] = (satellite_service_pass_t){ .aos_offset_s = 86370, .duration_s = 300u,
							     .record_index = 16u, .maximum_elevation_deg = 10u };
	satellite_service_list_pass_t pass;
	CHECK(satellite_service_list_count(&service, 5000u) == 3u);
	CHECK(satellite_service_list_pass(&service, 0u, 5000u, &pass));
	CHECK(pass.record_index == 1u && pass.visible_now && pass.aos_s == 940 && pass.maximum_elevation_deg == 50u);
	// Records past 15 keep their index (the old packed summary kept 4 bits: 17 showed as 1)
	CHECK(satellite_service_list_pass(&service, 1u, 5000u, &pass));
	CHECK(pass.record_index == 17u && !pass.visible_now && pass.aos_s == 2000);
	CHECK(satellite_service_list_pass(&service, 2u, 5000u, &pass) && pass.record_index == 16u &&
	      pass.aos_s == 87370);
	CHECK(!satellite_service_list_pass(&service, 3u, 5000u, &pass));
	// 540 s on, the first pass has ended: the list drops it and the ranks move up
	CHECK(satellite_service_list_count(&service, 5000u + 540000u) == 2u);
	CHECK(satellite_service_list_pass(&service, 0u, 5000u + 540000u, &pass) && pass.record_index == 17u);
	// 1000 s on, record 17's pass is visible: Now
	CHECK(satellite_service_list_pass(&service, 0u, 5000u + 1000000u, &pass) && pass.visible_now);
	// The tick counter wraps between the snapshot and now
	service.list_ms = UINT32_MAX - 999u;
	CHECK(satellite_service_list_count(&service, 539000u) == 2u);
	// A record the store no longer has is not shown
	service.list_ms = 5000u;
	service.scan_total = 17u;
	CHECK(satellite_service_list_count(&service, 5000u) == 2u);
	service.list_valid = false;
	CHECK(satellite_service_list_count(&service, 5000u) == 0u && !satellite_service_list_pass(&service, 0u, 5000u, &pass));
}

static bool run_scan(satellite_service_t *service, uint32_t *now_ms)
{
	for (uint32_t i = 0u; i < 20000u && service->scan_status == SATELLITE_SERVICE_SCAN_RUNNING; i++) {
		*now_ms += 10u;
		satellite_service_scan_step(service, *now_ms);
	}
	return service->scan_status == SATELLITE_SERVICE_SCAN_COMPLETE;
}

// Advance the clock and the tick counter together, to elapsed_s past the given start
static uint32_t clock_at(uint32_t start_ms, int64_t start_offset_s, int64_t elapsed_s)
{
	clock_offset_s = start_offset_s + elapsed_s;
	return start_ms + (uint32_t)(elapsed_s * 1000);
}

static void test_reopen_predicts_again(void)
{
	satellite_service_t service;
	satellite_service_list_pass_t pass;
	installed_count = 1u;
	summary_available = true;
	record_available = true;
	fix_available = true;
	time_available = true;
	clock_offset_s = 0;
	satellite_service_init(&service);
	// First open: nothing to show while it predicts
	uint32_t now_ms = 1000u;
	CHECK(!satellite_service_scan_request(&service, true, now_ms, NULL));
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_RUNNING && satellite_service_list_count(&service, now_ms) == 0u);
	CHECK(run_scan(&service, &now_ms));
	CHECK(satellite_service_list_count(&service, now_ms) == 1u);
	CHECK(satellite_service_list_pass(&service, 0u, now_ms, &pass) && pass.record_index == 0u);
	uint32_t list_ms = service.list_ms;
	int64_t list_utc_s = service.list_utc_s;
	int64_t aos_offset_s = service.list_passes[0].aos_offset_s;
	int64_t los_offset_s = aos_offset_s + service.list_passes[0].duration_s;
	CHECK(aos_offset_s > 180);	// this orbit's next pass is upcoming at the start time
	int64_t first_los_s = list_utc_s + los_offset_s;

	// Back out and reopen two minutes before AOS: a new scan runs, and the last list shows meanwhile, counting down
	now_ms = clock_at(list_ms, 0, aos_offset_s - 120);
	CHECK(!satellite_service_scan_request(&service, true, now_ms, NULL));
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_RUNNING && service.scan_start_ms == now_ms);
	CHECK(satellite_service_list_count(&service, now_ms) == 1u);
	CHECK(satellite_service_list_pass(&service, 0u, now_ms, &pass) && !pass.visible_now &&
	      satellite_pass_eta_minutes(pass.aos_s, list_utc_s + aos_offset_s - 120) == 2u);
	// Reopened during the scan, the same scan goes on
	CHECK(!satellite_service_scan_request(&service, true, now_ms + 500u, NULL));
	CHECK(service.scan_start_ms == now_ms);
	// The pass rises while it runs: Now
	uint32_t risen_ms = clock_at(list_ms, 0, aos_offset_s + 30);
	CHECK(satellite_service_list_pass(&service, 0u, risen_ms, &pass) && pass.visible_now);
	// and sets: the list drops it, still before the scan is done
	uint32_t set_ms = clock_at(list_ms, 0, los_offset_s + 1);
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_RUNNING && satellite_service_list_count(&service, set_ms) == 0u);
	// Back out (the scan stops) and reopen after LOS: the new list has the satellite's next pass
	CHECK(!satellite_service_scan_request(&service, false, set_ms, NULL));
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_COMPLETE);
	now_ms = set_ms;
	CHECK(!satellite_service_scan_request(&service, true, now_ms, NULL));
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_RUNNING);
	CHECK(run_scan(&service, &now_ms));
	CHECK(satellite_service_list_count(&service, now_ms) == 1u);
	CHECK(satellite_service_list_pass(&service, 0u, now_ms, &pass) && pass.aos_s > first_los_s && !pass.visible_now);
	clock_offset_s = 0;
}

static void test_reopen_while_tracking_keeps_session(void)
{
	satellite_service_t service;
	satellite_service_update_t update;
	satellite_service_channel_t channel = { .channel_number = 1u };
	installed_count = 1u;
	summary_available = true;
	record_available = true;
	fix_available = true;
	time_available = true;
	clock_offset_s = 0;
	satellite_service_init(&service);
	uint32_t now_ms = 1000u;
	CHECK(!satellite_service_scan_request(&service, true, now_ms, NULL));
	CHECK(run_scan(&service, &now_ms));
	uint32_t list_ms = service.list_ms;
	// A second scan runs; selecting a pass from the last list starts tracking, which stops the scan
	CHECK(!satellite_service_scan_request(&service, true, now_ms, NULL));
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_RUNNING);
	satellite_service_tracking_request(&service, true, 0u, now_ms, &channel, &update);
	CHECK(service.tracking_requested && update.tracking);
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_COMPLETE && satellite_service_list_count(&service, now_ms) == 1u);
	// An open while it tracks starts no scan, keeps the session, and the list stays shown
	now_ms += 600000u;
	CHECK(!satellite_service_scan_request(&service, true, now_ms, &update));
	CHECK(service.tracking_requested && service.scan_status == SATELLITE_SERVICE_SCAN_COMPLETE);
	CHECK(service.list_ms == list_ms && satellite_service_list_count(&service, now_ms) == 1u);
	// After tracking stops, the next open predicts again
	satellite_service_tracking_request(&service, false, 0u, now_ms, &channel, &update);
	CHECK(!satellite_service_scan_request(&service, true, now_ms, NULL));
	CHECK(service.scan_status == SATELLITE_SERVICE_SCAN_RUNNING && service.scan_start_ms == now_ms);
}

// The tracked satellite from before one pass to before the one after: the maximum the live view gives while the
// satellite is down and its pass is wholly predicted is that coming pass's, and it goes with the pass
static void test_live_view_maximum(void)
{
	satellite_service_t service;
	satellite_service_update_t update = { 0 };
	satellite_service_channel_t channel = { .channel_number = 1u };
	satellite_service_live_view_t live;
	installed_count = 1u;
	summary_available = record_available = fix_available = time_available = true;
	clock_offset_s = 0;
	satellite_service_init(&service);
	uint32_t now_ms = 1000u;
	satellite_service_tracking_request(&service, true, 0u, now_ms, &channel, &update);
	satellite_service_live_view(&service, &live);
	CHECK(!live.pass_valid);	// nothing predicted yet
	uint16_t promised = 0u, at_rise = 0u, peak = 0u, maxima[2] = { 0 };
	unsigned passes = 0u, partial = 0u;
	bool up = false;
	for (uint32_t second = 0u; second < 12u * 3600u && passes < 2u; second += 5u) {
		clock_offset_s = second;
		now_ms += 5000u;
		for (uint32_t i = 0u; i < 100u; i++) {	// the prediction's steps, as the radio task runs them
			(void)satellite_service_tick(&service, now_ms + i * 9u, &channel, &update);
			satellite_service_live_view(&service, &live);
			// A pass under way or over is never a coming one
			CHECK(!live.pass_valid || live.aos_in_s != 0u || live.pass_visible_now ||
			      live.elevation_tenths > -50);
			if (live.pass_valid && !live.pass_los_known)
				partial++;
			// The screen's own condition (ui_satellite.c)
			if (update.status == SATELLITE_TRACKING_BELOW_HORIZON && live.pass_valid && live.pass_los_known &&
			    live.aos_in_s != 0u && !live.pass_horizon_clipped)
				promised = live.maximum_elevation_tenths;
		}
		bool visible = update.status == SATELLITE_TRACKING_VISIBLE;
		if (visible && !up)
			at_rise = promised;
		if (visible && live.elevation_tenths > (int16_t)peak)
			peak = (uint16_t)live.elevation_tenths;
		if (up && !visible) {
			CHECK(at_rise != 0u && peak + 5u >= at_rise && peak <= at_rise + 5u);
			maxima[passes++] = at_rise;
			peak = 0u;
		}
		up = visible;
	}
	CHECK(passes == 2u && maxima[0] != maxima[1] && partial != 0u);
	// The position goes: no pass, so no maximum
	fix_available = false;
	now_ms += 5000u;
	CHECK(satellite_service_tick(&service, now_ms, &channel, &update) && update.status == SATELLITE_TRACKING_UNAVAILABLE);
	satellite_service_live_view(&service, &live);
	CHECK(!live.pass_valid && live.maximum_elevation_tenths == 0u);
	fix_available = true;
	clock_offset_s = 0;
}

int main(void)
{
	satellite_service_set_lock(set_service_locked);
	setup_record();
	test_service_init_caches_summaries();
	test_oldest_tle_epoch();
	test_tracking_request_lifecycle();
	test_scan_request_and_summary();
	test_store_generation_invalidates_cached_inventory();
	test_inventory_failure_and_generation_race();
	test_tracking_rejects_bad_record();
	test_list_keeps_rank_and_record_index_together();
	test_reopen_predicts_again();
	test_reopen_while_tracking_keeps_session();
	test_live_view_maximum();
	if (failures != 0) {
		printf("satelliteServiceTest FAILED (%d checks, %d failures)\n", checks, failures);
		return 1;
	}
	printf("satelliteServiceTest PASSED (%d checks, 0 failures)\n", checks);
	return 0;
}
