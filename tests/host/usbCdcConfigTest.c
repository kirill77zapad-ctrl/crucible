// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

#include "usb/tusb_config.h"

_Static_assert(CFG_TUD_CDC_RX_BUFSIZE == EXPECTED_RX, "CDC receive FIFO size");
_Static_assert(CFG_TUD_CDC_TX_BUFSIZE == EXPECTED_TX, "CDC transmit FIFO size");
_Static_assert(CFG_TUD_ENDPOINT0_SIZE == 64, "control endpoint size");
_Static_assert(CFG_TUD_CDC_RX_EPSIZE == 64 && CFG_TUD_CDC_TX_EPSIZE == 64, "CDC endpoint sizes");
_Static_assert(CFG_TUD_NCM == CONFIG_USB_NETWORK, "NCM follows USB networking");
#if CONFIG_USB_NETWORK
_Static_assert(CFG_TUD_NCM_OUT_NTB_MAX_SIZE == 2048 && CFG_TUD_NCM_IN_NTB_MAX_SIZE == 1024, "NCM buffer sizes");
#endif
