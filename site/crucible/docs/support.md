<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Support
group: Help
order: 30
requires: none
summary: Where to ask for help with Crucible and what to send.
---
Ask for help with Crucible in the Crucible community. Do not ask RadioFoundry about Crucible.

If your radio does not start, or an install or an update stopped, read
[Recovery and support](../help/index.html) first. It gives the steps for each problem and each radio.

- The [Crucible Community on Discord]({{project.community}}) is for licensed amateur radio operators. Click
  **Apply to Join**. Other members can read what you write.
- Open an issue on the [Crucible issues page]({{project.issues}}). Each person on the internet can read an issue and
  its files.

## What to send

1. The radio model. On {{boards/d578uv}}, also the version screen: **GD_Ver** or **AT_Ver**.
2. The release and the build from **Settings > Advanced > About**, if the radio starts.
3. What you did, what you expected and what the radio did.
4. A photo of the screen. After a crash, a photo of **Settings > Advanced > Crash log**.
5. The report file of the Crucible site, or a Debug Recorder file, if you have one.

The Crucible site and the Debug Recorder send nothing. You save each file on your computer. Then you decide what to
attach.

## The files and what they contain

| File | How you get it | What it contains |
|---|---|---|
| Site report, `rfoundry-bug-report-` and the date, `.zip` | **Report a Problem** in the installer or on the **Codeplug** page | `report.json` and each file that you select in the dialog |
| Debug Recorder file, `.zip` | The [Debug Recorder](../tools/index.html#debug-recorder) app, with the radio on the cable | `summary.txt`, `recording.jsonl` and `manifest.json` |
| Backup, the radio model, `_Backup_` and the date, `.zip` | **Make a backup**, or the install | The firmware, the voice codec, the calibration, the channels and the settings |

`report.json` contains your words, the browser, the system, the languages, the time zone and the screen size. It
also contains the radio, the step, the versions, the errors and the steps of the page. It can show the names of your
files. In the installer, **Report a Problem** can also offer the firmware file of the manufacturer, the firmware of the
radio (`internal-flash.bin`) and the backup. These files are selected at first.

The Debug Recorder file contains the radio, the firmware, the times, the state of the radio and your markers. It does
not contain frequencies, DMR IDs, names, channels, positions, audio or the serial numbers of chips. The app shows the
summary before you save the file.

A backup can also contain the firmware file of the manufacturer, if you added it.

## Before you share a file in public

Examine each file before you attach it to an issue or send it to Discord.

1. Do not attach a backup, a firmware file or `internal-flash.bin` in public.
2. In **Report a Problem**, clear each file before you save a report for a public issue.
3. Open `report.json` and `summary.txt` in a text editor.
4. Remove your callsign, your DMR ID, your email address and other personal data.
5. Read the markers that you wrote in the Debug Recorder.

The firmware files and backups contain the voice codec of the manufacturer. A backup also contains your channels,
contacts and calibration. If a person in the project asks for one of these files, ask for a private way to send it.

## Licenses

Crucible is free software under the GPL, version 3 or later. It uses RadioFoundry as its base, under the MIT license.
Each release contains the license files and the credits. The source is on the
[Crucible repository]({{project.repo}}).
