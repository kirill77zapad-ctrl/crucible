<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 Henri Lavikainen OH6HL -->
<!-- Copyright (c) 2026 David Behnke -->

# The hotspot's raw air modes

In hotspot mode the radio can be a modem for a mode the host codes itself. The host's frames go out on the air
interface ([air-interface.md](air-interface.md)) as written, and what the receiver hears goes up as raw frames. The
radio does no FEC and runs no voice codec for these modes. This page is the part every such mode shares; each mode has
its own page for what is its own.

Built with `CONFIG_HOTSPOT_AIR`, on when any mode below is ([build-config.md](../build-config.md)):
`core/hotspot/hotspotAir.c`, with additions in `core/hotspot/mmdvm.c` and `core/hotspot/hotspot.c`. The layer comes
from the M17 mode of Henri Lavikainen OH6HL's fork (GPL-3.0-or-later, [CREDITS.md](../../CREDITS.md)), made generic.
It adds to [mmdvm-protocol.md](mmdvm-protocol.md), which still holds for everything not named here.

## 1. Modes

| Mode | Switch | MMDVM state, bit | Commands | Frame | Status offset | Page |
|---|---|---|---|---|---|---|
| M17 | `CONFIG_HOTSPOT_M17` | 07, 40 | 45 46 47 49 (48 up only) | 48 bytes | 13 | [hotspot-m17.md](hotspot-m17.md) |
| NXDN (NXDN48) | `CONFIG_HOTSPOT_NXDN` | 05, 10 | 40 (41 up only) | 48 bytes | 11 | [hotspot-nxdn.md](hotspot-nxdn.md) |
| YSF | `CONFIG_HOTSPOT_YSF` | 03, 04 | 20 (21 up only) | 120 bytes | 9 | [hotspot-ysf.md](hotspot-ysf.md) |
| D-STAR | `CONFIG_HOTSPOT_DSTAR` | 01, 01 | 10 11 13 (12 up only) | a 13-byte slot: a voice frame (1), a header (4) | 6 | [hotspot-dstar.md](hotspot-dstar.md) |

A mode is offered only where the board's air interface provider can receive and transmit its profile
(`air_session_fit`). Elsewhere its bit is dropped from SET_CONFIG, its marker from GET_VERSION, and its commands get
NAK 2.

## 2. A table entry

A mode is one `hotspot_air_mode_t` (`core/hotspot/hotspotAir.h`), registered after `hotspot_air_init`:

| Field | Use |
|---|---|
| `name` | The mode word on the hotspot screen |
| `air_now`, `config` | Optional. `config` sees each accepted SET_CONFIG's payload before the mode holding the radio is chosen; `air_now` returns the `air_mode_t` a session opens with, when that payload can change its profile (YSF: low deviation). Same rate, syncs and hooks as `air` |
| `air` | Its `air_mode_t`: profile, syncs and the receive hooks. The hooks keep their state in the lent memory (the hooks' context, 64 bytes, zeroed when a session opens) and send up with `hotspot_air_up` |
| `mode`, `mode_bit` | MMDVM state and enable bit |
| `cmds`, `cmd_lost` | The host's data commands for it; the command sent up when a call heard ends without its end |
| `frame_bytes`, `status_at` | A frame on air and in a data command; the GET_STATUS payload offset of its space |
| `marker` | Text appended to GET_VERSION's description, or none |
| `fill`, `lead_in_ms` | The byte that keys up, fills a gap and leads a frame that needs it; the fill at key-up |
| `key_up`, `key_up_syms` | Symbols sent once after the lead-in, ahead of the first frame (NXDN: its preamble), or none |
| `ring`, `prebuffer`, `prebuffer_ms`, `hang_frames` | Section 5 |
| `needs_fill`, `is_fill`, `is_end` | Frame tests on the host's frames: a fill frame goes before it; it is fill; it ends a transmission |
| `rx_call` | A call is being heard: carrier detect, and a loss sent up when the session closes |
| `piece_syms` | Optional: the framer's buffer and a fill frame in symbols, when a unit is read in pieces shorter than `air->frame_syms` (D-STAR: a voice frame of a superframe) |
| `net_slots`, `net_put`, `entry_slots` | Optional, for host commands of more than one length. `net_slots` gives the ring slots a command takes (0: wrong length, NAK 4); `net_put` writes the entry, its slots in a row; `entry_slots` reads the count back from an entry's first slot. An entry whose two counts differ gets NAK 4. Without them every command is one frame of `frame_bytes` behind a one-byte flag |
| `to_air` | Optional: the symbols an entry sends and their count, built when it goes out, in the provider's task (D-STAR: the header coded). Without it a slot is sent as it is |
| `usable`, `session_begin` | Optional. `usable`: the mode can run (D-STAR: the memory it borrows is big enough), checked with the provider's fit from any task and in any mode, so it has no side effect. `session_begin`: called as a session opens, in the host link task |
| `fill_build` | Optional, provider's task: writes a fill frame's symbols over the fill bytes (D-STAR: a silence frame in the superframe's sequence) |
| `net_frame`, `up_frame`, `session_end`, `poll`, `view` | Optional, host link task: the screen's last call (section 7) |

## 3. Status and the SFR

| Item | Rule |
|---|---|
| Byte 0 | The enabled modes' bits, of those available |
| Flags | TX while a raw mode has frames queued or on air; CD while its `rx_call`; the overflow flags as for DMR |
| A mode's space | At its offset, while the host has it enabled, in state 00 or its own state; 0 in other states. The status grows to hold it |

**The SFR and a raw mode whose space is past the base status exclude each other.** The base status is 13 frame
bytes. M17's space is at frame offset 13, where the SFR debug bytes start ([mmdvm-protocol.md](mmdvm-protocol.md)
6.3), and a host reads it in any status of 14 bytes or more. So while SET_CONFIG enables such a mode, the SFR trigger
(simplex flag clear and RX = TX) is evaluated as if the flag were set: the SFR stays off and its bytes never appear. A
host with `Duplex=1`, RX = TX and M17 enabled gets a simplex hotspot instead of the SFR.

A mode whose space is inside the base status leaves the SFR alone: NXDN's is at frame offset 11, YSF's at 9, D-STAR's
at 6. With NXDN, YSF or D-STAR enabled the SFR trigger works as before, and the SFR's bytes follow byte 12. Our bench tools
never enable a raw mode, so they see the SFR as before.

**The SFR waits while a raw mode holds the radio** (section 4). A duplex SET_CONFIG or SET_FREQ with RX = TX can make
the SFR wanted then, but it turns on only after the mode gives the radio back (SET_MODE 00 or another mode's state):
its poll turns it on there. Turned on earlier, it would take back the memory lent to the mode and start on the stopped
DMR modem. Until then the slot spaces stay 0 and the SFR never counts as repeating.

## 4. Who holds the radio

The radio has one receiver, so one mode listens at a time: DMR (the simplex engine on the DMR modem) or one raw mode.

| Host's setup | Holds the radio |
|---|---|
| DMR only | DMR, as before |
| A raw mode without DMR | That mode, in every state (in state 06 it receives but passes nothing up). With several, the one of the state; in idle the first registered |
| DMR and a raw mode | DMR in state 00 and 01; the raw mode in its own state (SET_MODE, or its data in state 00, which switches to it as the reference modems do, once the frame is taken) |
| A split duplex role | The role, never a raw mode. A role set before keeps raw modes off; 0xD6 while a raw mode holds the radio, or is giving it back, gets NAK 2 |

Taking the radio waits until DMR has nothing left to send (asked again on each poll). Then an uplink call open gets
its DMR_LOST2, the SFR and the DMR modem stop, and the mode's air session opens. Giving it back waits until the mode's
transmission has ended; then the session closes (a call heard gets the mode's loss command) and the DMR modem starts
again. SET_FREQ and the end of the hotspot close the session too.

## 5. Host to air

| Item | Rule |
|---|---|
| Queue | `ring` slots (a power of two) of the host's, written as they come, never answered on success. An entry takes one slot, or `net_slots` |
| Space | Free slots less 2, the margin for frames already on their way when the status left |
| Full | NAK 5, the frame dropped, status flag 08 once |
| Key-up | Once `prebuffer` frames are queued, or the first has waited `prebuffer_ms`, or an end frame is queued: `lead_in_ms` of fill, `key_up` if any, then the frames back to back |
| A frame that needs fill | Gets one fill frame ahead of it unless fill came just before (M17: an LSF behind the preamble) |
| Queue empty mid-transmission | Fill frames while the air can spare them, up to `hang_frames`, then off. "Can spare": less than the provider's lead and one chunk is queued, counted in the provider's symbols (twice the profile's on a provider that sends each symbol twice, `air_session_tx_lead`) |
| End frame with nothing behind | Off at once after it |
| SET_MODE 00, DMR_ABORT | Nothing new goes out; the frame on air ends the transmission, the rest is dropped |
| Transmit guard | The hotspot's ([mmdvm-protocol.md](mmdvm-protocol.md) 2.15): a key-up past its limit or its duty budget closes the session and drops the queue; in the cool-down frames get NAK 2, the space is 0 and nothing keys up, while the mode still takes or gives back the radio as SET_MODE asks |

## 6. Air to host

The mode's receive hooks decide when a call starts and ends; the layer carries what they send up. Each frame goes up
as its command, a flag byte (01: it began with a sync; 00: it did not), the frame, and the two RSSI bytes when the RSSI
is known. A mode may send other payloads up (`hotspot_air_up_raw`: D-STAR's header, frames without the flag byte, as
MMDVM sends them). Frames wait in a queue of 4 for the host link task, which empties it every 5 ms; a full queue drops the
frame and sets status flag 04 once.

## 7. The hotspot screen

While a raw mode holds the radio, the hotspot screen ([14-hotspot.md](../user/14-hotspot.md)) shows the mode's name
in the status strip instead of DMR, its call code in place of the color code (M17: `CAN <n>`; NXDN: `RAN <n>`; YSF:
`DG-ID <n>`; before the first call, and in D-STAR, which has no code, the mode word, as the small screens have no
status strip), and the last call (M17, YSF and D-STAR: by call sign; NXDN: by unit
and group ID). The mode fills these in (`view`) in the host link task, once per call; nothing is decoded in the
provider's task.

## 8. Memory, contexts and diagnostics

| Resource | Value |
|---|---|
| RAM | The layer's own: a few words. Its session, framer buffer, transmit queue (768 bytes), uplink queue (4 frames) and the mode's receive state live in the simplex DMR engine's data list memory (1,728 bytes), lent while a raw mode holds the radio, when that engine is idle. With YSF built in, the frame buffer is 120 bytes, the transmit queue 960 and the uplink queue 3 frames, and the data list memory grows by 192 bytes to 1,920. D-STAR's header coding borrows other memory: the vocoder's ([hotspot-dstar.md](hotspot-dstar.md) 6) |
| Contexts | The host link task opens and closes the session, keys and clears; the provider's task runs the receive hooks and, once keyed, feeds the transmit queue. The queues between them have one producer and one consumer each |
| Debug link | View section `hotspot_air` ([debuglink.md](debuglink.md) 3.7): `hsair.built`, `hsair.modes` (`-` after a mode the provider can't carry), `hsair.on` (the mode holding the radio) `tx rx space`, the screen's last call `hsair.call from_net code src dst`, and the counters `hsair.net_frames net_refused tx_keyups tx_frames tx_fill tx_preambles rx_frames rx_flywheel rx_eot rx_lost rx_dropped opens open_fails takes gives` (since boot, every mode). A mode's own keys follow (M17: `hsm17.*`; NXDN: `hsnxdn.*`; YSF: `hsysf.*`; D-STAR: `hsdstar.*`) |
