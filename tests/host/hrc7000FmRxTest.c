// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Copyright (c) 2026 lyra XE1POC (changes)
// The HR_C7000 FM receive capture for APRS (platform/hrc7000/fm_rx_audio.c) on host doubles of the RTOS heap, the DMR
// glue's system interrupt hook, the modem and the board's listen hook. The listen hook switches the board's speaker
// route (on one board it turns the amplifier off under an open squelch while the source changes), so a start that
// fails, retried each second while APRS listens, must not touch it: the capture starts first and the hook follows it,
// and a stop releases the capture before the hook. The ring then takes what the modem's halves hold, in order
// (the failed-start order is from lyra XE1POC's fork, CREDITS.md)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "modem/hrc7000/hrc7000.h"

// Stand-ins for what fm_rx_audio.c takes from the platform, the DMR glue and the RTOS (their real headers need the
// C-SKY target): the guards keep the real ones out
#define PLATFORM_HRC7000_H
#define HRC_DMR_GLUE_H
#define HRC_RAMFUNC
static inline uint32_t hrc_irq_save(void) { return 0; }
static inline void hrc_irq_restore(uint32_t s) { (void)s; }
static inline void hrc_barrier(void) {}
static bool hook_refuses, heap_empty, irq_on;
static void (*hook)(void);
static int allocs, frees;
bool hrc_dmr_fm_rx_hook(void (*fn)(void));
void *pvPortMalloc(size_t n);
void vPortFree(void *p);

#include "../../platform/hrc7000/fm_rx_audio.c"

static unsigned checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
	printf(__VA_ARGS__); putchar('\n'); } } while (0)

// The DMR glue refuses the hook while an air session holds the copy interrupt (dmr_glue.c)
bool hrc_dmr_fm_rx_hook(void (*fn)(void))
{
	if (fn != NULL && hook_refuses) {
		return false;
	}
	hook = fn;
	return true;
}

void *pvPortMalloc(size_t n)
{
	if (heap_empty) {
		return NULL;
	}
	allocs++;
	return malloc(n);
}

void vPortFree(void *p)
{
	frees++;
	free(p);
}

static uint32_t regs[0x1000 / 4];
static uint8_t buf[0x4000];
static hrc7000_t modem_dev;

void hrc7000_fm_rx_audio_irq(hrc7000_t *d, bool on) { (void)d; irq_on = on; }
void hrc7000_audio_bits(hrc7000_t *d, uint32_t set, uint32_t clear) { (void)d; (void)set; (void)clear; }
void hrc7000_fm_rx(hrc7000_t *d, bool wide) { (void)d; (void)wide; }

// The board's listen hook: each change counted, and whether the capture was running when it came
static int listen_changes;
static bool listen_on, capture_at_on, capture_at_off;
static void board_listen(bool on)
{
	listen_changes++;
	listen_on = on;
	if (on) {
		capture_at_on = irq_on && hook != NULL;
	} else {
		capture_at_off = irq_on || hook != NULL;
	}
}

// One half of FM audio in the modem's RX RAM (big-endian samples from base), handed over as its interrupt does
static void modem_half(unsigned half, int16_t base)
{
	for (unsigned i = 0; i < HRC7000_FM_RX_SAMPLES; i++) {
		uint16_t v = (uint16_t)(base + (int16_t)i);
		uint8_t *p = &buf[C7_FM_RX_AUDIO + half * HRC7000_FM_RX_SAMPLES * 2u + 2u * i];
		p[0] = (uint8_t)(v >> 8);
		p[1] = (uint8_t)v;
	}
	regs[C7_FM_ADDR_SW / 4u] = half + 1u;
	hook();
}

static void test_failed_starts_leave_the_route(void)
{
	// Refused by the DMR glue, then no heap: false each time, the speaker route never switched, nothing held
	hook_refuses = true;
	for (int i = 0; i < 3; i++) {
		CHECK(!hrc_fm_rx_afsk_start(), "a refused start reported success");
	}
	hook_refuses = false;
	heap_empty = true;
	CHECK(!hrc_fm_rx_afsk_start(), "a start without the ring reported success");
	heap_empty = false;
	CHECK(listen_changes == 0, "a failed start switched the speaker route %d times", listen_changes);
	CHECK(!irq_on && hook == NULL && allocs == frees, "a failed start left irq %d hook %d ring %d", irq_on,
	      hook != NULL, allocs - frees);
}

static void test_start_read_stop(void)
{
	int16_t out[HRC7000_FM_RX_SAMPLES * 3];
	uint32_t taken, lost;

	CHECK(hrc_fm_rx_afsk_start(), "the start failed");
	CHECK(listen_changes == 1 && listen_on && capture_at_on, "listen %d on %d, capture running then %d",
	      listen_changes, listen_on, capture_at_on);
	CHECK(!hrc_fm_rx_afsk_start() && listen_changes == 1, "a second start was taken (listen %d)", listen_changes);
	// The modem fills both halves in turn; the ring gives them back in order
	modem_half(0, 100);
	modem_half(1, 1000);
	uint16_t n = hrc_fm_rx_read(out, sizeof out / sizeof out[0]);
	CHECK(n == 2u * HRC7000_FM_RX_SAMPLES && out[0] == 100 && out[HRC7000_FM_RX_SAMPLES - 1] == 100 + 255 &&
	      out[HRC7000_FM_RX_SAMPLES] == 1000, "read %u: %d %d %d", (unsigned)n, out[0],
	      out[HRC7000_FM_RX_SAMPLES - 1], out[HRC7000_FM_RX_SAMPLES]);
	CHECK(hrc_fm_rx_read(out, 8) == 0, "samples left after the ring was read out");
	hrc_fm_rx_stats(&taken, &lost);
	CHECK(taken == 2 && lost == 0, "halves %u dropped %u", (unsigned)taken, (unsigned)lost);
	hrc_fm_rx_afsk_stop();
	CHECK(listen_changes == 2 && !listen_on && !capture_at_off, "stop: listen %d on %d, capture still running %d",
	      listen_changes, listen_on, capture_at_off);
	CHECK(!irq_on && hook == NULL && allocs == frees, "stop left irq %d hook %d ring %d", irq_on, hook != NULL,
	      allocs - frees);
	// Started again after a stop, as APRS does on its next retry
	CHECK(hrc_fm_rx_afsk_start() && listen_changes == 3 && listen_on, "a start after a stop failed");
	hrc_fm_rx_afsk_stop();
}

int main(void)
{
	memset(regs, 0, sizeof regs);
	modem_dev.regs = regs;
	modem_dev.buf = buf;
	hrc_fm_rx_attach(&modem_dev);
	hrc_fm_rx_listen_hook(board_listen);
	test_failed_starts_leave_the_route();
	test_start_read_stop();
	printf("hrc7000FmRxTest: %u checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
