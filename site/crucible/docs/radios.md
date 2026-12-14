<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Radios
group: Start
order: 40
requires: none
summary: The radios that Crucible operates on, how to put each in update mode and what each radio does not have.
---
Crucible operates on {{radios}}. This page comes from the build settings and the data of each radio.

Use update mode only when the Crucible site tells you to.

Each radio shows the features that not all Crucible radios have. The [Features](features.md) page shows all
features.

## Compatibility and tests

[Radio compatibility](../compatibility/index.html) compares the radios in one table. It shows each version of a radio,
the releases for it, the recovery steps and the tests that people did on it. A test shows the date, the firmware and
the features that it checked.


{{radio-table}}

## Keys

These pages name the keys of a radio with a keypad: **\***, **#** and **0** to **9**. Two radios have no keypad on
the front panel. On these radios, use these keys:
<!-- unsure: {{boards/db25d}}: Is the key labeled P1 on the radio, and where is it? (Dave, radio QA) -->

| Key on these pages | {{boards/md9600}} | {{boards/db25d}} |
|---|---|---|
| **\*** | **P1**, or **\*** on the hand microphone | **P1**, or **P6** on the hand microphone |
| **#** | **P2**, or **#** on the hand microphone | **P2**, or **P7** on the hand microphone |
| **0** to **9** | The hand microphone | The hand microphone |
| DTMF **A** to **D** | **A** to **D** on the hand microphone | **P4** to **P7** on the hand microphone |

On {{boards/md9600}}, you can change what **P1** to **P4** and the orange key do. On {{boards/db25d}}, you can change
what **P1**, **P2**, **P3**, **TONE**, **VOL** and the **P4** to **P7** keys of the hand microphone do. Go to
Settings > Keys. Each key has one row for a push and one row for a hold. **Default** keeps the usual function. The
radio keeps your choice after you turn it off.

A change to **P1** or **P2** applies only on the Home screen. In menus, **P1** is always **\*** and **P2** is
always **#**. When the keys are locked, hold **P1** to unlock them. On {{boards/db25d}}, **P6** and **P7** of the hand
microphone are the same: in menus, **P6** is always **P1** and **P7** is always **P2**.

If you change the push of **P1**, hold **OK** on the Home screen to open Quick. On {{boards/db25d}}, change the push of
**P6** too. If you change the push of **P2** and keep **Default** for its hold, hold **P2** on the Home screen to open
the actions of **#**. On {{boards/db25d}}, change the push of **P7** too. If you change the push and the hold of
**P2**, **#** has no function on the Home screen.

On {{boards/db25d}}, you can select which speaker gives the sound. Go to Settings > Sound > Speaker. Select
**Radio**, **Mic speaker** or **Both**. **Both** is the default. Each firmware update sets **Both** again.

On one radio, **Mic speaker** and **Both** make the display darker. If this occurs, select **Radio** again.

On {{boards/db25d}}, you can set the FM receive level. Go to Settings > Sound > FM receive level. Select a level from
**0 dB** to **+12 dB**. **0 dB** is the default. A higher level makes FM louder. Use it to make FM as loud as DMR.

On {{boards/db25d}}, the **\*** and **#** keys of the hand microphone move down and up. Without the hand
microphone, select an item with the knob, then push **OK**.
