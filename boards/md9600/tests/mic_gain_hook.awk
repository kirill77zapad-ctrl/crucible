# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# Extract the gain hook and only its board helpers so the host test needs no STM32 or RTOS headers.

/^#define DMR_MIC_GAIN[[:space:]]/ { gain_level++; print }
/^static uint8_t dmr_mic_gain\(void\)$/ { gain_calc++; copy = 1 }
/^static void count\(bool ok\)$/ { error_count++; copy = 1 }
/^void md9600_c6000_mic_gain\(int8_t db\)$/ { set_offset++; copy = 1 }
/^void md9600_c6000_dmr_tx\(void\)$/ { tx_hook++; copy = 1 }
copy { print }
copy && /^}$/ { copy = 0 }
END {
	if (gain_level != 1 || gain_calc != 1 || error_count != 1 || set_offset != 1 || tx_hook != 1 || copy) {
		print "Could not extract the MD-9600 gain hook and its helpers" > "/dev/stderr"
		exit 1
	}
}
