<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 David Behnke -->

# Scan and Dual Watch

Which radios have scan and dual watch verified is in the [Radio reference](23-radios.md).

## Starting and stopping

| Start | Stop |
|---|---|
| **OK**, **6** (Tools), **1** (Scan) | **Back** on Home |
| A side key set to **Scan** (Settings > Keys) | The same key again |
| Hold **Up** or **Down** on Home (**Settings > Keys > Hold Up/Down** is **Scan**, the default) | Hold **Up** or **Down** again |

On a channel the radio scans the current zone ("Scanning this zone"). In the VFO it sweeps the band the VFO frequency
is in ("Scanning the band"). The status line shows SCAN, and the channel name changes as the scan moves.

A scan needs at least one other channel to go to. The radio doesn't scan in All channels
([All channels](07-channels-zones-vfo.md#all-channels)): it shows "No scan in All channels". It doesn't run in hotspot mode or while you transmit.

If dual watch is running, starting a scan stops it. The radio stays on the selected channel and scans from there.

## How the scan moves

- The scan visits the zone's channels in order, from the one it started on. It skips empty positions and channels
  the codeplug marks to skip. FM, DMR, P25 and NXDN channels can be mixed. P25 trunked channels are skipped.
- On each channel it listens for up to 150 ms. It leaves a clearly empty channel sooner: an FM, P25, NXDN, YSF or
  M17 channel after 25 ms, and a DMR channel after 50 ms (75 ms when a reading is unclear). Digital channels leave
  early only once the scan has stopped on 4 digital channels. A VFO scan leaves an empty FM frequency after 75 ms
  and a digital one after 100 ms. An FM channel stops the scan when the squelch opens (with the channel's tone,
  if it needs one). While an FM carrier is present, scan waits up to 700 ms from tuning the channel for a matching CTCSS tone.
  If the carrier drops before the tone matches, the scan moves on. A DMR, P25 or NXDN channel stops the scan when
  the radio plays a call. On a signal it listens up to 1.5 s for a call it would play.
- Turn on [digital monitor](09-dmr.md) before you start the scan to stop on a call to any talkgroup, not only
  the channel's talkgroup and RX group list. It stays on at every channel and on the one the scan ends on. Pressing
  **Monitor** on a DMR channel during the scan turns it off or on for the rest of the scan.
- On a signal the scan holds. By default it moves on 5 s after the signal ends, and stays if the signal comes back. Change the
  wait with **Settings > Talk & listen > Scan delay** (1 to 15 s; [Settings](17-settings.md)). A radio updated from
  older firmware keeps its old 2 s if a setting such as Key tones, TX timeout or Backlight was changed since its last
  factory reset: set it there.
- **Settings > Talk & listen > Scan resume** chooses when the scan leaves a signal:

  | Scan resume | The scan moves on |
  |---|---|
  | Carrier (default) | Scan delay after the signal ends. It stays as long as the signal lasts |
  | Time | After **Scan hold** (3 to 30 s, default 5 s) of continuous signal, even if it goes on (the count restarts with each over), or Scan delay after the signal ends |
  | Stop | Never: the scan ends on the first signal and the radio stays on that channel. Scan delay isn't used |

  A change takes effect at once, in a scan already running too. Dual watch always waits for the signal to end.
- Holding **Monitor** pauses the scan.
- A zone can have a **priority channel** (**Set as priority** in the channel's actions, [Editing a
  zone](07-channels-zones-vfo.md#editing-a-zone), or the Codeplug Editor's Zones view). A scan of that zone starts
  on it and checks it after every 2 other channels. While the scan holds on another channel, it checks the priority
  channel every 2 s. Each check takes the held channel off for less than 0.1 s; on a DMR call you lose about 0.4 s,
  because the radio must join the call again. A call on the priority channel moves the scan there. Scan resume
  stays as you set it.

## While scanning

**Settings > Display > Scan display** chooses what Home shows as a zone scan searches. **Traditional**, the default,
shows the channel the receiver is checking. **Last caller** shows **Scanning** and keeps the last channel heard on
screen after the scan moves on. FM shows the channel name. Digital calls also show the name, callsign, or ID when
available. Home shows the usual receive screen while a call plays. When Home shows the **Last heard** shortcut, open
the scan actions with the indicated key. Select **Go to last heard channel**, or press **4** on a keypad.
Starting a new zone scan clears **Last heard**.

<img src="../ux/screens/160x120i5/scan_last_caller.png" width="200" alt="Last caller display after a DMR call">

| Key | Does |
|---|---|
| **PTT** | While the scan holds on a signal or waits to resume, talks on that channel. During search, returns to the starting channel or restores both starting VFO frequencies before it transmits |
| **#** or **P2** (as shown) | Opens the scan actions |
| **Back** | Stops the scan |
| Changing channel, zone or VFO yourself | Ends the scan where you put it |

<img src="../ux/screens/160x120i5/scan_actions.png" width="200" alt="Scan actions">

The scan actions:

| # | Action | Does |
|---|---|---|
| 1 | Skip channel for now | Skips the channel until the scan stops ("Skipped until the scan stops") |
| 2 | Stay here | Stops the scan on this channel |
| 3 | Always skip | Not built yet. Edit scan lists in qdmr |
| 4 | Go to last heard channel | In either zone scan display, stops the scan and selects the last channel heard, even after the receiver has moved on. Available after the scan hears its first signal |

A noisy channel takes two presses this way (**#**, then **1**). Set a side key to **Scan skip** in
[Settings > Keys](17-settings.md), on its press or its long press, and one press does what action 1 does.
With no scan running the key only says "Not scanning".

## Dual watch

Dual watch listens on two channels, A and B, and you talk on one of them. Each can be any channel of any zone, or the
VFO. It is two frequencies, not the two timeslots of one DMR frequency.

- **A** is the channel you are on when you start. **B** is the one you add. The first time, B is the next channel of
  the zone.
- One of them is **selected**. **PTT** talks on it. Up, Down, the knob, the quick settings, the talk target and the
  menus act on it, as they do on the normal Home, even while the radio is listening to the other channel. Dual watch
  goes on after you transmit.
- During a call, the channel heard takes most of the screen, its name row turns green and a green outline goes around
  it. While you transmit, the selected channel's name row and outline turn red; the radio stays on the dual watch
  Home. On a display without color the row
  is inverse, and its pill (**RX**, **TX** or **PTT**) and the status strip say which.
- Each channel keeps its changes for now (power, squelch, tones, talk target and the like) while the radio goes back
  and forth between them.
- The radio has one receiver, so it alternates between A and B. A call on one can be missed while the radio is on the
  other. A radio with two receivers would hear both and show a call on each channel at once. No radio has that yet
  ([Radio reference](23-radios.md#dual-watch-on-each-radio)).
- A or B can be a P25 or NXDN channel, but not a trunked P25 channel. On a radio with two receivers, the second one
  doesn't take P25 or NXDN: the radio alternates when the channel not selected is one.

### Start it

1. Go to the channel you want as A.
2. Press **\***, then **7** (the **Dual watch** quick tile). The first time, B is the next channel in A's zone
   (in a zone of one channel: the first channel of the next zone, or the VFO). Later it starts with the last B. Two
   presses are all it takes. Holding the **A/B** key does the same.

Home shows both channels, A over B, and "DUAL" in the status strip.

If dual watch is on when you switch the radio off, it starts again when you switch it on. The radio also keeps the
last B when you switch it off. It is found again by its channel number: in A's zone first, then in
the first zone that holds it. If the channel is gone from the codeplug, B is the next channel again.

If you stop dual watch with B selected, the radio stays on B. The next start watches the same two channels.

### Change B

Select B (**A/B** key, or **#**, **1**) and change its channel the way you do on Home: **Up**, **Down**, the
knob, digits, Find, Zones, or the **VFO** key. The same goes for A.

Or press **#**, **3** (Change B) for the picker. The list shows the channels of the zone you are in, with their frequency and mode. Press a channel's number, type part
of its name, or move to it and press **OK**. The channel you are on is dimmed with "A": it can't be B.

<img src="../ux/screens/160x120i5/dual_pick.png" width="200" alt="Pick B: the channels of a zone">

For a channel of another zone, or the VFO, go up to the **Zone** row and press **OK**. The list shows **VFO** first,
then the zones. Pick a zone to see its channels, or **VFO** to watch a VFO frequency.

<img src="../ux/screens/160x120i5/dual_zones.png" width="200" alt="Zone for B: the VFO or a zone">

### Read Home

<img src="../ux/screens/240x320/home_dual_rx_b.png" width="200" alt="Dual watch Home, a call coming in on B">

Each channel has a letter, its name, what **PTT** talks to (the talkgroup, or the frequency on FM), its frequency and
its zone. The selected channel has an arrow under its letter.

While a call comes in or you transmit, that channel takes most of the screen. It shows the caller large (a name and
location from the ID database, an ID, or a callsign), then the talkgroup, DG-ID or CAN, or why the call isn't played.
When you transmit, it shows TALKING and the time. The other channel shrinks to its name and one line. When the call
ends, both channels are the same size again.

<img src="../ux/screens/240x320/home_dual_rx_nxdn.png" width="200" alt="Dual watch Home, an NXDN call on A">
<img src="../ux/screens/240x320/home_dual_not_played.png" width="200" alt="Dual watch Home, a call that is not played">
DMR AES-256 channels show **DMR**, with their timeslot and color code. When caller details are not available, an
incoming call says **DMR call**. For AES reception, the radio must hear the opening privacy header; alternating
between channels can miss the header. If AES calls remain silent, stop dual watch and stay on the AES channel before
the next call ([DMR privacy](09-dmr.md#privacy)).

| You see | It means |
|---|---|
| **PTT**, a filled letter and an arrow | This is the selected channel: **PTT** talks here |
| **TX** (red) and TALKING | You are transmitting on this channel |
| **RX** (green) | A call is coming in on this channel. The channel shows who is calling |
| "B Joe Smith TG 91 10s ago" | The last calls, newest first, with their channel |
| "Heard 7s ago" (on the channel) | When the last call on this channel ended, where it fits: amber for the newest call, dim for the other channel |
| **Busy** (green, on the channel) | The radio is waiting for a reply on the other channel and found a signal here. It is not played yet: the radio goes to it when the wait ends |
| "# 1 talk on B" | A call came in on B in the last 10 s. **#**, **1** talks back there |
| "# 1 back to A" | Talk back is on and **PTT** is on B (see below) |

By default a call on the other channel never moves **PTT**. You choose.

### The wait after a call

The radio has one receiver, so it switches between A and B. When a call ends, it stays on that channel for 1 s so it
hears the reply. While it waits, it takes short looks at the other channel. A call there shows **Busy** but doesn't
interrupt: when the wait ends, the radio goes to it. Change the wait with **Settings > Talk > Dual watch delay**
(0.5 s to 5 s). Shorter finds the other channel sooner; longer keeps more of a reply that starts late. An FM reply
is held as soon as its squelch opens, even when a look was about to start (at squelch 0 only with a carrier).

### Talk back

Turn on **Settings > Talk > Dual watch talk back** (off by default) and **PTT** follows the call. When a call ends on
the other channel, that channel becomes the selected one ("Talk back on B"), so **PTT** answers there. The 10 s timer
starts over with each reply and each call there. After it, the selection goes back ("Talking on A"). **#**, **1**, the
**A/B** key or **Left** / **Right** go back at once. While it is on, the hint row says "# 1 back to A  Back stop".
DMR that names no caller or talkgroup (a repeater's idle signal) shows "DMR call" while it lasts but is not a call: it
starts no talk back and is not listed under the panes.

<img src="../ux/screens/240x320/home_dual_talk_back.png" width="200" alt="Talk back on B">

### Talk on B

Press **#**, **1** ("Talk on B"). B is now the selected channel. On a radio with a Left / Right pair, **Right** selects B and **Left** selects A. A press of the **A/B** key
switches, and so does any side key set to **A/B** (Settings > Keys). With dual watch off, the **A/B** key only says "Turn on dual watch first". Hold **PTT** to talk. The watch goes on after you let go.

<img src="../ux/screens/160x120i5/home_dual_on_b.png" width="200" alt="Dual watch Home with B selected">

### Change A or B

Press **#** on Home. The actions are:

| # | Action | Does |
|---|---|---|
| 1 | Talk on B (or A) | Selects the other channel |
| 2 | Change A | Opens the picker for A |
| 3 | Change B | Opens the picker for B |
| 4 | Caller | The actions for the last caller (dim until a call was heard) |
| 5 | Stop, stay on A (or B) | Ends dual watch on the selected channel |

<img src="../ux/screens/160x120i5/dual_actions.png" width="200" alt="Dual watch actions">

A channel can't be both A and B. Changing A or B clears the calls listed for it.

**Up** / **Down** and the knob move the selected channel through its zone, skipping the other channel. On the VFO they
step the frequency. In a zone with no other channel to go to, the radio says so ("Only one channel in this zone").

A channel you pick in Find, Channels or Zones becomes the selected channel; picking the other channel selects it. The
**VFO** key puts the selected channel on a VFO, and a second press takes it back to its channel. Copy to VFO copies
the selected channel into a VFO. A and B each get their own VFO, so both can be VFOs on different frequencies; the
radio remembers both. To set a VFO pane's frequency, select it and type the frequency. The digits appear on that pane
as you type; **Back** deletes a digit. Press **OK** or **#** to tune. Dual watch continues on the new frequency. With
no frequency being typed, **#** opens the dual watch actions. Hotspot mode and a codeplug write don't stop dual watch.

The zone keys (**Previous zone** and **Next zone**) move the selected channel to the
previous or next zone, on the zone's first channel that isn't the other one ("A zone: Simplex"). The VFO is a stop
before the first zone, as on Home: the selected channel goes to the VFO the other one isn't on ("B: VFO"). Dual watch
goes on.
The **Home zone** key moves it to the first zone. If **Up** / **Down** are set to **Zone** (Settings > Keys), they do
the same, and the knob still steps the channel.

### Stop it

Press **Back** twice on Home. The first press says "Press Back again to stop dual watch", so a stray press doesn't stop
it. If you entered a frequency or changed a setting for now, **Back** clears that first. The radio stays on the
selected channel ("Dual watch off: on B"). These stop it too: **\***, **7**; holding the **A/B** key; **#**, **5**; and a side
key set to **Dual watch**. Starting a scan (**OK**, **6**, **1**, or the **Scan** key) stops it, staying on the selected
channel. Nothing else stops it. If the radio can't go on with a channel (it was deleted, for example), Home says where
the radio is: "Dual watch off: on COUNTY DMR".

### Keys

| Key | Does |
|---|---|
| **PTT** | Talks on the selected channel |
| **#** | The dual watch actions |
| **\*** | The quick settings of the selected channel |
| **Up** / **Down**, the knob | The selected channel moves through its zone (VFO: a step) |
| **A/B** key (a press, or Settings > Keys), **Left** / **Right** | The other channel / A / B. With dual watch off, the **A/B** key says "Turn on dual watch first" |
| **Previous zone**, **Next zone**, **Home zone** | The selected channel goes to another zone |
| **Monitor** (held) | Opens the squelch on the selected channel. Dual watch waits there until you let go |
| **Dual watch** key (Settings > Keys), hold the **A/B** key | Starts (with the last B) and stops |
| **VFO** | The selected channel to the VFO, and back |
| **Back**, twice | Stops, staying on the selected channel |

Starting dual watch stops a zone scan. With **Large text** on (Settings > Display) Home shows one line per channel, the selected one
marked with an arrow.

[Design and layouts for every display](../ux/dual-watch.md)

The radio core can also scan a VFO range set by two frequencies. There is no menu item for that yet.
