// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// DM-32UV debug link view keys (the `board` section, docs/spec/debuglink.md 3.7; key list in
// docs/spec/hardware-dm32.md 9): what a HIL test needs to see of the speaker path, and the FM squelch value's inputs
// (hardware-dm32.md 8.4), so a bench session compares them without a debugger
#include "config.h"
#if CONFIG_DEBUGLINK	// the whole file
#include "dm32.h"
#include "debuglink/dl_fmt.h"

bool dm32_view_line(uint8_t i, char *buf, uint8_t len)
{
	switch (i) {
	case 0:		// who keeps the speaker amplifier on (dm32_amp_users): 0 while nothing plays
		dl_fmt(buf, len, "amp_users=0x%02x", (unsigned)dm32_amp_users());
		return true;
	case 1: {	// FD6818 0x65 bits 7:0 at the last status poll
		dm32_fm_sql_view_t v;
		dm32_fm_sql_view(&v);
		dl_fmt(buf, len, "fd_noise_raw=%u", (unsigned)v.noise_raw);
		return true;
	}
	case 2: {	// 1: FM reports fd6818_fm_sql_noise (BOARD_FD6818_FM_SQL_RSSI), 0: fd6818_noise
		dm32_fm_sql_view_t v;
		dm32_fm_sql_view(&v);
		dl_fmt(buf, len, "fm_sql=%u", v.on ? 1u : 0u);
		return true;
	}
	case 3:		// the learned floors, dBm (none: the band has had no idle poll, the start value is in force)
	case 4: {
		dm32_fm_sql_view_t v;
		dm32_fm_sql_view(&v);
		if (!v.on) {
			return false;
		}
		uint8_t b = (uint8_t)(i - 3u);
		if (v.learned[b]) {
			dl_fmt(buf, len, "fm_sql_floor_%s=%d", b ? "uhf" : "vhf", (int)v.floor_dbm[b]);
		} else {
			dl_fmt(buf, len, "fm_sql_floor_%s=none", b ? "uhf" : "vhf");
		}
		return true;
	}
	case 5: {	// the RSSI credit the last FM poll took off the value, dB
		dm32_fm_sql_view_t v;
		dm32_fm_sql_view(&v);
		if (!v.on) {
			return false;
		}
		dl_fmt(buf, len, "fm_sql_credit=%u", (unsigned)v.credit);
		return true;
	}
	default:
		return false;
	}
}

#endif
