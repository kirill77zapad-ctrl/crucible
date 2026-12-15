<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 David Behnke -->

# The Home Screen

Home answers four questions at a glance: where you are, what **PTT** will do, what is happening, and whether the radio
is OK.

<img src="../ux/screens/160x120i5/home_dmr.png" width="200" alt="Home on a DMR channel">
<img src="../ux/screens/160x120i5/home_fm.png" width="200" alt="Home on an FM channel">

## Regions, top to bottom

| Region | Shows |
|---|---|
| Status line | Left: the state (IDLE, RX, TX, or NO TX when a transmission is refused; RX whenever the squelch is open, monitor included), the mode (DMR or FM), SCAN or MON when scan or monitor is on, and IP while USB is a network adapter, with an up and a down arrow after it once the computer has connected to it. Right: "L" when the keys are locked, "M" and a number for unread messages, a satellite dish on a radio with GPS (hollow while GPS is off, solid while it searches, with its feed arm and waves once it has a fix), the signal bars, the battery icon and the battery percentage. On a color screen the line is filled with the highlight color, its text black (Settings > Display > Filled status bar) |
| Place | The zone name and the channel's position in the zone ("3/16"). In the VFO: "VFO" |
| Channel | The channel number and name, as large as they fit. In the VFO: the frequency |
| Talk target | DMR: an arrow and where **PTT** goes, a talkgroup or person, as "TG 91 World"; a name too long to fit is cut ("TG 201 Main O…") before the name is dropped. FM channel: the frequency the channel listens on, then a repeater's offset when the row has room ("147.060 MHz +600k"), with no arrow. On FM, while you hold **PTT**, and in the VFO (where the large frequency is the receive frequency), an arrow and the transmit frequency. P25 and NXDN channel: the talk group or unit as on DMR, named from **Contacts** ("TG 8501 Law 1"). Trunked P25 channel: what the radio is doing ([P25 trunked channels](07-channels-zones-vfo.md#p25-trunked-channels)), and "RX only", in the warning color, while it waits on a system it can't transmit on. During the reply window: a return arrow in a filled box, and a countdown. To read the talkgroup's name first ("World TG 91"), turn on **Settings > Display > Talkgroup name first**, or give a side key **TG name / number** (Settings > Keys) |
| Chips | DMR: timeslot, color code, "Rpt" on a repeater channel, power (the signal bars show when the repeater is heard). FM: tone, bandwidth, power, squelch level |
| Activity | Idle: the last station heard and how long ago, or "No calls heard yet". A setting the radio needs before it can transmit comes first, in the warning color ("Set: Board revision", or "Restart to apply"), with the hint row saying where to set it. Receiving or transmitting: see below |
| Hint row | What the nearest keys do now |

A field changed for now (a temporary change) is drawn in a highlight color on Home, and the hint row says
"Back undo  Hold OK save".

<img src="../ux/screens/160x120i5/home_temporary.png" width="200" alt="Home with a temporary power change">

The battery percentage turns to the warning color at the low battery warning level (15 % by default) and below.

## Hint row messages

The hint row changes with the situation. What the **Back** key does is always at the right end of the row, above the
key. The most common hints:

| Hint | Meaning |
|---|---|
| OK Menu  \* Quick  # Joe | The normal hint. The name after # is the last caller. **#** opens actions for them |
| Back undo  Hold OK save | The channel has temporary changes |
| # caller  Back end reply | The reply window is running. **PTT** answers the last call |
| Back: channel's talkgroup | A talk target chosen for now is in use ("Back default target" where the row is narrow) |
| Digital monitor  Back off | Digital monitor is on |
| # skip  Back stop scan | Scan is running |
| No codec: voice off | DMR channel without the codec merged |
| 0-9 freq  \* Quick  Up/Dn | In the VFO |
| Keys locked: hold \* to unlock | The keys are locked ("Locked: hold \* to unlock" where the row is narrow) |

## Receiving

During a digital call, Home shows who is calling in large letters: the callsign, the contact's name when there is no
callsign, or the ID when the radio doesn't know the name. Builds with the large callsign feature draw it twice as large and, on color
displays, in yellow or your highlight color. On a 128x64 display the talkgroup is at the right of the callsign, and the ID and the timeslot
leave when there is no room. The reason a call isn't played and where **PTT** goes always have their row: the callsign gets
smaller first, and on a 128x64 display a talker alias leaves.

During a DMR call, Home also shows:

- the rest of the name, from your contacts or else from the DMR ID database in the codeplug. A database record shows
  whole where the screen has room: the first name, then the rest (often where the caller is) on up to two rows;
- the DMR ID and the timeslot, on one row;
- the talker alias as it arrives, unless **Settings > Talk & listen > Show talker alias** is off;
- the talkgroup, or "Private to you";
- the signal strength (in DMR, the peak of the last 120 ms, so the empty timeslot doesn't show as a drop).

<img src="../ux/screens/160x120i5/rx_group.png" width="200" alt="Receiving a group call">
<img src="../ux/screens/160x120i5/rx_private.png" width="200" alt="Receiving a private call">

A call that the radio hears but doesn't play shows why. The reasons are "Other TG: not played" (a talkgroup you don't
listen to), "Encrypted: not played" and "No codec: voice off". Hold **Monitor** to hear a call on another talkgroup.

On FM, the activity region shows "Receiving" while the squelch is open, or "Squelch open" (monitor).

### Stations heard

Builds with the stations heard feature list the last stations on Home on a digital channel, newest first: the callsign,
the first name and how long ago. Each station is there once. A larger display lists up to five, a 160x128 display three;
a 128x64 display keeps one line with the last call. The list stays when you change the channel and is empty after
power-off. Your own calls and calls the radio didn't play aren't listed. The newest row also shows the call's talkgroup or
DG-ID where there is room. A private call's row shows "To you" or "Private", so one you missed stands out. The talkgroup
of an older call is in **Recent calls**.

## Transmitting

While you hold **PTT**, the screen shows TALKING, the target, the timeslot and color code (DMR), the time on air and
the transmit timeout. DMR shows the time as "0:07 of 3:00", FM as "2:53 left of 3:00".

On DMR the top line says what kind of call it is: "TG 3100" for a group call, "Private 9991234" for a private call.
A private call shows the contact's name, and its ID when there is room. A name too long for the line keeps the name
and drops the ID.

<img src="../ux/screens/160x120i5/tx.png" width="200" alt="Transmitting a group call">
<img src="../ux/screens/160x120i5/tx_private.png" width="200" alt="Transmitting a private call">

On DMR the screen may first show WAITING (the radio waits for a free slot) or WAKING RPT (it wakes up the repeater).
While it wakes the repeater, the red LED blinks once for each wake-up signal it sends, and lights steady once you are
on the air.

The radio also transmits without PTT on DMR: registration (ARS), text messages, positions, call alerts and their
answers, and packet data from a computer on USB or serial. While it does, the status line shows TX, the red LED
lights and Home says SENDING. Data the radio receives shows RX on the status line.

When the radio refuses to transmit, the status line shows NO TX and the LEDs flash red, green, red, green, red, green
once with the deny tone. On a busy channel there is no tone, and the call you are hearing keeps playing. The screen says why, and the hint row says what to do:

| Message | Cause | What to do |
|---|---|---|
| This channel is RX only | The channel is set receive only | Pick another channel |
| Encrypted: receive only | A P25 channel another editor marked as encrypted. This firmware has no P25 encryption, so it never sends on it | Pick another channel |
| Outside ... | The frequency is outside the radio's transmit bands | Pick another channel, or tune into a band in the VFO |
| TX time-out reached | You talked longer than the transmit timeout | Release **PTT** and press it again |
| No TX frequency set | The channel has no transmit frequency | Fix the channel in the codeplug |
| No codec: voice off | DMR voice without the codec | "Add codec with rfoundry" ([Installing](02-installing.md#no-codec-no-codec-voice-off)) |
| Channel busy | Someone else is talking on the slot | Wait for the call to end |
| No repeater answered | The repeater didn't wake up | "Check CC and range" |
| Hotspot mode: PTT off | The radio is a hotspot | Press **OK** to leave hotspot mode |
| No DMR ID in codeplug | The codeplug has no DMR ID | Set your ID in the codeplug |
| DMR modem not running | The DMR chip didn't start | Restart the radio. See [Troubleshooting](20-troubleshooting.md) |
| Set: Board revision (or another hardware option) | The radio can't detect it and won't transmit until it knows | Settings > Advanced > Hardware ([Radios](23-radios.md) says what to pick) |
| Restart to apply | A hardware option was changed and applies from the next start | Switch the radio off and on |
| Power level not calibrated | The radio's calibration has no setting for this power level at this frequency | Pick another power level |
| Radio refused to send | The radio's transmitter refused this transmission, or a P25 or NXDN transmission stopped because the radio's audio path to the transmitter stopped | "Release PTT, try again". If it repeats, restart the radio |
| Modem refused to send | The DMR chip refused the call, or took it and sent nothing for 1.5 s | "Release PTT, try again". If it repeats, restart the radio |
| DMR modem is restarting | The DMR chip stopped answering, and the radio restarts the chip | "Release PTT, try again" after a few seconds |
| Unsupported baseband version | P25 or NXDN on a radio whose DMR chip runs a software version RadioFoundry doesn't support yet | Report the version on the Diagnostics page's `sct sw` line in an issue |

The low and critical battery levels also limit transmitting. See [Battery and power](16-battery-and-power.md).

## Large text

**Settings > Display > Large text** shows only the status line, the channel name and the talk target, each as large as
it fits. The radio keeps this setting across power off. It keeps **Settings > Display > Hint row** too.

On a P25 or NXDN channel the second line shows the mode and power until a call comes in. During a call it shows the
call's talk group ("TG 8501"), with the contact's name when the talk group is in Contacts ("TG 8501 Law 1", or
"Law 1" with **Talkgroup name first** on). In dual watch, the channel that receives keeps the caller below its name.
On an M17 channel a call played shows its caller and destination ("N1ABC→#ECHO"), or the caller alone in a call to
all.

<img src="../ux/screens/160x120i5/home_large_text.png" width="200" alt="Home in large text">

## Receive signal meter

Builds with the signal-meter feature show a segmented meter and numeric dBm in the bottom row during analog or
digital reception. The usual bottom controls return afterward; their keys still work during reception. Large text
retains its existing layout. The nine S cells reach S9 at −93 dBm; the four over cells mark +10, +20, +40 and +60 dB.
The value at the right is estimated RF input power in dBm, not audio loudness. An unavailable reading shows `--`.

Builds with the rising meter draw the segments as a hill, each higher than the one before (not on a 128x64 display).

On color displays, S1–S9 are green, the next two cells yellow and the final two red. On monochrome displays,
active S cells are outlines, active over cells are filled and inactive positions are underlined. There is no divider
after S9. In dual watch, A or B identifies the measured channel. A star means both channels receive; the letter
still identifies the one shown. The meter does not rotate between callers.

Normal dual panes also show the effective transmit-power label with their mode details where space permits. On
short displays, selected power appears in the idle footer. These labels are settings, not measured transmit watts.

### RSSI graph

Builds with the RSSI graph add **Tools > RSSI graph**: the same dBm reading over time, with the frequency and the
latest value above the plot. Up and Down set the time shown (2, 5, 10, 20 or 30 seconds); OK switches the scale
between Fixed (−150 to −30 dBm) and Auto. The graph uses the RSSI correction. It has a gap while you transmit, scan or
the reading is unavailable, and a frequency change clears it. The backlight stays on while it is open.
