<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->

# Voice prompts

The radio speaks key presses, menu items, values and callsigns from a voice pack: clips of recorded or synthesized
speech in one language, stored in the radio's data flash. The design record is ADR 011 (Crucible pull request #190).

## 1. Status

| Part | State |
|---|---|
| Pack format, reader, IMA ADPCM decoder (`core/voice`) | Written, host tested |
| Pack tool (`tools/voice_pack.py`): `build --tts wav:<folder>`, `check`, `say`, `decode` | Written, self-tested |
| The pack's flash area per board (7), the player on the beep path (8) | Written, host tested |
| Loading a pack over CPS-fast (area 1), `tools/cps_fast.py voice`, the radio's reload (7.1) | Written, host tested |
| The flasher's Voice prompts page (`tools/voice/index.html`, `voice-pack.js`, 7.1) | Written, tested against `cpsSim` |
| Phrase list (`core/ui/voice/phrases.txt`, 2.1), the sentence builder (9), the tool's `say` with the same rules | Written, host tested against each other |
| Voice catalogs for other languages, the `mutara:` and `kokoro` sources, callsign clip cutting | Not written |
| Settings, Say again and Say status, the debug link's `vprompt` view and RADIO op, About (10) | Written, host tested |
| Prompts the radio starts: channel, zone, mode and VFO changes, the scan stop, the caller; a key stops a prompt; DMR ducking (10.1) | Written, host tested |
| Prompts for menu titles, rows and values, the text slot (10.2) | Written, host tested |
| Prompts for typed text and the talk target; composed rows split into a phrase and a name (10.2, 10.3) | Written, host tested |

`CONFIG_VOICE_PROMPTS` is off by default ([build-config.md](../build-config.md)) and needs `CONFIG_BEEP`. With it on,
the firmware builds the reader, the decoder, the player, the sentence builder, the settings and the two key actions
(10), the prompts the radio starts by itself (10.1), the menus' prompts (10.2) and the prompts for typed text and the
talk target (10.3).

## 2. Keys

A prompt is named by a key, as translated text is: capital letters, digits and underscores, starting with a letter.
A prompt for text the screen shows uses that text's `TR` key (`SET_LABEL_VOICE_PROMPTS`). Speech with no screen text
uses a `VOICE_` key:

| Key | Speech |
|---|---|
| `VOICE_LETTER_<A-Z>_<POS>` | One letter. `<POS>` is `INITIAL`, `MEDIAL` or `FINAL`: its place in a spelled word |
| `VOICE_DIGIT_<0-9>_<POS>` | One digit, in the same three places |
| `VOICE_NATO_<A-Z>_<POS>` | One letter as the phonetic alphabet ("Kilo"), in the same three places |
| `VOICE_POINT`, `VOICE_MINUS` | The decimal point in a frequency; a negative number |
| `VOICE_MEGAHERTZ` | The unit after a typed frequency |
| `VOICE_WORD_<WORD>` | A word said as a word in a name ("REPEATER"). Aliases are more keys for the same clip ("RPT") |

The firmware and the pack name a clip by a 32-bit FNV-1a hash (offset basis 0x811C9DC5, prime 0x01000193). A `VOICE_`
key's clip is the hash of the key's ASCII.

A `TR` key's clip is the hash of the text the screen shows (`voice_text_hash`, `core/voice/voice_text.h`): the item's
stored label or value, or the title, never the drawn or cut text. An English-only build has no key to hash, and a
table of key hashes would cost flash in every build. Only what the draw adds or never says is left out:

| Left out | Why |
|---|---|
| The shorter text alternates (`TEXT_ALT_NEXT` ... `TEXT_ALT_CLOSE`, font.h) | The first alternate is the whole text |
| Spaces and font.h glyphs (0x80-0x88: an ellipsis, a dot, an arrow) at either end | Markers, not words. At the end, a byte that closes a three-byte UTF-8 character (a CJK catalog) is kept |
| Case: ASCII letters are folded to lower case | A title in title case and a row in sentence case say the same words |

The tool stores each `TR` key's clip under the hash of its English, as the radio stores it (one byte a character), and
in a translated pack also under the hash of the key's translation in that language: an alias, so the radio finds the
clip by the text it shows in either. Keys with the same English share the English entry, and each translation keeps
its own clip. Two keys translated the same with different English share the translation's alias: the first key's clip
says both. `voice_pack.py build` notes that for the pack's language, and `voice_pack.py collisions` for every catalog,
as an info line. An alias equal to another entry's hash is left out. The tool refuses two keys with one hash. A key
the pack lacks is skipped, so a pack from a newer phrase list plays on older firmware, and the reverse.

### 2.1 Phrase list

`core/ui/voice/phrases.txt` names every key a pack holds. One line per key; a line starting with `#` is a comment.

```
<level> <KEY> [say="<speech>"] [alias="<WORD> ..."]
```

| Field | Meaning |
|---|---|
| level | The Voice prompts level, 1 to 3, that first speaks the key |
| `KEY` | A `TR` key (the speech is its English) or a `VOICE_` key |
| `say` | The English speech. Required on a `VOICE_` key; on a `TR` key, where it must be said differently ("C T C S S") |
| `alias` | On a `VOICE_WORD_` key only: other spellings of the word, capital letters only. The tool stores the clip once and adds an index entry `VOICE_WORD_<ALIAS>` for each |

The tool refuses a malformed line, a key or alias listed twice, and two keys with one hash, naming the line. The
0.10.0 list has the letters, digits and phonetic words in three places, the point, minus, megahertz, watts, milliwatts and 29 name
words. It has no whole numbers 10 to 100: numbers are read digit by digit (ADR 011, "Size of the English pack").

## 3. Codec

IMA ADPCM, 4 bits a sample, 8 kHz mono: 4,000 bytes a second. The step and index tables are the IMA/DVI ones
(IMA Digital Audio Focus and Technical Working Groups, 1992). Each clip begins with a 4-byte header:

| Byte | Field |
|---|---|
| 0-1 | Predictor, signed 16-bit: the sample before the first code |
| 2 | Step index, 0 to 88. A larger value is held at 88 |
| 3 | Reserved, 0 |

The codes follow, two to a byte, the low nibble first. Each clip starts from its own state, so clips decode alone and
join with no state carried over. A code `c` with step `s` changes the predictor by `(s >> 3) + (c&4 ? s : 0) +
(c&2 ? s >> 1 : 0) + (c&1 ? s >> 2 : 0)`, negated when `c&8`, clamped to 16 bits. The decoder holds 3 bytes of state.

The tool encodes with a trellis: it keeps the best few paths by squared error and tries each path's plain code and
its neighbors. The output is a normal IMA stream. On the self-test's synthesized vowel the trellis gains about 2 dB SNR
over the plain encoder.

## 4. Pack format

One file, `.cvp`, little-endian. Its size is at most 768 KB (786,432 bytes), the smallest area a board gives a pack.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | Magic `CVP1` |
| 4 | 1 | Format version: 1 |
| 5 | 1 | Codec: 1 (IMA ADPCM 4-bit) |
| 6 | 2 | Sample rate: 8000 |
| 8 | 8 | Language tag (BCP 47), NUL padded |
| 16 | 4 | Pack version, `YYYYMMDDn` |
| 20 | 4 | Clip count |
| 24 | 4 | Index offset: 96 |
| 28 | 4 | Index size: 12 x clip count |
| 32 | 4 | Data offset: index offset + index size |
| 36 | 4 | Data size |
| 40 | 4 | Total size: data offset + data size |
| 44 | 2 | Gap between spelled symbols, ms (70 by default) |
| 46 | 2 | Reserved, 0 |
| 48 | 4 | CRC-32 of bytes 64 to the total size |
| 52 | 8 | Reserved, 0 |
| 60 | 4 | CRC-32 of bytes 0 to 59 |
| 64 | 32 | Name: the voice and its source, UTF-8, NUL padded |
| 96 | 12 x n | Index |
| | | Data: the clips, back to back |

An index entry is the key hash (u32), the clip's offset in the data (u32), its length with its header (u24) and flags
(u8, 0). Entries are sorted by hash, with no two alike. The CRC is CRC-32 (IEEE 802.3, reflected), as
`storage_crc32` and Python's `zlib.crc32`.

## 5. Reader

`core/voice/voice_pack.c` reads a pack in place through a read callback: no table in RAM.

| Call | Does |
|---|---|
| `voice_pack_open` | Checks the magic, the header CRC, the format, codec and rate, and the layout: the index at 96, its size 12 per clip, the data right after it, the total at most the area's size. Overflow-safe |
| `voice_pack_verify` | The body CRC, read 40 bytes at a time. A load checks it once; a start needs only the header |
| `voice_pack_find` | Binary search of the index read from the pack: at most `ceil(log2(n + 1))` reads of 12 bytes. An entry pointing outside the data is not found |
| `voice_clip_begin`, `voice_clip_read` | Decode a clip in blocks of up to 80 samples a read. A read error ends the clip, so the player plays silence, never old samples |

| Result | Meaning |
|---|---|
| `VOICE_PACK_NONE` | No magic: the area is erased or holds no pack |
| `VOICE_PACK_BAD_HEADER` | The header CRC fails |
| `VOICE_PACK_BAD_FORMAT` | A format, codec or rate this firmware does not know |
| `VOICE_PACK_BAD_LAYOUT` | The index or data out of place, or the pack larger than its area |
| `VOICE_PACK_BAD_BODY` | The body CRC fails |
| `VOICE_PACK_READ` | The read callback failed |

A pack that fails to open or verify is not used: prompts are off and beeps play as before.

## 6. Tool

`tools/voice_pack.py`, standard library only (NumPy speeds up resampling when installed).

| Command | Does |
|---|---|
| `build --tts wav:<folder> --lang <tag> --name <text> --out <file>` | One WAV per key, named `<KEY>.wav` (16-bit PCM, any rate, stereo mixed to mono). Each clip: resampled to 8 kHz behind a 3.4 kHz low-pass, trimmed to 5 ms past its first and last sample above -45 dBFS, faded over 5 ms at each end, set to -20 dBFS RMS over its voiced part with peaks at most 29,000, trellis-encoded. Fails above 768 KB, on a key that is not a key, or on two keys with one hash. Warns about a listed key with no WAV and a WAV not in the phrase list (2.1), and adds each word's aliases; identical clips are stored once. `--trellis 0` is the plain encoder; `--gap-ms` sets the header's gap; `--phrases` takes another list |
| `check <file>` | Every check the firmware makes, plus a sorted index and clips inside the data; prints the fields and the phrase list's keys the pack lacks |
| `say <file> "<text>"` | A sentence as the radio plays it (9): a name by default, every token spelled with `--spell`, letters as the phonetic alphabet with `--phonetic`. A token with an underscore is that key. Writes a WAV; names a missing clip |
| `phrases` | The phrase list: each key's level, its English and its aliases |
| `decode <file> <KEY>` | One clip to a WAV |
| `--self-test` | The decoder's edges, both encoders, the low-pass, trimming, a pack round trip, `say` and spelling, aliases, the tree's phrase list, damage and refusals |

The encoder's arithmetic is the firmware decoder's. `tests/host/voicePackTest.c` decodes the pack the tool builds from
synthesized WAVs (`voice_pack.py fixture`) with `core/voice` and compares each clip with the tool's decode, sample for
sample. It also runs the sentence builder on each case of `voice_pack.py say-fixture` (a pack with some clips left out,
so the fallbacks run) and checks it queues the clips the tool picks. No recording is committed (AGENTS.md rule 2): the fixture's WAVs are made at test time.

## 7. Flash area

A board gives the pack an area in its data flash: `hal_flash_map_t` `voice_addr` and `voice_size`, both 0 (no area)
by default and with the switch off. The pack is read in place from there.

| Board's data flash | Area | Size |
|---|---|---|
| 16 MB SPI NOR, the top 768 KB unused before | 0xF40000-0xFFFFFF | 768 KB |
| 16 MB SPI NOR, the megabyte below the native codeplug reserved | 0xE00000-0xEFFFFF | 1 MB |
| 16 MB SPI NOR, that megabyte in the open-firmware room | 0xE00000-0xEFFFFF; `openfw_end` lowered from 0xF00000 to 0xE00000 | 1 MB |
| SPI NAND | None yet: `BOARD_NOT_WRITTEN` until a block range is checked unused | |

Which radio has which row is on its hardware page and in [the feature matrix](../feature-matrix.md).

- **Checks.** `storage_voice_size` gives the area's size only when it is whole sectors, inside the detected chip and
  clear of every other area; else 0, and no pack is read. `hal_flash_map_end` counts the area, so a chip too small for
  the map gets none. `storage_staging_size` refuses a staging area over it. `tools/boards.py check` refuses an area
  past the board's `[flash] backup spi_size` and two areas that overlap.
- **A smaller ID database room.** Where the area takes the top of the open-firmware room, a DMR ID database stored
  past the new `openfw_end` is not used. `dmr_iddb_too_big` reports it, and the debug link's `iddb.too_big=1`
  ([debuglink.md](debuglink.md) section 9) names the cause. The radio then has no database, as with none stored. The
  board registry gives the Codeplug Editor the smaller end for every build of such a board.

### 7.1 Loading a pack

A pack loads over the debug link's CODEPLUG command, area 1 ([cps-fast.md](cps-fast.md) 3.7), while the radio runs.
No restart. A build with `CONFIG_CPS_FAST` and the switch lists `VOICE_PACK` in VERSION's `features=`
([debuglink.md](debuglink.md) 3.1); INFO gives the area's size.

| Step | Who | What |
|---|---|---|
| 1 | Host | Checks the file as `voice_pack.py check` does and its size against INFO's area size |
| 2 | Host | SUMS over the pack's blocks, the last one padded with 0xFF; READ of the header block, compared by its bytes (cps-fast.md 3.7 says why) |
| 3 | Host | A direct session of area 1: the blocks that differ, then the header block. Nothing differs: no session |
| 4 | Radio | At the first write, erases the header block, then closes the pack (`voice_area.h`: the count goes odd) |
| 5 | Radio | At the session's end (COMMIT, ABORT, the 10 s time-out): the count goes even; the radio task opens the pack and checks its body CRC (`voice_play_load(true)`) |
| 6 | Radio | A good pack with Voice prompts Off turns them on at 1 and saves it: whoever loads a pack wants to hear it. A level already set stays |
| 7 | Host | SUMS and the header block again, against the file |

- Blocks past the pack's end are left as they are: the header's total size bounds what the radio reads.
- A cut load, a damaged pack or an abort leaves no pack: prompts are off and beeps play, as with none.
- The body check reads the whole pack once, in the radio task, after the session. It runs while the user is at the
  computer, not during a call.
- `tools/cps_fast.py voice <file>` does steps 1 to 3 and 7. The flasher's page does the same in the browser.

The site's Voice prompts page (`site/templates/voice_pack.html`, `static/js/voicetool.js`):

| Part | What |
|---|---|
| Source | A `.cvp` file the user picks, or a pack from the site's list when the page's root has `data-packs` (a JSON file `{packs: [{file, lang, name, version, size, sha256}]}`, files relative to it; a site build may add more keys, such as the release; the page checks each download's SHA-256). No list: the file picker alone |
| Check | `voice-pack.js` `checkPack`: the magic, both CRCs, the format and codec, and the index's place and size, as the radio checks them. The page shows the language, version, clip count and size |
| Radio | Web Serial; the VERSION reply must list `VOICE_PACK`, then CPS-fast INFO gives the area's size |
| Load | `loadPack`: steps 1 to 3 and 7 above, the header block compared by its bytes and sent last. A failed write sends ABORT. Nothing differs: nothing is written, and the page says the radio has that pack |

- The pack goes from the browser to the radio only; the page sends nothing to a server.
- Tests: `site/tests/voice-pack.test.mjs` loads packs from `voice_pack.py` into `cpsSim` through `fastlink.js`: the
  first load, a second that moves nothing, a new version that moves the header block only, the header block last, a
  failed write that aborts and leaves no pack, and a pack too big or a radio with no area refused before a byte is sent.
- Tests: `cpsFastTestVoice` (the area, the header first, an abort, a power cut, a radio without an area),
  `cpsFastClientTest.py` (a tool-made pack against `cpsSim`: the first load, nothing to do the second time, a new
  version moves the header block only), `radioFeaturesTestVoice` `test_voice_area_load` (closed while written,
  opened after, Off to 1 and saved, a set level kept, a damaged pack left off).

## 8. Player

`core/voice/voice_play.c`, in the radio task, as `beep_service`.

| Call | Does |
|---|---|
| `voice_play_load` | Opens the pack in the board's area (header only; `verify` adds the body CRC, after a pack is written) |
| `voice_say_begin`, `voice_say_key`, `voice_say_start` | A sentence of up to 32 clips. A key the pack lacks is skipped and counted (`voice_say_missed`, for one beep). A clip past 32 is dropped. Start plays at a beep level 1 to 100 |
| `voice_say_try` | Adds a clip only if the pack has it, without counting a miss: for a caller with a fallback |
| `voice_service` | Every radio poll: decodes into a ring of two 20 ms blocks (640 bytes), one clip header and 80-byte reads at a time |
| `voice_stop` | Stops at the next block. The radio task calls it while PTT is pressed or the radio transmits |

The audio side plays the ring through `beep_play_pcm`, a PCM source on the beep path: the same streams (its own, or
mixed into the DMR voice stream), lead-in, speaker route and microphone echo rules as a tone. Level 100 plays the
source at about half of full scale, as a tone of that level. Mixed into the DMR voice stream, the stream under it plays
at a quarter (-12 dB) while the prompt plays; a tone beep leaves it as it is. A block the radio task has not filled plays as silence
and is counted (`underruns`). The pack's gap separates clips.

## 9. Sentences

`core/voice/voice_say.c` turns text and numbers into keys and adds them to the player's queue, between
`voice_say_begin` and `voice_say_start`. It builds each key's hash byte by byte, so it holds no key strings. The
tool's `say` follows the same rules.

| Call | Says |
|---|---|
| `voice_say_spell(text, phonetic)` | Each space-separated token spelled: callsigns, typed text |
| `voice_say_name(text, phonetic)` | A channel, zone or talkgroup name. Its words break at spaces and `-` `/` `_`. A word of letters only, at most 24, that the pack has as `VOICE_WORD_<WORD>` is said as a word; any other is spelled |
| `voice_say_number(n)` | Digit by digit, `VOICE_MINUS` first when negative |
| `voice_say_freq(hz, unit)` | Megahertz digit by digit with `VOICE_POINT`, the fraction's trailing zeros dropped with one digit kept (146.940 MHz is "1 4 6 point 9 4"), `VOICE_MEGAHERTZ` after when `unit` |
| `voice_say_status(name, hz, mode, battery, phonetic)` | Say status (10): the channel name, or the VFO frequency with the unit; the mode spelled, never phonetic ("D M R"); then `VOICE_BATTERY`, the percentage and `VOICE_PERCENT` when the radio has a battery |

Spelling takes the ASCII letters, digits and points of a token, case ignored; other characters are skipped. Each
symbol takes the clip for its place among the token's symbols: the first initial, the last final, the rest medial, a
lone symbol final. A point counts as a place.

A symbol tries, in order: its place's clip, the medial clip, the plain key (`VOICE_LETTER_K`). With `phonetic`, a
letter tries the three `VOICE_NATO_` keys first, then the letter's. A symbol with none of them is skipped and counted
once. A pack made for an older phrase list therefore still speaks what it can.

## 10. Settings and requests

| Setting | Values | Store |
|---|---|---|
| Settings > Sound > Voice prompts | Off, 1, 2, 3: how much the UI speaks (2.1's levels) | `settings_t.fm_flags` bits 2-3 (`settings_voice_flags`) |
| Settings > Sound > Callsigns | Letters, Phonetic: how a callsign or name is spelled | `fm_flags` bit 4 |

Both are bits 2-4 of `fm_flags` (byte 463 of page 1), read through `settings_voice_flags`. A record from before reads 0: Off, Letters. A
release before them drops the bits and keeps the FM flags
([settings-store.md](settings-store.md)). A build without the switch keeps the old Voice prompts row, which says the
build lacks them.

The radio task does all the work. The UI and the debug link post `RREQ_SAY` (`radio_req_say`) and return:

| Request | Does |
|---|---|
| Say again | Plays the last sentence again. While a sentence plays, stops it |
| Say status | `voice_say_status` for the channel or VFO shown |
| A key (debug link only) | One clip by its hash |

An explicit request speaks at every Voice prompts level, Off included: the user asked. Nothing speaks while PTT is
pressed or the radio transmits. A sentence the pack has none of, or no pack, sounds the error beep.

Say again and Say status are key functions 33 and 34 (`KEYFN_SAY_AGAIN`, `KEYFN_SAY_STATUS`) for a press or a long
press of any assignable key, and a long press of SK3 is Say status. A build without the switch refuses both functions.
There is no power-on key for voice prompts: no key is free at power-on on every radio, so a blind user turns them on
in Settings or with a key function set in the codeplug.

The pack loads, header only, when the radio task starts. About shows its language and version ("Voice pack: en
202612031", or none). The debug link's `vprompt` view, its RADIO op 120 and the support info's `voice.*` keys show the
rest ([debuglink.md](debuglink.md)).

### 10.1 Prompts the radio starts

The radio task speaks these by itself, at the Voice prompts level set. Off speaks none.

| Event | Level 1 | Level 2 | Level 3 |
|---|---|---|---|
| A request moves the radio to another channel (step, position, zone) | The channel's number in its zone | The zone's name if the zone changed, then the channel's name | As level 2 |
| A request moves the VFO or turns it on or off | Nothing in the VFO; the channel's number when leaving it | The VFO frequency, or the channel's name when leaving it | As level 2 |
| A mode change on the same channel | The mode's letters ("D M R") | As level 1 | As level 1 |
| A scan stops on a channel | Nothing | The channel's name, or the VFO frequency | As level 2 |
| A received call ends (DMR, P25, NXDN, YSF, M17) | Nothing | Nothing | The caller |

A "request that moves the radio" is one that retunes (`RQ_RETUNES`): the same requests that end a scan. The radio
compares the zone, the position, the VFO and its frequency and the mode before and after it; a request that changes
none says nothing. A name speaks as words the pack has and the rest spelled (9).

The caller is, in order: the DMR talker alias, the contact's name or the DMR ID database's text, YSF's or M17's
callsign; else the caller's ID as digits. A first word of 3 to 8 letters and digits, with both, is a callsign and is
spelled ("KF8S Dave" says "K F 8 S"); other text speaks as a name.

The scan stop and the caller wait until nothing is heard or sent, no beep plays and no prompt plays. The scan stop is
dropped when the scan leaves the channel first, or the user moves the radio. Either is dropped 30 s after its event
(`RADIO_SAY_DUE_MS`). When both wait, the channel speaks first.

A new key stops the prompt playing: every key press, long press or encoder step except PTT, Monitor, Monitor (hold), Say
again and Say status. The UI sets the player's stop flag (`ui_svc_say_stop`), with no request. A key that moves the
radio then starts its own prompt.

### 10.2 Menus

After a key, the UI's next tick looks at the list screen shown (`say_screen`, `core/ui/ui_app.c`) and says what the
key changed, at any Voice prompts level but Off:

| Change | Said |
|---|---|
| Another screen | Its title, then the focused row's label and value |
| Another row | Its label and value |
| The same row, another value | The value |

A screen that draws itself (no list) says nothing. The radio reads the level from a mirror it keeps
(`voice_text_level`), so the UI takes no copy of the settings.

| Part | Spoken as |
|---|---|
| Title, a menu row's label (`VOICE_PART_PHRASE`) | Its clip. Else the longest start that ends at a word and has a clip, then the rest as a name ("Talk to" + "TG 91"). Else, if it starts with a number, as a value. Else nothing |
| A row's value (`VOICE_PART_VALUE`) | Its clip. Else its number digit by digit, then its unit: a `VOICE_` key for a unit with no screen text (`%`, `W`, `mW`), else the unit's clip ("s", "dBFS"). Else nothing |
| A data list's row: a channel, a contact, a zone, a message, a call (`VOICE_PART_NAME`) | As a name (9): words the pack has, the rest spelled. Its value is not said |

A data list filters or finds by name (`SF_FILTER`, `SF_FIND`), or has a talk target and no numbered rows. A miss is
silent and counts in `vprompt.missing`: a menu row is never spelled, and no error beep sounds. Spelling is for names,
callsigns and typed text. A composed row (a fixed text, then a name) says its fixed text's clip and the name; the
start is found word by word from the longest (`voice_text_head`), so a row with no start the pack has stays a miss.

**The text slot.** The UI hands the radio task the sentence in one static slot in `core/voice` (`voice_text_t`: 4
parts of 44 bytes, each with its kind), so no copy lands on either task's stack. It is a sequence lock with one writer:

1. The UI marks the seq odd (`voice_text_begin`), writes the parts in place, then stores the seq even with a release
   barrier (`voice_text_commit`).
2. It posts `RREQ_SAY` with `RADIO_SAY_TEXT` and the seq in `arg2`. This extends Say again's request; it is not a
   second mechanism.
3. The radio task checks the seq, copies the slot, then checks the seq again (`voice_text_take`). A seq that changed
   means a newer sentence: this copy is torn or old, and is dropped. The newer one has its own request.

**Coverage.** `uiFlowTestVoice`, given the English pack's hashes (`voice_pack.py tr-fixture ALL`), crawls the menus,
goes down every list and checks every title, row and value said has a clip. A text built at run time with no text a
pack could hold is listed in the test as silent by choice: messages and their ages, canned messages, and codeplug names
shown as a setting's value. The crawl scores a composed row as the radio says it, by its longest start.

### 10.3 Typed text and the talk target

After a key, the same tick (`say_screen`) looks at the text the key typed into: the text editor's (a name, a message,
a callsign), Find's or a filtered list's keys, or the VFO entry's digits.

| Change | Said (any level but Off) |
|---|---|
| The text editor opens | Its field ("Name"), then the text in it as a name |
| One more character | The character, spelled |
| The last character changed (the keypad's next letter, Up or Down) | The new character |
| One fewer character | The character deleted |

A character with no clip (a space, a sign, a Chinese character) says nothing. On a filtered list or Find, the
character comes first, then the row the filter moved to (10.2). The first digit typed on Home opens Find: Find's title
and its first row are said, not the digit.

At level 2 and up, setting the talk target says the toast's words and the target as a name ("Talking to" + "TG
3100"): from the actions, from Find, with Up or Down on Home, or Back to the channel's own ("Default:"). The UI writes
the slot where it shows the toast (`say_target`).

