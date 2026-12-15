<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Problems
group: Help
order: 10
requires: CRASH_LOG
summary: What to do after a crash, and how to find the version and the build of the radio.
---
## After a crash

If the firmware stops, the radio starts again by itself. If the radio does not answer for about 3 s, this is also a
crash. After a crash on P25, NXDN, YSF or M17, the radio starts in the FM VFO.
<!-- spec: docs/spec/crash-log.md -->

If you set the radio to off after a crash, it can lose the crash record.

## The crash log
<!-- requires: CRASH_SCREEN -->

**Settings > Advanced > Crash log** shows the last crash. Without a crash, it shows **No crash recorded**. **Clear**
deletes the record. Give a photo of this screen in an issue.

## Crash report over DMR
<!-- requires: CRASH_REPORT -->

The radio can send a short crash report over DMR on the current channel. The report contains no audio, messages or
position.

- **Send report** sends the report.
- **Send to** sets the contact for the report.
- **After a crash** sets what the radio does: **Off**, **Ask** or **Auto**. The default is **Off**.

**Send to** has no contact at first. The report goes to the contact that you select, on a DMR channel. Crucible has
no receiver for this report. To report a crash to Crucible, give a photo of the **Crash log** screen in an issue.
<!-- spec: docs/spec/crash-log.md -->

## Version and build
<!-- requires: SUPPORT_INFO -->

**Settings > Advanced > About** shows the release, the build, the source of the build and the chips of the radio.
Give these lines in each issue. The start screen and **About** show the name Crucible. The **License** line of
**About** also names RadioFoundry, because parts of Crucible come from RadioFoundry.
<!-- spec: docs/spec/support-info.md -->

## No voice on DMR, NXDN or YSF

These modes use the AMBE voice codec of the radio. If the Crucible site reports that the radio has no voice codec,
FM, P25 and M17 still operate. After an install, do the install again with the firmware file of the manufacturer.
Refer to [The voice codec](update.md#the-voice-codec). After an update, report the problem. Refer to
[Support](support.md).

On {{boards/d578uv}}, the DMR chip has its own voice codec. The installer does not use a firmware file for it. On this
radio, report the problem.

## The install or the update stops

On Windows, the Crucible site can show `Failed to execute 'open' on 'USBDevice': Access denied`. Update mode does not
have the WinUSB driver. Refer to [Windows: the update mode driver](update.md#windows-the-update-mode-driver).

For other errors, refer to [If the install stops](update.md#if-the-install-stops) or
[If the update stops](update.md#if-the-update-stops).

## The radio does not start

Read [Recovery and support](../help/index.html). It gives the steps for each radio and tells you how to get help.
Use only the steps for your radio.
