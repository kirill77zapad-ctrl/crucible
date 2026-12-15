<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: DMR
group: Modes
order: 20
requires: DMR
summary: DMR Tier II voice, privacy, messages, location and roaming.
---
DMR voice uses the AMBE voice codec of the radio. The Crucible images do not contain this codec. The update keeps the
codec that is in the radio. Without the codec, DMR text messages, call alert and radio check operate, but voice does
not.
<!-- spec: docs/spec/dmr-voice.md -->

A DMR channel has a color code, a timeslot, a TX contact and an RX group list. A DMR channel must have a TX contact,
except a channel for receive only.

## Timeslot

A DMR channel uses its own timeslot. A contact can also have a timeslot. When the TX contact of a channel has a
timeslot, the radio uses the timeslot of the contact.

The channel editor shows the two values in the **Timeslot** row, for example **2 (contact: 1)**. When you save a
channel and its contact sets a different timeslot, the radio shows **Saved, but the contact sets timeslot 1**.

You can use two channels on one repeater, one on timeslot 1 and one on timeslot 2, with the same talkgroup. Do one of
these steps:

- On the [**Codeplug** page](../channels/index.html), set **Timeslot Override** of the contact to **None**. Each
  channel then uses its own timeslot. This change applies to all channels with this contact.
- Make a second contact with the same talkgroup and the timeslot **Channel's**, for example in **Contacts > New
  contact**. Then select this contact in the **TX contact** row of the channel on the other timeslot. The other channels
  keep their contact.

When you save a talkgroup as the talkgroup of a channel, the radio selects a contact without a timeslot first.

## Talkgroups

To talk to a different talkgroup for a short time, set a side key to **Next talkgroup** or **Prev talkgroup** in
**Settings > Keys**. You can also set the knob to **Talkgroup**. Each push or each click goes to the next talkgroup:
first the talkgroup of the channel, then the talkgroups of the RX group list. The radio shows **Talking to** and the
talkgroup. When you return to the talkgroup of the channel, the radio shows **Default**.

When you select a talkgroup for a short time, the arrow on the Home screen has a dark background. To return to the
talkgroup of the channel, push **Back** on the Home screen or change the channel.

When the radio shows a group call that **PTT** does not answer, the talkgroup line of the call has a dark background.
This does not occur for an all call or a private call. Above the signal meter, the radio shows what to do:

| Text | Use |
|---|---|
| **Call back: this TG** | Push the **Call back** key to talk to this talkgroup. |
| **PTT replies** | After the call, **PTT** sends to this talkgroup for a short time, or until a scan goes to the next channel. |
| **PTT:** and a talkgroup | **PTT** sends to the talkgroup that the radio shows. |
| **MON: digital monitor** | The radio does not play the call. To hear it, set the digital monitor to on. |

On a small display, the radio shows this text only when there is space above the signal meter.

The **Call back** key selects the talkgroup of the last call, or the caller of a private call. Push the key again to
return to the talkgroup of the channel.

You cannot change the talk target when you transmit.

## Digital monitor

The digital monitor plays all calls on the channel. Push **Monitor** one time, or push **\*** and then **6**. The
Home screen shows **DMon**. The monitor stops when you change the channel or push **Back** on the Home screen.

To use the digital monitor only for a short time, hold a side key set to **Monitor (hold)**. Refer to
[Settings](settings.md#keys).

## Basic privacy
<!-- requires: DMR_PRIVACY -->

1. Open **Settings > Privacy**.
2. Set **Key type** to 8-bit or 16-bit.
3. Write the key in **Key**.
4. Set **Privacy** to **On**.

The Home screen shows **Priv**. Privacy stays on until you set it to **Off**. After a firmware update, privacy is off.
The key does not change. The channel file does not keep the privacy key. With a 16-bit key, the radio sends
no data.

A privacy change that you make when you transmit starts at your next transmission.

## AES-256
<!-- requires: DMR_AES -->

Prepare AES on the [**Codeplug** page](../channels/index.html):

1. In **Systems**, add a **DMR AES-256** system.
2. Add a traffic key with a key ID from 0 to 255. Click **Generate** to make a key.
3. On the channel, select **DMR AES-256**, the system and the key ID.
4. Write the channels to the radio.

On the radio, push **OK** on the **AES key** row of the DMR channel editor to change the key. **None** removes AES.
Without a key, the radio refuses **PTT**. AES channels do not send text or position.

If the radio lost its AES counter, it opens **Settings > Advanced > AES recovery**. Select **Keep AES counter**,
**Use new AES keys** or **Cancel**.

## Caller details
<!-- requires: CALLER_DETAILS DMR_TALKER_ALIAS -->

The Home screen shows the callsign and the name of the caller from the DMR ID database. It also shows the DMR ID. A
small display shows the DMR ID only when there is space.
The radio shows the talker alias that it receives. To stop this, set **Settings > Talk & listen > Show talker
alias** to **Off**. The radio sends your callsign as talker alias when the channel asks for it.

## Position in calls
<!-- requires: DMR_GPS -->

When a caller sends a position, the radio shows the distance and the direction, for example **12.3 km NE**. To send
your position, set **Settings > Location > Send in DMR calls** to on. It is off by default.

## Text messages
<!-- requires: DMR_SMS DMR_TMS -->

- To read messages, push **OK**, then **2**.
- To send a message, push **#**, then **3**. Select a preset or **Write...**. A message has up to 143 characters.
- **Settings > Connections > Message format** sets the format: **Automatic**, **ETSI**, **ETSI short** or **TMS**.

The radio keeps messages in its memory until you set the radio to off.

## Call alert and radio check
<!-- requires: DMR_SIGNALING -->

Push **#** on a contact or a call. Then push **5** for a call alert or **4** for a radio check. The radio tries up to
3 times. **Settings > Connections** has **Answer call alerts** and **Answer radio checks**.

## Registration and location
<!-- requires: DMR_ARS DMR_LRRP -->

**Settings > Connections > Data services > ARS server** sets the ID of the registration server. The value 0 sets
registration to off. The radio answers location requests when **Settings > Location > Answer GPS requests** is on.
Without a GPS fix, it answers **no fix**.
<!-- spec: docs/spec/dmr-data.md -->

## Roaming
<!-- requires: DMR_ROAMING -->

Roaming moves the radio to the repeater with the best signal.

1. Put the channels of the repeater sites in one zone, with the same contact.
2. Open **Tools > Roaming**.
3. Select **Roam in this zone**.

The radio uses the first 32 eligible sites in zone order. If any channel in the zone has the **Roaming** flag, only channels with the flag qualify.
To use more than 16 sites, use a zone in the 80-channel format.

**Tools > Roaming** also has **Roam now**, **Lock to this site** and **Site survey**.
<!-- spec: docs/spec/dmr-roaming.md -->
