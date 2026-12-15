// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Caller labels share DMR's contact/database policy. Cold reads run as UI-posted housekeeping jobs so a
// contact scan never holds up P25 or NXDN decoding or screen drawing. The UI owns the cache, including negative answers.
// DMR and P25 IDs name the same people (the DMR ID database); an NXDN unit ID is another number, looked up in the NXDN
// ID directory (docs/spec/nxdn-iddb.md), so each entry keeps its namespace.
#include "config.h"
#if CONFIG_DMR && (CONFIG_CALLER_DETAILS || CONFIG_P25_ID_LOOKUP || CONFIG_NXDN_ID_LOOKUP)
#include <stdatomic.h>
#include <string.h>
#include "ui_svc.h"
#include "codeplug/contact_name.h"
#include "storage/storage.h"

#define CALLER_CACHE 4
enum { NS_DMR, NS_NXDN };	// DMR and P25 share NS_DMR
static struct {
	uint32_t id;
	char name[DMR_IDDB_TEXT_MAX + 1];
	bool database;
	uint8_t ns;
} cache[CALLER_CACHE];
static uint8_t next;
static uint32_t serial, generation;
static bool enabled, posted;
// Immutable while posted. done publishes the worker's text; the shared job slot must also be free before reuse.
static struct {
	uint32_t id, serial, generation;
	char name[DMR_IDDB_TEXT_MAX + 1];
	bool database;
	uint8_t ns;
} job;
static atomic_bool done;

#if CONFIG_NXDN_ID_LOOKUP
#define NXDN_UNIT_LAST	65519u	// the last standard unit ID (TS 1-B); the rest are special
// A private contact with the unit's ID first, as DMR's lookup puts contacts first, then the NXDN ID directory. Never
// the DMR ID database: the same number there is someone else
static bool nxdn_lookup(uint32_t id, char *out, size_t len)
{
	contact_t c;
	out[0] = '\0';
	if (codeplug_contact_find(id, false, &c)) {
		strncpy(out, c.name, len - 1);
		out[len - 1] = '\0';
		return false;
	}
	return nxdn_iddb_lookup(id, out, len);
}
#endif

static void lookup_job(void *ctx)
{
	(void)ctx;
#if CONFIG_NXDN_ID_LOOKUP
	if (job.ns == NS_NXDN)
		job.database = nxdn_lookup(job.id, job.name, sizeof job.name);
	else
#endif
		job.database = contact_text_lookup(job.id, false, job.name, sizeof job.name);
	atomic_store_explicit(&done, true, memory_order_release);
}

// The cache namespace for a mode's caller, or -1 when the mode gets no label (off, or an ID outside the mode's range)
static int caller_ns(uint8_t mode, uint32_t id)
{
	if (mode == RADIO_MODE_DMR)
		return CONFIG_CALLER_DETAILS ? NS_DMR : -1;
	if (mode == RADIO_MODE_P25)
		return enabled && id <= 0xFFFFFBu ? NS_DMR : -1;
#if CONFIG_NXDN_ID_LOOKUP
	if (mode == RADIO_MODE_NXDN)
		return id <= NXDN_UNIT_LAST ? NS_NXDN : -1;
#endif
	return -1;
}

const char *ui_svc_caller_text(uint8_t mode, uint32_t id, bool *database)
{
	*database = false;
	int ns = caller_ns(mode, id);
	// DMR's own labels are read whether or not CALLER_DETAILS posts lookups (Home's last heard asks for them)
	if (mode == RADIO_MODE_DMR)
		ns = NS_DMR;
	if (ns < 0 || id == 0)
		return "";
	for (unsigned i = 0; i < CALLER_CACHE; i++)
		if (cache[i].id == id && cache[i].ns == ns) {
			*database = cache[i].database;
			return cache[i].name;
		}
	return "";
}

const char *ui_svc_p25_name(uint32_t id)
{
	bool database;
	return ui_svc_caller_text(RADIO_MODE_P25, id, &database);
}

bool ui_svc_caller_poll(const radio_view_t *v)
{
	bool on = CONFIG_P25_ID_LOOKUP && ui_svc_setting_get(UI_SET_P25_ID_LOOKUP) != 0;
	uint32_t revision = codeplug_serial();
	bool changed = false;
	// a codeplug or database write (CPS, editor, TFTP) bumps the serial: every cached answer, found or not, goes
	if (on != enabled || revision != serial) {
		enabled = on;
		serial = revision;
		generation++;
		memset(cache, 0, sizeof(cache));
		next = 0;
		changed = true;
	}
	if (posted && atomic_load_explicit(&done, memory_order_acquire) && !storage_job_busy()) {
		posted = false;
		if (job.generation == generation && job.serial == serial) {
			cache[next].id = job.id;
			memcpy(cache[next].name, job.name, sizeof(job.name));
			cache[next].database = job.database;
			cache[next].ns = job.ns;
			next = (uint8_t)((next + 1u) % CALLER_CACHE);
			changed = true;
		}
	}
	uint32_t id = 0;
#if CONFIG_P25
	if (enabled && v->ch.mode == RADIO_MODE_P25 &&
	    (v->p25.flags & (RADIO_P25_RX | RADIO_P25_PLAYED)) == (RADIO_P25_RX | RADIO_P25_PLAYED) &&
	    v->p25.src <= 0xFFFFFBu)
		id = v->p25.src;
#endif
#if CONFIG_NXDN_ID_LOOKUP
	if (v->ch.mode == RADIO_MODE_NXDN && (v->nxdn.flags & RADIO_NXDN_RX) != 0)
		id = v->nxdn.src;
#endif
#if CONFIG_CALLER_DETAILS
	if (v->ch.mode == RADIO_MODE_DMR && v->dmr.state == RDMR_RX)
		id = v->dmr.call.src;
	else if (v->ch.mode == RADIO_MODE_DMR && v->dmr.state == RDMR_IDLE && v->dmr.last_ms != 0)
		id = v->dmr.last.src;	// Home's last heard (after a settings or codeplug change emptied the cache)
#endif
	ui_svc_caller_request(v->ch.mode, id);
	return changed;
}

void ui_svc_caller_request(uint8_t mode, uint32_t id)
{
	int ns = caller_ns(mode, id);
	if (ns < 0 || posted || id == 0 || id > 0xFFFFFFu)
		return;
	for (unsigned i = 0; i < CALLER_CACHE; i++)
		if (cache[i].id == id && cache[i].ns == ns)
			return;
	if (!storage_job_busy()) {
		job.id = id;
		job.ns = (uint8_t)ns;
		job.serial = serial;
		job.generation = generation;
		atomic_store_explicit(&done, false, memory_order_relaxed);
		posted = storage_job_post(lookup_job, NULL);
	}
}
#endif
