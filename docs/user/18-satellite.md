<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 David Behnke -->

# Satellite Tracking

Satellite tracking uses TLE records installed from a computer. The radio does not download orbital data. The optional
`CONFIG_SATELLITE_TLE` feature requires a board build with dedicated satellite storage and debug link support.

## Install orbital data

Connect the radio over its debug-link USB connection. On the computer, browse a supported catalog:

```sh
python tools/satellite_tle.py catalog --source amsat
```

For a browser workflow, open **Tools > Satellite TLE Update** on the RadioFoundry site. Click **Load latest
TLEs** or browse for a TLE file, then choose up to 18 FM satellites by name. The button reads the AMSAT daily bulletin
and PE0SAT's amateur list and keeps the newest TLE for each satellite; each satellite shows its TLE's age and source.
Non-FM objects are not shown. ISS, SO-50 and AO-91 start selected when present, and the page remembers your choices
for the next visit. Search does not clear checked selections. The page fetches both lists again before each push or
bundle download; a selected file is used as supplied. A push replaces checked satellites' existing
TLEs and verifies their epochs. The page can push directly over USB/serial or create a JSON bundle for the PC utility.
Direct push requires a supported browser and a secure context (HTTPS or localhost).
After an install or update, the web flasher offers this page when the installed build reports satellite support.

Install only the catalog IDs you choose. Repeat `--id` or separate IDs with commas:

```sh
python tools/satellite_tle.py sync --source amsat --id 25544,43017
```

To prepare data offline, fetch selected IDs into a bundle, validate it, then install it when the radio is connected:

```sh
python tools/satellite_tle.py fetch --id 25544 --output satellites.json
python tools/satellite_tle.py validate satellites.json
python tools/satellite_tle.py install satellites.json
```

The utility checks both TLE lines, their identity and checksums, and element age before transferring the selected set.
The website replaces the satellite TLE inventory and selected frequency profiles. Command-line `sync` and `install`
also replace the entire TLE inventory with the selected records; an orbital-only bundle leaves frequency profiles
unchanged. Neither workflow creates, modifies, or removes codeplug zones or channels. Check the [AMSAT live FM satellite list](https://www.amsat.org/live-fm-satellites/)
for current operating status before transmitting. The built-in frequency snapshot reflects that page as of November
27, 2026, plus listen-only SSTV and telemetry satellites. SO-50 requires a 2-second 74.4 Hz CTCSS transmission to arm its timer; switch back to its normal
67.0 Hz uplink tone afterward. Use `read` to inspect installed IDs and epochs:

```sh
python tools/satellite_tle.py read
```

Frequency profiles are separate from orbital elements. The daily TLE bulletin contains no frequencies; the page uses
the radio's built-in table: the FM voice satellites on AMSAT's live FM page, plus satellites you can only listen to
(SSTV and telemetry downlinks, or an uplink outside the radio's bands). The page marks those "listen only, no TX".
Non-FM objects are omitted. TLEs with six-digit catalog numbers (Alpha-5, such as `A1101` for 101101) are read too.
A profile list has a maximum of 18 entries (10 on firmware with satellite protocol 8 or older). The page and the
PC utility check the radio's limit before they write anything. A website push replaces the radio's satellite TLE and frequency tables with
the selected satellites, so unselected satellites disappear from the tracking list. The codeplug is left unchanged.
The PC utility also reads or changes the built-in profile ID list directly:

```sh
python tools/satellite_tle.py profiles
python tools/satellite_tle.py profiles --id 25544,27607,43017
```

The PC utility requires protocol v4 or later for replacement. Schema-v3 frequency bundles require protocol v5.
Protocol v5 supports up to four selected frequency profiles;
protocol v6 to v8 ten, and protocol v9 eighteen. Listen-only satellites and six-digit catalog numbers require protocol v8: update
the radio firmware if the page or utility asks for it. Profile-only ID changes require protocol v3 or newer.

## Enter a TLE on the radio

Open **OK**, **6** (Tools), **6** (Satellite). Choose a pass to open that satellite's details, then press **#**. Enter the complete
69-character first TLE line and press **OK**, then enter the complete second line and press **OK** again. The radio
keeps the existing catalog ID and name. It validates both lines and commits the replacement as one transaction; a
bad or incomplete pair does not replace the installed data. This edits both lines from scratch, so keep the original
TLE available while entering it.

## Track a satellite

Open **OK**, **6** (Tools), **6** (Satellite). The radio uses the selected position source for coordinates
and altitude, and the radio's UTC clock for the time, to predict passes for the installed TLEs. A GPS or computer fix
sets the clock, or you type it in Settings > Location > **Date & time** ([Settings](17-settings.md#date--time)), so a
radio indoors without a fix can still predict passes from a fixed position and a typed time. A fixed position typed
without altitude counts as sea level, which is close enough for pass times. When something is missing, the list says
**No position: set it** or **No time: set it**; **OK** on that row opens Fixed position or Date & time, and the list
fills in once you come back. Installing TLEs from the computer also sets the clock from the computer's time
(firmware with satellite protocol 9). Computer fixes do not survive a restart. The clock does on radios with a real-time
clock. The list is ordered by time to AOS and shows each pass's maximum elevation. When prediction finishes, the
first pass is highlighted. Each time you open Satellite it predicts again, so new passes appear and finished ones
leave. Until the new prediction finishes, the last list stays, with its countdowns kept current, under a
**Predicting passes** row. Up and Down select a pass; **OK** opens its details and starts tracking. The selected
satellite is remembered across power cycles.

A key set to **Satellite** in [Settings > Keys](17-settings.md#keys-key-4) opens the pass list from any screen, and
**Back** returns to where you were. While a satellite is tracked and the TLE editor or Quick settings is open, the key
goes back to the tracking screen. Pressed on a satellite screen, it goes to Home and stops tracking.
The firmware image contains no TLEs. Load selected records into the radio's flash store from the site's Satellite TLE
Update page or with `tools/satellite_tle.py sync`. With an empty store, Satellite shows **No TLEs: load from site**.
The pass list shows the age of the oldest installed TLE when current UTC is available. Ages can differ even when
satellites are refreshed together. At 14 days, it warns once per inventory update to refresh the set and improve
prediction accuracy.
Pass and Doppler values use an approximate Keplerian orbit model, not SGP4. They can differ from a precision ephemeris,
especially as the TLE ages, so keep the installed elements current.
Tracking gets its nominal RX/TX frequencies and optional transmit CTCSS tone from the persisted catalog-ID profile,
not from the selected VFO or codeplug channel. A satellite without a stored profile cannot start tracking. While
tracking, the radio uses FM and 12.5 kHz bandwidth, also from a DMR, P25, NXDN, YSF or M17 channel, and transmits at its
highest power level. Stopping restores the prior radio settings, the power included. If a scan runs when you start
tracking, it stops ("Scan stopped for tracking"). Dual watch pauses ("Dual watch paused") and comes back when tracking
stops. If tracking can't start, the radio shows "Satellite unavailable". TLE providers supply
orbital elements, not communication frequencies. PC synchronization does not touch the codeplug; editing an existing
channel does not change the runtime profile used for tracking.
The radio accepts frequency profiles only when both frequencies are within its supported bands. The TLE tools check
the connected radio's bands and report when a single-band radio cannot use the selected profiles. To install TLEs
without frequency profiles for pass prediction, use `tools/satellite_tle.py sync`.
While you track a listen-only satellite, the TX row shows "RX only" and the radio refuses PTT.
The TX row ends with the power level the radio transmits at, for example `5W`: the highest level, unless you change it.
A temporary level, not the channel's own, is shown in the warning color. A key set to **Power level** (Settings > Keys)
steps the power on this screen too, for the rest of the session:
each press shows "Power" and the new level, and the TX row changes with it. On 128x64 displays the TX row leaves out
"TX" to make room for the level; it is the row under RX.

The screen reports receive and transmit Doppler offsets, the current Doppler-adjusted RX and TX frequencies,
and the next pass's AOS and LOS countdowns. The north-up circular sky plot shows the predicted path from horizon to
zenith and marks the satellite's current position while it is visible. The large number under **Elev**, in the lower
left corner, is the satellite's elevation now, for example `33°`. Before the satellite rises, the number is dimmed and its
label is **Max**: how high the coming pass will get, as in the pass list. When the top of the coming pass is not
known yet, the number is the elevation now, negative (below the horizon). While the radio predicts the next pass, there
is no number. On 128x64 displays, the plot is on the right of the
screen, beside the text. A diamond marks the live position on this display. The frequencies leave out "MHz".
The elevation is under the countdowns, without a label; the maximum has **Max** before it.
The screen has no key hint, but the keys work as usual: **Up** and **Down** pick the satellite, **OK** starts or
stops tracking, hold **OK** to arm SO-50, and **Back** goes back. Rise is left-aligned and set is right-aligned. While the satellite is up,
the rise countdown shows `Now`.
The receiver follows the Doppler shift in steps of 1 kHz, so it retunes only every few seconds at the fastest part of a
pass; a retune can make a short click. The transmit frequency follows closely and is set when you key.
During an active transmission, the TX row shows the frequency in use;
tracking continues calculating the latest target in the background and applies it as soon as transmission ends.
While SO-50 is actively tracked, long-press **OK** on its detail screen to send the 74.4 Hz CTCSS arm signal for two
seconds. The radio applies its normal transmit checks and uses the active Doppler-adjusted uplink. This does not change
the normal 67.0 Hz profile tone, and the arm signal is never sent automatically when PTT is released.
The radio retains one pass at a time: the upcoming pass becomes current at AOS, then tracking rolls forward to the next
pass after LOS. A missing position, valid UTC, unavailable record or stale TLE leaves the session unavailable
and does not apply a correction. The radio restores ordinary channel frequencies when tracking stops, the channel/VFO
context changes, scan or hotspot mode starts, or required inputs become invalid.

## Pass squelch

While the satellite you track is up, from AOS to LOS, the radio's FM squelch is open by default, so you hear the whole
pass without holding Monitor. Settings > Talk & listen > **Pass squelch** chooses: **Open**, a level from 1 to 9, or
**Normal** (the radio's own squelch). If you change the squelch during a pass, your own level applies until that
pass ends; the next pass starts on the setting again. Before AOS, after LOS, and while tracking can't run (no GPS
fix, old satellite data), the radio waits quiet: its own squelch applies, and a squelch at Open (the channel's or the
radio's) closes to the default level, unless you set it after tracking started. Home shows the level in force, with
**↑** while it waits for AOS. While it waits, the radio also listens for an RX tone that no one sends (CTCSS 254.1 Hz,
**R254.1** on Home), so no carrier and no noise opens it; at AOS the tone goes, and the end of tracking gives the
channel its own RX tone back. The TX tone stays as it is. R254.1 in the warning color is this wait, not a mistake in the
channel. Without tracking (no GPS fix, old satellite data) the tone stays on even while a satellite is overhead: use
Monitor (**\***, **6**) to hear it. When tracking stops, the radio's own squelch is back. Before AOS, or with **Pass squelch** at **Normal**, **\***, **6** latches the FM squelch open, as on
any FM channel ([Monitor](08-fm.md#monitor)); **\***, **6** again closes it.

The screen stays lit at full brightness from AOS to LOS while you track the satellite, so the sky plot and the
countdown stay readable. Before AOS and after LOS, the Display settings' dim and off times apply as usual.

## Stop tracking

Press **OK** again while the active satellite is selected, or leave its detail screen, to stop tracking and restore
the previous channel or VFO settings; leaving the screen shows a "Tracking stopped" notice. Opening the TLE editor or
Quick settings does not stop tracking. While a satellite is tracked, Home (Large text and dual watch included) and
Quick settings show the satellite's name where the channel's name was. The frequency line shows the uplink after an arrow (for
example 144.9988 →435.0036), and **TX freq** in Quick settings shows the uplink, in place of an offset. If transmitting, the radio restores the settings after transmission ends.Starting a different satellite replaces the current tracking session. Tracking never bypasses normal transmit band,inhibit or active-transmission rules.
