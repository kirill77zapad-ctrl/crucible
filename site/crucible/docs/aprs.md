<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: APRS and GPS
group: Data and tools
order: 10
requires: APRS
summary: Send and receive APRS positions and messages, and use the GPS.
---
APRS sends your position and short messages. Push **OK**, **6** and **4** to open the APRS page. The callsign is the
first word of the radio name.
<!-- spec: docs/spec/aprs.md -->

The radio does not send a beacon until you set **Automatic beacons** to on. **Send position now** sends one position
at any time. Transmit only on amateur frequencies.

| Row | What it does |
|---|---|
| **Frequency** | A regional frequency, or **Custom**. |
| **Power** | **As channel**, or a power for APRS. |
| **Path** | The default is WIDE1-1,WIDE2-1. |
| **Interval** | Off, 1, 2, 5, 10 or 30 minutes. |
| **Send via** | AFSK, DMR or both. |
| **SSID** | 0 to 15. The default is 7. |

The radio sends a beacon not more often than one time in 30 s. **PTT** always stops a beacon.

## APRS on FM
<!-- requires: APRS_AFSK -->

The radio sends AFSK packets on the APRS frequency. **KISS on USB** lets a program on the computer use the radio as
a TNC.

## APRS over DMR
<!-- requires: APRS_DMR -->

The radio sends positions to a DMR gateway ID. The default gateway is 310999.

## Receive
<!-- requires: APRS_RX -->

The radio decodes APRS on the APRS frequency in FM. **Stations heard** shows the stations. A message to you shows
for about 8 s, and the radio sends an acknowledgment.

## Sent messages
<!-- requires: APRS_SENT -->

**Messages > APRS sent** shows the last four APRS messages that you sent. Push **OK** on a message to see all of its
text. The radio removes the list when you turn it off.

| Status | What it means |
|---|---|
| **Waiting to send** | The radio did not transmit the message yet. |
| **Waiting for ACK** | The radio transmitted the message. It waits for an acknowledgment. |
| **Acknowledged** | The other station received the message. |
| **No ACK** | The radio transmitted the message, but it received no acknowledgment. |
| **Rejected** | The other station did not accept the message. |
| **Replaced** | You sent a new message before the acknowledgment. The radio stopped the transmissions of this one. |
| **Sent** | The radio transmitted a message that does not request an acknowledgment. |
| **Not sent** | The radio could not transmit the message. |

Stay on the APRS frequency in FM after you send a message. On other channels, the radio cannot receive the
acknowledgment. Then the status becomes **No ACK**, although the other station possibly has the message.
<!-- spec: docs/spec/aprs.md#412-messages-sent-config_aprs_sent -->

## iGate
<!-- requires: APRS_IGATE -->

The radio can send the packets it hears to APRS-IS. This operates with `tools/aprs_gate.py` on a computer, or
in USB network mode.
<!-- spec: docs/spec/aprs.md -->

## APRS on the **Codeplug** page
<!-- requires: CPS_FAST -->

The **APRS** tab of the [**Codeplug** page](../channels/index.html) shows the APRS configurations. Click the
**Edit** button of a row to open all of its settings. **Save** keeps the changes. **Undo** removes all the changes
of one save.

The radio uses the **SSID**, the path, the **Comment** and the frequency of configuration 1. It keeps the other
settings for other CPS programs.

| Setting | What it does |
|---|---|
| **APRS frequency (MHz)** | Empty: the radio uses its own APRS frequency. |
| **Digipeater path** | Select **None**, WIDE1-1, WIDE1-1,WIDE2-1, WIDE2-1 or WIDE2-2. The radio uses these paths. Select **Other** to write **Path 1** and **Path 2**: the radio then keeps its own path. |
| **Latitude**, **Longitude** | Decimal degrees. South and west are negative. |
| **Grid locator** | 4, 6 or 8 characters. A locator gives the center of its square. When you change the degrees, the page changes the locator. |
| **Symbol** | Select a symbol from the list, or write the **Table** and **Code** characters. |
| **Position ambiguity** | Makes the position less accurate, from about 200 m to about 100 km. |

**Problems** shows the errors and warnings of each configuration. A frequency outside the amateur bands is a
warning: the radio does not transmit on it.
<!-- spec: docs/spec/aprs.md -->

## GPS
<!-- requires: GPS -->

**Settings > Location** has these rows:

- **GPS**: on or off.
- **Position source**: **Auto** uses fresh GPS coordinates, then fresh computer coordinates, then the fixed position.
- **Fixed position**: a latitude and a longitude, or a grid square.
- **Fix beep** is off by default. On a radio with GPS, set it to **On** before you turn the radio off.
  When you turn the radio on again, it gives one beep at the first GPS fix. During a call, the beep waits
  until the radio is idle. To change its volume, use **Settings > Sound > Tone volume**.

Not all radios have a GPS module, and not all versions of one model have it. {{boards/dm32}} has a module. Some
versions of {{boards/db25d}}, {{boards/md9600}} and {{boards/mduv380}} have a module. Other versions do not.
{{boards/dm1701}} has no module from the factory, but it finds a module that you add.
<!-- unsure: {{boards/db25d}}: GPS on some versions comes from Dave's memory. Confirm on a radio (QA). -->

You do not have to know the version of your radio. The radio looks for a GPS module by itself. When it finds one,
the status bar shows a GPS symbol. When it finds none, the **GPS** rows show **No GPS on this radio** and the GPS
screen shows **No GPS, or it is off**. The radio then uses the **Fixed position**.

## Radios without GPS
<!-- requires: GPS -->

Without a GPS module, the radio uses the position that you set. APRS, DMR position and satellite passes use it.
Satellite passes also use the time: see [Satellites](satellite.md#date-and-time).

### Set your position

1. Open **Settings > Location > Fixed position**.
2. Select **Latitude** and push **OK**.
3. Type the degrees with 4 decimal places. For 33.7490, type 337490.
4. Push **Up** or **Down** to select N or S.
5. Push **OK** to save.
6. Do steps 2 to 5 again for **Longitude**, with E or W. For 84.3880, type 843880.

Longitude has 3 digits before the decimal point. The radio adds the first 0 for 20 to 99 degrees. For 10 to 19
degrees, type the 0: for 12.5000, type 0125000.

You can type a grid square instead. Select **Grid**, push **OK**, type 4, 6 or 8 characters (for example EN82mn), then
push **OK**. The radio uses the center of the square. 6 characters are enough for APRS and satellite passes.

Set **Position source** to **Auto** or **Fixed**. **Auto** uses the GPS when it has a fix, and the fixed position at
other times. The radio keeps the fixed position when it is off. On a radio with GPS, **Save GPS position** copies the
GPS position into the fixed position.
<!-- spec: docs/spec/position.md -->

## Position screen
<!-- requires: GPS_SKY -->

**Tools > Position** has 4 pages: **Status**, **Sky**, **Signal** and **Grid**. Push **Up** or **Down**, or **1**
to **4**, to change the page.

The **Status** page shows the speed first. Then it shows your position in the format that you set in
**Settings > Location > Position format**:

- **Degrees**: latitude and longitude in decimal degrees.
- **Deg min sec**: degrees, minutes and seconds.
- **Grid**: the Maidenhead grid locator.
- **UTM**: see [UTM position](#utm-position).

### UTM position
<!-- requires: GPS_UTM -->

Set **Settings > Location > Position format** to **UTM**. The **Status** page then shows the UTM zone and
hemisphere, the distance east, and on the next line the distance north, in meters. Example: **19N 330448E** and
**4691812N**. UTM shows a dash north of 84 N and south of 80 S.
