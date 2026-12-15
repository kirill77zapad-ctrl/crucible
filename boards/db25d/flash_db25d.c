// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// DB25-D transmit power tuning's storage (pa_tune_db25d.c, hardware-db25d.md 6.6, 6.7): appended records in their own
// sector of the core's data flash, the shared NAND storage (drivers/flash/nand_store, board.flash), in the gap after
// the journal. The data flash itself is nand_store's; this file only keeps the tuning's records in it.
#include <string.h>
#include "db25d.h"
#include "config.h"

#if CONFIG_NAND_STORAGE
#include "flash/nand_store/nand_store.h"
#include "storage/record_sector.h"

static const record_sector_t pa_sector = {
	DB25D_PA_SECTOR, NAND_SECTORS_SECTOR, { 'D', 'B', 'P', '1' }, 4u + DB25D_PA_TUNE_BYTES + 4u,
};

bool db25d_flash_pa_load(uint8_t own[DB25D_PA_TUNE_BYTES])
{
	if (nand_store_flash.size == 0u) {
		memset(own, 0, DB25D_PA_TUNE_BYTES);
		return false;	// not mounted: the page's values
	}
	return record_sector_load(&nand_store_flash, &pa_sector, own);
}

bool db25d_flash_pa_store(const uint8_t own[DB25D_PA_TUNE_BYTES])
{
	return nand_store_flash.size != 0u && record_sector_save(&nand_store_flash, &pa_sector, own);
}

#else

bool db25d_flash_pa_load(uint8_t own[DB25D_PA_TUNE_BYTES])
{
	memset(own, 0, DB25D_PA_TUNE_BYTES);
	return false;
}

bool db25d_flash_pa_store(const uint8_t own[DB25D_PA_TUNE_BYTES])
{
	(void)own;
	return false;	// no storage in this build
}

#endif
