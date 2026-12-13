<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 David Behnke -->

# KF8S Fork Changelog

Changes added to `kf8sfork`, now Crucible, from its first feature commit on November 23, 2026, through
v0.14.0.
This lists fork-specific changes, not the features inherited from upstream RadioFoundry.
See the [usage and testing guide](README.md) for menu paths and test instructions.

## v0.14.0, December 13, 2026

- **The radio rejects incomplete programming command headers.** If the connection stalls before a command header
  arrives in full, the radio rejects it and drops the pending write sector when applicable. From RadioFoundry.
  Not yet checked on a radio.
- **No click each second on the APRS frequency.** On the DM-32UV and DM-36 with APRS receive on, a receive
  start that failed (right after a digital channel, for example) switched the speaker route off and on again, once a
  second while it kept failing. A failed start now leaves the speaker alone. From the DM32-nxdn-p25 fork. Not yet
  checked on a radio.
- **No click or low first word at key-up on P25 and YSF VW.** The microphone's switch-on burst in the first
  20 ms of a transmission was encoded, and it also set the transmit leveling as if you had shouted. That block now goes
  out as silence and the next one fades in. From the DM32-nxdn-p25 fork. Not yet checked on a radio.
- **Digital monitor on DMR only when it is on.** With Quick > Monitor on an FM channel, a change to a DMR channel played
  every talkgroup on any color code and slot while Digital monitor read Off. The FM monitor no longer counts as
  digital monitor. From the DM32-nxdn-p25 fork. Not yet checked on a radio.
- **Dual watch keeps an FM reply that starts as a look is due.** A reply that opened the squelch just before the radio's
  short look at the other channel was cut off by the look; the radio now holds the reply. From the DM32-nxdn-p25 fork.
  Not yet checked on a radio.
- **SNMP does not answer over the air unless you turn it on.** On radios with the SNMP agent (the DM-32UV, DB25-D PRO
  and DM-36 images), any station could send a DMR IP packet to the radio's ID, read its status with the community
  `public` and make it transmit the answer. The agent now drops requests that arrive over the air until you allow them:
  `tools/rfoundry_debug.py snmp set flags rf_on`, or set `rfoundryAgentRfAnswers.0` true over SNMP on the USB link with
  the write community. This applies after the update to every radio, also one that answered the air before. SNMP over
  USB works as before. Writes over the air still also need `rf_write` and a write community. Events you send to an RF
  manager radio (`snmp set rf_manager`) are not affected. Not yet checked on a radio.
- **Scan stops on a CTCSS repeater on every radio.** While an FM carrier is present, scan now waits up to 700 ms from
  tuning the channel for its CTCSS tone, as the MD-9600 has since v0.9.2. Before, the other radios gave the tone 425 to
  500 ms, and a slow match (a weak repeater) let the scan pass the channel. Empty channels are scanned
  as fast as before. Not yet checked on a radio.
- **DB25-D PRO: scan keeps its 150 ms listen per channel.** RadioFoundry's bench timing for this radio came in with the
  upstream merge, but its 110 ms listen is not used: the v0.13.2 scan fix was confirmed on a PRO at 150 ms.
- **AT-D578UV AES receive keeps voice frames in order.** The SCT driver aligns the first burst with the privacy
  header and gives the modem time to deliver the matching voice frames. From RadioFoundry. Replayed in the host
  harness on Crucible. Upstream checked it on a radio.

## v0.13.3, December 12, 2026

- **Battery percentage holds while you transmit.** On the MD-UV380, MD-UV390 (the Plus 10 W too) and DM-1701, the
  percentage counted down while PTT was held, to 0 on a long transmission at high power, and climbed back slowly after.
  The status line read the battery itself, under the transmitter's load. It now shows the radio's battery reading,
  which is taken once a second but not while transmitting or for 3 s after, as the low battery warning already was.
  The same holds on every radio. KF8S confirmed on an MD-UV380/390 that the percentage holds; no DM-1701 result yet.
  Published first as a test release, then as the latest release the same day.

## v0.13.2, December 12, 2026

- DB25-D PRO: scan stops on a busy FM channel, simplex or repeater, with or without a tone. The PRO's BK4819
  decides "carrier" a little after each retune, and since v0.8.0 the zone scan left every channel 25 ms after tuning,
  before that decision came. Such a channel now keeps the full 150 ms listen. A DB25-D with the FD6818 chips is not
  changed. A DB25-D PRO owner confirmed that scan now stops. Published first as a test release, then as the latest
  release the same day.

## v0.13.1, December 12, 2026

- DB25-D PRO: the radio receives again. v0.13.0 read the RF chips too fast after a change in RadioFoundry, and a
  radio with the FD6818 chips found none: it received nothing, and scan never stopped. Each read now waits as long
  as before v0.13.0. Checked on a DB25-D with an FD6818: the chips are found again, and a zone scan stops on a
  busy FM channel. A DB25-D with two BK4819 chips, and the DM-32UV and DM-36 (same bus code, reads now slower by
  a few microseconds) were not tried.

## v0.13.0, December 11, 2026

Nothing in this release was checked on a radio before it went out.

- **Dual watch: the channel in green or red.** During a call, the name row of the channel you hear is filled green
  and a rounded green outline goes around it; while you transmit, the selected channel's row and outline are red.
  Transmitting stays on the dual watch Home. Each theme keeps its text readable on the row; a display without color
  shows the row inverse with an outline in its ink. Large text fills its line the same way. Not yet checked on a radio.
- **Experimental squelch removed from releases; the DM-36 gets the DM-32UV's squelch fix** (Regula u111, Dave,
  2026-12-11). The DM-32UV's FM squelch fix from v0.10.1 (u193: the squelch takes the signal strength over a learned
  noise floor into account) now runs on the DM-36 too, with the DM-32UV's values. It is not yet checked on a DM-36.
  Settings > Talk & listen > Experimental squelch is gone on every radio. The DM-32UV and DM-36 had it On-Auto by
  default; a radio that had it On-Auto or On-Manual uses the normal FM squelch after the update: the RX tone no longer
  holds the squelch through a fade, and the noise floor line no longer blocks opens. The choice and the manual floors
  stay in the radio's settings, unused. The code stays in the tree (`CONFIG_SQL_TONE_HOLD=y` builds it). About 2 KB
  of flash and 230 B of RAM go back.
- **Messages > APRS sent** (Regula u216). The last four APRS messages you sent since power-on, with the recipient, the
  whole text and what became of each: Waiting to send, Waiting for ACK, Acknowledged, No ACK, Rejected, Replaced, Sent
  or Not sent. The radio hears the acknowledgment only on the APRS frequency in FM. Not yet checked on a radio.
- **Try Crucible, MD-9600 photo** (Regula u214). The channel selector is the knob at the upper right, as on the radio.
  It was on the volume knob at the lower left, which now does nothing.
- **Number keys: a job for a long press, and Jump to channel** (Regula u105). With Settings > Keys > Number keys on
  Shortcuts, Key 1 hold to Key 9 hold give each key a second job; they do nothing until you set one, and none makes the
  radio transmit. Hold 0 for the list. The # menu gets 4 Jump to channel: type a number or name, OK goes there. Rooms,
  in YSF, moves from 4 to 5. Not yet checked on a radio.
- **Codeplug Editor: choose what to write** (Regula u215). Write to Radio shows the radio it is about to write and lets
  you choose: channels, zones, contacts and other data; identity; radio settings; key mappings; DMR ID database. What you don't
  select stays as it is on the radio. This replaces the "Keep this radio's name, DMR ID and boot text" box. To
  program another person's radio, Identity takes their name, DMR ID and callsigns for that write only: your codeplug keeps
  yours. The radio is read again before each write, so a key or setting changed on the radio isn't undone. Over a programming cable that
  can take about 14 s longer. Not yet checked on a radio.
- **Seven DMR fixes from RadioFoundry.** AT-D578UV: privacy and AES calls no longer lose every other voice burst.
  DM-32UV, DM-36 and DB25-D PRO: a DMR transmission with USB traffic (CPS, the debug link) no longer resets the radio,
  as the radio has more CPU headroom while it transmits. DB25-D PRO: DMR receive works from a transmitter up to about
  1 kHz off frequency. Hotspot image on the DM-32UV, DM-36 and DB25-D PRO: single frequency repeat keeps the whole
  call. All radios: Reply and Delete in an open DMR message act on that message when a new one arrives, and DMR data
  with a wrong block coding rate is rejected. Not yet checked on a radio.

## v0.12.0, December 11, 2026

Nothing in this release was checked on a radio before it went out.

- **Home and the call screens** (Regula u208, u211). A call shows its callsign twice as large, in a color of its own.
  Home on a digital channel lists the last stations heard, each once. Home's details have colors, and the signal meter
  rises like a hill. The newest station in the list has its talkgroup, and a private call is marked. On the MD-9600's
  display the talkgroup is beside the callsign and the ID goes where there is no room. Not yet checked on a radio.
- **Number keys as shortcuts** (Regula u209). Settings > Keys > Number keys: Search, the default, leaves the keys as
  they were. Shortcuts gives each number key a job on Home: 1 Scan, 2 Power, 3 Talkgroup, 4 Zones, 5 Channels, 6
  Contacts, 7 Dual watch, 8 Monitor, 9 Satellite, 0 the list, and # dialing, the last caller and recent calls. The rows
  Key 1 to Key 9 change them. No shortcut transmits. Not yet checked on a radio.
- **Satellite: how high the next pass gets** (Regula u212). Until the tracked satellite rises, its screen shows the
  coming pass's maximum elevation, labeled Max. From rise to set it shows the elevation now, as before.
- **The radio's web control page is on the MD-9600 only** (Regula u210). On the other radios the page shows the status
  and the screen, without the keys, and programs that use the radio's `/ws` connection no longer work.

- **Menus as icons, with the same keys on every radio** (Regula u210). On a color display the menu, Tools and Settings
  are grids of icons; Settings > Display > Menu style: List brings the lists back. Each entry has one number key on
  every radio and image, in grid and list, and **many of them moved**. Tools: 1 Scan, 2 Identify signal (Mode search
  before), 3 Tone search, 4 APRS, 5 Position, 6 Satellite, 7 Roaming, 8 RSSI graph, 9 More. Settings: 1 Sound, 2
  Display, 3 Talk & listen, 4 Keys, 5 Power saving, 6 Location, 7 Connections, 8 My radio, 9 More. The menu's key 8 is
  the APRS stations heard. Quick settings are in color. Not yet checked on a radio.

## v0.11.1, December 11, 2026

Nothing in this release was checked on a radio before it went out.

- **Mode search** (Regula u202). Tools > Mode search tries each digital mode on the VFO's frequency, receive only, and
  shows the one it hears with its color code, DG-ID, RAN, NAC or CAN. **Use on VFO** keeps the mode. Not in the Hotspot
  images or the GD32 version of the AT-D578UV.
- **YSF caller positions** (Regula u201). A DN or V/D mode 1 caller's position shows as distance and direction, or as
  coordinates when the radio has no position of its own. Settings > Location > Send in YSF calls sends this radio's
  position. It is Off, also after every update, and turning it on warns that gateways may pass it on to APRS. Not sent
  in VW calls, and not in the Hotspot images.
- **YSF Rooms connects to current gateways** (Regula u200). A connect reply from a YSFGateway newer than May 2025 read
  as not connected.
- **Satellite elevation** (Regula u205). The tracked satellite's screen shows its degrees above the horizon.
- **DMR data** (Regula u204, RadioFoundry #1678 and #1692, by schwartznet). A preamble goes ahead of each data
  response, so a radio just back from transmitting hears it. The AT-D578UV's modem can finish a packet that lost a block.
- **Codeplug Editor: the radio's name is written** (Regula u207, issue 237). The choice to keep a radio's name, DMR ID
  and boot text is no longer remembered for good, and it no longer holds back changes to the codeplug's own radio. The
  reporter has not confirmed it yet.

## v0.11.0, December 10, 2026

- **AnyTone AT-D578UV, Experimental** (Regula u198). From RadioFoundry's bring-up (#291, Spencer Fowler): two
  images for one radio, `d578uv` for the GD32 version (radios built until mid-2022) and `d578uva` for the AT32 version.
  The installer asks which version the radio shows (GD_Ver or AT_Ver) and installs through the radio's own update
  mode. FM, DMR, P25 and NXDN, APRS, GPS and Bluetooth PTT come from upstream's bring-up; on the AT32 version, tones,
  APRS and P25/NXDN transmit are not confirmed yet. No Hotspot image: the radio's DMR chip keeps the voice frames
  (ADR 013 R7a). The GD32 version has 96 KB of RAM, and Crucible's core needs about 10 KB more than upstream's: it keeps
  FM, DMR with roaming, YSF DN and VW, NXDN, P25, M17, dual watch, GPS and channel and zone editing, and leaves out
  voice prompts, APRS, DMR data (SMS, positions, ARS), DMR call alert and radio check, DMR privacy, SQL tone hold, the
  crash screen, support info and smaller extras (`boards/d578uv/config.mk`, KF8S 2026-12-10). The AT32 version keeps them all. The DMR chip's boot block is BSD-3-Clause-Attribution; its license and acknowledgment ship in the
  release ZIP (`LICENSES/`, `CREDITS.md`). Not yet checked on a radio here.
- **Upstream sync** (RadioFoundry main 9ffe1586, #435): the Split key (Talkaround/Rev, key function 36) beside the
  Talkaround and Repeater reverse keys, upstream's AES replay and DMR slot fixes, Dual Watch labels, the temperature
  sensors, and the flasher's variant and AnyTone update mode support.
- **M17: the caller on the talk line** (Regula u132). With Large text, Home's talk line shows the caller and the
  destination of an M17 call (`SRC→DST`), or the caller alone for a call to all or when both do not fit. While a call
  is heard, the CAN on Home is the call's, in the receive color. From mjwgeek (WG5EEK)'s patch in DM32-nxdn-p25.
- **More free flash on the DM-32UV, DM-36 and DB25-D** (Regula u136). Their firmware is now built with link time
  optimization: the same features in about 49 KB less flash, room for what comes next. Untested on the radios.
- **Voice prompts in every build** (Regula u80). Builds for radios with room for a voice pack now include voice
  prompts. The radio stays silent until you load a pack on the site's Voice prompts page; then Voice prompts is set to 1.
  Settings > Sound > Voice prompts sets how much it says.

- **Voice prompts: settings and two key functions** (Regula u80, builds with voice prompts). Settings > Sound >
  Voice prompts (Off, 1, 2, 3) and Callsigns (Letters, Phonetic). Say again and Say status are key functions; hold
  SK3 for Say status. Both speak at every level, Off included. About shows the voice pack's language and version.
  The radio speaks only with a voice pack loaded.
- **Voice prompts: the radio speaks its own changes** (Regula u80, builds with voice prompts). Level 1 says the channel
  number on a change and the mode; level 2 also the zone and channel names, the VFO frequency and the channel a scan
  stops on, once the call is over; level 3 also the caller after a received call. Any key stops a prompt. On DMR the
  call plays 12 dB quieter while a prompt plays.
- **Voice prompts: menus speak** (Regula u80, builds with voice prompts). At every level but Off, a key in a menu says
  the new screen's title, the row you move to and its value, or a changed value. A list of channels, contacts, zones,
  messages or calls says the name only. A text the pack has no clip for is silent, never spelled. Voice packs now hold
  each clip under its translation too, so a translated radio finds it.

- **Voice prompts: typed text and the talk target** (Regula u80, builds with voice prompts). Each letter or digit you
  type in a name, a message, Find or the VFO entry is said, and a deleted one; the text editor says its field and the
  text in it when it opens. At levels 2 and 3, a new talk target is said ("Talking to TG 3100"). A row such as "Talk
  to TG 91" says "Talk to", then the target.

- **Voice prompts: loading a pack** (Regula u80, builds with voice prompts). `tools/cps_fast.py voice <file.cvp>`
  loads a voice pack over USB while the radio runs; no restart. Only the changed 4 KB blocks move. A cut load leaves
  no pack, never half of one: the radio plays beeps until a pack loads whole. With Voice prompts Off, a loaded pack
  turns them to 1. VERSION lists `VOICE_PACK`.

- **Voice prompts page on the site** (Regula u80). The site's Voice prompts page (in the menu as Voice) loads a
  `.cvp` file into a radio over USB from the browser. It checks the pack first and shows its language, version and
  size. Only the changed parts are written; the same pack again writes nothing.

- **Settings and codeplug change, DM-32: a smaller room for the DMR ID database** (Regula u80). Voice prompts take
  the megabyte of data flash below the native codeplug, 0xE00000 to 0xEFFFFF, as on the DM-36. The ID database's room
  (256 KB at 0x750000, then from 0x7D8000) now ends at 0xE00000, not 0xF00000: 6.4 MiB, was 7.4 MiB. The Codeplug
  Editor offers that room on every DM-32 build, voice prompts on or off, since it can't tell which build a radio runs.
  A database stored past 0xE00000 is not used on a build with voice prompts: the radio shows no names from it, and
  the debug link's `iddb.too_big=1` says why. Load a smaller database. Channels, zones, contacts and settings do not
  move.
- **Monitor (hold) key function** (Regula u104). A side key set to **Monitor (hold)** keeps digital monitor on only
  while it is held, on DMR, NXDN, conventional P25 and M17 channels; on FM it opens the squelch while held, as
  **Monitor**. A call heard at the release plays to its end. With digital monitor already on, the key does nothing.
  Press only, side keys only; no key's default changes.
- **Key function numbers** (forward merge of v0.10.0). Talkaround and Repeater reverse (v0.10.0) keep key functions
  31 and 32. Say again, Say status and Monitor (hold) are now 33, 34 and 35, and debug link keys 57, 58 and 59. Keys
  set on a 0.11.0 test build need setting again. No release is affected.
- **Voice prompt settings moved** (forward merge of v0.10.0). Voice prompts and Callsigns are now kept in the FM
  flags byte, since v0.9.1 uses their old byte for Scan display. Settings from a 0.11.0 test build read Off,
  Letters. No release is affected.
- **D-STAR stays off** (KF8S, 2026-12-09). D-STAR receive, transmit and the hotspot's D-STAR mode are not in the
  0.11.0 images. Their code stays in the tree, switched off.

## v0.10.1, December 10, 2026

A fix release. Radio checks for these changes are still open.

- **DMR repeaters.** The radio sends no more wake-up requests than configured. Digital monitor no longer lets
  another repeater's burst skip the wake-up. A second repeater drop after a re-wake ends the transmission. Polite
  access also waits for data on the channel's own color code and slot.
- **DMR transmit.** The talk target and privacy setting stay fixed for the whole transmission. The transmit time-out
  counts from the PTT press, and the transmission ends at the on-air boundary when the limit is reached. On
  transmissions longer than about 90 seconds, the voice header again alternates with talker alias and GPS
  data, so late-entry receivers still see the caller.
- **DMR receive.** A voice gap longer than the call can account for ends the call. When a call's terminator and
  the next call's header are both lost, the radio no longer shows the old caller on the next call.
- **Hotspot image.** Split-duplex embedded data (talker alias, GPS) is assembled from one superframe only.
- **Scan.** When scan leaves a stop, the DMR reply window ends.
- **NXDN.** Scrambled voice continues through one SACCH error. 9600 EHR control slots give no voice when the LICH
  is lost.
- **APRS.** In Both mode, the DMR report goes out before the FM beacon retunes the radio.
- **DM-32UV FM squelch.** The squelch value now includes an RSSI credit over a learned noise floor, from
  RadioFoundry #1615, so weak stations should open the squelch. This change is not yet checked on a radio.
  The DM-36 keeps the previous squelch.

## v0.10.0, December 8, 2026

- **Upstream sync.** The Codeplug Editor imports CSV channels without a usable TX frequency as receive-only.
  FM busy-channel lockout uses the live squelch state. Battery saver waits for tone acquisition. On the FD6818 path,
  releasing PTT on a split-frequency DMR channel restores the receive setup. Repeater Talkaround and Reverse are programmable keys.
- **Microphone input.** The new Mic input 0 is the previous -4 for FM and digital voice. Updates preserve saved
  hardware levels. FM Mic gain stays adjustable while DMR Mic AGC is on. Mic input auto remains disabled.
- **Browser flasher.** WebUSB checks the model and mode before backup or write. MD-UV380 power confirmation follows
  the selected image and write connection.
- **DMR Emergency** is disabled in the release images. The [sync review](../crucible/upstream-sync-0.10.0.md)
  records per-change outcomes and the remaining hardware checks.

## v0.9.2, December 7, 2026

- **FM scan with CTCSS.** At the default scan dwell, the MD-9600 gives its decoder up to 700 ms from retune
  to recognize a receive tone while a carrier is present. The decoder starts from the ADC bias after each retune.

## v0.9.1, December 7, 2026

- **Digital transmit stability.** Microphone analysis and the live meter run in **Mic test**. Digital TX AGC
  continues to feed the voice encoder. This change addresses a reboot reported during DMR transmit on the DM-36.
- **GPS first-fix beep** (Regula u147). Turn on **Settings > Location > Fix beep** on a GPS-equipped radio to hear
  one tone at the first valid fix after power-on. The tone waits until the radio is idle. The setting defaults to Off.
- **Satellite position marker** (Regula u154). The MD-9600's monochrome satellite plot uses a larger diamond
  with a clear edge so the current position stands out over the predicted track and grid.

## v0.9.0, December 6, 2026

- **DM-32UV and DM-36 power levels.** Both radios show **-L**, **L**, **M**, **H**, and **H+** on each band.
  **L**, **M**, and **H** use the radio's own factory **Low**, **Mid**, and **High** drives. **-L** follows **L**
  and **H+** follows **H** until tuned. The Codeplug Editor can tune all five power levels and all three
  calibration rows at each frequency point. The radios store overrides separately from factory calibration.
  **Guided calibration** uses a wattmeter and dummy load to set the five levels at an editable frequency, with
  separate profiles for VHF and the lower and upper portions of 70 cm.

- **Transmit microphone audio.** Mic test reads the handheld microphone on the DM-32UV and DM-36. **Mic input**
  starts at 0 for new settings and for radios that used Mic input auto. Use **Up** or **Down** in **Mic test** to
  adjust it. P25 and YSF VW filter low-frequency rumble before the vocoder with Digital AGC TX on.

- **Experimental P25 receive smoothing.** **Settings > Talk & listen > P25 RX smooth (exp.)** changes how the
  radio reconstructs received P25 speech. It defaults to On for the DM-32UV and DM-36 and Off for other radios.
  A change applies to the next call.

- **Last caller scan display** (Regula u148). Settings > Display > Scan display offers **Traditional** and
  **Last caller**. Last caller keeps the most recent channel and digital caller visible while the zone scan
  continues. In either display, **# > Go to last heard channel** stops the scan and selects that channel.

- **Keys in the Codeplug Editor** (Regula u117). The Radio tab has a **Keys** section: Settings > Keys for each
  key the radio lets you assign, a press and a long press. The rows are the keys of the radio connected, else of the
  radio the codeplug is made for, else of the radio picked there. Each list offers only what that radio's firmware has.
  **Write to Radio** lists the keys a write changes before it starts. Radios now report how many key functions their
  firmware knows (debug link VERSION `keys=`); a radio with older firmware is offered the functions of v0.8.0.

- **DMR talkgroups on a channel** (ADR 010, Regula u78). **Next talkgroup** and **Prev talkgroup** key functions,
  and a fourth knob job, **Talkgroup** (also in **Selector toggle**'s cycle): each step talks for now to the next
  talkgroup of the channel's list, the channel's talkgroup then its RX group list, round again. "No talkgroup list"
  when the channel has none. A talk target chosen for now draws Home's arrow inverted; **Back** on Home or a channel
  change ends it.
- **A group call PTT doesn't answer is marked** (ADR 010 D3). The call screen inverts the talkgroup line of a group call
  that isn't on your talk target (a listen list talkgroup, digital monitor, or "Other TG: not played"); an all call or a private call is never
  inverted. With a key set to **Call back**, the hint reads "Call back: this TG".
- **Call back goes back** (ADR 010 D4). During a call it takes the call playing. Pressed when the talk target is
  already that call's, it returns to the channel's talkgroup ("Default: TG ...").
- **The call screen's hint is shown again.** Since the receive meter took the hint row, "PTT replies" and "MON:
  digital monitor" were hidden during a call. The hint now takes the free row above the meter; on a small screen
  without one, the meter keeps its row.
- **Fix: with Reply window 0, the call hint said "PTT replies"** though no reply window opens. It now names where PTT
  goes, "PTT: TG 3100".

## v0.8.2, December 4, 2026

- **Satellite: a tone keeps the wait quiet** (reported on v0.8.1 by Captain Don, MD-UV380 family). While the radio
  waited for a pass, a squelch burst could still come through now and then: a carrier or noise under a low squelch
  level's line. Now the radio waits with an RX tone that no one sends (CTCSS 254.1 Hz, **R254.1** on Home), so nothing
  opens it until AOS. At AOS the tone goes (carrier squelch for the pass), and the end of tracking gives the channel
  its own RX tone back. The TX tone (the uplink's 67.0 Hz) never changes. Monitor still opens the squelch.

- **DM-32UV: 500 mW from the radio's own calibration** (from RadioFoundry, Regula u143). 500 mW was one fixed drive
  for every DM-32UV, set just over one radio's amplifier turn-on. On another radio that drive could sit under its
  turn-on: a hotspot heard such a radio at 1 W but not at 500 mW. 500 mW now follows each radio's own 1 W and
  2.5 W settings and reads 0.6-0.75 W, a margin over the turn-on. Untested on the radio.
- **Power tuning on the DM-32UV** (Regula u77). The Codeplug Editor's **Power tuning…** now works on the DM-32UV:
  your own drive for the factory calibration's low, mid and high rows at its five points per band, kept in a sector of
  its own. The factory calibration is only read, never written; **Back to factory** removes your values. Because 500 mW
  is made from the rows, the radio refuses values that would take 500 mW under its minimum drive (994, or the factory
  drive where that is lower), so the rows that 500 mW comes from can go down only a little. On UHF every level is made
  from the high row alone, so the low and mid rows show in gray as **not used**. Values can't go over the factory's
  top until a wattmeter check sets the radio's cap. Not on the DM-36: its RF output isn't checked. Untested on the
  radio.
- **A restore keeps the power tuning** (Regula u77). Restoring a DM-32UV backup no longer writes the backup's power
  tuning sector: the radio keeps its own.
- **MD-9600: no buzz from the external speaker while you transmit DMR** (a user report). After a key press or PTT the
  speaker amplifier stays on for 30 s, so the next beep plays at once. During a DMR transmission at high power that
  idle amplifier picked up the transmitter's pulses and gave a "motorboat" buzz. Now the amplifier stays off while the
  radio transmits, in every mode, unless a beep plays. After the transmission it stays on for the next beep, as before.
  Untested on the radio.

## v0.8.1, December 4, 2026

- **A Hotspot image for every radio** (Regula u144, [ADR 013](../crucible/adr/013-md9600-repeater-image.md)
  revision 2). Each radio has a second image in the same release: the MMDVM hotspot in DMR, YSF, NXDN and M17 for
  Pi-Star or MMDVMHost, the single frequency repeater, and two radios as one duplex repeater through
  `tools/split_duplex_bridge.py` (not on the DB25-D PRO). The radio stays a DMR, FM, YSF, NXDN and M17 radio; P25,
  D-STAR, APRS and scan are left out. Pick it in the flasher under **Image > Hotspot**; an update keeps the image a
  radio has, and About says "Hotspot build". It takes the place of the MD-9600 Repeater image, which was never
  released. The hotspot limits its transmissions (25 % power, 180 s a key-up, a duty budget, a cool-down with
  COOLING on the hotspot screen); the power, the duty cycle and the cooling of the station are the user's to check.
  The hotspot screen shows the caller first, the call's age and the calls before it. The DM-1701, MD-UV380 and
  MD-9600 run the hotspot for the first time. The hotspot comes in a patch release by the owner's choice: its code
  is on only in the hotspot images.
- **The normal images do not change.** The hotspot code comes from 0.10.0 but stays off in each radio's normal
  image, which keeps every mode and feature of 0.8.0.

## v0.8.0, December 4, 2026

- **Experimental squelch: no squelch stuck open after an unkey** (Dave, MD-9600 on a repeater). The squelch closes
  when the carrier goes as soon as the noise passes the normal close line with the signal strength down at the floor
  (before, it needed the higher fast close line, which a receiver whose noise reading runs low may never reach). With
  no floor known yet, the hold now ends after 2 s of noise past the close line. Weak repeaters well over the floor
  still hold while their tone is heard. The debug link counts the new close as `tsq.close_max`.
- **D-STAR receive is held back for a later release** (Regula u135). Calls from a real D-STAR radio played
  high-pitched. The decoder agrees with a reference decoder on the host, so the cause needs a recording from a
  real radio. 0.8.0 builds without D-STAR.
- **Up and Down stay on the channels** (Regula u142, reported by Sean on the DB25-D). With the knob on Volume or
  Zone (a key that does Selector toggle, such as the DB25-D's VOL), Up and Down on Home, the hand microphone's
  arrows too, did the knob's job: they changed the volume. On a radio with a knob they now always change the
  channel, and the knob alone does Volume or Zone. A radio without a knob keeps the selector on its arrows. A hold
  of Up or Down still does what **Hold Up/Down** says.
- **Satellite: quiet until the pass** (reported on v0.7.1 by Captain Don, RT3S and MD-390 Plus 10W). In a satellite
  session the squelch could open before AOS: a channel or radio squelch at Open stayed in force until the pass, and
  the Doppler retunes before AOS could open the squelch on an unsettled noise reading. Now the radio waits quiet
  before AOS and after LOS: an Open squelch is the default level then (unless you set it during the session), the
  receiver stays on the nominal downlink until AOS, and after each satellite retune the squelch ignores the readings
  for 50 ms. At AOS the Pass squelch opens it as before; Monitor opens it any time.
- **Quick menu and OK key functions; DB25-D mic P6 and P7** (Regula u116). **Settings > Keys** offers two new
  functions on every radio: **Quick menu** (a press: quick settings, as **\***) and **OK** (the **OK** key, on a press
  or a hold). On the DB25-D the hand microphone's **P6** and **P7** get rows too, after **P1**: as with **P1** and
  **P2**, what you set works on Home only, and in menus they stay **\*** and **#**. Hold **OK** on Home opens quick
  settings only once no key's press does: on the DB25-D, move both **P1** and **P6**. About 340 bytes of flash.
- **Signaling tones in every digital mode** (Regula u110). The digital start, end and idle tones (**Settings >
  Signaling tones**, the Codeplug Editor's **Radio > Signaling tones**) now play in DMR, P25, NXDN, YSF and M17, not
  only DMR: the rows are **Digital start tone**, **Digital end tone** and **Digital idle tone**. Digital tones sound on
  the speaker only. **Behavior change:** a digital tone stored as **On air** or **Speaker + air** now plays on the
  speaker, and DMR no longer sends a tone in the voice (that code is removed); FM is unchanged. The standard sounds are a classic chirp at the start
  (a pause, then 1570, 1050, 1570 and 1320 Hz, 40 ms each) and 640 Hz then 950 Hz at a call's end. In the editor,
  **Not set** has a **Play** button for the radio's own sound and **Customize** starts from it; on the radio, an
  empty chain's steps screen shows the standard steps and the first edit keeps the others.
- **Mic input auto** (Regula u106). **Settings > Talk & listen > Mic input auto**, On by default, sets **Mic input**
  for you while you talk in a digital mode: a clipped microphone steps it down at once, and quiet or loud speech moves
  it a step a second toward about -25 dBFS. The level is kept across power-off and FM transmits at it too (FM itself
  isn't measured). **Settings > My radio > Mic level** shows it; **Reset mic level** forgets it after a confirmation.
  On the DM-1701, DM-32UV, MD-UV380, MD-9600 and DB25-D. **Behavior change:** **Mic input** now moves FM transmit too, not
  only digital. An upgraded radio with **Mic input** at 0 turns Auto on; one set by hand keeps its step and Auto off.
  About 2 KB of flash.
- **RSSI graph** (Regula u89, from DM32-nxdn-p25). **Tools > RSSI graph** draws the receive level in dBm over the last
  2, 5, 10, 20 or 30 seconds (Up/Down), on a fixed -150 to -30 dBm scale or one that fits the signal (OK). It uses
  the signal meter's reading and RSSI correction, and keeps the backlight on while it is open. Use it to aim an
  antenna or compare two.
- **UTM position** (Regula u89, from DM32-nxdn-p25). **Settings > Location > Position format** gains **UTM**
  (WGS 84 zone, easting and northing in meters). The GPS **Status** page now shows the position in the chosen format,
  with the speed first; before, it always showed decimal degrees (and degrees, minutes, seconds on a tall screen).
  The projection is within a few cm of PROJ and adds about 1.3 KB of flash.
- **Squelch per FM channel, and always open** (Regula u89, from DM32-nxdn-p25). The Codeplug Editor's channel
  **Squelch** field now takes effect on the radio: **Radio Default**, a level from 1 to 21 (the radio's 1 to 9), or
  the new **Always open**. Digital channels and the VFO keep the radio's default. An always-open channel still stops a
  scan only on a signal. **Behavior change:** codeplugs from other tools that set the squelch byte (0x37) on FM
  channels now apply it; before, the radio ignored it. A channel at 0 (Radio Default) behaves as before. A squelch
  change saved with a long **OK** goes into the channel when the channel has its own level. CSV and qdmr carry the
  field; a CSV without the Squelch column leaves each channel's squelch as it was.
- **Battery voltage** (Regula u89, from DM32-nxdn-p25). **Tools > Diagnostics** shows the battery voltage to 0.1 V
  with the level (`batt 7.6 V 84%`), or the supply voltage on a radio powered by a DC supply that it measures.
- **Hold Up/Down scans with the knob on Volume or Zone** (Regula u118). While a key set to **Selector toggle** has put
  the knob on Volume or Zone, **Up** and **Down** on Home follow the knob, and a hold did nothing. A hold now does
  what **Settings > Keys > Hold Up/Down** says, as with the knob on Channel: with **Scan**, it starts or stops a scan.
  This matters most on a radio whose only Up and Down are the hand mic's keys. Dual watch is unchanged.

## v0.7.1, December 4, 2026

- **Satellite passes from any channel** (#276, Regula u124). A satellite pass started from a P25, NXDN, YSF, M17 or
  DMR AES channel ran deaf and mute: the radio still took the channel as its digital kind, so the squelch never opened
  and PTT was refused. A pass now runs as a plain FM channel and puts the channel back at its end.

- **Power tuning checks the factory values too** (Regula u120). The Codeplug Editor's **Power tuning...** checks the
  table as the radio uses it, your values over the factory ones, with the radio's own rules: the range, rows that
  rise, and every power level transmitting. An MD-9600 with a factory L row under 56 on VHF refused every store of
  that band, and the page marked only the box you typed in. Now each box the radio would refuse is red, factory or
  yours, with the reason and the values that pass (for example "factory 53 is below 56. L (5 W) does not transmit
  here. Enter 56 to 60."), and **Review changes** waits until they are fixed. **Drive of each power level now**
  shows **does not transmit** for a level the radio refuses. The radio's PATUNE INFO now tells the first row's
  minimum (`patune.<b>.first_min`); the radio's rules are unchanged.

## v0.7.0, December 3, 2026

- **MD-9600: five power levels, -L, L, M, H, H+** (#185, Regula u73). The 1 W level is gone. -L is the hotspot minimum
  (about 100 mW UHF, 250 mW VHF); L, M and H are the factory 5, 10 and 25 W rows; H+ is the most, 40 W and more. The
  names carry no watts, since what a factory row puts out differs between radios and bands. The default is L (was
  5 W). **Channels and settings on 1 W move down to -L**: set them to L if you want more. Every other channel keeps
  its level, with no codeplug rewrite. The Power tuning rows read L (5 W), M (10 W), H (25 W) and H+ (40 W).
- **The default power key shows the new level.** The orange key (MD-9600), SK3 (DM-1701) and the P4 mic key (DB25-D)
  now show "Power" and the new level, as a key set to Power level already did.
- **Talk permit and call end tones in every digital mode** (#189, Regula u76). P25, NXDN, YSF and M17 now play the talk
  permit tone when your voice goes on air and the call end tone when a call you heard ends, as DMR does. They play on
  the speaker only, never on air: M17 mutes the microphone while the permit plays, as the other modes already did.
  Radios whose beeps would be sent on air play the short permit just before keying, as in DMR. The existing **Talk
  permit tone** and **Call end tone** settings turn them off; a call only shown on screen gives no call end tone.
- **New talk permit and call end tones** (Regula u108). The talk permit is now a classic two-way radio chirp: four quick
  notes, 1570, 1050, 1570 and 1320 Hz, after a short pause (200 ms in all), on every radio. Radios that play it before
  keying play the same tones, so they key about 120 ms later than with the old short tone. The call end tone is a low
  note and a higher one (640 Hz 100 ms, then 950 Hz 50 ms). They are the same in every digital mode.
- **No talk permit tone on air in any digital mode** (Regula u108). A faint permit tone could be heard on M17 at the
  start of a transmission. The microphone now stays muted until the tone has finished playing on the speaker and
  100 ms more have passed, in DMR, NXDN, YSF, P25 and M17 alike. On radios that play the short permit before keying,
  the first 100 ms or so after key-up go out as silence; start talking after the tone, as before. The debug link
  shows the muted blocks for M17 too (`m17.tx_mic_muted`).
- **MD-9600: transmit power tuning in the Codeplug Editor** (#181, Regula u70). Radio tab > **Power tuning...**, on
  radios whose firmware lists `PA_TUNE` (the MD-9600 first). A table per band of the factory rows' drive steps, with
  the factory value under each box; range and rising-row checks as you type; every change listed before **Store in
  radio**. The factory calibration stays read-only: the radio uses your values in its place, and **Back to factory**
  clears them. The page shows drive steps, never watts: measure with a wattmeter and a dummy load.
- **Save and load power tuning to a file** (#182, Regula u72). **Save to file** keeps the radio's own and factory
  values as `crucible-power-<board>-<date>.json`. **Load from file...** fills the boxes only; nothing reaches the
  radio until **Review changes** and **Store in radio**. A file from another kind of radio is refused; a file whose
  factory values differ from this radio's gives a strong warning first.
- **MD-9600: P1 to P4 and the orange key are programmable** (#174, Regula u69). Settings > Keys lists each, press and
  hold. P1 and P2 run your function on Home and stay Quick and Context in menus. If P1's press is moved, hold OK on
  Home opens Quick; while the keys are locked, hold P1 always unlocks.
- **DB25-D: P1, P2 and VOL can now be remapped; P1 and P2 keep Quick and Context off Home** (Regula u99). Settings >
  Keys adds rows for VOL, P2 and P1 after Mic P5, so the functions you set on P3, TONE, P4 and P5 stay. VOL now
  defaults to **Selector toggle** (press: the knob's next job, Channel, Volume, Zone); hold VOL for the volume
  screen, or, with the knob on Volume, to lend it to the channels. A radio that never changed VOL gets this default
  after the update; set VOL to another function and it keeps it. P1 and P2 work as on the MD-9600 (above).
- **A moved Context key keeps Context on its hold** (Regula u99), on radios whose P1 and P2 are programmable on Home
  (MD-9600, DB25-D). If P2's press has another function and its hold is Default, hold P2 on Home for the actions #
  opens there; Settings shows that hold as Context. Set the hold too and Home has no Context key.
- **Home knob: Channel, Volume or Zone** (#187, #200, Regula u71, u74, u92). Settings > Keys > **Knob** sets what a
  turn does on Home: Channel (the default), Volume (on radios with digital volume, such as the DB25-D) or Zone. With
  Volume, VOL (held, on the DB25-D) lends the knob to the channels until a 3 s pause.
  - A new key function, **Selector toggle**, moves the knob to its next job on each press, Channel, Volume, Zone,
    skipping the jobs the radio can't do. A toast shows the new job ("Knob: Channels", "Knob: Volume", "Knob: Zones").
  - **Knob sticky** (Off or On), shown only while a key does Selector toggle (set so, or its default, as the DB25-D's
    VOL). Off: Back on Home and power on
    return the knob to the Knob setting. On: the job stays, also over a power cycle.
  - While a key is set to Selector toggle and Up/Down on Home is Channel, Up and Down follow the knob's job, one
    step a press, on every radio.
  - The key function **Knob: zones** now moves the knob to Zone; a ZONE chip shows it.
- **Settings > Sound > Speaker: Radio, Mic speaker or Both** (#176, Regula u58), on radios with more than one speaker
  (the DB25-D's body and hand microphone speakers).
- **Satellite: new satellite channels get the radio's default power** (#175, Regula u68); before, they copied the
  power of the channel you were on. A key set to Power level now shows "Power <level>" on every screen, and the
  satellite screen's TX row ends with the level (in the warning color while temporary).
- **Satellite passes from a digital channel** (#186, Regula u75). Track switches to FM from DMR, P25, NXDN, YSF, M17
  and the VFO, and starts at the radio's top power level for the session; the power key changes it until the pass
  ends. Leaving restores the channel exactly, power included. A running scan stops ("Scan stopped for tracking"),
  and dual watch pauses ("Dual watch paused") and comes back after the session. A refused request now says
  "Satellite unavailable" instead of nothing.
- **Codeplug Editor: the RX/TX MHz row fits a narrow dialog** (#184, Regula u79). On a phone the TX field was cut off
  and the arrows covered RX.
- **Windows: "Access denied" in the flasher** (#179). The update guide and the flasher's Windows steps say to
  uninstall the manufacturer's driver for **Digital Radio in USB mode** in Device Manager before Zadig, then replug
  the radio.
- **Volume: 32 steps on every radio** (#197, Regula u91); it was 16. Settings > Sound > Volume, the volume screen and
  the debug link go from 0 to 32. The default stays at step 16 (50 %, as loud as the old 8) and the beep cap at 44 %.
  A stored volume becomes the nearest of the 32 steps at the same loudness (old 8 is now 16) and is saved in the new
  form at the next change.
  - DM-36: the knob has 32 levels on a smooth dB curve: +12 dB at the top, 1 dB a step over step 20 (0 dB) and about
    1.6 dB a step below it, down to -31 dB. FM sets its fine gain over codes 0 to 63, two codes a step: step 1 is
    the chip's lowest fine gain, for quiet rooms, and the top is unchanged (#250, Regula u113). **The middle of the
    knob (step 16, -7 dB) is about 6 to 7 dB quieter than before**: turn it up.
  - DM-1701 and MD-UV380: the knob already set the gain finely; the bar and the debug link's volume have 32 steps.
  - DM-32UV and MD-9600: the volume knob is analog, so nothing changes.
  - The volume bar is a solid bar where 32 segments would be too thin (the 128x64 screen, the knob's bar in the hint
    row).
- **DB25-D FM receive level** (Regula u57). FM receive goes through the same line out as DMR voice, clean on the
  owner's radio, with a louder top.
  - **Settings > Sound > FM receive level**: 0 to +12 dB in 2 dB steps, default 0 dB. A stored level is kept over
    an update.
  - The volume curve is anchored at 32 steps: step 1 is -31 dB, step 16 is the path's own level (FM: the FM receive
    level), step 32 is +12 dB over that. The steps rise in order.
  - **Speaker** (Settings > Sound) is Both by default. Every firmware update sets it back to Both, as it does the AGC
    switches.
  - The bench register tools behind the measurement (#177, #178) refuse any write while transmitting and to the TX
    and RF bus pins.
- **RadioFoundry sync** (#201, Regula u81).
  - DB25-D: the FD6818 CTCSS gate; squelch opens only with the right tone (RadioFoundry #1301).
  - DM-32UV: the power levels have watt names, 500mW, 1W, 2.5W, 5W and 8W (9W on VHF), with fitted PA ramps; the
    default is 1W (#1049). The DM-36 builds the same levels and names; **they are not measured on a DM-36**.
  - MD-9600: each of the five levels above is checked on its own against the calibration (#741). A level the
    calibration can't give at the frequency is refused; the other levels still transmit.
  - HR_C6000 radios (MD-9600, DM-1701, MD-UV380): **Mic gain** also sets the FM transmit level (#869), 3 dB a step,
    on top of Mic input. Each update turns **Mic AGC** on, which holds Mic gain at its middle step: Mic gain changes
    the FM level only with Mic AGC off.
  - Crucible keeps its own **Default TX power** setting; RadioFoundry's Default power row (#1328) is not added.
  - Smaller fixes: the flasher's "null" (#1326), first contact with a blank radio (#1276), APRS uses less RAM
    (#1316) and tones over HTTP (#1311).
- **DMR late entry and encrypted calls** (#195, Regula u82). Ported from DM32-nxdn-p25 (GPL-3.0-or-later;
  CREDITS.md).
  - HR_C7000 radios: a late-entry link control goes only to a voice burst on its own slot, within 120 ms. Before, a
    call that ended before voice could leave its caller shown on the next call.
  - An encrypted transmission sends two PI headers, so a receiver that loses the first still joins the call.
- **FM tone search** (#194, Regula u83). Tools > Tone search finds the CTCSS tone or DCS code of an FM
  signal you hear, on every Crucible radio. Ported from DM32-nxdn-p25 (GPL-3.0-or-later; CREDITS.md).
  - **Search CTCSS** or **Search DCS**; **Use for RX** sets it for receive as a temporary change; **Save to
    channel** writes it to a memory channel.
  - A PTT press ends a search without transmitting.
  - A detector can match the CTCSS tone just below the real one first: listen before you save.

## v0.6.0, December 1, 2026

- **DB25-D PRO back, experimental** (Regula u63 for the DM-36 part). Each release builds the DB25-D PRO again, marked
  **EXPERIMENTAL**: FM receive volume is low, and only the radio's own speaker works for now, not the hand
  microphone's. crucible.toml `[[experimental]]` replaces its `[[paused]]` entry.
- **DM-36, experimental.** The Baofeng DM-36 is a listed radio, marked **EXPERIMENTAL**: it still needs work in
  RadioFoundry, and the speaker has a noticeable hiss. The flasher offers it by name; when a DM-36 is connected while
  the DM-32UV is picked (or the reverse), the flasher stops before writing and names the radio to pick. The Codeplug
  Editor keeps it as before, now as a listed radio instead of a codeplug-only one.
- **The Experimental mark.** The front page's radio list, the flasher's radio picker and every flasher step after it,
  the Codeplug Editor, the README, this guide and the release notes mark both radios **Experimental** with their note.
- **MD-UV390 Plus 10 W: Mic input 0 is one step lower.** KF8S's radio needed **Mic input** -1, so the 10 W image now
  uses that level as 0. Only the 10 W image changes. **Set Mic input back to 0 after updating** if you had lowered it.
- **TX levels in 1 dB steps, -40 to -10 dBFS** (were 2 dB steps, -30 to -12). Each TX level row (DMR, P25, NXDN, YSF,
  M17) now has 31 levels and Off, for finer tests. OK opens a row, and each Up or Down press changes the level at once (PTT
  sends what the row shows). OK closes the row, Back puts the old level back. The defaults stay
  the same. A level you set before the update keeps its dBFS value.
- **P25 and YSF VW voice level and quality.** The full-rate IMBE codec now matches other IMBE coders
  ([imbe-reference-match.md](../crucible/imbe-reference-match.md)). Before, other radios heard Crucible about 10 dB
  quiet, and Crucible played other radios about 10 dB hot, so loud speech clipped. Noise sounds (s, sh, f) were
  rendered at the wrong level, and each harmonic's phase jumped at every 20 ms frame, which gave a rough, gargled
  voice. Other radios now hear Crucible's P25 and YSF VW at a normal level. Untested on the air.
- **P25 TX default -30 dBFS, as the other modes** (was -20). The -20 target was set against Crucible's own decoder,
  so other radios heard it at about -30; with the codec fixed, -20 would be 10 dB over the other modes. After field
  tests with -26, P25 now uses the radio's TX default, as DMR does. It applies while Digital
  AGC TX is On, which every update sets. A P25 TX level you set yourself stays and applies with Digital AGC TX Off;
  an unset row reads -30.
- **Other radios' P25 and YSF VW play about 10 dB quieter with Digital AGC RX Off.** That is the correct level now
  (they played 10 dB hot and clipped). With Digital AGC RX On, the RX AGC makes up the level. Turn up the volume, or
  use RX AGC, if they are now too quiet.
- **DM-36 update mode.** The flasher's update-mode steps for the DM-36 are user steps: hold PTT and SK1 (the bottom
  side key, not the key next to PTT) and turn the radio on; the green LED lights. Confirmed on a radio.
- **Why P25 changed.** The [P25 page](https://tinker.wc8mi.net/crucible/docs/p25.html) explains the codec errors for
  users, in Simplified Technical English. The release notes have the same text.
- **All channels** (#159, u61). A virtual zone after the VFO in the Zones list: every channel in use, in number order,
  with no 80-channel limit. Read-only, never stored and never scanned.
- **Zone steps stop at the VFO first** (#158, u60), as the Zones list does: VFO, All channels, zone 1 to zone n, and
  around. VFO/Channel goes back to the zone you left.
- **Faster scan** (#157, u62). A zone or VFO stop that reads clearly empty moves on before the dwell: FM at 75 ms,
  digital at 100 ms. A carrier heard once on the stop keeps the full dwell. The debug link has a `scan` view section
  with the stop times.
- **P25 and NXDN talk group names** (#152, u54). Home, Large text, Dual Watch and the P25 call screen name the called
  talk group or unit from Contacts, as DMR does.
- **NXDN RAN-only calls** (#151, u55). A conventional NXDN channel with no TX contact and no RX group list sends a
  RAN-only call (Null Group ID 0) instead of a call to group 1, and shows **RAN only**. Ported from DM32-nxdn-p25
  (GPL-3.0-or-later; CREDITS.md).
- **DB25-D PRO: Digital AGC RX default -27 dBFS** (#155), the owner's choice for that radio.
- **M17 Codec 2 reference check** (#154). Host tests hold the Codec 2 frames and levels to a reference coder. No
  firmware change.

## v0.5.1, December 1, 2026

A patch release from `main` (#145, #146), on RadioFoundry `55bfb9ab`. Settings and channels carry over from v0.5.0.

- **Freq trim in 0.01 ppm steps** (#145). Settings > Advanced > Freq trim UHF and VHF step 0.01 ppm; a held Up or
  Down steps 0.1 ppm. Typed values take hundredths (# 4 5 0 OK is -4.50 ppm). The page shows the Hz where the radio
  really puts the carrier: 10 Hz steps on the DM32 and DB25-D, 5.3 Hz (VHF) and 16 Hz (UHF) on the MD9600 V1-V4,
  under 1 Hz on the MD9600 V4A/V5. The DM1701 and MD-UV380 stay at 0.16 ppm, a limit of their AT1846S. Saved values
  are kept. Checked on a DM32 with an SDR.
- **Codeplug editor: DM-36** (#146). The editor reads and writes a DM-36 running an experimental build, as a
  codeplug-only radio (crucible.toml `[[editor.radios]]`): the DM32's profile with the DM-36's codeplug end. No DM-36
  image or release.

## v0.5.0, November 30, 2026

A feature release, built from `release/0.5.0` (#143), on RadioFoundry `55bfb9ab` (#135). Settings and channels carry
over from v0.4.x, except the MD-9600 power levels: a channel saved at 5 W transmits at 10 W (below).

Codeplug editor (site):

- **Bulk edit** (#122). Change any channel field on many channels at once; shift-click selects a range of rows.
- **Filters** (#121). Filter the channel grid by mode, zone and column.
- **Drag to reorder** (#125). Channels, zones, contacts and zone members.
- **Zones from the channel form** (#118), with a warning when a zone reaches 80 members.
- **Duplicate** (#119) puts the copy right after the original, in the same zones.
- **APRS form** (#120): position source, symbol, fixed position, QSY, silent mode and position ambiguity.
- **M17 offered with a radio connected** (#127): the firmware reports M17 in its feature list.
- **qdmr YAML** import and export documented on the Codeplug page (#117). Dialog accessibility (#126).

Radio:

- **Hold Up/Down to scan** (#123). On Home, a hold starts a zone scan (the band in the VFO); a hold stops it.
  Settings > Keys > Hold Up/Down: Scan (default), Fast step, Nothing.
- **Monitor by default in dual watch** (#132). Each side latches once per dual-watch session; Back on one side keeps
  it off across hops.
- **HR_C7000 repeater start** (#131). DM-32 and DB25-D: a missed repeater burst no longer gets transmit refused; the
  TC lock still never accepts a one-slot TC, so the slot stays right.
- **"Storage not set up"** (#136). Codeplug writes on a radio whose settings area holds the previous firmware's data
  say why they fail. After an update, the flasher offers a full backup, then prepares the area with your OK.

MD-9600:

- **Power levels follow their labels** (#128, #141). Six levels: 100 mW (UHF) or 250 mW (VHF), 1 W, 5 W, 10 W, 25 W,
  the top. 5/10/25 W are the radio's factory rows; 1 W is placed from row 0. Checked on a meter on both bands.
  A channel saved at 5 W on an earlier build (byte 6) reads as 10 W; VFO and APRS power go back to their defaults.
- **CTCSS and DCS from the HR_C6000** (#130). FM with a tone no longer transmits about 400 Hz off; PC7 PWM stays as
  a fallback.
- **No speaker click** when the display turns off (#124), and a partial-duty amplifier mute (#129).

Flasher (shipped to the site before the release): the STM32F4 stub v6 and v7 (#134, #137, #139) and macOS small reads
(#138, #140), so MD-9600 updates and backups work on hosts and Macs where they failed.

Tools: `kf8s_build.py` reports upstream drift instead of refusing (#133).

## v0.4.0, November 30, 2026

A feature release, built from `release/0.4.0` (#114). Settings and channels carry over from v0.3.x: the new Freq trim
VHF value starts at the old single trim value.

Satellites:

- **No clicks during a pass** (#103). The receive frequency follows Doppler in 1 kHz steps instead of 10 Hz, and a
  transmit step no longer retunes the receiver.
- **Passes predicted again on each open** (#102). Tools > Satellite predicts again every time it opens. Until the new
  prediction is ready, it shows the last list, brought up to date.
- **Screen stays on during a pass** (#108). While a tracked satellite is up, the backlight stays full on every screen,
  whatever the squelch does. After LOS, a stop or a channel change, the normal dim and off times apply.
- **Pass map on 128x64 screens** (#101, #109). The radar sits right of the text, from the title to the bottom edge.
  Under the AOS/LOS row, the current elevation shows in large digits ("33°", "-12°" before AOS). The key hint row is
  gone; the keys are the same.

Receive and display:

- **Monitor by default** (#96) now latches on NXDN, conventional P25 and M17 channels, and through every zone scan.
- **"NAC any"** (#100) instead of "NAC F7E" where receive takes every NAC: the Home chip, the call screen and quick
  settings.
- **Whole caller record** (#94). The DMR and P25 call screens and dual watch's heard pane show the ID database record
  by the room they have: callsign, name, then the rest on up to two rows. The slot or NAC moves after the ID.
- **Dual watch** (#99). The active pane expands in every mode, as DMR and P25 did before.

Radio:

- **Freq trim per band** (#98). Settings > Advanced has Freq trim UHF and Freq trim VHF, one ppm value each.
- **MD-9600 calibration** (#97). The factory calibration read was checked against OpenRTX. M17 keeps the two-point
  modulation ratio when a DMR calibration byte is high. New debug link keys show the calibration values.

Codeplug editor (site):

- **CHIRP CSV append** (#95). Opening a CHIRP file adds its FM channels after the last channel, in a zone named after
  the file, by default. Replace is the other choice. Rows the editor can't take (DMR, DN, P25, NXDN, or past 1024
  channels or 68 zones) are listed by row number. A Crucible export now opens in CHIRP's generic CSV without errors.

Tools: `tools/ci.sh` runs `reuse lint` through `uvx` when reuse isn't installed (#112); two false SPDX reports fixed
(#110).

## v0.3.1, November 29, 2026

A fix release, the same day as v0.3.0. It merges RadioFoundry through `108d464b` (#88); v0.3.0 was cut before that
merge, against RadioFoundry `5168a55d` (`kf8s_build.py --upstream`, #89).

- **DMR parrot on simplex plays** (RadioFoundry #1275). A hotspot parrot that answered quickly could show as "Other
  TG: not played" for the whole playback. On simplex, your own ID counts as your own only while you transmit;
  through a repeater, a parrot that answers right after your echo ends plays.
- **DMR calls that restart** (RadioFoundry #1235). A call whose sync was lost before any voice continues as one call
  when its headers come back. The rest of #1235 (MD-380 receive, carrier-gated sync hunt) changes no Crucible radio.
- **Site.** A menu in every page's band: Codeplug, Satellites, Docs. The channel editor is named Codeplug (ADR 001
  revision 3). News posts show tables (#91).

Settings and channels are the same as in v0.3.0.

## v0.3.0, November 29, 2026

The first full release: GitHub marks it the latest release, not a pre-release, and the [Crucible
flasher](https://tinker.wc8mi.net/crucible/) selects it by default. The v0.1.0 GitHub release is removed and its tag
kept, so the flasher offers no test release. YSF is still incomplete (no Group Monitor, no data); what works is in the
release. There is no 0.2.0: it was the queued version after v0.1.0 and was never released.

Changes since v0.1.0 (pull request numbers in parentheses):

- **YSF VW and V/D mode 1.** Receive and transmit, beside DN (#37, #42, #44). Voice mode and deviation per channel
  and for the VFO, and in the Codeplug Editor (#38, #51). Quick setting 6 switches the current call between DN and VW
  (#62). The MMDVM hotspot, the single frequency repeater and zone sharing are off, to leave flash for YSF VW and
  M17 (#37).
- **M17 voice.** Codec 2 3200 voice, receive and transmit, on kind 7 channels as the DM32 fork's codeplugs have them
  (#48, #54, #56). Channel editor, VFO settings, your callsign, the Codeplug Editor and CSV (#57). On by default
  (#60), with the STM32F4 radios' soft modem CPU fix (#58). Transmit level -30 dBFS by default (#61).
- **Callsigns on the screen.** YSF and M17 calls show the caller's callsign, not "ID 0", also with the audio levels
  on (#69). Dual watch panes do the same, and an M17 channel shows as M17 (#70).
- **Conventional NXDN.** The unit ID from the codeplug and a 200 ms lead-in for repeater access (#53). Digital
  monitor on NXDN and P25, and dual watch keeps each channel's monitor latch (#55).
- **Satellites.** A longer list with six-digit IDs and listen-only satellites (#39); 18 satellites (#45). A position
  without altitude counts as 0 m (#26). A UTC clock, kept through a restart on the STM32 radios, set from GPS, from
  the menu or by the Satellite TLE page (#27, #28, #29, #50). A Maidenhead grid position (#31). Pass squelch from AOS
  to LOS (#40).
- **First install.** The flasher installs Crucible on a radio that runs the manufacturer's firmware, on every
  Crucible radio, as well as updating one that runs RadioFoundry or Crucible (#66, ADR 001 revision 2).
- **Documentation.** Crucible's own docs and FAQ at [/crucible/docs](https://tinker.wc8mi.net/crucible/docs/) (#74).
- **Backup and restore.** Make a backup and Restore pages on the site, without an update (#77).
- **Caller at a glance, My radio, one quick menu** (#86, ADR 009):
  - **One call screen for P25, YSF and M17.** A played YSF or M17 call takes Home as a P25 call does, with the
    caller's callsign in the large font, then DG-ID and voice mode (YSF) or CAN and destination (M17).
  - **Settings > My radio lists its rows directly:** DMR ID, NXDN ID, P25 ID, YSF callsign, M17 callsign, YSF radio
    ID, radio name and the two boot lines. The "DMR ID and name" level is gone. The NXDN and P25 IDs write the same
    radio-wide records as the Codeplug Editor.
  - **Quick menu: one layout in every mode.** Tile 3 is the mode's own setting (Tone, CC, Rooms, Rate, NAC or CAN).
    Tile 5 is TX freq: set in the VFO, shown dimmed on a channel. Tile 6 is the monitor: Monitor on FM (now in the VFO
    too), DMon on DMR, NXDN, P25 and M17 (a new M17 latch that hears every CAN), Voice mode on YSF. Tile 8 is whom
    PTT calls: Talk to on DMR, Talkgroup on NXDN and P25 (the talk target picker), Target on M17. **Muscle memory:**
    DMon on DMR, NXDN and P25 and Monitor on FM move from 5 to 6; NXDN Rate moves from 8 to 3; VOX and Privacy leave
    the quick menu (VOX stays in Settings).
  - **P25 radio default stored:** Settings > Talk & listen > P25 sets the NAC (sent and received, 0x293 by default)
    and the Talkgroup (1 by default, or All), kept across a restart.
  - **M17 destinations** take a callsign, a "#" address (#ECHO) or @ALL, on the radio and in the Codeplug Editor.
  - **DMR basic privacy is a switch:** a Privacy On/Off row in Settings > Privacy, off by default. At the first start
    after a firmware update it turns off; turn it on again in Settings.
  - **P25 Talk to fix:** a target picked on a P25 channel went down the DMR path; it now sets the P25 talk group or
    unit call.
- **Dual watch fixes.** A look hears a digital carrier by its strength too (#76). DMR with no caller is not a call
  (#81). A DMR call found during a look is muted (#82).
- **P25 fixes.** Transmit is refused on a channel that the Open25 editor marked encrypted ("Encrypted: receive
  only"); an AES channel with no key stays ours, and another editor's tag layout reads as unsupported (#67). The
  256th call starts a stopped stream (#79). The IMBE frame sync bit is set on transmit (#83).
- **Fixes from the Open25-DM32 and DM32-nxdn-p25 forks** (credited in CREDITS.md and the commits): the radio task
  sets its next poll after the poll, which stops watchdog resets during scans (#71); a digital VFO scan skips the
  listen bands instead of turning FM (#72); a scan step reads the start channel only with priority on (#80); and
  the P25 and dual watch fixes above.
- **Other fixes.** The microphone's DC is removed before the gain on AMBE transmit (DMR, YSF DN, NXDN) (#68). APRS
  decodes a maximum-length AX.25 frame (#73). A DMR text message starts with CR LF, as MOTOTRBO sends it (#75). A CSV
  channel with an unusable Mode is skipped, not made FM (#78). The Codeplug Editor offers only the Crucible radios'
  modes, so no trunking (#47).
- **Audio defaults.** Each firmware update turns Mic AGC, Digital AGC RX and Digital AGC TX On; you can turn each
  Off, and it stays Off until the next firmware change (`CONFIG_AUDIO_AGC_ON_UPDATE`). The DM32's DMR, NXDN and YSF
  transmit level is -30 dBFS by default, like the other radios: since the microphone's DC is removed (#68), its
  -26 ran about 4 dB high (#85, ADR 003 revision 1).
- **Tests and tools.** A codeplug regression check in CI (#67). Host and simulated-radio tests for YSF VW, the
  satellite store and the gallery colors (#41, #49, #52); HIL tests for YSF VW and V/D mode 1 (#63). The `rfoundry`
  tool no longer sends a flash log to RadioFoundry's API (#64).

The settings record changed. If you go back to RadioFoundry, reset the settings.

## v0.1.0, November 27, 2026

The first Crucible version. Versions are plain semantic versions: a fix raises the patch (0.1.1), new features the
minor (0.2.0). Every release is a test release (a GitHub pre-release) until a build is stable. The radio shows the
version on the boot screen and in About. Earlier test builds had dated names
(`crucible-<upstream>-<commit>-<yymmdd>-<n>`), and one was published as `v0.1.0-beta.1`; their GitHub releases are
removed and their tags kept.

Changes since the last dated test build (`crucible-4e24a5e1-8a658d0d-261127-2`):

- **Scan delay.** Settings > Talk & listen > Scan delay (1, 2, 3, 5, 10 or 15 s): how long the scan stays on a
  channel after the signal ends. The default is 5 s (RadioFoundry's is 2 s). Radios that already saved settings keep
  their stored value until changed.
- **Scan resume and Scan hold.** Scan resume is Carrier (default), Time or Stop. Scan hold (3, 5, 10, 15 or 30 s,
  default 5 s) applies when Scan resume is Time; Scan delay is dimmed in Stop. A change applies to a running scan.
  Dual watch always waits for the signal to end.
- **From RadioFoundry f5f086d2:** APRS keeps the radio's own frequency the first time it sees one.
- **License.** Crucible is now GPL-3.0-or-later. RadioFoundry's files keep their MIT license (`LICENSE-MIT`), and
  `CREDITS.md` lists every project Crucible builds on.
- **Update site.** The [Crucible flasher](https://tinker.wc8mi.net/crucible/) now only updates radios that already run
  RadioFoundry or Crucible; install RadioFoundry first from radiofoundry.org. It has news posts and a Satellite TLE
  page for new satellite data without new firmware, from AMSAT or PE0SAT's amateur list.

Earlier Crucible test builds, November 26-27, 2026:

- Five radios: RT3S / MD-UV380, MD9600, DM1701, DM32 and DB25-D PRO (the DB25-D PRO from November 27; only radios
  of the 909E.DBB batch are tested).
- Digital AGC RX and Digital AGC TX switches in Settings > Talk & listen, on by default with each radio's levels.
- YSF receive: the CTCSS filter no longer rings after loud audio and loses sync.
- NXDN radio default: Rate, RX RAN, TX RAN and Talkgroup for the VFO and channels without their own NXDN settings;
  4800 bit/s by default; Contacts > Talk to in the NXDN VFO; quick settings tile 8 switches the rate.
- DMR and YSF transmit levels set with two radios; the Mic check screen is removed.
- Mic input moved into Crucible's own settings block. Radios on earlier builds keep their setting.

The settings record changed in these builds. If you go back to RadioFoundry, reset the settings.

## Receive display and RSSI correction

- Added the reviewed 13-cell receive S meter with numeric dBm on normal Home in analog and digital modes.
- Added effective transmit-power metadata to dual display, with a compact-screen footer fallback.
- Added Advanced RSSI correction: separate VHF/UHF values, −20 to +20 dB in 1 dB steps, default/reset 0.
- Selected monochrome hollow S cells, filled over cells and inactive underlines, with no S9 divider.
- Kept caller identity, large-text layout, and tested P25/DMR audio behavior.

These changes were in the `kf8s-5172c91a-65621980-261124-11` test package. The shared startup stack gained 64 bytes after
the firmware stack check identified an 8-byte margin shortfall; all four final images pass.

## Current test build

| Item | Value |
|---|---|
| Version | [`v0.11.0`](https://github.com/wc8mi/crucible/releases/tag/v0.11.0) (full release) |
| Firmware source | `6eb0c374` |
| Upstream main included | `9ffe1586` |
| ZIP | `crucible-v0.11.0.zip` |
| ZIP SHA-256 | `891dec4e0615ec72cf30677dcf9e9a263d9246bf2dd005dbec11912b283a570b` |
| Images | RT3S / MD-UV380 (5 W and 10 W), MD9600, DM1701, DM32, DB25-D PRO, DM-36 (experimental), each also as a Hotspot image; AT-D578UV GD32 and AT32 (experimental, no Hotspot image) |
| AMBE codec | Not included |

The tag identifies the firmware source. Later documentation commits do not change that firmware.
The ZIP and checksum are on the [GitHub release](https://github.com/wc8mi/crucible/releases/tag/v0.11.0).
Update a radio with the [Crucible flasher](https://tinker.wc8mi.net/crucible/).

## November 24, 2026

### Upstream synchronization

- Merged upstream through `5172c91a`, including DMR privacy/TMS key labels, ETSI IP addressing and HIL updates.
- Merged upstream through `bac4b209`, including the FM Home receive-frequency/offset display change (#1043).
- Reviewed upstream's microphone/P25 limiter follow-up (#1054). Kept the fork's existing shared DSP limiter,
  computed DC removal, manual P25 gain handling and -20 dBFS microphone AGC target in overlapping code.
  The AMBE board correction is not added to P25. Existing audio regression tests remain authoritative.
- Included in the current firmware tag listed above.

### Receive display rollback

- Removed the digital RF signal-display enhancement because the added information crowded the display.
- Restored the earlier caller/dual layouts and removed the added RX details preference and measurement metadata.
- Preserved the earlier caller lookup/display improvements, RX/TX AGC, power controls and microphone keys.
- Released in the earlier `kf8s-bac4b209-533acd6c-261124-7` package. The new meter above uses a different
  design. The original feature branch is retained.


### Microphone input and P25 calibration

- Added streaming microphone DC-offset removal before P25 gain and level measurement. The estimate is computed
  from the incoming samples, not a fixed correction measured on one radio. Live DMR/AMBE, FM and receive audio
  retain their existing paths.
- Expanded the temporary codec diagnostic with microphone DC, AC/speech energy, rail counts and comparable
  encoder/decoder measurements. An intermediate diagnostic also supported AMBE; that diagnostic was later removed.
- Replaced the diagnostic with a P25-only calibration that records two seconds of conditioned speech once, tests
  five input targets, and verifies a proposed target against approximately -25 dBFS decoded active speech.
  The recommendation does not save settings. The earlier ten-second parrot is not the current calibration workflow.
- Set the shared live P25 microphone AGC input target to **-20 dBFS** after speech calibration on DM32 and DM1701
  consistently recommended it. Decoded level remains dependent on the speech and decoder; -25 dBFS is not guaranteed.
- Retained calibration behind `CONFIG_P25_PARROT`, default **off**. It needs a compact memory profile when enabled.

Key commits: [`6121f678`](https://github.com/dbehnke/RadioFoundry/commit/6121f678),
[`d199960a`](https://github.com/dbehnke/RadioFoundry/commit/d199960a),
[`db5fa879`](https://github.com/dbehnke/RadioFoundry/commit/db5fa879),
[`97a826cf`](https://github.com/dbehnke/RadioFoundry/commit/97a826cf).

### Transmit power controls

- Added a persistent **Default TX power** setting, with Factory default and all board-supported levels.
- Changed Quick Settings Power from a three-level cycle to a picker containing all supported levels.
- Made inherited channel power explicit with **Radio's (level)** and corrected the temporary-power indicator.
- Added connected-radio power choices to the web codeplug editor, including band-specific names where provided.
  Existing codeplug encoding and calibrated level sets remain unchanged.
- Added a bounded power-metadata diagnostic view and updated the feature-cost documentation.

Key commits: [`897aea14`](https://github.com/dbehnke/RadioFoundry/commit/897aea14),
[`dc8b2fe2`](https://github.com/dbehnke/RadioFoundry/commit/dc8b2fe2).

### Digital RF signal display (later reverted)

- Standardized the existing **-120 to -60 dBm bar** and actual numeric dBm reading across digital caller,
  compact, large-text, dual and receive-audio layouts where space permits. Numbers can extend beyond the bar range.
- Kept caller identity stable instead of rotating it with signal information.
- Added a saved **RX details** choice between Caller details and Signal details for secondary information.
- Added measurement validity, age and source tracking. Held readings carry `~`; unavailable or expired readings
  show dashes. Dual-watch history is not presented as a simultaneous live measurement.
- Preserved DMR per-burst RSSI preference and its existing fallback hold. Limited ordinary meter presentation
  updates to four per second while keeping essential state changes immediate.
- Captured UI view data and change counters together to avoid delaying essential events.
- Isolated UI tick scratch storage from synchronous key paths so the firmware stack check passes without
  increasing the UI task's allocation or reducing its required margins.

Key commits: [`a78929cb`](https://github.com/dbehnke/RadioFoundry/commit/a78929cb),
[`6bb8278c`](https://github.com/dbehnke/RadioFoundry/commit/6bb8278c).

### MD9600 microphone keys and navigation

- Exposed **Mic A-D**, with separate press and hold assignments, in the existing **Settings > Keys** menu.
  Existing panel-key assignments and microphone defaults are preserved.
- Added assignable **Back**, using normal navigation and unsaved-edit confirmation.
- Changed microphone **A/B short press to OK**. A menu hold follows normal OK-hold behavior; a Home hold selects
  the other dual pane or standalone VFO memory. It does not implicitly start dual watch.
- Preserved digit entry, frequency entry, key lock, PTT and microphone A-D DTMF symbols during FM transmission.
- Protected pending editor text when navigating Home, including at maximum menu depth. Expanded real-board
  assignment-row tests and fixed simulator label caching when changing simulated radios.

Key commits: [`4336b41d`](https://github.com/dbehnke/RadioFoundry/commit/4336b41d),
[`e446e6a4`](https://github.com/dbehnke/RadioFoundry/commit/e446e6a4).

## November 23, 2026

### Digital receive audio AGC

- Added one shared receive-speech controller for DMR, P25 and NXDN, with independent per-mode targets, default Off.
- Added optional averaged input/output audio levels in dBFS, before speaker volume.
- Added fast initial acquisition, slower speech tracking, bounded gain, peak/startup protection and a ten-caller
  RAM history. Caller history clears at power-off. FM and local UI sounds are outside this normalization.
- Integrated enabled AGC levels with caller displays and removed redundant AGC stand-in text.

Key commits: [`29ce516e`](https://github.com/dbehnke/RadioFoundry/commit/29ce516e),
[`57ceec26`](https://github.com/dbehnke/RadioFoundry/commit/57ceec26),
[`4b7bf742`](https://github.com/dbehnke/RadioFoundry/commit/4b7bf742).

### Caller identification

- Added optional P25 caller labels from private contacts and the installed DMR ID database, default Off.
  Labels are local lookups; P25 and DMR numeric IDs do not necessarily identify the same person.
- Improved caller identity on P25 and dual Home views, and guarded lookup tests for feature-off configurations.

Key commits: [`9bb6caac`](https://github.com/dbehnke/RadioFoundry/commit/9bb6caac),
[`fa578c7b`](https://github.com/dbehnke/RadioFoundry/commit/fa578c7b),
[`162b7a1d`](https://github.com/dbehnke/RadioFoundry/commit/162b7a1d).

### Transmit audio, diagnostics and upgrade handling

- Added shared transmit leveling and peak protection, P25 microphone PCM AGC, and an optional local P25
  encode/decode/playback diagnostic. The initial P25 target was -25 dBFS; November 24 changed it to -20 dBFS.
- Added microphone DC and speech-level measurements to help distinguish bias from useful microphone audio.
- Protected AES counter state when loading older AGC/settings layouts. Ambiguous legacy counters block AES
  transmission until recovery; factory reset preserves counter/recovery state. Added translated recovery screens.

Key commits: [`9af5cf47`](https://github.com/dbehnke/RadioFoundry/commit/9af5cf47),
[`d541ac0e`](https://github.com/dbehnke/RadioFoundry/commit/d541ac0e),
[`9e83b326`](https://github.com/dbehnke/RadioFoundry/commit/9e83b326),
[`26835ae5`](https://github.com/dbehnke/RadioFoundry/commit/26835ae5).

### Build and package support

- Added private `kf8sfork` build labels with upstream hash, fork hash, date and unique daily sequence.
- Added clean-tree/provenance checks, board/profile validation, warning and stack checks, flasher manifests,
  checksums, and ZIP packaging without embedding stock AMBE codecs.
- Added diagnostic build-profile validation, radio-independent packaging guidance, feature-matrix entries and
  compiled-component/runtime license notices in the packages.

Key commits: [`fef6efbd`](https://github.com/dbehnke/RadioFoundry/commit/fef6efbd),
[`299144ae`](https://github.com/dbehnke/RadioFoundry/commit/299144ae),
[`fc71a4d5`](https://github.com/dbehnke/RadioFoundry/commit/fc71a4d5),
[`f4c1f4e5`](https://github.com/dbehnke/RadioFoundry/commit/f4c1f4e5),
[`1b1ddc06`](https://github.com/dbehnke/RadioFoundry/commit/1b1ddc06).

## Validation and remaining checks

Independent implementation/integration reviews accepted the power, RF display and microphone-key changes.
Host/UI, feature-off, translation, documentation and layout checks passed. The current four-image package passed
firmware size, stack, provenance and checksum checks with warning-free final build logs. C-SKY build-tool crashes
required retries, including a resumed unpublished batch; they did not require source changes.

These checks do not establish hardware RF-power accuracy, RSSI calibration, microphone-key behavior, or on-air
speech quality. Owner testing is the purpose of this build. Earlier on-device calibration informed the P25 target;
it is not a validation of every feature on every radio.
