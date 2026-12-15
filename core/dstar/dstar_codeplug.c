// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 lyra XE1POC
// Copyright (c) 2026 David Behnke
// D-STAR channels in the codeplug (dstar_codeplug.h). The route block's rules (call_chars, repeater_call,
// dstar_route_pack) are the source fork's src/dstar/dstar_codeplug.c at f72c12b; the radio record is ours (ADR 012 5)
#include <string.h>
#include "config.h"
#include "dstar_codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "codeplug/codeplug_tag.h"
#include "codeplug/codeplug_records.h"
#include "codeplug/codeplug_kv.h"

#if CONFIG_DSTAR

enum { CALL_LEN = DSTAR_CALL_CHARS, ROUTE_LEN = DSTAR_ROUTE_BYTES };

static bool call_chars(const uint8_t *call, bool ur)
{
	for (unsigned i = 0; i < CALL_LEN; i++) {
		uint8_t c = call[i];
		if (c != ' ' && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && !(ur && c == '/'))
			return false;
	}
	return true;
}

static bool repeater_call(const uint8_t *call)
{
	return call[0] != ' ' && call[7] >= 'A' && call[7] <= 'Z' && call_chars(call, false);
}

void dstar_route_decode(const uint8_t *b, int len, dstar_route_t *out)
{
	memset(out, 0, sizeof *out);
	for (unsigned i = 0; i < DSTAR_ROUTE_FIELDS && len >= CALL_LEN; i++, len -= CALL_LEN) {
		const uint8_t *call = b + i * CALL_LEN;
		unsigned end = CALL_LEN;

		while (end && call[end - 1] == ' ')
			end--;
		// A field the radio couldn't send reads blank, as the editor reads it
		if (!call_chars(call, i == DSTAR_UR))
			continue;
		memcpy(out->call[i], call, end);
	}
}

bool dstar_route_pack(const dstar_route_t *route, uint8_t packed[ROUTE_LEN])
{
	bool has_repeater[2] = { false, false };

	memset(packed, ' ', ROUTE_LEN);
	for (unsigned i = 0; i < DSTAR_ROUTE_FIELDS; i++) {
		const char *s = route->call[i];
		uint8_t *out = packed + i * CALL_LEN;

		while (*s == ' ')
			s++;
		size_t n = strnlen(s, CALL_LEN + 1u);
		while (n && s[n - 1] == ' ')
			n--;
		if (!n)
			continue;
		if (n > CALL_LEN)
			return false;
		for (size_t j = 0; j < n; j++)
			out[j] = s[j] >= 'a' && s[j] <= 'z' ? (uint8_t)(s[j] - 'a' + 'A') : (uint8_t)s[j];
		if (!call_chars(out, i == DSTAR_UR))
			return false;
		if (i == DSTAR_UR) {
			if (n == 1 && (out[0] == 'E' || out[0] == 'I' || out[0] == 'U')) {
				out[CALL_LEN - 1] = out[0];
				out[0] = ' ';
			}
			continue;
		}
		// A short form such as "N0ABC B" puts its module in the final column
		if (n < 3 || (n < CALL_LEN && out[n - 2] != ' '))
			return false;
		for (size_t j = 1; j < n - 1; j++) {
			if (out[j - 1] == ' ' && out[j] != ' ')
				return false;
		}
		uint8_t module = out[n - 1];
		out[n - 1] = ' ';
		out[CALL_LEN - 1] = module;
		if (!repeater_call(out))
			return false;
		has_repeater[i - DSTAR_RPT1] = true;
	}
	return has_repeater[0] == has_repeater[1];
}

bool dstar_chan_load(uint16_t number, const channel_t *ch, dstar_route_t *out)
{
	uint8_t b[ROUTE_LEN + CODEPLUG_TAG_HEAD_MAX];
	int len;

	if (ch->kind != CODEPLUG_KIND_DSTAR)
		return false;
	len = codeplug_tag_params(number, ch, b, ROUTE_LEN);
	if (len < 0)
		return false;
	dstar_route_decode(b, len < ROUTE_LEN ? len : ROUTE_LEN, out);
	return true;
}

bool dstar_chan_save(uint16_t number, const channel_t *ch, const dstar_route_t *route)
{
	uint8_t packed[ROUTE_LEN];
	uint16_t len = route != NULL ? sizeof packed : 0u;
	channel_t c = *ch;
	codeplug_tag_t t = { .kind = CODEPLUG_KIND_DSTAR, .system = CODEPLUG_SYSTEM_NONE,
			     .flags = ch->rx_only ? 0u : CODEPLUG_TAG_TX };

	if (route != NULL && !dstar_route_pack(route, packed))
		return false;
	c.kind = CODEPLUG_KIND_DSTAR;
	c.system = CODEPLUG_SYSTEM_NONE;
	c.mode = RADIO_MODE_DMR;
	c.bw = RADIO_BW_12K5;
	c.rx_only = true;
	return codeplug_set_channel(number, &c) && (codeplug_tag_rewrite(number, c.name, &t, packed, len) ||
						     codeplug_tag_write(number, c.name, &t, packed, len));
}

// ── The radio-wide record ──

// A stored text field of n bytes: up to the first NUL, trailing spaces dropped, lower case read as upper; "" when a
// character is outside what ok_char takes
static void text_get(char *out, const uint8_t *b, int len, unsigned n, bool (*ok_char)(uint8_t))
{
	unsigned end = 0;

	while (end < n && (int)end < len && b[end] != 0)
		end++;
	while (end > 0 && b[end - 1] == ' ')
		end--;
	for (unsigned i = 0; i < end; i++) {
		uint8_t c = b[i] >= 'a' && b[i] <= 'z' ? (uint8_t)(b[i] - 'a' + 'A') : b[i];

		if (!ok_char(c)) {
			out[0] = '\0';
			return;
		}
		out[i] = (char)c;
	}
	out[end] = '\0';
}

static bool alnum(uint8_t c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
static bool my_char(uint8_t c) { return alnum(c) || c == '/'; }
static bool sfx_char(uint8_t c) { return alnum(c) || c == ' '; }
// The message as the slow data carries it: printable ASCII
static bool msg_char(uint8_t c) { return c >= 0x20u && c <= 0x7Eu; }

void dstar_radio_decode(const uint8_t *b, int len, dstar_radio_t *out)
{
	memset(out, 0, sizeof *out);
	if (len <= 0)
		return;
	if (len <= (int)DSTAR_MSG_CHARS) {
		// The source fork's record: its TX message alone, as case typed
		unsigned end = 0;

		while ((int)end < len && b[end] != 0 && msg_char(b[end]))
			end++;
		while (end > 0 && b[end - 1] == ' ')
			end--;
		memcpy(out->msg, b, end);
		return;
	}
	text_get(out->my, b + DSTAR_REC_MY, len - (int)DSTAR_REC_MY, DSTAR_CALL_CHARS, my_char);
	text_get(out->suffix, b + DSTAR_REC_SUFFIX, len - (int)DSTAR_REC_SUFFIX, DSTAR_SUFFIX_CHARS, sfx_char);
	if (len > (int)DSTAR_REC_MSG) {
		unsigned n = (unsigned)len - DSTAR_REC_MSG, end = 0;

		if (n > DSTAR_MSG_CHARS)
			n = DSTAR_MSG_CHARS;
		while (end < n && b[DSTAR_REC_MSG + end] != 0 && msg_char(b[DSTAR_REC_MSG + end]))
			end++;
		while (end > 0 && b[DSTAR_REC_MSG + end - 1] == ' ')
			end--;
		memcpy(out->msg, b + DSTAR_REC_MSG, end);
	}
	if (len > (int)DSTAR_REC_FLAGS) {
		out->dprs = (b[DSTAR_REC_FLAGS] & DSTAR_REC_DPRS) != 0;
		out->dprs_tx = (b[DSTAR_REC_FLAGS] & DSTAR_REC_DPRS_TX) != 0;
	}
}

// The text fields space padded, as they go on air
void dstar_radio_encode(const dstar_radio_t *r, uint8_t out[DSTAR_REC_BYTES])
{
	memset(out, ' ', DSTAR_REC_FLAGS);
	memcpy(out + DSTAR_REC_MY, r->my, strnlen(r->my, DSTAR_CALL_CHARS));
	memcpy(out + DSTAR_REC_SUFFIX, r->suffix, strnlen(r->suffix, DSTAR_SUFFIX_CHARS));
	memcpy(out + DSTAR_REC_MSG, r->msg, strnlen(r->msg, DSTAR_MSG_CHARS));
	out[DSTAR_REC_FLAGS] = (uint8_t)((r->dprs ? DSTAR_REC_DPRS : 0u) | (r->dprs_tx ? DSTAR_REC_DPRS_TX : 0u));
}

void dstar_radio_load(dstar_radio_t *out)
{
	uint8_t b[DSTAR_REC_BYTES + 8];

	dstar_radio_decode(b, codeplug_mode_settings(CODEPLUG_KIND_DSTAR, b, sizeof b), out);
}

// The flags byte's other bits are kept as stored: a later firmware or the editor may set them
bool dstar_radio_save(const dstar_radio_t *r)
{
	uint8_t old[DSTAR_REC_BYTES + 8], rec[DSTAR_REC_BYTES];
	int len = codeplug_mode_settings(CODEPLUG_KIND_DSTAR, old, sizeof old);
	uint16_t key = (uint16_t)(CODEPLUG_KEY_MODE_SET + CODEPLUG_KIND_DSTAR);

	dstar_radio_encode(r, rec);
	if (len > (int)DSTAR_REC_FLAGS)
		rec[DSTAR_REC_FLAGS] |= (uint8_t)(old[DSTAR_REC_FLAGS] & ~DSTAR_REC_OURS);
	bool blank = rec[DSTAR_REC_FLAGS] == 0u;
	for (unsigned i = 0; i < DSTAR_REC_FLAGS && blank; i++)
		blank = rec[i] == ' ';
	if (blank) {
		codeplug_kv_remove(key);	// nothing set: no record, as a new codeplug has
		return true;
	}
	return codeplug_kv_set(key, rec, sizeof rec);
}

static bool text_ok(const char *s, size_t max, bool (*ok_char)(uint8_t))
{
	size_t n = strlen(s);

	if (n > max)
		return false;
	for (size_t i = 0; i < n; i++)
		if (!ok_char((uint8_t)s[i]))
			return false;
	return true;
}

bool dstar_my_ok(const char *s)
{
	return text_ok(s, DSTAR_CALL_CHARS, my_char);
}

bool dstar_suffix_ok(const char *s)
{
	return text_ok(s, DSTAR_SUFFIX_CHARS, sfx_char);
}

void dstar_callsign(char out[DSTAR_CALL_CHARS + 1])
{
	dstar_radio_t r;

	dstar_radio_load(&r);
	if (r.my[0] == '\0') {
		// The YSF record (read whatever CONFIG_YSF says): ten characters, which MY's eight may not hold
		uint8_t y[16];
		int len = codeplug_mode_settings(CODEPLUG_KIND_YSF, y, sizeof y);
		char ysf[11];

		ysf[0] = '\0';
		if (len > 0)
			text_get(ysf, y, len, 10, my_char);
		if (strlen(ysf) <= DSTAR_CALL_CHARS)
			memcpy(r.my, ysf, strlen(ysf) + 1);
	}
	memcpy(out, r.my, sizeof r.my);
}

#endif	// CONFIG_DSTAR
