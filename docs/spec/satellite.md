<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 David Behnke -->

# Satellite Tracking

Satellite tracking predicts a selected satellite's position and visible passes, and can continuously compensate its
configured uplink and downlink frequencies for Doppler shift. It is an optional radio feature. It does not start a
transmission, change the radio's supported bands, or bypass a channel's transmit restrictions.

## 1. Inputs and ownership

Tracking needs three independent inputs:

| Input | Requirements |
|---|---|
| Orbital elements | A valid, paired two-line element set (TLE) and its epoch. Reject malformed or incomplete sets. The element epoch and current UTC determine whether the prediction is usable. |
| Observer location | Latitude, longitude and altitude from the selected position source; an unknown altitude counts as 0 m. A missing or stale position stops pass and Doppler updates; fixed position is usable when selected. |
| Current time | Valid UTC from the clock ([clock.md](clock.md)): a GPS or computer fix, a time typed in Settings or the board's real-time clock. Without `CONFIG_CLOCK`, a fresh GPS or computer time only. A local monotonic tick may schedule work but is not a substitute for UTC in orbit propagation. |

Satellite calculations are pure, bounded work: they take a TLE, observer state and UTC instant, then return a result.
They do not read board registers, access settings storage, wait, or tune hardware. Position remains owned by
`core/position`; the radio state machine remains the only owner of an applied channel tune. Satellite tracking supplies
frequency targets to that state machine. `core/satellite/service.c` coordinates tracking requests, pass scans and the
pass list without RTOS or radio-state-machine dependencies. The radio task supplies current radio context and applies the
service's updates. `core/satellite/store.c` owns persistent TLE storage; debug-link commands adapt its transfer API.

Use the lightweight Keplerian model implemented by `core/satellite/orbit.c`: interpret the TLE mean elements as an
elliptic orbit, integrate the line-1 mean-motion derivative, solve Kepler's equation with a bounded Newton iteration,
and apply secular J2 rates to the ascending node and argument of perigee. Rotate the state to Earth-fixed coordinates
using Greenwich sidereal time, then calculate observer-relative azimuth, elevation, range and range rate. This is an
approximation, not SGP4/SDP4: it omits periodic perturbations and detailed atmospheric drag, and its pass and Doppler
estimates can drift from a standards-based ephemeris, particularly as the TLE ages. Tests verify the model's orbital
invariants and cross-check positions against published SGP4 vectors at 1, 3 and 7 days. Propagation retains the
fractional second of the TLE epoch even though the radio clock supplies whole UTC seconds. Do not treat TLE elements as
long-term orbital constants: expose their epoch and reject or mark stale elements outside the supported age. Builds and
the radio do not fetch or embed TLE data. Load selected records into the radio's flash store with
`tools/satellite_tle.py sync` or the site's Satellite TLE Update page.

Firmware propagation uses integer fixed-point arithmetic, CORDIC trigonometry and integer roots. Keep double-precision
math, libm calls and 64-bit division out of the firmware path.

## 2. Satellite and pass results

For a selected satellite and UTC instant, the calculation reports its topocentric azimuth, elevation, range and range
rate. The range rate is measured in the Earth-fixed frame, including the observer's motion from Earth's rotation.
Elevation at or above the local geometric horizon is visible. A pass has an acquisition of signal (AOS), loss of
signal (LOS), maximum elevation and the time of maximum elevation. Prediction is bounded to a 24-hour horizon and
retains only the earliest current or upcoming pass. It stops sampling at that pass's LOS; after LOS, tracking starts a
new search for the next pass. The retained pass includes at most 16 packed azimuth/elevation samples for its sky path.

Pass prediction may be spread across service iterations so a long forecast cannot block radio, input or UI work. The
pass-list scan performs one orbit initialization or propagation sample per radio tick, with the interval measured from
completion so a slow propagation step cannot trigger a catch-up burst. A partial prediction is publishable
as soon as the first pass is found, and its path grows as samples arrive. If inputs
change, the result must be invalidated or restarted; small GPS variations do not count as an observer change, while a
movement of about 500 m horizontally or 100 m vertically restarts the forecast. Results from different TLE epochs or
observer locations must not be mixed. A pass already in progress is represented as visible now; propagation looks back up to 30 minutes to recover
its AOS when available. The UI reports countdowns to AOS and LOS and plots the retained pass on a north-up polar sky
plot, with elevation mapped from the horizon at the rim to the zenith at the center. In the free corner below and left
of the plot, the current elevation shows in whole degrees, in the largest font that keeps clear of the plot, under a
small "Elev" label where that fits. On 128x64 displays, the plot is too short under the text, so it takes the right of
the screen from the title to the bottom edge. The text rows (RX and TX without the unit, the AOS and LOS countdowns)
keep to its left, over the current elevation in whole degrees in a large font. 128x64 displays have no key hint; the
keys are the same as on other displays. While the pass is still predicted, the plot is
empty, the countdowns read `--` and no elevation shows. AOS and LOS endpoints are interpolated to the horizon, and
adjacent projected samples are smoothly connected across azimuth wrap. On the compact plot, a 7x7 diamond with a
center dot marks the live position. A one-pixel gap separates it from the projected path, grid, and horizon.

While the satellite is down, the coming pass's maximum takes the place of the current elevation
(`satellite_elevation` in `core/ui/ui_satellite.c`). It is the retained pass's own maximum
(`radio_satellite_view_t.maximum_elevation_tenths`), rounded as in the pass list, dimmed, and never without its label
"Max": above the number, or before it on 128x64 displays.

| State | Number shown |
|---|---|
| Tracking status `BELOW_HORIZON`, the next pass wholly predicted and not begun | "Max" and that pass's maximum, dimmed |
| Tracking status `VISIBLE` (from 0° up, until under -1°), or past the predicted AOS | The elevation now: in the text color while up, dimmed otherwise |
| `BELOW_HORIZON`, the LOS not predicted yet or past the 24-hour forecast | The elevation now, negative and dimmed: the pass's top is not known |
| No pass predicted yet, no pass in 24 hours, the pass just ended, no position, UTC or fresh TLE | None |

LOS drops the retained pass before the search for the next one starts, and a pass past its AOS is never a coming one,
so an ended pass's maximum never shows as the next one's.

The radio task allocates its satellite service workspace from the RTOS heap at startup and retains it while running.
Allocation failure triggers the normal RTOS assertion. The task-stack hardware test checks the heap's minimum free
space; this must be measured with the feature enabled as well as disabled.

Once the pass path is predicted, retain that arc for the pass. While the satellite is visible, update only its live
position marker; do not restart the path for observer-position drift. Resume prediction after the pass ends so the next
upcoming arc can be shown.

Each opening of the pass list starts a new scan, unless one is running or a satellite is tracked (the scan would take
the tracking session's record workspace; the open then starts none). Returning from a satellite details screen does
not open the list again, so it keeps its results. The list is what the last completed scan found: each pass is kept as
its AOS offset from that scan's UTC snapshot and its duration to LOS (`satellite_service_pass_t`, 8 bytes, one per
installed record). It is read as of now (`satellite_service_list_count`, `satellite_service_list_pass`): a pass shows
as visible from its AOS and leaves the list at its LOS. A scan builds its own results and replaces the list only when
it completes, so the last list stays shown, corrected to now, while the next scan runs; a scan stopped before it
completes (tracking starts, or the request is withdrawn) leaves the last list as the result. A change of the TLE store
drops the list, since its record indexes refer to the old store. A satellite's pass after the one listed is found only
by a new scan.

The scan takes one propagation sample per service tick (10 ms after the previous step), one satellite at a time,
until it finds the satellite's next pass within the 24-hour horizon. Host counts over 96 start times for three
amateur orbits gave a mean of 120 to 270 samples per satellite and a maximum near 800 (1440 for a satellite without a
pass in the horizon): about 1 to 3 s per satellite plus the propagation time, so a full store of 18 takes tens of
seconds.

## 3. Doppler compensation

Let range rate `v` be positive when the satellite is moving away from the observer, in meters per second, and let `c`
be the speed of light. For nominal downlink `f_rx` and uplink `f_tx`, the radio targets are:

$$
f_{rx,target} = f_{rx}(1 - v/c), \qquad
f_{tx,target} = f_{tx}(1 + v/c).
$$

Approaching motion therefore raises the received downlink target and lowers the transmitted uplink target; receding
motion does the reverse. Calculate both from the configured nominal frequencies on every update. Never apply a new
correction to an already corrected frequency. Round only at the radio's supported tuning resolution, and retain enough
precision before rounding to avoid a direction-dependent bias.

The receive and transmit nominal frequencies are independent. Apply the correction separately to each, including when
they are in different bands. A missing or zero frequency disables correction for that side. The displayed nominal
frequency and applied frequency should remain distinguishable, with the current signed offset and the current Doppler-
adjusted RX/TX frequencies available to the user.

## 4. Tracking behavior and radio safety

Tracking is an explicit user-selected mode for one satellite. Its nominal RX/TX frequencies and optional TX CTCSS come
from the persisted catalog-ID frequency profile, independently of the selected VFO or codeplug channel. IDs without a
stored profile cannot start tracking; do not substitute the selected channel's frequencies. No tracked satellite is
digital: tracking temporarily selects FM mode and 12.5 kHz bandwidth from any channel or VFO mode (DMR, P25, NXDN, YSF,
M17), so RX, TX and PTT are FM for the session, then restores the prior radio settings when stopped. Optional channel
synchronization only creates editable codeplug entries; those entries are not used by runtime tracking. While enabled,
update the orbital state and frequency targets at a bounded cadence (nominally once per second). Do not retune the receiver
for changes smaller than a deadband chosen to avoid audible interruptions and repeated synthesizer programming; the
deadband must not be smaller than the board's effective frequency step. Continue calculating and publishing Doppler
targets while PTT is held or a transmission is active, but keep the applied transmit frequency fixed for that
transmission. Apply the newest valid target as soon as the transmitter is off. The radio HAL has no operation for
changing TX frequency while keyed, so do not call the initial TX setup again mid-call.

Every receive retune restarts the board's receiver (its RF chip goes idle and back to receive, or its synthesizers are
programmed again) and the core's squelch, which the speaker plays as a click. The transmit frequency costs no retune:
the board gets it at key-up. So the two sides have separate deadbands (`core/radio/radio_sm.c`):

| Deadband | Value | Why |
|---|---|---|
| Receive | 1 kHz | Narrow FM tolerates it: 1 kHz is 40 % of the 2.5 kHz deviation and inside the 12.5 kHz channel filter, about the error of a 2.5 ppm reference at 435 MHz. The fastest Doppler rate, at TCA of a high pass, is about f·v²/(c·d): with v = 7.3 km/s and d = 600 km, about 130 Hz/s at 435 MHz and 45 Hz/s at 145 MHz. That is one retune every 8 s or more on 70 cm (every 20 s or more on 2 m) at the fastest point, and about 20 (70 cm) or 7 (2 m) in a whole pass, against one a second with a 10 Hz deadband |
| Transmit | 10 Hz | Applied only between transmissions, with no retune: a new uplink frequency alone does not call the receive set-up |

Both values are well above every board's frequency step (tens of Hz at most). The receiver moves to the exact target
when the difference reaches the deadband, so the offset left stays under 1 kHz.

The receiver follows the Doppler only from AOS to LOS (tracking status `VISIBLE`). Before AOS and after LOS there is
nothing to hear, so the downlink stays on its nominal frequency: no receive retune while the radio waits for a pass,
one retune at AOS onto the Doppler target (about 10 kHz on 70 cm, under the pass squelch) and one back at LOS. The
transmit side follows the target all the time, as above. After every receive retune of the session the squelch
ignores the noise readings for 50 ms (`RADIO_SAT_RETUNE_SETTLE_MS`, as a scan stop's settle): a reading just after a
retune is not the new frequency's yet, and one quiet reading would open the squelch on noise. The settle neither
opens a closed squelch nor teaches the noise floor; a squelch open before the retune (the pass playing) reopens at once.

Tracking status turns `VISIBLE` at 0° elevation and back to `BELOW_HORIZON` only under -1° (1° of hysteresis), so a
pass that grazes the horizon doesn't flicker AOS and LOS.

Every target still passes through the normal radio state machine and board band/range validation. A target rejected by
those checks is not applied. Tracking must not undo a transmit inhibit or other channel safety rule. When tracking is
stopped, the selected channel changes, or required inputs become invalid, remove the tracking override and restore the
channel's ordinary frequencies. Do not retain an old Doppler correction as a new nominal frequency.

Frequency profiles are accepted only when their RX and TX frequencies are supported by the board. The CLI and site
TLE installers read the radio's reported bands before writing and explain when a single-band radio cannot use the
selected profiles. `tools/satellite_tle.py sync` can install TLE data without frequency profiles for pass prediction.

A profile with TX 0 is **listen only**: an SSTV or telemetry downlink, a satellite whose receiver failed, or one whose
uplink is outside every band the radio transmits on. Its tone must be 0, and only its RX frequency is checked against
the board's bands. Tracking it tunes the Doppler-corrected downlink and no transmit frequency, and PTT is refused as
receive only (`TXDENY_RX_ONLY`) for the whole session, whatever the selected channel allows. The detail screen shows TX
as "RX only".

No valid TLE, expired TLE, invalid UTC, stale observer position, non-finite calculation or out-of-range target means no
automatic retune. The user-visible state should distinguish unavailable tracking from a valid pass below the horizon.
Reacquiring valid inputs may resume tracking only while the same satellite and frequency pair remain selected.

### Pass squelch

A satellite signal fades and flutters through a pass, and a level squelch chops it. While a tracked satellite is up
(tracking status `VISIBLE`, AOS to LOS) on the tracked channel, the FM squelch uses the Pass squelch setting instead of
the radio's own level.

| Setting | Stored (`settings_t.sat_squelch`) | During a pass |
|---|---|---|
| Open (default) | 0 | Squelch open: the receiver plays all the time, as with Monitor held |
| 1 to 9 | 1 to 9 | That squelch level |
| Normal | 10 | The radio's own squelch, as outside a pass |

- The override is applied in one place, the radio core's effective squelch for the FM open and close decision. The
  radio's own level (`view.squelch`, the one the screens show) is not changed. Monitor still opens the squelch as usual.
- A squelch change by the user during the pass (the squelch keys, or Default squelch) hands the squelch back to the
  user's level for the rest of that pass. LOS and every end of the session (stop, another satellite, a channel or VFO
  change) clear this, so the next pass starts on the setting again.
- A change of the setting applies at once, also to a pass under way. It goes to the radio core as its own request
  (`RREQ_SATELLITE_SQUELCH`), not as a settings reload: a reload reads the channel again, which ends the tracking
  session.
- With the satellite down the radio waits quiet for the pass: before AOS, after LOS, and while tracking is unavailable
  (no GPS fix, an old TLE, a frequency out of band), since then the pass squelch can never open on its own. The
  radio's own squelch applies, except that an Open squelch (a channel whose own squelch is Open, or the radio's at 0)
  is the default level (`RADIO_SQUELCH_DEFAULT`). A squelch the user sets during the session (the squelch keys on a
  channel or the VFO, or Default squelch) is theirs, Open included; one set before the session is not. Monitor still
  opens the squelch any time.
- The wait also sets an RX tone: CTCSS 254.1 Hz (`RADIO_SAT_WAIT_TONE_TENTHS`), which no satellite and next to no ground
  station sends. The receiver's tone decoder then keeps any carrier and any noise under a low squelch's line muted until
  AOS (0.8.2; on v0.8.1 a radio gave a squelch burst now and then while it waited). AOS drops the tone
  (carrier squelch for the pass), LOS sets it again, and the end of the session (stop, another channel or VFO) restores
  the channel's own RX tone. The TX tone (the uplink's, 67.0 Hz on most FM satellites) is never changed. A tone change
  retunes (`tune`), so a squelch level waits out the retune's settle at AOS; the VFO's saved channel never takes the
  tone. Home shows it as `R254.1` in the warning color while the radio waits. With tracking unavailable (no GPS fix,
  no TLE) the tone stays on through a real pass too: Monitor is the way to hear it.
- With tracking off (the session ended), the radio's own squelch applies, as it was before the session.
- The level in force is in `radio_view_t.sq_force` (with `sq_wait` for the wait before AOS), so the screens show it in
  place of the radio's own: Home's `SQ` chip and the Quick TX squelch tile, in the warning color, with an up arrow
  (as the AOS countdown's) while it is the wait.
- Debug link view keys: `satellite.squelch`, the level in force (0 open to 9), or `none` when the radio's own squelch
  applies; `satellite.squelch_wait` 1 when that level is the wait for AOS.

### Screen during a pass

While a tracked satellite is up (tracking status `VISIBLE`, AOS to LOS) on the tracked channel, the backlight stays at
full brightness, whatever the squelch does. The radio core sets `radio_view_t.sat_pass` in that window, the same one
the pass squelch uses, and `radio_view_wakes()` returns true while it is set, so the UI keeps the light up through its
usual wake path on any screen. Before AOS, after LOS and once the session ends (stop, another channel or VFO), the
Display settings' dim and off time-outs run again from the last wake.

There is no setting. The window is bounded (a pass lasts minutes, and only while the user tracks a satellite), the
backlight costs little against the receiver and the speaker that run through it, and a dark screen mid-pass loses the
sky plot and the LOS countdown, which are what tracking is for.

## 5. User-facing behavior

Tools > Satellite first predicts passes for every locally installed TLE using one current GPS position and UTC
snapshot. The list is ordered by AOS, shows time to AOS in hours and minutes (`H:MM`) and maximum elevation, and
reports prediction progress. A missing position or valid UTC leaves the list unavailable instead of using stale
inputs: the scan ends as `NO_POSITION` (checked first) or `NO_TIME`, and the list row says which and opens Fixed
position or Date & time ([clock.md](clock.md#user-interface)). While in either state the list asks for a scan every
2 s, so it fills in once the input appears; a position without altitude counts as 0 m ([position.md](position.md)). Its AOS countdown updates as time passes from the scan's UTC snapshot. The pass list shows the age of the oldest
stored TLE when UTC is available, updates it as time passes, and warns once per inventory generation when it reaches
14 days. TLEs fetched together can have different epochs. When prediction completes with passes, the first pass is
focused; returning from details preserves the selected row while the results remain available. While a new prediction
runs over an earlier list, a Predicting passes row with its progress sits above that list, which stays selectable;
the focused pass keeps the focus when the row appears and when the new list replaces it. Selecting a pass persists its record,
starts tracking, and opens that satellite's detail screen with Doppler offsets, pass countdowns (`↑ in` to
AOS and `↓ in` to LOS) and the sky path. Countdown minutes round up while time remains. The detail screen's pass data
continues updating in bounded service steps. The rise countdown is left-aligned and the set countdown is right-aligned.
When the satellite is visible, the rise countdown shows `Now` in the normal text style.
The tracking status row is reserved for unavailable or inactive tracking. The nominal RX/TX pair and optional TX tone come from the selected
satellite's persisted catalog profile. An active session keeps those nominal
values even as Doppler targets
change. While PTT is held, the detail screen shows the applied TX frequency during on-air transmission and otherwise
continues to show the live Doppler target; the newest target is applied when transmission ends.
While tracking SO-50, a long press of OK on its detail screen explicitly sends the 74.4 Hz CTCSS timer-arm signal for
two seconds. The radio uses its normal transmit checks and the active Doppler-adjusted uplink. The action does not
change the profile's normal 67.0 Hz tone, and PTT release never starts an arm transmission.
The store derives the arm capability from the catalog ID when it validates a TLE; the UI uses that capability rather
than identifying the satellite by name or number. This does not change the stored TLE format.

### Mode and power

The session runs the channel as a plain FM channel: FM, 12.5 kHz, the satellite's tones, and record kind none. A
channel whose record has a kind (P25, NXDN, YSF, M17, DMR with AES) would otherwise read as parked under FM: the
squelch never opens, the speaker stays off and PTT is refused. The session transmits at the board's top power level
(`board.power_count - 1`), as a temporary level. A power key changes it for the rest of the session, through LOS.
Leaving restores exactly what was there before: mode, record kind, bandwidth, tones, frequencies and power, a
temporary power level from before the session included, and in the VFO its own level. `radioCoreTest` checks each
mode from a channel with its record kind, that the downlink opens the squelch, and the power cases
(`test_satellite_from_digital`, `test_satellite_power`).

While the session runs on the channel on view, `radio_view_t.sat_session` is set and `sat_index` names the tracked
record. The screens show that record's name in place of the channel's (`ui_channel_name`): Home, Large text, the
selected dual watch pane and the Quick title. A channel named for another mode no longer reads as that mode running.
`uiFlowTestSatellite` checks each place.

The TX field gives the uplink itself, not its offset from the downlink (a 290 MHz "split" read as a fault, u128):
Home's frequency line shows the downlink, then the arrow PTT uses and the uplink (`144.9988 →435.0036`), and the
Quick **TX freq** value is the uplink to the kHz (`435.004`; a tile has no room for the 10 Hz digits). Outside a
session both show the offset as before (`sb_split`).

### Scan and dual watch

A scan moves the receiver, so the service refuses a channel while one runs. A Track request first calls
`radio_sm_satellite_prepare` (`radio_task.c`): a running zone or VFO scan stops, where the scan key would stop it, and
is not started again; dual watch pauses on its selected channel, with its pair, selection and each channel's changes
kept, and resumes when the session ends (Back, OK or tracking stopped) or at once when the request is refused. While
paused, `radio_view_t.sat_dual_paused` is set and the UI's dual watch does not start the watch again. A channel change
during the session ends the session where the user went, and the UI's dual watch decides from there.

The request's reply is `radio_satellite_tracking_view_t.notice`, counted by `notice_seq`. The UI shows one toast per
reply: "Scan stopped for tracking", "Dual watch paused", or "Satellite unavailable" when the service refuses the request
(a hotspot, a missing profile).

Manual channel and VFO operation remain unchanged when tracking is off. Leaving the Satellite detail screen stops
tracking and restores the prior channel or VFO frequencies, mode, bandwidth and tones. A temporary screen above it,
such as the TLE editor or Quick settings, does not stop tracking. OK on the active satellite also stops tracking. A key set to
Satellite (`KEYFN_SATELLITE`, `ui.md` 3.1) goes back down to the detail screen while it is on the stack, and on a
satellite screen goes Home, which stops tracking as long Back does.
Restoration waits until an active transmission ends. Starting another satellite replaces the previous tracking session.
Changing channel/VFO context, starting a scan or hotspot mode during the session, or losing required inputs stops
the session.

Press **#** on a selected satellite's detail screen to replace its orbital elements on the radio. Enter line 1 and
line 2 as separate exact 69-character fields with the keypad editor. The catalog ID and name stay unchanged. The radio
checks line format, catalog identity, epoch and checksums, then writes a new complete inventory generation; an
incomplete or invalid pair leaves the installed record unchanged. Manual entry does not require a computer or debug
link. Editing is a full-line replacement, not an in-place cursor edit.

## 6. PC TLE workflow

Orbital data is gathered and curated on a PC, not downloaded by the radio. The host utility is `tools/satellite_tle.py`.
It accepts an explicit selection of satellites by stable catalog ID, with optional provider groups used only to help
find candidates. A group download must not silently install every returned satellite.

The catalog view includes the AMSAT daily amateur-satellite bulletin at
`https://www.amsat.org/tle/daily-bulletin.txt` and the ARISS ISS feed at `https://live.ariss.org/iss.txt`. The PC tool
also supports CelesTrak's public GP endpoint, `https://celestrak.org/NORAD/elements/gp.php`, queried with
`CATNR=<comma-separated catalog IDs>&FORMAT=TLE`. Provider URLs are configurable but must use HTTPS, including after
redirects. Catalog browsing is separate from installation: the user selects catalog IDs, and a response or group is
never installed wholesale. For ID-based provider requests, the returned ID set must exactly match the selection.

The site Tools page links to a standalone Satellite TLE page. It lists IDs in the curated FM frequency catalog and
allows up to 18 profiles; before a push it reads the radio's own limit from `INFO` and refuses a larger selection.
Non-FM TLE objects are omitted. The Load
latest TLEs button fetches two lists at once through same-origin site endpoints: the AMSAT daily bulletin
(`/api/amsat-tle`) and PE0SAT's amateur list, `http://tle.pe0sat.nl/kepler/amateur.txt` (`/api/pe0sat-tle`; PE0SAT serves
plain HTTP only). It merges them per catalog ID: the lines with the newest epoch win, AMSAT's on a tie, and the name
comes from AMSAT when AMSAT has the ID. Each box shows the TLE's age and the list it came from. If one list fails, the
other is used and the status says so; if both fail, the status gives both reasons. The bundle's provider is the page's
own HTTPS URL, since the page assembled the data; a plain HTTP preview names the AMSAT bulletin. Checked boxes are
kept in the browser's local storage for the next visit. In a loaded list, a catalog ID repeated
with identical lines keeps the first record. An ID repeated with different lines is left out, and a selected one is
then reported missing. An Alpha-5 record (a letter, then four digits) reads as its six-digit catalog number, 100000
to 339999 (section 6). A listen-only profile's box says "listen only, no TX" in the warning color. A box shows the page's name for the satellite and adds the list's name when it is another one
(PE0SAT uses launch names such as LAPAN-A2 for IO-86); search matches either name or the catalog ID. Browse remains available for another local
source. After an online load, the page fetches both lists again without caching before each radio push or bundle
download. A failed refresh stops the operation; a local file is used as supplied. Checked selections persist across
searches. The daily TLE bulletin itself contains no frequency data. The page validates selected IDs, checksums, orbital
fields and age, then creates a schema-v3 bundle or
pushes TLE and frequency data over Web Serial/WebUSB. It verifies the installed IDs and epochs against the selected
TLEs before reporting success, including when a selected ID was already installed. A direct browser connection requires a supported browser and a
secure context (HTTPS or localhost). TLE IDs and profile IDs must match exactly. `tools/satellite_tle.py install`
supports the same schema-v3 bundle. Unselected installed TLEs disappear from the radio's satellite-tracking inventory.
After a verified install or update, the web flasher offers the page when the reported or installed image's feature
list includes `SATELLITE_TLE`; it does not send a separate satellite capability command.

The commands `catalog --source amsat|ariss` browse a provider, `sync --source amsat|ariss --id <catalog ID>` fetches
and installs only the selected IDs, and `read` queries the radio's installed inventory. When no IDs are supplied to
`sync` in an interactive terminal, the tool displays the catalog and prompts for an explicit list. Non-interactive
sync requires `--id` values.

An offline bundle is UTF-8 JSON with a provider URL, an ISO-8601 UTC `fetched_at`, and a `records` array. Schema v1
contains records only and remains installable. Schema v2 also contains `profile_ids`, an ordered set of 1-18 IDs from
the firmware's built-in frequency-profile catalog. Schema v3 contains `profile_ids` and a matching `profiles` array
with `catalog_id`, `rx_hz`, `tx_hz` (0 for listen only), and `tx_tone_tenths`. Each record has `catalog_id` (integer,
1 to 339999), `name`, `line1`, and
`line2`. The bundle contains no other radio mode settings. The default accepted TLE age is 30 days at the time of validation; the utility allows a
caller-selected limit. Older elements are shown and require explicit acceptance (or the command is cancelled); a
future epoch more than one day ahead of the PC's UTC clock is invalid.

TLE text is exactly the two 69-character lines, without line endings. The catalog-ID columns (3-7) hold five digits,
or Alpha-5 past 99999: a letter for the leading two digits (A = 10 to Z = 33, skipping I and O), then four digits, so
`A1101` is 101101 and `Z9999` is 339999. The TLE checksum counts the letter as 0. Validation checks the standard line
number, catalog-ID columns, checksum column, epoch syntax and calendar day, and finite/ranged orbital fields used by propagation.
Every entry is validated before any install begins. Duplicate IDs, malformed entries, or a provider response that
omits or adds an ID reject the complete batch.

Install uses debug-link command `0x26` (`SATELLITE`) and is available only when capability operation `INFO` succeeds.
Protocol v9 adds `PROFILE_SET_CHUNK=14` and `CLOCK_SET=15` to the operations: `INFO=0`, `LIST=1`, `BEGIN=2`, `DATA=3`,
`COMMIT=4`, `ABORT=5`, `SYNC_CHANNELS=6`, `PROFILE_GET=7`, `PROFILE_SET=8`, `REPLACE_BEGIN=9`,
`PROFILE_STAGE=10`, `PROFILE_VALUES_GET=11`, `PROFILE_STAGE_CHUNK=12`, `SYNC_CHANNELS_STATUS=13`,
`PROFILE_SET_CHUNK=14` and `CLOCK_SET=15`. `INFO` reports protocol version, record capacity (`18`), installed count and profile capacity
(`18`) as `u8, u16, u16, u8`. Protocol v8 and older send the first three fields only and keep 10 profiles; a host
checks a selection against both capacities before it starts a transfer. `INFO` is unavailable when the feature is
off or the board has no valid dedicated satellite-data flash area. `LIST` takes a start index `u16` and returns
a count `u8`, then that many `(catalog ID u32, epoch Unix seconds u32)` pairs. The radio advertises a capacity of
18 records. `BEGIN` takes record count `u16`,
serialized byte count `u16`, and CRC-32 `u32`; it returns a transaction ID `u16`. Records are serialized in ascending
catalog-ID order as catalog ID `u32`, UTF-8 name length `u8`, name bytes (1-48 bytes), and the two exact 69-byte TLE
lines. The maximum serialized set is 3,438 bytes. `REPLACE_BEGIN` has the same payload and reply as `BEGIN`; its
committed records become the complete TLE inventory instead of being merged with the old inventory. `DATA` takes transaction ID `u16`, byte offset `u16`, then up to 59 data bytes; the reply is the next expected
offset `u16`. `COMMIT` takes transaction ID `u16` and expected CRC-32 `u32`. These requests fit the debug link's
64-byte request payload limit. `PROFILE_STAGE=10` takes a transaction ID `u16`, profile count `u8`, then up to four
14-byte records `(catalog ID u32, RX Hz u32, TX Hz u32, tone tenths u16)` and is valid only during replacement. This
protocol-v5 operation remains supported. `PROFILE_VALUES_GET=11` returns the complete table in the same record format.
Protocol v6 adds `PROFILE_STAGE_CHUNK=12`: transaction ID `u16`, total profile count `u8`, starting index `u8`, chunk
count `u8`, then up to four profile records. Chunks must be consecutive and together contain exactly the replacement
inventory's profiles. The profile IDs must exactly match the staged TLE IDs; commit refuses an incomplete set.
Protocol v8 accepts six-digit catalog numbers (100000 to 339999, Alpha-5 TLEs) in records and profiles, listen-only
profiles (TX 0, section 4), and the longer built-in profile table. Older firmware refuses all three, so the site and
the PC utility check the version first and ask for a firmware update instead of starting a transfer.
The radio stores the inventory and profiles in three 4 KB erase sectors (12 KB total): one active
generation, one incoming transaction and one commit target. The satellite area is carved from the existing update
scratch allocation only when `CONFIG_SATELLITE_TLE` is enabled; it reduces TFTP/CPS-fast staging by 12 KB. `BEGIN`
merges selected records with the current set; `REPLACE_BEGIN` atomically removes every omitted record. A disconnect or
failed operation is followed by `ABORT` when possible. After commit, the host re-queries capability, enumerates every
inventory page and compares the complete ID/epoch map with the expected result.
The `read` operation treats the radio inventory as authoritative and remembers names/epochs locally by chip UID (or the selected
port if no UID is available). It can show the last synced list on a later read without contacting a provider. A cached
name is shown only when its catalog ID and epoch still match the radio; changed or unknown entries are not assigned
guessed names.
`ABORT` takes a transaction ID `u16` and discards an uncommitted batch. Firmware continues to support protocol-v2
additive TLE transfers for older clients. Schema-v2 replacement bundles require protocol v4. Schema-v3 bundles require protocol v5 and
stage TLEs and frequency values before one commit; protocol v5 supports up to four selected profiles, while protocol
v6 to v8 support ten and protocol v9 eighteen. The host reads both back before reporting success. The standalone
`profiles` command requires protocol v3 or newer. `PROFILE_GET` returns up to 18 catalog IDs and `PROFILE_SET` accepts
up to 15 IDs from the built-in catalog for the legacy profile-only workflow, the most one 64-byte request holds.
`PROFILE_SET_CHUNK=14` (protocol v9) sends a longer list: total count `u8`, starting index `u8`, chunk count `u8`,
then up to 15 IDs `u32`. Chunks start at index 0 and follow each other with no gap; a gap is refused and drops the
partial list. The radio applies the list only with its last chunk, and keeps the old list if the new one is refused.
`CLOCK_SET=15` (protocol v9) takes UTC seconds `u32` and sets the UTC clock as a computer time (`HOST`,
[clock.md](clock.md)). It answers `DL_ST_REFUSED` for a time the clock refuses, and `DL_ST_UNAVAILABLE` in a build
without `CONFIG_CLOCK`; it needs no satellite area. The PC utility and the web page send it before `REPLACE_BEGIN` on a
protocol v9 radio, so a radio without a GPS fix predicts passes at once; either refusal leaves the push going. The PC utility uses replacement for every install
and sync, including schema-v1 bundles, and requires protocol v4 or later. PC TLE synchronization does not invoke
`SYNC_CHANNELS` and does not create, modify, or remove codeplug zones or channels. The separate `SYNC_CHANNELS`
operation remains explicit and is not part of PC install. Removing a TLE from the satellite inventory removes it from
the tracking list without changing user channel data. The persistent satellite-bank format remains independently
versioned.

The separate `SYNC_CHANNELS` operation, when explicitly requested, queues work on the housekeeping task and returns
`BUSY` if another storage job is active. Poll `SYNC_CHANNELS_STATUS` for `IDLE=0`, `RUNNING=1`, `COMPLETE=2`, or
`FAILED=3`. It ensures a `Satellites` codeplug zone contains one channel for each installed TLE, reusing an existing
same-name channel when possible. A missing channel is created from the current channel profile with its name set to the
TLE name (truncated to the codeplug's 16-character limit), FM mode, transmit enabled, and the radio's default power level
(`CODEPLUG_POWER_DEFAULT`, as a new VFO gets), not the current channel's. For satellites in the
radio's built-in frequency table, the new channel uses the listed downlink for receive, uplink for transmit, and
listed uplink CTCSS tone; a listen-only profile makes a receive-only channel with TX set to the downlink. Other new
channels copy the current channel's frequencies. Existing channel frequencies, tones, power and other settings are
not overwritten. PC installs do not request this operation. The frequency table (`core/satellite/frequency.c`) is a
snapshot updated November 27, 2026: FM voice satellites from AMSAT's status page, plus listen-only SSTV and telemetry
downlinks. Operating status can change, so check AMSAT's live page before transmitting. SO-50 requires a 2-second 74.4 Hz CTCSS transmission to arm its timer before use; its normal uplink tone
is 67.0 Hz.

The radio's dedicated `hal_flash_map_t.satellite_*` area is separate from the codeplug and reserved from update
staging. It uses three
4 KiB sectors: the active snapshot, the incoming transfer and the next committed snapshot. Each committed snapshot
contains a versioned header, generation, record count, serialized length and CRC-32. The maximum inventory is 18
records (3,438 serialized bytes at the 48-byte name limit).

| Snapshot | Header | Profile table | Profiles |
|---|---|---|---|
| v5 (written) | 284 bytes | count `u8` and 18 records of 14 bytes at offset 24, CRC-32 after it | 18 |
| v4 (read only) | 172 bytes | count `u8` and 10 records at offset 24, CRC-32 after it | 10 |

The header size follows from the version: the records start right after the header. Firmware writes v5 only. It
still reads a v4 snapshot, so an update keeps the installed satellites and profiles; the next commit, a replacement or
an additive install merged with the v4 records, writes v5. Firmware validates serialized lengths, catalog identity,
line checksums, epochs, uniqueness and ordering, then validates the merged inventory before writing the next
generation; its commit marker is programmed last. The PC validates the additional propagator input ranges before
transfer. At boot the radio selects the newest valid
generation; an erased area means an empty inventory, while invalid non-erased data is ignored unless no valid
generation remains. A power cut during transfer or commit leaves the previous complete snapshot available.

User-configured nominal frequency pairs and radio mode are separate from TLE data: refreshing orbital elements must
not change those settings. Tracking uses the selected satellite's persisted frequency profile, not the current channel
or VFO's frequency pair, and does not infer frequencies or tones from a TLE.

Before install, the PC tool previews the selected entries and validates each pair: both lines are present, checksums
and fixed-format fields are valid, the catalog ID matches on both lines, IDs are unique, the epoch is parseable, and
the element age is within the configured acceptance limit. Reject invalid entries rather than silently dropping
them. Report stale elements and let the user cancel or explicitly accept them. Online fetch is an explicit user action;
offline bundle validation and install do not need a network connection.

Install only to a radio that advertises satellite-data support. Use a dedicated, versioned satellite-data transaction
over the existing debug-link transport, not arbitrary CPS image addresses. The transaction supports capability and
capacity discovery, begin, chunked record transfer, commit and abort. Records carry catalog ID, orbital elements and
their epoch; configured frequency pairs remain independent. The host checks the completion status and reads back the
installed IDs and element epochs before reporting success.

The radio stages a complete batch and makes it visible only after validation and commit. A failed transfer, checksum,
capacity check, disconnect or power loss leaves the previously installed dataset usable. Additive installs replace
matching records and preserve unselected satellites. Replacement installs make the selected records the entire
inventory. A batch with duplicate IDs or any invalid record is rejected as a whole. Firmware without satellite support reports that
capability as unavailable, and the PC tool must not attempt a raw flash fallback.

## 7. Configuration and feature switch

Satellite support is behind `CONFIG_SATELLITE_TLE` in `config/features.mk` and `core/config.h`. It is enabled by default
in full and amateur builds on boards with enough program flash and disabled in commercial builds. A board may default
it off when the feature does not fit. Persistent inventory transfer also needs a dedicated satellite-data flash range
in the board map. With the switch off, no satellite parser, propagator, pass service or tracking UI is included, and
the normal build remains clean. The append-only settings record retains a single unused selection byte so its layout
stays consistent across feature configurations.

Persist the user's selected TLE index using RadioFoundry's settings interface. The nominal frequency pair comes from
the persisted satellite frequency profile, not the current channel or VFO configuration. Treat TLE data as replaceable
orbital input, not as user frequency configuration. A radio without a GPS
may use another valid configured position source; a build without any usable observer source may still inspect stored
satellite data but cannot calculate local passes or Doppler compensation.

## 8. Verification

Host tests cover:

| Test | Checks |
|---|---|
| TLE input | Valid pairs, malformed lines, mismatched satellite identity, invalid checksums/fields and stale epochs |
| Propagation | Keplerian radius/energy bounds, secular-rate velocity consistency, longitude wrapping, horizon crossing and finite outputs |
| Passes | AOS, LOS, maximum elevation, current-pass handling, forecast bounds and invalidation after input changes |
| Doppler | Zero range rate, approach and recession sign, separate uplink/downlink values, rounding and no cumulative drift |
| Tracking lifecycle | Stale or missing inputs, rejected band targets, stop/restore, channel changes and updates during active TX |
| On-radio TLE editing | Selected-record identity/name preservation, invalid checksum rejection, and interrupted replacement commits |
| Satellite UI | TLE editor open/cancel flows, polar path layout, live-position rendering and the elevation or coming maximum across display geometries |
| Feature switch | A build with satellite support disabled and its dependent code omitted cleanly |
| PC data workflow | Provider responses through fixtures, multi-ID selection, malformed/stale TLE rejection, offline bundles, partial-transfer failure, atomic commit and read-back verification |

Hardware-in-the-loop tests may verify that accepted targets reach the radio state machine and that active TX is not
retuned. They must not transmit unless explicitly opted in by the HIL safety procedure.

## 9. References

- NORAD Two-Line Element set format and mean-element conventions.
- RadioFoundry [position service](position.md) for observer-location sources and freshness.
- RadioFoundry [feature matrix](../feature-matrix.md) for per-radio support.
