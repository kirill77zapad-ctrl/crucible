// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
#ifndef DEBUGLINK_USB_NET_H
#define DEBUGLINK_USB_NET_H

#include <stdint.h>

// Apply a validated DL_OP_USB_NET_SETTINGS request (operation byte and five argument bytes).
void debuglink_usb_net_settings(const uint8_t req[6], uint32_t now);

#endif
