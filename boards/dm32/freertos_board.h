// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FreeRTOS settings this radio changes from platform/hrc7000/FreeRTOSConfig.h (read before its defaults)
#ifndef FREERTOS_BOARD_H
#define FREERTOS_BOARD_H

// The RTOS heap holds every task stack and queue. Main RAM is this radio's limit (config.mk), and the platform's 40 KB
// leaves about 13 KB of it unused: the ten tasks' stacks are 22.8 KB (make stack-check), their control blocks about
// 1.1 KB, the FM receive ring 2 KB and the queues and locks about 1.3 KB, 27.3 KB in all, and a zone share send takes
// 1 KB for a moment (core/ui/ui_svc_zone.c). 32.5 KB keeps about 4.2 KB spare at the most; satellite tracking uses
// about 0.6 KB more from that heap when enabled. The remaining estimate exceeds the 2 KB
// tests/hil/test_task_stacks.py asks for (the air MTU's 64-burst lists took the last
// 1 KB from 34, the talk permit before keying 0.5 KB from 33). The debug link's tasks view reports the least free since
// start (tasks.heap_min_free). The platform's larger stacks for link-time inlining (platform.mk, 1,192 bytes) come on
// top, from the SRAM LTO frees, and 2 KB more (u136, 2026-12-04): counted from the image (the eleven tasks' stacks
// 25,192 B as stack-check sizes them, their control blocks, the queues and locks, the FM ring and the DMR soft
// combiner, 1,996 B while DMR runs, each with its heap header) the peak is about 32.1 KB, which left 33.75 KB about
// 2.4 KB: 35.75 KB keeps about 4.4 KB, with main RAM still about 9.7 KB short of full
#define configTOTAL_HEAP_SIZE	(35 * 1024 + 768)

#endif
