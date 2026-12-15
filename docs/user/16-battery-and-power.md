<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 David Behnke -->

# Battery and Power

The battery, power level and power switch values depend on the radio. The [Radio reference](23-radios.md) has them
for each radio. A radio without a battery (a mobile on a fixed supply) has none of the battery items in this chapter:
no battery icon or percentage, no Battery saver or Low battery warning setting, and no battery warnings.

## Battery level

The status line shows the battery as an icon and a percentage. On a small screen a page's title takes over the
status line, so the battery shows on Home and on the larger screens' pages. The percentage turns to the warning color at the low
battery warning level and below. The level is set in **Settings > Power saving > Low battery warning** (15 % by default).

The radio reads the battery once a second. It doesn't read it while transmitting or for 3 s after, because the
voltage sags under transmit. The percentage stays where it was while you transmit.

## Low and critical battery

At the low battery warning level the radio shows the banner "Battery 15%: charge soon" (with the actual percentage)
and plays the low battery beep. The warning repeats every 5 minutes while the battery stays at or below that level.
It stops once the battery is 3 % above the level (charged).

Most radios also have two voltage thresholds. Whichever warning comes first applies.

| Level | What the radio does |
|---|---|
| Low | Low battery beep (800 Hz, then 600 Hz), again every 2 minutes. The backlight is limited to 30 % |
| Critical | Critical beep (600 Hz three times), again every 30 s. Every transmission is refused |

Three readings in a row below a threshold change the level. The level goes back up when the battery is 0.2 V above
the threshold. A radio without voltage thresholds has the percentage warning only.

## Transmit power

Each radio has its own set of power levels. Each channel's power comes from the codeplug. A channel without one uses
the radio's default level. Set it in **Settings > Talk & listen > Default TX power**: choose
**Factory default**, or any of the radio's supported levels. A channel with an explicit power keeps its own
level. Changing the default reloads the current channel and clears temporary changes.

In the channel editor, **Power** offers every supported level and **Radio's (level)** to inherit the
current radio default. Names follow the transmit band where the board provides different labels.

| Way to change it | Levels |
|---|---|
| **\***, **1** | Opens a picker with every supported level; **OK** applies the selected level, **Back** cancels |
| **Power level** key on Home | All of the radio's levels, one per press (radios with that key only) |

Both changes are temporary on a saved channel. Hold **OK** on Home to save the level to the channel.
The VFO keeps its own power across restarts. Builds without `CONFIG_TX_POWER_MENU` omit the default-power menu.
Quick Power cycles through the lowest, factory default and highest levels. If the factory default is the lowest
or highest and the radio has at least three levels, the second level serves as the middle stop. On a radio with
one or two levels, Quick Power uses those levels. The channel editor still offers every level.

Power levels use the radio's calibration. Use the lowest power that reaches the other station.

### Guided power calibration

With supported firmware, open **Power tuning** in the Codeplug Editor's **Radio** tab. When the editor lists
the three slots, choose a saved frequency to adjust it or choose an empty slot. You can replace an occupied slot
by choosing a different frequency. Older firmware uses the slot for the tuned frequency or the first empty slot.

Connect a wattmeter and dummy load. On the radio, select the test frequency in simplex FM without a transmit
tone. Select **Verify radio frequency** in the editor. Choose **One level** or **All available levels**.
Enter the desired watts if you want the editor to suggest a different drive after a reading. Choose **Prepare for
manual PTT**, key the radio, and enter the watts on the meter. If you miss the reading, choose **Repeat missed
reading** and prepare another test. On supported radios you can also confirm the load and start a short timed
transmission in the editor.

Review the frequency and levels before you save. To replace a slot, confirm that the editor will remove its
old settings and save the new frequency. The other slots stay as they were. Use **Undo last save** to review and
restore the previous slot. Each preset applies at its exact transmit frequency. You can restore the radio's
original calibration for one level or all levels at that frequency.

## Backlight

**Settings > Display > Brightness** sets the backlight level. Quick settings has it too (**\***, **9**).
On some radios a dimmed screen goes to full brightness while transmitting or receiving a signal, to keep the
backlight out of the audio, and returns to its set level when idle. Key beeps leave the brightness as set.

**Settings > Display > Backlight Dim/Off** sets two times: when the backlight dims to a fifth of the brightness, and
when it goes off. `30s/2m` dims after 30 s and goes off after 2 minutes. `30s/dim` dims after 30 s and stays on,
readable at a glance (on a desk or a bench), at the cost of some battery. Any key brings it back; with the
backlight off, that key only turns it on, except PTT, Monitor, Monitor (hold) and Emergency, which act at once.

The backlight also comes on for what needs you:

| Comes on | Stays as it is |
|---|---|
| A call you hear (DMR), or a signal that opens the squelch (FM) | A DMR call on a talkgroup you don't listen to |
| A message, call alert, private call or emergency | The radio's own data: ARS registration, ACKs, location answers |
| Your own transmission, or a refused PTT | Timed beacons (APRS), roaming probes, hotspot traffic |
| | Broadcast FM that keeps playing |

## Battery saver

**Settings > Power saving > Battery saver** puts the receiver to sleep on an idle FM channel. After 10 s without activity the
receiver sleeps and wakes for 100 ms at a time to listen. It is off by default.

A carrier heard during a listening window keeps the receiver awake so it can check the channel's RX tone. With
squelch set to Open, the saver uses the default squelch level to detect a carrier. A weaker call can be missed
while the receiver is cycling. A carrier with the wrong tone or no tone keeps the receiver awake with the speaker
muted and can use more battery. The idle delay starts again when the carrier clears.

These stop the battery saver:

- a key press, monitor, scan or VOX;
- a DMR channel, or hotspot mode;
- a channel the codeplug marks "no battery saving".

## Auto power off

**Settings > Power saving > Auto power off** switches the radio off after a time without use: Off, 30 min, 1 h or 2 h (Off by
default). A key press, a call received or sent, a scan and hotspot mode count as use. One minute before, the radio
beeps and shows "Switching off in 1 min / Any key keeps it on". Any key cancels it.

On a radio with the power switch on its volume knob, the knob is still on when auto power off acts. Whether each
radio can cut its own power then is in the [Radio reference](23-radios.md). A radio that can't cut it comes back up
after 2 s, shows "Couldn't switch off / Turn the knob off", and keeps running as before.

## Turning off

Turn the radio off with its power switch. On the handhelds this is the volume knob, turned counterclockwise until it
clicks. Where the radio sees the switch, it finishes what it is doing (an ARS deregistration, at most 3 s), saves its
settings and switches off. The [Radio reference](23-radios.md) describes the power switch of each radio.
