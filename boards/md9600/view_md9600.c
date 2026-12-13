// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// MD-9600 debug link view keys (the `board` section, docs/spec/debuglink.md 3.7; key list in
// docs/spec/hardware-md9600.md 19.6): what a first power-up and a HIL test need to see without a screen. The board
// revision and where it came from, the clock that started, the flash, the calibration and option blocks, the key
// matrix, the ADC scan and the levels the radio code drives on the supply and transmitter switches.
#include "config.h"
#if CONFIG_DEBUGLINK	// the whole file
#include "md9600.h"
#if MD9600_TX_SUBTONE
#include "subtone_chip_md9600.h"
#endif
#include "spi_flash/spi_flash.h"
#include "pins.h"
#include "debuglink/dl_fmt.h"

static const char *const sources[] = { "none", "stored", "probe", "default", "detected" };
static const char *const if_chips[] = { "unknown", "yes", "no" };
static const char *const adc_names[MD9600_ADC_COUNT] = { "noise_u", "noise_v", "rssi_u", "rssi_v", "mic", "supply",
							 "mic_row", "mic_col" };

static const char *rev_name(md9600_rev_t r)
{
	const md9600_rev_desc_t *d = md9600_rev_desc(r);
	return d != NULL ? d->name : "none";
}

// The clock the start-up code ended on: the PLL from the crystal, from an external clock (bypass), or no PLL (HSI)
static const char *clock_name(void)
{
	if ((RCC->CFGR & RCC_CFGR_SWS) != RCC_CFGR_SWS_PLL) {
		return "hsi";
	}
	if ((RCC->PLLCFGR & RCC_PLLCFGR_PLLSRC) == 0) {
		return "hsi_pll";
	}
	return (RCC->CR & RCC_CR_HSEBYP) ? "bypass" : "crystal";
}

static uint8_t latch(GPIO_TypeDef *port, uint16_t pin)
{
	return (port->ODR & pin) ? 1u : 0u;
}

#define LATCH(p)	latch(PIN_PORT(p), PIN_MASK(p))

// The HR_C6000, the speaker routing and the hand-mic keypad (c6000_md9600.c, input_md9600.c). The GPS receiver is in
// the generic pos.gps_* keys (board_t.gps)
static bool audio_line(uint8_t i, char *buf, uint8_t len)
{
	md9600_c6000_diag_t c;
	md9600_c6000_diag(&c);
	switch (i) {
	case 0:		// the chip answered after its set-up, and its 4:0x10
		dl_fmt(buf, len, "c6000=%u r10=0x%02x", c.up ? 1u : 0u, c.r10);
		return true;
	case 1:
		dl_fmt(buf, len, "c6000.dmr=%u", c.dmr ? 1u : 0u);
		return true;
	case 2:
		dl_fmt(buf, len, "c6000.errors=%u", (unsigned)c.errors);
		return true;
	case 3:		// DMR bursts the RF switch would not key (0 unless something asked to transmit)
		dl_fmt(buf, len, "c6000.tx_refused=%u", (unsigned)c.tx_refused);
		return true;
	case 4:		// bit 0 amplifier on, bit 1 FM audio through, bit 2 codec line out, bit 3 held warm, bit 4 (16) transmitting
		dl_fmt(buf, len, "speaker=%u", c.speaker);
		return true;
	case 5:		// the hand-mic key decoded on the last scan, 255 for none (the md9600.h key number)
		dl_fmt(buf, len, "mic_key=%u", md9600_mic_key());
		return true;
#if CONFIG_SUBTONE
	case 6: {	// the sub-audio detector: samples fed, rate, input level, tone kind, match, ADC fault
		md9600_subtone_stats_t s;
		md9600_subtone_stats(&s);
		dl_fmt(buf, len, "subtone=%u/%u rms=%u mean=%u kind=%u match=%u fault=%u", (unsigned)s.samples,
		       (unsigned)s.fs_hz, (unsigned)s.rms, (unsigned)s.mean, (unsigned)s.kind, s.match ? 1u : 0u, s.fault ? 1u : 0u);
		return true;
	}
#endif
#if MD9600_TX_SUBTONE
	case 7: {	// the sub-audio's generator: the debug link's choice (op 47) and the last FM transmission's plan
		static const char *const paths[] = { "off", "chip", "pwm" };
		md9600_tone_override_t o;
		md9600_tone_plan_t p;
		md9600_c6000_tone_diag(&o, &p);
		dl_fmt(buf, len, "tone.tx=%s src=%u level=%u flags=%u dev=%u tail_dev=%u inv=%u", paths[p.path],
		       o.source, o.level, o.flags, p.dev, p.tail_dev, p.invert ? 1u : 0u);
		return true;
	}
#endif
	default:
		return false;
	}
}

// The factory calibration's raw transmit bytes (hardware-md9600.md 11.2), so a radio's values can be read and set
// beside another radio's: the reference tune per band, the DMR and FM modulation rows (UHF's 9 points / VHF's 5, hex),
// the frequencies the factory stored for its points (kHz, 0 blank), and what the board last wrote to the HR_C6000
static const struct {
	const char *name;
	uint16_t uhf, vhf;
} cal_rows[] = {
	{ "dmr_i", 0x130, 0x139 }, { "dmr_q", 0x140, 0x149 }, { "fm_i", 0x170, 0x179 }, { "fm_q", 0x180, 0x189 },
};
#define CAL_ROWS	(sizeof cal_rows / sizeof cal_rows[0])
#define CAL_LINES	(1u + CAL_ROWS + 4u + 2u)

static void hex_bytes(char *out, uint16_t off, uint8_t n)
{
	static const char digits[] = "0123456789abcdef";
	for (uint8_t k = 0; k < n; k++) {
		uint8_t b = md9600_cal_byte((uint16_t)(off + k));
		*out++ = digits[b >> 4];
		*out++ = digits[b & 0x0Fu];
	}
	*out = '\0';
}

static bool cal_line(uint8_t i, char *buf, uint8_t len)
{
	if (i == 0) {
		dl_fmt(buf, len, "cal.ref=0x%02x/0x%02x", md9600_cal_byte(0x09), md9600_cal_byte(0x0C));
		return true;
	}
	i--;
	if (i < CAL_ROWS) {
		char u[2 * 9 + 1], v[2 * 5 + 1];
		hex_bytes(u, cal_rows[i].uhf, 9);
		hex_bytes(v, cal_rows[i].vhf, 5);
		dl_fmt(buf, len, "cal.%s=%s/%s", cal_rows[i].name, u, v);
		return true;
	}
	i = (uint8_t)(i - CAL_ROWS);
	if (i < 4u) {	// uhf_rx, uhf_tx, vhf_rx, vhf_tx
		bool uhf = i < 2u, tx = (i & 1u) != 0;
		uint8_t n = uhf ? 9u : 5u;
		uint8_t at = (uint8_t)dl_fmt(buf, len, "cal.%s_%s_khz=", uhf ? "uhf" : "vhf", tx ? "tx" : "rx");
		for (uint8_t k = 0; k < n && at < len; k++) {
			uint32_t hz = 0;
			(void)md9600_cal_point_freq(uhf, k, tx, &hz);
			at = (uint8_t)(at + dl_fmt(buf + at, (uint8_t)(len - at), k ? ",%u" : "%u", (unsigned)(hz / 1000u)));
		}
		return true;
	}
	md9600_c6000_diag_t c;
	md9600_c6000_diag(&c);
	if (i == 4u) {
		dl_fmt(buf, len, "c6000.ref=%d", (int)c.ref);
	} else {
		dl_fmt(buf, len, "c6000.mod=0x%02x/0x%02x", c.mod2, c.mod1);
	}
	return true;
}

bool md9600_view_line(uint8_t i, char *buf, uint8_t len)
{
	md9600_rev_state_t r = md9600_rev_state();
	md9600_radio_diag_t rd;
	md9600_band_edges_t e;
	bool edges = md9600_opt_band_edges(&e);

	md9600_radio_diag(&rd);
	switch (i) {
	case 0:
		dl_fmt(buf, len, "rev=%s", rev_name(r.rev));
		return true;
	case 1:
		dl_fmt(buf, len, "rev.source=%s", r.source < 5 ? sources[r.source] : "?");
		return true;
	case 2:
		dl_fmt(buf, len, "rev.usable=%u", r.usable ? 1u : 0u);
		return true;
	case 3:
		dl_fmt(buf, len, "rev.confirmed=%u", r.confirmed ? 1u : 0u);
		return true;
	case 4:		// the record as stored now (a change takes effect at the next start)
		dl_fmt(buf, len, "rev.stored=%s", rev_name(md9600_flash_rev_load()));
		return true;
	case 5:
		dl_fmt(buf, len, "probe=%s", rd.probe < 0 ? "off" : rev_name((md9600_rev_t)rd.probe));
		return true;
	case 6:
		dl_fmt(buf, len, "clock=%s", clock_name());
		return true;
	case 7:
		dl_fmt(buf, len, "sysclk_hz=%u", (unsigned)SystemCoreClock);
		return true;
	case 8:		// JEDEC memory type and capacity (0x4018: a 25Q128 class part), 0 = no answer
		dl_fmt(buf, len, "flash.id=0x%04x", stm32_spi_flash_device());
		return true;
	case 9:
		dl_fmt(buf, len, "flash.size=%u", (unsigned)stm32_spi_flash.size);
		return true;
	case 10:
		dl_fmt(buf, len, "flash.map=%u", stm32_spi_flash.map != NULL ? 1u : 0u);
		return true;
	case 11:
		dl_fmt(buf, len, "cal=%s", md9600_cal_source());
		return true;
	case 12:
		dl_fmt(buf, len, "opt=%s", md9600_opt_source());
		return true;
	case 13:
		dl_fmt(buf, len, "opt.backlight_switched=%u", md9600_opt_backlight_switched() ? 1u : 0u);
		return true;
	case 14:	// band edges, 0 when the option block has none
		dl_fmt(buf, len, "opt.vhf_hz=%u-%u", edges ? (unsigned)e.vhf_lo_hz : 0u, edges ? (unsigned)e.vhf_hi_hz : 0u);
		return true;
	case 15:
		dl_fmt(buf, len, "opt.uhf_hz=%u-%u", edges ? (unsigned)e.uhf_lo_hz : 0u, edges ? (unsigned)e.uhf_hi_hz : 0u);
		return true;
	case 16: {	// matrix rows K0-K3, columns K4-K6 in bits 0-2 of each nibble, 1 = pressed
		uint8_t rows[4];
		md9600_input_raw(rows);
		dl_fmt(buf, len, "keys=0x%x%x%x%x", rows[0] & 0xFu, rows[1] & 0xFu, rows[2] & 0xFu, rows[3] & 0xFu);
		return true;
	}
	case 17:
		dl_fmt(buf, len, "ptt=%u", PIN_READ(PIN_PTT) ? 0u : 1u);
		return true;
	case 18:	// the radio core's synthesizer state
		dl_fmt(buf, len, "lo_hz=%u", (unsigned)rd.lo_hz);
		return true;
	case 19:
		dl_fmt(buf, len, "retunes=%u", (unsigned)rd.retunes);
		return true;
	case 20:
		dl_fmt(buf, len, "refused=%u", (unsigned)rd.refused);
		return true;
	case 21:	// output levels: Power_Control and the receiver supplies
		dl_fmt(buf, len, "pin.power=%u", LATCH(PIN_POWER));
		return true;
	case 22:
		dl_fmt(buf, len, "pin.c5=%u%u", LATCH(PIN_C5_U), LATCH(PIN_C5_V));
		return true;
	case 23:
		dl_fmt(buf, len, "pin.r5=%u%u", LATCH(PIN_R5_U), LATCH(PIN_R5_V));
		return true;
	case 24:	// the transmitter: both T5 supplies and the PA loop, all 0 while transmit is refused
		dl_fmt(buf, len, "pin.tx=%u%u%u", LATCH(PIN_T5_U), LATCH(PIN_T5_V), LATCH(PIN_APC_EN));
		return true;
	case 25:	// the PA drive (APC DAC) of the last transmission
		dl_fmt(buf, len, "apc=%u", (unsigned)rd.apc);
		return true;
	case 26: {	// the PA rows in force (the factory's, labeled 5, 10, 25, 40 W, or a person's own values from power
			// tuning) at the receive frequency; 0 = unusable
		uint16_t pa[MD9600_FACTORY_PA_ROWS] = { 0 };
		for (uint8_t l = 0; l < MD9600_FACTORY_PA_ROWS; l++) {
			(void)md9600_cal_pa_row(rd.rx_hz, l, &pa[l]);
		}
		dl_fmt(buf, len, "cal.pa=%u/%u/%u/%u", (unsigned)pa[0], (unsigned)pa[1], (unsigned)pa[2], (unsigned)pa[3]);
		return true;
	}
	case 27:	// the start-up AK2365A read test: yes V1-V4, no V4A / V5, unknown no verdict
		dl_fmt(buf, len, "rev.ak2365=%s", r.if_chip < 3 ? if_chips[r.if_chip] : "?");
		return true;
	case 28: {	// power tuning per band, UHF/VHF: factory, own (a person's values in force) or ignored (stored but
			// failing the check at start-up: the factory rows apply)
		const char *st[2];
		for (uint8_t b = 0; b < 2u; b++) {
#if CONFIG_PA_TUNE
			st[b] = md9600_pa_tune.ignored(b) ? "ignored" : md9600_pa_tune_own(b) != NULL ? "own" : "factory";
#else
			st[b] = "factory";
#endif
		}
		dl_fmt(buf, len, "patune=%s/%s", st[MD9600_UHF], st[MD9600_VHF]);
		return true;
	}
	case 29: {	// the calibration grid per band, first-last in Hz (the record's, else the standard one)
		uint32_t uf, ul, vf, vl;
		md9600_cal_grid(false, &uf, &ul);
		md9600_cal_grid(true, &vf, &vl);
		dl_fmt(buf, len, "cal.grid=%u-%u,%u-%u", (unsigned)vf, (unsigned)vl, (unsigned)uf, (unsigned)ul);
		return true;
	}
	default:
		break;
	}
	uint8_t a = (uint8_t)(i - 30u);
	if (a < MD9600_ADC_COUNT) {
		dl_fmt(buf, len, "adc.%s=%u", adc_names[a], md9600_adc_raw(a));
		return true;
	}
	uint8_t b = (uint8_t)(a - MD9600_ADC_COUNT);
	if (b < CAL_LINES) {
		return cal_line(b, buf, len);
	}
	return audio_line((uint8_t)(b - CAL_LINES), buf, len);
}

#endif	// CONFIG_DEBUGLINK
