// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 lyra XE1POC
// Copyright (c) 2026 David Behnke
// D-STAR DV receive (docs/spec/dstar.md): the radio header, the voice frame and its slow data, a call's stream of
// frames, and the positions D-PRS carries. JARL D-STAR specification sections 4.1, 6 and appendices 1 and 2. Ported
// from lyra XE1POC's GPL-3.0 fork (CREDITS.md; src/dstar/dv_frame.c, dv_stream.c, dv_data.c); the stream takes the
// frames the air framer cuts (dstar_air.h) instead of searching a bit stream itself, and the header decoder is
// core/fec's soft Viterbi.
//
// Bytes carry air bits earliest first in bit 0, as D-STAR sends them.
//
// D-STAR is a registered trademark of Icom Incorporated. Crucible is not affiliated with or endorsed by Icom.
#ifndef RFOUNDRY_DSTAR_H
#define RFOUNDRY_DSTAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DSTAR_HDR_BYTES		39	// flags, RPT2, RPT1, UR, MY, suffix
#define DSTAR_HDR_FCS_BYTES	(DSTAR_HDR_BYTES + 2)
#define DSTAR_HDR_CODED		660	// (41 x 8 + 2 tail) x 2: the coded header's bits on air
#define DSTAR_HDR_AIR_BYTES	((DSTAR_HDR_CODED + 7) / 8)
#define DSTAR_VOICE_BYTES	9
#define DSTAR_SLOW_BYTES	3
#define DSTAR_FRAME_BYTES	(DSTAR_VOICE_BYTES + DSTAR_SLOW_BYTES)
#define DSTAR_FRAMES		21	// a superframe: frame 0 carries the data sync
#define DSTAR_CALL_CHARS	8
#define DSTAR_SUFFIX_CHARS	4
#define DSTAR_MSG_CHARS		20
#define DSTAR_LINE_MAX		256	// a D-PRS line (GPS-A or NMEA) from the slow data

// flags[0]
#define DSTAR_FLAG_DATA		0x80u	// a DD (data) transmission: not voice
#define DSTAR_FLAG_REPEATER	0x40u	// routed through a repeater

// The radio header as sent: three flag bytes, then the callsigns, space-padded, not NUL-terminated
typedef struct {
	uint8_t flags[3];
	uint8_t rpt2[DSTAR_CALL_CHARS], rpt1[DSTAR_CALL_CHARS], ur[DSTAR_CALL_CHARS], my[DSTAR_CALL_CHARS];
	uint8_t suffix[DSTAR_SUFFIX_CHARS];
} dstar_header_t;

// The header decoder's memory: the caller's (an engine's, not the stack)
typedef struct {
	int8_t soft[DSTAR_HDR_CODED];
	uint16_t dec[DSTAR_HDR_CODED / 2];
	uint8_t raw[(DSTAR_HDR_CODED / 2 + 7) / 8];
} dstar_hdr_work_t;

// The header encoder's memory, for a caller that keeps it off the stack
typedef struct {
	uint8_t in[(DSTAR_HDR_FCS_BYTES * 8 + 2 + 7) / 8];
	uint8_t coded[DSTAR_HDR_AIR_BYTES], scr[DSTAR_HDR_AIR_BYTES];
} dstar_hdr_enc_t;

// --- Frames (dstar_frame.c) ---

// The CRC of the header and of GPS-A lines: CCITT, reflected (0x8408), from 0xFFFF, inverted
uint16_t dstar_fcs(const uint8_t *b, size_t n);
// The 41 header bytes with their FCS (also what the slow data repeats)
void dstar_header_pack(const dstar_header_t *h, uint8_t raw[DSTAR_HDR_FCS_BYTES]);
// False when the FCS does not match
bool dstar_header_unpack(const uint8_t raw[DSTAR_HDR_FCS_BYTES], dstar_header_t *h);
// The coded header as sent after the frame sync: convolutional code, interleave, scramble
void dstar_header_encode(const dstar_header_t *h, uint8_t air[DSTAR_HDR_AIR_BYTES]);
// The same from the 41 bytes as sent (the FCS taken as it is, as an MMDVM modem does), in the caller's memory
void dstar_header_encode_raw(const uint8_t raw[DSTAR_HDR_FCS_BYTES], uint8_t air[DSTAR_HDR_AIR_BYTES], dstar_hdr_enc_t *w);
// soft: one value per coded bit in air order, positive a 1, negative a 0, 0 unknown. Returns the coded bits the
// Viterbi decoder corrected, or -1 when the FCS fails
int dstar_header_decode(const int8_t soft[DSTAR_HDR_CODED], dstar_hdr_work_t *w, dstar_header_t *h);
// The same from hard bits
int dstar_header_decode_bits(const uint8_t air[DSTAR_HDR_AIR_BYTES], dstar_hdr_work_t *w, dstar_header_t *h);

// A voice frame: the 72-bit voice (the mbe2400 frame as sent, core/mbe/mbe2400.h), then the slow data, scrambled,
// or the data sync in frame 0
void dstar_frame_encode(uint8_t out[DSTAR_FRAME_BYTES], const uint8_t voice[DSTAR_VOICE_BYTES],
	const uint8_t slow[DSTAR_SLOW_BYTES], unsigned seq);
// True when the slow-data field is the data sync (slow is then zero)
bool dstar_frame_decode(const uint8_t frame[DSTAR_FRAME_BYTES], uint8_t voice[DSTAR_VOICE_BYTES],
	uint8_t slow[DSTAR_SLOW_BYTES]);
// Bit errors between the frame's first 48 bits and the end pattern
unsigned dstar_end_errs(const uint8_t frame[DSTAR_FRAME_BYTES]);
// The slow data of frame seq (1..20) that repeats the header: five bytes a frame pair, type 0x5n
void dstar_slow_header(const uint8_t raw[DSTAR_HDR_FCS_BYTES], unsigned seq, uint8_t slow[DSTAR_SLOW_BYTES]);

extern const uint8_t dstar_end_pattern[6];
// A voice frame of silence (the 2400 bit/s codec's, as D-STAR radios send it)
extern const uint8_t dstar_silence[DSTAR_VOICE_BYTES];

// --- A call's stream (dstar_stream.c) ---

typedef struct {
	// A call starts: from its header, or h NULL when joined at a data sync (late entry)
	void (*start)(const dstar_header_t *h, void *ctx);
	// A late call's header, read from the slow data
	void (*header)(const dstar_header_t *h, void *ctx);
	void (*voice)(const uint8_t voice[DSTAR_VOICE_BYTES], void *ctx);
	void (*end)(void *ctx);
	// The 20-character message, trailing spaces removed
	void (*message)(const char text[DSTAR_MSG_CHARS + 1], void *ctx);
	// A D-PRS line, its CR or LF included
	void (*data)(const uint8_t *line, unsigned n, void *ctx);
} dstar_stream_ops_t;

typedef struct {
	dstar_stream_ops_t ops;
	void *ctx;
	bool in_call, have_header;
	uint8_t seq;			// the next frame's number in the superframe, 0xFF until a sync
	uint8_t first[DSTAR_SLOW_BYTES];	// the odd frame's half of a slow-data block
	bool first_ok;
	uint8_t msg_mask;
	uint8_t hdr_used;		// header bytes from the slow data, the latest last
	char msg[DSTAR_MSG_CHARS + 1];
	uint8_t hdr[DSTAR_HDR_FCS_BYTES];
	uint16_t line_used;
	bool line_skip;
	uint8_t line[DSTAR_LINE_MAX];
} dstar_stream_t;

void dstar_stream_init(dstar_stream_t *s, const dstar_stream_ops_t *ops, void *ctx);
// Ends a call in progress (end is called), then waits for the next
void dstar_stream_reset(dstar_stream_t *s);
// A decoded header: a call starts. A data transmission's header is ignored. False if it was
bool dstar_stream_header(dstar_stream_t *s, const dstar_header_t *h);
// The next frame. sync: the framer saw the data sync in it. A sync outside a call starts one (late entry). Returns
// false when the frame is the end pattern and the call ended, or no call is in progress
bool dstar_stream_frame(dstar_stream_t *s, const uint8_t frame[DSTAR_FRAME_BYTES], bool sync);

// --- D-PRS (dstar_data.c, with APRS and position) ---

typedef enum { DSTAR_POS_NONE, DSTAR_POS_FIX, DSTAR_POS_NO_FIX } dstar_pos_t;

// A received MY callsign, trimmed and NUL-terminated, that a position can belong to
bool dstar_source_valid(const char *source);
// A complete GPS-A or NMEA line. GPS-A must name the header's source; NMEA relies on that header. Bad checksums,
// truncated fields and reports of other stations leave the outputs unchanged. NO_FIX is a checked NMEA loss-of-fix
// report
dstar_pos_t dstar_position_parse(const uint8_t *line, size_t n, const char *source, int32_t *lat_e7,
	int32_t *lon_e7);

#endif
