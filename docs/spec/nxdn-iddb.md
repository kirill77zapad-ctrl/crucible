<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->

# NXDN ID directory

A callsign for each NXDN unit ID, so a received NXDN call shows who is talking instead of a number. It is built in
the Codeplug Editor from RadioID's `nxdn.csv` file, which the user downloads and picks; the file is read in the
browser and never sent anywhere. The directory is stored in the space of the DMR ID database
([open-firmware-cps.md](open-firmware-cps.md) 7.5, [iddb-compact.md](iddb-compact.md)), right after that database.

- Firmware: `core/codeplug/dmr_iddb.c` (`nxdn_iddb_count`, `nxdn_iddb_lookup`), `core/ui/ui_svc_caller.c` (the caller
  cache). Switch: `CONFIG_NXDN_ID_LOOKUP` ([build-config.md](../build-config.md)), on with `CONFIG_NXDN`. A build with
  it lists `NXDN_ID_LOOKUP` in the debug link's VERSION features.
- Host: `site/static/js/codeplug/nxdnid.js` (the CSV check, the bytes, placement), `site/static/js/codeplug/callerid.js`
  (the plan: the NXDN source projected after the DMR database in a radio's room, 6), `site/static/js/editor/nxdnpart.js`
  (the Caller ID tab's NXDN section), `site/static/js/codeplug/transport.js` (reads and writes).
- Tests: `tests/host/nxdnIddbTest.c` (the radio's reading), `tests/host/callerNameTest.c` built as
  `callerNameNxdnTest` (the cache), `site/tests/nxdnid.test.mjs` (the editor's encoder against the radio's lookup
  through `cpsSim --nxdn`, and writes of the directory alone, cut short and tried again, over the fast protocol, the
  CPS and the CPS fallback; the firmware gate of 5.4 on each of them, `cpsSim --release`; the radio's callsigns read
  alone and the headers checked again before sending, 6.3), `site/tests/crucible-editor-nxdn-gate.test.mjs` (the
  section's gate and a stale preview), `site/tests/crucible-editor-callerid.test.mjs` (the plan: exact fits, widths,
  each DMR layout, the radios' rooms, DMR growth to zero and back, the answer to a reduction and when it is taken,
  undo, drafts, export, the read prompt and a skipped DMR database), `site/tests/crucible-editor-write.test.mjs`
  (Write to Radio: firmware the gate refuses, losses by unit ID, the radio's callsigns kept, a radio changed or
  plugged in again while a question waited), `tests/host/nxdnIddbReadTest.py` (`tools/nxdn_iddb_read.py` against the radio's lookup
  after each DMR layout), `tests/hil/test_nxdn_iddb.py` (a radio's directory against its lookup).

## 1. Namespace

An NXDN unit ID (1 to 65519, TS 1-B; the IDs above are special) is another number from a DMR ID or a P25 unit ID: DMR
ID 3101 and NXDN unit 3101 are usually two different stations. So the directory is a namespace of its own:

| Received | Looked up in |
|---|---|
| DMR caller | private contacts, then the DMR ID database (unchanged) |
| P25 caller, with P25 contact lookup on | private contacts, then the DMR ID database (unchanged, [p25.md](p25.md) 7.3.1) |
| NXDN caller (source unit ID) | private contacts, then the NXDN ID directory. Never the DMR ID database |
| NXDN destination, talk target | contacts, as before (`air_names` in `radio_sm.c`) |

A private contact keeps priority, as it does for DMR: a contact is a name the user chose. The caller cache
(`ui_svc_caller.c`) keys each entry by namespace and ID, so the same number in two namespaces keeps two labels.

## 2. Where it is

Offsets here are database offsets (iddb-compact.md 2): area 1 (256 KB) and then area 2, up to the radio's
`openfw_end`.

| DMR ID database | The directory's start |
|---|---|
| None (no `Id` tag at area 1) | Offset 4096 (page 1). Page 0 stays the DMR header's |
| Format N or another format with 4-byte BCD IDs (any letter but `n`, `C` included when byte 3 is a record size) | The first page after its last record |
| Format C (byte 3 is 0) | Its size (always on a page) |
| Format `n`, or a header the radio rejects (too big for the room, a record size it doesn't take) | None: the radio doesn't look, so it never reads from inside a database it can't measure |

The start always lies on a 4 KB page, so the directory's header page is a flash block of its own. Old firmware never
reads past the DMR database, so the directory is invisible to it.

## 3. Layout

All numbers are little endian. CRC-32 is the IEEE CRC (`storage_crc32`, `bytes.js` `crc32`).

Header page (4096 bytes at the start):

| Offset | Size | Field |
|---|---|---|
| 0 | 2 | ASCII `NX` |
| 2 | 1 | Version: 1. The radio rejects any other |
| 3 | 1 | W: callsign bytes per record, 1 to 16 (`NXDN_IDDB_CALL_MAX`): the longest callsign |
| 4 | 4 | Records, 1 to 65519 |
| 8 | 4 | CRC-32 of the records (count x (2 + W) bytes) |
| 12 | 4 | CRC-32 of bytes 0 to 11 |

The rest of the page is 0xFF. Records start at the next page: each a unit ID (2 bytes) and its callsign in W bytes of
ASCII (`A`-`Z`, `0`-`9`, `/`, `-`), padded with zeros, sorted by ID, each ID once. Records may cross from area 1 into
area 2.

## 4. The radio

1. **Check.** Once per codeplug serial (any CPS, editor or TFTP write changes it), in the storage job: the DMR
   database's header (2), the header's magic, version, CRC and bounds, then the records' CRC, read in 64-byte pieces.
   The records must end inside the room. Anything else is no directory.
2. **Lookup.** A binary search of the records: about 15 reads of 2 + W bytes for 20,000 units. No index and nothing
   resident but the header's fields.
3. **Where.** Only the caller lookup job (`ui_svc_caller.c`, a UI-posted storage job) and the debug link's IDDB command
   read flash. The screen draws from the cache. The decoder never waits for a lookup.
4. **Fallback.** A missing, corrupt or unreadable directory, or an ID not in it, shows the numeric source ID, as before.

The debug link's IDDB command (debuglink.md 3.23) takes a fifth request byte, 1, for the directory: format `X` when
the radio holds a valid one, its record count and the callsign for the ID.

## 5. The editor

### 5.1 The CSV

`nxdn.csv` from <https://radioid.net/static/nxdn.csv> has the columns `RADIO_ID`, `CALLSIGN`, `FIRST_NAME`,
`LAST_NAME`, `CITY`, `STATE` and `COUNTRY`. This version uses the ID and the callsign. The columns are found by name in
the header row (any case, any order). The parser is the editor's CSV parser (`csv.js` `parse`: RFC 4180 quoting, a
`,`, `;` or tab delimiter, a byte order mark dropped, UTF-8 as the browser reads the file).

| Row | Result |
|---|---|
| No `RADIO_ID` and `CALLSIGN` columns | The file is refused |
| Too few columns | Skipped, reported |
| ID not a number, or outside 1 to 65519 | Skipped, reported |
| Callsign empty, longer than 16 characters, or with other characters than `A`-`Z`, `0`-`9`, `/`, `-` (after trimming and capitals) | Skipped, reported |
| The same ID and callsign again | Counted once (the duplicate count is shown) |
| An ID already taken with another callsign | Skipped, reported; the first row of an ID wins, as in the DMR database |

The section shows the file's name and size, its rows, the usable callsigns, the duplicates, up to eight problem rows
and how many more.

### 5.2 Room

DMR takes full priority (6). Before anything changes, the section shows the directory's size, the DMR database's size
and the total against the room of the radio: the connected radio's own end (the fast protocol's INFO), or the radio
picked for the room check. It also shows which unit IDs don't fit, and which of the codeplug's own callsigns the file
doesn't keep. The callsigns can't be added when:

- the DMR database's end can't be told (format `n`, a header the editor can't read): the radio's own rule (2);
- the connected firmware isn't verified (5.4), or the preview belongs to another connection.

When fewer fit than the file holds, Add asks first (6.2). A read that skipped the radio's DMR database no longer
refuses the callsigns: they are placed after the radio's DMR header at the write (5.3), and the room is checked then.

The RadioID file of 2026-12 had 20,355 usable rows. With callsigns of up to 6 characters the directory takes
4096 + 20,355 x 8 = 166,936 bytes; the standard rooms of the DMR ID database are 6.4 to 24.5 MiB, 544 KiB on the NAND
radios with only base storage mounted.

### 5.3 Writes

The directory goes with the ID database box of Write to Radio. The editor keeps what of the ID database was changed
since the radio was read or written, or the codeplug opened (`writeparts.js` `iddbScope`), and the box sends one of
two writes (`transport.js`, `iddb` true or `"nxdn"`):

| Changed here | Write |
|---|---|
| The DMR database (a RadioID import, a conversion, a cut to fit, a removal), or nothing while the codeplug has a DMR database of its own | The DMR database and the directory, as below: a full replacement |
| The directory alone (added, replaced or removed), and the radio's DMR header is the codeplug's | The directory alone. No byte of the DMR database is planned or sent, on the fast protocol, the CPS, or the CPS after the fast protocol refused a block |
| The directory alone, or nothing, and the codeplug has no DMR database of its own (a blank codeplug, a file with NXDN callsigns only, a read that skipped the radio's) | The directory alone, placed after the radio's DMR header as read just before the write (none: page 1). The radio's DMR database is never written, erased or assumed |
| The directory alone, the codeplug's DMR database from a file and another than the radio's | Asked first: writing the directory there replaces the radio's DMR database too (a full replacement) |
| The directory alone, and the codeplug's DMR database is the radio's as read earlier, but the radio's header differs now (it changed since it was read) | Refused: nothing is written. The codeplug no longer says what the radio holds |

For the directory alone the editor puts the radio's DMR header, read just before the write, in the image it sends and
plans the directory after it (6). The transport reads that header again before it writes, never trusting an image
read earlier, and refuses the write (`nxdn_dmr_changed`) unless it is byte for byte the one in the image, and
(`nxdn_no_place`) unless the directory starts on a page at or after that DMR database's end, the same page the
radio's header gives, and ends inside the room. It then checks that its plan holds no block outside the codeplug's
regions and the directory's, and writes the directory's header page erased first and as it should be last. A write
cut short or tried again leaves the DMR database as it was; the directory reads as none until a write completes.

A full replacement through the fast protocol writes only the 4 KB blocks that changed, in this order:

1. The DMR database's header block with the header erased, when any DMR block changed.
2. The directory's header page with its header erased, when any directory block changed.
3. The other changed blocks.
4. The directory's header page as it should be.
5. The DMR database's header block as it should be.

Through the CPS (a radio without the fast protocol) a full replacement writes the database and the directory whole
in the same order, so a cut leaves no DMR database until the next write.

TFTP (`tftp.md` 5) carries the DMR database only: `codeplug.bin` ends at the DMR database. A TFTP database that ends
in another page leaves the directory where the radio no longer looks; it reads as none.

Reading a radio reads the directory with the DMR database: its header after the DMR header, then its records. When
the DMR database would take 20 s or more, the read asks first; the directory is read in any case. A read that skips
the DMR database reads the directory alone (6.3): the codeplug holds the radio's callsigns and no DMR database, and
Write to Radio leaves the radio's DMR database as it is. A change to the directory alone keeps the DMR database
unread.

An erased directory header (a removal) is written only where the radio would look for it inside its room.

### 5.4 Firmware the editor writes a directory to

The directory goes only to firmware verified for it, as the connected radio's own debug link VERSION reply reports
it at each connection (`nxdnid.js` `firmware()`, `transport.js` `nxdn` and `nxdnFw`). Never the site's version, the
radio's model or a release list:

| VERSION reports | The editor |
|---|---|
| `release=` a Crucible release `vMAJOR.MINOR.PATCH` of at least `v0.15.0` (`MIN_RELEASE`), and `NXDN_ID_LOOKUP` in `features=` | Verified: adds and writes the directory as in 5.1 to 5.3 |
| No `release=` (a development build), another form (RadioFoundry's calendar names, a suffix) | Unknown: refused |
| A release older than `v0.15.0` | Old: refused |
| `v0.15.0` or later without `NXDN_ID_LOOKUP` | No lookup: refused |

Refused means:

- **A new file.** The NXDN caller ID section takes a new `nxdn.csv` only with a verified radio connected. Without one
  it hides the file chooser and says what the radio needs. A preview belongs to the connection it was made on: after
  the radio is unplugged, connected again or replaced, Add is disabled and the file must be chosen again. Add, and a
  replacement's confirmation, check the connection again at the moment they change the codeplug.
- **Write to Radio.** A codeplug that holds a directory (added earlier, or opened from a file or a draft) is written
  without it, after the editor says so: the ID database box sends the DMR database as before, the directory's header
  page erased where it would be. A change to the directory alone sends no ID database byte. The directory stays in
  the codeplug, still unwritten, for a radio that is verified. A DMR write to a radio that holds a directory (left by
  earlier firmware) removes it, since this firmware gets none: the editor names its callsigns by unit ID (by count when
  they can't be read, 6.3) and asks first. With or without a directory of the codeplug's own, that question follows
  the one above. Cancel at either writes nothing. A write that sends no ID database byte asks neither.
- **The transport.** `write()` refuses a write that carries a directory, and any write of the directory alone, to
  firmware that is not verified (`nxdn_unsupported`), before it plans anything. This holds for the fast protocol, the
  CPS and the CPS after the fast protocol refused a block.

Opening, saving and exporting a codeplug that holds a directory, and removing a directory, need no radio. Writes of
the DMR database alone, to any firmware, are as before, unless they would remove callsigns the radio holds.

## 6. Caller ID planning

The DMR ID database and the directory share one room. DMR takes full priority: no change to the directory cuts, moves
or rewrites the DMR database, and the DMR database is cut only by its own Cut to Fit, which is asked. The directory
gets the room the DMR database leaves.

### 6.1 Source and projection

The editor keeps two things apart (`callerid.js`):

| | What | Where |
|---|---|---|
| Source | The units the user imported, whole, and `cap`: how many of them the user approved placing (none: all; 0: DMR only) | The model (`nxdnSource`), its undo steps and the draft. A codeplug opened from a file, an older draft or a read has the directory its image holds as its source |
| Projection | The directory placed after one DMR database in one room: the source's lowest unit IDs, up to `cap`, that fit | The image: the codeplug's, against the room checked on the tab; the image sent, against the radio's room at the write |

A saved codeplug keeps its format: its image holds the projection only. **Export NXDN List** saves the whole source as
`RADIO_ID,CALLSIGN` rows that the section reads back.

`project()` measures the DMR database by its header as the radio does (2: format N and other 4-byte BCD formats by
their records across the seam, format C by its size), starts the directory on the next 4 KB page (page 1 without a
DMR database), reserves the header page, and keeps the longest prefix of the sorted units whose records fit at the
width of their own longest callsign (1 to 16). A room that holds the header page and no record keeps none. The same
source, DMR header and room always give the same projection.

### 6.2 Plans and answers

Every change is planned on a copy before the model, its draft or a radio changes: an NXDN import, a DMR import, a
conversion, a Cut to Fit, a removal, placing more callsigns, and every write. The plan holds the exact bytes the
change makes. When its projection keeps fewer units than the source asks for, the user answers first:

| Answer | Source after it |
|---|---|
| Keep _n_ callsigns | `cap` = _n_: the projection's units |
| DMR caller ID only | `cap` = 0 |
| Cancel | Unchanged. Nothing changes |

The answer is one undo step. A plan made on another image than the model's when it is answered (an undo, another
change while the question waited) is never applied. Removing the DMR database never reduces the directory; the
section then offers to place more callsigns (`cap` none), planned and asked again like an import.

Every plan and its answer go through one path (`app.js` `runPlan`). The answer is taken only when the same change,
planned again at that moment, gives the same projection on the same codeplug image, connection and room. Otherwise
nothing changes, and the editor says so (`editor.callerid.plan_stale`).

After a read that skipped the radio's DMR database, the codeplug has none of its own: the section measures the room
after the radio's DMR header as read (`planNxdn` `measure`), so an import shows its exact exclusions before it
changes anything. The callsigns kept are placed in the codeplug after its own (no) DMR database.

A write plans the projection again against the radio: for a full replacement after the codeplug's DMR database, for
the directory alone after the radio's live DMR header (5.3), in the radio's own room. When fewer fit there than the
source asks for (a smaller radio, a larger DMR database on the radio), the write stops before anything is sent and
asks; the answer changes the codeplug's `cap`, and the write is planned again.

### 6.3 The radio's callsigns

The editor never takes the radio's callsigns from an earlier read, a count or a header alone: two directories with
the same start and count can hold other units. It reads them alone (`transport.js` `readNxdnLive`): the DMR header,
the directory's header after it, then the directory's records, and none of the DMR database's. It checks them as the
radio does (3: header CRC, records CRC, width, count) and inside the radio's room:

| State | What it means | What a write does |
|---|---|---|
| none | No directory header | Nothing to lose |
| ok | The radio's units, one by one | Losses are named by unit ID |
| bad | A header whose records fail their CRC or end past the room | Refused (`editor.callerid.radio_bad_write`), unless an NXDN import or removal made here replaces them, after saying how many |

It reads them at a read that skips the DMR database, and at every write that may carry caller ID data (the ID
database box offered or a caller ID change made). With the fast protocol, only the blocks whose CRC differs from the
image last read move.

When nothing here asked to change the radio's callsigns (no NXDN import or removal, and the codeplug has none), the
write keeps the radio's: they are the source, placed again after the DMR database the write leaves. A DMR import, a
file with a DMR database and no callsigns, or a Cut to Fit never drops them unasked. When fewer fit, the write asks
as in 6.2, and the answer makes the radio's list the codeplug's source, whole, with its `cap`.

The write keeps the key of the caller ID data it was planned on (`callerIdKey`: the DMR header and the directory's
header, records CRC included). Just before anything is sent, after every question, the transport reads both headers
again and refuses a write planned on other data (`callerid_changed`). Before that, the editor refuses caller ID data
planned on another connection (a radio plugged in again while a question waited). Firmware support (5.4) and the
room are checked again at that point, on every path.

