<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Questions and answers
group: Help
order: 20
requires: none
summary: Short answers to the questions that users ask most.
---
## Can I install Crucible on a radio with the manufacturer's firmware?

Yes. Click **Install** on the front page of the Crucible site. You must have the firmware file of the manufacturer and
its CPS. Refer to [Install Crucible](update.md#install-crucible).

## Does an update delete my channels?

No. The update keeps your channels, settings, calibration and the voice codec.

## Does Crucible contain the AMBE voice codec?

No. The Crucible images do not contain a voice codec. The radio keeps the codec that is in it. DMR, NXDN, YSF DN and
YSF V/D mode 1 use this codec. FM, P25, YSF VW and M17 do not use it.

## Why does DMR have no voice?

The radio has no AMBE voice codec, or the codec is damaged. The **Check the radio** step of the Crucible site
examines the codec. Refer to [Problems](problems.md#no-voice-on-dmr-nxdn-or-ysf).

## Which radios does Crucible operate on?

Crucible operates on {{radios}}. The [Radios](radios.md) page shows what each radio has.

## Is there a full release?

Yes. `v0.3.0` is the first full release. The site does not offer the earlier test releases. Refer to
[Releases and versions](releases.md#full-releases-and-test-releases).

## Does M17 operate?

Yes. M17 voice calls between two Crucible radios operate in the two directions. Packet data and encryption do not
operate. Calls with radios of other makes are untested. Refer to [M17](m17.md).

## Does YSF operate?

DN voice operates, with tests on air on one radio. VW and V/D mode 1 are untested on air. Refer to [YSF](ysf.md).

## Did each feature get a test on my radio?

No. Many features have host tests only. The release notes and the pages tell you what has tests on air. Report a
problem when a feature does not operate on your radio.

## Can I edit channels with a spreadsheet?

Yes. The **Codeplug** page opens and saves CSV files. An import deletes the rows that are not in the file. Make a backup
first. Refer to [CSV files](channels.md#csv-files).

## Why does the **Codeplug** page not download the DMR ID database?

The page does not connect to other servers. Download `user.csv` from RadioID. Then open the file on the page. Refer
to [DMR ID database](channels.md#dmr-id-database).

## Which browser can I use?

Use Google Chrome or Microsoft Edge on a computer with Windows, macOS or Linux. A phone, Safari and Firefox cannot
connect to the radio.

On Windows, update mode must have the WinUSB driver. Refer to
[Windows: the update mode driver](update.md#windows-the-update-mode-driver).

## Why does the scan stay on a channel for 5 s?

Crucible uses a scan delay of 5 s. RadioFoundry uses 2 s. Change it in **Settings > Talk & listen > Scan delay**.
Refer to [Scan settings](scan.md#scan-settings).

## Can I return to RadioFoundry?

Yes. Install RadioFoundry. Then do a factory reset. Refer to [Return to RadioFoundry](update.md#return-to-radiofoundry).
You can also return to the firmware of the manufacturer. Refer to
[Return to the manufacturer's firmware](update.md#return-to-the-manufacturers-firmware).

## Does the Crucible site send data?

No. The site and the **Codeplug** page send nothing to a server. The **Report** button saves a file on your computer.

## Where do I ask for help?

Ask in the Crucible community or open an issue. Do not ask RadioFoundry. Refer to [Support](support.md). If your
radio does not start, read [Recovery and support](../help/index.html) first.
