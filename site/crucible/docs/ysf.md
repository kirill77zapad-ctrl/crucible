<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: YSF
group: Modes
order: 50
requires: YSF
summary: YSF (C4FM) voice in DN, VW and V/D mode 1. YSF is not complete.
---
Crucible receives and transmits YSF voice. YSF is not complete: this page tells you what does not operate.
<!-- spec: docs/spec/ysf.md -->

DN voice uses the AMBE voice codec of the radio. Without the codec, the radio refuses **PTT** and shows **No codec**.

## What operates

- DN voice, receive and transmit.
- The DG-ID squelch, your callsign and the radio ID.
- Rooms.
- Scan and dual watch with all modes.

DN has tests on air on {{boards/dm32}}. The other radios have host tests only.

## What does not operate

- Group Monitor.
- News and pictures.
- Data other than the room commands.

The FM squelch and CTCSS do not control YSF.

## Make a YSF channel

On the [**Codeplug** page](../channels/index.html), set these fields:

| Field | What it does |
|---|---|
| **TX DG-ID** | The DG-ID that the radio sends. |
| **RX DG-ID** | The DG-ID that opens the squelch. 0 opens it for all. A call with DG-ID 0 or 127 opens it for all values. |
| **Voice mode** | **DN**, **VW** or **V/D 1**. The default is DN. |
| **Deviation** | **Wide** or **Narrow**. The default is Wide. |

The radio must have a YSF callsign. Set it in **Settings > My radio > YSF callsign**. Without a callsign, the radio
refuses **PTT**. When the field is empty on the **Codeplug** page, the radio uses the first word of the radio name.

## On the radio

- Quick setting **3** opens the rooms. Quick setting **8** sets the DG-ID.
- Set a key to **DG-ID up** or **DG-ID down** in **Settings > Keys**. Each push changes the DG-ID by 1. After 99, the
  DG-ID goes to 0. Before 0, it goes to 99. On a channel that is not YSF, the DG-ID does not change.
- **Tools > Rooms**, or **#** on the Home screen, opens the rooms.
- In the VFO, **Settings > Talk & listen > YSF** sets the values.

## Positions
<!-- requires: YSF_POSITION -->

When a caller sends a position in DN or V/D mode 1, the radio shows the distance and the direction. Without your own
position, the radio shows the latitude and the longitude of the caller. To set your position, see
[Set your position](aprs.md#set-your-position).

To send your position, set **Settings > Location > Send in YSF calls** to on. The radio then sends it in DN and V/D
mode 1 calls. A gateway can send your position to APRS, where all persons can see it. The setting is off by default,
and each firmware update sets it to off.
<!-- spec: docs/spec/ysf.md#45-positions -->

## VW and V/D mode 1
<!-- requires: YSF_VW -->

VW uses an IMBE voice codec that is in the firmware. V/D mode 1 uses the AMBE codec of the radio. Quick setting
**6** changes between DN and VW for the current call.

VW and V/D mode 1 are untested on air. The radio loses the first 100 ms of a VW call. VW transmits at the
**P25 TX level**.
<!-- spec: docs/crucible/adr/005-ysf-vw-vd1.md -->
