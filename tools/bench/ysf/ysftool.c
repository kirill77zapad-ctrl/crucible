// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// YSF bench tool on the firmware's own code: the frame codec and call layer of core/ysf and the framer of core/air,
// built for the host. tools/bench/ysftool.py is its front end; this program writes JSON lines on stdout. Voice is
// opaque: the frames the call layer hands on, never speech.
//
//   ysftool decode IN.dibits [--unpacked] [--fich]	symbols through the framer and the call layer
//   ysftool disc IN.raw RATE FULL NARROW [--invert] [--fich]	FM discriminator samples (int16 LE, RATE Hz, FULL Hz
//						at full scale; 0: unknown) through the soft modem on YSF's wide
//						profile (NARROW 0) or its narrow one (1), then as decode
//   ysftool gen OUT.dibits CALL DGID FRAMES [dn|vd1|vw] [narrow]	a voice transmission as the transmit path builds
//						it, in DN (the default), V/D mode 1 or VW: CALL with radio ID K7Q2Z,
//						FRAMES voice frames (made-up patterns: AMBE, or IMBE for VW), then its
//						end; narrow: FICH DEV set
//   ysftool mod IN.dibits OUT.raw RATE FULL DEV_HZ [NOISE_HZ]	an RRC 0.2 4-level FSK transmitter and an FM
//						discriminator: symbols to samples (for tests), DEV_HZ the outer level
//
// --fich prints every frame's FICH as the receive path read it (fich_errs -1: lost), and with disc the deviation
// measured over the frame (dev_hz, the outer level from the samples' spread; needs FULL).
//
// Dibit files: four symbols to a byte, the first in bits 7-6; 01 = +3, 00 = +1, 10 = -1, 11 = -3 (hal/hal_air.h).
// --unpacked: one symbol a byte, in its low two bits.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air/air_framer.h"
#include "air/air_softmodem.h"
#include "air/air_syms.h"
#include "ysf/ysf.h"
#include "ysf/ysf_vw.h"

static void die(const char *msg, const char *arg)
{
	fprintf(stderr, "ysftool: %s%s%s\n", msg, arg ? " " : "", arg ? arg : "");
	exit(2);
}

static uint8_t *read_syms(const char *path, int unpacked, size_t *nsyms)
{
	FILE *f = fopen(path, "rb");
	uint8_t *raw = NULL, *s;
	size_t cap = 0, n = 0, r;

	if (!f)
		die("can't open", path);
	do {
		if (n == cap) {
			cap = cap ? 2 * cap : 1 << 16;
			raw = realloc(raw, cap);
			if (!raw)
				die("out of memory", NULL);
		}
		r = fread(raw + n, 1, cap - n, f);
		n += r;
	} while (r);
	fclose(f);
	if (unpacked) {
		for (size_t i = 0; i < n; i++)
			raw[i] &= 3;
		*nsyms = n;
		return raw;
	}
	s = malloc(4 * n + 1);
	if (!s)
		die("out of memory", NULL);
	for (size_t i = 0; i < 4 * n; i++)
		s[i] = (uint8_t)((raw[i / 4] >> (6 - 2 * (i & 3))) & 3);
	free(raw);
	*nsyms = 4 * n;
	return s;
}

static ysf_call_rx_t g_call;
static air_framer_t g_fr;
static uint32_t g_voice_out, g_vw_out, g_vw_errs;

static void call_json(const char *ev, const ysf_call_t *c)
{
	printf("{\"ev\":\"%s\",\"src\":\"%s\",\"dst\":\"%s\",\"src_id\":\"%s\",\"dgid\":%u,\"dt\":%u,\"mr\":%u,"
	       "\"late\":%s", ev, c->src, c->dst, c->src_id, c->dgid, c->dt, c->mr, c->late ? "true" : "false");
	if (c->pos)
		printf(",\"lat\":%.6f,\"lon\":%.6f", c->lat / 1e7, c->lon / 1e7);	// the caller's position (ysf.md 4.5)
	printf("}\n");
}

static void on_start(const ysf_call_t *c, void *ctx) { (void)ctx; call_json("call_start", c); }
static void on_update(const ysf_call_t *c, void *ctx) { (void)ctx; call_json("call_update", c); }
static void on_voice(const uint8_t v[YSF_VOICE_BYTES], void *ctx)
{
	(void)v;
	(void)ctx;
	g_voice_out++;
}
static void on_end(void *ctx) { (void)ctx; printf("{\"ev\":\"call_end\"}\n"); }
static void on_vw(const uint8_t imbe[YSF_VW_BYTES], uint8_t errs, void *ctx)
{
	(void)imbe;
	(void)ctx;
	g_vw_out++;
	g_vw_errs += errs;
}

static const ysf_call_sink_t sink = { .start = on_start, .update = on_update, .voice = on_voice, .end = on_end,
				       .vw = on_vw };

// --fich: each frame's FICH, then the frame on to the call layer as it was
static int g_fich;
static void (*g_frame)(const ysf_rx_frame_t *f, void *ctx);
static const int16_t *g_x;		// disc: the samples, for the deviation over a frame
static size_t g_nx;
static double g_rate, g_cpk;

// The outer level in Hz from the samples of one frame: their spread about their mean (the carrier's offset), over the
// spread of RRC 0.2 shaped random symbols of outer level 1 (DEV_SPREAD, measured with mod). 0 without a scale
#define DEV_SPREAD	0.755
static double frame_dev(uint32_t t_us)
{
	size_t a = (size_t)(t_us * 1e-6 * g_rate), n = (size_t)(g_rate * YSF_FRAME_SYMS / 4800.0), k;
	double sum = 0, sq = 0;

	if (g_x == NULL || g_cpk <= 0 || a + n > g_nx)
		return 0;
	for (k = 0; k < n; k++) {
		sum += g_x[a + k];
		sq += (double)g_x[a + k] * g_x[a + k];
	}
	sum /= n;
	return sqrt(sq / n - sum * sum) / g_cpk * 1000.0 / DEV_SPREAD;
}

static void fich_tap(const ysf_rx_frame_t *f, void *ctx)
{
	const ysf_fich_t *h = &f->fich;
	double dev = frame_dev(f->t_us);

	if (f->fich_errs < 0)
		printf("{\"ev\":\"fich\",\"t_ms\":%.1f,\"fich_errs\":-1}\n", f->t_us / 1000.0);
	else
		printf("{\"ev\":\"fich\",\"t_ms\":%.1f,\"fich_errs\":%d,\"fi\":%u,\"cs\":%u,\"cm\":%u,\"bn\":%u,"
		       "\"bt\":%u,\"fn\":%u,\"ft\":%u,\"dev\":%u,\"mr\":%u,\"voip\":%u,\"dt\":%u,\"sql\":%u,"
		       "\"dgid\":%u%s", f->t_us / 1000.0, f->fich_errs, h->fi, h->cs, h->cm, h->bn, h->bt, h->fn, h->ft,
		       h->dev, h->mr, h->voip, h->dt, h->sql, h->dgid, dev > 0 ? "" : "}\n");
	if (f->fich_errs >= 0 && dev > 0)
		printf(",\"dev_hz\":%.0f}\n", dev);
	g_frame(f, ctx);
}

static uint8_t g_frame_hard[YSF_FRAME_BYTES];
static int8_t g_frame_soft[YSF_FRAME_SYMS];

static void rx_setup(const air_mode_t *mode)
{
	ysf_call_rx_init(&g_call, &sink, NULL);
	if (g_fich) {
		g_frame = g_call.rx.frame;
		g_call.rx.frame = fich_tap;
	}
	air_framer_init(&g_fr, mode, &g_call.rx, g_frame_hard, g_frame_soft, YSF_FRAME_SYMS);
}

// The end of the input is the end of the signal
static void rx_end(void)
{
	uint8_t z = 0;
	air_chunk_t c;

	memset(&c, 0, sizeof c);
	c.nsyms = 1;
	c.sync_at = -1;
	c.flags = AIR_CHUNK_GAP | AIR_CHUNK_NO_SIGNAL;
	c.hard = &z;
	air_framer_rx(&g_fr, &c);
}

static void rx_stats(size_t n)
{
	const ysf_call_stats_t *st = &g_call.stats;

	printf("{\"ev\":\"stats\",\"syms\":%zu,\"framer\":{\"syncs\":%u,\"frames\":%u},\"call\":{\"calls\":%u,"
	       "\"frames\":%u,\"fich_fail\":%u,\"csd_fail\":%u,\"dch_fail\":%u,\"voice\":%u,\"fec_bits\":%u,"
	       "\"vch_fixed\":%u,\"data_frames\":%u},\"voice_out\":%u,\"vw_out\":%u,\"vw_errs\":%u}\n", n,
	       g_fr.stats.syncs, g_fr.stats.frames, st->calls, st->frames, st->fich_fail, st->csd_fail, st->dch_fail,
	       st->voice, st->fec_bits, st->vch_fixed, st->data_frames, g_voice_out, g_vw_out, g_vw_errs);
}

static int cmd_decode(const char *in, int unpacked)
{
	uint8_t hard[AIR_CHUNK_SYMS_MAX / 4];
	size_t n;
	uint8_t *s = read_syms(in, unpacked, &n);
	air_chunk_t c;

	rx_setup(&ysf_air_mode);
	for (size_t at = 0; at < n; at += AIR_CHUNK_SYMS_MAX) {
		uint16_t k = (uint16_t)(n - at < AIR_CHUNK_SYMS_MAX ? n - at : AIR_CHUNK_SYMS_MAX);

		memset(&c, 0, sizeof c);
		for (uint16_t i = 0; i < k; i++)
			air_sym_put(hard, i, s[at + i]);
		c.t_us = (uint32_t)(((uint64_t)at * 1000000u) / ysf_air_mode.profile.sym_rate);
		c.nsyms = k;
		c.sync_at = -1;
		c.flags = at ? 0 : AIR_CHUNK_GAP;
		c.hard = hard;
		air_framer_rx(&g_fr, &c);
	}
	rx_end();
	rx_stats(n);
	free(s);
	return 0;
}

// ── disc: discriminator samples through the soft modem (as nxdntool's and p25tool's), then as decode ──
static air_softmodem_t g_m;
static uint32_t g_sm_syncs, g_sm_syms;

static void sm_out(const air_chunk_t *c, void *ctx)
{
	(void)ctx;
	g_sm_syms += c->nsyms;
	if (c->sync_at >= 0)
		g_sm_syncs++;
	air_framer_rx(&g_fr, c);
}

static int cmd_disc(const char *in, long rate, double full, int narrow, int inv)
{
	FILE *f = fopen(in, "rb");
	const air_mode_t *mode = narrow ? &ysf_air_mode_narrow : &ysf_air_mode;
	int16_t *x;
	long len;
	size_t n;

	if (!f)
		die("can't open", in);
	fseek(f, 0, SEEK_END);
	len = ftell(f);
	fseek(f, 0, SEEK_SET);
	n = (size_t)(len > 0 ? len : 0) / 2;
	x = malloc((n + 1) * sizeof *x);
	if (!x)
		die("out of memory", NULL);
	for (size_t i = 0; i < n; i++) {
		int lo = fgetc(f), hi = fgetc(f);
		int32_t v = (int16_t)(lo | hi << 8);

		x[i] = (int16_t)(inv ? (v == -32768 ? 32767 : -v) : v);
	}
	fclose(f);
	g_cpk = full > 0 ? 32768.0 / (full / 1000.0) : 0;
	if (g_cpk > 65535)
		die("the scale is past what the soft modem takes (counts per kHz under 65536)", NULL);
	g_x = x;
	g_nx = n;
	g_rate = (double)rate;
	rx_setup(mode);
	if (!air_softmodem_rx_open(&g_m, &mode->profile, (uint32_t)rate, (uint16_t)lround(g_cpk), 0, sm_out, NULL))
		die("the soft modem does not take this rate (8 kHz up to 10 samples a symbol)", NULL);
	for (size_t at = 0; at < n; at += 256) {
		uint16_t k = (uint16_t)(n - at < 256 ? n - at : 256);

		air_softmodem_rx(&g_m, x + at, k, (uint32_t)(((uint64_t)at * 1000000u) / (uint64_t)rate));
	}
	rx_end();
	printf("{\"ev\":\"input\",\"samples\":%zu,\"rate\":%ld,\"seconds\":%.3f,\"full_hz\":%.0f,\"profile\":\"%s\","
	       "\"softmodem_syncs\":%u}\n", n, rate, (double)n / rate, full, narrow ? "narrow" : "wide", g_sm_syncs);
	rx_stats(g_sm_syms);
	free(x);
	return 0;
}

static int cmd_gen(const char *out, const char *call, int dgid, int frames, uint8_t dt, bool narrow)
{
	static ysf_call_tx_t tx;
	ysf_tx_id_t id = { .radio_id = "K7Q2Z", .dgid = (uint8_t)dgid, .mr = YSF_MR_DIRECT };
	uint8_t v[YSF_VW_BYTES], silence[YSF_VW_BYTES] = { 0 }, byte = 0;	// the larger of AMBE's and IMBE's
	uint16_t first;
	size_t total = 0;
	int made = 0;
	FILE *f = fopen(out, "wb");

	if (!f)
		die("can't write", out);
	snprintf(id.callsign, sizeof id.callsign, "%s", call);
	ysf_call_tx_begin(&tx, &id, dt, narrow);
	while (!ysf_call_tx_done(&tx) && total < 4000000u) {
		uint16_t n = ysf_call_tx_ready(&tx, &first);

		if (!n) {
			if (made < frames) {
				for (unsigned i = 0; i < sizeof v; i++)
					v[i] = (uint8_t)(made * 37 + i * 11);
				if (!ysf_call_tx_voice(&tx, v))
					die("voice frame refused", NULL);
				made++;
			} else {
				ysf_call_tx_end(&tx, silence);
			}
			continue;
		}
		for (uint16_t i = 0; i < n; i++, total++) {
			byte = (uint8_t)(byte << 2 | air_sym_get(ysf_call_tx_syms(&tx), (uint16_t)(first + i)));
			if ((total & 3) == 3)
				fputc(byte, f);
		}
		ysf_call_tx_sent(&tx, n);
	}
	while (total & 3) {
		byte = (uint8_t)(byte << 2);
		if ((++total & 3) == 0)
			fputc(byte, f);
	}
	fclose(f);
	printf("{\"ev\":\"gen\",\"syms\":%zu,\"voice\":%d,\"dt\":%u,\"narrow\":%s}\n", total, made, dt,
	       narrow ? "true" : "false");
	return 0;
}

// ── mod: an RRC 0.2 4-level FSK transmitter (ysf.md 2) and an FM discriminator, modeled at 240 kHz (as p25tool's C4FM
// one): a carrier before and after, discriminator noise without one, a low-pass at the tap ──
#define FS	240000
#define SPAN	8

static uint64_t rng_s = 0x9E3779B97F4A7C15ull;
static double gauss(void)
{
	double u[2];

	for (int i = 0; i < 2; i++) {
		rng_s ^= rng_s << 13;
		rng_s ^= rng_s >> 7;
		rng_s ^= rng_s << 17;
		u[i] = ((rng_s >> 11) + 0.5) / 9007199254740992.0;
	}
	return sqrt(-2 * log(u[0])) * cos(2 * M_PI * u[1]);
}

// Root raised cosine, roll-off 0.2, osr samples a symbol, DC gain osr (a symbol's level held for one symbol)
static void rrc_pulse(double *h, int osr)
{
	double a = 0.2, sum = 0;

	for (int i = 0; i <= 2 * SPAN * osr; i++) {
		double t = (double)(i - SPAN * osr) / osr, v;

		if (fabs(t) < 1e-9)
			v = 1 - a + 4 * a / M_PI;
		else if (fabs(fabs(4 * a * t) - 1) < 1e-9)
			v = a / sqrt(2) * ((1 + 2 / M_PI) * sin(M_PI / (4 * a)) + (1 - 2 / M_PI) * cos(M_PI / (4 * a)));
		else
			v = (sin(M_PI * t * (1 - a)) + 4 * a * t * cos(M_PI * t * (1 + a))) / (M_PI * t * (1 - 16 * a * a * t * t));
		h[i] = v;
		sum += v;
	}
	for (int i = 0; i <= 2 * SPAN * osr; i++)
		h[i] *= osr / sum;
}

static int cmd_mod(const char *in, const char *out, long rate, double full, double dev, double noise)
{
	size_t n, lead = FS / 5, wn, dec;
	uint8_t *s = read_syms(in, 0, &n);
	int osr = FS / 4800;
	double *w, h[2 * SPAN * (FS / 4800) + 1], lpf[241], lsum = 0, hi;
	FILE *f;

	if (rate < 8000 || FS % rate)
		die("the rate must divide 240000 (8000, 12000, 16000, 24000, 48000 ...)", NULL);
	dec = (size_t)(FS / rate);
	hi = rate * 0.45 < 6000 ? rate * 0.45 : 6000;
	wn = 2 * lead + n * (size_t)osr + 2 * 120;
	w = calloc(wn, sizeof *w);
	if (!w)
		die("out of memory", NULL);
	rrc_pulse(h, osr);
	for (size_t k = 0; k < n; k++) {
		long at = (long)lead + 120 + (long)k * osr - SPAN * osr;
		double lv = air_sym_level(s[k]) * dev / 3.0;

		for (int i = 0; i <= 2 * SPAN * osr; i++)
			if (at + i >= 0 && at + i < (long)wn)
				w[at + i] += lv * h[i];
	}
	for (int i = -120; i <= 120; i++) {
		double xx = 2 * M_PI * hi / FS * i, win = 0.54 + 0.46 * cos(M_PI * i / 120);

		lpf[i + 120] = (i ? sin(xx) / xx : 1) * win;
		lsum += lpf[i + 120];
	}
	f = fopen(out, "wb");
	if (!f)
		die("can't write", out);
	for (size_t j = 120; j + 120 < wn; j += dec) {
		double v = 0;
		int carrier = j >= lead / 2 && j < wn - lead / 2;

		for (int i = -120; i <= 120; i++)
			v += w[j + (size_t)i] * lpf[i + 120];
		v = v / lsum + (carrier ? noise * gauss() : 2.5 * dev * gauss());
		v = v / full * 32768;
		v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
		int16_t q = (int16_t)lround(v);

		fputc(q & 0xFF, f);
		fputc((q >> 8) & 0xFF, f);
	}
	fclose(f);
	printf("{\"ev\":\"mod\",\"syms\":%zu,\"rate\":%ld,\"full_hz\":%.0f,\"dev_hz\":%.0f,\"noise_hz\":%.0f}\n", n, rate,
	       full, dev, noise);
	free(w);
	free(s);
	return 0;
}

static int has(int argc, char **argv, const char *opt)
{
	for (int i = 2; i < argc; i++)
		if (!strcmp(argv[i], opt))
			return 1;
	return 0;
}

int main(int argc, char **argv)
{
	g_fich = has(argc, argv, "--fich");
	if (argc >= 6 && !strcmp(argv[1], "gen")) {
		const char *m = argc > 6 ? argv[6] : "dn";
		uint8_t dt = !strcmp(m, "vw") ? YSF_DT_VW : !strcmp(m, "vd1") ? YSF_DT_VD1 : YSF_DT_VD2;

		if (strcmp(m, "dn") && dt == YSF_DT_VD2)
			die("voice mode dn, vd1 or vw, not", m);
		return cmd_gen(argv[2], argv[3], atoi(argv[4]), atoi(argv[5]), dt, argc > 7 && !strcmp(argv[7], "narrow"));
	}
	if (argc >= 6 && !strcmp(argv[1], "disc"))
		return cmd_disc(argv[2], atol(argv[3]), atof(argv[4]), atoi(argv[5]), has(argc, argv, "--invert"));
	if (argc >= 7 && !strcmp(argv[1], "mod"))
		return cmd_mod(argv[2], argv[3], atol(argv[4]), atof(argv[5]), atof(argv[6]), argc > 7 ? atof(argv[7]) : 0);
	if (argc < 3 || strcmp(argv[1], "decode") != 0) {
		fprintf(stderr, "usage: ysftool decode IN [--unpacked] [--fich] | disc IN RATE FULL NARROW [--invert] [--fich] | "
			"gen OUT CALL DGID FRAMES [dn|vd1|vw] [narrow] | mod IN OUT RATE FULL DEV [NOISE]  (tools/bench/ysftool.py)\n");
		return 2;
	}
	return cmd_decode(argv[2], has(argc, argv, "--unpacked"));
}
