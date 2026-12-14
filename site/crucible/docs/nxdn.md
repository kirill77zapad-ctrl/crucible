<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: NXDN
group: Modes
order: 40
requires: NXDN
summary: NXDN conventional voice at 4800 and 9600 bit/s.
---
Crucible receives and transmits NXDN voice on conventional channels, at 4800 or 9600 bit/s. NXDN uses the AMBE voice
codec of the radio. Without the codec, the radio refuses **PTT** and shows **No codec**. NXDN has no data and no
DES or AES.
<!-- spec: docs/spec/nxdn.md -->

## Make an NXDN channel

On the [**Codeplug** page](../channels/index.html), set these fields:

| Field | What it does |
|---|---|
| **Rate** | 4800 or 9600 bit/s. The default is 4800. |
| **RX RAN** | The RAN that opens the squelch. 0 opens it for all RANs. |
| **TX RAN** | The RAN that the radio sends. |
| **Squelch** | **RAN** or **Selective**. |

The **Radio** tab has **NXDN unit ID**. When it is empty, the radio uses its DMR ID. When there is no DMR ID, it
uses 1.

On the radio, a channel has the rows **RAN**, **Rate**, **Group / unit** and **Own ID**.

**Group / unit** is the TX contact. It shows the number that the channel calls, for example "TG 3100 USA" or "ID
1234 Joe". It shows "All" for an all call. It shows "RAN only" when the channel has no contact and no RX group list.

An NXDN ID is 1 to 65519. The radio does not let you pick a contact with an ID above 65519, because the radio would
call group 1. A DMR unit ID is too long for NXDN.

## The NXDN radio default

**Settings > Talk & listen > NXDN** sets the values for NXDN in the VFO: **Rate**, **RX RAN**, **TX RAN** and
**Talkgroup**. A new radio uses 4800 bit/s, all RANs in, RAN 1 out and talk group 1.

In the VFO, quick settings have these NXDN keys:

| Key | Setting |
|---|---|
| **3** | Rate, 4800 bit/s or 9600 bit/s |
| **6** | Digital monitor |
| **8** | Talk group. Select a contact, a recent call or a number. Hold **OK** to keep a group. |

On a saved NXDN channel, keys **3** and **8** show the values of the channel. Change them in the channel.
<!-- spec: docs/crucible/adr/004-nxdn-radio-default.md -->

The radio sends 200 ms of lead-in before each transmission. The digital monitor plays all RANs.
<!-- spec: docs/crucible/adr/007-nxdn-conventional.md -->

## Callsigns of NXDN callers
<!-- requires: NXDN_ID_LOOKUP -->

The radio can show the callsign of an NXDN caller in place of the unit ID. The radio must have Crucible `v0.15.0` or
a later release. On the **Codeplug** page, open **DMR ID Database**.

1. Connect the radio to the page.
2. Download `nxdn.csv` from RadioID.
3. In **NXDN caller ID**, click **Choose nxdn.csv** and select the file.
4. Read the result. It shows the rows that the page did not use and the space that is necessary for the callsigns.
5. Click **Add NXDN Callsigns**, then write to the radio.

The page reads the file on your computer. It does not send the file to a different site.

The page asks the connected radio which release it has. If the radio has an earlier release, or firmware that is not
a Crucible release, the page does not show **Choose nxdn.csv**. It tells you which release to install. If you
disconnect the radio after you select the file, select the file again.

A channel file that has NXDN callsigns opens and saves without a radio. When you write it to a radio with an earlier
release, the page tells you first. Then it writes the channel file and the DMR ID database without the NXDN callsigns.

The callsigns go after the DMR ID database. When they do not fit, the page does not add them. The page does not
make the DMR ID database smaller for them.

When you change only the NXDN callsigns, the write does not change the DMR ID database on the radio. If the write
stops before it is complete, the DMR ID database stays the same, and you can write again. Before the write, the page
reads the start of the DMR ID database on the radio. If it is different from the DMR ID database on the page, the page
does not write. Read the radio again, then add the callsigns.

A private contact with the same ID has priority. An NXDN unit ID and a DMR ID with the same number are two different
stations. Thus the radio does not use the DMR ID database for NXDN callers. When the radio does not find the ID, it
shows the number.
<!-- spec: docs/spec/nxdn-iddb.md -->
<!-- unsure: Confirmed on a radio? Host and simulator tests only so far. -->

## Scrambler
<!-- requires: NXDN_SCRAMBLER -->

1. On the **Codeplug** page, open **Systems** and add an **NXDN Conventional** system.
2. In **Traffic keys**, add a key with a **Key ID** and a **Scrambler seed**.
3. On the channel, select the **System** and the **Transmit key**.

The Home screen shows **ENC** while it plays scrambled audio. Without the key, the radio shows **Encrypted: not
played**.

## Limits

Some radios receive or transmit only one rate. The radio then shows **This mode: receive only**. Calls with radios
of other makes are untested, except the scrambler.
