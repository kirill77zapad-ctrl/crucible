<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Satellites
group: Data and tools
order: 20
requires: SATELLITE_TLE
summary: Find satellite passes and track FM satellites with Doppler correction.
---
The radio finds the passes of FM satellites and corrects the Doppler shift during a pass. It must have orbital data
(TLEs), your position and the time.
<!-- spec: docs/spec/satellite.md -->

## Load the orbital data

Use the [Satellite TLE page](../tools/satellite/index.html) of the Crucible site.

1. Connect the radio with the programming cable.
2. Click **Load latest TLEs (AMSAT and PE0SAT)**.
3. Select up to 18 satellites.
4. Click **Push to radio over USB/serial**.

The push replaces the satellite list of the radio. It does not change your channels. The radio shows a warning when
the TLEs are 14 days old.

## Track a satellite

1. Push **OK**, **6** and **6** to open **Satellite**.
2. Select a pass. The list shows the time to the start of each pass. The radio calculates the passes again each
   time you open the list. During the calculation, the radio shows the last list below **Predicting passes**.
3. Push **OK** to track the pass.
4. Push **OK** again to stop.

During the pass, the sky plot shows the position of the satellite. The large number shows the elevation of the satellite
in degrees. On a color display, the label **Elev** is above the number. On the small display, a diamond shows the
position of the satellite.

Before the satellite rises, the large number is dim and has the label **Max**. It shows the maximum elevation of the
subsequent pass. If the radio does not know the maximum, the number is negative and shows the elevation of the satellite
below the horizon.

You can set a key to **Satellite** in **Settings > Keys**. Push that key to open the list of passes from any screen.
Push **Back** to return. When the radio tracks a satellite, the key opens the Satellite screen again. When you push
the key on a satellite screen, the radio goes to the Home screen and stops the satellite.

The radio tracks in FM at 12.5 kHz. This is also true on a DMR, P25, NXDN, YSF or M17 channel. While the radio
tracks, the Home screen, Large text, dual watch and **Quick** show the name of the satellite in place of the channel
name. The frequency line shows the uplink frequency after an arrow, for example **144.9988 →435.0036**. **TX freq**
in **Quick** also shows the uplink frequency.

When you stop, the radio sets the channel again as it was before and
shows the channel name. For SO-50, hold **OK** to send the 74.4 Hz tone for 2 s.

If a scan operates when you start, the scan stops. The radio shows **Scan stopped for tracking**. If dual watch
operates, dual watch stops until you stop the satellite. The radio shows **Dual watch paused**. If the radio cannot
track the satellite, it shows **Satellite unavailable**.

The radio transmits at its highest power level. The TX row shows the power level at the end, for example **5W**. A
temporary level shows in the warning color.

To change the power, set a key to **Power level** in **Settings > Keys**. Push that key on the Satellite screen.
The radio shows **Power** and the new level, and the TX row changes. The new level stays until you stop the
satellite. Then the radio uses the power level from before.

On a small screen, the TX row does not show
**TX**. It is the row below **RX**.

Before AOS and after LOS, the receiver stays on the satellite's frequency without the Doppler correction. At AOS, it
changes to the corrected frequency. The receiver changes its frequency in steps of 1 kHz during a pass. Each step can make a short click. Near the middle
of a high pass, the steps come about every 8 s. The radio sets the transmit frequency when you push PTT.

Before AOS and after LOS, the radio is quiet. The radio is also quiet when it cannot track the satellite, for example
with no GPS fix. If the squelch of the channel or the radio is open, the radio uses the default squelch level. Home
shows this level with an up arrow. If you change the squelch after you start the satellite, the radio uses your level.

Before AOS and after LOS, the radio also sets the RX tone to 254.1 Hz. Satellites and ground stations do not send this
tone, thus no signal and no noise opens the squelch. Home shows **R254.1** in the warning color for this RX tone, not for an error in the channel. At AOS, the radio removes
this RX tone. When you stop the satellite, the radio sets the RX tone of the channel again. The radio does not change the TX tone.

If the radio cannot track the satellite, for example with no GPS fix, the RX tone stays on during a pass. To hear the
pass, push **\*** and then **6** to open the squelch.

**Settings > Talk & listen > Pass squelch** sets the squelch during a pass. The default is **Open**. Before AOS, or
when Pass squelch is **Normal**, push **\*** and then **6** to open the squelch. Push **\*** and then **6** again to
close the squelch.

The screen stays on at full brightness from AOS to LOS while the radio tracks the satellite. Before and after the pass,
the screen dims and goes off at the usual times.

## Date and time
<!-- requires: CLOCK -->

To use satellite passes on a radio without GPS, set the position and the time. For the position, see
[Radios without GPS](aprs.md#radios-without-gps). A radio with GPS gets both from a GPS fix. A push from the Satellite
TLE page also sets the time.

When the radio has no position, the pass list shows **No position: set it**. When it has no time, the list shows
**No time: set it**. Push **OK** on that row to open the setting.

To set the time:

1. Open **Settings > Location > Date & time**.
2. Select **UTC date** and push **OK**.
3. Type the year, the month and the day. Hold **OK** to save.
4. Select **UTC time** and push **OK**.
5. Type the hours, the minutes and the seconds in UTC. Hold **OK** to save.

Use UTC, not your local time. The **Source** row shows where the time came from and how old it is. A radio with GPS
sets its time from each GPS fix. A time that you type stays until the next fix.

{{boards/dm32}} and {{boards/db25d}} have no clock that keeps the time. They lose the time at each start.
{{boards/dm1701}}, {{boards/md9600}} and {{boards/mduv380}} keep the time through a restart. We do not know yet if they
keep it when the power is off. If you use satellite passes, check the time after you start the radio.
<!-- unsure: Clock across power-off (tbd, Dave's radio QA): does it keep time on {{boards/dm1701}}, {{boards/md9600}} and {{boards/mduv380}}? Is it lost on {{boards/dm32}} and {{boards/db25d}}, which have no RTC hook? -->
<!-- spec: docs/spec/clock.md -->
