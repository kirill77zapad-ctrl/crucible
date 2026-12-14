<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->

# Crucible Debug Recorder

A small desktop app that records a radio's diagnostics over its USB serial port for a support report. The user
connects the radio, starts a recording, marks the moments something happens ("screen went blank", "pressed Enter"),
stops, reviews what the file holds and saves a ZIP to attach to an issue. It was made for reports of a screen that
goes blank while the radio scans, and works with any radio that runs Crucible or RadioFoundry and has the debug link
([debuglink.md](../../docs/spec/debuglink.md)).

It is a standalone side project: its own Go module, outside the firmware, the site and the release images. It sends
nothing anywhere. No account, no upload, no telemetry.

**Download.** The site's [Tools page](https://tinker.wc8mi.net/crucible/tools/index.html#debug-recorder) links each
version's downloads for Windows, macOS and Linux, with their SHA-256 sums and first-open steps. They are the assets of
a GitHub release of its own, `debug-recorder-v<version>`, apart from the firmware releases. How they are made and
checked: [packaging/README.md](packaging/README.md).

## What it reads

Only these debug link requests reach the port. The native side refuses every other frame
([internal/guard](internal/guard/guard.go)), whatever the window asks:

| Request | When | Why |
|---|---|---|
| VERSION | At the start, after a radio restart | Board, firmware, release, build source |
| SUPPORT INFO, SUPPORT HASH (3.29) | At the start, after a radio restart | Hardware lines, image hash |
| GET_VIEW `core`, `dmr`, `link`, `features` (3.7) | Every sample | Uptime, screen, input idle time, backlight on and level, scan state and counters, squelch, signal, DMR state |
| GET_VIEW `scan`, `watchdog` | Every 5th sample | Scan stop statistics, watchdog gaps |
| GET_VIEW `reset`, `crash` | Every 15th sample | Why the radio last started, the crash record |
| GET_VIEW `dmr_call` | Only after a sample that shows a DMR call being received (`core.mode=dmr`, `core.state=rx`, `dmr.state=rx`) | The caller's name or complete talker alias, for the status line only (below). Never recorded |

Requests go one at a time, each with link.js's 1.5 s reply time-out. The interval is 1, 2 (default), 5 or 10 s; a
late sample moves the schedule on instead of bursting to catch up. Not used: keys, PTT, reboot, memory reads, the log
(GET_LOG drains the radio's ring and holds free text), screenshots, audio, configuration, LINK_HOLD.

A section a firmware does not have is recorded as missing with the radio's answer (for example
`status 2 (bad argument)`), and the summary names the key fields an older firmware never reported. A reply whose
`section=` line names another section is not recorded, so a firmware with a different section table can't fill a
field with the wrong data.

## While recording

The window's right side shows what the radio does now and what the recording has captured so far.

**Status line.** Built from each sample as the radio sent it (GET_VIEW `core`, `dmr`, `features`), so it can show
values the file never keeps. Nothing knows a radio model: a key a firmware lacks only leaves that part out.

| State | When |
|---|---|
| Transmitting | `core.state=tx`, or on a DMR channel `dmr.state` `tx`, `tx_ending` or `tx_data` (never while `core.state=tx_denied`) |
| Receiving | The squelch is open (`core.sql_close=0`), or on a DMR channel `dmr.state` `rx` or `rx_other` |
| Scanning | `features.scan` is `zone`, `vfo` or `dual` and nothing is heard (between scan hops the core is often idle) |
| Listening | `core.state` `rx` or `tx_denied`, squelch closed, no scan |
| Idle | `core.state=idle` and no scan |
| No current status | No sample yet, a sample older than 3 intervals (at least 5 s), no `core.state`, or disconnected |

With it: the channel mode, the receive or transmit frequency in MHz, and while receiving, the signal in S units on
the radio's own meter scale (S9 at -93 dBm, 6 dB a unit, [ui.md](../../docs/spec/ui.md)) with dBm, when `rssi_dbm`
is not 0. During a received DMR call on our slot (`dmr.state=rx`), one GET_VIEW `dmr_call` read gives the caller:
`call.src_name`, else `call.alias` once `call.alias_complete=1`. Never the number, the destination, the last call or
a position. A firmware that refuses `dmr_call` is not asked again on that connection. The frequency and the caller
live in the window only, are shown with `textContent`, and are cleared on the next sample, when the sample goes stale
and on disconnect. The recording's allowlist has no frequency and no `dmr_call` section, so neither reaches the
file, the summary or the capture log.

**Capture log.** One line per record the file keeps: start, the radio's identity, each sample, markers, connection
changes, restarts, gaps and stop, each with the local time and the time into the recording. Go builds the lines from
the values after the allowlist ([livelog.go](internal/recording/livelog.go)), so the log shows nothing the file does
not hold. They live in memory only (the newest 500), are not part of the file or the export, and the window reads
them once a second, after the last line it has, so no line shows twice. The log follows the newest line at the
bottom. Scroll up and it keeps your place while new lines arrive and old ones leave the top; Jump to latest (or
scrolling back to the bottom) follows again. The log is a focusable `role="log"` region: Tab to it, then use the arrow
keys, Page Up, Page Down, Home and End. A new recording clears it; Stop and a reconnect within the recording keep it.

## What the file holds

Every value passes an allowlist before it reaches the disk ([privacy.go](internal/recording/privacy.go)); the rest is
dropped and only counted. The ZIP holds three files:

| File | Contents |
|---|---|
| `summary.txt` | Radio and firmware, start and end (host UTC), sample count, markers with host time and the last radio uptime, connection changes, radio restarts, gaps, missing sections and fields |
| `recording.jsonl` | One JSON record per line, schema `crucible-debug-recording/1`: `header`, `facts`, `sample` (host UTC, elapsed ms, each reply's radio clock, the allowed keys, errors), `marker`, `status`, `end` |
| `manifest.json` | The schema, the record types and the allowlist |

Never included: chip UIDs and serial numbers, this computer's serial port names, location, network details, DMR IDs
and call fields, channel, zone and contact names, frequencies and other codeplug data, keys, UI text that can carry
names, the radio's log, raw traffic, memory, screenshots and audio. From the crash record, the file keeps the fault's
kind, cause, flags, `pc`, `lr`, `sp`, `psr`, status words, task, uptime and build, and leaves out the general
registers (`crash.r0` .. `crash.r13`), the raw stack words and the other tasks' entries. The window shows the summary and the allowlist
before the user saves.

The recording is written to the user's cache folder as it is made, one flushed line per record
(`crucible-debug-recorder/recording-<time>.jsonl`). An unplugged radio, a crash or a recording of many hours keeps
everything captured so far, and memory use stays flat. The file stops taking samples at 512 MB (about 100 hours at
2 s). A new recording or Discard removes the previous working file; the user's saved ZIP is theirs.

## How it is built

- **Go** ([Wails v3](https://wails.io), v3.1.0) owns the serial port ([go.bug.st/serial](https://github.com/bugst/go-serial),
  115200 8N1, DTR and RTS on as Web Serial opens it) and the recording file.
- **The window** runs the site's own debug link client, `site/static/js/flasher/link.js` and its imports, unchanged.
  `cmd/vendorjs` copies them into `frontend/shared` before each build (not committed), and its test fails when the
  copy differs from the site or link.js gains an import. `frontend/gostream.js` gives link.js the stream it expects
  (`buf`, `clear`, `take`, `write`, `close`) over the Go bridge; `frontend/sampler.js` decides what to ask and when.
- The guard's command numbers and section numbers are checked against `core/debuglink/dl_frame.h`,
  `debuglink_proto.h` and `DL_VIEW_TABLE` by `internal/guard/guard_test.go`.
- `internal/simpeer` is a simulated radio for the tests and for `-simulate`. It is a test double, not a client.

```
make            # bin/crucible-debug-recorder for this machine (runs cmd/vendorjs first)
make test       # go vet, go test -race, node --test frontend/test/
make app        # macOS: bin/Crucible Debug Recorder.app with Crucible's icon (unsigned unless SIGN_ID is set)
make windows    # bin/crucible-debug-recorder.exe, cross-built
make run-sim    # the app with a simulated radio whose backlight goes off after 90 s
SIGN_ID="<identity>" DOCKER_HOST=ssh://<x86_64 host> packaging/release.sh   # the release downloads (packaging/README.md)
```

`cmd/vendorjs` also copies Crucible's mark from `docs/crucible/brand` (the header logo and the macOS app icon), so the
brand has one source. The Windows build has no icon yet: the build has no resource step.

`make app BIN=bin/<dir>` builds into another folder, so an app that is open stays untouched.

## Signing and first open

No build is notarized, and none is uploaded anywhere by these commands.

- **macOS.** `SIGN_ID="<identity>" make app` signs the bundle with that identity and the hardened runtime
  (`codesign --options runtime --timestamp=none`), then checks it with `codesign --verify --strict`. Nothing signs
  without `SIGN_ID`. A Developer ID identity and notarization are what let Gatekeeper open a downloaded app without
  asking; an Apple Development signature runs on the build machine, and elsewhere Gatekeeper still asks. Only for a
  copy you downloaded from the official Crucible release and checked against its published checksum: open the app
  once, close the warning, then open System Settings > Privacy & Security and select Open Anyway, as Apple describes
  in [Safely open apps on your Mac](https://support.apple.com/en-us/102445).
- **Windows.** The `.exe` is unsigned, so Microsoft Defender SmartScreen may show "Windows protected your PC". Only
  for a file you downloaded from the official Crucible release and checked against its published checksum, select
  More info, then Run anyway, if Windows offers it. A managed computer's policy or Smart App Control can block
  unsigned apps with no such option; then the app cannot run on that computer. Do not turn off those protections.

Building on Linux needs a C compiler, GTK 4.10 or later and WebKitGTK 6.0 (`libgtk-4-dev`, `libwebkitgtk-6.0-dev`:
Debian 13 or Ubuntu 24.04; Debian 12's GTK 4.8 is too old). The AppImage uses the system's GTK and WebKitGTK too
(`libgtk-4-1`, `libwebkitgtk-6.0-4`): it bundles neither. Wails' own C code prints deprecation warnings there. Run the build
inside the Crucible tree: `cmd/vendorjs` reads `../../site/static/js`.

## Validation on a radio

For whoever has a radio that shows the blackout; nothing here transmits.

1. Flash nothing. The radio runs a Crucible build with the debug link (any release). Connect its USB cable, turn it
   on, and leave it in normal mode (not hotspot, not USB network mode).
2. `make app`, open the app. The port list puts "Radio running Crucible or RadioFoundry · USB 1FC9:0094" first.
   Select Connect. Expect "Connected. The radio answers." and the board and firmware line (`<board> · v0.14.x`).
3. Select Start recording at 2 seconds. Within 5 s the Live values show uptime, Backlight on, a level, Since the last
   key, Screen, Scan, Radio state. Note any "not reported" row.
4. Press a key on the radio and select Pressed a key. Since the last key drops to near 0 s on the next sample.
5. Start a zone scan on the radio. Scan shows `zone`, Scan phase changes, Scan probes climbs.
   The status line says Scanning with the frequency the radio is on. When a call is heard it says Receiving with the
   signal, and on a DMR call the caller's name when the radio shows one. Transmit briefly, if allowed, and check it
   says Transmitting with the transmit frequency. The capture log adds a line each sample.
6. Wait for the backlight time-out (or the blackout). Select Screen went blank when the screen goes dark. Check that
   Backlight shows off (or the level drops) on the next sample. If the screen is dark but the app says on, that is a
   finding: note it in the marker text.
7. Unplug the USB cable for 10 s and plug it back in. Expect "Disconnected: the port closed ..." and the recording
   message about connecting again. Select Refresh, then Connect. Sampling continues in the same recording.
8. Turn the radio off and on while connected. After reconnecting, Radio restarts counts 1.
9. Let it run at least 45 minutes with the scan on, to cover the 40-minute reports. The counters keep moving and
   the app's memory (Activity Monitor) stays flat.
10. Select Stop. Read the summary: the markers with their uptimes, the disconnect, the restart, and "Key fields never
    reported" (expected empty on a current build). Select Save recording and save the ZIP.
11. Open the ZIP. Check `recording.jsonl` holds no channel or zone name, frequency, DMR ID or the port's
    `/dev/cu.usbmodem...` name.

Report: the app version, the firmware line, which rows read "not reported", and whether the backlight values matched
what the screen showed.

## Status

| | Built | Tested |
|---|---|---|
| macOS (universal: arm64 and x86_64) | yes; release disk image signed with an Apple Development identity, not notarized | unit tests, the simulated radio in the GUI (connect, record, markers, disconnect and reconnect, stop, summary). The release app from the mounted disk image starts with `-simulate` on Apple silicon, natively and as x86_64 under Rosetta; not run on an Intel Mac. The status line and capture log: unit tests and the window in headless Chrome against a stand-in runtime (760x600 and 980x760). The layout: `frontend/test/layout.test.mjs`, and a hit test of the live values, the review and Save while scrolling a full log, in headless Chrome and in a WebKit view against a `-tags server` build with `-simulate` (760x600, 980x760, both at 125 % zoom, 640x700) |
| Windows amd64 | cross-built; release ZIP | the PE header and the ZIP are checked; not yet run on Windows |
| Linux x86_64 | yes, in Docker (Ubuntu 24.04); release AppImage | Go tests pass there; the release AppImage starts with `-simulate` and draws its window under Xvfb in clean Debian 13 and Ubuntu 24.04 containers, without FUSE |
| A real radio | | no: the validation above is still to do |

| Version | Changes |
|---|---|
| 0.1.1 | The capture log no longer covers the live values and the review when the window scrolls down to them |
| 0.1.0 | The first version |

The save dialog is native, and the GUI smoke test did not drive it; the export it calls is covered by the Go tests.
