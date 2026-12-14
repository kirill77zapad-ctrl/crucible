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
a later release. On the **Codeplug** page, open **Caller ID**. The tab has two parts: **DMR caller ID** and **NXDN
caller ID**.

1. Connect the radio to the page.
2. Download `nxdn.csv` from RadioID.
3. In **NXDN caller ID**, click **Choose nxdn.csv** and select the file.
4. Read the result. It shows the rows that the page did not use and the space for the callsigns. It also shows the
   unit IDs that do not fit.
5. Click **Add NXDN Callsigns**, then write to the radio.

A DMR ID database is not necessary. On a radio without one, the callsigns start in the first free page of the area.

The page reads the file on your computer. It does not send the file to a different site.

The page asks the connected radio which release it has. If the radio has an earlier release, or firmware that is not
a Crucible release, the page does not show **Choose nxdn.csv**. It tells you which release to install. If you
disconnect the radio after you select the file, select the file again.

A channel file that has NXDN callsigns opens and saves without a radio. When you write it to a radio with an earlier
release, the page tells you first. Then it writes the channel file and the DMR ID database without the NXDN callsigns.

### Space for the callsigns

The DMR ID database and the NXDN callsigns use the same area of the radio. The DMR ID database has priority. The page
does not make the DMR ID database smaller for the NXDN callsigns. The callsigns go after the DMR ID database, in the
space that is free.

When not all callsigns fit, the page tells you before it changes the channel file. This occurs when you add a file,
when you make the DMR ID database larger, and when you write to a radio with less space. The page shows how many
callsigns fit and which unit IDs do not fit. Then select one of these:

| Button | Result |
|---|---|
| **Keep _n_ Callsigns** | The radio gets the callsigns with the lowest unit IDs that fit. |
| **DMR Caller ID Only** | The radio gets no NXDN callsigns. |
| **Cancel** | Nothing changes. |

The page keeps the full list of callsigns in the browser with the channel file. When more space is available, for
example after you remove the DMR ID database, click **Place More Callsigns**.

**Important:** A saved channel file has only the callsigns that the radio gets. The full list stays only in the
browser. Before you open a different channel file, click **Export NXDN List** to save the full list as a file.

### Writes

When you change only the NXDN callsigns, the write does not change the DMR ID database on the radio. This is also
true when the channel file has no DMR ID database. It is also true when you did not read the DMR ID database.

Before the write, the page reads the start of the DMR ID database on the radio. It puts the callsigns after that DMR
ID database. If the radio has a different DMR ID database from the one that the page read before, the page does not
write. Read the radio again, then add the callsigns.

Before each write that can change the caller ID data, the page reads the NXDN callsigns on the radio. If the write
removes callsigns from the radio, the page shows their unit IDs before the write.

If you do not add or remove NXDN callsigns, the write keeps the callsigns that are on the radio. This is also true
when you write a new DMR ID database, and when the channel file has no NXDN callsigns.

If the page cannot read the NXDN callsigns on the radio, it does not write the DMR ID database. To replace those
callsigns, add or remove NXDN callsigns on the page.

If the radio changes while the page shows a question, the page does not write. Read the radio again, then write. If
the write stops before it is complete, the DMR ID database stays the same, and you can write again.

A long read of the radio asks first if it must read the DMR ID database. If you click **Skip**, the DMR ID database
stays on the radio. The page always reads the NXDN callsigns.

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
