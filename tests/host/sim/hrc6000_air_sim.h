// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The HR_C6000 air interface provider (drivers/modem/hrc_common/hrc6000_air.c) on a minimal chip, as a hal_air_t for
// the radio core's host tests: its tx_begin takes the steps the STM32F4 glue takes (platform/stm32f4/hrc/dmr_glue.c),
// on a board with one synthesizer
#pragma once
#include "hal_air.h"

typedef enum {
	HRC_SIM_ACCEPT,
	HRC_SIM_REFUSE_BOARD,	// the board left the mode: the glue refuses before the driver's entry
	HRC_SIM_REFUSE_ENTRY,	// the session suspended before preparation
	HRC_SIM_REFUSE_DURING,	// the board leaves the mode after the synthesizer switched to TX, before the start
} hrc_sim_refuse_t;

extern const hal_air_t hrc_sim_air;

void hrc_sim_reset(void);
void hrc_sim_refuse(hrc_sim_refuse_t how);	// the next tx_begin, once
void hrc_sim_resume(void);	// the board back in the mode after a refusal: the receiver again
void hrc_sim_air_rx(const uint8_t *syms, uint16_t nsyms);	// received by the correlator (not the FM copy)
void hrc_sim_step(void);	// 30 ms of modem time: the slot interrupt, a copy half when due, the task's poll

// What a transmission did: chunks queued since hrc_sim_mark, and the TX RAM halves written
typedef struct {
	unsigned begins, refusals, prepared;	// prepared: starts that went through tx_prepare / tx_finish (FM copy)
	unsigned queued, sent;			// chunks taken by tx_queue, and found in TX RAM in the same order
	unsigned stray;				// halves that were neither idle nor the next chunk: stale or reordered data
	unsigned switched;		// times the synthesizer went to TX
	bool active;
} hrc_sim_stats_t;
const hrc_sim_stats_t *hrc_sim_stats(void);
void hrc_sim_mark(void);	// forget the chunks counted so far (a new transmission follows)
uint8_t hrc_sim_queued(void);	// chunks in the driver's queue now
bool hrc_sim_receives(void);	// fresh receive data reaches the session's receiver now
void hrc_sim_on_chunk(void (*cb)(const uint8_t *syms, uint16_t nsyms));	// each chunk as it goes on air
