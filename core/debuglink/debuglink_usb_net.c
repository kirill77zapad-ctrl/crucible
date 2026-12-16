// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
#include "config.h"
#if CONFIG_USB_NETWORK
#include "debuglink/debuglink_usb_net.h"
#include "hostlink/hostlink.h"
#include "settings/settings.h"

void debuglink_usb_net_settings(const uint8_t req[6], uint32_t now)
{
	const uint8_t *a = req + 1;
	uint32_t ip = (uint32_t)a[1] | ((uint32_t)a[2] << 8) | ((uint32_t)a[3] << 16) | ((uint32_t)a[4] << 24);
	settings_t *st = settings_begin();
	settings_usb_net_update(st, a[0], ip, CONFIG_DMR_CONTROL_STATION);
	settings_end(now);
	hostlink_settings_changed();
}
#endif
