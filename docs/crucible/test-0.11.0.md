<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->

# v0.11.0 radio test sheet

The owner's checks still open on the 0.11.0 cards (Regula, milestone 0.11.0), one sitting per radio. Install the
release/0.11.0 build on each radio first. Each step can be done away from the computer, except the hotspot rows,
which need the computer that runs MMDVMHost or Pi-Star. After the sitting, plug the radio in and read the counters
in the last column: `tools/rfoundry_debug.py view` prints every section; filter it, for example
`tools/rfoundry_debug.py view | grep -E '^(hs|hsair)\.'`. A key written `.x` takes the first word of the full key
before it: after `hs.guard_trips`, `.duty_fill` is `hs.duty_fill`. They are RAM counters, so read them before you
power the radio off. Results go in the card (Regula) and the bring-up records (`tools/bringup.py`).

| Mark | Needs |
|---|---|
| RX | Receive only. Nothing transmits |
| TX-load | Transmits into a dummy load, with a wattmeter |
| TX-2 | Transmits to a second radio, which listens |
| TX-air | Transmits to a repeater, a hotspot or a reflector on the air |

Nothing on this sheet transmits until you run it. Cards marked *pending* are not merged yet: test them only on a build
that has them. The sheets of 0.8.0 ([test-0.8.0.md](test-0.8.0.md)) and 0.9.0 ([test-0.9.0.md](test-0.9.0.md)) still hold the
rows of their cards.

The hotspot now limits its transmissions on every radio (u129,
[the Hotspot docs](../../site/crucible/docs/hotspot.md#transmit-limits)): at most RF level 64 of 255 (about 25 %),
180 s a key-up, a 50 % duty budget over 600 s, then a cool-down with COOLING on the hotspot screen. A hotspot row
that runs longer than that stops on purpose.

## Every radio: D-STAR transmit (u130)

On each radio: every build has D-STAR TX (KF8S, 2026-12-04). A D-STAR
channel (Codeplug Editor, Mode D-STAR); Settings > My radio > D-STAR callsign set. The ID-52 and the TH-D75 listen on
the same frequency, then a D-STAR repeater or your access point.

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u130 | Simplex, UR empty (CQCQCQ), the Radio tab's TX message set, Send D-PRS On with a position. Key up and talk 10 s; once again with the ID-52 and TH-D75 joining late | Both radios play clean voice, show your callsign and suffix, the message and your position; a late listener still plays | `dstar.tx`, `.tx.no_call`, `.tx.deny`; `dstar.tx_calls`, `.tx_filler`, `.tx_underruns`, `.tx_syms` | TX-2 |
| 2 | u130 | Through a repeater: RPT1 `<call> B`, RPT2 `<call> G` (or your access point in both). Talk, then type `REF001CL` in UR and key up briefly to link; `U` to unlink | The repeater passes the voice; the ID-52 and TH-D75 hear it through the repeater; the link and unlink take | as row 1 | TX-air |
| 3 | u130 | Settings > My radio > D-STAR callsign empty, and no YSF callsign | Home shows "No callsign"; PTT does not transmit | `dstar.tx.no_call`, `.tx.deny` | RX |

## DM-32

The DM-32 sitting needs a Raspberry Pi with Pi-Star, or a computer with MMDVMHost, on the radio's USB port
([Hotspot docs](../../site/crucible/docs/hotspot.md)). Use your own network access (BrandMeister or TGIF for DMR,
an M17 reflector, an NXDN reflector, a YSF reflector, a D-STAR reflector) and a second radio for each mode near the
hotspot.

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u121 | Pi-Star: USB MMDVM modem on the radio's port, simplex DMR, one frequency, network slot 2, RFLevel 100. Call a talkgroup from the second radio; then listen to a network call | The hotspot screen shows READY, then RX RF with your call, then TX NET with the network call; the second radio hears it. Wattmeter (if the antenna port is on the dummy load for a moment): about 25 % power, not full | `hs.running`, `.starts`, `.rf_bursts`, `.rf_frames_up`, `.rf_lost`, `.net_frames`, `.net_calls`, `.net_dropped`, `.tx_rejected` | TX-air |
| 2 | u121 | MMDVMHost: `Duplex=1` with equal RX and TX frequencies (MMDVM SFR; Pi-Star cannot start it). Call on TS1 from the second radio | The call is repeated on TS2 and goes to the network | `sfr.on`, `.rx`, `.repeated`, `.tx_bursts`, `.up`, `.up_lost` | TX-air |
| 3 | u122 | M17: MMDVMHost with M17Gateway, DMR off, M17 on (Hotspot docs, M17 in hotspot mode). Call from a second M17 radio, then a reflector call | The hotspot screen shows M17, the CAN and the callsigns; both directions play | `hsair.call`, `.net_frames`, `.net_refused`, `.tx_keyups`, `.tx_frames`, `.rx_frames`, `.rx_eot`, `.rx_lost`, `.takes`, `.gives`; `hsm17.lsf_ok`, `.lsf_bad` | TX-air |
| 4 | u122 | NXDN: MMDVMHost with NXDNGateway, DMR off, NXDN on, RAN 1 (Hotspot docs, NXDN in hotspot mode). Call from a second NXDN radio, then a reflector call | The hotspot screen shows NXDN, the RAN and the unit ID and group; both directions play | `hsair.*` as row 3 | TX-air |
| 5 | u129 | Hotspot on the dummy load. Send one network call longer than 180 s (a long parrot or a held talkgroup), then call again | The transmission stops at 180 s; the hotspot screen shows COOLING for about 20 s; Pi-Star logs NAKs from the modem; the next call goes out after it. Note the NAK line's text in MMDVMHost's log for the docs | `hs.cooling`, `.guard_trips`, `.guard_duty_trips`, `.duty_fill`, `.net_dropped` | TX-load |
| 6 | u132 | Not a hotspot: an M17 channel. A second M17 radio calls you with a destination, then to @ALL, then on another CAN. Once with the Large text setting On | Home's talk line shows SRC→DST, or SRC alone for @ALL or when it does not fit; the chip shows the call's CAN in the RX color while it is heard | `m17.rx`, `.rx.played`, `.rx.src`, `.rx.dst`, `.rx.can`; `m17.run.can` | RX |
| 7 | u122 | YSF: MMDVMHost with YSFGateway, DMR off, YSF on, `LowDeviation=0` (Hotspot docs, YSF in hotspot mode). A DN call from a second YSF radio, then a reflector call | The hotspot screen shows YSF, the DG-ID and the callsigns (ALL for a call to all); both directions play | `hsair.*` as row 3; `hsysf.head_ok`, `.head_bad`, `.lodev` (0) | TX-air |
| 8 | u122 | D-STAR: after the D-STAR transmit rows above pass on this radio. MMDVMHost with ircDDBGateway or DStarGateway, DMR off, D-Star on, `Callsign` and `Module` set (Hotspot docs, D-STAR in hotspot mode). A call from the ID-52 or TH-D75, then a reflector call; once more with the radio joining late (start the hotspot mid-call) | The hotspot screen shows D-STAR and the power, then MY → UR (CQCQCQ for all), or `RF ?` for the late call; both directions play, and the Icom or Kenwood shows the network caller's callsign. The HR_C7000's D-STAR transmit is unproven on air until then | `hsair.*` as row 3; `hsdstar.hdr_ok`, `.hdr_bad`, `.hdr_fixed`, `.hdr_tx`, `.eot_rx`, `.late`, `.tx_silence`, `.tx_resync` | TX-air |

## DM-36, DB25-D PRO: the hotspot (u121, u122)

The hotspot rows of the DM-32 on these radios, with the same Pi-Star or MMDVMHost set-up. The DM-36 also has the split
duplex pair (the DB25-D PRO does not).

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u121 | DM-36: DM-32 rows 1 and 2 (Pi-Star simplex DMR, then MMDVMHost SFR) | As DM-32 rows 1 and 2 | As DM-32 rows 1 and 2 | TX-air |
| 2 | u122 | DM-36: DM-32 rows 3, 4, 7 and 8 (M17, NXDN, YSF, D-STAR in hotspot mode) | As DM-32 rows 3, 4, 7 and 8 | As those rows | TX-air |
| 3 | u121 | DB25-D PRO: DM-32 rows 1 and 2 | As DM-32 rows 1 and 2 | As DM-32 rows 1 and 2 | TX-air |
| 4 | u122 | DB25-D PRO: DM-32 rows 3, 4, 7 and 8 | As DM-32 rows 3, 4, 7 and 8 | As those rows | TX-air |

## DM-32, DM-36, DB25-D PRO: the transmit guard's levels (u129)

The guard's defaults (RF level 64 of 255, 180 s a key-up, a 20 s cool-down, 50 % duty over 600 s) are not measured on
any radio: no hardware page has PA heat data, and none of these radios reads a PA temperature. These rows find each
radio's level before a board gets its own `hotspot_power_cap` (`board_t`, mmdvm-protocol.md 2.15). Until then every
board keeps the defaults. A level above 64 needs a build with a raised `hotspot_power_cap`: ask for one.

The same run for each candidate, on each band:

1. The antenna port on the dummy load, with a wattmeter (or the SDR through the attenuator); the radio on a bench supply,
   not the battery.
2. 30 minutes of 60 s keyed, 60 s off (50 %): a Pi-Star hotspot with a parrot or held talkgroup on a timer.
3. Then one key-up of 180 s.
4. At the start and the end of each key-up: the output. During the run: the case temperature over the PA, with an IR
   thermometer, and the supply current.

Pass: the output drops less than 0.5 dB in a key-up. Stop at once if the case goes over 60 °C. Write the level, the
band, the watts, the highest temperature and the current in the card. A pass sets `hotspot_power_cap` in the board's
`board.c` and the run goes on its hardware page.

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u129 | DM-32 at RF level 64 (the 1 W step: 0.86-1.15 W measured), each band | Passes; about 1 W on the wattmeter | `hs.guard_trips`, `.guard_duty_trips`, `.duty_fill`, `.cooling` | TX-load |
| 2 | u129 | DM-32 at RF level 96 (the 2.5 W step), each band, on a build with that cap | A record: if it passes, 96 becomes the DM-32's cap | as row 1 | TX-load |
| 3 | u129 | DM-36 at RF level 64 (the "1 W" step, never measured), each band. Read its watts first | Passes; the wattmeter reading goes on its hardware page. Level 96 only after that reading, as row 2 | as row 1 | TX-load |
| 4 | u129 | DB25-D PRO at RF level 64 (the L- step: 87 % of the L table's drive, watts not measured), each band. Measure every step's watts first ([power-calibration.md](../testing/power-calibration.md)) | Passes; the steps' watts go on its hardware page. Level 128 (the L step) only after they are measured, as row 2 | as row 1 | TX-load |

## MD-9600: the Repeater image (u129)

Install the Repeater image with the flasher's Image choice (Update page > Image > Repeater, confirm). Write down the
results of rows 1 and 2: they set `hotspot_power_cap`, `hotspot_max_key_s`, `hotspot_cooldown_s`, `hotspot_duty_pct`
and `hotspot_duty_window_s` in `boards/md9600/board.c` and `docs/spec/hardware-md9600.md` 17. The image is not released
until then.

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u129 | Duty test. The radio on the dummy load, as a Pi-Star hotspot on a busy talkgroup (or the parrot in a loop) for an hour, on each band. Read the heat sink's temperature every 10 minutes. To test a level above the cap, ask for a build with a raised `hotspot_power_cap` | A record, not a pass: temperature against time, how often the guard stopped a key-up or a duty run, and the level used. The limits chosen from it keep the heat sink at a safe temperature | `hs.guard_trips`, `.guard_duty_trips`, `.duty_fill`, `.cooling`; `hs.net_frames`, `.net_calls` | TX-load |
| 2 | u129 | Wattmeter on the dummy load: Pi-Star RFLevel 100, then 50, then 10, a network call each | 100 and 50 give the capped level (about 25 %, the second step); 10 gives that step or less | `hs.tx_hz`, `hs.transmitting` during the call (tethered) | TX-load |
| 3 | u129 | Pi-Star simplex on the Repeater image, as DM-32 row 1. Then MMDVMHost SFR, as DM-32 row 2 | As DM-32 rows 1 and 2 | As DM-32 rows 1 and 2 | TX-air |
| 4 | u129 | Two MD-9600s on the Repeater image, each on a USB port: `tools/split_duplex_host.py --tx PORT --rx PORT --freq-in MHZ --freq-out MHZ --repeat`, the TX radio on the dummy load. Call on the input frequency from a third radio | The call is heard on the output frequency | The tool's status lines; on the TX radio `hs.cooling`, `.guard_trips` | TX-load |
| 5 | u129 | About shows the image. Then update back to Normal with the Image choice | About shows "Repeater build"; the flasher warns before each change of image; settings and channels stay; after the update, About shows the normal build and P25, NXDN, YSF and M17 are back | `ui.screen` | RX |
| 6 | u133 | Two MD-9600s on the Repeater image with Pi-Star (or MMDVMHost) through the bridge, as the Repeater page's two-radio section says: `tools/split_duplex_bridge.py` and its systemd units, `[Modem]` `Protocol=udp`, `Duplex=1`. The TX radio on the dummy load. A mobile calls a talkgroup on the input; then a network call. Then unplug the RX radio's USB for 10 s and plug it back | The mobile's call is repeated on the output and goes to the network; the network call goes out on the output. With the RX radio unplugged the TX radio unkeys within about 3 s and Pi-Star waits; the repeater works again after the replug without a restart | The bridge's log (`journalctl -u split-duplex-bridge`): "pair ready", "pair down", counts; on the TX radio `hs.*`, on the RX radio `hs.rf_bursts` | TX-load |
| 7 | u137 | The pair of row 6, the TX radio on the dummy load: keep the output busy (a held talkgroup with key-ups of at most 180 s and short gaps) for more than 5 minutes, so the time on air passes 50 % of 600 s | The TX radio stops at the full count; its hotspot screen shows COOLING; MMDVMHost logs NAKs; the repeater transmits again after the cool-down, once the count is half empty | On the TX radio `hs.guard_duty_trips`, `.duty_fill`, `.cooling` | TX-load |
| 8 | u133 | The pair of row 6 with MMDVMHost's `[CW Id]` `Enable=1`, `Time=1`, `Callsign` set. A mobile call through the repeater, then wait 2 minutes with no calls | After the unkey, the TX radio sends the callsign in CW on the output, and passes no call during the ID. The bridge logs "slot clock stopped (CW ID): uplink held" and the clock's return | On the TX radio `hs.cw_requests`, `.cw_sent`, `.cw_refused`, `.cw_wpm` | TX-load |

## Any one radio: D-STAR heard (u135)

Settings > My radio > Show D-PRS On. The ID-52 or the TH-D75 sends with a TX message and its GPS on.

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u135 | The Icom or Kenwood calls you; then a second call from it without a message (clear its TX message). Open Tools > D-STAR heard | The page shows "From <call>", the message in full and its age; Position of, Grid, Distance (with the radio's own position) and Position age. The second call leaves both | `dstar.last.msg`, `.last.msg_my`, `.last.msg_ms`, `.last.pos`, `.last.pos_my`, `.last.lat_e7`, `.last.lon_e7`, `.last.pos_ms` | RX |

## DM-32, DM-36, DB25-D PRO: link time optimization (u136)

These radios' builds now use link time optimization (LTO): the same code, compiled as one, about 49 KB smaller. The
rows check the paths it could change. Each row carries the mark LTO. Run them on each of the three radios
(rows 3 and 7 only where the radio has the feature). Before and after the sitting, read `tasks.` over the debug link:
`tasks.min_free` must stay above 0 and `tasks.heap_min_free` at 2048 or more. If any row fails, the fallback is one
line: `LTO ?= 0` in `platform/hrc7000/config.mk`.

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u136 LTO | DMR: receive a group call from a second radio, on TS1 and on TS2 | Clean voice, the caller's ID and name, no dropouts | `tasks.min_free`, `.min_task`, `.heap_min_free`, `.irq_free` | RX |
| 2 | u136 LTO | DMR: talk 30 s to the second radio, then a private call | The second radio plays clean voice with your ID | as row 1 | TX-2 |
| 3 | u136 LTO | DM-32 only: split duplex TX half (two radios with `tools/split_duplex_bridge.py`, Repeater docs), a mobile call through it | The call is repeated whole on its own slot | `tasks.free.radio`, `.free.host`, `.irq_free`; `hs.*` | TX-load |
| 4 | u136 LTO | M17: a call each way with a second M17 radio | Clean voice both ways; the callsigns show | `tasks.free.radio`, `.free.audio` | TX-2 |
| 5 | u136 LTO | YSF: a DN call each way with a second YSF radio | Clean voice both ways; the callsigns show | `tasks.free.radio` | TX-2 |
| 6 | u136 LTO | D-STAR: a call to a D-STAR radio (the D-STAR transmit rows above, if the build has D-STAR TX) | Clean voice; the callsign shows | `tasks.free.radio` | TX-2 |
| 7 | u136 LTO | DB25-D PRO only: update the radio with the installer (an update runs through the stub hand-over, which restores the loader's clock) | The update completes; the radio starts the new version; settings and channels stay | `crash.valid` (0) | RX |

## Any one radio: Monitor (hold) (u104)

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u104 | Settings > Keys: a side key's press to Monitor (hold). On an FM channel, hold it; let go | The squelch opens while held and closes at the release | `monitor`, `squelch` | RX |
| 2 | u104 | On a DMR channel, hold it while calls on other talkgroups or color codes are on the frequency; let go | Digital monitor is on while held: other calls play; at the release the filters return; a call that started while held plays to its end | `dmr.hear_all` | RX |
| 3 | u104 | Turn digital monitor on with Monitor toggle first, then hold and release Monitor (hold) | Nothing changes: digital monitor stays on | `dmr.hear_all` (1 throughout) | RX |

## Off the radio: the SDR bench

| Card | Do |
|---|---|
| u131 | Record a Yaesu radio (FT-70D, FT-5D or similar) on the SDR bench: DN with DG-ID 0, DN with TX DG-ID 27, V/D mode 1 if the radio can, and VW. Decode each with `tools/bench/ysftool.py fich FILE`; paste the text into the card. The steps are in u131's note. Recordings stay out of the repo |
