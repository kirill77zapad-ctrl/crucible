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

Requests go one at a time, each with link.js's 1.5 s reply time-out. The interval is 1, 2 (default), 5 or 10 s; a
late sample moves the schedule on instead of bursting to catch up. Not used: keys, PTT, reboot, memory reads, the log
(GET_LOG drains the radio's ring and holds free text), screenshots, audio, configuration, LINK_HOLD.

A section a firmware does not have is recorded as missing with the radio's answer (for example
`status 2 (bad argument)`), and the summary names the key fields an older firmware never reported. A reply whose
`section=` line names another section is not recorded, so a firmware with a different section table can't fill a
field with the wrong data.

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
names, the radio's log, raw traffic, memory, screenshots and audio. The window shows the summary and the allowlist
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
make app        # macOS: bin/Crucible Debug Recorder.app (unsigned: Control-click > Open the first time)
make windows    # bin/crucible-debug-recorder.exe, cross-built
make run-sim    # the app with a simulated radio whose backlight goes off after 90 s
```

Linux needs a C compiler, GTK 4.10 or later and WebKitGTK 6.0 (`libgtk-4-dev`, `libwebkitgtk-6.0-dev`: Debian 13 or
Ubuntu 24.04; Debian 12's GTK 4.8 is too old). Wails' own C code prints deprecation warnings there. Run the build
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
| macOS arm64 | yes | unit tests, the simulated radio in the GUI (connect, record, markers, disconnect and reconnect, stop, summary) |
| Windows amd64 | cross-built | no |
| Linux amd64 | yes, in Docker (Debian 13) | Go tests pass there; no GUI run |
| A real radio | | no: the validation above is still to do |

The save dialog is native, and the GUI smoke test did not drive it; the export it calls is covered by the Go tests.
