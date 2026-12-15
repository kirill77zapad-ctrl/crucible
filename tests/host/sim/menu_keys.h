// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The keys from Home to each entry of the Tools and Settings menus, for the simulator's scripts: the numbers depend on
// CONFIG_MENU_GRID. MK_..._N: how many more presses the entry takes with it (behind More), for a flow's budget
#ifndef SIM_MENU_KEYS_H
#define SIM_MENU_KEYS_H
#include "config.h"

#if CONFIG_MENU_GRID
#define MK_SCAN		"ok 6 1"
#define MK_MODE_SEARCH	"ok 6 2"
#define MK_TONE_SEARCH	"ok 6 3"
#define MK_APRS		"ok 6 4"
#define MK_POSITION	"ok 6 5"
#define MK_SATELLITE	"ok 6 6"
#define MK_ROAM		"ok 6 7"
#define MK_RSSI_GRAPH	"ok 6 8"
#define MK_ROOMS	"ok 6 9 1"
#define MK_DSTAR	"ok 6 9 2"
#define MK_USB_NET	"ok 6 9 3"
#define MK_DIAG		"ok 6 9 4"
#define MK_HOTSPOT	"ok 6 9 5"
#define MK_SFR		"ok 6 9 6"
#define MK_ZONE_OFFER	"ok 6 9 7"
#define MK_SOUND	"ok 7 1"
#define MK_DISPLAY	"ok 7 2"
#define MK_TALK		"ok 7 3"
#define MK_KEYS		"ok 7 4"
#define MK_POWER	"ok 7 5"
#define MK_LOCATION	"ok 7 6"
#define MK_CONNECT	"ok 7 7"
#define MK_MY_RADIO	"ok 7 8"
#define MK_LOCK		"ok 7 9 1"
#define MK_PRIVACY	"ok 7 9 2"
#define MK_SIG_TONES	"ok 7 9 3"
#define MK_ADVANCED	"ok 7 9 4"
#define MK_MORE_N	1
#else
#define MK_SCAN		"ok 6 1"
#define MK_POSITION	"ok 6 2"
#define MK_HOTSPOT	"ok 6 3"
#define MK_USB_NET	"ok 6 4"
#define MK_SFR		"ok 6 5"
#define MK_ROAM		"ok 6 6"
#define MK_DIAG		"ok 6 7"
#define MK_APRS		"ok 6 8"
#define MK_SATELLITE	"ok 6 9"
#define MK_ROOMS	"ok 6 0"	// while no zone offer waits
#define MK_ZONE_OFFER	"ok 6 0"
// The last ones have no digit: from the end of the list. D-STAR heard is there only on a radio with D-STAR
#if CONFIG_RSSI_GRAPH
#define MK_TOOLS_RSSI	" up"
#else
#define MK_TOOLS_RSSI	""
#endif
#if CONFIG_MODE_SEARCH
#define MK_TOOLS_MODE	" up"
#else
#define MK_TOOLS_MODE	""
#endif
#define MK_DSTAR	"ok 6 up ok"
#define MK_RSSI_GRAPH	"ok 6 up ok"
#define MK_MODE_SEARCH	"ok 6" MK_TOOLS_RSSI " up ok"
#define MK_TONE_SEARCH	"ok 6" MK_TOOLS_RSSI MK_TOOLS_MODE " up ok"
#define MK_SOUND	"ok 7 1"
#define MK_DISPLAY	"ok 7 2"
#define MK_TALK		"ok 7 3"
#define MK_PRIVACY	"ok 7 4"
#define MK_LOCATION	"ok 7 5"
#define MK_CONNECT	"ok 7 6"
#define MK_POWER	"ok 7 7"
#define MK_KEYS		"ok 7 8"
#define MK_LOCK		"ok 7 9"
#define MK_MY_RADIO	"ok 7 0"
#define MK_SIG_TONES	"ok 7 up up ok"
#define MK_ADVANCED	"ok 7 up ok"
#define MK_MORE_N	0
#endif

#endif
