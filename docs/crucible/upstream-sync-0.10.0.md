<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->

# 0.10.0 upstream sync review

This is the review list for the upstream sync. Critical items have a concrete correctness, safety, or compatibility reason to investigate first. Maybe items need evidence or a release decision. Skip items have no standalone port planned. PR status and reference ranges reflect the review snapshot.

| Source | What was reviewed |
| --- | --- |
| Crucible | The last RadioFoundry commit already in the release ancestry was `72242ab0c`. The downstream check used [`add28b63a`](https://github.com/wc8mi/crucible/commit/add28b63aa2d3145852fe9d4ed1210558e01814c). |
| RadioFoundry | Six commits since the last check at [`352a320e4…a4b7d594f`](https://github.com/RadioFoundry/RadioFoundry/compare/352a320e4...a4b7d594f), plus seven earlier commits after the last synced point at [`72242ab0c…352a320e4`](https://github.com/RadioFoundry/RadioFoundry/compare/72242ab0c...352a320e4). |
| DM32-nxdn-p25 | 37 commits since the last check at [`a04699171…6a459d9fe`](https://github.com/donttellmeimcute/DM32-nxdn-p25/compare/a04699171...6a459d9fe). |

## Critical

| Change | Why review it first |
| --- | --- |
| Fail closed on missing or invalid CSV TX frequency | Reproduced on the Crucible baseline. With RX at 145.500 MHz, a missing or invalid TX produced a TX-enabled channel at 446.00625 MHz. A missing TX header produced no warning. A valid explicit TX imported correctly. [RadioFoundry #1506, open](https://github.com/RadioFoundry/RadioFoundry/pull/1506) |
| Reject noise on the shared serial and PTT line | Spurious PTT is a transmit risk. Check the DM-32 and DB25-D paths and the shared DM-36 code. [RadioFoundry #1525, open](https://github.com/RadioFoundry/RadioFoundry/pull/1525) |
| Busy channel lockout | Evaluate TX permission while the receive squelch still reflects the busy channel. Exercise the open-squelch PTT path in the downstream test. [RadioFoundry #1372, merged](https://github.com/RadioFoundry/RadioFoundry/pull/1372) |
| DMR clear speech dropouts | Both relevant paths currently use the burst PI field as a privacy indication. Check the proposed fix and verify clear and private RX. Track the separate out-of-order burst trace independently. Some parts of that fork patch still need field evidence. [RadioFoundry #1524, open](https://github.com/RadioFoundry/RadioFoundry/pull/1524), [fork #163, open](https://github.com/donttellmeimcute/DM32-nxdn-p25/pull/163) |
| Restore RF receive setup after split-frequency PTT | Crucible has the same shortcut in the return-to-RX path. Isolate the RF restoration hunk and check RX frequency and audio after PTT release. [Fork `e0315a15c`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/e0315a15c) |
| Battery saver with RX tone squelch | The upstream report has a bench reproduction. Verify the tone-squelch and saver interaction on the shared path. [RadioFoundry #1432, open](https://github.com/RadioFoundry/RadioFoundry/pull/1432) |
| Fixed debug-link view numbering | Upstream assigns `dmrip` to 40, which Crucible uses for `power`. Preserve every released Crucible view number, including `dmrip=48` and `roam_extra=49` from u153. Check feature-off responses and host readers. [RadioFoundry #1491, merged](https://github.com/RadioFoundry/RadioFoundry/pull/1491), [Crucible debug-link spec at the baseline](https://github.com/wc8mi/crucible/blob/add28b63aa2d3145852fe9d4ed1210558e01814c/docs/spec/debuglink.md#L395-L404) |

## Maybe

| Change | What would settle it |
| --- | --- |
| DMR TX reset under serial load | Compare downstream reset signatures with the upstream failure and the proposed diagnostics. [RadioFoundry #1439, open](https://github.com/RadioFoundry/RadioFoundry/pull/1439), [#1528, open](https://github.com/RadioFoundry/RadioFoundry/pull/1528) |
| RF-B modem drive and VHF squelch | Measure each RF variant. The Crucible `B2F8` variant can overdrive at a lower setting than the proposed `B2FF` level. [Fork `1314b25da`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/1314b25da), [RadioFoundry #909, open](https://github.com/RadioFoundry/RadioFoundry/pull/909) |
| Physical FM mic mute during DTMF | Check transmitted tone quality, mic leakage, and restoration after each digit. [Fork `b5a52b9c7`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/b5a52b9c7) |
| Stock codeplug reads beyond 84 channels | Verify the inferred layout using real data, with attention to contacts, zones, and bounds. [RadioFoundry #1511, open](https://github.com/RadioFoundry/RadioFoundry/pull/1511) |
| Browser DFU backup and MD-UV380 5 W/10 W handling | Verify the current flasher's behavior and representative hardware before adopting either change. [RadioFoundry #1479, open](https://github.com/RadioFoundry/RadioFoundry/pull/1479), [#1541, open](https://github.com/RadioFoundry/RadioFoundry/pull/1541) |
| P25 NAC and TX fields in CSV, and codeplug identity with built-in channels | Check CSV round-tripping and compare identity reads against the downstream loader. [Fork `1314b25da`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/1314b25da), [`30d365c00`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/30d365c00) |
| Satellite Doppler and GPS/APRS fixes | Prioritize the observer's Earth-rotation contribution to Doppler, then reproduce stale GPS and APRS long-uptime behavior. [RadioFoundry #1371, merged](https://github.com/RadioFoundry/RadioFoundry/pull/1371), [#1505, open](https://github.com/RadioFoundry/RadioFoundry/pull/1505), [#1504, open](https://github.com/RadioFoundry/RadioFoundry/pull/1504) |
| Talkaround/Reverse and power UI | Decide whether the combined key and three-choice power menu fit Crucible. Check that the power warning accurately describes the setting. [RadioFoundry #1234, merged](https://github.com/RadioFoundry/RadioFoundry/pull/1234), [#1443, merged](https://github.com/RadioFoundry/RadioFoundry/pull/1443), [#1388, merged](https://github.com/RadioFoundry/RadioFoundry/pull/1388) |
| HR_C6000 mic gain guard and Italian maximal build | Check the uninitialized modem path and revisit the language exclusion only if the Crucible build exceeds its flash budget. [RadioFoundry #1399, merged](https://github.com/RadioFoundry/RadioFoundry/pull/1399), [#1458, merged](https://github.com/RadioFoundry/RadioFoundry/pull/1458) |
| Frequency scan and FM Morse | Field-test band traversal, original VFO split restoration, and Morse audio decoding. [Fork `7dbaf9043`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/7dbaf9043), [`46a4e9c33`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/46a4e9c33) |
| YSF station identity and optional position | Review framing and keep position opt-in. Handle hotspot deviation under the existing Crucible policy. [Fork `bbe82114b`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/bbe82114b) |
| Faster LCD updates | Measure display latency and verify the affected boards before relying on timing changes. [Fork #212, open](https://github.com/donttellmeimcute/DM32-nxdn-p25/pull/212) |
| C-SKY arm64 Docker and transport/softmodem internals | Try the native Docker build against the failure seen during u153. Check USB FIFO defaults and the DMR TX queue overlay during merge. [RadioFoundry #1395, open](https://github.com/RadioFoundry/RadioFoundry/pull/1395), [#1400, merged](https://github.com/RadioFoundry/RadioFoundry/pull/1400), [#1442, merged](https://github.com/RadioFoundry/RadioFoundry/pull/1442) |
| RX counters, compact Last Heard, and digital EQ | Review if there is a downstream diagnostic, display, or audio need. [Fork `23fbc9923`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/23fbc9923), [`f342ebc7d`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/f342ebc7d), [`db3d9abc5`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/db3d9abc5) |

## 0.10.0 dispositions

### Per-card release outcomes

The implementation PRs below target `release/0.10.0`. Use the linked PRs and the sections below for the reviewed checks and remaining evidence.

| Card | 0.10.0 outcome | Remaining qualification |
| --- | --- | --- |
| u157 | CSV import makes new channels receive-only when TX is missing or unusable. [#381](https://github.com/wc8mi/crucible/pull/381) | Offline acceptance passed. |
| u158 | The shared PTT and serial driver rejects framing noise during a PTT hold. The DM-32UV idle serial and line-noise checks passed. [#382](https://github.com/wc8mi/crucible/pull/382) | Deliberate PTT with the cable unplugged and with it connected but idle. Shared and independent PTT checks on the other affected radios. |
| u159 | FM busy-channel lockout uses the active receive squelch state. [#383](https://github.com/wc8mi/crucible/pull/383) | Offline acceptance passed. |
| u160 | Separate fixes preserve clear DMR speech and limit false loss concealment from reordered burst labels. [#384](https://github.com/wc8mi/crucible/pull/384) · [#385](https://github.com/wc8mi/crucible/pull/385) | Repeater and simplex audio, C6000 control, and timing and loss comparisons. |
| u161 | Split-frequency PTT restores FD6818 receive setup. [#386](https://github.com/wc8mi/crucible/pull/386) | Receive reacquisition and first reply on both RF setups and cross-band splits. |
| u162 | Battery saver waits for receive-tone acquisition. [#387](https://github.com/wc8mi/crucible/pull/387) | Short calls, wrong-tone silence, acquisition, and receive current. |
| u163 | Explicit view IDs preserve the released map, including `dmrip=48` and `roam_extra=49`. [#388](https://github.com/wc8mi/crucible/pull/388) | The wire and USB-network HTTP checks passed. Legacy section 12 can truncate its survey lines in the 18-site fixture. The extension exposes sites 17 and 18. [Bench results](#bench-results) |
| u164 | Hold the DMR TX reset bundle and reset attribution. [Recorded disposition](#u164--dmr-transmit-resets-under-serial-load) | Reproduce the reset with serial load or qualify a recurring unexplained restart. |
| u165 | Keep current RF-B receive gain and FM squelch. [Recorded disposition](#u165--rf-b-dmr-receive-gain-and-vhf-fm-squelch) | Measured receive gain and a downstream VHF gating reproduction. |
| u166 | Physical microphone mute during FM DTMF is included. [#390](https://github.com/wc8mi/crucible/pull/390) | Compare tone and mic leakage, including held-digit cleanup and route restoration. |
| u167 | Detached stock files can read later channel banks. Automatic installer continuation stays gated. [#391](https://github.com/wc8mi/crucible/pull/391) | Compare against owner-known stock channel, contact, and zone data. |
| u168 | MD-UV380 installs bind confirmation to the selected wattage and write connection. WebUSB backup and loader identification are included. [#393](https://github.com/wc8mi/crucible/pull/393) · [#392](https://github.com/wc8mi/crucible/pull/392) | Check both power variants on hardware and verify backup and loader identification in Chromium on Windows and macOS. |
| u169 | CSV preserves conventional P25 RX and TX NACs. The built-in-channel identity overlay is deferred. [#394](https://github.com/wc8mi/crucible/pull/394) | Establish identity provenance and check its consumers before changing the loader. |
| u170 | Correct satellite Earth-rotation Doppler, expire stale GPS and host fixes, and bound APRS RF retry waits. [#395](https://github.com/wc8mi/crucible/pull/395) | Owner observation of a real pass and release timing. |
| u171 | In builds without the full power picker, Quick power reaches a distinct middle stop when available. The existing temporary power display covers the upstream marker. Talkaround and Repeater Reverse are included. [#396](https://github.com/wc8mi/crucible/pull/396) · [#401](https://github.com/wc8mi/crucible/pull/401) | The saved Back check passed. Clean USB PTT release during RF remains open. [Bench results](#bench-results) |
| u172 | Guard the MD-9600 DMR mic gain write. Keep Crucible's shared Italian exclusions for maximal builds. [#397](https://github.com/wc8mi/crucible/pull/397) | Confirm physical gain, audio after restart, and the receive/transmit sequence. |
| u173 | VFO Cancel and PTT during search restore both starting frequencies. Wider scan and FM Morse are deferred. [#399](https://github.com/wc8mi/crucible/pull/399) | Receive-only Cancel passed on the bench. The related frequency work stays in [#149](https://github.com/wc8mi/crucible/pull/149). |
| u174 | Keep native and hotspot YSF identity and defer position sharing. [Recorded disposition](#u174--ysf-station-identity-and-position) | Separate position consent and gateway checks. |
| u175 | Keep the LCD transfer and keypad handoff timing. [Recorded disposition](#u175--lcd-transfer-timing) | Qualify one indexed writer on the owner bench. |
| u176 | Accept separate CDC FIFO overrides with 512-byte defaults. Hold the C-SKY image pin and the expanded modem overlay. [#400](https://github.com/wc8mi/crucible/pull/400) · [Recorded disposition](#u176--c-sky-image-cdc-buffers-and-dmr-storage) | First-party native image parity and a larger modem with ownership tests. |
| u177 | Keep the diagnostic views, skip the compact Last Heard overlay, and defer digital speaker EQ. [Recorded disposition](#u177--rx-telemetry-last-heard-and-speaker-eq) | A reproduced diagnostic gap or layout defect, or an EQ candidate with playback qualification. |

The GPS first-fix tone, live satellite marker, and generated GPS feature row from 0.9.1 are carried in #395. The 0.9.1 digital TX mic-meter fix is carried in #398. Its DM-36 repeater replay remains open. [GPS carry](https://github.com/wc8mi/crucible/pull/395) · [Mic-meter carry](https://github.com/wc8mi/crucible/pull/398) · [Repeater issue](https://github.com/wc8mi/crucible/pull/375)

### Bench results

- **u158**. On the DM-32UV running `f39c0a2b`, the PTT press counter
  stayed at zero through 184 debug polls in 30 seconds and eight
  two-second serial noise bursts with the RAM-only TX block active.
  Debug responded after each burst. CPS readback matched the saved
  codeplug byte for byte, and the original channel and settings
  were verified. [Shared PTT fix #382](https://github.com/wc8mi/crucible/pull/382)
- **u163**. The wire walk passed on the DM-32UV running 0.9.2 (view 6)
  and the receive-only 0.10.0 MD-9600 at `64838c25` (view 7). Over the
  MD-9600 USB network interface, all 50 HTTP sections resolved by name
  and number, and section 50 returned HTTP 404. The initial macOS USB
  network adapter registration succeeded with the console unlocked.
  [Wire test update #408](https://github.com/wc8mi/crucible/pull/408)
- **u168**. Chromium simulation downloaded the quick stock backup and
  two bundles marked partial after a loader read and a canceled full
  read. All three bundles reopened and matched their recorded part
  sizes and hashes. Connected loader checks remain open.
  [PR #392](https://github.com/wc8mi/crucible/pull/392)
- **u171**. On the DM-32UV running `f39c0a2b`, FM Talkaround and Reverse
  applied the expected frequencies and tones and restored the original pair.
  An ordinary Save with Reverse active kept the split and tones and retained
  a 25 kHz bandwidth edit after reboot. The receive-only MD-9600 matched
  88.5 Hz CTCSS for both FM operations at 446.000 MHz. The DM-32UV used its
  lowest power into a dummy load. The USB PTT-up command timed out during
  both FM operations. With transmit blocked, all six repeated trials
  acknowledged release in 5–8 ms.
- **u171 DMR**. Conventional DMR rejected Reverse. Talkaround switched
  the channel to simplex, and the peer decoded one TG9 group call with
  18 voice bursts, zero reported lost frames, and one call terminator.
  The harness used the firmware's 1,100 ms injected-PTT timer for release.
  After the trials, the original codeplug matched byte for byte and the
  original settings and both installed images were verified.
  [PR #401](https://github.com/wc8mi/crucible/pull/401)
- **u171 Back**. The DM-32UV saved Back as ID 22 on SK1 through Settings >
  Keys and reported the same assignment after reboot. Injecting the
  physical SK1 bit through the debug link closed Quick Settings and
  returned to Home. This check used no RF. The original SK1 assignment
  and runtime TX limit were restored. The CPS codeplug and both active
  saved-settings pages matched their original contents.
  [PR #401](https://github.com/wc8mi/crucible/pull/401)
- **u171 USB PTT control**. On the same DM-32UV build, the host PTT-up
  command also timed out on ordinary FM simplex at 446.000 MHz and
  the lowest power setting into the dummy load. The host sent PTT-up
  466 ms after the trial began. Receiver RSSI returned to the noise
  floor at 1,192 ms, consistent with the 1,100 ms firmware timeout.
  The recovered log contained PTT down and no PTT-up entry, with
  zero dropped records. This trial ended before enabling Talkaround.
  The original codeplug matched byte for byte after recovery.
  [PR #401](https://github.com/wc8mi/crucible/pull/401)
- **u173**. On the receive-only MD-9600, Cancel restored the original
  VFO RX and TX frequencies after a scan step. The detour restored the
  saved channel without writing to the settings journal.
  [VFO scan fix #399](https://github.com/wc8mi/crucible/pull/399)

### u164 · DMR transmit resets under serial load

Hold the CPU headroom changes until a Crucible build reproduces the kind-5 hang or consistently loses watchdog margin during mic PTT with the same serial PPP workload. RadioFoundry #1439 remains open at `559079f32`. Its reproduction used a 116-byte UDP payload every 20 ms. [Upstream reproduction](https://github.com/RadioFoundry/RadioFoundry/pull/1439) · [Reviewed analysis](https://github.com/wc8mi/crucible/pull/378#issuecomment-7473402506)

Hold reset attribution until RadioFoundry #1528 lands or a recurring unexplained software restart warrants it. It remains open at `ef23d63cd`. The DM-36 watchdog that sampled `mic_stats` is tracked in Crucible #375, which merged into 0.9.1 and still needs a repeater run. Its report does not document the matching serial workload. [Reset attribution](https://github.com/RadioFoundry/RadioFoundry/pull/1528) · [DM-36 mic metering fix](https://github.com/wc8mi/crucible/pull/375)

On the 0.10.0 tree at `4e7d83680`, the watchdog (126 checks), crash decoding and capture, UART idle (8 checks), IRQ stack and stall, and RF burst timing host suites passed. The owner-authorized timing and reset capture on a radio remains open.

### u165 · RF-B DMR receive gain and VHF FM squelch

Hold the DMR receive gain change for a Crucible comparison on the DM-32UV RF-B receiver identified by its boot probe. RadioFoundry #909 remains open at `501acb1b2`. The release table uses `B2FD` for that receiver and `B2F8` on the DM-36, where the higher setting was measured to overdrive the modem. Compare `B2FD`, `B2FE`, and `B2FF` across weak and strong signals before deciding on the DM-32UV-only change. [RadioFoundry gain proposal](https://github.com/RadioFoundry/RadioFoundry/pull/909) · [Reviewed analysis](https://github.com/wc8mi/crucible/pull/378#issuecomment-7473511575)

Hold the fork's FM curve for a separate measured VHF reception or gating problem. In the offline comparison, the final VHF curve kept the raw level-9 opening cutoff at 14 and moved the holding cutoff from 17 to 25. The level-5 opening cutoff moved from 26 to 43. A downstream trial also needs tone hold, scan, busy-channel lockout, and battery-saver checks, with UHF and AM on their current paths. [Fork VHF delta](https://github.com/donttellmeimcute/DM32-nxdn-p25/blob/1314b25dab1161c5ed7db1020845aa69dc67f85d/integration/current/dec05-radio-fixes.patch#L205-L228)

On `4e7d83680`, the FD6818, radio core (9,143 checks), and radio features (1,653 checks) host suites passed. The arithmetic probe compared the proposed map with the release scale. Signal, deviation, and false-open measurements still require an owner-authorized radio trial.

### u174 · YSF station identity and position

Keep Crucible's callsign selection, RID, equipment status, and frame layout for native YSF, WIRES-X, and the hotspot. The YSF builders, codeplug path, and hotspot payload paths at `f2bfc3e3e` match the analyzed tree. The fork changes Rem4 in several modes and assigns its location option to the existing Crucible APRS mute bit. Loading that saved bit in the fork made a stored position eligible for YSF transmit in a synthetic migration test. [Reviewed analysis](https://github.com/wc8mi/crucible/pull/378#issuecomment-7474803966) · [Fork overlay](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/bbe82114b1433deb6556cf19b04bab636f6af444)

Defer native YSF position sharing. A future port needs separate default-off consent, a consistent snapshot of permission and a usable fix for each accepted call, and gateway interoperability checks on an owner-approved bench. The release already expires stale GPS and host fixes periodically. The location setting would still need to disclose that receiving gateways can forward coordinates. [Periodic expiry fix](https://github.com/wc8mi/crucible/commit/9698aac99) · [Gateway forwarding](https://github.com/g4klx/YSFClients/blob/b709e418f21000ebbad0b9599ff0158a7b216137/YSFGateway/GPS.cpp#L248-L286)

On `f2bfc3e3e`, the YSF host suite passed 467 checks, the codeplug suite passed 34 vectors, and the MMDVM and both hotspot configurations passed offline.

### u175 · LCD transfer timing

Keep the stock `0x303` controller word, per-byte wait, and final wait before releasing the keypad pins. The release display and keypad paths at `f2bfc3e3e` match the analyzed tree. The fork's timing report used one DM-32UV and extrapolated from a large band transfer. Whole key-to-visible redraw and other panel revisions await measurement. The fork PR remains open at `dbb33c769`. [Reviewed analysis](https://github.com/wc8mi/crucible/pull/378#issuecomment-7474949640) · [Fork timing report](https://github.com/donttellmeimcute/DM32-nxdn-p25/pull/212)

Qualify one synchronous indexed writer with the overlapping #1439 work. The writer must consume the palette and framebuffer before returning and preserve the final bus wait. Test stock waits first on both full-width and safe-area transfers. Evaluate the zero software gap, controller word, and row-band scheduling separately. The owner bench needs panel integrity, final strobe and pin handoff, key and PTT latency, radio and audio timing, and watchdog margin before changing a default. [Shared writer proposal](https://github.com/RadioFoundry/RadioFoundry/pull/1439)

On `f2bfc3e3e`, the ST7789 and graphics host tests passed along with 4,872 UI flows. The same release tree passed the default and maximal DM-32UV and DM-36 builds and their stack checks. [Release matrix evidence](https://github.com/wc8mi/crucible/pull/399)

### u176 · C-SKY image, CDC buffers, and DMR storage

Keep the first-party C-SKY image at `20261011b`. RadioFoundry #1395 remains open and blocked at `01ed4aaa6`. The experimental native Linux arm64 image built the four default configurations for DB25-D PRO, DM-1801 Pro, DM-32UV, and DM-36, plus the three shipping C-SKY hotspot configurations, from archived candidate `0e9039c60`. All seven passed their stack checks. RT10 failed to compile because its menu references an unavailable Mic test screen. The same failure reproduced with native macOS GCC on release base `f2bfc3e3e`. Previous attempts at the pinned amd64 image under emulation hit compiler crashes. First-party publication and matching fixed-stamp artifacts on native amd64 and arm64 remain the qualification gates. Include every C-SKY board and the shipping variants once the baseline build is clean. [Reviewed analysis](https://github.com/wc8mi/crucible/pull/378#issuecomment-7475123975) · [Publication proposal](https://github.com/RadioFoundry/RadioFoundry/pull/1395)

Allow independent CDC buffer overrides and retain 512 bytes in each direction by default. The header accepts 64–32,768 bytes for RX and 1–32,768 bytes for TX. The compile fixture covered 12 accepted and eight rejected configurations. The DM-1701 normal image linked with a 256-byte RX buffer, the hotspot linked with a 1,024-byte TX buffer, and the USB-off image linked. Changing a shipped size still requires owner USB throughput and reconnect checks. [USB change and tests](https://github.com/wc8mi/crucible/pull/400)

Defer the expanded DMR TX ring overlay. The 380-byte softmodem state fits in the current 384-byte region. The upstream 418-byte allowance includes the queue indices and cached header. A selected larger modem must demonstrate bounds, queue ownership through STM32 failure rollback and stale calls, and a fresh DMR header after handoff on both platforms. The release base passed the CPS Fast, software modem, both modem platform, and MMDVM host suites. [Upstream storage change](https://github.com/RadioFoundry/RadioFoundry/pull/1442)

### u177 · RX telemetry, Last Heard, and speaker EQ

Keep the existing diagnostic views. All 14 normal and hotspot configurations checked on `ac3f02b6e` enable diagnostics, including both MD-UV380 power classes. The shared DM-32UV and DM-36 diagnostics report the raw RF readings and modem counters. In a synthetic test, the fork parser dropped Crucible's counter line because it expected a separate unlocked count. Gate any additive named telemetry on a reproduced support case with diagnostics disabled. Tier III stays off in these profiles. A future Tier III tap needs sample validity and age. The modem CRC status and the delivered header's software CRC check can describe different stages after combining. [Reviewed analysis](https://github.com/wc8mi/crucible/pull/378#issuecomment-7475333479) · [Fork collector](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/23fbc9923dd3bb6009bf4c7c92122aba2b4b78fb)

Skip the compact Last Heard overlay. Crucible's idle Home can show one prior call, and Recent retains the stored labels and reply IDs. The fork's first-token rule shortened the local label `Room7 Dispatch` to `Room7` and displayed only the numeric ID for `Rowan Smith`. A layout change needs a reproducible Crucible screen case and tests for portable calls, local names, and reply behavior. [Fork overlay](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/f342ebc7df464cff15419be6cc598f672f779e68)

Defer the digital speaker EQ. The fork's Flat path passed a bit-exact comparison, but setting both controls to +12 dB boosted 1 kHz by 6.10 dB and clipped 120 of 1,600 samples in a synthetic 300 Hz tone before receive level control. Its filter history also persisted into silence. A future speaker-only candidate needs headroom, a reset at stream and route transitions, Flat defaults, and a measured playout budget across supported decode paths. [Fork EQ](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/db3d9abc5cee724a8f94f1faf123b366cf59cb9d)

The `ac3f02b6e` tree passed the Tier III PDU and view tests, receive gain and settings host tests, and 4,872 UI flows. The parser, label, and EQ results used offline fixtures from the reviewed upstream overlays.

## Skip

| Change | Disposition |
| --- | --- |
| DM-32UV 500 mW and fast same-ID simplex parrot | Already shipped in Crucible. Check for regressions during the sync. [Crucible #348](https://github.com/wc8mi/crucible/pull/348), [RadioFoundry #1452](https://github.com/RadioFoundry/RadioFoundry/pull/1452), [#1275](https://github.com/RadioFoundry/RadioFoundry/pull/1275), [fork `9256c4530`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/9256c4530) |
| DM-36 offline CPS board catalog | Redundant with downstream board identification. [Fork `5d86423d4`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/5d86423d4) |
| Trunking and passive discovery | Skip standalone Tier III TX, NXDN Type-C, P25 trunking backup, and AUTO grants, mappings, and editor changes. [Fork `46a1338e4`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/46a1338e4), [`a0bae490e`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/a0bae490e), [`e76073eb0`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/e76073eb0), [`07e7b334d`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/07e7b334d), [`64855aacd`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/64855aacd), [`6a459d9fe`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/6a459d9fe) |
| Fork D-STAR TX EQ, CPS keys and PIN, and theme cloning | Leave these out of the sync scope. [Fork `da4d7d082`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/da4d7d082), [`d0ba4777d`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/d0ba4777d), [`31479366e`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/31479366e) |
| Rig control demo and upstream board port status | Let these come through the RadioFoundry merge where applicable. [RadioFoundry #1083](https://github.com/RadioFoundry/RadioFoundry/pull/1083), [#1462](https://github.com/RadioFoundry/RadioFoundry/pull/1462) |
| Fork YSF hotspot deviation changes | Keep Crucible's hotspot deviation policy. [Fork `cb302f905`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/cb302f905), [`f95ac5d0b`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/f95ac5d0b), [`aad38e351`](https://github.com/donttellmeimcute/DM32-nxdn-p25/commit/aad38e351) |
| MD-UV380 wider TX | Leave this proposal out pending measurements. [RadioFoundry #1539, open](https://github.com/RadioFoundry/RadioFoundry/pull/1539) |

## Review checkpoints

- [x] Confirm the source snapshots and recheck the RadioFoundry candidate PRs. RadioFoundry main remained at `a4b7d594f`. Fifteen further fork commits landed after the detailed review tip. The collector and both overlays reviewed under u177 kept the same file contents. [Reviewed fork tip to latest check](https://github.com/donttellmeimcute/DM32-nxdn-p25/compare/1294d99caac8c487b2aa6876a03a0cfa536a5ad4...0e9d40d5cba03ad2701903e884cd1584ade4031d)
- [x] Split and independently review the selected Critical fixes, preserve source notices, and credit imported code.
- [x] Verify the debug-link numbering, feature-off responses, and host readers offline. The physical wire and HTTP checks also passed under u163.
- [x] Record the reviewed Maybe dispositions. The Skip table remains as reviewed.
- [x] Carry the landed 0.9.1 fixes and run the offline release checks. The `ac3f02b6e` release tree matches the tested head of #400. It passed 251 host suites, 91 codeplug checks, 1,348 flasher tests, and 134 firmware configurations on the six shipped boards. [Integrated release checks](https://github.com/wc8mi/crucible/pull/400)
- [x] Release 0.10.0 from the integrated tree. The local gate passed 140 firmware configurations across six boards,
  253 host suites, 91 codeplug cases, and 1,358 browser flasher tests. The FM and digital mic gain change passed independent review.
  [Release integration #417](https://github.com/wc8mi/crucible/pull/417) · [Microphone change #416](https://github.com/wc8mi/crucible/pull/416)
- [ ] Record owner results for the open bench, browser, and radio checks above. The DTMF, WebUSB, and Talkaround/Reverse changes shipped with these checks open.
- [ ] Forward-merge the reviewed sync into 0.11.0, then into 0.12.0.
