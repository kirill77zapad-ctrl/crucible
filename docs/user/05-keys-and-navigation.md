<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 David Behnke -->

# Keys and Navigation

Each key does the same kind of thing on every screen.

## The five rules

1. **OK** opens or chooses the thing with the focus. Holding **OK** does the lasting version, such as save or make
   permanent.
2. **Back** goes back one level. On Home it undoes one temporary change per press. Holding **Back** returns to Home
   from anywhere.
3. **\*** opens quick settings for what you are doing. Holding **\*** locks or unlocks the keys.
4. **#** opens the actions for the thing with the focus, such as a person, a talkgroup, a message or the last caller.
   Holding **#** opens Recent.
5. **PTT** talks to the person or talkgroup with the focus in any list, once. With nothing focused, it talks to the
   channel's talk target.

The bottom line of most screens is the hint row. It shows what the nearest keys do there. What **Back** does is at
its right end, above the **Back** key.

Menus initially select the first available item. You can still move to a dimmed item and press **OK** to see why
it is unavailable. **Back** restores your previous menu selection.

## Key reference

The keys are named by their job ([Conventions](01-introduction.md#conventions-in-this-manual)).
[Key roles](23-radios.md#key-roles) lists which physical key does each job on your radio. It also lists what replaces
a key the radio doesn't have.

| Key | Press | Hold |
|---|---|---|
| **OK** | Home: open the hub. Lists: open or choose | Save or make permanent |
| **Back** | Back one level. Home: undo one temporary change | Home |
| **Up**, **Down** | Move the focus. Home: next or previous channel (VFO: frequency step), or zone or talk target with **Settings > Keys > Up/Down on Home** (the channel knob stays on the channel or the VFO frequency). Zone steps through the VFO too, as the next zone keys do. Editors: change the value | Repeats. Home: starts or stops a [scan](12-scan.md), or repeats or does nothing with **Settings > Keys > Hold Up/Down** |
| **\*** | Quick settings. While you transmit on FM with **PTT**: its [touch tone](08-fm.md#touch-tones-dtmf) | Lock or unlock the keys |
| **#** | While you transmit on FM with **PTT**: its [touch tone](08-fm.md#touch-tones-dtmf). Otherwise: actions for the focused item. Home: actions for the last caller. VFO: tunes a frequency being typed, as **OK** | DMR channels: the talk target picker (pick a talkgroup, or type an ID). Recent is **OK**, **3** |
| **0** to **9** | Home: start Find. Lists: pick a numbered row, or type to filter. VFO: type a frequency. While you transmit with **PTT**: FM sends the key's [touch tone](08-fm.md#touch-tones-dtmf), DMR nothing | Home: speed dial (not built yet), or the job you set with [number keys as shortcuts](#the-number-keys-as-shortcuts). While you transmit with **PTT**: as a press |
| **Previous zone**, **Next zone** | Home: previous or next zone. The VFO is a stop before the first zone, as in the Zones list | |
| **Monitor** | FM: opens the squelch while held. DMR, NXDN, P25: digital monitor (every talkgroup) on or off | |
| **Talk target** | Talk target picker (DMR channels) | Dual watch on or off |
| **Power level** | Home: next power level | Hold 1.5 s: emergency ([Emergency](11-emergency.md)) |
| **PTT** | Transmit | |
| Channel knob | Each click is one step. Clockwise: the next channel on Home (as **Up**), the next row down in a list or menu, a higher value in an editor. Counterclockwise: the opposite | |

The side keys (**Monitor**, **Talk target** and **Power level** on most radios) can do other jobs. Set them in
**Settings > Keys** ([Settings](17-settings.md#keys-key-4)) or in the codeplug.

Each key press gives a short key beep unless **Settings > Sound > Key tones** is off.

While the keys are locked (hold **\***), **PTT** still works. When **Settings > Key lock > PTT when locked** is off,
**PTT** gives an error beep and "PTT is off while locked: hold * to unlock".

## Moving around

The Home screen is the base. Every other screen is at most three levels away from it.

```
Home
 |-- *            Quick settings
 |-- OK           Hub: 1 Contacts, 2 Messages, 3 Recent, 4 Zones, 5 Channels, 6 Tools, 7 Settings,
 |                    8 APRS heard (a radio without # gets 9 Last caller)
 |-- #            Actions for the last caller
 |-- hold #       Talk target picker (DMR)
 |-- 0-9          Find
 '-- Talk target  Talk target picker
```

In numbered lists (the hub, Tools, Settings, actions, quick settings) a number key picks the row with that number
directly. For example, **OK**, **6** opens Tools.

Each entry of the hub, Tools and Settings has the same number on every radio. A number that your radio has no entry for
does nothing. **9** opens the rest of a menu that has more than nine entries:

| Key | Tools | Settings |
|---|---|---|
| **1** | Scan | Sound |
| **2** | Identify signal | Display |
| **3** | Tone search | Talk & listen |
| **4** | APRS | Keys |
| **5** | Position | Power saving |
| **6** | Satellite | Location |
| **7** | Roaming | Connections |
| **8** | RSSI graph | My radio |
| **9** | More | More |
| **9**, **1** | Rooms | Key lock |
| **9**, **2** | D-STAR heard | Privacy |
| **9**, **3** | USB network | Signaling tones |
| **9**, **4** | Diagnostics | Advanced |
| **9**, **5** | Hotspot | |
| **9**, **6** | Single-freq repeater | |
| **9**, **7** | Zones/Chs Received, while one waits | |

A radio with a color screen shows these menus as a grid of icons: **Up** and **Down** (or the knob) move one icon at a
time, and an entry that can't be used now is dimmed. **Settings > Display > Menu style** set to **List** shows them as
lists, with the same numbers.

<img src="../ux/screens/160x120i5/tools.png" width="200" alt="The Tools menu as a grid">
<img src="../ux/screens/160x120i5/tools_list.png" width="200" alt="The Tools menu as a list">

In long lists (Contacts, Channels, a zone's channels) the number keys filter the list by name, the way a phone
keypad spells words. **2** is ABC, **3** is DEF, and so on to **9** (WXYZ). Each key narrows the list to names with a
word that starts with those letters. **Back** deletes the last key typed, then leaves the list.

<img src="../ux/screens/160x120i5/hub.png" width="200" alt="The hub">

## Find

On Home (not in the VFO), a number key opens Find. Find searches everything at once. Type digits. Find lists, in
this order:

1. The channel at that position in the current zone. "12" lists channel 12.
2. The digits as a frequency in one of the radio's bands, read as in the VFO: "438250" lists "Tune VFO to 438.250".
   **OK** opens the VFO on it. The VFO's mode, power and tones stay as they were.
3. Channels in the zone, contacts and talkgroups, zones, places (Contacts, Messages and so on) and settings whose
   names match the keys as letters.
4. Contacts whose DMR ID starts with the number, from three digits on.
5. The number itself, as a talkgroup ("Talk to TG 3100", "not saved") and as a private call ("Private call 3100").
6. "Create contact 3100" when no contact has that ID. **OK** opens New Contact ([Contacts](09-dmr.md#contacts)).

Then:

| Key | Does |
|---|---|
| **OK** | Go to the channel or zone, tune the VFO, open the place or setting, talk to the talkgroup or person for now, or create the contact |
| **PTT** | Talk to the focused talkgroup or person once |
| **#** | Actions for the focused talkgroup or person |
| **Back** | Delete the last digit. With one digit left, leave Find |

Settings also answer to other names. For example, "promiscuous" finds Digital monitor and "TOT" finds TX timeout.

<img src="../ux/screens/160x120i5/find_name.png" width="200" alt="Find, matching a name">
<img src="../ux/screens/160x120i5/find_number.png" width="200" alt="Find, matching a number">

## The number keys as shortcuts

With **Settings > Keys > Number keys** set to **Shortcuts**, each number key does a job on Home. It is **Search** until
you change it. None of the jobs makes the radio transmit.

| Key | Job |
|---|---|
| **1** | Start or stop the scan |
| **2** | The next power level |
| **3** | Pick a talkgroup |
| **4** | Zones |
| **5** | Channels |
| **6** | Contacts |
| **7** | Dual watch on or off |
| **8** | Monitor on or off |
| **9** | Satellite passes |
| **0** | The list of these jobs. Hold it for the list of the holds |
| **#** | Dial or search, Last caller, Recent calls, Jump to channel, and on a YSF channel Rooms |

To find something, press **#**, then **1**, and type. To go to a channel, press **#**, then **4**, type its number and
press **OK**; typing letters as on a phone finds it by name. To give a key another job, use the rows Key 1 to Key 9
under Number keys. Key 1 hold to Key 9 hold give it a second job for a long press; they do nothing until you set them.
In the VFO the number keys still type a frequency, and in menus they still pick rows. While **#** means the scan's
menu or a typed frequency, it still does.

<img src="../ux/screens/160x120i5/home_keys.png" width="200" alt="The number keys and their jobs">

## Temporary and permanent changes

Changes you make while operating (power, squelch, tone, timeslot, color code, mode, talk target) are temporary. They
last until you change the channel or press **Back** on Home. Home marks the changed fields. To keep a change in the
channel, hold **OK** on Home or in quick settings. The radio shows "Saved to channel".
In the VFO, changes are kept automatically, so a hold says "VFO settings save automatically". Squelch is one
setting for the whole radio, so squelch set in the VFO becomes the default squelch on every channel too (the same as
holding **OK** to save it on a channel). If another
write is in progress, it says "Save busy: try again"; wait a moment and hold **OK** again.

**Back** on Home clears one thing per press, in this order:

1. a frequency being typed
2. a banner
3. the scan
4. the reply window
5. digital monitor
6. all temporary changes together ("Changes undone")

## Key lock

On Home, hold **\*** to lock the keys. The screen shows "Keys locked: hold * to unlock" and an "L" in the status line.
While locked, **PTT** and **Monitor** still work. Any other key, and the channel knob, shows the unlock hint. Hold
**\*** again to unlock. The volume knob still works, unless **Settings > Key lock > Knob when locked** is Off.
In menus holding **\*** doesn't lock, so a slow press can't lock the keys in the middle of a task.

**Settings > Key lock > Auto lock** locks the keys by itself after a time without a key press. A radio with only
side keys (no keypad, no Back key) never locks by itself: nothing could unlock it.

A mobile radio may have no key lock at all, since nothing presses its keys in a pocket and its hand microphone may be
its only keypad. On such a radio, holding **\*** opens quick settings and holding **#** opens the talk target picker on
a DMR channel or the caller's actions on any other, and **Settings > Key lock** is dimmed. The
[radio reference](23-radios.md) says which radios work this way.

<img src="../ux/screens/160x120i5/home_locked.png" width="200" alt="Home with the keys locked">

## Toasts and banners

Short messages ("toasts") appear in the hint row for about two seconds. A toast shows the result of an action, or why
something isn't available. A long toast takes a second line above the hint row and isn't cut short. Banners announce
events (a message, a call alert, a radio check result) for eight seconds. While a
banner about a message or a call alert is up, **#** opens what it is about. **Back** on Home hides it.
