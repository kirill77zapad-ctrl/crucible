// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

#include <assert.h>
#include <stdio.h>
#include "platform.h"
#include "dm32.h"
#include "hal_dtmf.h"

static uint32_t irq_save(void) { return 0; }
static void irq_restore(uint32_t flags) { (void)flags; }
static uint32_t dac;
#define hrc_irq_save irq_save
#define hrc_irq_restore irq_restore
#undef DAC_DATA_B
#define DAC_DATA_B dac
#include "../radio_dm32.c"

static bool mic_path;
static uint16_t tone_low, tone_high;
static unsigned route_writes;
static uint8_t codec_memory[C7_CODEC + 256];

static bool mic_is_muted(void)
{
	return (hrc7000_codec_rd(&modem, C7_CODEC_CR_ADC) & 0x80u) != 0;
}

void hrc_pin_write(uint8_t pin, bool level)
{
	if (pin == PIN_MIC_PATH) {
		mic_path = level;
		route_writes++;
	}
}

void hrc7000_tx_pair(hrc7000_t *dev, uint16_t low, uint16_t high, uint8_t deviation)
{
	if (!BOARD_PATH_PIN_BY_MODE && (low != 0u || tone_low != 0u)) {
		assert(mic_is_muted() && !mic_path);
	}
	assert(low == 0u || deviation == 0xFFu);
	tone_low = low;
	tone_high = high;
}

bool hrc7000_tx_dtmf(hrc7000_t *dev, char digit, uint8_t deviation)
{
	uint16_t low = 0, high = 0;
	if (digit != 0 && !dtmf_pair(digit, &low, &high)) {
		return false;
	}
	hrc7000_tx_pair(dev, low, high, deviation);
	return true;
}

uint8_t hrc7000_dtmf_dev(uint32_t hz, bool wide) { return 0xFFu; }
void hrc7000_fm_idle(hrc7000_t *dev) { hrc7000_tx_pair(dev, 0, 0, 0); }

void hrc7000_codec_mute(hrc7000_t *dev, bool mic, bool lineout)
{
	uint8_t adc = hrc7000_codec_rd(dev, C7_CODEC_CR_ADC) & 0x7Fu;
	uint8_t dac_ctrl = hrc7000_codec_rd(dev, C7_CODEC_CR_DAC) & 0x7Fu;
	hrc7000_codec_wr(dev, C7_CODEC_CR_ADC, adc | (mic ? 0x80u : 0u));
	hrc7000_codec_wr(dev, C7_CODEC_CR_DAC, dac_ctrl | (lineout ? 0x80u : 0u));
}

static void stop_afsk(void) { (void)afsk_tx_route(false); }
const hal_afsk_t hrc_afsk = { .tx_stop = stop_afsk };
const board_t board = { 0 };

void hrc_rfburst_disarm(void) {}
bool hrc_rfburst_armed(void) { return false; }
void hal_delay_us(uint32_t us) {}
uint8_t bf_cal_tx_center(void) { return 128; }
void hrc_audio_pcm_ring(hrc7000_t *dev, bool on) {}
void hrc7000_audio_bits(hrc7000_t *dev, uint32_t set, uint32_t clear) {}
void hrc7000_tx_tone_side(hrc7000_t *dev, bool on) {}
void hrc7000_fm_rx(hrc7000_t *dev, bool wide) {}
void fd6818_tx_audio(fd6818_t *dev, bool on) {}
void fd6818_set_freq(fd6818_t *dev, uint32_t hz) {}
void fd6818_set_bandwidth(fd6818_t *dev, uint16_t bw) {}
void fd6818_set_state(fd6818_t *dev, uint16_t state) {}
void fd6818_set_rx_tone(fd6818_t *dev, fd6818_tone_t type, uint16_t value) {}
void fd6818_set_am(fd6818_t *dev, bool on) { dev->am = on; }
void fd6818_af_mute(fd6818_t *dev, bool mute) {}
bool fd6818_receiving_at(const fd6818_t *dev, uint32_t hz) { return false; }

static void start_fm(bool adc_muted)
{
	mode = RADIO_MODE_FM;
	transmitting = true;
	have_rx = false;
	mic_path = !BOARD_PATH_PIN_BY_MODE;
	route_writes = 0;
	modem.buf = codec_memory;
	hrc7000_codec_wr(&modem, C7_CODEC_CR_ADC, adc_muted ? 0xA0u : 0x20u);
	hrc7000_codec_wr(&modem, C7_CODEC_CR_DAC, 0xC0u);
}

static void test_digit(void)
{
	start_fm(false);
	assert(!tx_dtmf('E') && route_writes == 0 && tone_low == 0);
	for (const char *digit = "123A456B789C*0#D"; *digit != '\0'; digit++) {
		uint16_t low, high;
		assert(dtmf_pair(*digit, &low, &high));
		assert(tx_dtmf(*digit) && tone_low == low && tone_high == high);
		assert(!tx_dtmf('E') && tone_low == low && tone_high == high);
		assert(tx_dtmf(0) && tone_low == 0 && !mic_is_muted());
		assert(mic_path == !BOARD_PATH_PIN_BY_MODE);
		assert(hrc7000_codec_rd(&modem, C7_CODEC_CR_DAC) == 0xC0u);
	}
	assert(route_writes == (BOARD_PATH_PIN_BY_MODE ? 0u : 32u));

	start_fm(true);
	assert(tx_dtmf('9'));
	assert(tx_dtmf('9') && route_writes == (BOARD_PATH_PIN_BY_MODE ? 0u : 1u));
	tx_end(false);
	assert(tone_low == 0 && !transmitting && mic_is_muted());
	assert(mic_path == !BOARD_PATH_PIN_BY_MODE && !tx_dtmf('9'));
	assert(hrc7000_codec_rd(&modem, C7_CODEC_CR_DAC) == 0xC0u);
}

static void test_afsk_handoff(void)
{
	start_fm(false);
	assert(afsk_tx_route(true) && mic_is_muted());
	assert(afsk_tx_route(false) && !mic_is_muted());
	assert(hrc7000_codec_rd(&modem, C7_CODEC_CR_DAC) == 0x40u);
	assert(route_writes == (BOARD_PATH_PIN_BY_MODE ? 0u : 2u));
	if (BOARD_PATH_PIN_BY_MODE) {
		return;
	}

	assert(afsk_tx_route(true) && tx_dtmf('1'));
	assert(afsk_tx_route(false) && mic_is_muted() && !mic_path);
	assert(tx_dtmf(0) && !mic_is_muted() && mic_path);

	assert(tx_dtmf('2') && afsk_tx_route(true));
	assert(tx_dtmf(0) && mic_is_muted() && !mic_path);
	assert(afsk_tx_route(false) && !mic_is_muted() && mic_path);

	assert(tx_dtmf('3') && afsk_tx_route(true));
	tx_end(false);
	assert(!afsk_tx && tone_low == 0 && !mic_is_muted() && mic_path);
}

int main(void)
{
	test_digit();
	test_afsk_handoff();
	puts("fmSignalRouteTest: passed");
	return 0;
}
