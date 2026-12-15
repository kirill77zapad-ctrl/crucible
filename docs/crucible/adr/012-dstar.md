<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->

# 012. D-STAR DV: a new air mode on core/air, voice on the in-tree 2400 bit/s MBE codec, the fork's engine ported

| | |
|---|---|
| Status | Accepted (2026-12-04, KF8S), revision 2 (D-STAR deferred) |
| Date | 2026-12-03 |
| Target | 0.8.0 |
| Decides | Which radios run D-STAR DV and how, the voice codec, what comes from DM32-nxdn-p25 and what we write, the channel kind and codeplug fields, the Codeplug Editor, the switch and its flash, routing without our hotspot, and the tests |

D-STAR is a registered trademark of Icom Incorporated. Crucible is not affiliated with or endorsed by Icom.

## Context

The owner asked for D-STAR in 0.8.0 and moved the later releases up one to make room (2026-12-03). The GPL fork
[DM32-nxdn-p25](https://github.com/donttellmeimcute/DM32-nxdn-p25) has it, in commits d27d4123..c15fa152.

### 1. What the fork has

The fork is a set of patches that its build applies to a pinned RadioFoundry commit (e89121e9), plus a copied
directory: `src/dstar/` (about 1,800 lines of C and a 908-line table header) becomes `core/dstar/`; about 19
`integration/current/dstar*.patch` files hook it into the core. It runs on the DM-32 only (`CONFIG_DSTAR ?= y` in that
board's `config.mk`), but the code itself is generic.

| Part | State in the fork | Files |
|---|---|---|
| DV voice, receive and transmit, simplex, VFO and channels | Done | `radio_dstar.c`, `dv_engine.c` |
| Header: flags, RPT2, RPT1, UR, MY, suffix, CRC; its convolutional FEC, interleave and scrambler (JARL spec 4.1, 6, appendices 1-2) | Done | `dv_frame.c` |
| Voice frame FEC: Golay (24) and (23) and the C1 mask | Done, on RadioFoundry's `dmr/ambe` FEC; bit order checked against DSD | `ambe_wire.c` |
| Frame sync, end pattern, late entry from the header in slow data | Done; tolerant of bit errors at sync and end (6595818, 9089f81) | `dv_stream.c` |
| Slow-data text message, 20 characters | Done (1b0725e) | `dv_frame.c` |
| D-PRS (GPS-A) | Sent at PTT; received GPS-A and NMEA RMC/GGA (c15fa15) | `dv_data.c` |
| Routing | UR, RPT1, RPT2 per channel, for an outside hotspot or repeater. No link or unlink commands: the user types UR ("CQCQCQ" by default) | `dstar_codeplug.c` |
| MY callsign | The codeplug's radio name | `radio_dstar.c` `tx_prepare` |
| UI | Quick > Mode, the channel editor, Tools > D-STAR RX (last caller, text, position, distance) | patches |
| Codeplug Editor | `mode_dstar.js`, kind **9**, CSV, tests | `dstar-channels.patch` |
| Squelch code, DD mode, fast data, the radio as a D-STAR hotspot | Absent | |
| Voice codec | Its own fixed-point AMBE 2400: decoder from mbelib's tables, encoder its own on `core/mbe` | `ambe2400.c` (ISC), `ambe2400_tables.h` (ISC, mbelib) |

**On air (fork's notes, 2026-12-01):** text sent from the DM-32 was received on two Icom handhelds. Not yet checked:
over-the-air receive, D-PRS, more Icom models, a hotspot both ways, deviation and occupied bandwidth, a listening
test. BER is simulated only.

**Tests:** host tests for the frame, stream, slow data and a modeled GMSK discriminator; radio core and UI flow
tests through patches; two interop checks that gate the fork's releases: a replay through MMDVM's D-STAR receiver,
and a decode with DSD-FME. No HIL test.

**Size:** the fork's full DM-32 build with D-STAR is 823,992 B of flash with 1,416 B of RAM free, after it dropped the
HTTP server and the single frequency repeater. D-STAR alone was not measured.

**Licenses:** GPL-3.0-or-later, "Copyright (c) 2026 lyra XE1POC" on the D-STAR files; ISC on the codec files, with the
mbelib notice (2010); DSD's ISC notice inside `ambe_wire.c`. The commits are by "donttellmeimcute".

### 2. Crucible's radios and the air layer

Every Crucible radio already runs P25, NXDN, YSF and M17 through `core/air` ([air-interface.md](../../spec/air-interface.md)):
the soft modem receives from an 8 kHz copy of the FM discriminator, and the chip transmits through its own DMR pulse
path (root raised cosine, roll-off 0.2, fitted as `AIR_FIT_SHAPE_APPROX`). M17 ships that way.

| Radio | Chip | Receive | Transmit | D-STAR fit |
|---|---|---|---|---|
| DM-1701, MD-UV380, MD-9600 | HR_C6000 | soft modem on the FM copy (0-3400 Hz). The chip's correlator can't: it needs 1700-2900 Hz outer deviation and a sync within 1728 symbols; D-STAR has about 1200 Hz and 2016 bits | chip, 2 or 4 levels at 4800 symbols/s, deviation scaling checked 1050-2400 Hz | Plausible: the same path as NXDN |
| DM-32, DM-36, DB25-D | HR_C7000 | soft modem (0-3000 Hz copy, not measured) | chip, about 100-6000 Hz | Plausible; on the DM-32, Icom radios received the fork's transmissions |

- `hal_air.h` already has 2-level symbols, `AIR_SHAPE_GAUSS` and a BT field. The soft modem takes 2 levels when the
  copy's band reaches 0.55 x the symbol rate (2640 Hz for 4800) and its low edge is under rate/20 (240 Hz). Host
  tests cover 2 levels.
- Nothing in the tree is GMSK yet. Transmit is binary FM with an RRC 0.2 pulse, not a Gaussian one: the interop risk
  is with Icom and MMDVM receivers, and the fork's first on-air result says it works on the HR_C7000.
- D-STAR coasts 2016 symbols (420 ms) between syncs, longer than any current mode (P25 864). The soft modem holds
  timing between syncs; with crystal clocks that is fine, but a missed sync means 840 ms on held timing.
- `core/fec` has only K=5 convolutional code; the header needs K=3, rate 1/2.

### 3. The codec

D-STAR voice is first-generation AMBE at 2400 bit/s, 3600 with FEC, not DMR's AMBE+2 (3600x2450).

- The user-supplied codec (`codecs/`, the `_codec.bin`) is the stock firmware's AMBE+2. `hal_vocoder.h` is fixed to
  3600x2450 and has no rate parameter. Whether the stock code has the older mode is unknown and unlikely.
- **RadioFoundry already has a D-STAR codec in the tree**: `core/mbe/mbe2400*.c` ([mbe-2400.md](../../spec/mbe-2400.md)),
  a 2400 bit/s MBE encoder and decoder "compatible with D-STAR's voice frames" (frame, Golay FEC, whitening,
  interleave), host tested, untested on air. Switch `CONFIG_MBE2400`, off; no mode uses it; about 6 KB on the MBE
  core P25 already builds. MIT, with mbelib's codebooks under ISC (`core/mbe/THIRD_PARTY`).
- So D-STAR needs **no user-supplied file** and runs on every radio, as YSF VW does on P25's IMBE (ADR 005).
- **mutara-codecs** (the owner's private codec library, GPL-3.0-or-later) has a D-STAR AMBE encoder and decoder,
  `codecs/ambe_dstar`, that the owner rates highly. The owner confirms it "was written from the spec, clean room", so
  its code may come into Crucible (GPL-3.0-or-later, its SPDX lines kept, credited in CREDITS.md in the same commit).
  As it is, it does not fit the radios: about 13.7k lines and at least 128 KB of stack per stream. On the host it is
  the quality reference and the source of test vectors (Decision 3, 8).

### 4. Flash and RAM

Application images from a recent branch build (approximate):

| Radio | Image / region | Free |
|---|---|---|
| DM-1701 | 652,456 / 737,280 B | about 85 KB |
| MD-UV380 | 653,736 / 737,280 B | about 84 KB |
| MD-9600 | 630,000 / 737,280 B | about 107 KB |
| DM-32 | 754,264 / 901,120 B | about 147 KB |
| DM-36 | not built; same region as the DM-32 | about the DM-32's |
| DB25-D | 720,284 / 897,024 B | about 177 KB |

RAM is the tighter limit on the STM32F4 radios: after YSF VW and M17, 4,096 B were left above the 24,576 B CCM floor
(ADR 006). Crucible already turned off SNMP, USRP, rigctl, mDNS and TFTP there for M17.

### 5. Codeplug

A channel's mode is a kind byte in its tag (key 0x0400 + channel - 1) with a parameter block of up to 64 bytes; a
kind's radio-wide record is key 0x0A00 + kind ([channel-modes.md](../../spec/channel-modes.md)). Kind **9** is
"D-STAR" in the Open25/DM32 fork's editor; ours treats a kind 9 tag as a sign of that editor (channel-modes.md 2.5).
The fork's block is UR, RPT1, RPT2, 8 characters each (24 bytes); its TX message is the radio-wide record of the kind.

### 6. Hotspot

`core/hotspot/mmdvm.h` has the D-STAR protocol numbers only; `mmdvm.c` refuses every D-STAR command. `CONFIG_HOTSPOT`
is off in Crucible.

## Decision

### 1. Scope for 0.8.0

D-STAR DV voice, simplex and through a repeater or an outside hotspot, on all six radios: the header, voice with its
FEC, late entry, the slow-data text message, and D-PRS position. Not in 0.8.0: DD mode, fast data, squelch codes,
link and unlink as a menu, the radio as a D-STAR hotspot.

**Staging (decided by the owner, 2026-12-03): receive first.**

| Stage | What | Ships |
|---|---|---|
| 1 | Receive on every radio: voice, the header's callsigns, slow-data text, D-PRS shown | 0.8.0 |
| 2 | Transmit: voice, header, slow-data text, D-PRS | After the owner checks receive against the owner's ID-52 and TH-D75, and both decode our voice cleanly. In 0.8.0 only if it passes in time |

Stage 1 is the lowest risk and settles RAM early. It needs only the decoder, so the codec choice (Decision 3, A or B)
waits for the encoder until stage 2.

### 2. A new air mode on core/air

- A profile in the mode: 4800 symbols/s, 2 levels, `AIR_SHAPE_GAUSS` BT 0.5, ±1200 Hz, 12.5 kHz channel, the frame
  sync and end patterns. Receive on the soft modem, transmit through the chip, as M17. No board code but the tap's
  measured band.
- A K=3, rate 1/2 convolutional code in `core/fec` beside K=5, with a Viterbi decoder, for the header.
- A mode is offered on a radio only when `air_session_fit()` accepts the profile, as the fork does.

### 3. Voice on `core/mbe/mbe2400`

- `CONFIG_DSTAR` turns on `CONFIG_MBE2400`. The working memory is the MBE core's, borrowed as P25 and YSF VW borrow it
  (the HR_C7000's vocoder lend; P25's block on the STM32F4 radios). Only one voice mode runs at a time.
- The fork's `ambe2400.c` is not taken: upstream's codec is the same frame, MIT, maintained upstream, and already
  in our tree. Before the code lands, a host check decodes the same frames with both and with mbelib's reference
  (the fork's cross-check method), and with mutara-codecs' `ambe_dstar` as the quality reference: the difference
  measured on the same speech and the same frames, and a listening test. If upstream's encoder is clearly worse on the
  fork's test voices, the fork's encoder (ISC) comes in instead, credited.
- **The radio codec is decided with numbers**, after the host cross-check. Stage 1 needs only the decoder; the
  encoder's choice is made for stage 2:

  | Option | What | When |
  |---|---|---|
  | A (default) | Upstream's `mbe2400`, its encoder improved with `ambe_dstar`'s analysis (pitch, voiced/unvoiced), one change at a time, each measured on the host | Unless B measures clearly better and fits |
  | B | A slimmed `ambe_dstar`: its state cut to a few KB, with no 128 KB stack | If the numbers say so and it fits each radio's RAM beside the MBE core's lend |

  Code taken from `ambe_dstar` keeps its GPL-3.0-or-later SPDX and copyright lines and is credited in CREDITS.md in
  the same commit ([AGENTS.md](../../../AGENTS.md) rule 1).

### 4. What comes from the fork, and what we write

Port, not merge: the fork is patches on an old RadioFoundry commit.

| Take (GPL-3.0-or-later, headers kept, credited) | Write |
|---|---|
| `dv_frame.c`: header, its FEC, interleave, scrambler, slow-data header | The air profile and its fit on both chip families |
| `dv_stream.c`: sync, end, late entry, error tolerance | The K=3 code in `core/fec`, shared, with host tests |
| `ambe_wire.c`: the voice frame's bit order onto `mbe2400` | The radio core glue on Crucible's current `radio_sm.c` (the fork's hunks are against an old one) |
| `dv_data.c`: D-PRS build and parse, on `core/aprs` formats | The UI on Crucible's screens: Home's call screen (ADR 009's shared `draw_air_call`), the quick menu, My radio |
| `dstar_codeplug.c`: the route block | The Codeplug Editor module on our editor, from the fork's `mode_dstar.js` |
| The fork's host tests and its MMDVM and DSD-FME replay checks | The spec `docs/spec/dstar.md`, the user guide, the STE pages |

The fork's `docs/dstar-experimental.md` names a radio; its facts go to our spec in generic words (AGENTS.md rule 4).
CREDITS.md names DM32-nxdn-p25, lyra XE1POC, mbelib and DSD in the same commit.

### 5. Channel kind and codeplug fields

- **Kind 9**, as the fork's editor, with the fork's block: UR, RPT1, RPT2, 8 characters each, space padded (24 bytes).
  The same as ADR 006 did for M17's kind 7: the fork's codeplugs read correctly in ours. Kind 9 leaves the list of
  that editor's signs (channel-modes.md 2.5 says so). Each upstream sync checks that upstream has not taken 9.
- **Radio-wide record** (key 0x0A00 + 9): MY (8 characters), suffix (4), the TX message (20). MY is its own field,
  not the radio name: Settings > My radio gets a D-STAR callsign row beside YSF and M17. Empty MY refuses PTT with
  "Set a D-STAR callsign".
- **D-PRS on PTT**: a radio setting, off by default.
- **Codeplug Editor:** the kind, its form (UR with a pick list: CQCQCQ, echo "       E", unlink "       U", link
  "REF001CL" as a typed example; RPT1 and RPT2), CSV columns, and the My radio fields. Offered only for radios whose
  features include `DSTAR`.

### 6. Routing without our hotspot

The radio speaks to an outside hotspot or repeater by its routes: simplex (RPT1 and RPT2 "DIRECT"), a repeater
(RPT1 = its callsign and module, RPT2 = its gateway "G"), a hotspot (the same with the hotspot's callsign). Link and
unlink are UR values in a channel. The MMDVM hotspot stays off and does not learn D-STAR in 0.8.0.

### 7. The switch and its cost

`CONFIG_DSTAR` in `config/features.mk` and `core/config.h`, needs `CONFIG_P25` (the MBE core) and turns on
`CONFIG_MBE2400`. On in `config/crucible.mk`, added to crucible.toml `[ci] matrix` so CI builds it off. Estimated:
6 KB codec + 12-18 KB mode (NXDN is 12 KB) = **18-24 KB of flash** per radio; the engine's state in the air engines'
shared union, no new block. The tightest radios are the DM-1701 and the MD-UV380 (about 84 KB free), and RAM there:
the engine must fit what M17 left, measured with the first build.

### 8. Tests

- **Host (SIL):** the fork's frame, stream, slow-data and D-PRS tests; the K=3 code; a full call through the soft
  modem on a modeled GMSK and on an RRC 0.2 signal, with noise at 1 % and 3 % BER; the radio core test (memory,
  routed header, audio, deadlines); a `uiFlowTest` flow per new screen; the editor's mode tests.
- **Test vectors:** mutara-codecs' encoder makes real D-STAR voice frames for the SIL receive and late-entry tests.
  They are made on the host. They are committed as data only when the speech is synthesized, as `tests/data/voice`
  is; never from recordings (AGENTS.md rule 2).
- **Interop on the host:** the fork's replay through MMDVM's D-STAR receiver and decode by DSD-FME, run by
  `tools/ci.sh` when those tools are installed, skipped otherwise. They are test tools, never shipped; their
  licenses are checked before they are scripted.
- **HIL** (`tests/hil`, feature `dstar` in `features.toml`): receive a header, text and voice from the SDR bench's
  recorded D-STAR signal (no RF from the radio); with `--allow-rf`, a call from one Crucible radio to another, one
  HR_C6000 and one HR_C7000 each way; deviation and occupied bandwidth on the bench. The debug link gets a `dstar`
  view: header fields, sync count, frame errors, slow-data text.
- **The owner's radios:** an Icom ID-52 and a Kenwood TH-D75, so both makers' receivers are tested.

  | Test | What |
  |---|---|
  | Reference | The ID-52 sends to the TH-D75: this sets what "clean" sounds like |
  | Stage 1 | Each of them sends voice, callsigns, a slow-data message and D-PRS to a Crucible radio |
  | Stage 2 | A Crucible radio sends to both: clean voice (against the reference), callsigns, late entry. Then a repeater or hotspot with a reflector link, and D-PRS seen on APRS |

### 9. The owner's answers (2026-12-03)

The owner took every recommended answer ("all recommended for the adrs, ok on ambe").

| Question | Decided |
|---|---|
| 1. Codec | **A** by default: upstream's `mbe2400` improved with `ambe_dstar`'s pitch and voiced/unvoiced analysis. **B**, a slimmed `ambe_dstar`, if the host cross-check's numbers say so. Decided in stage 2, when the encoder is needed; the fork's `ambe2400` stays the fallback (Decision 3) |
| 2. Radios | **All six**, receive first (Decision 1). The HR_C6000 radios stay untested in the bring-up records until a call works on air |
| 3. Channel kind | **9**, as the fork |
| 4. MY callsign | **Its own field** in My radio, filled from the YSF callsign on first use |
| 5. D-PRS | **In 0.8.0, off by default** |
| 6. Link and unlink | **UR values in channels only** in 0.8.0 |
| 7. Our hotspot | **No D-STAR** in the hotspot |
| 8. AMBE | **Confirmed by the owner:** shipping the first-generation AMBE codec for D-STAR is acceptable, as for IMBE |
| 9. D-STAR radios for the end test | An Icom ID-52 and a Kenwood TH-D75 (Decision 8) |

## Options considered

| Option | Why not |
|---|---|
| The user-supplied AMBE codec | It is AMBE+2; D-STAR needs the first-generation mode, which the stock code is not known to have. It would tie D-STAR to radios with the file |
| The fork's `ambe2400.c` | Same frame as upstream's `mbe2400`, which is already in our tree and kept upstream. Kept as the fallback if upstream's encoder sounds worse |
| Merge the fork's patches | They are against a pinned old RadioFoundry; our tree has moved |
| The HR_C6000's correlator for receive | Its deviation and sync interval limits exclude D-STAR |
| A Gaussian transmit pulse | Not in either chip's TX path; the chips' RRC pulse is what M17 ships with, and the fork's Icom result shows it works on the HR_C7000 |
| A new kind id of our own | The fork already writes 9; ADR 006 set the precedent with M17's 7 |
| D-STAR in our MMDVM hotspot | The hotspot is off in Crucible (its flash went to YSF VW and M17) |
| DM-32 only, as the fork | All six radios have the air path; the fit decides per radio |

## Consequences

- D-STAR on all six radios with no user file, through the same air layer as four other modes.
- 18-24 KB of flash per radio. RAM on the STM32F4 radios is the one to watch.
- Kind 9 joins our registry; codeplugs from the fork's editor read their D-STAR channels.
- A new FEC code in `core/fec` that other modes may use.
- Transmit is binary FM with an RRC pulse, not true GMSK: interop rests on tests with Icom and Kenwood radios.

## Plan

1. Host cross-check against the fork's codec, mbelib and mutara-codecs (Decision 9, 1). Test vectors from mutara-codecs.
2. `core/fec` K=3 code; the air profile and fit; the soft modem's 2-level path at 4800 with host tests.
3. Port the frame, stream, data and codeplug files with their tests; CREDITS.md.
4. The engine and radio core glue; Home, the quick menu, My radio; the debug link view.
5. Kind 9 in the three registries; the editor module; CSV.
6. `CONFIG_DSTAR`, crucible.mk, `[ci] matrix`; sizes measured per radio.
7. Docs: `docs/spec/dstar.md`, channel-modes.md 2.5 and 4, the feature matrix, the user guide, STE pages.
8. Stage 1: receive HIL tests and the bench; the owner's receive check. Stage 2: the encoder, transmit, its tests.

## Revision 1: receive off in 0.8.0, and D-STAR's place among the modes (2026-12-04)

**Receive is off in 0.8.0.** Calls from a real D-STAR radio play high-pitched. A host check found no cause: the
2400 bit/s decoder agrees with mbelib on the frame layout, the FEC and the pitch, and D-STAR plays through P25's voice
path at P25's rate (Regula u135, PR #339). 0.8.0 ships with `CONFIG_DSTAR ?= n` in `config/crucible.mk`. The cause
needs a 2400 bit/s capture from a real radio.

**Mode priority** (the owner, 2026-12-04):

| Rank | Modes |
|---|---|
| 1 | DMR, YSF, NXDN |
| 2 | P25 |
| 3 | M17 |
| 4 | D-STAR |

When flash, RAM or test time is short, the lower rank gives way first. D-STAR is last, so a later release can leave it
out too.

## Revision 2: D-STAR deferred (2026-12-04)

The owner deferred D-STAR. It is off in 0.9.0, and its codec, receive, transmit and hotspot checks are outside the release plan.
