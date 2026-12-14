<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: First steps
group: Start
order: 5
requires: none
summary: Five steps from a new radio to your first channels: check the radio, make a backup, install or update, write channels, find the features.
---
Do these five steps in this sequence. Each step links to the page that tells you more.

You must have a computer with Google Chrome or Microsoft Edge, and the programming cable of the radio. A phone cannot
install or update the radio. On a phone, you can [try Crucible](../try/index.html) in a simulation.

## 1. Check your radio

Find your radio in the [radio list](../index.html#radios) on the front page. A radio with the **Experimental** mark
has a note that tells you what does not operate yet. Read the note before you continue.

The [Radios](radios.md) page shows the steps for update mode and the features that each radio does not have.

## 2. Make a backup

Keep a copy of your channels before you change the firmware.

- **Radio with the manufacturer's firmware:** save your channels in a file with the CPS of the manufacturer. The
  installer asks for this in its **Save your channels** step. The installer also makes a backup file. On some radios
  it makes the backup before the install, and on other radios immediately after the install. Keep the file.
- **Radio with RadioFoundry or Crucible:** click **Make a backup** on the front page. Keep the .zip file.

Refer to [Backup and restore](update.md#backup-and-restore).

## 3. Install or update

The firmware that is on the radio now tells you which door to use:

| The radio has | Click |
|---|---|
| The manufacturer's firmware | **Install** |
| RadioFoundry or Crucible | **Update** |

The site shows its terms one time on each computer. Then the steps for your radio start. Refer to
[Install Crucible](update.md#install-crucible) and [Update Crucible](update.md#update-crucible).

## 4. Write your first channels

1. Connect the radio with the programming cable. Set the radio to USB serial mode, not network mode.
2. Open the [**Codeplug** page](../channels/index.html).
3. Click **Read from Radio** and select the port.
4. Add or change channels, zones and contacts.
5. Click **Write to Radio**.
6. Select the data to write, then click **Write to Radio** again.

Refer to [Channels, zones and contacts](channels.md#the-codeplug-page).

## 5. Find the features

The [Features](features.md) page shows each feature and the radios that have it. Each mode has its own page, for
example [DMR](dmr.md) and [FM](fm.md). If you have a problem, refer to [Problems](problems.md) or
[Support](support.md).
