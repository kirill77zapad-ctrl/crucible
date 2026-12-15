<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 David Behnke -->

# The Codeplug Editor

The browser tool for editing a codeplug, hosted on the site ([website.md](website.md)). For users it is the recommended
way to edit a codeplug ([Programming the radio](../user/04-programming.md)); this page is for people who change it.

`site/templates/codeplug.html` and `site/static/js/editor/` make the page (`codeplug/index.html`).
`site/static/js/codeplug/` holds what doesn't depend on the page, so the Tools page, the flasher and the tests can
use it too. Both are plain ES modules that also run in Node. The user's view is in
[Programming the radio](../user/04-programming.md#the-codeplug-editor).

| Module | Does |
|---|---|
| `codeplug/image.js` | The codeplug as one flat image, file offset = the STM32 wire address ([open-firmware-cps.md](../spec/open-firmware-cps.md) 7.1), as `tools/cps_client.py` and backups store it. Keeps every byte the editor doesn't decode |
| `codeplug/fields.js` | Field encodings: BCD frequencies, IDs and tones, 0xFF-padded names, 24-bit locations |
| `codeplug/records.js` | Each record decoded into a plain object and encoded back. An encoder writes only the fields it owns, so vendor bytes survive an edit |
| `codeplug/model.js` | The editing model. References are the records themselves, so a delete or renumber can't leave one pointing at the wrong record. `encode()` rewrites only changed records: an unedited codeplug round-trips byte for byte. `validate()` returns the Problems list |
| `codeplug/iddb.js` | The DMR ID database, format N (7.5): area 1, then area 2 up to the radio's end |
| `codeplug/csv.js` | Tables as CSV (RFC 4180): fixed English headers, references by name, import matched by number then name |
| `codeplug/chirp.js` | CHIRP's CSV channel list to the model and back: FM channels only, replacing the channels and zones |
| `codeplug/chirp_img.js` | A CHIRP `.img` of one radio model: the memory layout learned from an image and the CSV CHIRP wrote from it, never from CHIRP's source. Gives rows to the CSV reader. A model is added by learning its layout the same way; the footer names the model, and any other is refused ([layout](../spec/hardware-uv5r-chirp-image.md)) |
| `codeplug/yaml.js` | The YAML subset qdmr writes: block and flow maps and lists, quoted values, `!default` tags, comments. Anchors are refused |
| `codeplug/qdmr.js` | qdmr YAML to the model and back ([qdmr-yaml.md](../spec/qdmr-yaml.md)), with notes on what each side can't hold |
| `codeplug/detect.js`, `codeplug/stock_tyt.js` | Telling the open-firmware layout from a vendor codeplug, and converting that to the editing model ([codeplug-stock-tyt.md](../spec/codeplug-stock-tyt.md)) |
| `codeplug/stock_baofeng.js` | The same for a paged vendor codeplug in an HR_C7000 radio's data flash (spec in the radio's own `<id>-stock-codeplug.md`) |
| `codeplug/channelmodes.js` | The channel-mode layer ([channel-modes.md](../spec/channel-modes.md)): channel tags, systems and their entries and secrets, radio-wide mode settings, their validation. Knows no mode: records of a kind, type, class or setting it doesn't know are kept byte for byte |
| `codeplug/modes.js` | The registry of kinds and system types, the same rows as `core/codeplug/codeplug_modes.h` (`tools/check_modes.py`), each with its mode module and the firmware feature that runs it |
| `codeplug/mode_t3.js`, `mode_p25.js` | Mode modules: a kind's parameter block, a type's block, entry classes and secret, as fields the forms show ([adding-a-mode.md](adding-a-mode.md)) |
| `codeplug/modebytes.js` | Little-endian helpers and the name check (channel-modes.md 2.2) for mode modules |
| `codeplug/transport.js` | How the page reaches a radio (below) |
| `codeplug/fakecps.js` | A simulated RadioFoundry radio: VERSION, CPS reads, sector writes and `C 5`, writes refused outside the codeplug as the radio refuses them |
| `codeplug/fastlink.js` | The fast codeplug protocol ([cps-fast.md](../spec/cps-fast.md)): block CRCs, LZ4 reads and pipelined writes |
| `codeplug/iddb.js` | The DMR ID database in format N and format C ([iddb-compact.md](../spec/iddb-compact.md)): write, read, convert, size |
| `codeplug/sources/` | Contacts sources: `radioid.js` (RadioID.net's `user.csv` and API), `regions.js` (generated region names), `output.js` (users to the ID database or contacts) |
| `editor/app.js` | The page: tabs, the file menu, radio read and write, the draft |
| `editor/grid.js`, `views.js` | The table (in-place edit, sort, filter, selection, keyboard) and each record kind's columns, form and membership editor |
| `editor/writeparts.js`, `writedialog.js` | Write to Radio: the parts of a codeplug and the dialog that offers them |
| `editor/undo.js` | Snapshots of every table's order and every record's fields |
| `editor/modesview.js`, `modefields.js` | The Systems tab, its dialogs (system, entries, key) and the Radio tab's mode settings; the fields a mode module declares turned into form fields |
| `editor/files.js` | What an opened file holds (codeplug image, backup bundle, `codeplug.bin`), and the draft in IndexedDB |
| `editor/extensions.js`, `parts.js` | Optional parts register their Save items, table actions, text file openers and DMR ID Database views. `parts.js` lists them, so a part is added without touching `app.js` |
| `editor/csvpart.js`, `qdmrpart.js`, `chirppart.js`, `contactspart.js` | The CSV, qdmr YAML, CHIRP CSV and RadioID parts |

Add `#sim` to the page's address to read and write a simulated radio (`fakecps.js`), `#sim-compact` for one that
reads format C ID databases, `#sim-modes` for one whose features report every channel mode in the registry. Append `&release=vYY.M` for a radio that runs that release, or `&git_time=N` for a build
of a commit from that time, which brings up the update notice when `releases.json` lists a newer one.

After a read, the radio is offered the newest release for its board from `releases.json` when that is newer
(`updateFor` in `flasher/version.js`). A radio that runs a release (`release=` in VERSION) is compared by release name,
and is offered pre-releases only when it runs one. Any other build (a developer's, one from a version link) is
compared by commit time (`git_time=` against the release's `git_time`) and is offered only final releases. Firmware
from before `git_time=` that isn't a release gets no offer. The dialog lists what the editor gains (`CPS_FAST`,
`IDDB_COMPACT`, when the release has them and the radio doesn't) and opens the installer for the radio. It comes once
per tab for each radio, running release and new release, after the compact database offer when both apply.

## Transports

A transport has `identify(radios)`, `read({iddb, progress, signal})`, `write(image, current, {progress, signal})` and
`close()`. Addresses are image addresses; the transport adds the radio's base on the wire. `cps-serial` is the only one
today: the open-firmware CPS ([cps-protocol.md](../spec/cps-protocol.md) 2) over the radio's USB serial port or the
programming cable (Web Serial). It identifies the radio by the board name the debug link reports, matched against
`codeplug.names` in `data/radios.json`. The registry (`tools/boards.py` `Board.codeplug()`) fills that entry from the
board's flash map: the base (the CPS address offset, nonzero on some radios), the end of the room for the codeplug and ID database, and whether
the radio has a TFTP staging area. The radio can say it has less room: the fast protocol's image end, or a memory
chip smaller than the board's usual one (the radio info's flash part id, `flashBytes`); `tr.end` is the smallest of
the three, and the ID database is sized for it. A radio whose STORAGE INFO answers unavailable has no settings region
(a chip too small for the board's flash map): it stores no codeplug and refuses every codeplug write, so `identify`
stops with `no_storage`, which says so, before anything is read. A read takes the ID database's header first
(`readIddbHeader`), then the codeplug's regions and the database in one pass, so one progress bar covers it. The
database's size and the last read's speed (a guess on a radio's first read) give its time: at `IDDB_ASK` (20 s) or
more the editor asks before reading. A skipped database stays out of the model (its header erased there, kept in `S.conn.image`), so no write
touches it; the DMR ID Database tab reads it later into the model, or removes it unread (the erased header then goes
with the next write). It also removes a header `iddb.readHeader` doesn't take (`iddb.unreadable`). A write whose
database runs past the radio's room (`transport.end`) stops before planning and offers `fitIddb` (cut to fit, its own
format) or, for a format it can't read back, removal; the write then starts again. A write compares with the
radio and sends only the changed bytes inside the codeplug's regions, never whole sectors, since a sector can hold the
radio's own settings (0x6000). It verifies, then ends with `C 5` so the radio reloads the codeplug without a restart.

The radio's bytes a write compares with (`S.conn.image`) belong to one radio. A programming cable stays open while the
radio on it is swapped, so before every read and write the page asks `who(radios)`: the board again and the chip UID
(INFO_CHIP). A different UID, or none, drops the image. A write always reads the codeplug's regions again first (with
the fast protocol only the blocks that changed), since keys and settings may have been changed on the radio.

**What a write sends** (`editor/writeparts.js`, the dialog in `editor/writedialog.js`). The dialog has a box for each
part. A part left out goes as the radio's own bytes (`mergeParts`), so the plan, the write and the verify know nothing
of parts. The settings area (0xE000) is merged by key.

| Part | What it is | Starts ticked |
|---|---|---|
| Channels, zones, contacts and other data | Everything in no other part | When it differs |
| Identity | The radio name and DMR ID (0x00E0-0x00EB), the boot text, settings-area keys 0x0A00-0x0AFF (each mode's callsign or ID) | When changed in the editor since it was loaded or last written, or the radio has no DMR ID, or no name with the same ID or none in the codeplug |
| Radio settings | 0x00EC-0x0107, settings-area keys 0x0001-0x0009 | When changed in the editor |
| Key mappings | The quick-key slots (0x7524), settings-area key 0x000A | When changed in the editor |
| DMR ID database | The database's regions, sent only on request (`iddb`) | When changed in the editor |

The identity has no box but a choice: the radio's own, the codeplug's (ticked above), or another person's for this write
only. The last is a form (`editor/personform.js`) that starts as the radio's identity; `withPerson` puts it in what goes
out, and nothing of it reaches the codeplug, so an identity changed in the editor stays an unsaved change. The
codeplug's identity is always its own settings-area keys (`ownIdentity`), where the other parts keep a key the radio
changed since the read.

A part that is the same on the radio can't be ticked, nor a database the codeplug doesn't have, unless it was removed
in the editor. After a write `model.base` stays the codeplug's own bytes, so a part left out is still there to save or
send, and `S.areaBase` (the settings area's merge baseline) takes only the keys of the parts sent. `transport.js`'s
`keepIdentity` is RadioFoundry's way to keep a radio's name, DMR ID and boot text; the editor no longer calls it.

A browser can't reach the radio's UDP port or its http server (see USB network mode above), so for a radio in USB
network mode the editor saves `codeplug.bin` for `tftp put` instead.

A radio that lists `CPS_FAST` in its features is read and written with the fast protocol (`fastlink.js`) on the
same port: SUMS compares 4 KB blocks by CRC, so a read with a cached image moves only blocks that differ, and a
write sends only changed blocks, LZ4 coded. The codeplug goes in one staged session when it fits the staging area.
The ID database goes in its own direct session, its header block first with the header erased and again last.
Blocks the radio refuses as out of range fall back to CPS sector writes; `tr.noFast` turns the protocol off.

The ID database is kept as records and written in the format the radio reads: format C when it lists
`IDDB_COMPACT`, else format N. A format N database read from a radio that reads C is offered for conversion; a format
C database written to a radio that doesn't is converted to N, with a warning when records don't fit.

## RadioID.net

RadioID.net's API sends no CORS headers. `radioid.js` tries a request directly, then through a public CORS proxy
(`PROXIES`), until RadioID allows the site's origin. The user's own API key (optional) is sent only on direct requests
(`X-API-Token`), never through a proxy, and is kept in the browser's `localStorage` with the user's choices. Pages
come 200 users at a time, one request after another. Larger selections use a `user.csv` the user downloads. No user
data is in the repository or on the site: `regions.js` holds only country and state names
(`site/rfoundrysite/radioid_regions.py`).

## Tests

`site/tests/codeplug.test.mjs` checks the decoder and encoder against the radio's own codeplug code: `fixtures.py`
builds `tests/host/cpsSim`, stores a populated codeplug, and records what the radio reads back (`--detail`). The JS
decode must match it, and the encode must store what the radio then reads. `cpcheck.test.mjs` is the codeplug
regression check: golden codeplugs of every mode against the radio's code in every build Crucible may ship
([cps-and-codeplug.md](cps-and-codeplug.md#regression-check)). `csv.test.mjs` covers the CSV round trips and
import problems; `sources.test.mjs` covers the RadioID parser, the API client against a fake `fetch` (the key never sent
through the proxy), templates and outputs. `chirp.test.mjs` covers the CHIRP CSV mapping, its round trip and what it
can't read, and the CHIRP image reader: a made-up image in the documented layout, other radios, cut short images and
receive-only channels. `qdmr.test.mjs` covers the YAML parser, the mapping, round trips and the converters; when
`dmrconf` (qdmr's command line tool) is installed it also encodes an exported file. Nothing reaches the network.

`simradios.test.mjs` runs the editor against simulated radios. `fixtures.py` builds `cpsSim` once per image of each
radio with a codeplug (`make -C tests/host sim-radio`), from a generated header: the board name, flash map and
codeplug base from `tools/boards.py`, the power levels from `radio_profiles()`, and the full build's features. The
radio side is the firmware's own CPS, codeplug and power view code. For each image the tests check:

| Test | What it checks |
|---|---|
| Identify | The radio and image found by name, the power levels read from the radio, fast protocol where the firmware has it |
| Write and read | One codeplug with every power step, FM, DMR, P25, NXDN and YSF: the radio runs each channel at the level the editor shows, and the editor reads the codeplug back unchanged |
| CPS only | The same codeplug through the older protocol |
| Small change | One block written, nothing changed outside the codeplug, the staging area and the journal |
| Cable pulled | A write cut off leaves every channel readable (unchanged where the radio stages a write), and the write done again succeeds |
| Radio Default | The radio's own power setting reaches the editor |

Two more tests move one codeplug from radio to radio and find a radio that reports an older name. What the simulation
can't show (USB and serial timing, the radio's screen, the transmitter's power) needs a check on the radio.
