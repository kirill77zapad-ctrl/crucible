<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
# Mode search (Tools > Identify signal): which digital mode is this?

Design for Regula card u202. A tool that the user starts on the VFO. It receives only. It tries each digital mode on the
VFO's frequency in turn, says which one it heard, and puts the radio back. It is not a band scanner: the frequency
does not change.

It copies the shape of the tone search ([radio-features.md 2.3](../spec/radio-features.md)): a plain state machine
(`core/radio/mode_search.c`), glue in `radio_sm.c`, one request, one screen. The switch is `CONFIG_MODE_SEARCH`.

The idea came from WaveX DM-32's "Detect mode" (GPL-3.0). It names no copyright holder, so no code is copied. It
tries each mode for 0.8 s and calls a mode sure after four DMR bursts or two sync words. Here a sync word is never
enough (see [Sure match](#sure-match)).

## Order and dwell

The order is Crucible's order of the modes, with the rare ones last. A mode that the build or the board can't receive
(`radio_*_fit() & AIR_FIT_RX`) is left out. Trunking is not tried.

| # | Mode | Dwell | Why this long |
|---|---|---|---|
| 1 | DMR | 1,000 ms | Late entry needs two voice bursts and the embedded LC: about 1.1 s from the retune at worst (`RADIO_SCAN_DMR_SYNC_MS`); bursts counted on the way extend it |
| 2 | YSF | 500 ms | A FICH every 100 ms |
| 3 | NXDN 4800 | 1,000 ms | Four SACCHs in order, 320 ms; up to 640 ms when the first is missed |
| 4 | P25 | 900 ms | A link control every 360 ms; up to 540 ms |
| 5 | M17 | 700 ms | Six LICH frames, 240 ms; up to 480 ms |
| 6 | NXDN 9600 | 600 ms | As NXDN 4800 at twice the speed |
| 7 | D-STAR | 1,000 ms | Off in Crucible's builds; two syncs 420 ms apart, then the header's copy in the slow data |

A round is about 4.1 s without NXDN 9600 and D-STAR, 5.7 s with both. Rounds repeat for `MODE_SEARCH_LIMIT_MS`
(30 s); then the result is "not identified". A mode that heard something (its sync, not yet sure) keeps the receiver
for up to twice its dwell, so a call is not left half decoded. A mode that can't start is skipped; when none can, the
search ends at once.

There is no wait for a carrier. The noise reading that the squelch uses does not follow a signal on every board while
its modem is in digital mode, so gating on it would miss calls. A short call may therefore end before its mode's turn:
the user starts the search while a station is talking.

## Sure match

Noise and FM voice give false sync words all the time: a soft modem allows sync errors, and NXDN's and M17's sync words
are 16 to 20 bits. So each mode is sure only when a check code of its own passes, the same one its call engine
already uses to show a caller:

| Mode | Sure | Shown | Why noise does not pass |
|---|---|---|---|
| DMR | The call engine shows a call (a Reed-Solomon LC header, or two voice bursts and an embedded LC); or two control or data bursts with a good CRC, or four idle bursts, with the same color code in one try | Color code, slot | Every burst has a 48-bit sync; then 24 Reed-Solomon bits, or two CRC-CCITTs, or four slot types that agree |
| YSF | A FICH good (Golay and CRC-16) behind a 40-bit sync word | DG-ID | CRC-16 after the sync word |
| NXDN | A call's fields: FACCH1 (CRC-12), or four SACCHs in order (CRC-6 each) | RAN, 4800 or 9600 | 12 to 24 check bits after the LICH's parity |
| P25 | A link control, header or encryption sync (Reed-Solomon). A NID alone is not enough: its BCH code takes up to 0.7 % of random words | NAC | Reed-Solomon over the whole unit |
| M17 | A link setup frame good (CRC-16) | CAN | CRC-16 |
| D-STAR | A header good (CRC-16) | (none) | CRC-16 |

While the search runs, every ID filter is open (hear all, any color code, both slots, any NAC, RAN and CAN). The
speaker stays closed. An encrypted call is identified; its voice is not needed.

## Switch time

A try is an ordinary mode change followed by `tune()`, the path that scan and dual watch take on every step between
mixed modes. It already closes one mode's engine, returns what it borrowed and opens the next. No new path to the chips
is needed.

| Step | HR_C7000 | HR_C6000 |
|---|---|---|
| Digital mode to digital mode | The board stays in its digital mode: the air tap closes and opens, with no RF mode change. Register writes and a retune, no fixed waits in the glue | The same |
| DMR to another mode | The call stack and modem stop, then the tap opens | The same |
| Another mode to DMR | The modem starts fresh (`start`), so the 390 to 600 ms that a stale lock costs ([gotchas.md 17.2](../spec/gotchas.md)) does not apply | The same |
| FM to digital and back | One RF mode change, at the start and the end only | The same |
| P25's IMBE, YSF VW: the vocoder's borrowed state | `radio_p25_begin` takes it, `air_stop` gives it back before DMR starts. YSF VW's path switches only when a VW call is heard, in under 100 ms ([ysf.md](../spec/ysf.md)) | No borrowed block; RAM shared between the modes is handed over the same way |

The switch times were not measured: that needs a radio. The evidence is that scan probes these modes for 700 ms
(`RADIO_SCAN_AIR_PROBE_MS`), switch included, and finds calls. The dwells above allow at least that, YSF excepted: its
500 ms holds four frames. The on-air test must check it.

## Stop and restore

The search changes only the radio's copy of the channel in use (`view.ch`), never the VFO itself (`vfo_ch`), so a
power cut or a save in the middle keeps the user's VFO. A try sets the copy's mode, clears its special kind and SFR
role and marks it receive-only.

| Event | What happens |
|---|---|
| Found, or 30 s | The VFO goes back at once: mode, kind, receive-only flag, SFR role, talk target, hear all and monitor state. The result stays on the screen |
| Back, or leaving the screen | The same, and the result is dropped |
| PTT, VOX, a host's PTT, a tone burst, a YSF room command | The search ends and the radio does not transmit; the next press does. Also while the result shows |
| Monitor, channel or VFO change, any other request | The search ends and the radio is put back first, then the request runs |
| Reload (a codeplug write), power off, a satellite pass | The same |
| Keep it | The VFO's mode becomes the one found, as if the user had chosen it; for DMR the color code too, and the slot when known; for NXDN the rate, as the VFO's own (the radio's default stays; a VFO that holds a copied encrypted P25 or DMR AES channel keeps that copy, and NXDN runs at the default rate there). NAC, RAN, CAN and DG-ID are only shown |

No transmit: the copy is receive-only, so `tx_check` refuses PTT, data, acknowledgments, ARS, APRS and emergency.
The SFR role is cleared because a repeater role keys without PTT. Battery saving, VOX, roaming and scan wait.

Refused: on a memory channel, while the radio transmits, scans, watches two channels, monitors, runs the hotspot or
tracks a satellite, and in an AM or broadcast band. VFO only, because the point is an unknown signal, and a memory
channel brings its own zone, scan list and system.

## Cost

Nothing is allocated; each try uses the memory its mode already has. Measured with the switch on against off:

| Board | Flash | RAM |
|---|---|---|
| dm1701 | 2,824 | 72 |
| mduv380 | 2,840 | 72 |
| md9600 | 2,584 | 56 |
| d578uva | 2,816 | 64 |
| d578uv (if it were on) | 2,428 | 88 |
| dm32 | 3,152 | 80 |
| dm36 | 3,156 | 80 |
| db25d | 3,024 | 72 |

It is off on the d578uv, which has a cut feature set and little RAM, and in the Hotspot images.

## Menu place

Provisional: a Tools row after Tone search. Dave picks where it lives; the menus are reorganized in 0.12.0.

## Not proven without a radio

- Switch times, and so whether each dwell is long enough on each chip.
- False matches on real FM voice and noise (host tests feed random symbols and bursts, not a receiver's output).
