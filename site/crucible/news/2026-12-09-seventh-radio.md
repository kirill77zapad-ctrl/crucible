<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
date: 2026-12-09
title: A seventh radio: {{boards/d578uv}}
---
From v0.11.0, Crucible has images for the {{boards/d578uv}} mobile radio. The radio has two versions: open the
version screen in its menu. GD_Ver is the GD32 version, AT_Ver the AT32 version. The installer asks which version you
have, and each version has its own image.

The radio is **Experimental**. The GD32 version is in testing. The AT32 version is in early testing: tones, APRS,
and P25 and NXDN transmit are not confirmed yet. Neither version has a Hotspot image yet.

The GD32 version has less memory. It keeps FM, DMR, YSF, NXDN, P25, M17, dual watch and GPS. It does not have voice
prompts, APRS, DMR text messages, DMR call alert and radio check, or DMR privacy. The AT32 version has all of them.
