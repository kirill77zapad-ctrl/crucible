<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->

# Crucible v0.15.8 test release

This test release carries the v0.15.7 guided power calibration and codeplug editor changes forward. It adds a saved LCD clock choice for the TYT MD-9600. The default remains 18 MHz; the slower choice is 4.5 MHz. An assignable display reset action reinitializes and redraws the display. Existing saved key assignments retain their IDs.

## Test focus

On an MD-9600, compare the display at both clock settings, save the slower setting and power cycle the radio, then use the display reset action. Check that USB network settings, saved calibration slots and existing key assignments survive the change. On an MD-9600 V5, check UHF −L separately from L and VHF, then reread the saved slot and an untouched slot.

This candidate has host and simulated checks only. Physical display behavior, RF performance and calibration remain to be checked on a radio before wider use.

The images contain no AMBE codec or stock firmware. Keep the included `LICENSE`, `LICENSE-MIT`, `AUTHORS`, `CONTRIBUTORS`, `CREDITS.md`, third-party notices and SPDX and copyright lines with any copy of the source or package. For installation and recovery, see the [usage guide](docs/kf8sfork/README.md). Report issues to the [Crucible issue tracker](https://github.com/wc8mi/crucible/issues).
