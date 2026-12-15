// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// D-STAR transmit (docs/spec/dstar.md 11): the call layer (core/dstar/dstar_tx.c) read back by the receive side's own
// decoders: the preamble, the frame sync, the coded header (dstar_header_decode_bits), each 96-bit frame
// (dstar_frame_decode) with the data sync every 21st, the end pattern; its slow data through the stream
// (dstar_stream.c): the message, the header a late receiver needs, a D-PRS line that dstar_position_parse accepts.
// Where the operator lets go: in the head, between frames, with a frame not yet sent. The message and the D-PRS line
// builders. Then two engines on made-up providers, one transmitting into the other's receiver through the session
// and the framer (the stage 1 receiver): the call heard with our header, the message, every voice frame in order, the
// end pattern; an encoder that stalls is covered with silence; a late receiver joins at a data sync and reads the
// header from the slow data; PTT refused without a transmitter.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dstar/dstar_engine.h"
#include "air/air_syms.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// Voice frame k: 9 bytes no other k makes (its first two bytes are k), never silence's
static void voice_of(uint16_t k, uint8_t v[DSTAR_VOICE_BYTES])
{
	v[0] = (uint8_t)(k >> 8);
	v[1] = (uint8_t)k;
	for (int i = 2; i < DSTAR_VOICE_BYTES; i++)
		v[i] = (uint8_t)(k * 29u + (unsigned)i * 11u + 0x15u);
}

static void callsign(uint8_t *out, const char *s, unsigned n)
{
	memset(out, ' ', n);
	memcpy(out, s, strlen(s) < n ? strlen(s) : n);
}

static dstar_header_t header_of(bool repeater)
{
	dstar_header_t h;

	memset(&h, 0, sizeof h);
	h.flags[0] = repeater ? DSTAR_FLAG_REPEATER : 0;
	callsign(h.rpt2, repeater ? "W8XYZ  G" : "DIRECT", DSTAR_CALL_CHARS);
	callsign(h.rpt1, repeater ? "W8XYZ  B" : "DIRECT", DSTAR_CALL_CHARS);
	callsign(h.ur, "CQCQCQ", DSTAR_CALL_CHARS);
	callsign(h.my, "KF8S", DSTAR_CALL_CHARS);
	callsign(h.suffix, "CRCB", DSTAR_SUFFIX_CHARS);
	return h;
}

static const char POSITION[] = "!4237.14N/08313.92W[Crucible";

// ── The builders ──
static void test_builders(void)
{
	char m[DSTAR_MSG_CHARS + 1];
	uint8_t line[DSTAR_DPRS_MAX], my[DSTAR_CALL_CHARS];
	int32_t lat = 0, lon = 0;
	uint8_t n;

	dstar_tx_message(m, "Hello\tworld");
	CHECK(strcmp(m, "Hello world         ") == 0, "message padded, control as space: '%s'", m);
	dstar_tx_message(m, "   ");
	CHECK(m[0] == '\0', "all spaces: none");
	dstar_tx_message(m, NULL);
	CHECK(m[0] == '\0', "NULL: none");
	dstar_tx_message(m, "0123456789abcdefghijKLMN");
	CHECK(strcmp(m, "0123456789abcdefghij") == 0, "cut at 20: '%s'", m);

	callsign(my, "KF8S", DSTAR_CALL_CHARS);
	n = dstar_dprs_line(line, my, POSITION);
	CHECK(n > 0 && line[n - 1] == '\r', "a line, ending in CR");
	CHECK(n > 0 && memcmp(line, "$$CRC", 5) == 0 && memcmp(line + 9, ",KF8S>APRS,DSTAR*:!4237", 23) == 0,
	      "GPS-A form: %.*s", n, (const char *)line);
	CHECK(dstar_position_parse(line, n, "KF8S", &lat, &lon) == DSTAR_POS_FIX, "the receiver takes it");
	CHECK(lat > 426180000 && lat < 426200000 && lon < -832310000 && lon > -832330000, "position %d %d", lat, lon);
	CHECK(dstar_position_parse(line, n, "W8XYZ", &lat, &lon) == DSTAR_POS_NONE, "another source's: not ours");
	line[20] ^= 1;
	CHECK(dstar_position_parse(line, n, "KF8S", &lat, &lon) == DSTAR_POS_NONE, "a changed byte fails the CRC");
	// An outside line: an ID-5100's, as DSDcc's tests carry it (testfec/crc.cpp, GPL-3.0, Edouard Griffiths F4EXB).
	// Its CRC covers what follows the comma, the CR included, as dstar_dprs_line computes it
	static const char icom[] = "$$CRC8C55,ALBERTO-9>API510,DSTAR*:/182454h4318.59N/00638.13E>/A=000000ICOM-ID5100 "
				   "TX 10w ant.97cm\r";
	CHECK(dstar_fcs((const uint8_t *)icom + 10, sizeof icom - 1u - 10u) == 0x8C55, "an ID-5100's line: CRC 8C55");
	CHECK(dstar_fcs((const uint8_t *)icom + 10, sizeof icom - 2u - 10u) != 0x8C55, "... and not without its CR");

	callsign(my, "", DSTAR_CALL_CHARS);
	CHECK(dstar_dprs_line(line, my, POSITION) == 0, "no callsign: no line");
	callsign(my, "KF8S", DSTAR_CALL_CHARS);
	CHECK(dstar_dprs_line(line, my, "!4237.14N/08313.92W[a comment much too long to fit the line") == 0,
	      "too long: no line");
}

// ── The call layer alone: drain it, then read the bits back ──
#define BITS_MAX	200000u
static uint8_t bits[BITS_MAX];
static uint32_t nbits;

// Send what is ready, piece symbols at a time; voice frames 1..nvoice, then let go (end_at: after that many frames
// were given; 0xFFFF after all). Returns the frames built
static dstar_tx_t dt;		// the last drain's: its counts (frames, slow_*)

static uint32_t drain(const dstar_header_t *h, const dstar_tx_data_t *d, uint16_t nvoice, uint16_t end_at,
		      uint16_t piece, bool end_in_head)
{
	uint16_t given = 0;

	dstar_tx_begin(&dt, h, d);
	nbits = 0;
	if (end_in_head)
		dstar_tx_end(&dt);
	for (int guard = 0; guard < 100000 && !dstar_tx_done(&dt); guard++) {
		uint16_t first, n = dstar_tx_ready(&dt, &first);

		if (!n) {
			uint8_t v[DSTAR_VOICE_BYTES];

			if (given == end_at || given == nvoice) {
				dstar_tx_end(&dt);
				continue;
			}
			voice_of((uint16_t)(1u + given++), v);
			CHECK(dstar_tx_voice(&dt, v), "a frame taken");
			CHECK(!dstar_tx_voice(&dt, v), "a second waits");
			continue;
		}
		if (n > piece)
			n = piece;
		for (uint16_t i = 0; i < n && nbits < BITS_MAX; i++) {
			uint8_t s = air_sym_get(dstar_tx_syms(&dt), (uint16_t)(first + i));

			CHECK(s == 1 || s == 3, "two levels only");
			bits[nbits++] = s == 1;
		}
		dstar_tx_sent(&dt, n);
	}
	CHECK(dstar_tx_done(&dt), "done");
	return dt.frames;
}

static void to_bytes(uint32_t at, unsigned n, uint8_t *out)
{
	memset(out, 0, (n + 7) / 8);
	for (unsigned i = 0; i < n; i++)
		out[i >> 3] |= (uint8_t)(bits[at + i] << (i & 7u));
}

// What the stream read from the slow data
static struct {
	unsigned starts, headers, voices, ends, messages, lines;
	dstar_header_t h;
	char msg[DSTAR_MSG_CHARS + 1];
	uint8_t line[DSTAR_LINE_MAX];
	unsigned nline;
} sr;
static void s_start(const dstar_header_t *h, void *c) { (void)c; sr.starts++; if (h) sr.h = *h; }
static void s_header(const dstar_header_t *h, void *c) { (void)c; sr.headers++; sr.h = *h; }
static void s_voice(const uint8_t v[DSTAR_VOICE_BYTES], void *c) { (void)c; (void)v; sr.voices++; }
static void s_end(void *c) { (void)c; sr.ends++; }
static void s_message(const char t[DSTAR_MSG_CHARS + 1], void *c) { (void)c; sr.messages++; memcpy(sr.msg, t, sizeof sr.msg); }
static void s_data(const uint8_t *l, unsigned n, void *c)
{
	(void)c;
	sr.lines++;
	sr.nline = n < sizeof sr.line ? n : (unsigned)sizeof sr.line;
	memcpy(sr.line, l, sr.nline);
}
static const dstar_stream_ops_t sops = { s_start, s_header, s_voice, s_end, s_message, s_data };

static bool rb_silence;	// read_back: the frames are silence (let go before any voice)

// The transmission read back: head, frames (voice k in frame k-1, the data sync every 21st), end. Feeds the stream
// from frame join (0: from the header; else a late receiver from that frame, a data sync's)
static void read_back(const dstar_header_t *want, uint32_t frames, uint16_t join)
{
	static dstar_hdr_work_t w;
	static dstar_stream_t s;
	uint8_t b[DSTAR_HDR_AIR_BYTES], f[DSTAR_FRAME_BYTES], v[DSTAR_VOICE_BYTES], slow[DSTAR_SLOW_BYTES];
	uint8_t want_v[DSTAR_VOICE_BYTES];
	dstar_header_t h;
	uint32_t at = 0, bad = 0;

	CHECK(nbits == DSTAR_TX_HEAD_SYMS + frames * DSTAR_FRAME_BITS + DSTAR_END_BITS, "length %u for %u frames",
	      (unsigned)nbits, (unsigned)frames);
	for (unsigned i = 0; i < DSTAR_PREAMBLE_BITS; i++)
		bad += bits[i] != !(i & 1u);
	CHECK(bad == 0, "preamble 1010...");
	to_bytes(DSTAR_PREAMBLE_BITS, DSTAR_HDR_SYNC_BITS, b);
	CHECK((b[0] | b[1] << 8) == 0x0537, "frame sync 111 0110 0101 0000 (%04X)", b[0] | b[1] << 8);
	at = DSTAR_PREAMBLE_BITS + DSTAR_HDR_SYNC_BITS;
	to_bytes(at, DSTAR_HDR_CODED, b);
	CHECK(dstar_header_decode_bits(b, &w, &h) == 0, "the header decodes, no bit corrected");
	CHECK(memcmp(&h, want, sizeof h) == 0, "the header sent");
	at += DSTAR_HDR_CODED;

	memset(&sr, 0, sizeof sr);
	dstar_stream_init(&s, &sops, NULL);
	if (!join)
		dstar_stream_header(&s, &h);
	for (uint32_t k = 0; k < frames; k++, at += DSTAR_FRAME_BITS) {
		bool sync;

		to_bytes(at, DSTAR_FRAME_BITS, f);
		sync = dstar_frame_decode(f, v, slow);
		CHECK(sync == (k % DSTAR_FRAMES == 0), "frame %u: data sync %d", (unsigned)k, sync);
		if (rb_silence)
			memcpy(want_v, dstar_silence, sizeof want_v);
		else
			voice_of((uint16_t)(k + 1u), want_v);
		CHECK(memcmp(v, want_v, sizeof v) == 0, "frame %u: its voice", (unsigned)k);
		if (k >= join)
			dstar_stream_frame(&s, f, sync);
	}
	to_bytes(at, DSTAR_END_BITS, f);
	CHECK(dstar_end_errs(f) == 0, "the end pattern");
	memset(f + 6, 0, sizeof f - 6);
	dstar_stream_frame(&s, f, false);
	CHECK(sr.ends == 1 && !s.in_call, "the stream ends at the end pattern");
}

static void test_call_layer(void)
{
	dstar_header_t h = header_of(true), hs = header_of(false);
	dstar_tx_data_t d;
	uint8_t my[DSTAR_CALL_CHARS];
	uint32_t n;

	// Voice only: every superframe repeats the header; a late receiver finds it
	n = drain(&hs, NULL, 50, 0xFFFF, 1000, false);
	CHECK(n == 50, "50 frames");
	CHECK(dt.slow_hdr == 50 && dt.slow_msg == 0 && dt.slow_dprs == 0, "counted: every frame the header (%u %u %u)",
	      (unsigned)dt.slow_hdr, (unsigned)dt.slow_msg, (unsigned)dt.slow_dprs);
	read_back(&hs, n, 0);
	CHECK(sr.starts == 1 && sr.voices == 50 && sr.messages == 0 && sr.lines == 0, "a call of 50 frames");
	read_back(&hs, n, DSTAR_FRAMES);
	CHECK(sr.starts == 1 && sr.headers == 1 && memcmp(&sr.h, &hs, sizeof hs) == 0,
	      "a late receiver reads the header from the slow data");

	// The message, then the header, by turns; odd pieces
	memset(&d, 0, sizeof d);
	dstar_tx_message(d.msg, "Crucible D-STAR");
	n = drain(&h, &d, 90, 0xFFFF, 37, false);
	// Superframes: message (its four blocks in 8 frames), header (21), message, header, then 6 frames (5 of message)
	CHECK(dt.slow_msg == 21 && dt.slow_hdr == 42 && dt.slow_dprs == 0, "counted: message %u, header %u",
	      (unsigned)dt.slow_msg, (unsigned)dt.slow_hdr);
	read_back(&h, n, 0);
	CHECK(sr.messages >= 1 && strcmp(sr.msg, "Crucible D-STAR") == 0, "the message: '%s'", sr.msg);
	read_back(&h, n, DSTAR_FRAMES);
	CHECK(sr.headers == 1 && memcmp(&sr.h, &h, sizeof h) == 0, "late: the header between the messages");
	CHECK(sr.messages >= 1, "late: the message");

	// D-PRS with the message: the line spans superframes, then the header comes
	callsign(my, "KF8S", DSTAR_CALL_CHARS);
	d.dprs_len = dstar_dprs_line(d.dprs, my, POSITION);
	CHECK(d.dprs_len > 30, "a line longer than one superframe's room");
	n = drain(&h, &d, 130, 0xFFFF, 96, false);
	CHECK(dt.slow_msg > 0 && dt.slow_dprs > 0 && dt.slow_hdr > 0 && dt.slow_msg + dt.slow_dprs + dt.slow_hdr <= dt.frames,
	      "counted: message, D-PRS and header");
	read_back(&h, n, 0);
	CHECK(sr.lines >= 1 && sr.nline == d.dprs_len && memcmp(sr.line, d.dprs, d.dprs_len) == 0, "the D-PRS line");
	CHECK(strcmp(sr.msg, "Crucible D-STAR") == 0, "and the message");
	read_back(&h, n, 3 * DSTAR_FRAMES);
	CHECK(sr.headers == 1, "late: the header after the data");

	// D-PRS alone: one superframe holds it
	memset(d.msg, 0, sizeof d.msg);
	n = drain(&hs, &d, 45, 0xFFFF, 500, false);
	read_back(&hs, n, 0);
	CHECK(sr.lines == 1 && sr.messages == 0, "the line once, no message");

	// Let go in the head: header, one frame of silence (never the end pattern right after the header), the end
	n = drain(&hs, NULL, 50, 0xFFFF, 100, true);
	CHECK(n == 1, "one frame: %u", (unsigned)n);
	rb_silence = true;
	read_back(&hs, n, 0);
	rb_silence = false;
	// ... and after the head, before the first voice frame
	n = drain(&hs, NULL, 0, 0xFFFF, 100, false);
	CHECK(n == 1, "one frame: %u", (unsigned)n);
	rb_silence = true;
	read_back(&hs, n, 0);
	rb_silence = false;
	// ... between frames, and with a frame not yet sent (drain lets go once given frames are taken)
	n = drain(&hs, NULL, 50, 7, 1, false);
	CHECK(n == 7, "7 frames, then the end: %u", (unsigned)n);
	read_back(&hs, n, 0);
	CHECK(sr.voices == 7, "7 heard");
}

// ── Two engines: radio 0 transmits into radio 1's receiver ──
#define CHUNK	144
#define DEPTH	4
typedef struct {
	air_event_cb_t cb;
	void *ctx;
	bool open, on, started, tx_ok;
	air_tx_chunk_t q[DEPTH];
	uint8_t qn;
	uint32_t now_us;
} prov_t;
static prov_t prov[2];
static uint32_t heard_from;	// radio 1 hears radio 0 from this symbol of the transmission on (a late receiver)
static uint32_t sent_syms;
static uint8_t first_syms[DSTAR_TX_LEAD_SYMS + DSTAR_PREAMBLE_BITS + DSTAR_HDR_SYNC_BITS];	// radio 0's, from go
static uint16_t n_first;

static void ev(prov_t *p, uint8_t kind, const air_chunk_t *c)
{
	air_event_t e = { .kind = kind, .t_us = p->now_us, .chunk = c };

	if (p->cb)
		p->cb(&e, p->ctx);
}

static void hear(prov_t *p, const uint8_t *syms, uint16_t n)
{
	int8_t soft[CHUNK];
	air_chunk_t c = { .t_us = p->now_us, .nsyms = n, .sync_at = -1, .hard = syms, .soft = soft };

	for (uint16_t i = 0; i < n; i++)
		soft[i] = (int8_t)(air_sym_level(air_sym_get(syms, i)) * AIR_SOFT_OUTER / 3);
	if (p->open && !p->on)
		ev(p, AIR_EV_RX, &c);
}

static uint32_t rng_state = 0x5A17u;
static void noise(uint8_t *b, unsigned n)
{
	for (unsigned k = 0; k < n; k++) {
		rng_state = rng_state * 1103515245u + 12345u;
		b[k] = (uint8_t)(rng_state >> 16);
	}
}

static void tick(uint8_t i)
{
	prov_t *p = &prov[i], *far = &prov[i ^ 1u];
	uint8_t idle[CHUNK / 4];

	p->now_us += 30000;
	if (!p->on) {
		if (!far->on) {
			noise(idle, sizeof idle);
			hear(p, idle, CHUNK);
		}
		return;
	}
	if (!p->started) {
		p->started = true;
		ev(p, AIR_EV_TX_STARTED, NULL);
	}
	if (p->qn == 0) {
		memset(idle, 0x77, sizeof idle);
		hear(far, idle, CHUNK);
		ev(p, AIR_EV_TX_UNDERRUN, NULL);
		return;
	}
	air_tx_chunk_t c = p->q[0];

	memmove(p->q, p->q + 1, (size_t)--p->qn * sizeof c);
	for (uint16_t k = 0; i == 0 && k < c.nsyms && n_first < sizeof first_syms; k++)
		first_syms[n_first++] = air_sym_get(c.syms, k);
	if (sent_syms + c.nsyms <= heard_from) {
		noise(idle, sizeof idle);
		hear(far, idle, c.nsyms);
	} else {
		hear(far, c.syms, c.nsyms);
	}
	sent_syms += c.nsyms;
	if (c.flags & AIR_TX_LAST) {
		p->on = false;
		ev(p, AIR_EV_TX_DONE, NULL);
	} else {
		ev(p, AIR_EV_TX_SPACE, NULL);
	}
}

static uint32_t p_fit(uint8_t i, const air_profile_t *pr)
{
	return pr->sym_rate == 4800 && pr->levels == 2 ?
		AIR_FIT_RX | AIR_FIT_SOFT | (prov[i].tx_ok ? AIR_FIT_TX : 0u) : 0u;
}
static bool p_open(uint8_t i, air_event_cb_t cb, void *ctx)
{
	bool tx_ok = prov[i].tx_ok;

	memset(&prov[i], 0, sizeof prov[i]);
	prov[i].tx_ok = tx_ok;
	prov[i].cb = cb;
	prov[i].ctx = ctx;
	prov[i].open = true;
	return true;
}
static bool p_begin(uint8_t i) { if (!prov[i].qn) return false; prov[i].on = true; prov[i].started = false; return true; }
static bool p_queue(uint8_t i, const air_tx_chunk_t *c)
{
	if (prov[i].qn == DEPTH)
		return false;
	prov[i].q[prov[i].qn++] = *c;
	return true;
}
static void p_end(uint8_t i) { if (prov[i].qn) prov[i].q[prov[i].qn - 1].flags |= AIR_TX_LAST; }
static void p_abort(uint8_t i) { prov[i].qn = 0; prov[i].on = false; ev(&prov[i], AIR_EV_TX_DONE, NULL); }

#define PROVIDER(i) \
	static uint32_t fit##i(const air_profile_t *pr) { return p_fit(i, pr); } \
	static bool open##i(const air_profile_t *pr, air_event_cb_t cb, void *ctx) { (void)pr; return p_open(i, cb, ctx); } \
	static void close##i(void) { prov[i].open = prov[i].on = false; prov[i].cb = NULL; } \
	static void restart##i(void) { } \
	static bool begin##i(void) { return p_begin(i); } \
	static bool queue##i(const air_tx_chunk_t *c) { return p_queue(i, c); } \
	static uint8_t space##i(void) { return (uint8_t)(DEPTH - prov[i].qn); } \
	static void end##i(void) { p_end(i); } \
	static void abort##i(void) { p_abort(i); } \
	static uint32_t now##i(void) { return prov[i].now_us; } \
	static hal_air_t air##i = { fit##i, open##i, close##i, restart##i, begin##i, queue##i, space##i, end##i, \
				    abort##i, now##i, NULL, NULL, NULL, NULL, 144, DEPTH, 60, 100 };
PROVIDER(0)
PROVIDER(1)

#define VMAX	600
typedef struct {
	dstar_engine_t e;
	uint16_t starts, ends;
	dstar_call_t call;
	uint8_t heard[VMAX][DSTAR_VOICE_BYTES];
	uint16_t nheard;
	uint16_t made, taken;		// the encoder's frames: made so far, taken by the engine
} radio_t;
static radio_t r[2];

static void h_start(const dstar_call_t *c, void *ctx) { radio_t *x = ctx; x->starts++; x->call = *c; }
static void h_update(const dstar_call_t *c, void *ctx) { radio_t *x = ctx; x->call = *c; }
static void h_end(void *ctx) { ((radio_t *)ctx)->ends++; }
static void h_voice(const uint8_t v[DSTAR_VOICE_BYTES], bool first, void *ctx)
{
	radio_t *x = ctx;

	(void)first;
	if (x->nheard < VMAX)
		memcpy(x->heard[x->nheard++], v, DSTAR_VOICE_BYTES);
}
static bool h_tx(uint8_t v[DSTAR_VOICE_BYTES], void *ctx)
{
	radio_t *x = ctx;

	if (x->taken == x->made)
		return false;
	voice_of((uint16_t)(1u + x->taken++), v);
	return true;
}
static const dstar_engine_hooks_t hooks = { h_start, h_update, h_voice, h_end, NULL, h_tx };

static void start(uint8_t i, const hal_air_t *a)
{
	memset(&r[i], 0, sizeof r[i]);
	CHECK(dstar_engine_begin(&r[i].e, a, &hooks, &r[i]), "radio %u begins", i);
}

// Radio 0 keys for n_key chunk periods (30 ms); its encoder makes 3 frames each 2 periods (20 ms frames) except during
// stall_from..stall_to. Returns the periods to the end
static uint16_t over(const dstar_header_t *h, const dstar_tx_data_t *d, uint16_t n_key, uint16_t stall_from,
		     uint16_t stall_to)
{
	uint16_t n;

	sent_syms = 0;
	n_first = 0;
	CHECK(dstar_engine_tx_prepare(&r[0].e, h, d), "primed");
	CHECK(dstar_engine_tx_state(&r[0].e) == AIR_TX_PRIMING && !prov[0].on, "primed, not sending");
	CHECK(dstar_engine_tx_go(&r[0].e), "go");
	for (n = 0; n < 2000; n++) {
		if (n == n_key)
			dstar_engine_tx_stop(&r[0].e);
		if (n < n_key && !(n >= stall_from && n < stall_to))
			r[0].made = (uint16_t)(r[0].made + 1u + (n & 1u));
		tick(0);
		tick(1);
		if (dstar_engine_tx_state(&r[0].e) == AIR_TX_DONE) {
			dstar_engine_tx_clear(&r[0].e);
			break;
		}
	}
	for (int k = 0; k < 20; k++) {
		tick(0);
		tick(1);
	}
	return n;
}

// The frames heard: silence aside, voice from, from + 1, ... in order with none missing
static bool in_order(const radio_t *x, uint16_t from, uint16_t *n_voice, uint16_t *n_silence, uint16_t *gaps)
{
	uint8_t f[DSTAR_VOICE_BYTES];
	uint16_t next = from;
	bool ok = true;

	*n_voice = *n_silence = *gaps = 0;
	for (uint16_t i = 0; i < x->nheard; i++) {
		if (memcmp(x->heard[i], dstar_silence, sizeof dstar_silence) == 0) {
			(*n_silence)++;
			continue;
		}
		uint16_t k = (uint16_t)(x->heard[i][0] << 8 | x->heard[i][1]);
		voice_of(k, f);
		if (memcmp(f, x->heard[i], sizeof f) != 0 || k < next) {
			ok = false;
			continue;
		}
		if (k != next && i)
			(*gaps)++;
		next = (uint16_t)(k + 1u);
		(*n_voice)++;
	}
	return ok;
}

static void test_loopback(void)
{
	dstar_header_t h = header_of(true);
	dstar_tx_data_t d;
	dstar_engine_view_t v;
	uint16_t nv, ns, gaps;

	memset(&d, 0, sizeof d);
	dstar_tx_message(d.msg, "Loopback test");
	prov[0].tx_ok = true;
	prov[1].tx_ok = false;
	start(0, &air0);
	start(1, &air1);
	for (int k = 0; k < 10; k++) {
		tick(0);
		tick(1);
	}
	CHECK(r[1].starts == 0, "noise: no call");

	// A call: 3 s keyed
	heard_from = 0;
	over(&h, &d, 100, 0xFFFF, 0xFFFF);
	CHECK(r[1].starts == 1 && r[1].ends == 1, "one call heard, ended (%u %u)", r[1].starts, r[1].ends);
	// On the air: 100 ms of the preamble's 1010 first (the lead-in), running on into the preamble, then the frame sync
	{
		static const uint8_t sync[DSTAR_HDR_SYNC_BITS] = { 1, 1, 1, 0, 1, 1, 0, 0, 1, 0, 1, 0, 0, 0, 0 };
		unsigned bad = 0, pre = DSTAR_TX_LEAD_SYMS + DSTAR_PREAMBLE_BITS;

		CHECK(n_first == sizeof first_syms && DSTAR_TX_LEAD_SYMS == 480u, "lead-in %u symbols", DSTAR_TX_LEAD_SYMS);
		for (unsigned k = 0; k < pre; k++)
			bad += first_syms[k] != ((k & 1u) ? 3u : 1u);
		for (unsigned k = 0; k < DSTAR_HDR_SYNC_BITS; k++)
			bad += first_syms[pre + k] != (sync[k] ? 1u : 3u);
		CHECK(bad == 0, "1010 for %u bits, then the frame sync (%u wrong)", pre, bad);
	}
	CHECK(r[1].call.have_header && !r[1].call.late && memcmp(&r[1].call.h, &h, sizeof h) == 0, "our header");
	CHECK(strcmp(r[1].call.msg, "Loopback test") == 0, "the message: '%s'", r[1].call.msg);
	CHECK(in_order(&r[1], 1, &nv, &ns, &gaps), "voice in order");
	CHECK(gaps == 0 && nv >= r[0].taken - 2 && nv > 100, "every frame: %u of %u taken, %u silence", nv, r[0].taken, ns);
	dstar_engine_view(&r[0].e, &v);
	CHECK(v.tx_calls == 1 && v.tx == AIR_TX_IDLE, "the sender's view: one call, idle");
	dstar_engine_view(&r[1].e, &v);
	CHECK(v.stats.ends == 1 && v.stats.headers == 1 && v.stats.lost == 0, "ended by the end pattern, not lost");

	// The encoder stalls for 300 ms: silence covers it
	r[0].made = r[0].taken = 0;
	r[1].nheard = 0;
	r[1].starts = r[1].ends = 0;
	over(&h, NULL, 100, 40, 50);
	CHECK(r[1].starts == 1 && r[1].ends == 1, "one call");
	CHECK(in_order(&r[1], 1, &nv, &ns, &gaps), "in order");
	CHECK(ns > 0 && gaps == 0, "silence over the stall (%u), no gap", ns);
	dstar_engine_view(&r[0].e, &v);
	CHECK(v.tx_filler > 0, "filler counted (%u)", (unsigned)v.tx_filler);

	// A late receiver: it hears from the third superframe on, and joins at a data sync
	r[0].made = r[0].taken = 0;
	r[1].nheard = 0;
	r[1].starts = r[1].ends = 0;
	heard_from = DSTAR_TX_LEAD_SYMS + DSTAR_TX_HEAD_SYMS + 2u * DSTAR_SYNC_EVERY + 300u;
	over(&h, NULL, 200, 0xFFFF, 0xFFFF);
	heard_from = 0;
	CHECK(r[1].starts == 1 && r[1].ends == 1, "one late call");
	CHECK(r[1].call.late && r[1].call.have_header && memcmp(&r[1].call.h, &h, sizeof h) == 0,
	      "joined late, the header from the slow data");
	CHECK(in_order(&r[1], r[1].nheard ? (uint16_t)(r[1].heard[0][0] << 8 | r[1].heard[0][1]) : 1, &nv, &ns, &gaps) &&
	      gaps == 0 && nv > 150, "from its join, every frame (%u)", nv);

	// No transmitter: PTT refused
	CHECK(!dstar_engine_tx_prepare(&r[1].e, &h, NULL), "radio 1 cannot transmit");
	dstar_engine_end(&r[0].e);
	dstar_engine_end(&r[1].e);
}

int main(void)
{
	test_builders();
	test_call_layer();
	test_loopback();
	printf("dstarTxTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
