<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 David Behnke -->
---
date: 2026-12-06
title: Crucible v0.9.0 adds guided power calibration
release: v0.9.0
---
Crucible v0.9.0 is out. Each of the six radios has a **Normal** and a **Hotspot** image. An update keeps your current image type.

- **Set transmit power with a meter.** Open **Radio > Power tuning** in the Codeplug Editor. Follow **Guided calibration** with a wattmeter and dummy load. The {{boards/dm32}} and {{boards/dm36}} start with factory values and let you tune five levels. Select **Prepare FM test** before each measurement. Each test setting applies to one transmission. [Guided calibration](https://tinker.wc8mi.net/crucible/docs/channels.html#guided-calibration)
- **Return to the last channel heard.** Select **Settings > Display > Scan display > Last caller**. The screen keeps the last channel and digital caller visible during the scan. Open **Last heard** with the key shown on the radio. Select **Go to last heard channel**. [Scanning](https://tinker.wc8mi.net/crucible/docs/scan.html)
- **Change talkgroups or copy a channel.** Assign **Next talkgroup** and **Prev talkgroup** to step through the current DMR channel's talkgroups. A zone can use up to 32 DMR roaming sites. Use **Copy to VFO** to open a memory channel in the VFO.
- **Adjust receive and microphone audio.** Use **Settings > Talk & listen > Mic test** to check and adjust your microphone level. Experimental **P25 RX smooth** starts on for the {{boards/dm32}} and {{boards/dm36}}.

The {{boards/dm36}} carries the Experimental label.

[Update your radio](https://tinker.wc8mi.net/crucible/)
