// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
#ifndef RFOUNDRY_RADIO_VFO_MEMORY_H
#define RFOUNDRY_RADIO_VFO_MEMORY_H

#include <stdint.h>
#include "radio/radio_m17.h"
#include "radio/radio_nxdn.h"
#include "radio/radio_p25.h"
#include "radio/radio_ysf.h"

// A memory channel can give a VFO its own mode settings. Keep a copy per VFO so
// changing the memory, radio defaults, or the other VFO cannot change this one.
// The settings record uses this layout in every build, including reduced images.
typedef struct {
	uint8_t mode;			// radio_mode_t + 1, or 0 when the VFO uses defaults
	uint8_t rx_only;		// the source channel does not permit transmit
	uint8_t kind;			// DMR AES needs its key reference when the VFO takes over
	uint8_t encrypted;		// P25 encryption cannot be transmitted
	union {
		radio_m17_settings_t m17;
		radio_nxdn_memory_t nxdn;
		radio_p25_settings_t p25;
		radio_ysf_settings_t ysf;
		struct {
			uint16_t ref;
			uint8_t system;
			uint8_t reserved;
		} aes;
	} air;
} radio_vfo_memory_t;

// UI edits follow the selected pane. For a copied VFO this returns the profile and its edit target.
uint32_t radio_get_selected_vfo_memory(uint8_t mode, radio_vfo_memory_t *out);

#endif
