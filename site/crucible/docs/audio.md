<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Audio
group: Operate
order: 30
requires: RX_AGC
summary: Digital AGC, the microphone, beeps, the volume bar, the signal meter and the RSSI graph.
---
## Digital AGC

Digital AGC sets the level of digital voice. It applies to DMR, P25, NXDN, YSF and M17. It does not apply to FM.
**Settings > Talk & listen** has two switches. Both are on by default.
<!-- spec: docs/crucible/adr/003-digital-agc.md -->

| Switch | What it does |
|---|---|
| **Digital AGC RX** | Sets the received voice to one level for all callers. |
| **Digital AGC TX** | Sets your transmitted voice to the level of the mode. |

While a switch is on, the rows for each mode show the level in use. To set a level yourself, set the switch to off.
The radio keeps the levels of ten recent callers until you set it to off.
<!-- spec: docs/spec/rx-agc.md -->

**Settings > Display > RX audio levels** shows the input and output levels of the receive AGC.

### After an update
<!-- requires: AUDIO_AGC_ON_UPDATE -->

The first start after a firmware update sets **Mic AGC**, **Digital AGC RX** and **Digital AGC TX** to on. These
levels operate best on all the radios. You can set each switch to off. The next update sets them to on again.
<!-- spec: docs/crucible/adr/003-digital-agc.md -->

## Microphone and transmit level
<!-- requires: TX_MIC_LIMITER TX_DC_BLOCK -->

| Mode | Level with Digital AGC TX on |
|---|---|
| DMR, NXDN, YSF, P25 | -30 dBFS. |
| M17 | -30 dBFS. |

With **Digital AGC TX** off, set each level yourself. The rows are **DMR TX level**, **NXDN TX level**, **YSF TX
level**, **P25 TX level** and **M17 TX level**. Each row is off or -40 to -10 dBFS, in 1 dB steps.

Push **OK** to open a row. Push **Up** or **Down** to change the level. The radio uses the new level at once, also if
you push PTT before you close the row. M17 applies the change when the next transmission starts. Push **OK** to close
the row. Push **Back** to return to the old level.

- **Mic input** sets the analog input for FM and digital voice, from -3 to +12. The default 0 is four hardware
  steps below the original factory level. Updates keep the gain you saved. Set it in **Mic test**.
- **Mic gain** sets the gain, from 0 to 10. The default is 5. Each step requests 2 dB. FM uses this setting even
  while **Mic AGC** is on for DMR.
- A limiter stops peaks in digital voice.

The radio removes the DC part of the microphone signal before the digital gain. This applies to all digital modes.

### Adaptive digital transmit level
<!-- requires: TX_AGC2 -->

The adaptive level is available where the [feature matrix](features.md) marks `TX_AGC2` on.
It operates during a digital voice transmission when that mode has a nonzero transmit level. This covers DMR,
NXDN, YSF V/D and VW, P25 and M17 on builds that include those modes.
YSF V/D uses the **YSF TX level** row. YSF VW uses the **P25 TX level** row.

Set **Digital AGC TX** to on to use the mode level.
You can also set **Digital AGC TX** to off and select a nonzero transmit level for a mode.

The controller adjusts the microphone gain for speech and limits brief peaks.
Its HF hold does not raise the gain for a sharp S sound.
The DMR path received positive audio feedback, but no one confirmed the build identifier. The expanded modes have
simulation evidence only.
Tests on radios are still necessary.
<!-- spec: docs/spec/radio-features.md#36-mic-gain -->
<!-- unsure: does the adaptive level keep soft words and words after a click at a suitable level in each digital mode on each enabled radio? -->

To bypass the adaptive level, set **Digital AGC TX** to off and the mode's TX level to off.
The radio then uses **Mic gain** and the peak limiter.
Setting **Digital AGC TX** to off alone can leave a nonzero TX level active for that mode.
M17 applies a changed level when the next transmission starts.

### Sharp S control
<!-- requires: TX_DEESS -->

The sharp S control is available where the [feature matrix](features.md) marks `TX_DEESS` on.
It operates after the adaptive digital level when that mode has a nonzero target.
It reduces the high tones of a dominant S or SH sound in the host model.
It has no separate setting.
<!-- spec: docs/spec/radio-features.md#36-mic-gain -->
<!-- unsure: does the sharp S control improve the sound in each digital mode on each enabled radio without making other speech unclear? -->

To bypass this control, set **Digital AGC TX** to off and the mode's TX level to off.
A nonzero TX level can keep both controls active when **Digital AGC TX** is off.

### Mic test
<!-- requires: MIC_TEST -->

**Settings > Talk & listen > Mic test** measures the microphone level for digital voice. The radio does not
transmit. Speak into the microphone at your usual distance. The screen shows a bar, the speech level and one word:

| Word | Cause |
|---|---|
| **Talk now** | The radio did not hear speech in the last 2 s. |
| **Too quiet** | The speech is below -45 dBFS. |
| **Good** | The speech is -45 to -20 dBFS. |
| **Too loud** | The speech is above -20 dBFS. |
| **Clipping** | A peak touched the limit in the last 2 s. |

1. Select a digital channel and open **Mic test**.
2. Speak at your usual distance. If the screen shows **Too quiet**, push **Up** one step. If it shows **Too loud**
   or **Clipping**, push **Down** one step.
3. Speak again and check the result. Push **Back** when you finish. The radio saves the input step and starts to
   receive again.

The mark on the bar is -30 dBFS. If the screen shows **Mic gain**, use the same keys while **Mic AGC** is off.
The meter measures digital voice. On an FM channel the screen says **FM isn't measured**.
<!-- spec: docs/spec/radio-features.md -->

## Beeps
<!-- requires: BEEP -->

**Settings > Sound** sets the key tones, the tone volume and each alert tone. The tone volume is 0 to 10. The default
is 5.

The talk permit tone tells you to speak. It plays in DMR, P25, NXDN, YSF and M17 when your voice starts to go on
air. The radio does not transmit the tone. Some radios play one short beep immediately before they transmit. The call end
tone plays when a digital call that you hear stops. A call that the radio only shows gives no call end tone.

- **Settings > Sound > Talk permit tone** turns the talk permit tone on or off.
- **Settings > Sound > Call end tone** turns the call end tone on or off.
- On a DMR channel, set **Talk permit beeps** to off in the channel editor to stop both tones on that channel.

## Voice prompts
<!-- requires: VOICE_PROMPTS -->

The radio can speak the channel, the mode and the menu rows. It speaks only when it has a voice pack. A firmware
update does not include a pack. Without a pack, the radio is silent and shows no error.

1. Connect the radio to your computer with the USB cable.
2. Open the [Voice prompts page](../tools/voice/index.html) and select a pack.
3. Push **Load**. The radio continues to operate while the page writes the pack.

When the radio gets a pack and **Voice prompts** is off, the radio sets it to 1.
<!-- spec: docs/spec/voice-prompts.md -->

| Setting | What it does |
|---|---|
| **Settings > Sound > Voice prompts** | Off, 1, 2 or 3. At 1 the radio speaks the channel number, the mode and the menu rows. At 2 it also speaks the zone, the channel name, the frequency and the scan stop. At 3 it also speaks the caller. |
| **Settings > Sound > Callsigns** | **Letters** speaks each letter. **Phonetic** speaks the NATO word for each letter. |

**Say again** and **Say status** are key functions. Set them to a key in the key settings. They speak at all levels,
also when **Voice prompts** is off. Without a pack, they give one error beep. **About** shows the language and the
version of the pack.

## Volume bar
<!-- requires: VOLUME_BAR -->

When you turn the volume knob, the screen shows a volume bar for 3 s. Only {{boards/dm1701}} and {{boards/mduv380}}
show the bar. On {{boards/dm32}} and {{boards/md9600}}, the knob controls the amplifier directly. The firmware does
not read it. {{boards/db25d}} has no volume knob: use **Settings > Sound > Volume**.

The volume has 32 steps. Step 0 is mute. On a radio with no volume knob, the default is step 16. When you install
this firmware over an older Crucible build, the radio keeps your volume: step 8 of 16 becomes step 16 of 32. On
{{boards/dm32}} and {{boards/md9600}}, the volume steps do not change the sound, because the knob controls the
amplifier.

## Signal meter
<!-- requires: SIGNAL_METER -->

The Home screen shows an S meter and the signal in dBm while the radio receives. S9 is -93 dBm. **Settings >
Advanced > RSSI correction** corrects the value for VHF and UHF, from -20 dB to +20 dB. The correction changes only
the display.

## RSSI graph
<!-- requires: RSSI_GRAPH -->

The RSSI graph shows the signal in dBm over time. Use it to find the best position for an antenna.

1. Push **OK**, then select **Tools > RSSI graph**.
2. Push **Up** or **Down** to change the time on the screen: 2, 5, 10, 20 or 30 seconds.
3. Push **OK** to change the scale. **Fixed** shows -150 dBm to -30 dBm. **Auto** fits the scale to the signal.
4. Push **BACK** to close the graph.

The graph uses the RSSI correction of the signal meter. The graph has a gap when the radio transmits, scans or
has no value. The value shows `--` during a gap. A frequency change clears the graph.
