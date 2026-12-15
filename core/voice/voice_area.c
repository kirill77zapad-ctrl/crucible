// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The voice area being loaded (voice_area.h). One writer, the host link task
#include "voice/voice_area.h"

static uint32_t serial;

void voice_area_writing(void)
{
	uint32_t v = __atomic_load_n(&serial, __ATOMIC_RELAXED);
	if ((v & 1u) == 0u) {
		__atomic_store_n(&serial, v + 1u, __ATOMIC_RELEASE);
	}
}

void voice_area_written(void)
{
	uint32_t v = __atomic_load_n(&serial, __ATOMIC_RELAXED);
	if ((v & 1u) != 0u) {
		__atomic_store_n(&serial, v + 1u, __ATOMIC_RELEASE);	// release: the area's bytes before the count
	}
}

uint32_t voice_area_serial(void)
{
	return __atomic_load_n(&serial, __ATOMIC_ACQUIRE);
}
