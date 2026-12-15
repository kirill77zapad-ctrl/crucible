<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->

# The hotspot as a D-STAR modem

In hotspot mode the radio can also be a D-STAR DV modem for an MMDVM host. Unlike the other raw modes, an MMDVM D-Star
modem codes and decodes the radio header itself. The host writes the header's 41 bytes, and the radio sends it with
its convolutional code, interleave and scramble. A header the receiver hears is decoded and its 41 bytes go up. Voice
frames (72 bits of voice, 24 of slow data) go both ways as they are. The radio runs no voice codec. Built with
`CONFIG_HOTSPOT_DSTAR` ([build-config.md](../build-config.md)): `core/hotspot/hotspotDstar.c`, the D-STAR entry of the
raw air modes ([hotspot-air.md](hotspot-air.md)). That page holds what every such mode shares: who holds the radio,
the queues, keying and the SFR rule. This page gives D-STAR's values and what is D-STAR's own.

This page adds to [mmdvm-protocol.md](mmdvm-protocol.md), which still holds for everything not named here. The
commands, the header's layout up and down, the sync frame's bytes, the end and the receiver's loss count follow the
MMDVM modem firmware (G4KLX, GPL-2.0-or-later, read for these facts only). The air interface and the header's coding
are [dstar.md](dstar.md)'s, from core/dstar.

State: host tested only (section 8). Nothing has been sent to or received from another D-STAR station by the hotspot.
**The HR_C7000's GMSK transmit is unproven on air:** the radio's own D-STAR transmit (`CONFIG_DSTAR_TX`) waits for its
first on-air check, and the hotspot sends through the same path. Until that check passes, treat the hotspot's D-STAR
transmit as untested.

## 1. What changes for a host

| Item | Rule |
|---|---|
| Rate | 4800 bit/s GMSK, one bit a symbol (a 1 at +3, a 0 at -3), the radio's own D-STAR profile (`DSTAR_AIR_PROFILE`) |
| Protocol | 1, as before. MMDVMHost takes D-Star as offered by any protocol 1 modem: no version marker |
| SET_CONFIG | Modes bit 01 = D-Star, kept where the board's provider fits D-STAR and the vocoder lends enough memory (section 6). State byte 01 accepted with D-Star enabled. The TX delay (payload 2) and the D-Star TX level are not used |
| GET_STATUS | 13 bytes, as before: frame offset 6 is the D-Star space while D-Star is enabled. Offset 3 reports 01 for D-Star, offset 4 state 01 |
| SET_MODE | 01 enters D-Star (ACK) once D-Star is enabled; NAK 4 otherwise |
| Commands | 10 DSTAR_HEADER, 11 DSTAR_DATA and 13 DSTAR_EOT both ways; 12 DSTAR_LOST from the modem |
| SFR | Runs as before with D-Star enabled: the space is inside the base status ([hotspot-air.md](hotspot-air.md) 3) |

Where the provider can't carry D-STAR, or the board lends no memory, bit 01 is dropped and the commands get NAK 2. A
host that never enables D-Star sees nothing new.

## 2. Host to air

| Item | Rule |
|---|---|
| Header | 10, 41 bytes: flags (3), RPT2, RPT1, UR, MY (8 each), suffix (4), FCS (2), as MMDVMHost writes it. Not checked: the host's FCS goes out as written |
| Frame | 11, 12 bytes: the voice (9) and the slow data (3) as on air, frame 0 of each superframe with the data sync. Sent as it is |
| EOT | 13, no payload |
| Replies | Nothing on success. NAK 4: a header not 41 bytes, a frame not 12, an EOT with a payload. NAK 2: D-Star not enabled, the hotspot not running, or another mode's state. NAK 5: the queue is full |
| Queue | 32 slots of 13 bytes (`HOTSPOT_DSTAR_RING`): a frame or EOT takes 1, a header 4. Space: free slots less 2, 30 when empty. MMDVMHost writes a header only while the space it read is above 4 and counts it as 4; a frame or EOT while above 1, counted as 1. It reads the status every 250 ms |
| Bits | Each byte least significant bit first, as MMDVM sends them |
| Key-up | Once 6 slots are queued (`HOTSPOT_DSTAR_PREBUFFER`: a header and two frames) or the first has waited 100 ms, or an EOT is queued: 200 ms of 1010 (`HOTSPOT_DSTAR_LEAD_MS`, the fill byte 77) |
| Header on air | The preamble's 1010 up to its last 9 bits, the header pattern (those 9 bits and the 15-bit frame sync, the profile's 24 symbols), then the 660 coded bits. The coding runs as the header goes out, in the provider's task, in memory the vocoder lends (section 6). Answering the host runs no FEC |
| End | EOT sends the end pattern (`55 55 55 55 C8 7A`) three times, as MMDVM, and the transmitter is off right after it, with no hang. With the queue empty mid-call, silence frames (the codec's silence, slow data "nothing") go out in the superframe's sequence while the provider's queue runs low, up to 10 frames (`HOTSPOT_DSTAR_HANG_FRAMES`, 200 ms), then the transmitter is off. A late frame carries on in the same transmission |
| Sequence | The radio counts the frames it sends from the header (0 to 20) and keeps the data sync on frame 0 only: a host frame whose sync is off that count (after silence was inserted) goes out with its slow data replaced, and frame 0 gets the sync. Receivers flywheel on the count, so the sync never moves. The slow data of a moved frame is lost (`hsdstar.tx_resync`) |

**TX flag** (status bit 01): from the first entry queued until the transmission has left the air.

## 3. Air to host

The receiver runs in states 00 and 01, with the radio's D-STAR syncs: the header pattern (24 symbols, at most 1
wrong) and the data sync at the end of each superframe's frame 0.

| Item | Rule |
|---|---|
| Header | After a header pattern, the 660 coded bits are decoded (soft Viterbi, `dstar_header_decode`). With its FCS right, its 41 bytes go up as 10, then the RSSI as two bytes when the radio knows it, and the call is locked. With the FCS wrong nothing goes up: the next data sync can still find the call. MMDVM does the same |
| Late entry | Without a header, a data sync with no bit wrong locks the call (MMDVM: the same); frames go up from that superframe on, with no header |
| Frames | Every 96 bits of a locked call go up as 11 with their 12 bytes. Frame 0 heard with its data sync goes up with bytes 9-11 set to the sync (`55 2D 16`), then the RSSI, as MMDVM. Other frames carry no RSSI |
| End | A frame within 2 bits of the end pattern's 48 sends 13 up, and the receiver searches again. MMDVM checks 32 bits and allows 1 |
| Loss | After 7 superframes without their data sync (about 150 frames, 3 s: MMDVM's count), DSTAR_LOST (`E0 03 12`) goes up and the receiver searches again |

**Noise.** A lock needs the header pattern and a right FCS, or a data sync with no bit wrong. In the host test, two
minutes of uniform random symbols and a minute of outer symbols only send nothing up. Some random header patterns
are found and fail their FCS (`hsdstar.hdr_bad`).

## 4. Who holds the radio

As [hotspot-air.md](hotspot-air.md) 4. With DMR and D-Star enabled, DMR listens in idle; a D-Star header or frame in
idle (once taken) or SET_MODE 01 hands the radio to D-Star.

## 5. The hotspot screen

| Item | D-STAR |
|---|---|
| Mode word in the status strip (tall screens) | D-STAR |
| Third line | `D-STAR` and the power: D-STAR's header carries no access code, so the mode word takes its place (the small screens have no status strip to show it) |
| Last call | RF or Net, MY → UR, trailing spaces cut |

A network call shows from the header the host wrote; an RF call from the header heard, once it went up. Both are
read in the host link task (`dstar_header_unpack`: a CRC, no FEC). A call joined late is not shown: its call signs are
only in the slow data, which the hotspot does not decode: it shows as `RF ?`, so the caller before it is not left on
the screen. The next call with a header shows its call signs again.

## 6. Memory, contexts and diagnostics

| Resource | Value |
|---|---|
| RAM | Its own: about 60 bytes (counters, the last call). The receive state (three flags) lives in the shared layer's lent memory, the transmit queue (416 bytes) in its ring ([hotspot-air.md](hotspot-air.md) 8) |
| Lent memory | The header's decode (soft values and the Viterbi's work, about 2 KB) and its coding with the symbols to send (about 0.5 KB): 2,552 bytes from the board's vocoder (`hal_vocoder_t.lend`), passed in by the host link (`hotspot_dstar_register`). `lend()` drops the codec's state, so it is called only as a D-STAR session opens, with the DMR stack stopped; it rebuilds its state when voice starts again. Whether the mode can run (the status, SET_CONFIG, the debug link, in any task and mode) is read from the size the board states at build time (`HAL_VOCODER_LEND_BYTES`), never by asking the vocoder. A board that lends less does not offer the mode. On HR_C7000 radios the vocoder lends 7,168 bytes |
| Contexts | Decode and coding run in the provider's task, one at a time each. The host link task answers the host, reads the header for the screen and opens the session (`session_begin` takes the memory; `session_end` lets it go) |
| Debug link | View section `hotspot_air`: the shared keys `hsair.*` (`hsair.on` reads `D-STAR`), then `hsdstar.hdr_ok hdr_bad hdr_fixed` (headers heard: decoded with a right FCS, failed, coded bits corrected), `hsdstar.hdr_tx` (headers coded for the air), `hsdstar.eot_rx` (end patterns heard), `hsdstar.late` (calls joined at a data sync), `hsdstar.tx_silence` (silence frames sent in a gap) and `hsdstar.tx_resync` (host frames moved in the sequence) |

## 7. Switch

`CONFIG_HOTSPOT_DSTAR` follows `CONFIG_HOTSPOT`, `CONFIG_DSTAR` and the air interface: on where all three are. It is off
in the repeater variant (the hotspot carries DMR only there) and left out of the maximal build, as the other hotspot
switches.

## 8. Tests and what is not verified

| Test | Covers |
|---|---|
| `tests/host/hotspotDstarTest.c` | Through mmdvm.c and hotspot.c on a made-up provider, with core/dstar's engine on a second one as the far radio: SET_CONFIG with bit 01, the 13-byte status and its space at 6, SET_MODE 01 and 00, NAK 2 and 4 for each command, no mode without enough lent memory; a network call (no reply, 200 ms of 1010, the header pattern, the coded header, every frame, the end pattern, off with no hang; the far radio decoding MY, UR, the suffix and every voice frame in order); a host that paces itself as MMDVMHost does (status every 250 ms, a header only above 4, a frame above 1, 200 frames): one key-up, no fill, no underrun; a call without EOT ending after the hang; an RF call (the header up and decoded by core/dstar, every frame, a sync frame each 21 with `55 2D 16`, EOT), the carrier cut (DSTAR_LOST); late entry; noise; the screen in both directions, and a late call shown as unknown rather than the caller before (fails without it); DMR and D-Star together; the SFR (a stand-in) still on with D-Star enabled; the transmit guard (a key-up cut at max_key_s and the next call keying up with its header, the duty budget); the vocoder's memory taken only as a session opens (status polls, SET_CONFIG and DMR holding the radio take none; every take is a session opening); a gap mid-call (silence frames, the host's frames moved in the sequence, the far radio hearing one call with every voice frame in order); a late call after a session closed mid-call still shown as unknown; a header refused by a full queue leaving the screen as it was; the host going away. Each of these changes to the mode fails it: the availability check calling the vocoder, no silence fill, no resequencing, the late-call state kept past a session, data bits inverted, the end pattern not read, a wrong sync byte, no late entry, no end test on EOT, no DSTAR_LOST, the FCS ignored, the screen not fed, the header gathered from the wrong slots, a header of 3 slots |
| `hotspotDstarTestSfr` | The same with the real SFR built in, and one test more: a duplex SET_CONFIG and SET_FREQ with RX = TX while D-Star holds the radio leave the SFR off until SET_MODE 00, which turns it on ([hotspot-air.md](hotspot-air.md) 3) |
| `mmdvmTestDstar` | The DMR suite with the D-Star mode built in: a host that doesn't enable D-Star sees no change |
| `hotspotDstarTestAir3`, `hotspotM17TestAir3`, `hotspotNxdnTestAir3` | The suites with every raw mode built in, as the radios ship |

Not verified:

- Anything on air. The HR_C7000's GMSK transmit has not been checked by a D-STAR receiver yet (the radio's own D-STAR
  transmit waits for the same check), and the receiver's lock on a real radio's call is untested in hotspot mode.
- MMDVMHost and ircDDBGateway (or DStarGateway) with this modem: the startup, a call each way, the call signs on the
  screen.
- The prebuffer and hang against real network jitter.
- Whether every host writes the header's FCS right: the modem sends it as written, as MMDVM does.
