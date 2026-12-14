<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Install and update
group: Start
order: 10
requires: none
summary: Install Crucible on a radio with the manufacturer's firmware, or update a radio to a new version.
---
The Crucible site has two doors on its front page:

- **Install** puts Crucible on a radio that has the manufacturer's firmware.
- **Update** puts a new Crucible version on a radio that has RadioFoundry or Crucible.

You can also install RadioFoundry first and then update to Crucible.
<!-- spec: docs/crucible/adr/001-installer-two-paths.md -->

## Before you start

You must have these items:

- A computer with Windows, macOS or Linux. A phone or a tablet cannot do the install or the update.
- Google Chrome or Microsoft Edge. Safari and Firefox cannot connect to the radio.
- The programming cable of the radio.
- A radio with a charged battery, or with a power supply.

The site shows its terms one time on each computer. Read them and accept them before you start.

## Install Crucible

The installer goes one step at a time. Each step shows **Step** and its number. The steps are different for each
radio.

1. Open the [Crucible site](../index.html) and click **Install**.
2. In **Radio**, select your radio.
3. In **Version**, select a version. Read the caution for your radio, if the step shows one.
4. In **Things you need**, get each item. One item is the firmware file of the manufacturer.
5. In **If a problem occurs**, read the problems and their repairs. Learn the steps for update mode.
6. In **Save your channels**, save your channels with the CPS of the manufacturer.
7. Do the steps on the radio that the installer shows.
8. In **Install**, wait for the message that the install is complete. Do not disconnect the cable.
9. In **Check**, make sure that the radio starts with Crucible.

Most CPS programs operate only on Windows. Without a channel file, you cannot restore your channels.

### The voice codec

The Crucible images do not contain the AMBE voice codec. The installer gets the codec from the firmware file of the
manufacturer, on your computer. On {{boards/db25d}} and {{boards/dm32}}, the installer usually reads the codec from
the radio and asks for the file only if it cannot. The file does not leave your computer.

On {{boards/dm36}}, the installer reads the codec from a backup of the radio. Baofeng publishes no firmware file for
this radio. Keep each backup file. On {{boards/d578uv}}, the DMR chip has its own voice codec, and the installer does
not use a firmware file for it.

Without the codec, FM operates but DMR voice does not. Do the install again with the firmware file.

### If the install stops

Click **Troubleshooting** under the error. Put the radio in update mode, then do the install again. On Windows, if
the error has `Access denied`, refer to [Windows: the update mode driver](#windows-the-update-mode-driver). The installer
does not change the update mode of the radio, so an install that stopped can start again. The steps for update mode
are on the [Radios](radios.md) page.

### Return to the manufacturer's firmware

- {{boards/dm1701}}, {{boards/mduv380}} and {{boards/md9600}}: put the radio in update mode. Then write the
  firmware file with the update tool of the manufacturer.
- {{boards/db25d}} and {{boards/dm32}}: keep the backup that the installer makes. **Troubleshooting** writes it back
  to the radio.
- {{boards/d578uv}}: no one has confirmed a return to the manufacturer's firmware, on the GD32 version or on the
  AT32 version. **Troubleshooting** offers **Restore Original Firmware** with the AnyTone files of one version for
  your version of the radio: `.CDD`, `.CDI` and `.spi`. The GD32 version and the AT32 version have different files.
  The installer does not change the update mode of this radio. Ask in the Crucible community before you try.
  <!-- unsure: Has a Crucible tester returned this radio (the GD32 and the AT32 version) to the AnyTone firmware with Troubleshooting? -->
- {{boards/dm36}}: no one has confirmed a return to the manufacturer's firmware. The installer makes a backup and
  offers to write it back with **Troubleshooting**. Do not use an update tool of Baofeng. Keep the backup file and ask
  in the Crucible community before you try.

Then write your channel file with the CPS. [Recovery and support](../help/index.html) has the steps for each radio
and opens **Troubleshooting** without an error.

## Update Crucible

1. Open the [Crucible site](../index.html) and click **Update**.
2. Set the radio to on. Do not hold a key.
3. Connect the programming cable to the radio and to the computer.
4. Click **Connect** and select the radio in the list.
5. Read the version that is on the radio now.
6. Select a version in **Select a version**. The newest version is first.
7. Read the release notes under the version.
8. Click **Update to** and the version name.
9. Do not disconnect the cable. Wait for the message that the update is complete.
10. Click **Check the radio**. The site reads the firmware and the voice codec.
11. Click **Make a backup of the radio**, or click **Finish without a backup**.

If the radio cannot do the update through the cable, the site shows **Put the radio in update mode**. It shows the
steps for your radio. If the chip reports too little memory, the site checks for more memory. If the check fails,
the steps appear when the radio connects. Put the radio in update mode, select a version, then click **Connect**
on the next page. The steps are also on the [Radios](radios.md) page.

### What the update keeps

The update keeps your channels, settings, calibration and the voice codec. It sets **Mic AGC**, **Digital AGC RX**
and **Digital AGC TX** to on. Refer to [Audio](audio.md#after-an-update). The Crucible images do not contain a voice
codec. The site does not change the codec that is in the radio.

### An older version

You can select a version that is older than the version on the radio. The site then shows a caution. Make a backup
first. Then select **I have a backup and I accept the risk**. An older version can read your settings in a different
way.

### A test link

A maintainer can send you a test link for a test release. The link opens a page for one version, one radio and one
image. The page tells you what to test and where to send the result.

1. Open the link on a computer with Chrome or Edge.
2. Read the caution and the steps in **What to test**.
3. Click **Update to** and the version name.
4. Do the update as above. The site shows only the version of the link.
5. Send the result with **Send the result**.

The site does not show a test link in its lists. Each person with the link can open it. If the site shows **STOP**,
do not continue. A link can be closed, or it can be for a different radio. The site never installs a different version
in its place.

To return to a full release, click **Leave the test link**. Then select the full release and confirm the older
version.

### If the update stops

The site shows a message that starts with **STOP**. Read the message and do the step it gives.

| Message | What to do |
|---|---|
| The radio does not have RadioFoundry or Crucible | Click **Install** on the front page, not **Update**. |
| No version is available for your radio | Wait for a new release, or ask in the Crucible community. |
| The update stopped | Put the radio in update mode. Then do the update again. |
| This is not the radio you selected | Disconnect the cable. Connect the correct radio. |
| The radio has no voice codec | FM operates. Report the problem with **Report**. |

Each screen of the site has **Is there a problem?** and a **Report** button. The button saves a file on your
computer. The site sends nothing. Give the file in a Crucible issue. Refer to [Support](support.md).

## Windows: the update mode driver

{{boards/dm1701}}, {{boards/mduv380}} and {{boards/md9600}} connect through USB in update mode. On Windows, update
mode must have the WinUSB driver. Without it, the Crucible site shows `Access denied`. Do these steps one time on
each computer.

Remove the driver of the manufacturer first. Zadig alone cannot always replace it.

1. Put the radio in update mode. The steps for your radio are on the [Radios](radios.md) page.
2. Connect the programming cable to the radio and to the computer.
3. Open **Device Manager** and find **Digital Radio in USB mode**.
4. Right-click the device and click **Uninstall device**.
5. Select **Delete the driver software for this device**. Then click **Uninstall**.
6. Disconnect the cable.
7. Download Zadig from [zadig.akeo.ie](https://zadig.akeo.ie) and start it. Zadig does not install on the computer.
8. Put the radio in update mode again and connect the cable.
9. In Zadig, click **Options > List All Devices**.
10. In the list, select **Digital Radio in USB mode**. The **USB ID** fields show `0483` and `DF11`.
11. To the right of the green arrow, select **WinUSB**. Click **Install Driver** or **Replace Driver**.
12. Wait until Zadig shows that the driver is installed.
13. Disconnect the cable. Put the radio in update mode again and connect the cable.
14. Do the install or the update again.

Only update mode uses this driver. When Crucible operates, the radio connects without it.

The CPS and the update tool of the manufacturer use a different driver. Before you use them, remove WinUSB: do steps
3 to 5 again, then connect the radio again.

## Backup and restore

A backup is a file with the firmware, the voice codec, the calibration, the channels and the settings of a radio. Make
a backup before a change to the radio. Keep the backup files.

The front page of the [Crucible site](../index.html) has **Make a backup** and **Restore** under the two doors.

### Make a backup

The radio must have RadioFoundry or Crucible. {{boards/db25d}} and {{boards/dm32}} can also make a backup with the
firmware of the manufacturer. On the other radios, use **Install**: the install makes a backup immediately after it
writes Crucible.

1. Open the [Crucible site](../index.html) and click **Make a backup**.
2. In **Radio**, select your radio. Or connect the radio and click **Detect Radio**.
3. Set the radio to on and connect the programming cable.
4. Select the data for the backup: **Everything**, **Firmware and calibration**, **Channels and calibration** or
   **Calibration only**.
5. To restore the firmware of the manufacturer later, add its firmware file to the backup.
6. Wait for the message **Backup saved as**. Keep the file in a safe place.

The site saves the backup in the downloads folder of the browser. The file is a .zip file. Its name has the model of
the radio, `_Backup_` and the date. The file stays on your computer. The site sends nothing.

Do not open the .zip file and save its contents again. A restore uses the .zip file as the site saved it. On some
radios the site cannot read the factory calibration. The site then shows a message, and the backup does not contain
the calibration.

### Restore a backup

1. Open the [Crucible site](../index.html) and click **Restore**.
2. In **Backup file**, select the .zip file of the backup.
3. Select a restore option. The table shows the options.
4. Do the steps that the site shows. Do not disconnect the cable.
5. When the radio starts again, connect it. The site compares the channels and settings with the backup. Then it writes
   the differences.

| Option | What the site writes |
|---|---|
| **Full restore** | The firmware and the voice codec from the backup, then the channels and settings. |
| **Channels and settings only** | The channels, contacts and settings. The firmware does not change. |
| **Original firmware** | The firmware of the manufacturer, from your firmware file. Any version for the radio is correct. |
| **Previous open firmware** | The other open firmware that the radio had before, from the backup. |

The radio can refuse some protected areas. The site then shows how many parts the radio refused.

After **Original firmware**, the channels and the calibration do not change. To get the channels of the manufacturer
again, use the CPS of the manufacturer.

On {{boards/db25d}} and {{boards/dm32}}, **Restore** also accepts the firmware file of the manufacturer without a
backup. Select the file in **Backup file**.

## Return to RadioFoundry

Crucible keeps some settings that RadioFoundry does not have. Examples are Digital AGC, the NXDN radio default and
**Mic input**. Do a factory reset after you install RadioFoundry again.

1. Install RadioFoundry with the [RadioFoundry install page](https://radiofoundry.org/flash/index.html).
2. On the radio, open **Settings > Advanced > Factory reset**.
3. Select **Yes, reset**.

The reset keeps your channels, the calibration and the AES counter. It sets the other settings to their default
values.
<!-- spec: docs/crucible/adr/003-digital-agc.md -->
<!-- spec: docs/crucible/adr/004-nxdn-radio-default.md -->
