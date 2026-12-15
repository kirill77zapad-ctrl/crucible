// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Voice prompt packs (core/voice): the IMA ADPCM decoder, the key hash, the pack reader on a pack built here (header
// and body checks, layout refusals, binary search, block decoding), the voice area check (storage_voice_size), the
// player through the real beep path (core/radio/beep.c on a fake audio stream), and, given a folder, the fixture
// tools/voice_pack.py wrote: each clip decoded here must equal the tool's decode, sample for sample
// (docs/spec/voice-prompts.md 6-8)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "voice/ima_adpcm.h"
#include "voice/voice_pack.h"
#include "voice/voice_play.h"
#include "voice/voice_say.h"
#include "voice_test_pack.h"
#include "radio/beep.h"
#include "storage/storage.h"

// storage.c is linked for storage_crc32 and the area checks; the flash is a size and a map, never read
void storage_lock(void) {}
void storage_unlock(void) {}
static hal_flash_t test_flash = { .size = 0x1000000u, .erase_size = 0x1000u };
const board_t board = { .name = "test", .flash = &test_flash };

// The beep path's stream: start keeps the callback, the test calls it a block at a time
static audio_block_cb_t audio_cb;
static bool fake_start(audio_block_cb_t cb, void *ctx)
{
	(void)ctx;
	audio_cb = cb;
	return true;
}
static void fake_stop(void)
{
	audio_cb = NULL;
}
static const hal_audio_t fake_audio = { .start = fake_start, .stop = fake_stop };

static int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

typedef struct {
	const uint8_t *buf;
	uint32_t size;
	unsigned reads;
	uint32_t fail_at;	// a read touching this offset fails (UINT32_MAX for none)
} mem_t;

static bool mem_read(void *ctx, uint32_t off, void *out, uint32_t n)
{
	mem_t *m = ctx;
	m->reads++;
	if (off > m->size || n > m->size - off || (m->fail_at >= off && m->fail_at < off + n)) {
		return false;
	}
	memcpy(out, m->buf + off, n);
	return true;
}

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

// A pack of n clips, clip k named "K<k>" (voice_test_pack.h)
static uint32_t make_pack(uint8_t *p, unsigned n)
{
	static char names[16][8];
	const char *keys[16];
	for (unsigned k = 0; k < n; k++) {
		snprintf(names[k], sizeof names[k], "K%u", k);
		keys[k] = names[k];
	}
	return voice_test_pack(p, keys, n);
}

static void reseal(uint8_t *p)
{
	put32(p + 60, storage_crc32(0, p, 60));
}

static void test_hash(void)
{
	// FNV-1a's published vectors, and the tool's (tools/voice_pack.py self_test)
	CHECK(voice_key_hash("") == 0x811C9DC5u);
	CHECK(voice_key_hash("a") == 0xE40C292Cu);
	CHECK(voice_key_hash("foobar") == 0xBF9CF968u);
}

static void test_decoder(void)
{
	ima_state_t s;
	ima_begin(&s, 0, 200);
	CHECK(s.index == IMA_INDEX_MAX);			// a bad header index is held, not read past the table
	ima_begin(&s, 32700, 88);
	CHECK(ima_decode(&s, 7) == 32767 && s.index == 88);	// clamp high
	ima_begin(&s, -32700, 88);
	CHECK(ima_decode(&s, 15) == -32768 && s.index == 88);	// clamp low
	ima_begin(&s, 0, 0);
	CHECK(ima_decode(&s, 0) == 0 && s.index == 0);		// 7 >> 3 is 0; the index floor
	ima_begin(&s, 100, 10);					// step 19: 2 + 19 + 9 + 4 = 34
	CHECK(ima_decode(&s, 7) == 134 && s.index == 18);
	CHECK(ima_decode(&s, 8 | 4) == 134 - (41 >> 3) - 41 && s.index == 20);	// step 41
	// Low nibble first
	int16_t out[4];
	ima_begin(&s, 0, 20);
	ima_decode_bytes(&s, (const uint8_t[]){ 0x80, 0x07 }, 2, out);
	ima_state_t r;
	ima_begin(&r, 0, 20);
	CHECK(out[0] == ima_decode(&r, 0) && out[1] == ima_decode(&r, 8) && out[2] == ima_decode(&r, 7) &&
	      out[3] == ima_decode(&r, 0));
}

static void test_reader(void)
{
	static uint8_t pack[4096];
	uint32_t size = make_pack(pack, 9);
	mem_t m = { pack, size, 0, UINT32_MAX };
	voice_pack_t p;
	char name[VOICE_PACK_NAME + 1];

	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_OK);
	CHECK(p.clips == 9 && p.total == size && p.gap_ms == 70 && p.version == 202612031u && strcmp(p.lang, "en") == 0);
	CHECK(voice_pack_verify(&p) == VOICE_PACK_OK);
	CHECK(voice_pack_name(&p, name) && strcmp(name, "test voice") == 0);

	// Every clip found, at its place; a key not there is not
	for (unsigned k = 0; k < 9; k++) {
		char key[8];
		voice_clip_t c;
		snprintf(key, sizeof key, "K%u", k);
		m.reads = 0;
		CHECK(voice_pack_find(&p, voice_key_hash(key), &c));
		CHECK(m.reads <= 4);					// a binary search: log2(9) rounded up
		CHECK(c.len == VOICE_CLIP_HEADER + k + 1u && voice_clip_samples(&c) == 2u * (k + 1u));
		voice_clip_reader_t r;
		CHECK(voice_clip_begin(&p, &c, &r));
		CHECK(r.ima.predictor == -1000 + (int)k && r.ima.index == k);
		// Decoded in blocks of 2 samples, it matches the decoder run on its bytes
		int16_t got[32], want[32];
		uint32_t n = 0, d;
		while ((d = voice_clip_read(&p, &r, got + n, 2)) > 0) {
			n += d;
		}
		ima_state_t s;
		ima_begin(&s, (int16_t)(-1000 + (int)k), (uint8_t)k);
		static const uint8_t codes[16] = { 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77,
						   0x77, 0x77, 0x77, 0x77 };
		ima_decode_bytes(&s, codes, k + 1u, want);
		CHECK(n == 2u * (k + 1u) && memcmp(got, want, n * sizeof got[0]) == 0);
		CHECK(voice_clip_read(&p, &r, got, 32) == 0);
	}
	voice_clip_t c;
	CHECK(!voice_pack_find(&p, voice_key_hash("K9"), &c));
	CHECK(!voice_pack_find(&p, 0, &c) && !voice_pack_find(&p, 0xFFFFFFFFu, &c));

	// An odd max decodes whole bytes only
	CHECK(voice_pack_find(&p, voice_key_hash("K3"), &c));
	voice_clip_reader_t r;
	int16_t pcm[16];
	CHECK(voice_clip_begin(&p, &c, &r) && voice_clip_read(&p, &r, pcm, 3) == 2 && voice_clip_read(&p, &r, pcm, 1) == 0);
	// A read error ends the clip
	m.fail_at = c.at + VOICE_CLIP_HEADER + 1u;
	CHECK(voice_clip_begin(&p, &c, &r) && voice_clip_read(&p, &r, pcm, 2) == 2);
	CHECK(voice_clip_read(&p, &r, pcm, 16) == 0 && r.left == 0 && voice_clip_read(&p, &r, pcm, 16) == 0);
	m.fail_at = 70;
	CHECK(voice_pack_verify(&p) == VOICE_PACK_READ);
	m.fail_at = UINT32_MAX;

	// A body byte changed: the header still opens, the body CRC fails
	pack[size - 1] ^= 1;
	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_OK && voice_pack_verify(&p) == VOICE_PACK_BAD_BODY);
	pack[size - 1] ^= 1;
	// No magic (erased flash), a header byte changed, an unknown format
	static const uint8_t erased[VOICE_PACK_INDEX_AT] = { 0xFF, 0xFF, 0xFF, 0xFF };
	mem_t e = { erased, sizeof erased, 0, UINT32_MAX };
	CHECK(voice_pack_open(&p, mem_read, &e, sizeof erased) == VOICE_PACK_NONE);
	CHECK(p.read == NULL && voice_pack_verify(&p) == VOICE_PACK_NONE);
	pack[17] ^= 1;
	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_BAD_HEADER);
	pack[17] ^= 1;
	pack[4] = 2;
	reseal(pack);
	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_BAD_FORMAT);
	pack[4] = 1;
	put16(pack + 6, 16000);
	reseal(pack);
	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_BAD_FORMAT);
	put16(pack + 6, 8000);
	reseal(pack);
	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_OK);
	// Bigger than its area, an index that doesn't fit, a clip count that overflows the index size
	CHECK(voice_pack_open(&p, mem_read, &m, size - 1) == VOICE_PACK_BAD_LAYOUT);
	CHECK(voice_pack_open(&p, mem_read, &m, 10) == VOICE_PACK_NONE);
	put32(pack + 20, 10);
	reseal(pack);
	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_BAD_LAYOUT);
	put32(pack + 20, 0x40000000u);
	put32(pack + 28, 0);			// 0x40000000 * 12 wraps to 0 in 32 bits
	reseal(pack);
	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_BAD_LAYOUT);
	make_pack(pack, 9);
	put32(pack + 36, 0xFFFFFFF0u);		// data size: data_at + size wraps
	reseal(pack);
	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_BAD_LAYOUT);
	make_pack(pack, 9);
	put32(pack + 40, size + 1);
	reseal(pack);
	CHECK(voice_pack_open(&p, mem_read, &m, 4096) == VOICE_PACK_BAD_LAYOUT);
	// An index entry pointing past the data, or shorter than a clip header, is not found
	make_pack(pack, 9);
	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_OK);
	uint8_t *e0 = pack + VOICE_PACK_INDEX_AT;
	uint32_t h0 = (uint32_t)e0[0] | (uint32_t)e0[1] << 8 | (uint32_t)e0[2] << 16 | (uint32_t)e0[3] << 24;
	put32(e0 + 4, p.data_size);
	CHECK(!voice_pack_find(&p, h0, &c));
	put32(e0 + 4, 0);
	put32(e0 + 8, 3);
	CHECK(!voice_pack_find(&p, h0, &c));
	// An empty pack opens and finds nothing
	size = make_pack(pack, 0);
	m.size = size;
	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_OK && voice_pack_verify(&p) == VOICE_PACK_OK);
	CHECK(!voice_pack_find(&p, voice_key_hash("K0"), &c));
}

static uint8_t *slurp(const char *path, uint32_t *n)
{
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	long len = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *b = malloc(len > 0 ? (size_t)len : 1u);
	if (b != NULL && fread(b, 1, (size_t)len, f) != (size_t)len) {
		free(b);
		b = NULL;
	}
	fclose(f);
	*n = (uint32_t)len;
	return b;
}

// The pack tools/voice_pack.py built from synthesized WAVs, decoded here and compared with its own decode
static void test_fixture(const char *dir)
{
	char path[1024], key[64];
	uint32_t size, n;
	snprintf(path, sizeof path, "%s/fixture.cvp", dir);
	uint8_t *pack = slurp(path, &size);
	CHECK(pack != NULL);
	if (pack == NULL) {
		return;
	}
	mem_t m = { pack, size, 0, UINT32_MAX };
	voice_pack_t p;
	CHECK(voice_pack_open(&p, mem_read, &m, size) == VOICE_PACK_OK && voice_pack_verify(&p) == VOICE_PACK_OK);
	snprintf(path, sizeof path, "%s/keys.txt", dir);
	FILE *keys = fopen(path, "r");
	CHECK(keys != NULL);
	unsigned clips = 0;
	while (keys != NULL && fscanf(keys, "%63s", key) == 1) {
		voice_clip_t c;
		voice_clip_reader_t r;
		CHECK(voice_pack_find(&p, voice_key_hash(key), &c) && voice_clip_begin(&p, &c, &r));
		snprintf(path, sizeof path, "%s/%s.pcm", dir, key);
		uint8_t *want = slurp(path, &n);
		CHECK(want != NULL && n == 2u * voice_clip_samples(&c));
		int16_t *got = malloc(2u * voice_clip_samples(&c) + 2u);
		uint32_t at = 0, d;
		while (got != NULL && (d = voice_clip_read(&p, &r, got + at, 160)) > 0) {	// 20 ms blocks
			at += d;
		}
		CHECK(at == voice_clip_samples(&c));
		for (uint32_t k = 0; want != NULL && got != NULL && k < at && 2u * k + 1u < n; k++) {
			int16_t w = (int16_t)(want[2 * k] | want[2 * k + 1] << 8);
			if (got[k] != w) {
				printf("FAIL %s sample %u: C %d, tool %d\n", key, (unsigned)k, got[k], w);
				failures++;
				break;
			}
		}
		free(got);
		free(want);
		clips++;
	}
	if (keys != NULL) {
		fclose(keys);
	}
	CHECK(clips == p.clips && clips > 0);
	free(pack);
}

// The STM32 radios' map with the voice area in the top 768 KB (boards/uv380_family/flash_uvf.c)
static const hal_flash_map_t map_uvf = {
	.settings_addr = 0x011000u, .settings_size = 0x008000u, .journal_addr = 0x019000u,
	.openfw_eeprom = 0, .openfw_flash = 0x020000u, .openfw_end = 0xE00000u,
	.calibration_addr = 0x010000u, .calibration_size = 0x200u, .native_addr = 0xE00000u, .native_size = 0x100000u,
	.staging_addr = 0xF00000u, .staging_size = 0x03D000u, .satellite_addr = 0xF3D000u, .satellite_size = 0x003000u,
	.voice_addr = 0xF40000u, .voice_size = 0x0C0000u,
};

static void test_area(void)
{
	hal_flash_map_t m = map_uvf;
	test_flash.map = &m;
	CHECK(storage_voice_size() == 0x0C0000u);
	CHECK(storage_staging_size() == 0x03D000u);
	CHECK(hal_flash_map_end(&m, 0x1000u) == 0x1000000u);	// the top byte of a 16 MB chip, not past it
	CHECK(hal_flash_map_for(&m, NULL, 0x800000u, 0x1000u) == NULL);	// an 8 MB part can't hold it
	m.voice_size = 0x0C1000u;		// past the chip's end
	CHECK(storage_voice_size() == 0);
	m = map_uvf;
	m.voice_addr = 0xF3F000u;		// over the satellite data
	CHECK(storage_voice_size() == 0);
	m = map_uvf;
	m.voice_addr = 0xDF0000u;		// over the open-firmware room
	CHECK(storage_voice_size() == 0);
	m = map_uvf;
	m.voice_addr = 0xF40800u;		// not a whole sector
	CHECK(storage_voice_size() == 0);
	m = map_uvf;
	m.voice_size = 0;
	CHECK(storage_voice_size() == 0);
	m = map_uvf;
	m.staging_size = 0x041000u;		// staging that runs into the voice area is no staging
	CHECK(storage_staging_size() == 0);
	test_flash.map = NULL;
	CHECK(storage_voice_size() == 0);
	CHECK(voice_play_load(false) == VOICE_PACK_NONE && voice_play_pack() == NULL);
	voice_say_begin();
	voice_say_key("K1");
	CHECK(!voice_say_start(100, false));	// no pack: nothing plays, beeps stay as they are
}

// Run the beep stream (and the radio task's voice_service between blocks, unless starve) until the beep path goes
// quiet; returns the blocks played into out (cap blocks)
static unsigned run_stream(int16_t *out, unsigned cap, bool service)
{
	unsigned b = 0;
	while (b < cap && audio_cb != NULL && (beep_busy() || voice_busy())) {
		int16_t mic[AUDIO_BLOCK_SAMPLES] = { 0 };
		audio_cb(mic, out + b * AUDIO_BLOCK_SAMPLES, NULL);
		b++;
		if (service) {
			voice_service();
		}
	}
	return b;
}

// The samples a clip decodes to, scaled as the beep path plays them at level 100 (16000 in Q15)
static uint32_t ref_clip(const voice_pack_t *p, const char *key, int16_t *out)
{
	voice_clip_t c;
	voice_clip_reader_t r;
	if (!voice_pack_find(p, voice_key_hash(key), &c) || !voice_clip_begin(p, &c, &r)) {
		return 0;
	}
	uint32_t n = voice_clip_read(p, &r, out, 4096);
	for (uint32_t i = 0; i < n; i++) {
		out[i] = (int16_t)(((int32_t)out[i] * 16000) >> 15);
	}
	return n;
}

static void test_player(void)
{
	static uint8_t buf[4096];
	static int16_t out[64 * AUDIO_BLOCK_SAMPLES], ref[2048];
	uint32_t size = make_pack(buf, 4);
	mem_t m = { buf, size, 0, UINT32_MAX };
	voice_stats_t st;

	beep_init(&fake_audio);
	CHECK(voice_play_load_from(mem_read, &m, 4096, true) == VOICE_PACK_OK && voice_play_pack() != NULL);
	const voice_pack_t *p = voice_play_pack();

	// K3, a key the pack lacks (skipped), K1: K3's 8 samples, the pack's 70 ms gap, K1's 4
	uint32_t n = ref_clip(p, "K3", ref);
	CHECK(n == 8u);
	uint32_t gap = 70u * 8u;
	memset(ref + n, 0, gap * sizeof(ref[0]));
	n += gap;
	n += ref_clip(p, "K1", ref + n);
	CHECK(n == 8u + 560u + 4u);
	voice_reset_stats();
	beep_reset_stats();
	voice_say_begin();
	voice_say_key("K3");
	voice_say_key("NOT_IN_PACK");
	voice_say_key("K1");
	CHECK(!voice_say_start(0, false));	// level 0: nothing
	CHECK(voice_say_start(100, false) && voice_busy() && audio_cb != NULL);
	memset(out, 0x55, sizeof(out));
	unsigned blocks = run_stream(out, 64, true);
	beep_stats_t bs;
	beep_get_stats(&bs);
	voice_get_stats(&st);
	CHECK(st.sentences == 1u && st.clips == 2u && st.missing == 1u && st.underruns == 0u && st.dropped == 0u);
	CHECK(!voice_busy() && !beep_busy());
	CHECK(bs.leads >= 1u && bs.last == (uint8_t)BEEP_PCM);
	// The lead-in's silent blocks, the sentence exactly, then silence to the route's hold
	unsigned at = bs.leads * AUDIO_BLOCK_SAMPLES, bad = 0;
	for (unsigned i = 0; i < at; i++) {
		bad += out[i] != 0;
	}
	for (unsigned i = 0; i < n; i++) {
		bad += out[at + i] != ref[i];
	}
	for (unsigned i = at + n; i < blocks * AUDIO_BLOCK_SAMPLES; i++) {
		bad += out[i] != 0;
	}
	CHECK(bad == 0u);
	CHECK(blocks * AUDIO_BLOCK_SAMPLES >= at + n);

	// The radio task late: the audio side plays silence for the block it lacks, then the rest in order
	voice_reset_stats();
	voice_say_begin();
	voice_say_key("K3");
	voice_say_key("K1");
	CHECK(voice_say_start(100, false));
	memset(out, 0, sizeof(out));
	int16_t mic[AUDIO_BLOCK_SAMPLES] = { 0 };
	for (unsigned b = 0; b < 8u && audio_cb != NULL; b++) {
		audio_cb(mic, out + b * AUDIO_BLOCK_SAMPLES, NULL);	// no voice_service: two blocks were filled first
	}
	voice_get_stats(&st);
	CHECK(st.underruns >= 1u && voice_busy());
	run_stream(out, 64, true);
	CHECK(!voice_busy());

	// Stop (PTT): the next block ends it
	voice_say_begin();
	voice_say_key("K3");
	voice_say_key("K1");
	CHECK(voice_say_start(100, false));
	voice_stop();
	int16_t blk[AUDIO_BLOCK_SAMPLES];
	CHECK(!voice_pcm_block(blk, AUDIO_BLOCK_SAMPLES) && blk[0] == 0);
	voice_service();
	CHECK(!voice_busy());
	run_stream(out, 64, true);
	CHECK(!beep_busy());

	// Up to VOICE_QUEUE_MAX clips a sentence
	voice_reset_stats();
	voice_say_begin();
	for (unsigned k = 0; k < VOICE_QUEUE_MAX + 8u; k++) {
		voice_say_key("K0");
	}
	voice_get_stats(&st);
	CHECK(st.dropped == 8u && st.missing == 0u);
	voice_say_begin();

	// A read error while a clip starts: the clip is skipped and counted
	voice_reset_stats();
	voice_say_begin();
	voice_say_key("K2");
	m.fail_at = p->data_at;		// every clip header from the first
	voice_say_key("K0");
	CHECK(voice_say_start(100, false));
	run_stream(out, 64, true);
	voice_get_stats(&st);
	CHECK(st.read_errors >= 1u && !voice_busy());
	m.fail_at = UINT32_MAX;
}

// The sentence builder against tools/voice_pack.py say-fixture: the same clips for every case the tool lists (say.txt:
// mode, phonetic, text, missing count, the keys), then numbers, frequencies and a full queue
static uint8_t *say_pack;
static uint32_t say_size;
static mem_t say_mem;

static bool say_open(const char *dir)
{
	char path[1024];
	snprintf(path, sizeof path, "%s/say.cvp", dir);
	say_pack = slurp(path, &say_size);
	if (say_pack == NULL) {
		return false;
	}
	say_mem = (mem_t){ say_pack, say_size, 0, UINT32_MAX };
	return voice_play_load_from(mem_read, &say_mem, say_size, true) == VOICE_PACK_OK;
}

// The queue holds exactly these keys' clips, in order
static bool queue_is(const char *keys)
{
	const voice_clip_t *q;
	uint8_t n = voice_say_queue(&q), k = 0;
	char key[64];
	const char *s = keys;
	int used;
	while (sscanf(s, "%63s%n", key, &used) == 1) {
		voice_clip_t c;
		if (k >= n || !voice_pack_find(voice_play_pack(), voice_key_hash(key), &c) ||
		    c.at != q[k].at || c.len != q[k].len) {
			printf("# clip %u: want %s\n", k, key);
			return false;
		}
		k++;
		s += used;
	}
	if (k != n) {
		printf("# %u clips queued, want %u\n", n, k);
	}
	return k == n;
}

static void test_say(const char *dir)
{
	char path[1024], line[4096];
	CHECK(say_open(dir));
	if (voice_play_pack() == NULL) {
		return;
	}
	snprintf(path, sizeof path, "%s/say.txt", dir);
	FILE *f = fopen(path, "r");
	CHECK(f != NULL);
	unsigned cases = 0;
	while (f != NULL && fgets(line, sizeof line, f) != NULL) {
		char *mode = strtok(line, "\t"), *phon = strtok(NULL, "\t"), *text = strtok(NULL, "\t");
		char *missing = strtok(NULL, "\t"), *keys = strtok(NULL, "\n");
		if (mode == NULL || phon == NULL || text == NULL || missing == NULL) {
			CHECK(false);
			continue;
		}
		voice_say_begin();
		if (strcmp(mode, "spell") == 0) {
			voice_say_spell(text, *phon == '1');
		} else {
			voice_say_name(text, *phon == '1');
		}
		bool ok = queue_is(keys != NULL ? keys : "") && voice_say_missed() == (uint8_t)atoi(missing);
		if (!ok) {
			printf("# say case %s %s \"%s\"\n", mode, phon, text);
		}
		CHECK(ok);
		cases++;
	}
	if (f != NULL) {
		fclose(f);
	}
	CHECK(cases >= 15u);

	voice_say_begin();
	voice_say_number(-42);
	CHECK(queue_is("VOICE_MINUS VOICE_DIGIT_4_INITIAL VOICE_DIGIT_2_FINAL"));
	voice_say_begin();
	voice_say_number(0);
	CHECK(queue_is("VOICE_DIGIT_0_FINAL"));
	voice_say_begin();
	voice_say_number(INT32_MIN);			// 2147483648, no overflow
	CHECK(queue_is("VOICE_MINUS VOICE_DIGIT_2_INITIAL VOICE_DIGIT_1_MEDIAL VOICE_DIGIT_4_MEDIAL VOICE_DIGIT_7_MEDIAL "
		       "VOICE_DIGIT_4_MEDIAL VOICE_DIGIT_8_MEDIAL VOICE_DIGIT_3_MEDIAL VOICE_DIGIT_6_MEDIAL "
		       "VOICE_DIGIT_4_MEDIAL VOICE_DIGIT_8_FINAL"));
	voice_say_begin();
	voice_say_freq(146940000u, false);
	CHECK(queue_is("VOICE_DIGIT_1_INITIAL VOICE_DIGIT_4_MEDIAL VOICE_DIGIT_6_MEDIAL VOICE_POINT VOICE_DIGIT_9_MEDIAL "
		       "VOICE_DIGIT_4_FINAL"));
	voice_say_begin();
	voice_say_freq(446006250u, false);		// a 6.25 kHz step keeps every digit it needs
	CHECK(queue_is("VOICE_DIGIT_4_INITIAL VOICE_DIGIT_4_MEDIAL VOICE_DIGIT_6_MEDIAL VOICE_POINT VOICE_DIGIT_0_MEDIAL "
		       "VOICE_DIGIT_0_MEDIAL VOICE_DIGIT_6_MEDIAL VOICE_DIGIT_2_MEDIAL VOICE_DIGIT_5_FINAL"));
	voice_say_begin();
	voice_say_freq(144000000u, true);		// one fraction digit kept; the fixture has no "megahertz"
	CHECK(queue_is("VOICE_DIGIT_1_INITIAL VOICE_DIGIT_4_MEDIAL VOICE_DIGIT_4_MEDIAL VOICE_POINT VOICE_DIGIT_0_FINAL"));
	CHECK(voice_say_missed() == 1u);

	// Say status: the channel's name (its words as words), the mode spelled, the battery
	voice_say_begin();
	voice_say_status("RPT 2", 0u, "M17", 80, false);
	CHECK(queue_is("VOICE_WORD_REPEATER VOICE_DIGIT_2_FINAL VOICE_LETTER_M_INITIAL VOICE_DIGIT_1_MEDIAL "
		       "VOICE_DIGIT_7_FINAL VOICE_BATTERY VOICE_DIGIT_8_INITIAL VOICE_DIGIT_0_FINAL VOICE_PERCENT"));
	CHECK(voice_say_missed() == 0u);
	voice_say_begin();				// the VFO: its frequency; no battery; Phonetic names, never the mode
	voice_say_status("", 446006250u, "DMR", -1, true);
	CHECK(queue_is("VOICE_DIGIT_4_INITIAL VOICE_DIGIT_4_MEDIAL VOICE_DIGIT_6_MEDIAL VOICE_POINT VOICE_DIGIT_0_MEDIAL "
		       "VOICE_DIGIT_0_MEDIAL VOICE_DIGIT_6_MEDIAL VOICE_DIGIT_2_MEDIAL VOICE_DIGIT_5_FINAL "
		       "VOICE_LETTER_D_INITIAL VOICE_LETTER_M_MEDIAL VOICE_LETTER_R_FINAL"));
	CHECK(voice_say_missed() == 1u);		// "megahertz"
	voice_say_begin();
	voice_say_status("AB", 0u, NULL, -1, true);	// a name spelled phonetic where the pack has the words
	CHECK(queue_is("VOICE_NATO_A_INITIAL VOICE_NATO_B_FINAL"));

	// A sentence longer than the queue is cut at VOICE_QUEUE_MAX, counted as dropped, not missing
	voice_stats_t st;
	voice_reset_stats();
	voice_say_begin();
	voice_say_spell("ABCDEFGHIJKLMNOPRSTUVWYABCDEFGHIJKLMNOP", false);	// 39 symbols the pack has
	const voice_clip_t *q;
	CHECK(voice_say_queue(&q) == VOICE_QUEUE_MAX && voice_say_missed() == 0u);
	voice_get_stats(&st);
	CHECK(st.dropped == 39u - VOICE_QUEUE_MAX && st.missing == 0u);
	voice_say_begin();
	CHECK(voice_say_queue(&q) == 0u && voice_say_missed() == 0u);
	free(say_pack);
	say_pack = NULL;
	voice_play_load_from(mem_read, &say_mem, 0, false);	// leave no pack open on freed memory
}

int main(int argc, char **argv)
{
	test_hash();
	test_decoder();
	test_reader();
	test_area();
	test_player();
	if (argc > 1) {
		test_fixture(argv[1]);
		test_say(argv[1]);
	}
	printf("# voicePackTest: %d checks, %d failures%s\n", checks, failures, argc > 1 ? " (with the tool's fixture)" : "");
	return failures ? 1 : 0;
}
