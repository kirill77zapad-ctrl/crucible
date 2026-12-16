<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 David Behnke -->

# YSF (C4FM)

YSF's digital voice (C4FM, DN mode) on the air interface ([air-interface.md](air-interface.md)): frames,
calls, the radio core's YSF mode and the radio ID. Switch: `CONFIG_YSF`, which also builds the air interface
([build-config.md](../build-config.md)). Which radios could carry it: [feature-matrix.md](../feature-matrix.md). The
codeplug's records: [ysf-codeplug.md](ysf-codeplug.md).

There is no published standard for YSF. Everything here was measured on air against other YSF
equipment (a handheld direct and through a repeater) or follows from those measurements; what isn't known says so.

State:

| Part | State |
|---|---|
| Frame codec: sync, FICH, header and terminator channels, DCH, VCH (2, 3) | written, host tested |
| Receive, the call layer, the engine (4, 5) | written, host tested: header and late entry, the DG-ID squelch |
| Voice | DN and V/D mode 1 through the DMR side's voice path to the vocoder the board hosts (`hal_vocoder_t`), as NXDN's; VW through P25's full-rate IMBE path (5.5) |
| The radio core: mode, PTT, scan, dual watch, debug link, Home (5) | written, host tested |
| The radio ID (6) | written, host tested |
| Codeplug channels, the site's Codeplug Editor ([ysf-codeplug.md](ysf-codeplug.md)) | written, host tested |
| On air | not checked with this code; see the radio's bring-up record |
| Rooms: status, connect, disconnect, room list, search (9) | written, host tested |
| V/D mode 1 and VW receive and transmit (3.5, 4.4, 5.5) | written, host tested, untested on air; VW needs `CONFIG_YSF_VW` |
| Group Monitor, positions, news | not supported in this first version (8) |

## 1. On air

| Item | Value |
|---|---|
| Channel | 12.5 kHz |
| Modulation | 4-level FSK, 4800 symbols/s (9600 bit/s) |
| Deviation | Wide: ±2700 Hz outer, ±900 Hz inner (FICH DEV 0). Narrow: half that, ±1350 Hz outer (FICH DEV 1). Wide is the default ([ADR 005](../crucible/adr/005-ysf-vw-vd1.md) 5) |
| Pulse | root raised cosine, roll-off 0.2 |
| Dibits | the air interface's: `01` +3, `00` +1, `10` -1, `11` -3 |
| Timing | continuous, 100 ms frames |

Bits are numbered from the most significant bit of a frame's first byte; a symbol is two bits, the first the higher.
Frame buffers hold the bits as they go on air, which is also the air interface's packed dibits.

## 2. The frame

One frame is 480 symbols (960 bits, 120 bytes, 100 ms):

| Symbols | Bytes | Part |
|---|---|---|
| 0-19 | 0-4 | Sync, `D4 71 C9 63 4D` |
| 20-119 | 5-29 | FICH (3.1) |
| 120-479 | 30-119 | Payload: five blocks of 72 symbols (144 bits) |

What a payload block holds depends on the FICH:

| Frame | Each block |
|---|---|
| Header, terminator | 36 symbols of CSD1, then 36 of CSD2 (3.2) |
| Communications, DN (DT 2) | 20 symbols of the DCH (3.2), then 52 of one VCH (3.4) |

## 3. Channels

### 3.1 FICH

Four octets of fields, a CRC-16 (3.2) over them, as four 12-bit words each in an extended Golay(24,12) code (the
generator `0xC75`, systematic, the overall parity bit last: the code DMR's voice frames use for their first word).
The 96 bits and four zero tail bits go through the convolutional code (3.2), and the 200 coded bits are interleaved
as a data channel of 5 columns, into symbols 20-119 in order.

| Octet | Bits | Field |
|---|---|---|
| 0 | 7-6 | FI: 0 header, 1 communications, 2 terminator, 3 test |
| 0 | 5-4 | CS: callsign information. Every radio heard sends 2 |
| 0 | 3-2 | CM: call mode. 1 with a destination of `*****` and the radio ID (4.2) |
| 0 | 1-0 | BN: block number (data mode) |
| 1 | 7-6 | BT: block total (data mode) |
| 1 | 5-3 | FN: frame number in the DCH cycle |
| 1 | 2-0 | FT: the cycle's last FN. DN sends 6: FN 0-6 |
| 2 | 6 | DEV: narrow deviation. 0 |
| 2 | 5-3 | MR: message route. 0 direct, 1 to an idle repeater, 2 to a busy one |
| 2 | 2 | VoIP |
| 2 | 1-0 | DT: 0 V/D mode 1, 1 data at full rate, 2 V/D mode 2 (DN), 3 voice at full rate (VW) |
| 3 | 7 | SQL: the DG-ID is in use |
| 3 | 6-0 | DG-ID, 0-127 (radios use 0-99) |

A receiver takes a frame only when all four Golay words decode and the CRC holds: that also confirms the 20-symbol
sync, which turns up in noise and payload.

### 3.2 Data channels: CRC, code, interleaving

The header's two long channels (CSD1, CSD2) and the DN data channel (DCH) are coded alike:

1. The content (20 bytes for a CSD, 10 for the DCH) is whitened (3.3).
2. A CRC-16 over the whitened bytes is appended, high byte first: polynomial x^16 + x^12 + x^5 + 1, the register
   cleared at the start, the result inverted. Its check value over the ASCII "123456789" is `0xCE3C`.
3. Four zero tail bits follow, and the whole goes through the convolutional code: rate 1/2, constraint length 5,
   G1 = 1 + D^3 + D^4, G2 = 1 + D + D^2 + D^4 (the code NXDN uses; `core/fec/conv.c`), G1's bit first.
4. The coded bits are interleaved two at a time (a dibit): coded dibit i goes to channel position
   (i mod c) x 20 + i / c, where c is the channel's column count.
5. The channel's positions are spread over the five payload blocks, 4 x c symbols in each, at the channel's offset in
   the block.

| Channel | Content | Input bits (with CRC and tail) | Columns | In each block |
|---|---|---|---|---|
| FICH | 4 octets | 48 + 48 Golay parity + 4 | 5 | (symbols 20-119 instead) |
| CSD1 | destination, source (10 bytes each) | 160 + 16 + 4 | 9 | symbols 0-35 |
| CSD2 | downlink, uplink | 160 + 16 + 4 | 9 | symbols 36-71 |
| DCH | 10 bytes, by FN (4.1) | 80 + 16 + 4 | 5 | symbols 0-19 |

The decoder is the shared soft-decision Viterbi decoder. A received symbol's soft value gives its two bits: the first
from its sign, the second from its size against the level between inner and outer.

### 3.3 Whitening

The content of the CSD, the DCH and the VCH is XORed with one sequence, from its first bit for each channel: the
outputs of x^9 + x^5 + 1, each the XOR of the outputs 5 and 9 before it, the first nine being 1 0 0 1 0 0 1 1 1. Its
first 160 bits:

```
93 D7 51 21 9C 2F 6C D0 EF 0F F8 3D F1 73 20 94 ED 1E 7C D8
```

### 3.4 Voice channel (VCH)

A VCH carries one 20 ms frame of the AMBE+2 vocoder at 2450 bit/s: 49 parameter bits, in the order DMR's voice
frames carry them (parameter bits 0-11 first; `core/dmr/ambe/ambeFec.h`). The same 49 bits go in both systems: only the
protection around them differs.

1. Parameter bits 0-26, each sent three times in a row (81 bits), then bits 27-48 once (22 bits), then a zero bit:
   104 bits.
2. Whitened (3.3).
3. Interleaved 26 rows by 4 columns: bit i goes to position (i mod 26) x 4 + i / 26.

Received, each of the 27 repeated bits is the sign of the sum of its three copies' soft values (the whitening
undone by turning a copy's sign); bits 27-48 have no protection. The 49 bits then go to the DMR side's voice path in
its 72-bit frame (`ambeFecEncode`), which carries them without loss either way.

### 3.5 V/D mode 1 and VW channels

Calls in these data types are received and played (4.3, 5.5) and sent (4.4). Their layout per payload block (72 symbols,
144 bits; block n starts at payload bit 144 n):

| Data type | Block layout |
|---|---|
| V/D mode 1 (DT 0) | DCH, 36 symbols, then VCH, 36 symbols |
| VW (DT 3) | VCH, all 72 symbols |
| VW sub-header (DT 3, FN 0, FT 1) | DCH in payload symbols 0-179 without gaps, symbols 180-215 zero, VCH in blocks 3 and 4 |

**V/D mode 1 DCH.** 20 bytes, coded as a header's CSD1 (3.2: whitened, CRC, K = 5, 9 columns) and in the same place.
FN 0 carries destination and source, FN 1 downlink and uplink, FN 2 remarks. Received, FN 0 gives the call's
callsigns; the others aren't shown.

**V/D mode 1 VCH.** The DMR side's 72-bit AMBE+2 frame as it is: the same code words and interleave, no whitening.
`ambeFecDecode` reads it.

**VW sub-header DCH.** 20 bytes (CSD3), coded as CSD1 but its 180 coded dibits run through the payload in order, not
36 to a block. Received, its content isn't used; the call's callsigns come from the header.

**VW VCH.** One 20 ms IMBE frame, 88 bits, in the P25 voice code words (`core/fec/imbe88.h`): u0-u3 Golay(23,12),
u4-u6 Hamming(15,11), u7 raw, c1-c6 scrambled by masks from u0. The 144 code word bits go on air through VW's own
interleave (`core/ysf/ysf_vw.c`), not P25's.

Checked against vectors made with MMDVMHost's YSF code (`tests/vectors/ysf-vw-vd1.txt`). MMDVMHost's `regenerateIMBE`
clears the first bit of c1-c4 before decoding them, so the vectors hold only fields the codes can correct.

## 4. A DN call

### 4.1 The transmission

| Part | Frames | Contents |
|---|---|---|
| Preamble | 100 ms | `0x77` (+3 -3 +3 -3): the receivers' level and timing reference |
| Header | 1 | FI 0, FN 0; CSD1 = destination and source, CSD2 = downlink and uplink |
| Communications | as long as PTT is held | FI 1, DT 2, FN 0, 1 ... 6, 0, 1 ...; the DCH by FN, five VCH |
| Terminator | 1 | FI 2; the header's channels again |

A communications frame goes on air only once its first voice frame is in; an over that ends before then sends the
terminator straight after the frame before. A frame still short of voice when the air would run dry is filled with
silence.

The DCH cycle:

| FN | DCH content (10 bytes) |
|---|---|
| 0 | destination |
| 1 | source: our callsign, space padded |
| 2 | downlink: spaces |
| 3 | uplink: spaces |
| 4 | remarks 1-2: spaces |
| 5 | remarks 3-4: five spaces and our radio ID |
| 6 | the fixed block of 4.2 |

### 4.2 The fields as one maker's handheld sends them

RadioFoundry fills every field as a commercial portable does (recorded on air), so that repeaters, room nodes and
other radios take its transmissions as they take that radio's. What the handheld sends that a minimal transmitter
would leave blank:

| Field | What we send, as the handheld | Why it matters |
|---|---|---|
| FICH CM | 1 | Says the destination field holds `*****` and the radio ID rather than a callsign |
| FICH CS | 2 | Every radio heard sends 2 |
| Destination (header CSD1, DCH FN 0) | `*****` and our radio ID, e.g. `*****K7Q2Z` | Carries the radio ID (6) from the header on |
| Remarks 3-4 (DCH FN 5) | five spaces and the radio ID | Gives the radio ID to a receiver that missed the header (late entry) |
| DCH FN 6 | `01 22 61 5F 2B 03 11 00 00 00` | Copied from the handheld byte for byte |
| FICH DEV, VoIP, SQL | 0 | As the handheld |

The CM and destination layout tell a radio-ID sender from a callsign-only one. The FN 6 block is a record of the
radio's equipment in the form of 4.5, without a position: its fifth byte names the model. It is sent as recorded, never
changed per radio, except that a call with our position carries the position's record there (4.5). A receiver reads none of it except the radio ID.

Received, the caller's radio ID comes from a destination that starts with `*****`, or from the last five characters of
remarks 3-4, whichever arrives first; five characters that aren't all 0-9 or A-Z are no radio ID.

### 4.3 Receive

| Event | What the call layer does |
|---|---|
| Header | A new call (one already running ends: its terminator was lost); the callsigns from CSD1 |
| Communications frame, no call | A late entry: the call starts, its fields come from the DCH as the FNs pass |
| Communications frame | The DG-ID, DT and MR from the FICH; the DCH by FN (DT 0, 2); the voice frames by DT: five AMBE+2 (DT 0, 2), five IMBE (DT 3; two in the sub-header) with `CONFIG_YSF_VW`, else none (shown as not played) |
| A frame whose FICH fails | Taken as the communications frame due, for up to three in a row: its DCH as the next FN, its voice played |
| Terminator, or 400 ms without a sync | The call ends |

### 4.4 V/D mode 1 and VW transmit

The channel's voice mode picks the data type a transmission sends (DN, V/D mode 1 or VW). Preamble, header and
terminator are as in 4.1, with the call's DT and FT in their FICH. The FICH's DEV bit is the channel's Narrow choice
in every frame.

| Data type | Communications frames | Voice frames |
|---|---|---|
| DN (DT 2) | FN 0-6, FT 6, the DCH cycle of 4.1 | Five AMBE+2 per frame, the DMR side's voice path |
| V/D mode 1 (DT 0) | FN 0-2, FT 2 (one more of each with our position, 4.5; DN too). DCH: FN 0 destination and source (the header's CSD1), FN 1 and FN 2 spaces | Five AMBE+2 per frame, as DN |
| VW (DT 3) | FN 0 throughout. The first is the sub-header, FT 1: its DCH (CSD3) is spaces. The others are FT 0, voice only | Two IMBE in the sub-header, five in each frame after it, from P25's voice path |

As in 4.1, a frame goes on air once its first voice frame is in, and one still short of voice at the end is filled with
silence of its kind. The FT values for V/D mode 1 and VW and the sub-header's content follow the fork's reading of
Yaesu's tables (ADR 005 4): unverified on air. Receive accepts any FT (4.3).

### 4.5 Positions

A radio with its location sharing on sends its position in the voice call, as a record that takes the last DCHs of
every cycle:

| Data type | The record's DCHs | FT |
|---|---|---|
| DN | FN 6 and 7, 10 bytes each | 7 |
| V/D mode 1 | FN 3 to 7 at most, 20 bytes each | the record's last |

| Bytes | Content |
|---|---|
| 0 | a serial, not checked |
| 1-2 | the kind: `22 62` a short position record (20 bytes), `47 64` a long one; any other kind has no position here |
| 3-4 | `5F` and the radio's model |
| 5-13 | the coordinates, below |
| 14- | speed, course and, in a long record, text: not read |
| last two | ETX (`03`) and the low byte of the sum of every byte before it, the ETX included |

The coordinates are coded as APRS Mic-E codes them (APRS101 chapter 10). A digit is a byte's low nibble; its high
nibble is 5 or 3.

| Byte | Digit | High nibble 5 | High nibble 3 |
|---|---|---|---|
| 5, 6 | latitude, tens and units of degrees | | |
| 7 | tens of minutes | | |
| 8 | units of minutes | north | south |
| 9 | tenths of a minute | longitude 0-9 or 100-179 degrees | longitude 10-99 degrees |
| 10 | hundredths of a minute (10 is taken, as some radios send) | west | east |

| Byte | Longitude | Code |
|---|---|---|
| 11 | degrees | 10-99: `26` + degrees - 10. Else 0-9: `76` + degrees; 100-109: `6C` + degrees - 100; 110-179: `26` + degrees - 110 |
| 12 | minutes | 0-9: `58` + minutes; 10-59: `26` + minutes - 10 |
| 13 | hundredths of a minute | `1C` + hundredths |

**Receive** (`core/ysf/ysf_pos.c`, `CONFIG_YSF_POSITION`). The record is taken as it comes: it starts at its data type's
first DCH, and a DCH whose check fails, or a gap in the FNs, drops it until the next cycle. It ends at the first ETX
from byte 14 on that the sum of every byte before follows, so a sum that is itself `03` is taken too. Coordinates out
of range are dropped. The call keeps the last position heard (`ysf_call_t.lat`, `lon`); a call starts with none. The
radio core adds the distance and direction from our own position ([position.md](position.md)), exact, once a second
(`radio_ysf_poll`). The call screen shows them on a line of their own, or the coordinates while the radio has no
position, as for a DMR caller's GPS Info. Not checked on air yet; the host test has a record from another project's
recording of a radio.

**Transmit** (`ysf_pos_put`). Our position goes out only with **Settings > Location > Send in YSF calls** On: Off in a
new radio, after a factory reset and after every firmware change ([settings-store.md](settings-store.md) 3). A YSF
gateway can pass a position it hears on to APRS, which the radio says when the setting is turned On.

| Rule | |
|---|---|
| When it is read | Consent and position together, once, as PTT starts (`position_ysf`): a change during the over counts from the next. The ambiguity setting applies, as for a DMR report ([position.md](position.md)) |
| Off, or no position | The frames are those of 4.1 and 4.4, byte for byte |
| DN | FN 0-7, FT 7; the record in FN 6 and 7. The equipment block of 4.2 makes room for it |
| V/D mode 1 | FN 0-3, FT 3; the record in FN 3 |
| VW, room commands | No position: VW's frames have no place for it |

The record is the short kind, the same one all through the over:

| Bytes | What we send |
|---|---|
| 0-4 | `01 22 62 5F 2B`: the model is the one of 4.2 |
| 5-13 | the coordinates, cut down to a hundredth of a minute |
| 14-17 | `6C 20 1C 20`: no speed, course or text |
| 18-19 | ETX and the sum |

A position with no code (a pole, 180 degrees of longitude) is not sent. Not checked on air yet.

## 5. The radio core

| Item | Rule |
|---|---|
| Mode | `RADIO_MODE_YSF`, a channel's mode only: the board stays in its digital mode, its DMR stack stopped, as for P25 and NXDN. Offered where the board's air interface fits the profile (`radio_ysf_fits`) |
| Channels | A stored channel of kind 103 runs in YSF with its own DG-IDs, voice mode and deviation ([ysf-codeplug.md](ysf-codeplug.md) 2); the VFO and a channel in YSF for now take the radio's YSF settings: DG-ID 0 both ways until the debug link or quick settings set others, and the voice mode and deviation in Settings > Talk & listen > YSF (stored, `settings_t.ysf_vfo`; DN Wide by default). A quick DG-ID on a stored channel keeps the channel's voice mode and deviation. A VW choice in a build without `CONFIG_YSF_VW` runs as DN |
| Quick voice mode | Quick settings tile 6 (the other modes' monitor) shows the voice mode in force; OK sends VW to DN and anything else to VW (`ui_svc_ysf_voice`). In the VFO it sets `settings_t.ysf_vfo` as the Settings row does. On a stored channel it is for now (`radio_ysf_settings_t.temp_voice_chan`, `temp_voice`), never written to the codeplug, and goes when the channel's own mode is chosen again, another channel or the VFO is taken (`radio_ysf_channel`, through a channel in any mode; a dual watch look is not a change), or the radio restarts. The quick DG-ID follows the same rule, and so do the DG-ID up and DG-ID down keys ([ui.md](ui.md) 3.1), which set it through the same request. It keeps the quick DG-ID and the channel's deviation. Debug link op 44 drops it when it gives a voice mode. Without `CONFIG_YSF_VW` the tile is dimmed |
| Deviation | The engine opens its session with the channel's profile (`ysf_air_mode` Wide, `ysf_air_mode_narrow` Narrow); `ysf_engine_fit` takes the choice, so a provider can refuse one deviation and take the other. Receive and transmit use the same profile; a change of deviation (another channel, the VFO's setting) starts a new session, a change of voice mode alone does not |
| Memory | The engine runs in P25's memory where P25's isn't lent to the vocoder, else in one block it shares with NXDN (`radio_air_mem.c`): one air mode runs at a time. With `CONFIG_YSF_VW` and P25's own memory, a VW call's voice takes that memory, so the engine has a block of its own (5.5) |
| PTT | Refused without a callsign (`TXDENY_NO_ID`), without the vocoder (`TXDENY_NO_CODEC`), where the provider can't transmit the profile, and while the channel's transmit path isn't running: a call heard holds the other one, a switch is due, or the IMBE path found no memory (5.5) |
| Scan, dual watch | As NXDN: a stop holds on a call it would play. Dual watch pairs a YSF channel with any other mode's (FM, DMR, P25, NXDN, YSF): one receiver alternates, each look starts that channel's engine or the DMR stack and stops the other first, never two at once (`radioCoreTestAir`); a radio with a second receiver gives it the FM or DMR channel and alternates the main one only between two air channels |

### 5.1 The DG-ID squelch

| Receive DG-ID | Played |
|---|---|
| 0 | every voice call, whatever its DG-ID |
| 1-99 | voice calls with that DG-ID, DG-ID 0 or break-out (127, `YSF_DGID_BREAK_OUT`), as Yaesu radios play them; the rest show as "Other DG-ID: not played" |

PTT sends the transmit DG-ID. A channel stores both; the channel editor sets one value for both.

The FM squelch doesn't gate YSF. The soft modem demodulates all the time and a call starts on the frame sync and a good
FICH, so a weak signal is decoded whatever the squelch level, and noise never plays (no sync, no call). The squelch
level matters only where the radio has to judge a channel by its noise reading before a call is decoded: scan and dual
watch stop on a carrier by that reading (or by signal strength), as on P25 and NXDN. The CTCSS a repeater sends under
C4FM isn't a squelch here either, nor a DCS code: the receiver finds them and takes them out (5.4), and the channel's tone settings
aren't used on YSF. What decides whether a call plays is the DG-ID above. A data transmission (room data) shows as a call
from its callsign ("N0RPT > Data") and goes into Recent, with nothing to play.

### 5.2 Callsign

The callsign sent is the codeplug's YSF callsign ([ysf-codeplug.md](ysf-codeplug.md) 1), else the radio name's first
word when it reads as a callsign (3-10 letters and digits, at least one of each; `ysf_callsign_from_name`). With neither,
Home says "No callsign" and PTT is refused. Settings > My radio > YSF callsign writes the record on the radio (text
entry, letters, digits, `-` and `/`, folded to upper case); saved empty, it removes the record.

### 5.3 Debug link

The `ysf` view section (DL_VIEW_YSF, [debuglink.md](debuglink.md)): the call heard (`ysf.src`, `ysf.src_rid`,
`ysf.dgid`, `ysf.played`, `ysf.late`, `ysf.not_dn`, `ysf.dt` its data type), the voice path (5.5: `ysf.path`,
`ysf.vw` built, `ysf.path_switches`, `ysf.path_fails`, `ysf.path_drops`, `ysf.vd1_frames`, `ysf.vw_frames`,
`ysf.vw_fec_bits`), who we are (`ysf.callsign`, `ysf.rid`, `ysf.rid_weak`), the
DG-IDs set and in force, the provider's fit and the counters (`ysf.frames`, `ysf.fich_fail`, `ysf.dch_fail`,
`ysf.csd_fail`, `ysf.voice`, `ysf.fec_bits`, `ysf.vch_fixed`, ...) and the receive options (5.4: `ysf.rx_eq`,
`ysf.rx_tone_on`, `ysf.rx_tone` the tone notched, `ysf.rx_eq_center`). RADIO op 44 sets the RAM DG-IDs: u8 transmit,
u8 receive, 0-99 each, and optionally u8 bench: bit 0 turns the equalizer off, bit 1 the tone notch, bit 2 the DCS
remover, for an A/B. The
callsign and the radio ID can't be set there.

The HIL tests (`tests/hil/test_ysf.py`, feature `ysf`) use them: the mode switch, the DG-IDs through op 44, a stored
channel written over CPS (opt-in), and a transmission decoded off air by the bench's 4FSK receiver and
`tools/bench/ysftool.py`, the firmware's own framer and call layer built for the host (opt-in, `--ysf-mhz`). With
feature `ysf_vw` and for V/D mode 1, the same transmission in VW and V/D mode 1 (op 44's voice mode), and a VW and a
V/D mode 1 call that `ysftool.py gen` writes and the bench's 4FSK transmitter plays, received by the radio (opt-in,
`--allow-rf`). Receive is checked against our own transmit path; a Yaesu radio is the on-air check.

`ysftool.py fich` reads an SDR recording of any YSF transmitter: the bench's FM discriminator (`fsk4_bench.py disc`,
int16 LE with its JSON of `rate` and `full`) or a mono 16-bit WAV of it. It runs the firmware's soft modem on the wide
and the narrow profile, keeps the one that decoded more frames, and prints every frame's FICH (3.2: FI, DT, CM, DEV,
SQL, DG-ID, MR, FN/FT) with the deviation measured over the frame. Its self-test checks it on our own DN and V/D mode 1
transmissions with DEV either way, made by `gen --narrow` and `mod`. A recording of a Yaesu radio stays outside the
repository.

### 5.4 Receive through a repeater

A repeater's chain cuts the upper band of the 4FSK (inter-symbol interference) and some repeaters send a CTCSS tone
or a DCS code under C4FM, which other YSF radios ignore. YSF's profile asks a soft modem for its equalizer, tone notch
and DCS remover (`AIR_RX_EQ | AIR_RX_TONE | AIR_RX_DCS`, [air-interface.md](air-interface.md) 6.1), and the engine
lends their memory for its session. A board whose provider receives with its own demodulator ignores them.

Measured on a commercial repeater: it sends its CTCSS tone (127.3 Hz) under the C4FM it repeats, also while set to FM
only, and the tone was in every capture through it and in none direct. Operators of other such repeaters report the
same as common practice. The likely reason, not confirmed: the tone opens the tone squelch of radios listening in FM,
and their automatic mode select then finds the C4FM and switches to it. Whatever the reason, a receiver that slices
the 4FSK from the discriminator sees the tone as a slow error on every symbol's level: the notch takes it out. With
the equalizer and the notch the voice bit errors through that repeater fell from 5.6 % to about 1.7 % in the
recordings (measured with the proof of concept's receiver, the same two methods).

### 5.5 Voice paths

DN and V/D mode 1 carry the DMR side's half-rate AMBE+2 frames: they go to the vocoder the board hosts, as DMR's. VW
carries full-rate IMBE frames, which those vocoders don't run: with `CONFIG_YSF_VW` (needs `CONFIG_P25`) they go to
P25's voice path, the software decoder and encoder in `core/mbe`. Only one path runs at a time, because on some radios they share
memory: P25's voice runs in the DMR codec's working memory (`hal_vocoder_t.lend`), or in P25's own idle memory.

The home path is the one the channel transmits on: IMBE on a VW channel, AMBE on a DN or V/D mode 1 channel. It starts
with the engine and runs between calls; a call heard in the other kind switches away for its length (below), and a
change of the channel's voice mode switches at the next poll. VW transmit takes P25's encoder at P25's TX level
(`tx_level_p25`, ADR 005 4), and the mic gain P25 uses. Its first mic block goes out as silence and the second fades in, as on P25 ([p25.md](p25.md) 5.2).
With `CONFIG_TX_AGC2` and a nonzero target, DN and V/D use the shared AMBE adaptive stage, while VW uses the same
stage in the full-rate IMBE path. The optional de-esser follows it. Off retains each path's manual leveler.

| Step | Who | What |
|---|---|---|
| 1 | provider's task | A played call's voice frame needs a path (AMBE for DT 0 and 2, IMBE for DT 3). The engine records it as wanted; if it isn't the path running, the frame is dropped (`ysf.path_drops`) |
| 2 | radio task, next poll | Wanted differs from running and nothing is being sent: the engine's path is closed (frames drop from now on) |
| 3 | radio task | Once no voice hook is still running on the old path (a counter the hooks move on entry and exit), the old path stops and the new one starts: `ambeVoiceStop` then `p25VoiceBegin`, or `p25VoiceEnd` then `ambeVoiceStart` |
| 4 | radio task | The engine's path opens on the new one. Its next frame opens the call there (the stream's call start) |
| 5 | provider's task | The call ends: its voice closes on the path it opened, and the home path is wanted again |

Switching takes a poll or two: the first frames of a VW call are lost, under 100 ms. P25's path runs with a VW frame's
5 voice frames as a burst (P25 waits for 9, one LDU) and with YSF's receive AGC settings and caller memory
(`p25VoiceBegin`, `p25VoiceRxIdentity`). When the IMBE path finds no memory (`ysf.path_fails`) the DMR side's path
starts again and the call isn't played; no new switch to it is tried while it is still wanted, so on a VW channel PTT
stays refused. PTT is refused while the home path isn't running or a switch is due; leaving the channel stops whichever
path runs.

Memory without a lending vocoder: the engine's own block (about 4.2 KB, in the board's CPU RAM where it has one, taken from the RTOS heap) instead of P25's memory, which holds P25's
voice (4.7 KB) during a VW call. With a lending vocoder nothing is added: the engine stays in the block it shares with
NXDN.

## 6. The radio ID (RID)

### 6.1 What it is and why it must be unique

Every YSF radio sends a radio ID: five characters, each 0-9 or A-Z, in the header's destination and again in
the DCH (4.2). Repeaters, room nodes and other radios keep it with the callsign, and whatever picks out one radio
from another goes by it: lists of radios heard, a node's view of who is on it, a repeater's list of the radios it
lets in. Two radios with the same radio ID look like one radio to all of them: their entries merge, one's calls are
shown as the other's, and a list that admits one admits both.

**Every radio running RadioFoundry therefore has a radio ID of its own, different from every other radio's**, and
nothing a user does can make two radios share one. That is the whole design of this section.

### 6.2 Where it comes from

The radio ID is made from the MCU's factory-unique ID (`hal_chip_t.uid`, 96 bits: set when the chip is made and
different for every chip) and from nothing else:

| Rule | Why |
|---|---|
| Made from the MCU's unique ID | The one value that differs from radio to radio by construction |
| Never stored in the codeplug | A codeplug is copied from radio to radio (a CPS file, zone sharing, a club's file): a stored ID would be copied with it |
| Never typed or set: no menu, no editor field, no debug link command | A hand-set ID is copied from a radio to another sooner or later |
| The same on every start, after every update and codeplug write | It is a function of the chip alone |
| Not carried by zone sharing | Zone sharing never sends the radio's own IDs ([zone-share.md](zone-share.md)) |

### 6.3 How it is made

`core/ysf/ysf_id.c`, `ysf_rid_from_uid`:

1. h = `0x9E3779B9`.
2. For each of the ID's three 32-bit words, lowest first, then the number 3: h = mix(h, word), where mix(h, w) is
   h ^= w; h x= `0x85EBCA6B`; h ^= h >> 13; h x= `0xC2B2AE35`; h ^= h >> 16 (32-bit arithmetic).
3. h modulo 36^5 (60,466,176), written as five base-36 digits, the most significant first, with the digits 0-9 then
   A-Z.

The mixing gives a full avalanche: chips whose IDs differ in one bit (neighbors on a wafer) get unrelated radio IDs,
and every one of the 60,466,176 values is about as likely as any other (`ysfTest` checks both).

| Radios that hear each other | Chance that any two of them share a radio ID |
|---|---|
| 2 | 1 in 60 million |
| 10 | 0.0001 % |
| 100 | 0.008 % |
| 1,000 | 0.8 % |

Five characters is all the field holds: the chance can't be made smaller without changing the format. It is the same
for any maker's radios whose IDs are spread evenly over the field.

### 6.4 A board without a unique ID

A board whose MCU gives no usable unique ID (none, or all zeros or all ones) falls back to a radio ID made the same
way from its DMR ID and radio name (`ysf_rid_fallback`). That one is only as unique as those two, which a copied
codeplug shares, so it is marked everywhere it shows: a `?` after it in Settings > My radio, `ysf.rid_weak=1` on the
debug link, `RADIO_YSF_RID_WEAK` in the radio view. Which boards have a unique ID: their hardware pages.

### 6.5 Where it shows

| Place | Shows |
|---|---|
| Settings > My radio > YSF RID | The radio ID; OK says it is made from the chip and can't be edited |
| Settings > About | `YSF RID:` and the radio ID |
| Debug link | `ysf.rid`, `ysf.rid_weak` |

Home and the last-heard list don't show it: it identifies the radio, not the call, and the owner rarely needs it. A
caller's radio ID shows as `ysf.src_rid` on the debug link.

## 7. Choices

| Choice | Why |
|---|---|
| The engine shares NXDN's memory | One air mode runs at a time; a block of its own cost 1.9 KB of RAM. With `CONFIG_YSF_VW` and no lending vocoder it has one anyway: P25's memory, where it would run, holds a VW call's voice (5.5) |
| VW through P25's voice path, switched per call | The vocoders run AMBE+2 only; P25's software decoder runs IMBE. Switching costs the first frames of a VW call; running both would need both memories at once |
| No transmit level, preamble or field-layout settings | The values here are the measured ones; a setting would only let a radio drift from them |
| One DG-ID value for both ways in the channel editor | What a group on a repeater uses; the codeplug keeps both (the Codeplug Editor sets them apart) |

## 8. Scope: what this first version does and doesn't

This is a first version: it covers the basic use a handheld such as the one in 4.2 gives, DN voice direct and through
repeaters with callsign, radio ID and DG-ID, and the room basics (9). Not supported yet:

| Function | Why |
|---|---|
| VW without `CONFIG_YSF_VW` | Shown on Home as "Not DN voice", not played |
| Group Monitor (GM) | Not written, and not planned |
| Positions (GPS) without `CONFIG_YSF_POSITION` | Not shown |
| Our position without `CONFIG_YSF_POSITION` | Our transmissions carry none |
| News, voice messages and pictures from a repeater or node | Not written |
| Data at full rate other than the room commands | Not written |

Planned next, once this is in the main line:

1. A repeater's or node's news: voice messages and pictures.

## 9. Rooms (node commands)

A radio controls the room node it hears (a repeater, or a gateway linked to the network) with short data
transmissions, and the node answers with one. The layout is what nodes accept and send; RadioFoundry's proof of
concept was checked against a hotspot gateway's node (status, connect and their replies). Not checked yet with this
code: the radio's bring-up record lists the on-air checks.

### 9.1 The transmission

Data at full rate (FICH DT 1), the same both ways: a header (FI 0) and FN 0 carry CSD1 and CSD2 as a DN header does
(destination with the radio ID, source, downlink, uplink); FN 1 carries the remarks in its first channel (spaces, our
radio ID last) and data bytes 0-19 in its second; each later FN carries 40 bytes, 20 in each channel, space padded.
The two channels of a frame are coded as CSD1 and CSD2 (3.2). FT is the last FN, at most 7; then the terminator
(FI 2). A reply longer than a block (FN 1 to 7: 260 bytes) goes on in further blocks, each counted by BN (two bits,
wrapping), each block's FN 1 starting with a 0x00 before its 19 bytes (259 a block).

A command is a transmission the radio core keys like a short PTT (about 500 ms: preamble, header, FN 0, FN 1,
terminator) and the engine ends by itself; it is refused as PTT would be.

### 9.2 Commands

A sequence byte (0x00), three bytes of command, 0x26, the parameters in ASCII, 0x03, then the byte sum of everything
before the sum:

| Command | Bytes 1-3 | Parameters |
|---|---|---|
| Status (DX) | `5D 71 5F` | none |
| Connect | `5D 23 5F` | the room's 5 digits and a space |
| Disconnect | `5D 2A 5F` | none |
| Room list | `5D 66 5F` | `01` and the first entry in 3 digits |
| Search | `5D 66 5F` | `11001` and the text in 16 characters, upper case, space padded |

### 9.3 Replies

The end is the last 0x03 followed by the byte sum of everything before that sum (the sum may itself be 0x03, and
frames are padded past it). The decoder checks the communications frame order and payload CRCs. Without a header it
can start only at block 0, FN 0, with both addressing CRCs valid. It then needs all communications frames and a
matching terminator. Missing frames and bad payload CRCs drop the entire reply. A list is published only after
the message checksum and all claimed rows pass. Bytes are parsed as they arrive (`core/ysf/ysf_wx.c`).

For a Room list, the decoder may recover one received interior frame with an invalid FICH. The receiver must have
seen sync and the preceding and following controls must agree on group, route, mode and block, with consecutive
frame numbers. The adjacent frames must be 95 to 105 ms apart. The received control must match the expected
re-encoded FICH outside one span of at most 40 of its 100 symbols. For the FICH code with its CRC, the code has
rank 32 outside the union of any two such spans, so at most one valid control fits this model. Both payload CRCs,
the matching terminator and the usual message checks still apply. `ysf.fich_fail` counts the failure and
`ysf.wx_recovered` counts the complete pages decoded after recovery.

| Reply | Bytes 1–3 | Fields |
|---|---|---|
| Status, connect, disconnect | `5D 51 5F` (status), `5D 41 5F` (connect and disconnect) | [5..9] the node's ID, [10..19] its callsign, [20..33] its name, [34..35] its status: `13` in a room (`15` from a YSFGateway before May 2025), `10` offline or a connect that failed, `11` busy, `12` not in a room, [36..40] the room's ID, [41..56] its name |
| Extended status, connect, disconnect | `5D 52 5F` (status), `5D 42 5F` (connect and disconnect) | Same fields 18 bytes later. `15` indicates a room, `12` indicates disconnection. A node can send `05` with a room ID and name. The link state remains unknown and the room is shown as reported |
| Room list, search | `5D 46 5F` | [5] `0` for a search's result; [7..11] the node's ID, [12..21] its callsign; a list: [22..24] rooms on the page, [25..27] in all; a search: [23..24] the matches; from [29], 50 bytes a room: [1..5] its ID, [6..21] its name, [22..24] its users |

Byte 4 is `25` or `26` in replies. A directory row starts with `5`, a search row with `1`. Each ends with
CR. The user count is decimal and may have surrounding spaces. A blank count reads as zero. Some gateways
pad out space for all 20 rows with 49 spaces and CR per unused row. Only the populated rows are shown.

### 9.4 On the radio

| Item | Rule |
|---|---|
| Where | Tools > Rooms ([ui.md](ui.md) 2.7), # on Home and quick settings tile 3 on a YSF channel (Tone's place: YSF has no tones), a key set to Rooms (`KEYFN_YSF_ROOMS`). Off a YSF channel: "Rooms: on a YSF channel" |
| The page | DG-ID (as quick settings tile 8: OK, two digits, OK sets both ways; BACK leaves it), Node (OK asks for the status), Current room (OK asks for the same status), Room ID (digits type it anywhere on the page, kept while the radio runs), Connect, Disconnect, Room list (20 a page), Search (text entry) |
| Waiting | The selected action shows "Waiting..." and then "No answer" after 8 s. Select Retry to request the same Room list page again. A status reply does not answer a list request. A new page request clears the previous rows so a missed reply cannot show them under the new page number |
| Page matching | The reply must arrive during the request window and match the list or search request. When the total is below the protocol's 999 limit, the page must contain the number of populated rows expected at the requested offset. The reply does not identify the offset. A repeat of the previous sequence from the same node cannot fill a different page |
| State | `radio_ysf_wx`: the last reply's fields, what was asked; `radio_ysf_wx_room`: the page of rooms. The provider's task writes them, the screens read them under a sequence count |
| Memory | The page lives in the engine. The parser leaves published rows alone until the radio core starts a new list request. The core clears the old row count before the parser can reuse its storage. Readers use the same sequence count for rows and metadata |

