// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 David Behnke
// The DMR ID database a CPS uploads (callsign and name per DMR ID, docs/spec/open-firmware-cps.md 7.5), read only,
// looked up by binary search straight from the board's data flash. No RAM beyond a few header fields.
#ifndef DMR_IDDB_H
#define DMR_IDDB_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "config.h"

#if CONFIG_DMR
#define DMR_IDDB_TEXT_MAX	48	// longest record text kept ("callsign name ..."), characters
#define DMR_IDDB_RECORD_MAX	(4u + 3u * DMR_IDDB_TEXT_MAX / 4u + 8u)	// longest record read (others: no database)

// Read (or re-read, after an upload) the database header. False if there is no database
bool dmr_iddb_init(void);
// Records in the database, 0 if none
uint32_t dmr_iddb_count(void);
// True when the stored header is a database's but its records run past the room for it (openfw_end): a database
// loaded before that end moved down (voice prompts on a board that gives them the top of the old room,
// docs/spec/voice-prompts.md 7) must be loaded again, smaller. The radio then has no database, as with none stored
bool dmr_iddb_too_big(void);
// The header's format byte of the database in use ('N', 'n', 'C' or another, open-firmware-cps.md 7.5), 0 if none
char dmr_iddb_format(void);
// The text for an ID ("callsign name [city ...]", trailing spaces trimmed), cut to len - 1 characters. False if the
// ID is not in the database. Reads about log2(count) records
bool dmr_iddb_lookup(uint32_t id, char *out, size_t len);
#endif

#if CONFIG_NXDN_ID_LOOKUP
// The NXDN ID directory (docs/spec/nxdn-iddb.md): a callsign per NXDN unit ID, a namespace of its own, stored in the
// same database space just after the DMR database. Checked whole (CRC-32) once per codeplug serial; a directory that is
// missing, cut short or corrupt is none, and the radio shows the number
#define NXDN_IDDB_CALL_MAX	16	// the longest callsign a directory holds, characters
// Units in the directory, 0 if none. Reads and checks it after a codeplug change: call from the storage job, never a
// drawing or decoder path
uint32_t nxdn_iddb_count(void);
// The callsign for an NXDN unit ID (1-65519), cut to len - 1 characters. False if not in the directory or none
bool nxdn_iddb_lookup(uint32_t id, char *out, size_t len);
#endif

#endif
