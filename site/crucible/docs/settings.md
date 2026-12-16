<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Settings
group: Operate
order: 40
requires: UI_SETTINGS
summary: The Settings menu, keys, transmit power, the display and battery saver.
---
To open **Settings**, push **OK**, then **7**. You can also push **\***, then **0**
([Keys](radios.md#keys) gives the keys of a radio without a keypad). Push a number key to open a
group. The radio saves each change immediately. The text on the screen is in English.

## The menu keys
<!-- requires: MENU_GRID -->

Push **OK** on the Home screen to open the menu. Each entry has a number key, and the number is the same on each radio.
If your radio does not have an entry, its number key has no effect. In **Tools** and **Settings**, **9** (**More**) shows more entries.

| Key | Tools | Settings |
|---|---|---|
| **1** | Scan | Sound |
| **2** | Identify signal | Display |
| **3** | Tone search | Talk & listen |
| **4** | APRS | Keys |
| **5** | Position | **Power saving** |
| **6** | Satellite | Location |
| **7** | Roaming | Connections |
| **8** | RSSI graph | My radio |
| **9** | More | More |
| **9**, **1** | Rooms | Key lock |
| **9**, **2** | | Privacy |
| **9**, **3** | USB network | Signaling tones |
| **9**, **4** | Diagnostics | Advanced |
| **9**, **5** | Hotspot | |
| **9**, **6** | Single-freq repeater | |
| **9**, **7** | Zones/Chs Received, while one waits | |

On a color display, the menu shows icons. To show lists, set **Settings > Display > Menu style** to **List**. The keys do not change.

## Keys
<!-- requires: KEY_ASSIGN -->

**Settings > Keys** sets the function of each side key. Each key has a row for a push and a row for a hold.

| Setting | Default |
|---|---|
| **Long press time** | 600 ms |
| **Key repeat** | 120 ms |
| **Up/Down on Home** | **Channel** |
| **Hold Up/Down** | **Scan** |
| **Knob** | **Channel** |
| **Knob sticky** | **Off** |

**Hold Up/Down** sets what occurs when you hold **Up** or **Down** on the Home screen:

- **Scan**: Push the key to go to the next channel. Hold the key to start a scan. Hold the key again to stop the scan.
- **Fast step**: Hold the key to go through the channels quickly.
- **Nothing**: Hold the key and nothing occurs.

**Knob** sets what the knob does on the Home screen. The radio shows this setting when it has a channel knob, or when
a side key does **Selector toggle**.

- **Channel**: Turn the knob to go to the next channel. This is the default.
- **Volume**: Turn the knob to change the volume. The radio shows this value only when it has no volume knob. To
  change the channel with the knob, push **VOL** first. If **VOL** does **Selector toggle**, hold **VOL**. The knob changes the channel until you stop for 3 seconds or
  push **Back**.
- **Zone**: Turn the knob to go to the next zone. The radio shows **ZONE** on the status line.
- **Talkgroup**: Turn the knob to go to the next talkgroup of a DMR channel. The radio shows **TG** on the status
  line. Refer to [DMR](dmr.md#talkgroups).

Set a side key to **Selector toggle** to change the job of the knob quickly. Push the key to go to the next job:
**Channel**, **Volume**, **Zone**, then **Talkgroup**. The radio shows **Knob: Channels**, **Knob: Volume**, **Knob: Zones** or **Knob: Talkgroups**.
When **Up/Down on Home** is **Channel**, **Up** and **Down** change the channel on a radio with a knob. On a radio
without a knob, **Up** and **Down** do the knob job. The **Zone** and **Talk target** settings always use their own jobs.

When you hold **Up** or **Down**, the radio does the **Hold Up/Down** job. Thus with **Scan**, a hold starts or stops a scan for all knob jobs.

**Knob sticky** sets what occurs after you push **Selector toggle**. The radio shows this setting only when a side key
does **Selector toggle**.

On some radios, a side key does **Selector toggle** by default. On these radios, **VOL** does **Selector toggle**. Hold
**VOL** to open the volume setting. You can set the key to a different job in **Settings > Keys**.

- **Off**: Push **Back** on the Home screen to return to the **Knob** job. When the radio starts, the knob uses the
  **Knob** setting. This is the default.
- **On**: The job stays until you push **Selector toggle** again. The radio keeps the job when you turn it off.

Set a side key to **Knob: zones** to go directly to the **Zone** job.

Set a side key to **Satellite** to open the list of satellite passes. Refer to [Satellite](satellite.md).

Set a side key to **Quick menu** to open the quick settings. Set a side key to **OK** to use it as the **OK** key. You
can set **OK** for a push and for a hold.

Set a side key to **Monitor (hold)** to listen only while you hold the key:

- On an FM channel, the squelch is open while you hold the key.
- On a DMR, NXDN, P25 or M17 channel, the digital monitor is on while you hold the key. If you release the key during
  a call, the radio plays the call to its end. Then the digital monitor stops.
- If the digital monitor is already on when you push the key, the key does not change it.

You can set **Monitor (hold)** only on the push row of a side key.

### Number keys
<!-- requires: HOME_KEYS -->
<!-- spec: docs/spec/ui.md#3-key-meanings -->

**Settings > Keys > Number keys** sets what the number keys do on the Home screen:

- **Search**: Push a number key to find a contact, a channel or a menu. This is the default.
- **Shortcuts**: Push a number key to do its job. The table shows the jobs.

| Key | Job |
|---|---|
| **1** | Start or stop a scan. |
| **2** | Set the subsequent power level. |
| **3** | Select a talkgroup. |
| **4** | Show the zones. |
| **5** | Show the channels. |
| **6** | Show the contacts. |
| **7** | Start or stop dual watch. |
| **8** | Set the monitor to on or off. |
| **9** | Show the satellite passes. |
| **0** | Show the list of jobs. |
| **#** | Search, show the last caller or show the recent calls. Go to a channel. On a YSF channel, also show the rooms. |

No job makes the radio transmit. On the VFO, the number keys write a frequency as usual.

To change a job:

1. Set **Number keys** to **Shortcuts**.
2. Select **Key 1** to **Key 9** below it.
3. Push **OK** until the radio shows the job that you want.

Each key can have a second job. **Key 1 hold** to **Key 9 hold** set the job for a long push. At first, a long push
does nothing. Hold **0** to see the list of these jobs.

To go to a channel:

1. Push **#**, then **4**.
2. Write the number or the name of the channel.
3. Push **OK**.

The radio keeps the jobs in the channel file.

## Transmit power
<!-- requires: TX_POWER_MENU -->

**Settings > Talk & listen > Default TX power** sets the power for the radio. On the Home screen, push **\***, then
**1**, to select a power now. Hold **OK** to save the power in the channel. When you push the power key on the Home
screen, the radio goes to the next power and shows the new power.

{{boards/md9600}} has five power levels. The names are the same on the two bands.

| Level | Power |
|---|---|
| -L | The minimum power, for a station that is very near you. About 100 mW on UHF and 250 mW on VHF. |
| L | The factory 5 W row. |
| M | The factory 10 W row. |
| H | The factory 25 W row. |
| H+ | The maximum power: 40 W or more. |

The default is L. The power of a factory row is different on each radio and on each band. Measure the power with a
wattmeter. Earlier versions had a 1 W level. A channel or a setting on 1 W is now on -L.

## Display
<!-- requires: UI_COLOR -->

**Settings > Display** sets the color of the screen.

| Setting | Values |
|---|---|
| **Theme** | **Dark**, **Light**, **High contrast** or **Night (red)**. The default is Dark. |
| **Highlight color** | The color of the selected item. |
| **Filled status bar** | On or off. The default is on. |

## LCD clock and reset
<!-- requires: LCD_CLOCK -->
<!-- spec: docs/spec/hardware-md9600.md -->

On {{boards/md9600}}, **Settings > Display > LCD clock** sets the screen's clock to **18 MHz** or **4.5 MHz**. The default is
18 MHz. The radio saves your choice and uses it when you turn it on again.

You can assign **LCD reset** to the push or hold action of any programmable key in **Settings > Keys**. The radio does
not assign it to a key by default. If the screen goes blank, push the assigned key to restart the LCD controller and
draw the screen again. The radio and its scan continue.
An earlier **LCD redraw** key assignment now uses that key's default action. A saved **LCD reset** assignment
still resets the display.

## Large callsigns
<!-- requires: CALLER_BIG -->

During a digital call, the radio shows the callsign in large letters. If there is no callsign, it shows the name or the
ID.

## The Home screen
<!-- requires: SIGNAL_SLOPE HEARD_LIST -->

- On a digital channel with no call, the radio shows the last stations that it played. Each station shows one time,
  with the time after its last call. A 160x128 display shows three stations. A larger display shows five. A 128x64
  display shows only the last call.
- The first row also shows the talkgroup or the DG-ID of the call. The row of a private call shows **To you** or
  **Private**.
- The list stays when you change the channel. When you set the radio to off, the list becomes empty.
- The steps of the signal meter become higher from left to right. On a 128x64 display, the steps have one height.

## The colors of the Home screen
<!-- requires: HOME_COLORS -->

The frequency and the talkgroup are cyan. The settings and the mode are violet. The callsigns are yellow. In the
**Light** theme, these colors are darker. The themes **High contrast** and **Night (red)** do not use these colors for
the Home screen.

## Fonts
<!-- requires: FONT_AA FONT_BIG FONT_XL -->

The screen shows smooth text and a larger font. There is no setting.

## Letters with accents
<!-- requires: FONT_LATIN1 -->

The name of a channel or a contact can have letters with accents, such as `É`, `Ñ` and `ü`. A radio without this
function shows the same letters without the accents.

## Bluetooth
<!-- requires: BT_PTT -->

A radio with a Bluetooth module can use a paired PTT button or hand microphone. **Settings > Connections >
Bluetooth** sets this function. The default is **On**. **Off** makes the radio ignore the paired device. The module
stays on. The setting is dim until the module answers.
<!-- spec: docs/spec/radio-features.md -->

## Battery saver
<!-- requires: BATTERY_SAVE -->

**Settings > Power saving > Battery saver** stops the receiver for short times on an FM channel with no signal. The
default is **Off**.

## Frequency trim
<!-- requires: REF_TRIM -->

**Settings > Advanced > Freq trim UHF** and **Freq trim VHF** correct a radio that is off frequency. Each one moves
the receive and transmit frequency together. Freq trim VHF is for frequencies below 300 MHz. Freq trim UHF is for
frequencies above 300 MHz.

1. Measure the frequency error on each band with a frequency counter or a service monitor.
2. Write the error with the opposite sign, in ppm, in the setting for that band.

The range is -10 to +10 ppm. The default is 0. After an update from a release with one Freq trim, the two settings
start at the old value.

## Diagnostics
<!-- requires: DIAG -->

Push **OK**, **6**, **9** and **4** to open **Diagnostics**. Push **\*** for the next page. Push **Back** to close.

The third line shows the battery voltage and the battery level, for example **batt 7.6 V 84%**. On a radio that
gets its power from a DC supply, the line shows the supply voltage, for example **supply 13.8 V**. If the radio
cannot measure a voltage, this line is not there.
