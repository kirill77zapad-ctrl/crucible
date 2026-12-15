<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Scan and dual watch
group: Operate
order: 20
requires: SCAN
summary: Scan a zone or a band, and watch two channels.
---
## Scan

To start a scan, push **OK**, **6** and **1**. You can also hold **Up** or **Down** on the Home screen, or set a
side key to **Scan**. On a channel, the radio scans the zone. In the VFO, it scans the band. To stop, push **Back**
on the Home screen, or hold **Up** or **Down** again.

During a scan:

- **PTT** transmits on the channel where the scan holds. If you push **PTT** during a search, the radio returns to
  the start. In the VFO, it restores both the receive and transmit frequencies.
- Push the Options key on the screen to open **Skip for now**, **Stay here** and **Go to last heard channel**.
- A side key set to **Scan skip** skips the channel until the scan stops.

Set **Settings > Display > Scan display** to **Last caller** to show the last channel and caller while the scan
continues. To return to that channel, push the key shown next to **Last heard**. Select **Go to last heard channel**.
If the screen shows **# 4 Last heard**, push **#**, then **4**.

## Scan settings

These settings are in **Settings > Talk & listen**.

| Setting | Values | Default |
|---|---|---|
| **Scan delay** | 1, 2, 3, 5, 10 or 15 s | 5 s |
| **Scan resume** | **Carrier**, **Time** or **Stop** | **Carrier** |
| **Scan hold** | 3, 5, 10, 15 or 30 s | 5 s |

Crucible uses a scan delay of 5 s. A radio with saved settings keeps its value. **Scan hold** applies only when
**Scan resume** is **Time**.
<!-- spec: docs/spec/radio-features.md -->

**Settings > Sound > Scan stop tone** plays a tone when the scan stops. It is off by default.

**Scan resume** and **Scan hold** are Crucible settings. RadioFoundry does not have them.

## Priority channel
<!-- requires: ZONE_PRIORITY -->

A zone can have one priority channel. A zone scan examines the priority channel first. It then examines it again
after each 2 other channels. When the scan holds on a different channel, the radio examines the priority channel
each 2 s.

To set the priority channel, push **OK**, then **4**. Push **#** on the zone, then push **#** on the channel. Select
**Set as priority**. In the zone, a `*` shows the priority channel. To remove it, select **Clear priority**.

## Dual watch
<!-- requires: DUAL_WATCH -->

Dual watch listens to two channels, A and B. Each channel can be in a different zone or in the VFO.

- To start or stop dual watch, push **\***, then **7**.
- To change between A and B, push **#**, then **1**.
- **#** also opens **Change A**, **Change B**, **Caller** and **Stop**.

During a call or a transmission, the channel with the call shows on most of the screen. It shows the caller, or why
the radio does not play the call. The other channel shows only its name and one line. The name line of the channel
with the call turns green, and a green line goes around that channel. The name line and the line around the channel
that transmits turn red. A radio without a color display shows the name line in inverse, and the word on the line
(**RX**, **TX** or **PTT**) gives the state.

**PTT** transmits on the selected channel. **Settings > Talk & listen > Dual watch delay** sets the time on each
channel. The default is 1 s. All Crucible radios have one receiver. Thus the radio can miss a call on the other
channel.
