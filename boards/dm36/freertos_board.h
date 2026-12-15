// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
#ifndef FREERTOS_BOARD_H
#define FREERTOS_BOARD_H
// The inherited 32.5 KiB less the 1536-byte GPS task (no GPS) and 2048 bytes once counted as a broadcast receive ring.
// The broadcast receiver takes nothing from the heap: that 2 KiB ring is APRS's FM receive ring (fm_rx_audio.c), so
// the spare is about 2.2 KiB at the most rather than the inherited 4.2 KiB; tasks.heap_min_free shows it on the radio
// The platform's larger stacks for link-time inlining (platform.mk, 1,192 bytes) come on top: 1,280, and 2 KB more
// (u136, 2026-12-04): counted from the image (stacks as stack-check sizes them, control blocks, queues and locks, the
// FM ring, the DMR soft combiner's 1,996 B, each with its heap header) the peak is about 30.5 KB, which left the heap
// about 0.5 KB; 2 KB more keeps about 2.5 KB, with main RAM still about 8.2 KB short of full
#define configTOTAL_HEAP_SIZE (29 * 1024 + 1280 + 2048 + (CONFIG_GPS ? 1536 : 0))
#endif
