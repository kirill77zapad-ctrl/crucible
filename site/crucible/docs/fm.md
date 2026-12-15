<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: FM
group: Modes
order: 10
requires: FM
summary: Analog FM, tones, DTMF, VOX and the receive bands.
---
FM operates on all channels and in the VFO. FM does not use the voice codec.

## Quick settings

Push **\*** on the Home screen. Then push a number key. Or select a setting with **Up** and **Down**, then push
**OK**. A radio without a keypad has other keys for **\*** and the number keys: see [Keys](radios.md#keys).
The keys and settings are the same on all radios.

Keys **3**, **6** and **8** change with the mode: see the page of each mode.
**VOX** is in **Settings**.

| Key | Setting |
|---|---|
| **1** | Transmit power |
| **2** | Squelch |
| **3** | Tone |
| **4** | Mode, or copy the channel to the VFO |
| **5** | TX frequency. In the VFO, set the offset or the TX frequency. On a channel, set it in the channel. |
| **6** | Monitor |
| **7** | Dual watch |
| **8** | Width, 12.5 kHz or 25 kHz |
| **9** | Brightness |
| **0** | Settings |

A change from quick settings stays until you change the channel. To keep it, hold **OK** on the Home screen. The
radio then saves the change in the channel.
<!-- spec: docs/spec/ui.md -->

## Squelch

The default squelch is in **Settings > Talk & listen > Default squelch**. The values are 0 to 9. The default value
is 5.

An FM channel can have its own squelch. Set it in the **Squelch** column of the **Channels** web page:

- **Radio Default**: the channel uses the default squelch.
- **Always open**: the squelch does not close. You hear noise when there is no signal. A scan stops on this channel
  only when there is a signal.
- **1** to **21**: a fixed level. Two levels give one level on the radio: 1 and 2 give 1, and 17 to 21 give 9.

When you change the squelch on the radio and hold **OK**, the radio keeps the change. If the channel has its own
squelch, the channel gets the change. If not, the default squelch gets the change.

## Tones
<!-- requires: SUBTONE -->

The radio sends and decodes CTCSS and DCS tones.

1. Push **\***, then **3**.
2. Push **Up** or **Down** to select the tone.
3. Push **#** to select TX and RX, TX only or RX only.
4. Push **OK** to close.

The Home screen shows the tone, for example **T100.0**. With DCS, the radio transmits for 0.3 s more after you
release **PTT**. This sends the DCS turn-off tail.
<!-- spec: docs/spec/radio-features.md -->

## Tone search
<!-- requires: TONE_SEARCH -->

The radio can find the tone of a station that you hear.

1. Select an FM channel. Stop the scan.
2. Push **OK**, then select **Tools > Tone search**.
3. Select **Search CTCSS** or **Search DCS**.
4. Wait for the station to transmit. The screen shows **Searching**. The search stops after 3 minutes.
5. When the screen shows **Tone found**, select **Use for RX**. The radio uses this receive tone.
6. To keep the tone, select **Save to channel**.

The speaker is silent during the search. **PTT** and **BACK** stop the search. The radio can find a tone that is
near the correct tone. Listen to the station before you save the tone.
<!-- spec: docs/spec/radio-features.md -->

## Tone burst and roger beep
<!-- requires: FM_TX_TONES -->

The radio can send a 1750 Hz tone burst. Some repeaters must have this tone before they open.

- Set a side key to **Tone burst** in **Settings > Keys**. Push the key for a burst of 1 s. Hold the key for a
  longer burst.
- Set **Tone burst** to on in the channel editor. Each transmission on that channel then starts with 1 s of 1750 Hz.
  This applies to FM channels, not to the VFO.

The roger beep plays at the end of each transmission. It is off by default. To get it, open **Settings > Signaling
tones**. Set **FM end tone** to **On air**.

## DTMF
<!-- requires: DTMF -->

Hold **PTT** on an FM channel. Then push **0** to **9**, **\*** or **#**. The radio sends the DTMF tone of the key
for as long as you push the key. The microphone is silent while a tone plays.

While you hold **PTT**, these keys send only tones. They do not open quick settings or a menu. On a keypad, the
green key, the up key, the down key and the red key send the tones A, B, C and D. The keys **A** to **D** of a hand
microphone send the same tones. When the keys are locked, the keys send no tones. On a radio
without a keypad, use the keys of the hand microphone: see [Keys](radios.md#keys).

The radio does not keep DTMF codes, and it does not decode DTMF.

## MDC-1200 ID
<!-- requires: MDC1200 -->

The radio can send an MDC-1200 ID on FM. An MDC-1200 ID is a short data burst. A dispatch radio or a scanner shows
it as the caller.

To set the ID of an FM channel, open the channel editor:

| Row | Values |
|---|---|
| ID type | **Off** or **MDC-1200** |
| Send ID | **Off**, **At start**, **At end** or **Start and end** |
| Own ID | 4 hex digits, 0001 to FFFF |
| Decode IDs | **On** or **Off** |

With **At start**, the radio sends the ID when you push **PTT**. Then the microphone opens. With **At end**, the
radio sends the ID after you release **PTT**. The [**Codeplug** page](../channels/index.html) has the same rows.

**Settings > Talk & listen > MDC-1200** sets the ID for the FM VFO and for FM channels that have no ID. **Own ID**
**None** sends no ID. The default is **Off**.

**MDC roger** sends the ID when you release **PTT**, in place of the roger beep. You hear a short chirp at the end
of the transmission. The radio sends the ID of the channel. If the channel has no ID, the radio sends **Own ID**. When there is no
ID, the radio plays the roger beep. The default is **Off**.

The radio does not send an ID during a scan.
<!-- spec: docs/spec/radio-features.md -->

### Received IDs
<!-- requires: MDC1200_RX -->

When **Decode IDs** is on, the Home screen shows the ID of the radio that you hear, for example **ID 0644**. After
the call, Home shows **Last ID 0644**. The radio does not decode IDs during a scan or in dual watch. Some radios
only send IDs: see [Features](features.md).

## VOX
<!-- requires: VOX -->

VOX starts a transmission when you speak. Push **\***, then **6**, to set VOX to on or off. VOX operates on FM
channels only. The radio stops the transmission 1.5 s after you stop. Audio that the radio receives does not start
VOX. VOX is off by default.

## Signaling tones
<!-- requires: SIG_TONES -->

**Settings > Signaling tones** sets the tones at the start of a call, at the end of a call and at idle. One setting
is for all digital modes: DMR, P25, NXDN, YSF and M17. One setting is for FM.

| Row | Values |
|---|---|
| Digital output | **Default**, **Off** or **Speaker** |
| FM output | **Default**, **Off**, **Speaker**, **On air** or **Speaker + air** |
| Steps | Up to 10 tones. Each tone has a frequency of 0 to 3400 Hz and a length of 0 to 900 ms. |

Digital tones play only on your speaker. The radio does not transmit them. If a channel file sets a digital tone to
**On air**, the radio plays it on the speaker.

A chain with no tones plays the standard sound, and the steps screen shows its tones. Change one tone and push
**OK**. The radio keeps the other tones of the standard sound. The [**Codeplug** page](../channels/index.html)
shows the same standard sound: push **Play** to hear it, or **Customize** to change it.

The full chain of tones is 900 ms or less. A frequency of 0 Hz gives a pause. An FM end tone on air is part of the
transmit time limit.

## Receive past the bands
<!-- requires: RX_EXT -->

**Settings > Advanced > RX past bands** lets the radio receive FM on frequencies past its rated bands. The default
is **Off**. The radio does not transmit on these frequencies. The sensitivity there can be low.

## Air band
<!-- requires: AM_RX -->

A channel or the VFO with a receive frequency from 108 MHz to 137 MHz receives in AM. There is no setting. The radio
does not transmit on the air band. In the VFO, **Settings > Talk & listen > VFO step** has a step of 8.33 kHz.
<!-- spec: docs/spec/airband-and-broadcast.md -->

## Broadcast FM
<!-- requires: BCAST_FM -->

A channel or the VFO from 65 MHz to 108 MHz plays broadcast FM through a second receiver. The Home screen shows
**Broadcast FM**. The radio does not transmit on these frequencies. **Settings > Talk & listen > FM broadcast step**
sets the step to 200 kHz or 100 kHz.
