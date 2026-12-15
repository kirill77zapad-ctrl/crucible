<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 David Behnke -->
---
date: 2026-12-07
title: Crucible v0.9.1 improves digital transmit
release: v0.9.1
---
- **Digital transmit stability.** This update addresses a reboot reported while transmitting DMR on the {{boards/dm36}}. Microphone analysis and the live meter run in **Settings > Talk & listen > Mic test**. Digital TX AGC still feeds the voice encoder.
- **First GPS fix tone.** Turn on **Settings > Location > Fix beep** on a GPS-equipped radio. The radio plays one tone at the first valid fix after power-on when it is idle. The setting defaults to Off.
- **Clearer satellite position.** The {{boards/md9600}} uses a larger diamond to mark the live position of the satellite over the predicted track and grid.

The {{boards/dm36}} carries the Experimental label.

[Update your radio](https://tinker.wc8mi.net/crucible/)
