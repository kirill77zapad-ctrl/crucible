// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// room commands and replies (ysf_wx.h, docs/spec/ysf.md 9)
#include "ysf/ysf_wx.h"

#include <stddef.h>
#include <string.h>

// ── Commands (9.2): a sequence byte, three bytes of command, 0x26, the parameters in ASCII, 0x03 and the byte sum of
// everything before the sum ──
#define WX_SEP		0x26
#define WX_END		0x03

static const uint8_t code[4][3] = {
	{ 0x5D, 0x71, 0x5F },	// DX: the node's status
	{ 0x5D, 0x23, 0x5F },	// CONNECT
	{ 0x5D, 0x2A, 0x5F },	// DISCONNECT
	{ 0x5D, 0x66, 0x5F },	// ALL: the room list (SEARCH too, with other parameters)
};

static void digits(uint8_t *out, uint32_t v, uint8_t n)
{
	while (n--) {
		out[n] = (uint8_t)('0' + v % 10u);
		v /= 10u;
	}
}

static uint8_t sum8(const uint8_t *d, uint16_t n)
{
	uint8_t s = 0;

	while (n--)
		s = (uint8_t)(s + *d++);
	return s;
}

uint8_t ysf_wx_command(uint8_t cmd, uint32_t arg, const char *text, uint8_t out[YSF_WX_CMD_MAX])
{
	uint8_t n = 0;

	if (cmd > YSF_WX_SEARCH)
		return 0;
	out[n++] = 0x00;
	memcpy(out + n, code[cmd == YSF_WX_SEARCH ? YSF_WX_ALL : cmd], 3);
	n += 3;
	out[n++] = WX_SEP;
	switch (cmd) {
	case YSF_WX_CONNECT:
		digits(out + n, arg % 100000u, 5);	// the room ID, then a space
		n += 5;
		out[n++] = ' ';
		break;
	case YSF_WX_ALL:
		out[n++] = '0';				// "01": the list; the first entry in three digits
		out[n++] = '1';
		digits(out + n, arg >= 1 && arg <= 999 ? arg : 1, 3);
		n += 3;
		break;
	case YSF_WX_SEARCH:
		memcpy(out + n, "11001", 5);		// "11": a search from the first entry; the text in 16, upper case
		n += 5;
		for (uint8_t i = 0; i < YSF_WX_TEXT_LEN; i++) {
			char c = text && *text ? *text++ : ' ';

			out[n++] = (uint8_t)(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
		}
		break;
	default:
		break;
	}
	out[n++] = WX_END;
	out[n] = sum8(out, n);
	return (uint8_t)(n + 1);
}

// ── Replies (9.3), parsed as their bytes come ──
#define ROOMS_AT	29		// a list's first room entry
#define ROOM_LEN	50
#define BLOCKS_MAX	5		// room for a full page and its final padding

static void text_of(const uint8_t *src, uint8_t n, char *out)
{
	int8_t k = (int8_t)n;

	for (uint8_t i = 0; i < n; i++)
		out[i] = (src[i] >= 0x20 && src[i] < 0x7F) ? (char)src[i] : ' ';
	while (k > 0 && out[k - 1] == ' ')
		k--;
	out[k] = '\0';
}

static unsigned num_of(const uint8_t *src, uint8_t n)
{
	unsigned v = 0;

	while (n--) {
		if (*src >= '0' && *src <= '9')
			v = v * 10u + (unsigned)(*src - '0');
		src++;
	}
	return v;
}

// out keeps the last reply taken: the room list stays for the screens while other replies come and go (a reply
// that isn't a list never writes its room entries)
void ysf_wx_rx_begin(ysf_wx_rx_t *r)
{
	memset(r, 0, offsetof(ysf_wx_rx_t, out));
	r->on = true;
}

static bool is_list(const uint8_t *h)
{
	return h[1] == 0x5D && h[2] == 0x46 && h[3] == 0x5F;
}

bool ysf_wx_rx_room_list(const ysf_wx_rx_t *r)
{
	const uint8_t *h = r->hdr;

	return r->pos >= 6 && is_list(h) && (h[4] == 0x25 || h[4] == 0x26) && h[5] != '0';
}

static bool all_chars(const uint8_t *s, unsigned n, uint8_t lo, uint8_t hi)
{
	for (unsigned i = 0; i < n; i++)
		if (s[i] < lo || s[i] > hi)
			return false;
	return true;
}

// Gateways can space-pad the count from their catalog. A blank count supplies no number.
static bool room_users(const uint8_t s[3])
{
	unsigned first = 0, end = 3;

	while (first < end && s[first] == ' ')
		first++;
	while (first < end && s[end - 1] == ' ')
		end--;
	return all_chars(s + first, end - first, '0', '9');
}

static void take(ysf_wx_rx_t *r, uint8_t b)
{
	uint16_t p = r->pos;

	if (p < sizeof r->hdr)
		r->hdr[p] = b;
	if (!r->hold_rooms && p >= ROOMS_AT && is_list(r->hdr)) {
		unsigned j = (unsigned)(p - ROOMS_AT) / ROOM_LEN, i = (unsigned)(p - ROOMS_AT) % ROOM_LEN;

		r->rec[i] = b;
		if (i == ROOM_LEN - 1 && j < YSF_WX_ROOMS && r->rec[i] == '\r') {
			if (j == r->rows && r->rec[0] == (r->hdr[5] == '0' ? '1' : '5') &&
			    all_chars(r->rec + 1, 5, '0', '9') && room_users(r->rec + 22)) {
				ysf_wx_room_t *room = &r->out.room[j];
				unsigned u = num_of(r->rec + 22, 3);

				text_of(r->rec + 1, 5, room->id);
				text_of(r->rec + 6, 16, room->name);
				room->users = (uint8_t)(u > 255 ? 255 : u);
				r->rows++;
			} else if (j == r->rows + r->padding && all_chars(r->rec, ROOM_LEN - 1, ' ', ' ')) {
				r->padding++;
			}
		}
	}
	// The end marker: a 0x03 followed by the sum of every byte before that sum (the last such pair counts: the
	// sum may itself be 0x03, and the frames are padded past the end)
	if (p >= 1 && r->prev == WX_END && b == r->sum)
		r->end = p;		// the 0x03 is at p - 1
	r->sum = (uint8_t)(r->sum + b);
	r->prev = b;
	r->pos = (uint16_t)(p + 1);
}

bool ysf_wx_rx_frame(ysf_wx_rx_t *r, uint8_t fn, uint8_t bn, uint8_t ft, const uint8_t c1[20], const uint8_t c2[20],
		     uint8_t ok)
{
	if (!r->on || r->broken)
		return false;
	if (r->complete) {
		if (r->ft != 7 || r->blk + 1u >= BLOCKS_MAX) {
			r->broken = true;
			return false;
		}
		r->complete = false;
		r->blk++;
		r->fn = 0;
	}
	if (bn != (r->blk & 3u) || fn != r->fn || ft < 1 || fn > ft || (fn != 0 && ft != r->ft) ||
	    ok != 3 || (fn == 1 && r->blk && c2[0] != 0)) {
		r->broken = true;
		return false;
	}
	if (fn == 0) {
		r->ft = ft;	// FN 0 carries addressing, not message bytes
	} else {
		if (fn >= 2)
			for (uint8_t i = 0; i < 20; i++)
				take(r, c1[i]);
		for (uint8_t i = fn == 1 && r->blk ? 1 : 0; i < 20; i++)
			take(r, c2[i]);
	}
	r->fn++;
	r->complete = fn == ft;
	return r->complete && ft < 7 && !r->late;
}

bool ysf_wx_rx_end(ysf_wx_rx_t *r)
{
	const uint8_t *h = r->hdr;
	ysf_wx_t *w = &r->out;
	unsigned end;

	if (!r->on)
		return false;
	r->on = false;
	if (r->broken || !r->complete || !r->end)
		return false;
	end = r->end - 1u;		// the 0x03
	if (h[1] != 0x5D || h[3] != 0x5F || (h[4] != 0x25 && h[4] != 0x26))
		return false;
	if (is_list(h) && end >= ROOMS_AT) {
		// The list: [7..11] the node's ID, [12..21] its callsign, [22..24] rooms on the page, [25..27] in all; a
		// search's result has '0' at [5], '1' at [22] and its count at [23..24]
		bool search = h[5] == '0';
		unsigned count_at = search ? 23 : 22;
		unsigned n = num_of(h + count_at, 25u - count_at);
		unsigned total = num_of(h + 25, 3);
		char call[sizeof w->node_call];

		if (r->hold_rooms || h[28] != '\r' || !all_chars(h + count_at, 28u - count_at, '0', '9') ||
		    n > YSF_WX_ROOMS || end != ROOMS_AT + n * ROOM_LEN ||
		    r->rows > total || r->rows + r->padding != n)
			return false;

		// A list names its node by callsign only: another node's name and room are not this one's
		text_of(h + 12, 10, call);
		if (strcmp(call, w->node_call) != 0) {
			w->node_name[0] = w->room_id[0] = w->room_name[0] = '\0';
			w->link_known = w->connected = false;
		}
		w->search = search;
		w->rooms = r->rows;
		w->rooms_total = (uint16_t)total;
		w->kind = YSF_WX_ALL;
		w->sequence = h[0];
		text_of(h + 7, 5, w->node_id);
		text_of(h + 12, 10, w->node_call);
		return true;
	}
	// The two layouts share fields, with an 18-byte prefix on the commercial node's replies.
	unsigned offset;
	switch (h[2]) {
	case 0x51: case 0x41: offset = 5; break;
	case 0x52: case 0x42: offset = 23; break;
	default: return false;
	}
	if (end < offset + 52u)
		return false;

	bool short_reply = offset == 5;
	const uint8_t *state = h + offset + 29;
	w->connected = state[0] == '1' && (state[1] == '5' || (short_reply && state[1] == '3'));
	w->link_known = w->connected ||
		(state[0] == '1' && (state[1] == '2' || (short_reply && (state[1] == '0' || state[1] == '1'))));
	w->kind = (h[2] & 0xF0) == 0x50 ? YSF_WX_DX :
		!w->link_known ? YSF_WX_LINK_UNKNOWN : w->connected ? YSF_WX_CONNECT : YSF_WX_DISCONNECT;
	w->sequence = h[0];
	text_of(h + offset, 5, w->node_id);
	text_of(h + offset + 5, 10, w->node_call);
	text_of(h + offset + 15, 14, w->node_name);
	if (w->connected || !w->link_known) {
		text_of(h + offset + 31, 5, w->room_id);
		text_of(h + offset + 36, 16, w->room_name);
	} else {
		w->room_id[0] = w->room_name[0] = '\0';
	}
	return true;
}
