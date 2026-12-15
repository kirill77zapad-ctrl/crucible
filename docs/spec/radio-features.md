<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 David Behnke -->

# Everyday radio features

Scan, the FM transmit extras, beeps and power management in the radio core. Code: `core/radio/scan.c` (the scan
engine, pure), `core/radio/beep.c` (beep patterns and synthesis), `core/radio/vibe.c` (vibration patterns),
`core/radio/battery.c` (battery levels, the backlight helper), all glued into `core/radio/radio_sm.c`; board hooks in
`hal/hal_radio.h` (`tx_tone`, `tx_dtmf`, `rx_sleep`, `mic_gain`, `ref_trim`) and `hal/hal_power.h` (`mic_level`, `vibrate`). Build switches: `docs/build-config.md`. Debug link: the `features` view section
and RADIO ops 20-24 (`docs/spec/debuglink.md` 3.7, 3.8). Host tests: `tests/host/radioFeaturesTest.c`; HIL tests:
`tests/hil/test_radio_features.py`.

## 1. Settings

The radio core keeps one `radio_settings_t` (`core/radio/radio.h`). It loads it from the settings store at
start-up (the `rs_*` fields, `settings-store.md` 3) and saves every change made with `radio_set_settings()`, so the
settings screen hands the whole struct over on a change and reads it back with `radio_get_settings()`. The debug
link's SETTING op goes through `radio_set_settings()` too, so its changes are saved.

Every caller reads the struct, changes its own fields and sets it again. The settings screen reads it afresh for each
change, so a change made elsewhere (the debug link, a host, the radio core) is kept. Until the radio task has taken
in the last `radio_set_settings()`, `radio_get_settings()` answers with those settings, not the ones in force. A run of
quick changes therefore never reads back a value from before its own last change.

| Setting | Default | Meaning |
|---|---|---|
| `tot_s` | 180 | the radio's TX time-out, for channels whose own (codeplug) value is 0; 0 = none |
| `tot_warn_s` | 10 | warning beep this long before the time-out; 0 = none |
| `bcl` | off | busy channel lockout on FM: off, carrier (anything heard), wrong tone (a carrier without our RX tone) |
| `roger_beep` | off | FM: a 1200 Hz + 900 Hz tone pair (100 ms each) at the end of each transmission (the default of the end tone, 4.3) |
| `tx_inhibit` | off | refuse every transmission (`tx_deny=inhibit`) |
| `scan_resume` | carrier | time (move on after `scan_hold_s` of continuous signal, the count restarting with each over, or `scan_delay_ms` after the signal ends), carrier (move on `scan_delay_ms` after it ends), stop (the scan ends on the first signal; `scan_delay_ms` is not used). Settings > Talk & listen > Scan resume (Carrier, Time, Stop). Dual watch always runs as carrier with `dual_delay_ms`, whatever `scan_resume` and `scan_hold_s` are |
| `scan_hold_s` | 5 (`RADIO_SCAN_HOLD_S`) | time mode's hold; 0 = none (time then acts as carrier). Settings > Talk & listen > Scan hold offers 3, 5, 10, 15 and 30 s and accepts 0 to `RADIO_SCAN_HOLD_MAX_S` (60); the radio core clamps a longer one to 60 s, as the scan engine keeps the hold in 16-bit ms. The row is dimmed unless Scan resume is Time, and Scan delay is dimmed while it is Stop. A change of either applies at once, to a scan already running too (a change to stop from the next signal it stops on); not to dual watch |
| `scan_delay_ms` | 5000 (`RADIO_SCAN_DELAY_MS`) | wait after a signal ends before moving on (a pause between overs). Settings > Talk & listen > Scan delay offers 1, 2, 3, 5, 10 and 15 s and accepts 0 to `RADIO_SCAN_DELAY_MAX_MS` (60000); the debug link sets any u16. A change applies at once, to a scan already running too (not to dual watch, which waits `dual_delay_ms`). A record with `rs_stored` 1 keeps the value it holds, so firmware from before the 5 s default left 2000 there |
| `scan_dwell_ms` | the board's dwell (150) | stored and shown only: the scan uses its board's dwell (`RADIO_SCAN_DWELL_MS`, below), so a board's measured value reaches radios whose settings were saved before it |
| `scan_priority` | off | zone scan: the start channel again after every 2 others |
| `scan_beep` | off | a short beep when the scan stops on a signal |
| `dual_delay_ms` | 1000 | dual watch on one receiver: its wait after a signal ends, in place of `scan_delay_ms` (0-10000; section 2.1) |
| `beep_level` | 50 | 0 (silent) to 100: the loudest a beep gets (section 4) |
| `key_beep` | on | `radio_req_beep(BEEP_KEY)` sounds |
| `talk_permit` | on | DMR, P25, NXDN, YSF and M17: the talk permit tone when the voice goes on air, or just before on boards with `CAP_BEEP_NOT_ON_AIR` (4) (stored as `SETTINGS_RS_NO_TALK_PERMIT` in `rs_flags`, 0 = on) |
| `sig_dmr[3]`, `sig_fm[3]` | default | signaling tones (4.3): where the start of transmission, end of transmission and reception end tones sound, in DMR and in FM: default, off, speaker, on air, speaker + air |
| `sig_hz[3][10]`, `sig_ms[3][10]` | none | signaling tones: each event's chain of ten steps, a frequency in Hz (a multiple of 10) and a length in 10 ms (a step of length 0 ends the chain; no step = the event's standard sound) |
| `vox` | off | off, on channels whose codeplug entry allows it, on every FM channel (CONFIG_VOX) |
| `vox_level` | 5 | sensitivity 1 (loud voice needed) to 10 |
| `vox_tail_ms` | 1500 | stays keyed this long after the voice stops |
| `rx_save` | 0 (off) | receiver battery saving: sleep 200, 400 or 800 ms per 125 ms awake (1-3; 125 ms gives three squelch readings, so a wake hears a DMR portable's carrier, on one slot of two) |
| `rx_save_idle_s` | 10 | battery saving starts after this long without activity |
| `battery_off_s` | 0 (never) | switch off after this long with the battery critical |
| `backlight_dim_s`, `backlight_off_s` | 30, 120; both 0 on a radio with no battery | for the UI's backlight policy (`radio_backlight_pct`, 5.3). A radio on a fixed supply (`CAP_NO_BATTERY`) leaves its screen on: it is read at a glance rather than operated, and has no battery to save. Either way the user sets the times in Settings > Display > Backlight Dim/Off |

TX time-out: one implementation for FM and DMR. A channel's codeplug `tot_s` wins; 0 there means the radio's
`tot_s`. The value in effect is `tot_s` in the core view, and the DMR call stack gets the same value. Open-firmware
codeplugs that wrote 0 for "no time-out" now get the radio's.

## 2. Scan (CONFIG_SCAN)

Requests: `radio_req_scan(cmd)` with stop, zone, VFO, dual, cancel, nuisance, toggle or last heard; `radio_req_scan_vfo(lo, hi)`;
`radio_req_scan_dual(pos)`; `radio_req_dual(ref, sel)` (2.1). The view shows `scan` (off / zone / vfo / dual), `scan_phase` and `scan_skipped`; the
tuned channel or frequency is the core view's as usual.

- **Zone scan** visits the current zone's channels in order, from the one it started on, skipping empty positions and
  channels marked "zone skip" in the codeplug. FM, DMR, P25 and NXDN channels mix freely: each stop tunes the
  channel as a channel change would (P25, NXDN: the engine starts there). Left out: parked channels, P25 trunked
  channels, and NXDN channels at a rate the board can't receive ([p25.md](p25.md) 7.1, [nxdn.md](nxdn.md) 6.4).
- **VFO scan** steps the VFO frequency by its step from `lo` to `hi` and wraps. Without a range it sweeps the board
  band the VFO frequency is in. Both ends must be in one band, at least one step apart. A VFO in a digital mode
  skips the listen bands inside the range (the AM air band and broadcast FM, [airband-and-broadcast.md](airband-and-broadcast.md)):
  tuning there would turn the VFO to FM for good. With no other frequency left, the scan ends where it started. An FM
  VFO scan stops there as usual.
- **Dual watch** alternates between two channels, skip flags ignored (2.1). `radio_req_scan_dual(pos)` (the debug
  link's) watches the current channel and position `pos` of the current zone. The UI on top of it (A and B, the
  screens, the keys) is in [dual-watch.md](../ux/dual-watch.md).
- **Priority** (zone scan): the start channel again after every 2 others.
- **Zone priority channel** (zone scan, `CONFIG_ZONE_PRIORITY`): a zone can name one of its channels its priority
  channel (codeplug key 0x1E00, [codeplug-settings.md](codeplug-settings.md)). A zone scan of that zone then watches
  it, whatever `scan_priority` is: the priority channel is the first stop and comes again after every 2 others, in
  place of the start channel. While the scan holds on a signal elsewhere (`hold`, not the `resume` wait), it looks at
  the priority channel every 2 s from the held channel's retune (`SCAN_PEEK_MS`). A look is one stop with the usual
  settle, early exit and probe. Empty, the scan goes back to the held channel: each look takes the held channel off
  the air for 35-60 ms (two retunes and a 25 ms stop, 50 ms on DMR). Going back is not leaving the held channel: its
  DMR reply window, started by a call that ended during the look, is kept ([dmr-voice.md](dmr-voice.md)). An FM or
  continuous digital signal plays on at once; a DMR call is joined again by late entry, about 360 ms (the next
  superframe's embedded LC), so a DMR hold loses about 0.4 s every 2 s. A call heard on the priority channel holds
  there instead, and then follows `scan_resume` as any stop does. Going back keeps the hold's timing: time mode's
  `scan_hold_s` counts from the first stop on the held channel, not from the last look, and the user's resume setting
  is never changed. No looks while paused (MONITOR) or after talking back. CANCEL still returns to the start channel.
  A priority channel the scan can't stop on (zone skip, a nuisance delete, a channel left out above) is not watched. A
  zone of one channel has no watch. The debug link's `scan` section shows the watched position (`scan.prio`) and
  counts the looks (`scan.peeks`).

Each stop lasts the dwell, 150 ms from the retune. Its first 50 ms are the settle: readings then belong to the previous
frequency and are ignored. A signal is "active" when FM squelch opens (with the RX tone if the channel needs one) or DMR plays a call (`dmr.state` rx).
A carrier that isn't active yet earns a probe: 350 ms on FM channels that need a tone (CTCSS detection takes 100 to
250 ms), 700 ms on DMR; other FM channels move on at once. A channel with a CTCSS RX tone gets at least 700 ms
from the retune through the end of its probe on every radio (`RADIO_SCAN_CTCSS_MIN_MS`, [gotchas](gotchas.md) 17.5);
a board can ask for more (`hal_radio_t.scan_ctcss_min_ms`). A carrier still has to be present for the probe to start
or continue, so an empty channel keeps its dwell. A software decoder starts its DC tracker at the first ADC sample after each retune ([gotchas](gotchas.md)
17.5). These are defaults, as overridable board defines
(`SCAN_SETTLE_MS`, `RADIO_SCAN_DWELL_MS`, `RADIO_SCAN_FM_PROBE_MS`, `RADIO_SCAN_DMR_PROBE_MS`,
`RADIO_SCAN_AIR_PROBE_MS`): a board whose receiver was measured on the SDR bench overrides them in its `board.mk`. A value is
measured, not estimated: the least that catches every call, most of them on the scan's first visit after the key-up,
plus a margin. It may be slower than the default where the board's receiver decodes more slowly. The scan polls the
receiver every 25 ms, so a dwell ends on the poll after it: 55, 60 and 75 ms cost the same. On DMR a carrier is the noise reading at the squelch level
or the signal strength at the DMR scale (level 1 above -112 dBm, 3 dB a level: -100 dBm at the default level; some
receivers' noise reading doesn't follow a DMR signal, [gotchas](gotchas.md) 17.3). Level 1 is also at least 6 dB above
the floor: the lowest strength read past the settle on the last 8 stops (the first stop has none), since a strength
reading that isn't calibrated can sit above the scale on an empty channel ([gotchas](gotchas.md) 17.4). A carrier seen in the last 150 ms still counts (direct
mode is on air 30 ms in every 60, and the noise reading drops between bursts), and once the modem delivers bursts with
the channel's color code since the stop's settle ("sync", from `dmr_call_last_activity`, a late entry still waiting for
its LC included) the probe lasts up to 1.5 s: a call already in progress is taken from its embedded LC, which needs the
next complete superframe at best and the one after it when the modem's sticky LC equals this call's (about 1.1 s from
the retune). Each DMR stop on a new frequency restarts the modem's receiver, so it searches from the retune and not on the
last transmitter's slot timing ([gotchas](gotchas.md) 17.2). A call known not to be for us (another talkgroup) ends
the probe. P25 and NXDN stops read a carrier as DMR does, probe up to 700 ms for a call of the channel's NAC or RAN,
up to 1.5 s while its squelch waits for a field (a late entry's talk group or group), hold on a call that plays and
move on from one that doesn't ([p25.md](p25.md) 7.1). Digital monitor on when a zone or VFO scan starts (the hear-all latch, [dmr-voice.md](dmr-voice.md) 1) stays on
at every stop (`hear_all_latch` in the view), so a call to any talkgroup is played and holds the scan; the channel the
scan ends on, by STOP, CANCEL or PTT, keeps it latched. Toggling it during the scan turns it on or off for the rest of
the scan. Dual watch doesn't carry it: each side keeps its own latch (2.1). Empty channels still move on after the
dwell. Settings > Talk & listen > Monitor by default asks for it once as a zone scan starts (the UI, `ui_svc_hear_all`),
from any channel, and again when the setting is turned on during one. Asked for at an FM stop, it is carried for the
scan, but the view shows it only at the digital stops (`radio_dmon_mode`). In dual watch it asks once per watch for
each side instead (2.1).

**A mixed frequency.** A zone may hold an FM channel and digital channels (DMR, P25, NXDN) on one receive frequency.
A digital signal can open the FM squelch, and a scan that held the FM stop would sit through the call there and never
reach the channel that plays it. So before an FM stop holds, the scan checks the zone's digital channels on that
frequency in zone order, each as a stop with its usual probe (`scan_mixed` in `radio_sm.c`). A call there holds it.
A stop that heard its own mode (a call not for us included) ends the check, and the sweep goes on from where it was.
When none heard its mode, the signal was FM: the scan goes back to the FM stop, which holds this time. Trunked
channels are not stops (above), so they are never checked.

**Early exit.** A zone or VFO stop that reads clearly empty moves on before the dwell ends. Clearly empty means the
usual tests hear no carrier, sync or signal of the stop's mode, and also:

| Stop | Reading | Zone scan: polls past its 25 ms settle, leaves at | VFO scan: polls past the 50 ms settle, leaves at |
|---|---|---|---|
| FM | noise at least 6 dB above the squelch level's open line | 1, 25 ms | 2, 75 ms |
| DMR | strength at most 6 dB above the floor, from at least 4 stops | 2 and the extra reading, 50 ms; else 3, 75 ms | 3, 100 ms |
| P25, NXDN, YSF, M17 | as DMR | 1, 25 ms | 3, 100 ms |

Readings come every 25 ms from the retune. A zone scan steps faster (`RADIO_SCAN_ZONE_*` in `radio_sm.h`): its settle
is one poll, and a stop of a continuous mode leaves after one quiet reading. DMR's direct mode is on air 30 ms in
every 60, so a DMR stop also takes one extra reading on the 10 ms modem tick, 5-20 ms after the retune
(`scan_early_service`). That reading and the polls at 25 and 50 ms leave no gap of 30 ms, so one falls in a burst: with
all three quiet the stop leaves at 50 ms. When the extra reading is missing or heard something, the stop takes a third
poll, 75 ms. The extra reading uses the polls' test, never opens the squelch, starts a probe or joins the floor. The VFO
scan keeps three readings over 50 ms. A carrier heard once on the stop ends the early exit for that stop. A board whose chip's own carrier test lags the
retune reports `radio_status_t.pending` while the strength alone would open; such a reading is never clearly empty, and
the stop keeps its full dwell so the verdict can come in. The digital margin sits under the strength
test's loosest line (level 1, 6 dB above the floor), so a carrier the usual tests would hear is never cut short. A
floor learned on a busy band only raises both lines together. Until 4 stops have a floor, digital stops take the full
dwell. A zone scan's empty stop costs its retune plus 25 ms (DMR 50 ms), against about 113 ms per empty stop measured
with the 50 ms settle. Dual watch and a mixed frequency's check of a digital channel keep the full dwell. The debug link's `scan`
section counts the stops left early (`scan.quiet`) and times the empty stops (`scan.t_same`, `scan.t_change`).
The view counts the stops probed (`scan_probes`) and those with sync (`scan_synced`) for each scan. Active: the scan holds
(`scan_phase=hold`), then follows `scan_resume`; after the signal ends it waits `scan_delay_ms` (`resume`) and picks
up again if the signal comes back. MONITOR held pauses the scan (`paused`).

A zone scan keeps the latest confirmed hold in `radio_view_t.scan_heard`: the stored channel number and zone
position, the channel name, and any digital caller data. It records the hold after the mixed-frequency check and
can update the caller as more metadata arrives. The next scan clears the record. `RSCAN_LAST_HEARD` checks the
position against the stored number, then stops and selects that channel for receive. The request requires both
an active zone scan and a recorded channel. The Last caller display shows the shortcut once a recorded channel
is available. The hint uses the board's context key label when it has one.

The radio task sets its next poll (every `RADIO_POLL_MS`) and DMR tick (`RADIO_TICK_MS`) from the clock after the
work, not before (`radio_deadline.h`). A poll that runs past the next one's time, such as a slow retune while
scanning, makes the next poll a whole period after it finished. Back-to-back polls would leave the UI and the idle
task (the watchdog) no time.

STOP stays where the scan is. CANCEL goes back to the starting channel or frequency. PTT on a held signal or during
the resume delay stops there and talks back. PTT while still searching returns to the start before the usual transmit
checks. On a VFO scan, CANCEL and PTT during search restore both starting frequencies, even if RX has wrapped back
to the start after the scan dropped the split. If only TX changes, the receiver stays tuned. A VFO scan started
during satellite tracking ends tracking and starts from the saved VFO channel. A channel, zone, VFO or frequency
change by the user ends the scan where the user put it. **Nuisance delete** skips
the current channel (VFO: frequency, up to 8) until the scan ends, and moves on (not in dual watch). A scan starts
only when there is another channel to go to; it does not run in hotspot mode or while transmitting.

### 2.1 Dual watch

On a radio with one receiver, dual watch alternates it between two channels with the scan's timing (a pseudo dual
watch), but its own dwell (`RADIO_DUAL_DWELL_MS`): 150 ms, or the board's scan dwell if that is longer. A board's
measured dwell is for scan stops, and a shorter one wasn't checked for dual watch. A radio with a second receiver (2.2)
hears both at once. `radio_req_dual(ref, sel)` names the two, A and B: each a
channel (zone index and position, any zone) or a VFO with its own settings. `ref[sel]` is the selected channel.
`NULL` stops the watch on the selected channel. The view shows `scan=dual`, and the tuned channel as usual: its
`zone_index`, `zone_pos` and zone name, or `vfo=1` and `vfo_index`, so the screens can tell which of the two the
receiver is on. `dual_at` says which in the same view (0 A, 1 B).

There are two VFOs, so each channel can have its own: a VFO ref's `pos` says which (0 or 1). The radio core keeps
the one in use in `vfo_ch` and the other in `vfo_other`; a hop to a VFO pane swaps them first. Both are saved, with
the one in use (`settings-store.md` 3, second VFO). Outside dual watch the VFO key opens the one last used. Copy to
VFO during the watch copies into a VFO the other channel isn't on: the one last used, else the other.
`radio_req_vfo_swap()` selects the other standalone VFO memory without starting dual watch. It is ignored on a
channel, during dual watch, while transmitting or in hotspot mode, and when VFO or two-memory support is absent.
A valid swap stops a standalone frequency scan first. Each memory retains its own settings.

| Event | What happens |
|---|---|
| Start | Refused when both name the same channel, or one can't be read (an empty position, no such zone, a build without a VFO). The receiver listens where it is when that is one of the two, else it tunes the selected one |
| The same pair again | Only the selection changes: no retune, the stop goes on (cheap; the UI asks again on every change) |
| A new pair | The receiver stays where it is when that channel is still one of the two (a call it holds too), else it tunes the selected one |
| A signal | Holds the receiver as in a scan, then the wait (`dual_delay_ms`, below). Resume mode stop counts as carrier: a signal never ends the watch |
| The wait after a signal | The receiver stays on that channel for the reply, and after each dwell there looks at the other channel for one dwell (squelch shut). A look hears a carrier as a scan stop does: on a digital channel by its noise or its strength, once the settle has passed (a look doesn't move the scan's strength floor). A signal found there sets its bit in the view's `dual_busy` (the pane shows Busy) and is not played or held: the receiver goes back and the wait goes on. A DMR call that starts during the look is muted: the DMR stack has no voice sink while a look runs (`dmr_look_mute`, followed every poll, so a look ended by a tune, a stop or PTT gives it back), and the view shows no reception. An FM reply whose squelch has opened takes the receive hold before the next look can start; at squelch 0 it needs a carrier, so open noise doesn't stop the looks. A look starts only if a look and a dwell back fit in what is left of the wait. When the wait ends the watch alternates again, so a busy channel is held then. A look that hears nothing clears the bit, as does the watch's own hop to that channel and a stop. A hold (a signal, the DMR reply window) has no looks |
| DMR reply window | Holds the selected channel while it runs (PTT talks there). On the other channel it doesn't |
| PTT | Tunes the selected channel first if the receiver is on the other, and transmits there. The watch goes on: after the transmission (DMR: after its tail) the selected channel waits (`dual_delay_ms`, with looks at the other), and a reply holds it |
| Monitor down | Tunes the selected channel first if the receiver is on the other, then acts as without the watch (FM: squelch open; DMR: digital monitor on the release). The watch pauses there while the key is held |
| Power, squelch, Clear changes, a talk target or hear all (`RREQ_POWER`, `_SQUELCH`, `_CLEAR_TEMP`, `_DMR_TARGET`, `_DMR_CONTACT`, `_DMR_CALL_BACK`, `_DMR_TARGET_CLEAR`, `_DMR_HEAR_ALL`) | Tunes the selected channel first if the receiver is on the other, then applies the change there. The watch goes on |
| Hear all on one side (`RREQ_DUAL_HEAR_ALL`, `radio_req_dual_hear_all(side)`) | Latches hear all on that side only while the receiver is on it (`dual_at`), with no retune; otherwise ignored, so a hop between the UI's look and the request latches nothing. The side keeps the latch across hops (next row) |
| Monitor by default (the UI) | Each side once per watch: at the receiver's first look at a side with digital monitor, the UI asks for that side (`ui_svc_hear_all_side`), and the side counts as done once the view shows it latched. A side latched before the watch, or the channel the watch started on (its latch as it was, BACK included), counts as done. BACK on Home turns off the selected side (row above); it stays off for the rest of the watch. A side changed during the watch is a new channel: it gets the default at its first look. A watch stopped on a side keeps that side's latch, or its BACK, on the channel after. Not on a VFO side |
| Each hop | The channel the receiver leaves keeps its changes for now (power, squelch, bandwidth, mode, color code, timeslot, tones, the manual talk target, hear all; `dual_keep[]`), and the channel it tunes gets its own back. A pair with a new channel drops that channel's; a stop drops both |
| A channel, zone, VFO, tone, bandwidth, mode, timeslot or color code change | Ends the watch on the selected channel, then applies the change there. The UI then asks for the watch again with the new channel (dual-watch.md 5) |
| Hotspot mode | Ends it where the receiver is |
| `radio_req_scan` stop, cancel or toggle (the debug link) | Ends it on the selected channel and counts it in the view's `dual_stops`: the UI takes it as the user's stop and doesn't start the watch again. The radio has stopped already, so the UI asks for nothing and takes on a watch started right after it at once |
| `radio_req_dual` with the same pair and the other selected (the debug link's select) | The view's `dual_sel` changes; the UI follows a change it didn't ask for, so the next channel, zone or VFO request changes that channel |
| A VFO request, a frequency or Copy to VFO with a channel selected | The selected channel goes into a VFO the other channel isn't on: the one last used, else the other one |
| Typed frequency on a selected VFO pane | OK or # commits it to that pane, even while the receiver listens on the other pane. # opens the dual watch actions only when no frequency is being typed |
| Power off | The saved position is the selected channel's, wherever the receiver is: the radio powers up there |

`radio_get_dual()` returns the pair, the selected one and the one the receiver is on (the debug link's `dual.a dual.b
dual.sel dual.at`, [debuglink.md 3.7](debuglink.md#37-get_view)); the view's `dual_busy` is `dual.busy`. `radio_get_vfo(index)` returns a VFO's settings while something else is tuned (a VFO pane). Built without `CONFIG_DUAL_WATCH`
only the debug link's dual watch is left: two channels of the current zone, and PTT ends it as it ends any scan.

A P25 or NXDN channel (a stored one, or the VFO in that mode) can be either side. The scan's rules apply to it (2): it
is one only where the board receives that mode at the channel's rate, never as a trunked channel, and a look there
starts its engine, probes a carrier for up to 700 ms and holds for a call that plays. The air interface runs one engine
at a time, so with P25 on one side and NXDN on the other each hop stops one engine and starts the other. The UI
refuses a trunked channel (P25 or Tier III) at once; a mode the board can't receive is refused by the radio core, and
the watch doesn't start. The panes name the mode and show no tone or bandwidth for it, and don't show the caller of a
P25 or NXDN call.

### 2.2 A second receiver

A board with a second receiver sets `board.rx2` (`hal/hal_rx2.h`; a second SoC, over the link in
[rx2-link.md](rx2-link.md)). In dual watch the main receiver then stays on the selected channel and the second one gets
the other. Nothing alternates, and the scan's hold and resume timing aren't used. It takes FM and DMR only: when the
channel not selected is P25 or NXDN, the main receiver alternates as in 2.1. The view's `rx2` is 1 while this is
so (the debug link's `dual.both`).

| Event | What happens |
|---|---|
| Start, a new pair, a new selection | The second receiver gets the channel not selected: its frequency, mode, bandwidth, RX tone and the squelch level; DMR: color code, timeslot, our ID, the talk group and the RX group list's groups (up to 16). The main receiver tunes the selected one |
| Its settings change (a codeplug edit, the squelch) | Sent again every 2 s; the link drops repeats |
| Audio | The selected channel's always wins. The second receiver has the speaker only while the main one plays nothing (FM squelch closed, no DMR call) and the radio isn't transmitting |
| PTT | On the selected channel, where the main receiver already is. The second receiver keeps listening; its audio is muted while the radio transmits |
| It only senses its channel (`rx2_status_t.sense`: a DMR channel on a board with one DMR decoder) | It reports a carrier there as `active`. While the selected channel is quiet (no signal or call, no DMR reply window, monitor off), a carrier there moves the main receiver to it to decode: a look, which runs as on one receiver (2.1): the scan holds the call and waits after it, then the main receiver goes back. The board can make the move without a retune (the DMR decoder switched to the second receiver's signal). A look that found no call for us is repeated only after the carrier drops or 5 s. During a look the main receiver doesn't look back at the selected channel |
| Talk back (the UI setting, [12-scan.md](../user/12-scan.md)) | A call that ends on the other channel makes it the selected one, so the main receiver retunes there, the second receiver gets the old channel, and PTT answers on the new one. The second receiver never transmits: `hal_rx2_t` has no transmit call, and a receive-only SoC's bands are all `tx = false` |
| It doesn't answer, or isn't on its settings 1.5 s after them | The core falls back to alternating the main receiver (2.1) and tries the second receiver again every 10 s. PTT, a new selection and talk back work as in 2.1 meanwhile |
| Hear all | Not on the second receiver: `rx2_tune_t` and the link carry the talk group and the RX group list only, so the channel not selected plays only its own groups, latched or not. Its latch (`dual_keep[]`, Monitor by default) applies when the main receiver alternates onto it (the fallback above) |
| The watch ends | The second receiver stops and its audio goes off |

`ui_svc_receivers()` is 2 on such a radio, and `ui_svc_dual_rx(pane)` reports each pane's own receiver while the
second one has its channel: the dual watch screens then show a call on each pane at once.

### 2.3 Receive tone search (CONFIG_TONE_SEARCH)

Tools > Tone search finds the CTCSS tone or DCS code of the FM signal being heard. There is no frequency counter: the
core puts one standard tone or code at a time on the receiver's own tone detector and keeps the first that matches.
The method is that of a GPL fork's tone search ([CREDITS.md](../../CREDITS.md), `issue50-tone-search`). The logic is
`core/radio/tone_search.c`; the core glue is in `radio_sm.c`.

A board with `CAP_TONE_SEARCH` gives `hal_radio_t.rx_tone_test(tone)`: it points the receive tone detector at `tone`
without a retune and returns its settle time in ms, or 0 when it can't test now (not FM, asleep, transmitting).
Search start (`radio_req_tone_search`, `RADIO_TONE_SEARCH_CTCSS` or `_DCS`) is refused while the radio transmits or
monitors, on a mode other than FM, in AM or broadcast receive, on a parked channel or while a scan or dual watch runs.

| Step | What happens |
|---|---|
| Start | `tone_search` = `wait`. Candidates in `tones_picker()` order: the 50 CTCSS tones, or each DCS code normal, then inverted |
| No carrier | `wait`. The candidate in test starts again when the carrier is back |
| Carrier | The candidate goes on the detector (`check`). After the board's settle time, the detector must match on `TONE_SEARCH_MATCHES` (3) polls in a row; otherwise the next candidate goes on after the settle time plus `TONE_SEARCH_MARGIN_MS` (100) |
| A match | `found`; `tone_search_found` holds the tone or code |
| The last candidate, or `TONE_SEARCH_LIMIT_MS` (180 s) | `none` |
| The end (found, none, cancel) | The detector gets the channel's own RX tone back |

While a search runs the speaker stays closed, and VOX, the scan, APRS transmit and receiver battery save wait. A PTT
press ends the search and doesn't key up; a monitor press, a retune and `RADIO_TONE_SEARCH_CANCEL` (the screen's leave
hook) end it too. `RADIO_TONE_SEARCH_USE` sets the found tone as the channel's RX tone, a temporary change as from the
Tones editor; Save to channel on the screen keeps it in a memory channel.

A detector with a wide match window can match a nearby lower CTCSS tone first. The settle times are each board's own
(`rx_tone_test` in its radio driver).

### 2.4 Mode search (CONFIG_MODE_SEARCH)

Tools > Identify signal finds which digital mode a signal on the VFO's frequency uses. It is started by the user and only
receives. The logic is `core/radio/mode_search.c`; the core glue is in `radio_sm.c`. Why it is made this way:
[the design](../crucible/mode-search.md).

| Step | What happens |
|---|---|
| Start | `radio_req_mode_search(RADIO_MODE_SEARCH_START)`. `mode_search` = `run`. Refused off the VFO, in AM or broadcast receive, and while the radio transmits, scans, watches two channels or monitors |
| A try | The VFO's frequency in one mode, receive only, for that mode's dwell (0.5 to 1 s). The order is DMR, YSF, NXDN 4800, P25, M17, NXDN 9600, D-STAR; a mode the image or the band doesn't have is left out. A sync heard gives that try twice the time |
| A sure match | `found`: `mode_search_mode`, and `mode_search_id` (the color code, DG-ID, RAN, NAC or CAN); for DMR also the slot, `mode_search_ts`. Bits protected by the mode's own check code must have passed: a sync alone is never enough |
| `MODE_SEARCH_LIMIT_MS` (30 s) | `none` |
| The end (found, none, cancel) | The VFO's own mode is back at once. The result stays in the view until it is used or canceled |

While a search runs the speaker stays closed and nothing transmits (VOX and APRS wait). PTT, a tone
burst or a YSF room command ends a running search, or clears a result, and doesn't key up; press again to talk. Any
other request that moves the receiver, the start of a satellite pass and `RADIO_MODE_SEARCH_CANCEL` (the screen's
leave hook) end it too. `RADIO_MODE_SEARCH_USE` puts the found mode on the
VFO, for DMR with the color code and slot heard, for NXDN with the rate heard. The rate is the VFO's own: where it isn't the
radio's default, the VFO gets NXDN settings of its own, as from a copied channel. A NAC, RAN, CAN or DG-ID is shown,
not set.

## 3. FM transmit extras

### 3.1 Busy channel lockout and TX inhibit

Before it ends reception for PTT, `tx_check` checks TX eligibility, including TX inhibit (`inhibit`), critical
battery (`battery`, 5.2), and busy channel lockout (`busy`). FM carrier lockout uses the effective squelch level,
including the [satellite pass override](satellite.md#pass-squelch). At a numbered level, it detects carrier when
reception is active or the last noise reading is below that level's opening threshold. Active reception can hold
above the threshold through hysteresis or a voice peak. At Open (level 0), only a noise reading below the default
level's opening threshold counts as carrier. Wrong-tone lockout also requires a configured RX tone that the radio
has yet to decode.

The state is `tx_denied` until PTT is released. A busy refusal during an audible call skips the deny beep. In FM the
audio stays on while PTT is held (`deny_rx`) until the squelch closes. Releasing PTT returns a call that is still
playing to ordinary reception and keeps its RX tone marked as heard.

The squelch is asked as PTT goes down, before the reception is ended for the key-up: it holds open above the line it
opens at and through a voice peak, so the last noise reading alone would miss a call that is playing. Squelch level 0
is always open and is no sign of a carrier: there the noise reading decides alone, against the default level's
threshold.

TX inhibit, a critical battery and a hardware option still to be set or applied hold for every transmission, not only
PTT: `key_tx`, which every keying goes through (the list below), refuses them too. What the radio sends by itself
(DMR replies, trunking signaling, hotspot bursts, the CW ID, APRS beacons) is then not sent. The hotspot's keying,
armed between bursts, is dropped when TX inhibit is set and armed again when it is cleared.

The test TX limit (`core/radio/tx_limit.h`, built with `CONFIG_DEBUGLINK`) is a limit a test harness sets over the
debug link (RADIO op 35, [debuglink.md](debuglink.md) 3.8): block every transmission, or allow only a list of up to 10
frequencies. It lives in RAM and is never saved, so a restart clears it; the TX inhibit setting is saved and is left
alone. The radio core checks it wherever it keys the transmitter (`key_tx`: PTT, DMR data and replies, roaming probes,
APRS beacons, the SFR repeater role, the hotspot, the CW ID), against the frequency it is about to key on. PTT is denied
as by the TX inhibit (`inhibit`); what the radio sends by itself is not keyed and counted (`txlim.refused`). A
transmission already on air when the limit is set goes on until it ends. The HIL harness uses it to keep each test on
the rig's transmit frequencies (`tests/hil/README.md`, "Transmit frequencies").

### 3.2 Time-out warning

`tot_warn_s` before the time-out the TOT warning beep sounds once in the speaker (FM and DMR; the view's
`tot_warning=1`). At the time-out the transmitter goes off, `tx_deny=timeout` until PTT is released.

### 3.3 Roger beep and 1750 Hz burst (CONFIG_FM_TX_TONES)

Both go out over the air through the board's `tx_tone(hz)` hook: an audio tone into the modulator in place of the
microphone. Roger beep: at PTT release the radio stays keyed for 1200 Hz then 900 Hz, 100 ms each (`roger=1`), then
unkeys; PTT again during the beep cancels it and the transmission goes on. Tone burst: `radio_req_tone_burst(true, max_ms)`
keys up if needed and sends 1750 Hz until `false` or until `max_ms` has passed (repeater access); `tone_burst=1` in
the view. The debug link always gives a limit (at most `INPUT_INJECT_MAX_MS`), so a lost "off" unkeys as the "off"
would; 0 means no limit but the TX time-out. A board without
`tx_tone` gets neither.
The debug link's `DL_OP_TONE_BURST` now gives the error beep when refused on a DMR channel, in hotspot mode or
without `tx_tone`, instead of silently doing nothing.
A debug-link burst requested during the roger beep tail after PTT release now re-keys, cancels the roger beep and
owns the transmission until burst off, the host deadline or the TX time-out.

The **Tone burst** side-key press function sends raw down/up requests (`radio_req_tone_burst_key`). The core starts
1750 Hz on down and holds it for at least `RADIO_BURST_MIN_MS` (1000 ms). A tap releases at that minimum; a longer
hold ends on up. The 10 ms radio tick ends a released timed burst. From receive it keys and unkeys through the usual
TX checks (including TX inhibit and RX-only); DMR, hotspot and boards without `tx_tone` refuse with an error beep.
During PTT it replaces the mic, then restores it while PTT keeps the transmitter keyed. Releasing PTT during the
burst stops the tone and unkeys, without a roger beep. PTT pressed during a burst takes over the transmission.
There is no duration setting or host deadline for the side key; the TX time-out still applies.
The debug link's explicit on/off request keeps its `max_ms` limit. A new burst starts with only its own timing;
an on/down request while a burst is already sounding does not restart it or change its deadline.
A side-key up releases only its own burst or TX denial; down/up during a host burst leaves that burst running.
Power-off cancels a held or timed burst and unkeys without a roger beep before shutdown waits.
VOX cannot release during a burst; its full quiet tail starts after the burst ends.

A channel can send the burst by itself (`channel_t.tone_burst`, the channel editor's **Tone burst** row; stored in SFR
byte B bit 6, [open-firmware-cps.md](open-firmware-cps.md) 7.3.3). Each PTT key-up on it opens with one timed burst,
as the side key pressed during PTT: 1750 Hz for `RADIO_BURST_MIN_MS`, then the mic. Only a PTT press that keys the
transmitter starts one: not a press during a transmission, not VOX, the side key or the debug link. FM channels
only, never the VFO, DMR or hotspot mode, and nothing on a board without `tx_tone`. A board whose `tx_tone` refuses
the tone gives the error beep and the transmission goes on.

Why 1 s: the [UK repeater access standard](https://www.ukrepeater.net/access.htm) accepts 1750 Hz +/- 25 Hz
after 200-400 ms, and some decoders need 500 ms; a 1 s minimum exceeds both. Once open, a repeater stays open on
carrier through its hang time, so one burst opens a contact.

The board restores the microphone path on `tx_tone(0)` and on every return to receive. An AT1846S board makes the
tone with the voice source select (tone 1, tone 2 or both) in place of the microphone. Verified on air on an HR_C6000 + AT1846S board (HIL 2026-10-10): the burst, the roger beep and APRS
AFSK (`docs/testing/on-air-coverage.md`).

### 3.3a DCS turn-off tail (CONFIG_SUBTONE)

A DCS transmission ends with the turn-off code: 134.4 Hz (the DCS bit rate) as a steady tone in place of the code.
Receivers set to the code close their squelch on it while the carrier is still up, so they don't play the noise burst
of the carrier dropping.

| Step | Behavior |
|---|---|
| PTT release (after the roger beep, if on) | the core calls the board's `tx_tail(true)`. True: the radio stays keyed `RADIO_SUBTONE_TAIL_MS` (300 ms), then `tx_tail(false)` and unkeys. False (no DCS, or no tail on the radio): unkeys at once |
| Microphone during the tail | off: PTT is up. Each board's `tx_tail` turns it off and back on |
| PTT again during the tail | `tx_tail(false)`: the code again, the microphone back, the transmission goes on |
| Time-out during the tail | the tail ends with the transmission |

The board maps the hook to its chip; the core owns the timing. The screen shows the release at once
(`radio_view_for_screen`), during the roger beep too; the LED follows the RF.

| Chip | Tail | Measured (SDR bench, D023N, 12.5 kHz) |
|---|---|---|
| BK4819 | 0x52 bit 15 | 134.4 Hz for 0.30 s |
| HR_C7000 | FM_PTT off with FM_MOD b9 (`modem-hrc7000.md` 8.2) | 134.4 Hz for 0.20 s, then 0.10 s of carrier without modulation (one board measured) |
| AT1846S | TX select from CDCSS to CTCSS, 0x4A already 134.4 Hz | not yet measured |
| software (PWM), HR_C5000 boards | the generator's 134.4 Hz sine (`subaudio_tx_tail`) | not yet measured |

`tools/sdr_fm_check.py` reports the tail on every DCS segment ("sub-audio tail: 134.4 Hz for 0.30 s, ...");
`test_fm_tx_dcs` requires at least 0.15 s.

### 3.4 VOX (CONFIG_VOX; the `vox` setting is off by default)

On FM channels (all, or those with the codeplug VOX flag) the microphone level (`mic_level()`, 0-100 logarithmic) at
or above `100 - 8 x vox_level` for 2 polls (50 ms) keys up; below it for `vox_tail_ms` unkeys (with the roger beep
if on). Received audio, MONITOR, and 500 ms after a reception never key VOX (the speaker into the microphone). PTT
works as usual and wins. The level comes from the board's `board.power->mic_level` hook; a board without it has no
VOX. Boards put their reading on the hal's scale with `miclevel_log()` in `drivers/audio/miclevel/miclevel.h` (100 / 12
steps per bit, about 0.72 dB per step), so a threshold `100 - 8 x vox_level` sits `(8 x vox_level) x 0.72` dB below
the top of the scale: about 6 dB at sensitivity 1, 29 dB at 5, 58 dB at 10.

| Board kind | Where the level comes from | Checked |
|---|---|---|
| STM32 boards with an analog level tap | an ADC channel on the microphone level, 12 bits, passed straight in | in silence only (`test_vox_quiet`) |
| HR_C7000 boards | the codec ADC's mic PCM, 80 samples every 10 ms (`platform/hrc7000/audio_pcm.c`, `drivers/audio/miclevel`): the peak of each half from its mean, 100 = a full-scale 16-bit peak; the level follows a louder half at once and falls 4 steps per half. These radios have no analog level tap. The first `mic_level()` call starts the meter (AUDIO_CONTROL b4 and the PCM interrupt, shared with the PCM stream) and returns 0; 1 s without a call stops it. The meter's interrupt clears b4 itself, so every AUDIO_CONTROL update in the driver (FM receive, transmit and idle, DMR entry) runs with interrupts off (`hrc7000_set_crit`, set by `hrc_audio_pcm_attach`). Needs `CONFIG_DMR` (the PCM stream); without it there is no hook | not on the bench |

The debug link's `vox.level` (features section) calls the hook on FM channels outside hotspot mode, so the level can
be read with VOX off.

VOX is set in Settings (the `vox` setting); Crucible's quick menu has no VOX tile
([ADR 009](../crucible/adr/009-quick-menu-and-identity.md) 3). `vox_on` in the view says whether VOX is armed on the
current channel; it stays off on a board without the hook.

### 3.5 Channel squelch and tail elimination

An FM channel's byte 0x37 ([open-firmware-cps.md](open-firmware-cps.md) 7.3.3) sets its own squelch: 0 follows the
radio default, 1-21 is the radio's 1-9 as (n+1)/2 (the codeplug's scale is qdmr's 1-10 doubled), and 22 is level 0,
always open. Any value above 22 reads as 0, so a stray byte never opens or tightens the squelch. A channel load, Clear
changes and a restart give the stored level; a temporary change that returns to it is no longer temporary. Saving a
temporary squelch (hold OK) writes it into the channel when the channel has its own level (the radio's n as 2n, 0 as
22), else into the radio default as before. Digital channels and the VFO use the radio default. An always-open
channel does not stop a scan on noise: the scan's carrier check uses the default level when the squelch is 0
(`channel_squelch` in `radio_sm.c`, from lyra XE1POC's fork).

Codeplugs from other tools that set byte 0x37 on FM channels apply it from this change on; before, the radio ignored
the byte. A codeplug with 0 there behaves as before.

#### Tail elimination

No reverse burst or tone-loss signal from the other station is acted on yet, except by the Experimental squelch
below; closing early on CTCSS loss conflicts with the tone debounce (8 polls) that keeps fades from chopping audio.

**Experimental squelch** (internal; `CONFIG_SQL_TONE_HOLD`, `radio_settings_t.tone_hold`; not in the user docs while it
is tested). Off, On-Auto or On-Manual. Off by default; On-Auto on a board that sets `board_t.sql_tone_hold_default`
([feature-matrix.md](../feature-matrix.md) names them), also once on an update from a release before the setting
(`settings-store.md`, byte 463). An earlier release's On reads On-Auto. A user's choice is kept. On either, the tone
hold below and the floor line after it apply. The tone hold rules only with a squelch level other than 0 and an FM
channel with an RX tone (not AM, not a broadcast or scan listen):

| Case | Rule |
|---|---|
| Open | The tone (debounced) with the noise under level 1's open line, whatever the level |
| Hold | While the tone is heard, at any noise |
| Tone lost, carrier there | Closes after `RADIO_TSQ_GRACE_POLLS` (10, 250 ms) more polls; the tone back within them holds on |
| Carrier gone | Closes on that poll, the speaker muted with it: the noise past the level's close line and the strength within `RADIO_TSQ_GONE_DB` (6 dB) of the floor. With no floor yet: the noise past the fast close line and the tone lost |
| No floor, held too long | With no floor yet, `RADIO_TSQ_HOLD_MAX_POLLS` (80, 2 s) polls in a row past the close line close it, tone or not; any poll under the line starts the count again, and the tone and carrier open it again |
| Tail flag | Closes at once when the board's `hal_radio_t.rx_tone_tail` reports a tail tone, a reverse burst or a DCS turn-off; no board reports one yet |

A fade's noise can read as high as an empty channel's while its strength stays well over the floor, so noise alone
can't tell a fade from an unkey. The carrier gone rule uses the close line, not the fast close line: a receiver whose
noise reading runs low (the lowest reading in a window) reads an empty channel between the two, and a tone detector
fed noise can report the tone now and then, which restarts the tone lost count, so with the fast close line an unkey
could hold for good (a radio on a repeater, 2026-12-04). A weak signal within 6 dB of the floor with the noise past
the close line closes, as with the normal squelch. A signal well over the floor (a field log's repeater: -90 dBm over a
-100 floor, noise past level 5's close line) holds while its tone is heard, however long. With no floor the strength
can't tell, so the hold is bounded at 2 s past the close line; a fade lasts 250-500 ms. With the floor unknown or raised by local noise, an unkey can take the tone debounce
(200 ms) to close. The debug link's core view counts opens, rides and closes by reason (`tsq.*`, `debuglink.md`).

**The floor line.** At a site with local noise the signal strength of an empty channel can read S8 (about -80 dBm),
where a quiet site reads -120. With the Experimental squelch On, every FM channel with a squelch level other than 0
(not a broadcast listen) opens only on a signal this far over the band's noise floor, besides the noise or tone open:

| Level | Over the floor |
|---|---|
| 1 | `RADIO_FLOOR_L1_DB`, 6 dB |
| n | 6 dB + (n - 1) x `RADIO_SQL_DB_PER_STEP` (3 dB): 18 dB at 5, 30 dB at 9 |
| Any, where the tone hold rules | 6 dB, as its tone open at level 1's line |

The line applies to the open only. The close stays the noise's or the tone hold's, so a reception that sinks under the
line holds, and nothing chatters at it. With no floor known yet there is no line. A refused open is counted once per
signal (`floor.*_refused`). The S-meter stays absolute.

The floor is per band: VHF (under 300 MHz) and UHF, `core/radio/noise_floor.h`. On-Auto learns it in RAM from idle
polls with the noise over the level 1 close line, on the channel itself (not a dual watch peek, not a parked
channel), and starts again at power on. Each floor is a running 20th percentile: a reading under it moves it down
4/32 dB, one over it up 1/32 dB. At the 25 ms poll it rises at most 1.25 dB/s, so a neighbor's 1 s burst moves it
about 1 dB, and falls 5 dB/s. The first reading seeds it. An average would climb with a carrier too weak to open the
squelch (it passes the learn gate); a minimum would sit on the lowest outlier. On-Manual takes the VHF and UHF floors
from the settings (-130 to -60 dBm, `radio_settings_t.sql_floor_dbm`, bytes 468-469). A floor not set yet is set when
On-Manual is chosen: to the band's learned floor, or -110 dBm. Off and On-Auto keep the stored floors. The tone
hold's carrier-gone test and the voice peak hold below use the floor in force too.

A radio whose squelch reads only signal strength against fixed thresholds (`core/radio/sql_rssi.c`) learns the floor
only below its level 1 threshold. At a site noisier than that, use On-Manual.

The noise squelch shortens the tail itself. It closes after `RADIO_SQL_CLOSE_POLLS` (2) polls over the close line
(open threshold + `RADIO_SQL_HYST_DB`), 50 ms, but after one poll when the noise is `RADIO_SQL_FAST_CLOSE_DB` (12 dB)
or more over it: a carrier that goes takes the noise far over the line at once, while a fade crosses it by a little.
A voice peak doesn't close the squelch. On a 12.5 kHz channel, speech above about 2 kHz (fricatives such as S, SH
and T) raises some receivers' noise reading over the close line for 100-300 ms, past the fast close line from a sender
that deviates wide, while the carrier stays as strong as it was. On a 12.5 kHz channel, noise over the line with the
RX tone still heard and the signal strength within `RADIO_SQL_PEAK_RSSI_DB` (3 dB) of the last poll that held the
squelch open closes only after `RADIO_SQL_PEAK_POLLS` (16) polls, 400 ms: the longest sibilant plus 100 ms. A carrier
that goes takes the strength down with the noise up: one poll past the fast close line, two otherwise. If the strength
reading lags the noise reading by a poll, the second poll sees the drop and closes on schedule. A lost RX tone closes
as before. Wider channels never hold.

The hold needs a carrier `RADIO_SQL_PEAK_FLOOR_DB` (10 dB) over the receiver's floor, so that a weak carrier's drop
always moves the strength by more than 3 dB. The floor is the band's, learned as the floor line's (above), whatever
the Experimental squelch setting. Until the first idle poll there is no floor and no hold. A weaker carrier closes on
voice peaks as before.

The core view's `sql_close` gives the number of polls over the line at the last close: 1 or 2 for a carrier that went,
16 for a hold that ran out. Widening the receive filter also lowered the reading on voice, but raised the reading on
weak signals by up to 8 dB, so the squelch would open later on a weak station.

Squelch level 0 (always open) and the APRS hold (`RADIO_SQL_CLOSE_POLLS_APRS`) keep their own timing. On one board
(BK4819 receiver) the tail at the speaker went from 55 ms to 15-35 ms in three calls (measured,
`test_fm_rx_speaker`); what is left is the poll and the chip's noise reading lag.

A second receiver that runs its own squelch (`hal_rx2.h`) uses the same rule, `radio_squelch_read` and
`radio_squelch_step` in `radio_squelch.h`: the same open line, hysteresis and fast close, and closing after
`RADIO_SQL_CLOSE_MS` (50 ms) at whatever rate it polls. `test_fm_rx_speaker_second_receiver` checks its tail at the
speaker.

### 3.6 Mic gain

Settings > Talk & listen > Mic gain: a step 0-10, 2 dB a step, 5 = the board's own levels (`core/radio/mic_gain.c`).
The UI stores it (`settings_t.mic_gain`) and applies it with `radio_set_mic_gain_with_agc()` at start-up and on each change;
the debug link's SETTING op 29 sets it in RAM only.

| Board audio gain hook | FM | AMBE microphone PCM |
|---|---|---|
| With the mode's gain hook | With `hal_radio_t.fm_mic_gain`, the board adds the manual offset to its FM level at transmit start. It applies Mic input where available. Mic AGC and Digital AGC TX leave the FM offset alone. | With `hal_radio_t.mic_gain`, the board adds the offset at DMR entry and refreshes it at transmit start. AMBE Mic AGC uses the midpoint. The PCM gain is the board's `mic_pcm_db` alone. |
| Without the mode's gain hook | FM uses the board's level and Mic input where available. | The PCM gain is the board's `mic_pcm_db` plus the applicable offset. |

**PCM calibration and protection.** `hal_radio_t.mic_pcm_db` is an optional fixed AMBE calibration offset.
It retains each board's measured correction without applying that offset to other boards or codecs. The board's
hardware page records its measurement. The AMBE path combines this offset and any software manual gain into one
requested multiplier (`ambeVoiceSetMicGainQ8`); neither is applied as a separate PCM scaling stage. The codec's
existing internal AGC options remain unchanged. A codec with internal AGC uses the middle manual step, while the
fixed board calibration still applies. The TX level settings below add an optional software RMS target in its
place. The shared AMBE microphone path also serves NXDN, with its own profile (`AMBE_TX_NXDN`) and target. Which
target each profile gets comes from Digital AGC (`core/radio/digital_agc.h`): with the switch On, the board's
`tx_level_default_db` (0 = -30 dBFS) for DMR, NXDN, YSF and P25 and -30 dBFS for M17; Off, each mode's TX level row. Receive
works the same way with `rx_agc_default_db` ([Crucible ADR 003](../crucible/adr/003-digital-agc.md)).

`CONFIG_TX_MIC_LIMITER` defaults to DMR and protects the digital microphone PCM before AMBE or P25 encoding.
One shared block controller (`core/dsp/tx_level.h`) applies the requested manual software gain once, with a
28000-sample peak ceiling, immediate reductions and recovery bounded to about 0.49 dB per 20 ms block, ramped
within each block. Protection also applies at unity, including when the board applies the user gain in hardware.
The manual steps keep their established scaling and rounding below the ceiling when no fixed calibration applies;
a new transmission resets recovery. With the switch disabled, manual PCM scaling retains saturation behavior and
still applies AMBE calibration. P25 automatic RMS leveling uses the same controller and always retains peak
protection ([p25.md](p25.md) 5.2).

P25 uses the saved manual step when its AGC is off or compiled out, independent of AMBE AGC. When enabled, P25 AGC
uses the board's baseline ADC gain and derives a software gain from the measured PCM and the -25 dBFS target.
The local P25 diagnostic follows the same rules with its own AGC setting. The AMBE PCM calibration applies only
to AMBE. The ADC gain must remain low enough to avoid clipping before software can measure the samples.

The debug link exposes the requested AMBE software gain (`voice.mic_pcm_db`), encoder peak
(`voice.tx_enc_peak`) and lowest gain in dB (`voice.tx_mic_low_db`). A bench build with `CONFIG_AUDIO_PROBE` also
reports the mic input peak and signal statistics. The separate `dmr_tx_audio` view exposes the last actual Q16 gain
(`voice.tx_gain_q16`), peak-limited block count (`voice.tx_limited_blocks`) and limiter availability
(`voice.mic_limiter`). A peak-limited block means the
peak ceiling reduced the requested gain, rather than ordinary recovery or RMS attenuation.

The board stores the user offset and applies it on its normal transmit entry. Its codec ADC may also feed VOX;
software PCM calibration does not change the VOX measurement. Without `CONFIG_DMR` and without a hardware gain
hook the Mic gain row is dimmed.

**TX level (`CONFIG_TX_MIC_LIMITER`).** Settings > Talk & listen > DMR TX level and YSF TX level choose the AMBE
leveling target of each profile: Off, or an RMS target of -40 to -10 dBFS in 1 dB steps
(`tx_level_choice_rms()`, `core/dsp/tx_level.h`: choice c is c - 41 dBFS, its RMS round(32768 * 10^(dB/20)), 328 to
10362). Every TX level row (DMR, P25, NXDN, YSF, M17) has the same list. In the menu, OK opens the row, Up and Down
step 1 dB and stop at Off and -10. Each step is stored and applied at once, so PTT during the edit sends the level the
row shows; OK closes the edit and Back puts back the level it opened with. Leaving the screen any other way keeps
the shown level. Off keeps the manual gain with the peak limiter, as above. A
target runs the configured digital TX controller (the shared `tx_level_process` or `TX_AGC2`) and clears the codec's internal AGC option
(`VOCODER_OPT_AGC`) for that transmission, so the two don't fight. The YSF engine selects its profile before it
keys (`ambeVoiceTxProfile`); every other AMBE transmission (DMR, NXDN) uses the DMR profile. The profile is latched
when the transmission starts.

**Adaptive digital TX level, revision 3 (`CONFIG_TX_AGC2`).** Revision 2 plus HF hold. Off by default; a downstream
build turns it on per radio ([feature matrix](../feature-matrix.md)). It replaces `tx_level_process`'s adaptive branch
when an active voice mode has a nonzero TX target. AMBE DMR, NXDN and YSF V/D, full-rate IMBE P25 and YSF VW, and M17
Codec 2 use the same stage. Off (no target) keeps the manual gain with the peak limiter. D-STAR's 2400 bit/s path,
diagnostic captures, analog TX, receive and boards without the opt-in retain their previous behavior. The controller
(`core/dsp/tx_agc2.h`) runs once per 20 ms block after the DC blocker and any enabled rumble filter:

| Part | Behavior |
|---|---|
| Speech level | Tracks the talker's loud blocks; the speech gain is target minus that level, -24 to +33 dB. Rises 3 dB a block, falls 0.3 dB a speech block (3 dB for the first 30 speech blocks, 2.4 dB when recent speech peaks are 12 dB under it) |
| Transients | A block 4 dB over the level cuts the gain at once; if such blocks stay rare (a click, pop or breath) the old level returns when they end, and a cut not confirmed by speech within 200 ms is undone. A low-frequency block (thump, handling) never moves the level |
| HF hold | A speech block whose first-difference power is above its own power (a sibilant: /s/, /sh/) never lowers the level and uses none of the first 30 fast blocks, so the gain doesn't climb during an S, most of all at the start of a transmission. It still counts as speech for the peak, the confirmation and a rise of the level |
| Noise | Minimum statistics over 1.6 s plus 1.5 dB. A block is speech only above -64 dBFS and 4.5 dB over the noise. Lift above the manual gain stops where the noise would pass -35 dBFS |
| Peak limiter | Its own factor: cuts at once so no sample passes 28000, recovers 6 dB a block |
| RMS cap | Every block's output RMS is at most the target + 2 dB, without state |
| Start | Every transmission starts from the manual gain and an empty noise window. AMBE and P25 restart on a live target change or a return from Off, even to the same target. M17 latches its target at the transmission start and applies later changes on the next transmission |

The debug link's `dmr_tx_audio` view adds `voice.tx_agc2` (1 when the latest transmission ran it),
`voice.tx_agc2_capped` (blocks the RMS cap cut since it last started) and `voice.tx_agc2_held` (speech blocks HF hold
kept, the whole transmission); `voice.tx_gain_q16`, `voice.tx_limited_blocks` (peak limiter cuts) and
`voice.tx_mic_low_db` keep their meaning for DMR. P25 and M17 retain their own gain and limited-block counters.
The parameters come from simulation studies of one radio's DMR mic path (TTS speech, synthetic transients and noise).
The other digital paths have host tests, without a physical listening result. The feature matrix says where this is on.

**De-esser (`CONFIG_TX_DEESS`).** Off by default; needs `CONFIG_TX_AGC2`, and a downstream build turns it on per
radio ([feature matrix](../feature-matrix.md)). It runs on the active target blocks that `tx_agc2` levels and on no
others. Off, manual gain and the D-STAR 2400 path never pass through it. `core/dsp/tx_deess.h` runs once per 20 ms
block after `tx_agc2`, so the
leveler can't undo the cut:

| Part | Behavior |
|---|---|
| Split | A 2-pole Butterworth high-pass at 2 kHz; the block is the rest plus the high part. With no cut the block leaves unchanged, sample for sample. No buffer and no added delay: the block is filtered once to measure and again from the same state to apply |
| Detector | A block is cut only when its high part is over the target - 18 dB, no more than 3 dB under the rest of the block, and the block is 6 dB over the noise floor |
| Cut | The smaller of the two excesses, at most 9 dB, on the high part only. A deeper cut ramps in over 2 ms, a shallower one over the block; a cut lifts at most 4 dB a block |
| Noise floor | The minimum of the block levels, rising 0.3 dB a block, set by the first block of the transmission: steady hiss, a fan or noise at PTT is never cut. An S on the first block is left to HF hold |
| Peaks | The output stays inside ±28000; the encoder peak (`voice.tx_enc_peak`) follows a block it changed |
| Start | Starts again with `tx_agc2`: at every transmission, and when the target changes or comes back from Off |

The debug link's `dmr_tx_audio` view adds `voice.tx_deess_blocks`: the blocks of the latest transmission it cut.
Tuned on one split of TTS voices and checked on held-out voices and texts in simulation of one radio's DMR mic path
(the 2026-12-14 de-esser study, its DS1). The DMR path has positive listening feedback without a confirmed build
identifier. Other modes have only simulation evidence.

**Mic test (`CONFIG_MIC_TEST`).** Settings > Talk & listen > Mic test meters the microphone with the transmitter
off. The radio task borrows the receiver as the P25 parrot does: DMR mode, the mic routed to the PCM stream
(`hal_radio_t.pcm_mic_route`), the stream started with the tester's callback (`core/audio/mic_test.c`). Local
capture uses the board's digital-voice mic route. It is refused
while PTT is held, a transmission runs, or the hotspot, the bench or the parrot holds the radio. On exit (Back, the
power key, a debug link detour) it stops the stream and tunes the channel back. While it is open, microphone
adjustments and volume and power requests pass. After eight polls without a block, the meter reports no audio.

Each 20 ms block goes to `core/dsp/mic_meter.h`. Clipping is counted on the raw samples (`MIC_METER_CLIP`, 32000);
the level is measured after a DC block, as the TX paths do, and the software gain the TX path adds
(`radio_mic_pcm_db()`) is added. On a board with hardware mic gain the gain is already in the samples: a change is
written to the modem at once (`hal_radio_t.mic_input`) and the speech level starts again. Blocks of a key beep's
echo are skipped (`beep_mic_echo`). The point measured is after Mic gain and before the TX leveler, so the reading
does not change with Digital AGC TX.

| Verdict | Speech level after gain | Constant |
|---|---|---|
| Talk | no block over -55 dBFS in 2 s | `MIC_METER_SPEECH_DB`, `MIC_METER_TALK_BLOCKS` |
| Too quiet | below -45 dBFS | `MIC_METER_QUIET_DB` |
| Good | -45 to -20 dBFS | |
| Too loud | above -20 dBFS | `MIC_METER_LOUD_DB` |
| Clipping | a raw sample at 32000 or more in the last 2 s | `MIC_METER_CLIP`, `MIC_METER_HOLD_BLOCKS` |

The screen shows the verdict, a bar from -60 to 0 dBFS with the good band, the -30 dBFS target
(`MIC_METER_TARGET_DB`) and a 2 s peak hold, then as many rows as fit: Mic gain, speech level, "Receive paused, no
RF", clipped samples, peak, and an AGC note. With `CONFIG_MIC_AUTO` off and a board that provides analog input
adjustment, Up, Down and the encoder change the saved Mic input step, even with Mic AGC enabled. The meter restarts
its speech measurement at the new input level. Otherwise the keys adjust Mic gain when Mic AGC is off. The screen
meters digital voice and displays **FM isn't measured** on an FM channel. The debug link's `txmic` section carries
the `mictest.*` keys (debuglink.md 3.7).

**Mic input.** Mic input is a step of the board's analog microphone input gain,
`HAL_MIC_INPUT_MIN` to `HAL_MIC_INPUT_MAX` (-7 to +8) relative to the mode's original level. Crucible's default
hardware offset is `HAL_MIC_INPUT_DEFAULT` (-4), which the UI displays as 0. The UI range is -3 to +12. An existing
saved setting keeps its hardware gain on upgrade. It sets the level the codec ADC sees before any software gain, so it is the control
for clipping at the ADC: a target can't undo a clipped input. The board applies it through `hal_radio_t.mic_input` in
the radio task: at once when that mode's mic path is live, else at the next mode entry or transmit start.
`hal_radio_t.mic_input_db` is the dB one step moves (0 reads as 1). In a build with
Mic test and without Mic input auto, the user sets this step in **Mic test**. Other builds with input adjustment
provide a separate Mic input row. On upgrade to a build without Mic input auto, a saved automatic choice returns to
step 0. A saved manual input step stays in force.

**Mic input auto** (optional `CONFIG_MIC_AUTO`, requires `CONFIG_TX_MIC_LIMITER` and `CONFIG_RX_AGC`). Settings > Talk & listen >
Mic input auto, On by default, learns the Mic input step while the radio transmits (`core/audio/mic_auto.h`). Each
digital voice path feeds it the raw mic block through `mic_auto_block`, before any software gain. FM sends no voice
stream, so in FM transmit the radio task feeds it the board's measurement instead (`hal_radio_t.fm_mic_level`, below):

| Event | Action |
|---|---|
| A block reaches 32000 (`MIC_AUTO_CLIP`) | Count a clipped block and step down immediately if the last reduction was at least 60 ms ago |
| Peaks reach -3 dBFS for at least 40 ms | Step down, with at least 60 ms between reductions. Hold off increases for 1.5 s after the last sustained high peak or clip |
| Detected speech averaged for 1 s below the dead band | One step up |
| Speech averaged for 1 s above the dead band | One step down |
| A pause or background noise | The gain and speech average hold. After 600 ms, the one-second timer starts over |

The speech detector measures changes across four samples to emphasize speech harmonics above low-frequency rumble.
The band level must rise 5 dB above a running background estimate, with at least one sixteenth of the raw power
in the band and a block-level change of 3 dB within the last 200 ms. The raw RMS must reach -48 dBFS. A qualifying
block contributes its raw RMS to the speech average. Peak protection always uses the raw ADC peak.

The target is -25 dBFS RMS at the mic input (`MIC_AUTO_TARGET_DB`); the dead band is half a step plus 2 dB either side,
so one step can't cross it. The speech average is in the log domain, weight 1/16 a block, and moves with each step at
once. Digital AGC TX then levels to each mode's target as before. The loop asks the radio task for each step
(`radio_req_mic_input`); it calls no RTOS and touches no settings. The UI saves the learned step after the transmission,
only when it changed (`settings_t.mic_auto`, [settings-store.md](settings-store.md)). FM transmit starts at the learned
step. Crucible release builds currently ship with `CONFIG_MIC_AUTO` off.

*FM transmit.* A board whose FM microphone reaches a meter after the Mic input gain gives `hal_radio_t.fm_mic_level`:
the samples measured since the call before, their mean-square and speech-band power, and their largest magnitude,
on the scale of the digital paths' PCM. The radio task reads it each `RADIO_FM_MIC_MS` (20 ms, one
PCM path block) while an FM channel transmits and feeds `mic_auto_level`: the same loop, constants and time base as
the PCM. The first reading of a transmission only starts the board's meter. Readings taken while a tone is on the air
(the 1750 Hz burst, the roger beep, DTMF, AFSK) are dropped, since a tone can reach the same input. A board without the
hook holds the loop in FM. The hardware pages list which boards provide the hook.

With
Auto on, Mic input is dimmed ("Mic input auto sets the level"). Settings > My radio shows the step in force and the
latest speech average (Mic level, read only) and offers Reset mic level, behind a confirmation that starts on No: the
step goes back to hardware step -4 (displayed as 0). Auto learns again from the next transmission. An old record
reads Auto on when it has no Mic input field or used the old hardware step 0. Other manually chosen values are kept. The debug link's `txmic` section carries the `micauto.*` keys
(debuglink.md 3.7).

**Setting a target.** Two radios: one transmits, the other's receive audio levels row
([rx-agc.md](rx-agc.md)) shows the decoded level of each call before its receive AGC (the `in` figure). Step the
transmitting radio's TX level until the receiver reads the level wanted, then swap. The debug link's
`dmr_tx_audio` view shows `voice.tx_profile`, `voice.tx_target_rms`, `voice.tx_target_dmr` and
`voice.tx_target_ysf`.

Use Mic test to check the mic input level and clipping before transmitting. The transmit screen shows call timing.

The board only stores the offset in the hook; a change takes effect at the next transmission (the PCM gain at the
next block). On an HR_C7000 radio the register is clamped to 0-42 dB (`hrc7000_mic_db`). On an HR_C6000 radio the
register (4:0xE4 bits 3-0) moves in 3 dB steps, so `hrc6000_mic_gain` rounds the offset to the nearest step and clamps
the result to 0-15. On an HR_C6000 radio Mic input moves the same register first (in DMR and in FM), one register
step a step, and Mic gain's offset goes on top of it, both held in 0-15. Steps 0-10 give -3, -3, -2, -1, -1, 0, +1, +1, +2, +3, +3 register steps around the board's level
(-9 to +9 dB). Host audio injected into the microphone input for FM transmit (`fm_tx_inject`) keeps the board's level,
so the setting doesn't move a host's audio. On an HR_C7000 radio the VOX meter reads the same codec ADC, so the
board's mic gain also moves the VOX level; the PCM gain doesn't. The HR_C6000 boards read VOX from an MCU ADC level tap
ahead of the codec, so the setting leaves VOX alone. Without
`CONFIG_DMR` and without the relevant gain hook the row is dimmed.

### 3.7 DTMF transmit (CONFIG_DTMF)

Touch tones on FM while PTT is held (#54, step 1: manual digits). Stored DTMF codes and DTMF decode are not built.

**Keys.** With PTT held on an FM channel, 0-9, \* and # (the QUICK and CONTEXT keys on keypad radios) send their DTMF
pair for as long as the key is held. A key map entry names its digit (`keymap_entry_t.dtmf`); a digit key's is its
own digit. A microphone with extra keys (P4-P7) sends A-D, and so do a keypad radio's green, up, down and red keys
(A, B, C, D: their map entries name them; a repeating key sends one digit for the whole hold). The input engine hands these keys' down and up edges to the input task
before any gesture. When the radio core's `dtmf_ready` is set (`radio_dtmf_ready()`), the input task sends the edge
to the radio core (`radio_req_dtmf(digit, down)`), as it does for PTT, and the engine sends none of that hold's
gestures: no Find, Quick settings or key lock under the TX screen, and the tone follows the key, not the UI. Locked
keys send nothing (`input_set_dtmf_block`, from the UI's key lock). On DMR the digits stay inert during TX, and \* and
# keep their usual meaning.

**Accepted** only while `dtmf_ready`: state TX on an FM channel, PTT held (the radio's key or the host's), no roger
beep or 1750 Hz burst on the air, no pending or active MDC-1200 PTT ID, no host audio (USRP), not a hotspot, and a
board with `tx_dtmf`. A digit pressed during the leading ID delay or burst is ignored and must be pressed again. PTT release and the time-out end a digit still sounding before the roger beep and the DCS
turn-off tail (3.3a) start, so a digit never sounds over either; PTT is up during the tail, so keys send nothing then.

**Timing** (radio core, every poll):

| Item | Value | Why |
|---|---|---|
| Shortest tone | `RADIO_DTMF_MIN_MS` 100 ms | a quick tap still decodes (decoders want 40 ms or more) |
| Shortest gap between two digits | `RADIO_DTMF_GAP_MS` 60 ms | the same digit twice decodes as two (decoders want a 40 ms pause) |
| A key pressed while a tone sounds or within the gap | waits (one digit); the sounding tone ends once it has had its shortest length, the next starts after the gap | rollover from a fast thumb |
| PTT released, time-out, any end of TX | the tone stops with the transmitter | no tone outlives the transmission |

The microphone is muted while a tone sounds and comes back between digits. The speaker plays no sidetone; the TX
screen's second line shows "DTMF" and the last digits sent in this transmission instead of the time left.

**View** (debug link `features` section): `dtmf_ready` and, only while they are not at rest (the view is near the reply's size cap), `dtmf` (the digit
sounding), `dtmf_sent` (digits sent since start-up) and `dtmf_digits` (the last 8 of this transmission). The RADIO op `DTMF` (`docs/spec/debuglink.md`
3.8) presses and releases a digit as a key would, including A-D, which no key gives.

**Board hook** `hal_radio_t.tx_dtmf(digit)`: `'0'`-`'9'`, `'*'`, `'#'`, `'A'`-`'D'` on, 0 = off (the microphone
again); false when the board can't (not in FM TX). The pairs (`hal/hal_dtmf.h`, ITU-T Q.23):

| Low \ high | 1209 Hz | 1336 Hz | 1477 Hz | 1633 Hz |
|---|---|---|---|---|
| 697 Hz | 1 | 2 | 3 | A |
| 770 Hz | 4 | 5 | 6 | B |
| 852 Hz | 7 | 8 | 9 | C |
| 941 Hz | \* | 0 | # | D |

| Chip | How | Deviation |
|---|---|---|
| HR_C7000 | the DTMF sender as for `tx_tone` (`modem-hrc7000.md` 8.3): the low tone's step in FM_TONE1's high half, the high tone's in FM_TONE3's, digit "1" sent; TONE_SEND_CTRL b6 = 0 mutes the microphone | SUBVOICE_COEF b15:8 as for the 1750 Hz burst (`hrc7000_dtmf_dev`) |
| AT1846S | tone1 = low, tone2 = high, voice_sel 011 (both tones), the HR_C6000 microphone input muted | reg 0x59 bits 15:6 = `DTMF_DEV` |
| BK4819 | tone 1 and tone 2 on (0x70), frequencies in 0x71 / 0x72, microphone ADC off | levels 0x70 = 0x9090, 0x40 = 0x348A |
| HR_C5000 boards | none: no FM TX tone path yet | |

**Twist** (the high tone's level over the low tone's) is judged on the audio a receiver hears, after its de-emphasis
(6 dB per octave, 750 us), where the usual DTMF receiver limits apply: the high tone -8 to +4 dB from the low one (the
North American telephone criteria; other countries' are similar or wider). A tone that goes through the transmitter's
pre-emphasis reads 3 to 7 dB higher on the carrier than it is received. Measured on the SDR bench (2026-10-21 and -22,
12.5 and 25 kHz; `sdr_fm_check.py --dtmf` prints both; digits 1, #, 5, D, 0):

| Chip | On the carrier | Received | Why |
|---|---|---|---|
| AT1846S | -0.1 to +0.2 dB | -4.6 to -2.8 dB | equal tones, injected after the pre-emphasis. "A" (697 + 1633 Hz) would be about -7 dB |
| HR_C7000 | +5.0 dB, every digit | +0.4 to +2.1 dB | the chip's DTMF sender sets the low tone below the high one by design (`modem-hrc7000.md` 8.3), after the pre-emphasis |
| BK4819 | +3.6 to +7.0 dB | +0.7 to +2.3 dB | equal tones (0x70 = 0x9090) through the microphone's pre-emphasis, as a DTMF microphone's would be |

None of them needs a correction in the driver. The HIL test (`test_fm_tx_dtmf`) checks the received twist;
`test_fm_tx_dtmf_stop` checks on air that a held digit ends with the carrier at PTT release and at the time-out.

### 3.8 MDC-1200 PTT ID (CONFIG_MDC1200, CONFIG_MDC1200_RX)

An FM channel can identify itself with an MDC-1200 data burst when a transmission starts, when PTT is released, or
both, and can decode the bursts it receives to show who is calling. The channel holds the settings
(`open-firmware-cps.md` 7.3.3.2): the ID type (none, MDC-1200), when it is sent, the 16-bit unit ID, and whether
received IDs are decoded. Sending and decoding are separate: a channel can do either, both or neither.

The radio-wide ID (Settings > Talk & listen > MDC-1200: Send ID and Own ID, `settings-store.md` 3) is for the FM VFO
and FM channels without an ID of their own. A channel with an MDC-1200 ID uses its own ID and its own timing, also
when that timing is Off. With no ID anywhere, nothing is sent. Decoding is a channel's choice only.

The MDC roger (Settings > Talk & listen > MDC-1200 > MDC roger, off by default) sends the ID at PTT release in place
of the roger beep, the classic two-way radio chirp at the end of a transmission: the channel's own ID if it has one, else the radio-wide ID, whatever
their timing says. The start burst still follows the timing. The roger beep does not sound after it; with no ID to
send, the roger beep plays as before. Only the default end tone gives way: a signaling-tones chain set for FM still
plays. Its origin is in [CREDITS.md](../../CREDITS.md).

| Switch | What | Default |
| --- | --- | --- |
| `CONFIG_MDC1200` | Sending, the channel fields and the radio-wide ID. Needs `CONFIG_APRS_AFSK` | On in Crucible where APRS on FM is built |
| `CONFIG_MDC1200_RX` | Decoding. Needs `CONFIG_APRS_RX` | On with both |

The burst (`core/mdc/mdc1200.c`):

| Part | Content |
| --- | --- |
| Line code | 1200 bit/s, one tone per bit: 1200 Hz when the bit equals the one before, 1800 Hz when it differs |
| Preamble | 7 bytes 0x55 |
| Sync | 07 09 2A 44 6F |
| Data | 112 bits: op, argument, unit ID high and low, CRC low and high, 0, each bit followed (7 bytes later) by a parity bit over it and the bits 2, 5 and 6 before it; the 112 bits interleaved 16 apart |
| CRC | CRC-16/CCITT, bit-reversed, start 0, inverted, over the first four bytes |
| PTT ID | op 0x01; argument 0x80 at the start of a transmission, 0x00 at its end |
| Length | 208 bits, 173 ms |

The board sends it through `hal_afsk_t.tx_start` (1200 baud, mark 1200 Hz, space 1800 Hz), the sender APRS uses, so
the switch needs `CONFIG_APRS_AFSK`. The microphone is muted while a burst plays; the sub-audio tone stays on.

| Rule | Value |
| --- | --- |
| Start burst | after the carrier has been up 100 ms, 300 ms on a channel with a TX tone (the far squelch opens first) |
| End burst | at PTT release, before the roger beep and the sub-audio tail (with the MDC roger, in place of the roger beep). Only when the user lets go: not at the time-out or after a 1750 Hz burst |
| Level | `hal_afsk_t` level 50 on a 25 kHz channel (the board's nominal, about 3 kHz peak), 25 on 12.5 kHz |
| PTT released during the start burst | the burst is cut; the end burst (if set) follows |
| PTT pressed again during the end burst | the burst is cut and the transmission goes on, with no second start burst |
| DTMF | no digit while a burst is pending or on the air |
| 1750 Hz burst | drops a pending or playing ID |
| Host audio (USRP), hotspot | no ID |
| Sender refuses or never ends | the transmission is an ordinary one; a burst still busy after 600 ms is stopped |

With APRS built, the burst's 26 bytes of tones use the APRS transmit buffer: PTT has ended any APRS transmission, and
none starts during one of ours. Untested on air: the pretimes and the 12.5 kHz level are first values.

#### Decoding (CONFIG_MDC1200_RX)

On a channel set to decode, the receive audio APRS receive uses runs through `mdc1200_dec` every poll while the
channel is received. The source is chosen as APRS chooses it (`aprs_rx_lend_start`): the board's `hal_afsk_t` rx path
(not squelched) where the board has one, else FM receive audio from the audio stream at 8 kHz. The decoder takes the
source's sample rate, 7200 to 12000 Hz (`mdc1200_dec_init`; 8000 and 9146 Hz are tested), and builds its bit kernels
for it at start.

| Step | How |
| --- | --- |
| Bits | The tones are phase continuous, so the wave ends each bit rising or falling as the bit is 1 or 0. The samples of one bit (7 at 8 kHz) are correlated with a 1200 Hz and an 1800 Hz sine ending at the bit's end; the sign of the stronger is the bit. A 250 Hz high pass comes first (hum, sub-audio tones) |
| Timing | No clock recovery: 6 bit timings a sixth of a bit apart run side by side, each with its own sync search. Holds for a baud rate within 0.1 % |
| Sync | The last 40 bits against the sync word, 3 bits may differ; all but 3 differing is the word inverted (an inverting audio path), and the data is inverted back |
| Data | 112 bits de-interleaved; each data bit is in four parity checks, and one with three or more failing is flipped (majority decoding); then the CRC must match. A failed CRC gives nothing |
| Result | The unit ID of any packet (a PTT ID at either end of a transmission, or another message type); the other timings drop the same burst |

| Rule | Value |
| --- | --- |
| Runs | FM channel with decode on, receiving (not transmitting, PTT up), no scan or dual watch, no hotspot, not AM or broadcast receive |
| APRS | On the frequency APRS receive listens on, the audio path is APRS's and nothing is decoded |
| Squelch | Decoded with the squelch closed too (another group's tone, a weak signal) |
| Battery saver | Off while the decoder runs: a sleeping receiver would miss the burst at the start |
| Speaker | The channel's audio plays through the modem's codec while the decoder runs, as on the APRS frequency (the board's `hal_afsk_t` rx route) |
| Memory | The decoder's 180 bytes and the sample buffer are the idle APRS demodulator's (`aprs_rx_scratch`); the board's audio ring comes from the heap while it runs |

What the screen shows is in `radio_view_t.mdc`: `source` is the ID heard in the reception in progress, `last_source`
and `last_ms` the last one heard on the channel.

| When | Home screen |
| --- | --- |
| Receiving, an ID heard in this reception (or up to 1 s before the squelch opened) | `ID 0644` in place of "Receiving", where the layout has that line |
| Idle, an ID heard on this channel | `Last ID 0644 2s ago` |
| Channel change | The last ID is forgotten |

The ID is 4 hex digits. There are no names for IDs yet. Untested on a radio.

### 3.9 Bluetooth PTT and keys (CONFIG_BT_PTT)

A board with a Bluetooth module on a UART reads its text lines (`drivers/input/bt_at`) and adds what they say to its
key scan, so the core sees PTT and keys as from any other key. Which radios have a module:
[feature-matrix.md](../feature-matrix.md); the module's lines are on each radio's hardware page.

| Source | Held while |
|---|---|
| A PTT button (key fob) | its press line until its release line |
| A hands-free button | latched: one press on, the next off |
| A Bluetooth hand mic | its PTT press line until its release line, sent through the module's data tunnel |

Any one held is PTT. A link that ends, or the module restarting, releases all three: a link lost mid-transmission
doesn't hold the transmitter on, and the core's TX time-out still applies. A hand mic's knob steps and Monitor key
are under **Keys** below. The parser also counts the links up (a connection line with an address adds one, a
disconnection removes one, a restart clears them). A board whose module shares an audio line with a
transmit path may power the module off for a transmission while no link is up, so the module starts clean after it.
Present, PTT, the last key, the links, those power-offs and the counts are in the debug link's `input.bt_*` keys
(`hal_input_t.bt_stats`). Pairing and Bluetooth audio aren't part of it.

**Reading.** Lines up to 300 bytes are taken; the first 64 are kept for parsing. A data line that gives a payload
length (the module's classic and LE data tunnels) is followed by that many bytes, read by count, not by line ends,
so a payload may hold any byte. The hand mic's lines are parsed inside those payloads; other payloads are data for
the host. An add-on board between the module and the UART may send AX.25 frames the board received itself, a fixed prefix
then the frame between flags: these are read as binary, their FCS checked and counted, and not decoded (the core
decodes APRS from its own receiver).

**Keys.** Besides PTT, a hand mic sends four key codes: two step the channel knob one detent each way (added to the
board's encoder count), two press and release Monitor (a key of its own, mapped to Monitor in the key map).

**Session** (`bt_at_session.h`, pure, ticked from the key scan):

| Step | What happens |
|---|---|
| Start | The module's supply is on from power-on; the module gets 1.1 s to start, or until it reports ready |
| Probe | A version query every 200 ms, five times. Any line means a module (or a board in front of one) |
| Restart | No line: the board cuts the module's supply for 400 ms and the probe runs once more after the start time. Still no line: no module, for good |
| Set-up | With the setting on: a board in front gets its own module-on command first; then queries of the PIN, LE name and connection, a query of the role, the normal role set only when the answer isn't normal or there was none (the module restarts and reports ready), automatic reconnect, mid-range microphone and speaker gains, the headset speaker path off. These last four have no query form the radio uses, so they are sent each time. Each command waits for its reply and goes again a few times; an error reply ends the wait |
| On | PTT, keys and data. A ready report nobody asked for (the module restarted) runs the set-up again |
| Wake | The board cut the supply for a transmission and restored the supply after it. The module's ready report, or an answer to a version query 3 s on, resumes the set-up at the role query, so a module back in the normal role isn't restarted again. No answer: the restart above |
| Off | The setting off: the module's lines are ignored (no PTT, keys or links). Nothing is sent and the supply stays on. On again runs the set-up |

A module on a microphone line loads that line, so its supply and state move the transmit level. The session acts
(sends a command, changes the supply) only while no audio path is live (not keyed or keying, no receive audio to the
speaker) and 3 s after one last was; the board checks again right before each send and holds the command when audio
went live since. What is left: a transmission keyed during the send itself (about 1.5 ms), and the module's own
reaction to a command already sent, such as the restart after the role is set. The user's off leaves the module
powered, so the levels the radio was calibrated with hold.

A board may also cut the module's supply for a transmission of its own and restore the supply when the transmission
ends, while the module serves no link. That transmission's samples are scaled for the module being off. The module
then starts again by itself after the transmission, whatever the session does: a reply keyed in its first second
meets a module starting up. The session only resumes the set-up from the role (Wake) and doesn't restart the module
a second time when the role is already normal. A module that is off or not set up serves no link.

**Setting.** Settings > Connections > Bluetooth (`UI_SET_BLUETOOTH`, `settings_t.sound_flags` bit 2 `SETTINGS_BT_OFF`, clear = on; an older record reads on) calls
`hal_input_t.bt_enable`. The row is dimmed while no module has answered (`hal_bt_stats_t.present`).

**Data link.** The first payload from the module marks a data link up (a serial link prints no connection line); an
error reply to a payload sent (the module's data send command, the length then the bytes) marks the link down. A
restart clears the link. The link counts for `input.bt_links` and keeps the board from cutting the module's supply for a
transmission. The board answers the hand mic's hello through the tunnel. No core service uses the data tunnel yet:
a KISS bridge would add a decoder, an inbound ring and a send buffer, more RAM than the boards with a module have
free.

## 4. Beeps (CONFIG_BEEP)

| Beep | Sound | When |
|---|---|---|
| key | 1000 Hz 25 ms | `radio_req_beep(BEEP_KEY)` from the UI, if `key_beep` |
| error | 400 Hz 150 ms | UI errors |
| TX permit | 40 ms silence, then 1570, 1050, 1570 and 1320 Hz, 40 ms each (200 ms) | DMR: the channel is granted. P25, NXDN, YSF and M17: a PTT transmission's engine reports its voice on air (`AIR_TX_ON`); M17's encoder hears silence while it plays (`radio_m17_set_mic_gate`). Not for a channel with "no beep", or with `talk_permit` off (Settings > Sound > Talk permit tone) |
| TX permit, before keying | The TX permit's tones (200 ms) | The TX permit on boards with `CAP_BEEP_NOT_ON_AIR`, whose beeps can't sound while the radio transmits: once the call is admitted, the stack holds the key-up (`dmr_call_config_t.permit_hold_ms`, `permit_busy`) while the radio still receives and this tone plays. It keys once the tone and the driver's buffers have played out (`hal_audio_t.spk_pending`): at least 40 ms, at most 400 ms (`DMR_CALL_PERMIT_MAX_MS`). P25, NXDN, YSF and M17 hold the same way at PTT (`air_hold_ms`, the same limits); PTT released in the hold keys nothing. The same conditions as the TX permit |
| TX deny | 300 Hz 400 ms | any TX refusal but a busy channel (3.1), unless Settings > Sound > TX denied tone is off (settings area key 0x0006) |
| call end | 640 Hz 100 ms, then 950 Hz 50 ms (150 ms) | DMR, P25, NXDN, YSF and M17: a played call ended (a reception only shown gives none) (unless "no beep", or Settings > Sound > Call end tone is off: settings area key 0x0003) |
| TOT warning | 1000 Hz 100 ms twice | 3.2, unless Settings > Sound > TOT warning tone is off (settings area key 0x0004) |
| battery low | 800 Hz, 600 Hz | entering low, then every 2 min, unless Settings > Sound > Battery tone is off (settings area key 0x0005) |
| battery critical | 600 Hz three times | entering critical, then every 30 s; the same setting as battery low |
| custom | up to 10 steps, 900 ms | a signaling tone on the speaker (4.3); not a fixed pattern: it has no entry in the pattern table or the beep reel |
| scan hold | 1400 Hz 40 ms | the scan stops on a signal, if `scan_beep` (Settings > Sound > Scan stop tone, off by default) |
| emergency | 1500 / 900 Hz warble, 6 x 160 ms | someone's emergency heard (alarm or emergency call), if the emergency setting's tone is on (Settings > Sound > Emergency tone, `dmr-emergency.md`) |
| message | 1000, 1300, 1700 Hz rising, 60-90 ms each | a text message arrived: the UI asks for it (`radio_req_beep(BEEP_MESSAGE)`) when Settings > Sound > Message tone is on |
| system back | 1000 Hz, 1400 Hz, 60 ms each | a trunked system found again from its fallback channel ([dmr-trunking.md](dmr-trunking.md) 12.5) |
| GPS fix | 1200 Hz for 45 ms, 30 ms silence, then 1800 Hz for 80 ms | the first receiver fix after power-on, with Settings > Location > Fix beep on. Plays on the speaker when the radio is idle. See [Position](position.md#4-the-board-gpss-state-and-satellites) |
| call alert | 1400 / 1100 Hz trill, 40 ms steps, twice with 200 ms between (680 ms) | DMR: a call alert received: the UI asks for the ring (`radio_req_beep(BEEP_CALL_ALERT)`) with the banner; also every 2 s while a Tier III individual call rings this radio ([dmr-trunking.md](dmr-trunking.md)). No setting of its own: only Tone volume 0 (or a volume of 0, where beeps follow the volume) silences the ring, so a setting meant for messages never hides a page |
| sweep | 400 ms silence, then 150 Hz to 3.8 kHz over 4 s, phase continuous | the speaker test, from the debug link only (op 22, which can delay it); `test_speaker_sweep` measures the speaker's response and whether the audio path plays it whole |

The four tones with a settings area key (`radio_tone_rows` in `core/radio/radio_keys.h`,
[codeplug-settings.md](codeplug-settings.md) 3) are silenced in `beep()` by `radio_settings_t.tones_off`, saved with
the radio core's settings (`sound_flags` bits 4..7). A key that is present holds over it: the radio core applies the keys at
start, on a codeplug reload, when `codeplug_kv_serial()` moves on and on every settings change (codeplug-settings.md
5.2). Every request for those beeps is
silenced, the debug link's (`RREQ_BEEP`) too.

Synthesis: a 64-entry sine table with linear interpolation, 2 ms fades (no clicks); level 100 is about half of full
scale so a beep mixed over voice doesn't clip. Beeps follow the radio's volume up to `beep_level`. A radio with an analog
knob (no `hal_radio_t.volume`) and one whose volume hook also scales the PCM path (`volume_pcm`: an HR_C6000
board's RX gain, an HR_C7000 board's line out gain) play the beep at `beep_level`, and the volume acts on it in the
speaker path. Beeps stop getting louder above volume step 14 (`RADIO_BEEP_VOLUME_STEP`, 44 %) on a `volume_pcm` board that
gives the gain its volume adds to the PCM path at the speaker (`hal_radio_t.volume_db10`, tenths of a dB): above that
step, each beep's samples are played softer by the gain over step 14's (`radio_beep_pcm_level`, rounded to a whole
level, never below 1), so the beep sounds as at step 14. The speaker volume itself never changes for a beep, so voice
playing at the same time (a DMR call with a beep mixed in) keeps its level. Steps 1-14 play `beep_level` unchanged. The
curve comes from the board: on an HR_C6000 board the curve is measured at the speaker (about 0.77 dB per RX gain step, 26.9 dB
from step 14 to the top). A radio with an analog knob the MCU only reads (`hal_power_t.volume`, no
`hal_radio_t.volume`) gives the knob's gain at each position the same way, and the core softens each beep by the gain the
knob adds over 44 % (step 14's percent). A `volume_pcm` board without the hook has beeps follow the volume to the top. This holds for
FM and DMR beeps alike. On a radio where the MCU sets the volume somewhere the PCM path doesn't pass, the core plays each beep at the
volume percent last given to the board, capped at `beep_level` (`radio_beep_level`): volume 0 gives no beep. When the DMR voice stream runs, the beep is mixed into it (`ambeVoiceSetMixer`). A DMR call
leaves that stream running until the radio leaves DMR, so most beeps on a DMR channel are mixed. A voice stream that
takes over from a beep's own stream (the talk permit, then the over) sets the speaker route on its first block: on only
while a call plays or a beep is mixed. The beep's stream leaves the route as it was, and an amplifier that follows the
route stayed powered until the radio left DMR. A mixed beep the
amplifier isn't ready for (more than one lead-in block, below) gets the same lead-in as silence mixed in with the speaker
routed. Otherwise a mixed beep with the speaker not routed yet takes one silent lead-in block, so a board that drops its
speaker queue when the route comes on loses silence, not the tone's start; within `BEEP_ROUTE_HOLD_BLOCKS` (80 ms) after
the last mixed beep the route is still up and the tone starts in the first block. `beep_mix` keeps the route up for
those blocks, so a short beep's queued tail plays out. A beep mixed while the radio transmits (the talk permit, which
sounds once the voice is on air) reaches the microphone through the air: a handheld's speaker sits next to the mic.
One mic gate in the core (`tx_mic_gate_for` in `radio_sm.c`) serves every voice path that transmits: the AMBE one
(DMR, NXDN, YSF; `ambeVoiceSetMicGate`), M17's (`radio_m17_set_mic_gate`) and P25's (`p25VoiceSetMicGate`). While it
is closed the encoder gets silence, so the beep never goes on air with the voice. It closes on `beep_mic_echo`: from
the block after a beep first sounds, on the voice stream (mixed) or on the beep's own stream, until the board holds
none of its audio any more (`hal_audio_t.spk_pending`) and `BEEP_ECHO_BLOCKS` (5, 100 ms) have passed. The stream's
delay from a speaker block to the mic block that hears it is two blocks; the rest of the tail is the speaker's and
the room's ring. On a board whose talk permit plays before keying (`CAP_BEEP_NOT_ON_AIR`), keying waits for the beep
and its buffered audio (`permit_busy`), not for the tail: the tail left when the beep's own stream stops runs on in the
voice stream's first blocks, which go out as silence. A key-up held for the tail would delay every transmission;
those blocks fall in the time the user takes to start talking after the permit. A muted block skips the encoder
input leveling (the software mic gain, its peak limiter, AGC and DC blocker): their gain and state carry over to the
speech after the beep. `voice.tx_mic_muted` (DMR, NXDN and YSF, `dmr_tx_audio` section), `p25v.tx_mic_muted` and
`m17.tx_mic_muted` count the muted blocks of the latest transmission. The test signal replaces the mic and is not
muted, nor is a host audio session's audio ([usb-audio.md](usb-audio.md)), which never
hears the speaker. DMR on a board whose audio path drops the speaker's audio while DMR is on air
(`hal_audio_t.speaker_blocked`) has no gate: its speaker sounds nothing while DMR transmits. A board with a second
speaker output (4.4) keeps the gate, held also while that output is powered (`spk_aux_pending`): its sound reaches the
speaker later than the stream's would. NXDN, YSF, M17 and P25 have the gate on every board. A mixed beep's silent lead-in (a cold amplifier) mutes the mic too, which keeps the
amplifier's turn-on click off the air. Without the voice stream the beep
starts the board's PCM audio stream itself, routes the speaker for silent lead-in blocks before the tone (one 20 ms
block, or `hal_audio_t.speaker_lead_ms` rounded up to blocks, at most 200 ms, for an amplifier that unmutes slowly), holds
the route for four silent blocks after the pattern, and then stops the stream. A beep in that hold plays at once, with no
lead-in. When the DMR or P25 voice stream starts while a beep's own stream runs (the first key-up after power-on or an
FM channel), the voice stream takes the running stream over; its first block sets the speaker route to what the voice
stream wants, so a route the beep had on doesn't stay on (and keep the amplifier on) after the beep. A board
with `speaker_hang_s` (a mobile on a supply; 0 on battery radios) keeps its amplifier powered and
silent (`speaker_warm`) from any key, PTT, reception or beep until that many seconds after the last one, so a key click
or the DMR talk permit tone plays at once: while it is warm, beeps take the one-block lead-in. If that stream delivers no
block for 200 ms (8 radio polls), its clock has stopped: the beep stops the stream, gives the speaker route back and
drops the pattern, so a codec that goes quiet can't leave the analog receive audio muted. A start that fails (no codec
clock) is stopped the same way, in case a block already ran. Counters in the view:
`beep.played` (started), `beep.no_stream` (no audio stream could be started: on a board that can't stream PCM in FM
mode this counts instead; on the tone route, the sweep, which a tone hook can't play; on an HR_C6000 board whose FM audio comes through the chip, the stream runs and the beep
plays through the chip's prompt FIFO, [modem-hrc6000.md](modem-hrc6000.md) 8), `beep.blocks` (audio blocks with beep in them), `beep.stalls` (streams given up that way),
`beep.busy`; in the `audio` section, `beep.shared` (patterns mixed into the voice stream), `beep.leads` (lead-in blocks
played), `beep.tone` (1: the beeps are the radio's own tones, with no stream or blocks) and, on a board with an
amplifier hang, `beep.warm` (1: the amplifier is held warm) and `beep.warms` (times it was powered up for that).

A board with no PCM speaker audio (no `board.audio`) can give `hal_radio_t.beep_tone(hz, level)` instead: the core
then plays each segment of the pattern as one tone on the board's own tone generator, `hz` 0 for a silent segment and
once at the end, timed by the radio poll: a segment ends on the first poll at or after its length, counted from the first poll after
the pattern starts. The poll it starts in doesn't count, so a segment never plays shorter than its length (up to one poll
longer). `level` is the
same level a PCM beep would play at. A board whose tone needs time to settle sets `hal_radio_t.beep_lead_ms`: each
tone first runs that long at level 0, and a silent segment before a tone shorter than the lead is stretched to it. The
board ignores the hook while it transmits. `beep.played` counts these beeps too.

To hear the beeps in context, `tools/beep_reel.py` makes a video of the UI simulator's screen in which every beep sounds
in a scene that sounds it on a radio, captioned (`build/beep-reel/beep_reel.mp4`; needs ffmpeg built with libass). It
uses `beep.c` only through `beep_init`, `beep_play` and `beep_service`, so the patterns and their synthesis can change
freely. The scenes are in `tests/host/beepReel.c`; a new beep needs one there, or the host tests fail. A pull request
that changes the beeps gets the reel before and after (`beep-reel.yml`, [ci.md](../dev/ci.md) "Beep reel").

### 4.1 Vibration (CONFIG_VIBRATE)

On a radio with a vibration motor (`hal_power_t.vibrate` not NULL), the alerts that already reach the user also
vibrate. The UI decides, as it does for the message tone: `handle_event` (`core/ui/ui_app.c`) calls
`ui_svc_vibrate()` for each event below when Settings > Sound > Vibrate is on, and `ui_svc_radio.c` passes it to the
radio core as `radio_req_vibrate()` (`RREQ_VIBRATE`).

| Pattern | Pulses | When (UI event) |
|---|---|---|
| message | 150 ms, 150 ms rest, 150 ms | a text message arrived (`UI_EV_MESSAGE`) |
| call | 500 ms | a call alert (`UI_EV_CALL_ALERT`) or a private call to us (`UI_EV_PRIVATE_CALL`) |
| emergency | 400 ms four times, 200 ms rests | someone's emergency heard (`UI_EV_EMERGENCY`, `dmr-emergency.md`) |

The board's `vibrate(ms)` runs the motor for one pulse and returns at once (the board stops it, from a timer). `vibe.c` times the pattern from the radio poll (25 ms): each pulse starts when the previous one's on and rest
times have passed, measured from that pulse's start, so the timing doesn't drift with the poll. A new pattern replaces
one still running and starts at the next poll. A vibration request is not user activity: it doesn't reset the battery
save idle time, abort an APRS transmission or cancel a roaming search, like a beep. On a radio without a motor the
pattern is dropped at the next poll.

The setting is `SETTINGS_UI_NO_VIBRATE` in `settings_t.ui_flags` (`settings-store.md` 3), on by default: an "off" bit,
so records saved before it existed keep it on. The Settings row is in Sound when the image has `CONFIG_VIBRATE`, and
is dimmed ("This radio has no vibration motor") when the board has no motor (`UI_FEAT_VIBRATE`, reported by
`ui_svc_feat_radio`). `CONFIG_VIBRATE` is off by default and on in the config of radios with a motor
([build-config.md](../build-config.md)). The debug link shows `vibe.built vibe.motor vibe.played vibe.busy` in the
`features` view and plays a pattern with RADIO op 29 (`debuglink.md` 3.7, 3.8), whatever the setting.

### 4.2 Speaker volume

Where the MCU can set the speaker level, the radio core owns it. The board gives it a `hal_radio_t.volume(percent)`
hook; `hal_power_t.volume()` says where the level comes from (`radio_volume_src_t`, the `volume.src` view key):

| `volume.src` | Board | Level in force |
|---|---|---|
| `none` | No hook (the volume control works in analog hardware, after the chip) | Not set by RadioFoundry. The debug link operation answers "unavailable". A board may still report the knob's position (below) |
| `knob` | A hook and a knob the MCU reads | The knob's 0..100 % |
| `soft` | A hook and no knob (`hal_power_t.volume()` = -1); `radio_volume_soft()`, reported to the UI as `UI_FEAT_VOLUME` | The stored step |
| `override` | As `knob`, with the debug link's level in force | The step the debug link set, whatever the knob does |
| `hold` | As `knob`, with the keys locked and Settings > Key lock > Knob when locked Off | The level in force when the hold began, whatever the knob does |

| Item | Value |
|---|---|
| Steps | 0 (mute) to `RADIO_VOLUME_MAX` (32), default `RADIO_VOLUME_DEFAULT` (16). The step count is that one constant: the stored form, the screen bar, Settings, the debug link, and the boards' maps follow it |
| Percent | The hook gets round(step * 100 / `RADIO_VOLUME_MAX`) (`radio_volume_percent`): step 1 is 3 %, step 16 is 50 %, step 32 is 100 %. The board decides what a percent means; step 0 must be silent. A board whose level has steps of its own maps the percent back to a step at `RADIO_VOLUME_MAX` and keeps its curve in one place, with its top as a constant, so a top that distorts is lowered in one line |
| Stored | `settings_t.volume` (`settings-store.md` 3): 0 = the default, else `0xC0 \| (step + 1)`. Older forms read as the nearest step of 32: `0x80 \| (step + 1)` with bit 6 clear (the 16-step version, steps 0..16) as step * 2, and a byte 1..11 from the first version (steps 0..10) as round(step * 32 / 10). A byte out of range reads as the top. The next save writes the new form. Settings > Sound > Volume (`UI_SET_VOLUME`) and the volume screen write it, `soft` radios only |
| To the board | `follow_volume` (radio poll) calls `hal_radio_t.volume(percent)` at start-up and after each change (the knob's changes of 2 % or more, and its ends); the same level twice calls nothing |
| A change | `ui_svc_setting_set(UI_SET_VOLUME)` saves the step and posts `RREQ_VOLUME` (`radio_req_volume`), so it is in force at once. The request counts as neither user activity nor an interruption: a transmission or a roaming search goes on |
| Override | `radio_req_volume_override(step)` (`RREQ_VOLUME_OVERRIDE`) holds a level over the knob until `-1`; RAM only, so a restart gives the knob back. Without a knob there is nothing to override, and the request changes nothing |
| Hold | `radio_req_volume_hold(true)` (`RREQ_VOLUME_HOLD`, from the UI's key lock through `ui_svc_volume_hold`) keeps the level in force and ignores the knob; `false` follows the knob again, and its level goes out at once. RAM only; ignored without a knob or under an override |
| Knob position | `radio_view_t.volume_knob`: the knob's 0..100 % with the same 2 % filter, in force or not (also while held), -1 without a knob the MCU reads. It needs no hook: a board whose `hal_power_t.volume()` reports the position of a knob that sets the level itself has it too. While held, a change shows the unlock hint, as a key does. `radio_volume_follows_knob()` (`UI_FEAT_VOLUME_KNOB`) says whether the level follows such a knob (a hook and a knob); Settings > Key lock > Knob when locked (`UI_SET_KNOB_WHEN_LOCKED`) is shown only then, and a radio without the feature shows no unlock hint for a turn: it can't hold the level |
| Potentiometer mapping | `core/radio/volume_pot.c` for a board that reads the volume potentiometer on an ADC: two linear segments (min..mid is 0..50 %, mid..max 50..100 %, where mid is the reading at mid-rotation), an optional mute zone at the bottom with 5 counts of hysteresis; without it the position never reads 0. A knob measured at more points (`volume_pot_step_percent`): up to 8 readings at evenly spaced points of the turn, linear between them, read as a number of steps with a hysteresis in percent so a knob resting on a boundary holds its step; the stops give the end steps, the bottom step is 0 %. Test: `volumePotTest` |
| Second knob | A radio with a volume knob per side (side B's level set by the board itself; [feature matrix](../feature-matrix.md)) gives `hal_power_t.volume_b()`; `radio_view_t.volume_b` is its 0..100 % with the same filter, -1 without one. The UI only shows it: when either knob turns, the bar is two rows, "Vol A" over "Vol B" in the smallest font at the bottom of the screen, the side whose knob moved in the focus highlight (`ui_draw_volume_bar`). Home in dual watch shows one activity line less while they are up. A radio without one draws the one bar as before |
| Beeps | Key and status tones keep their own level (Tone volume, 4) and are mixed at the board's speaker path as before |

**Debug link.** RADIO op 30 (`debuglink.md` 3.8) sets a step 0..32, or `0xFF` for "back to the knob". On a `soft` radio
it stores the step as the UI does (`0xFF` stores the default); on a `knob` radio it sets the override; on a radio with
`volume.src=none` it answers unavailable. The `features` view shows `volume.src`, `volume.max`, `volume.step` (the
stored step), `volume.override` (-1 = none), `volume.sent` (the percent last given to the board, -1 = none yet),
`volume.soft`, and on a `none` radio that reads its knob `volume.knob` (the position). `rfoundry_debug.py volume [N|knob]` prints them and sets.

The volume screen (`SCR_VOLUME`) opens on `ACT_VOLUME`, a board key map entry (a radio with a knob answers with a
toast). Up, Down and the encoder change the step by one and save it on each step; OK, Back or the same key close it,
and so does 3 s without a key. The screen shows the step as a large number over a bar of 32 segments. Where a segment's pitch would be under 4 px (the
128x64 display, and the knob's bar in the hint row at 160 px wide), the bar is one outlined bar filled to the step's share
of it: a hollow segment narrower than that can't be told from a filled one. On the radio without the feature the setting is left out of Settings.

**The knob's bar** (#354). On a `knob` radio, when the level the radio core passed on changes (`radio_view_t.volume`,
with `volume_src` `knob` before and after), or on a `none` radio when the position it reads changes
(`radio_view_t.volume_knob`), the UI shows the same bar, the label and the step over whatever
screen is open, for 3 s after the last change (`VOLUME_MS`); no screen is pushed, so a call or a menu goes on. It
takes a row no screen puts its content in: the hint row's place when the frame drew a hint row (`ui_hint_draws`),
else the status strip's (Quick's tiles at 160x128, a list with the hint row off), so nothing is cut. The step is `radio_volume_step_of(percent)`: 0 only at 0 %, at least 1 above it, 100 % is 32. The
first level after start-up and a change of source (the override set or given back) show nothing, and a bar that is
showing goes when the override takes over; nor does a `soft`
radio, whose volume screen does the job. The bar asks for the backlight (`ui_app_take_wake`): turning the knob is using
the radio. No new view field: `follow_volume` already filters the knob (2 %, the ends). Tests: `uiFlowTest`
(`volume_bar_checks`, every display class, a seeded property run), `radioCoreTest` (`test_volume_step_of`), gallery
`volume_bar`, `volume_bar_call`.

**Decoded voice's gain.** A board whose speaker plays decoded digital voice quieter than its FM sets
`hal_radio_t.spk_voice_db`: that many dB on DMR's, NXDN's and P25's decoded voice at every step, through the peak limiter
of 3.6 (`core/dsp/miclimit.h`), so loud speech is held under full scale rather than clipped. The gain goes on before
beeps are mixed in, so beeps keep their level. 0 = as decoded. Tests: `p25VoiceTest` (`testSpkVoiceGain`).

### 4.2a Speaker outputs (CONFIG_SPEAKER_SELECT)

Some radios have a speaker besides the one in the body: a speaker microphone's, wired to the microphone connector.
The body speaker always plays; the other is the user's to switch on beside it, in Settings > Sound > Hand mic speaker.
Which radios have one is in the [feature matrix](../feature-matrix.md).

A board with one names it in `hal_radio_t.speaker_outputs`, a set of `SPK_OUT_*` bits, and switches the set in
`hal_radio_t.speaker_select(outputs)`:

| Bit | The speaker |
|---|---|
| `SPK_OUT_HANDSET` | the one in the hand microphone |

`speaker_out_available()` (`core/radio/speaker_out.h`) is the set this radio has, 0 where it has none, and the row is
then left out of Settings (`UI_FEAT_SPEAKER_SELECT`). `radio_set_speaker_out(outputs)` masks the set to that one
before handing it to the board, so a settings record written on a radio with more outputs, or by a later firmware,
switches on nothing this board can drive. The UI applies the setting at start-up and on every change
(`ui_svc_apply`), and the board drives its own pins from its speaker path, so a sound already playing moves without a
gap.

The body speaker is never in the set: it is not the user's to switch off. How the board carries the audio to the
other speaker, and whether its amplifier is shared with the body speaker's, is the board's own business
([feature matrix](../feature-matrix.md) for which radios have one, and the radio's hardware page for its wiring).

This is not 4.4, which is a second path to the *same* amplifier for while the stream's own output can't be heard.

Stored in `settings_t.sound_flags` (`SETTINGS_SOUND_HANDSET_SPK`); a record written before it reads as off. Test:
`speakerOutTest`.

### 4.3 Signaling tones (CONFIG_SIG_TONES)

Short tone sequences at three events, on the speaker, on air or both, set separately for the digital modes (DMR, P25,
NXDN, YSF and M17: the `sig_dmr` output, "Digital" in the menu) and for FM (`core/radio/sigtone.h`, Settings > Sound). Each sequence is up to 10 steps of `{Hz, ms}` (`SIG_STEPS`), at most 900 ms in
all (`SIG_MAX_MS`), a pause being a step of 0 Hz: the shape of the rows of a CPS alert tone page.

| Event | Where it fires | Default (the output setting 0) |
|---|---|---|
| start (`SIG_EV_BEGIN`) | Digital: the talk permit's place. FM: when the transmitter keys | Digital: the talk permit (`talk_permit`). FM: none |
| end (`SIG_EV_END`) | Digital: our transmission is over. FM: PTT released | Digital: none. FM: the roger beep, if `roger_beep` is on |
| idle (`SIG_EV_IDLE`) | Digital: a call heard ended. FM: the squelch closed after a reception | Digital: the call end beep. FM: none |

**Digital tones are local only** (Crucible, [the design note](../crucible/signaling-tones-digital.md)). The Digital
output offers *default*, *off* and *speaker*, in the menu and in the Codeplug Editor. A record that holds *on air* or
*speaker + air* for it (older firmware, another tool) plays on the speaker (`sig_out`), and the menu shows it as
*speaker*; the stored bytes stay until the record is changed. No signaling tone goes on air in a digital mode: Crucible
removed the DMR on air copy (the encoder's tone requests and its guards). FM keeps all five outputs.

Output (`sig_out_t`): *default* leaves the row above as it was and an older settings record reads it, *off* silences
the event (the talk permit, the call end beep and the roger beep included), *speaker*, *on air* and *speaker + air*
replace it with the sequence. The idle event has no on air copy: `clamp_settings` maps it to what the speaker can do. The FM start tone
on air plays right after the transmitter keys (`fm_lead_start`, on the `roger_seg` chain through `tx_tone`) and the
microphone goes live when it ends; releasing the PTT during it cancels it. A board without `tx_tone` sends none. A channel with "no beep" has none of
the speaker or on air copies. The tones on the speaker are the `BEEP_CUSTOM` pattern of `beep.c` (`beep_play_custom`:
two copies of the steps alternate, so a pattern still playing is not rewritten), and a *default* output keeps the fixed
beeps and their Settings > Sound switches (the FM roger beep has none: `roger_beep` is set over the debug link). The sound is the event's chain (`sig_chain`): up to `SIG_STEPS` (10) steps, each a frequency (0 = a pause, up to
`SIG_HZ_MAX`, 3400 Hz, a multiple of `SIG_HZ_UNIT`, 10 Hz) and a length (multiples of 10 ms), the same shape as the Frequency / Period rows of a CPS alert
tone page. A step of length 0 ends the chain, and the whole chain is cut to `SIG_MAX_MS` (900 ms). A chain with no step
is the event's standard sound (the permit beep at the start, the call end beep otherwise): one table,
`core/radio/sig_defaults.h`, which the fixed beeps, `sig_chain` and the Codeplug Editor (`sigdefaults.js`, written by
`tools/sig_defaults.py`) all read. Settings > Signaling tones edits the three chains in `settings_t` (the `sig-chain`
screen, [ui.md](ui.md) 2). On an empty chain the screen shows the standard sound's steps; the first step edited writes
them with that step changed, in one record write (`UI_SIG_STEP_FILL`). Nothing is built in beyond that standard sound.

The three events are also keys of the codeplug's settings area (0x0007-0x0009, [codeplug-settings.md](codeplug-settings.md)
3.3): the outputs and the chain of an event, as one record. A key that is present holds over the radio's own copy, and a
change from the menu writes the event's record (one write for a step's frequency and length) as every keyed setting
does (5.2). A record with a value the setting can't take reads as absent. Without `CONFIG_SIG_TONES` the keys are kept
and carried but do nothing.

| On air | How |
|---|---|
| FM end | `roger_poll` steps through the sequence with `hal_radio_t.tx_tone`, from each step's own start (a step begins at the first poll, `RADIO_POLL_MS`, after its time), then unkeys. The default is the two step roger beep. A board with no `tx_tone` sends none |

On the speaker the start tone follows the board: a board with `CAP_BEEP_NOT_ON_AIR` plays a digital start tone before keying,
in the talk permit's hold (`permit_before_key`, `air_hold`), and plays the FM start tone on the speaker as it keys (only the DMR engine closes the audio path). A board with `hal_radio_t.tx_tone_side` (the modem's sidetone) hears an FM start tone set to speaker + air from the tone sent on air: the core turns the sidetone on with the tone and off when it ends, and plays no separate beep. The end
tone plays once the transmitter is off, and on a board whose audio path is closed while the DMR engine sends its last burst
(`hal_audio_t.speaker_blocked`) a little after that: audio queued while the path is closed is dropped when it opens, so the
core waits for it, at most `DMR_END_WAIT_MS` (400 ms), and then plays it whole.


### 4.4 The speaker's second output

Some speakers have no level while DMR is on air: the codec output that feeds the amplifier loses its supply in
transmit. A board with another path to the amplifier (a PWM pin) gives that path as `hal_audio_t.spk_aux`
(`hal_spk_aux_t`), and the core sends the speaker's sound there while the board says the stream's output can't be
heard (`active`). The users of the stream don't change: beeps, DMR and P25 voice take the stream from `pcm_audio()`,
which wraps the board's (`spk_aux_stream`, `core/radio/spk_aux.c`), and every block they fill passes through
`spk_aux_block`:

| Step | When | What |
|---|---|---|
| Lead | the first block with sound | `power(SPK_AUX_ARMED)`: the amplifier on, the speaker muted; the block is queued (`write`) |
| Open | `lead_ms` of blocks queued | `power(SPK_AUX_OPEN)`: the output plays its queue, so the sound starts `lead_ms` late and whole |
| Mute | `lead_ms` and one block of silence queued after the sound (a block the stream hands over early makes the queue a block deeper) | `power(SPK_AUX_ARMED)` |
| Off | `tail_ms` later | `power(SPK_AUX_OFF)` |

Each block moved to the output goes down the stream as silence. A sound in the tail is queued again with the
amplifier still on. When `active` turns false (the radio stops transmitting), the output goes off at once and the
stream's own output plays from the next block. The mic gate (4) holds from the first queued block until the output is
off, so the beep's echo stays off the air. A board picks `lead_ms` long enough to keep its amplifier's turn-on step
out of the sound. `tests/host/spkAuxTest.c` checks the sequence. There is no build switch: the core reaches its step
only through the table the board names (`hal_spk_aux_t.core = SPK_AUX_CORE`), so a board without the output links no
step code.

### 4.5 Click suppression

Some amplifiers click when their mute switches fully off and back on. A board that can hold its amplifier part way
off instead gives `hal_audio_t.click_suppress(bool)`; it may report its mute's drive as `hal_audio_t.mute_duty()`
(percent: 0 plays, 100 fully off; debug link `audio.mute_duty`).

| Item | What |
|---|---|
| Setting | Settings > Sound > Click suppress, On by default. Shown only on a board with the hook |
| Stored | `trim_flags` bit 3 (`SETTINGS_NO_CLICK_SUPPRESS`), set = off, so an older record reads On ([settings-store.md](settings-store.md)) |
| Applied | `ui_svc_apply` calls the hook at start-up and on each change; the board changes the mute in force at once |
| On | A mute holds the amplifier part way off; playing is unchanged |
| Off | A mute switches the amplifier fully off |

Standby and power-off always switch the amplifier fully off, whatever the setting. Transmit has no case of its own. Which
boards have it: [feature-matrix.md](../feature-matrix.md).

### 4.6 Speaker route

Some radios can play on more than one speaker: their own and a speaker microphone's. Such a board lists them in
`hal_audio_t.speakers` (`SPEAKER_RADIO`, `SPEAKER_MIC`), names the set it plays on before a person chooses
(`speaker_default`, 0 = `SPEAKER_RADIO`) and gives `speaker_route(set)`.

| Item | What |
|---|---|
| Setting | Settings > Sound > Speaker: Radio, Mic speaker, Both. Shown only on a board with both speakers and the hook |
| Default | The board's `speaker_default` |
| Stored | `trim_flags` bits 4-5 (`SETTINGS_SPEAKER_*`), a `SPEAKER_*` set; 0, as in an older record, reads as the board's default ([settings-store.md](settings-store.md)) |
| Firmware change | Crucible (`CONFIG_AUDIO_AGC_ON_UPDATE`): the first start after a firmware change clears the bits, so the board's default is in force again (`settings_fw_build_check`, with the AGC switches) |
| Applied | `ui_svc_apply` calls the hook at start-up and on each change, with `hal_speaker_set()`: only the board's speakers, never empty |
| Board | Drives the enables of the set in force whenever its amplifier is on, the amplifier hang (`speaker_warm`, 4) included. A change while the amplifier is on moves the enables at once; a speaker left out goes off |

The setting chooses where sound plays, not its level: volume, beeps and voice prompts are the same on every set. Which
boards have it: [feature-matrix.md](../feature-matrix.md).

### 4.7 FM receive level

Some boards send FM receive audio through an output stage of their own, after the receiver chip, with a gain the MCU
sets (a codec's line out). Such a board gives that gain as a setting: `hal_radio_t.fm_rx_level_max_db` (the top),
`fm_rx_level_step_db` (the step; 0 = 1 dB), `fm_rx_level_default_db` (0 dB unless it sets a level it offers) and
`fm_rx_level(db)`.

| Item | What |
|---|---|
| Setting | Settings > Sound > FM receive level: 0 to +12 dB, only the levels the board offers (0 to its top in its steps); OK steps to the next one offered. Shown only on a board with the hook |
| Default | The board's default level (0 dB unless it sets one it offers) |
| Stored | `fm_rx_level`, the gain in dB + 1; 0 = none chosen, as in an older record ([settings-store.md](settings-store.md)) |
| Applied | `ui_svc_apply` calls the hook at start-up and on each change, with `hal_fm_rx_level()`: a level the board offers, else its top |
| Board | Applies the gain to FM receive audio only, with the volume on top of it or as the curve's level at the default step (a board whose volume is a curve on the same stage). Beeps and digital voice keep their own level |
| Debug link | `audio.fm_rx_db`: the level in force (`fm_rx_level_now`) |

Which boards have it: [feature-matrix.md](../feature-matrix.md).

## 5. Power

### 5.1 Battery

The radio core reads `battery_mv` every second (not while transmitting nor for 3 s after: the sag under TX is not the
battery's state) and shows `battery_mv`, `battery_pct` (the board's) and `battery` (ok / low / critical). Thresholds
are per board (`board.battery_low_mv`, `battery_critical_mv`; 0 means no warnings; values in each radio's hardware
page). Three readings in a row
below a threshold lower the level; it goes back up 200 mV above it.

The core is the only reader of `battery_mv` and `battery_pct`. The UI shows the core's `radio_view_t.battery_pct`
and never calls the board, so the status line holds its percentage while the radio transmits and for 3 s after. A
board that smooths its reading (`drivers/power/battery`, `battery_avg_mv`) averages only the readings it is asked for,
so the core's timing also keeps the transmitter's load out of the average. A board's Tools > Diagnostics line shows its own reading of the moment, unaveraged, and leaves the
average alone. A reading taken under the transmitter's
load once counted the percentage down to 0 during a long transmission; it then took tens of seconds to climb back.

A board with `CAP_NO_BATTERY` (a mobile on a fixed supply) has no battery monitor. The core never reads
`battery_mv`, the level stays ok, `battery_pct` and `battery_mv` stay 0, and nothing warns or refuses a transmission
for the battery. The UI shows no battery icon, percentage, Battery saver setting or Low battery warning setting. The
debug link reports `battery=none` (with `battery_pct=0` and `battery_mv=0`), `/status` leaves
`battery_pct` and `battery_mv` out, and SNMP reports rfoundryBatteryVoltage 0, rfoundryBatteryPercent 0 and rfoundryBatteryState
ok(1) without ever sending rfoundryLowBattery.

Such a board may measure its DC input instead: it sets `hal_power_t.supply_mv`, and `board_volts()` (`hal/board.h`)
says `BOARD_VOLTS_SUPPLY`. The radio core reads it once a second, outside transmissions like the battery, into the
view's `supply_mv`. Nothing acts on it: no level, percentage, warning, TX refusal or power off, since no supply
thresholds are defined yet. The UI's last tool is then Supply, showing the reading in volts (13.8 V), with no battery
settings. The debug link has `supply_mv` in place of `battery_pct` and `battery_mv`, `/status` has `supply_mv`, and
SNMP reports as for no battery. The feature matrix and the web site show each radio's reading: Battery, Supply or
None.

### 5.2 Low and critical

Low: the battery low beep, again every 2 minutes; the backlight is capped at 30 % (5.3). Critical: the critical beep
every 30 s, every transmission refused (`tx_deny=battery`), and with `battery_off_s` set the radio core asks for
power off after that long (`power_off=1`, `radio_power_off_wanted()`); `core/app/app.c` then powers off as with the
switch.

### 5.3 Backlight

`radio_backlight_pct(brightness, idle_ms)`: the UI's brightness, dimmed to a fifth (at least 5 %) after
`backlight_dim_s` without input, off after `backlight_off_s`, capped at 30 % while the battery is low or critical.
The UI owns the backlight and calls it; the radio core doesn't drive the backlight itself. A board's keypad light
(`hal_display_t.set_key_light`) follows it: on only while the backlight is at the set brightness (`batt_key_light`), so
off when it dims, goes off or is capped on a low battery.

A board whose display gives `hal_display_t.backlight_ramp_ms` has each change spread over that time instead of one
step (`core/ui/backlight_ramp.h`): on some radios the backlight current going in or out in one edge is heard as a click
in the speaker. The ramp is linear in percent and steps every 10 ms; a change in the middle of a ramp starts from the
level reached, so it never jumps. The levels on the way go to `set_backlight_step` when the board gives it, else to
`set_backlight`; the last level always goes to `set_backlight`. 0 ms (the default) is one step, as before. The first
level after start-up and the levels the backlight tests hold are set at once. A board's hardware page says whether it
ramps and why.

Either time 0 means never: `backlight_dim_s` 0 never dims, `backlight_off_s` 0 never turns the backlight off, so a
dim time with off 0 dims and stays on. The UI's setting (`UI_SET_BACKLIGHT_S`, Settings > Display > Backlight
Dim/Off) carries both in one value: a time T > 0 dims after T and goes off after 4T, 0 is always on, and -T dims after
T and never goes off (the "T/dim" choices).

Idle time restarts on input and while `radio_view_wakes(view)` holds: something the user would want to see. With the
backlight off, a key only wakes it, except the ones `ui_app_key_while_dark` lets through (PTT, Monitor, Emergency).
Emergency sends only its long press, so it must act on the first event.

| State | Wakes | Why |
|---|---|---|
| `RS_TX`, `tx_auto` 0 | yes | the user's PTT (or VOX) |
| `RS_TX`, `tx_auto` 1 | no | the radio's own: a data list (ARS, ACK, LRRP answer, IP), a roaming probe, an APRS beacon |
| `RS_TX_DENIED` | yes | PTT held: the screen says why |
| `RS_RX`, FM | yes | the squelch opened: something plays |
| `RS_RX`, DMR, `dmr.state` `RDMR_RX` | yes | a call that plays |
| `RS_RX`, DMR, otherwise | no | data heard (ARS ACK, others' CSBKs), a call not played (other talkgroup, encrypted) |
| `RS_RX`, `bcast` | no | a broadcast program plays continuously |
| `hotspot` | no | the host's traffic |

What does reach the user (a message, call alert, private call, radio check result, emergency) comes as a UI banner
or screen, and the UI wakes the backlight for it (`ui_app_take_wake`). `last_tx_ms` in the view records when the
last transmission began, so an unattended one can be placed afterwards (debuglink.md 3.7).

### 5.4 Receiver battery save (CONFIG_BATTERY_SAVE, `rx_save` off by default)

On an idle FM channel after `rx_save_idle_s` without activity (keys, requests, receptions, PTT), the receiver sleeps
200 / 400 / 800 ms and listens 100 ms (`rx_sleeping` in the view). A carrier heard in the listen window keeps the
receiver awake while the RX tone detector acquires. The saver uses the effective squelch threshold, Level 1 for
active Experimental squelch, and the default threshold for Open squelch. A weaker carrier can go undetected while
cycling at Open. Once awake, the existing tone and squelch rules control the audio. A carrier with the wrong or
no tone can keep the receiver awake with audio muted. The idle delay starts again when the carrier clears.
The hold does not use stale satellite retune readings or the temporary satellite wait tone.

A key, a request, MONITOR, scan, VOX, a DMR channel, hotspot, a channel with the codeplug "no eco" flag, or APRS
receive listening on the APRS frequency (`aprs.md` 5.3) stops cycling. The board's `rx_sleep` hook turns the
receiver off and back on. A board that sets `rx_sleep_dmr` also lets a
trunked system's power save use it on a DMR channel (`dmr-trunking.md` 7.13). On air
on an AT1846S board since 2026-10-10 (`test_battery_save*`: cycles when idle, MONITOR and a call wake it); the setting stays off by default.

### 5.5 Power switch

On boards with a volume knob that has a switch, the switch doesn't cut the supply: the MCU holds its own with the power
latch, and the switch only breaks the battery sense line, so the unfiltered battery reading drops to about 0 V the
moment the knob turns off. `core/radio/power_switch.c` turns that
into the board's `switch_on()`: three readings in a row below 5.5 V, at least 10 ms apart, mean off; one low reading
doesn't. The boards ignore it for the first 1.5 s after power-up while the readings settle. `core/app/app.c` polls
`switch_on()` and powers off (settings saved, latch released). 5.5 V sits well under a flat 2S pack (critical
6.0 V), so a weak battery never reads as the switch.

Boards with a power key instead (mobiles) feed the key's level to `core/radio/power_key.c` from their `switch_on()`.
The press that switched the radio on is usually still held at start-up, so the key counts only once it has been seen
released; then 20 polls held in a row (2 s at the 100 ms poll) mean off. A shorter press doesn't count toward the next.

### 5.6 Time of day

Records keep no wall clock. `hal_time.h` gives only time since start-up, and that is what every record uses: the crash
log's `uptime_ms`, messages (`ui_msg_t.age_ms`), call history and the APRS station list ("14m ago"). Only the Date & time screen shows a time of day, and only once a
source set it, so a radio never shows a made-up one after power-on.

The UTC time a GPS or host NMEA fix carries travels with that position into DMR GPS and LRRP reports. A fixed
position carries none, and the reports leave the time out (`utc_hms` 0xFFFFFFFF, date 0).

Some radios have a real-time clock, and some keep it running through power-off. `board.toml` `[hardware] clock`
records which, with its source (`backed`, `unbacked`, `none`, or `unknown`), and the feature matrix and the site show
it. The UTC clock (`CONFIG_CLOCK`, [clock.md](clock.md)) keeps UTC for satellite prediction only: from a fix, the
computer, the Date & time screen, or at start-up from the board's RTC (`rtc_get`). Until one of them sets it, the pass
list says "No time", and records keep using uptime or mark the time unknown.

### 5.7 LEDs

The radio core drives the board's red and green LEDs (`board.power->led`); `view.leds` (debug link `leds`) is what it
drives. Red: transmitting. Green: a reception that plays (FM squelch open, a DMR call played), but not a broadcast station.

Two capabilities change that, for a board that sets them ([feature matrix](../feature-matrix.md)):

| Capability | What the core does |
| --- | --- |
| `CAP_LED_RGB` | The core also drives `LED_BLUE`. Green with blue (cyan): a DMR call played. Red with green (orange): an SFR repeater role is on and not transmitting |
| `CAP_LED_SCAN_FLASH` | Green flashes, `RADIO_LED_SCAN_STEP_MS` (250 ms) on and off, while a zone or VFO scan runs and nothing else lights the LED. Dual watch doesn't flash |

Two timed signals go over that (`radio_sm.c` `led_signals`, the times in `radio_sm.h`), for radios without a screen above all:

| Signal | LEDs |
| --- | --- |
| Waking a repeater (DMR, PTT through a repeater that isn't up) | red once per wake-up burst sent, `RADIO_LED_WAKE_MS` (100 ms) each, dark while the radio listens for the answer. The call stack counts the bursts (`dmr_call_view_t.wake_sent`) |
| A TX deny, every reason (`RS_TX_DENIED`), and a repeater that didn't wake after a short press was let go | red, green, red, green, red, green, `RADIO_LED_DENY_STEP_MS` (100 ms) each, once, with the deny tone (none for a busy channel, 3.1); then what the state shows. A transmission that starts during it ends it |
| The PTT line stuck low, which only a power cycle releases ([gotchas.md](gotchas.md) 16.5) | red and green in turn, 125 ms each, until the power cycle |

Once the repeater answers and the voice goes out, red is solid as for any transmission. The tick and the poll keep
calling `outputs()` while a signal runs, so it keeps time when nothing else changes.

The green state before the timed signals also goes to the board as `hal_radio_t.rx_open` (optional, sent on change):
receive audio from a signal is open, P25 and NXDN calls included. A board whose own noise reaches the audio only with
a carrier present uses this state: backlight PWM that reaches the synthesizer, for one.
A beep or other local PCM alone never sets `rx_open`.

## 6. TX power, calibration, band limits

Checked, unchanged: the board clamps the power level, uses the calibration table's drive value for the band and level,
and refuses a TX frequency outside the board's bands (`tx_deny=band`). Without a calibration the board either drives
a low fixed value or refuses to transmit; the board's hardware page says which. While a hardware option is pending
(`board_hwopt_pending`, `hal/hal_hwopt.h`: unset, or stored and waiting for a restart) the core refuses PTT itself with
`tx_deny=hwopt` (the screen names the option), before the board is asked: a board may still key while a restart is
due. When the board refuses to transmit within its bands, the reason is `tx_deny=hwopt` if an option is pending.
If the selected power has no drive at the transmit frequency and another level has one, the reason is
`tx_deny=no_pa_cal` ("Power is not calibrated", with the hint "Pick another power level"). Other board refusals
use `tx_deny=refused` ("Radio refused to send"). A P25 or NXDN transmission whose provider path fails mid-call also
ends with `tx_deny=refused` while PTT is held ([air-interface.md](air-interface.md) 6.3).

The board defines the available steps (`power_count`, `power_names`, optional band-specific labels) and its factory
default (`power_default`). No UI choice adds an uncalibrated step. Channel power is either an explicit board index
or `CODEPLUG_POWER_DEFAULT`; the latter resolves `settings_t.master_power`, then the factory default. Invalid
indexes fall back to that default. The VFO stores its own explicit power.

With `CONFIG_TX_POWER_MENU`, Settings > Talk & listen > Default TX power exposes Factory default (-1 in the UI,
`SETTINGS_UNSET8` in storage) and every board step. The setter rejects values outside -1 through
`power_count - 1`, persists the existing field, and queues a preference reload. The reload clears temporary channel
changes; explicit saved channel power and the VFO's power keep their values. The existing settings level-count
migration still resets stored power preferences when a board changes its number of steps.

Quick settings opens every supported step in a picker, initially focused on the current power. OK applies a temporary
channel override; Back cancels without changing it. Without this switch, the default-power menu is omitted and Quick
cycles through lowest, factory default and highest. With at least three levels, a factory default at either endpoint
uses the second level as the middle stop. With fewer levels, Quick cycles only the available levels. The channel
editor always retains its full picker and an inherited-default choice.

### 6.1 Reference trim

Settings > Advanced > Freq trim UHF and Freq trim VHF: a fraction of the reference, -10.00 to +10.00 ppm in 0.01 ppm
steps, 0 by default (`core/radio/ref_trim.c`). It is for a radio whose reference oscillator is off even with its
calibration: it moves receive and transmit together, FM and DMR. A fraction of the reference moves every carrier by
the same fraction, but a radio whose factory calibration or synthesizers differ per band can need another value on
each band, so there are two: Freq trim VHF for frequencies below 300 MHz (`REF_TRIM_VHF_TOP_HZ`, the top of VHF),
Freq trim UHF for the rest. Every band in a board's table (`board_t.bands`) lies on one side, so a band takes one
value over its whole range. The Hz a trim comes to grows with the frequency.

| Trim | At 440 MHz | At 144 MHz |
|---|---|---|
| 0.01 ppm (one step) | 4.4 Hz | 1.44 Hz |
| 0.1 ppm (a held key's step) | 44 Hz | 14.4 Hz |
| 4.5 ppm | 1980 Hz | 648 Hz |
| 10.00 ppm (the limit) | 4.4 kHz | 1.44 kHz |

A carrier can move no finer than the board's synthesizer or reference control allows, so a step of the setting can
leave the carrier where it was. The trim page shows the Hz as the board places it (`hal_radio_t.ref_trim_hz`, optional:
without it, the exact share); each radio's hardware page gives its step. The debug link's storage view has the same
(`ref_trim_hz`, `ref_trim_step_hz`).

| Board's control | Carrier step | Trim steps it takes at 440 MHz |
|---|---|---|
| A synthesizer word in 10 Hz units | 10 Hz | about 2 (0.02 ppm) |
| A fractional-N synthesizer | the phase detector over the fraction's range, divided by the VCO's multiple of the carrier | 1 or fewer |
| A reference control in steps of a set ppb | that fraction of the carrier | the control's ppb over 10 |

The page: Up and Down (or the knob) step 0.01 ppm, a held key 0.1 ppm, # flips the sign, digits type the size in
hundredths (# 4 5 0 OK is -4.50 ppm). Values saved with the earlier 0.1 ppm step keep their value.

Each value is held in parts per billion (ppb, 10 a step), an int16: `hal_radio_t.ref_trim`, `settings_t.ref_trim_ppb`
(UHF) and `settings_t.ref_trim_vhf_ppb` (VHF), the debug link. The UI stores them and applies them at start-up and on
each change with `radio_set_ref_trim()` and `radio_set_ref_trim_vhf()`, which clamp and round to the step. The board
holds one trim at a time: before each `rx()`, `rx_am()` and `tx()` the radio task hands it the value for the
frequency it tunes (`radio_ref_trim_tune`), and before `tx_off()` and `dmr_tx_end()` the receive band's again
(`radio_ref_trim_rx`), so a split across the boundary (a satellite pass, a cross-band link) transmits with the
transmit band's value and receives with the receive band's. `hal_radio_t.ref_trim` is called only when the value
differs from the one the board has (the board starts at 0, so a start-up with no trim calls nothing). Setting the
value of the band not tuned keeps it for that band's next tune: the board is not called and nothing retunes. The
debug link's SETTING ops 35 (UHF) and 38 (VHF) set them in RAM only.

The VHF value came after the single one. A settings record from before it reads the VHF value as the single trim it
had (`settings_t.trim_flags`, [settings-store.md](settings-store.md)), so an update moves no radio until its owner sets
Freq trim VHF.

| Board | Trim |
|---|---|
| with a reference control (`hal_radio_t.ref_trim` sets it) | adds the trim to the control its calibration sets, at every tune; its hardware page gives the scale |
| with synthesizers only (`hal_radio_t.ref_trim` keeps the value) | programs each RF chip at f x (1 + trim) instead of f, at every tune and burst (`ref_trim_tune_hz`). A superhet's LO takes f x (1 + trim) + IF and its IF stays as it is: both chips run from one reference, so the IF's share of the error cancels |
| without the hook, or built with `CONFIG_REF_TRIM=n` | the row is hidden; nothing changes |

The hook returns whether the board takes the trim at the next tune. A board that applies it at once returns false;
one that applies it when it tunes returns true, and the caller (the UI, the debug link) then asks the radio task to
tune again (`radio_req_retune`, the `RREQ_RETUNE` request). A tune ends a reception in progress, so the radio task tunes
once the trim has held still `RADIO_RETUNE_SETTLE_MS` (400 ms), not at each step: when idle, after an APRS
transmission, or at the end of a transmission or the hotspot. Until then the hotspot or a transmission in progress
keeps the trim it started with on receive. The RF chips' bus stays the radio task's. A board that latches the trim at
its receive tune for DMR bursts keeps the receive band's value for a DMR split across the boundary; FM takes the
transmit band's.

The value is a correction to enter by hand: measure the carrier against a reference (a frequency counter, a service
monitor, or a hotspot's MMDVMCal BER test) and enter the error with its sign reversed. A radio 2 kHz high at 448.7 MHz
is 4.5 ppm high and takes -4.5 ppm on UHF. Measure each band the radio uses. [feature-matrix.md](../feature-matrix.md) lists which radios have the hook.

### 6.2 Receive past the band table (CONFIG_RX_EXT)

A board may list receive-only ranges past its rated bands: the last `board_t.rx_ext_count` entries of `bands`, with
`tx` false. They count only while `*board_t.rx_ext_on` is set.

| Rule | Detail |
|---|---|
| Setting | Settings > Advanced > RX past bands, off by default. Stored in `settings_t.cp_flags`, cleared by a factory reset. Hidden on a board with no range. |
| Table | Everything that reads the bands uses `board_band_count()`: the VFO's tuning and wrap, the keypad entry, VFO scan, the channel editor, `rigctld` and the debug link's `board.bands=`. |
| Transmit | Never: `board_in_band(hz, true)` skips the entries, so PTT gives `TXDENY_BAND`. |
| Modes | FM only, as in any receive-only band: the channel editor refuses DMR there. |
| Turning it off | The radio core reloads. A VFO past the table returns to a band; a channel there stays stored and doesn't tune. |

A board's ranges come from its receiver chip's documents. Nothing past the rated bands is
measured: front-end filters may cut sensitivity well inside the chip's range, and spurs aren't specified.
A radio's ranges are on its hardware page.

### 6.3 Talkaround and Repeater Reverse (CONFIG_REPEATER_OPERATION)

Two assignable key functions temporarily change a saved conventional repeater channel. **Talkaround**
(DIR) uses the receive frequency for both directions. On FM it transmits the stored receive tone when
there is one, or the stored transmit tone otherwise. On conventional DMR it uses simplex framing.
**Repeater reverse** (RVS) is FM only and swaps the stored frequencies and tones. Press the active
function again to restore the repeater pair. The other function switches directly to its operation
where that operation is allowed.

The controller validates the effective receive and transmit frequencies, including receive-only
bands and the TX limit. PTT still applies all its usual protections, including busy channel lockout.
The functions require a saved, non-simplex conventional channel with transmit enabled. They are
unavailable during TX, hotspot operation, scan, dual watch, roaming search, an APRS transmission,
and satellite tracking or pending restore. Refusal leaves the current receive or transmit operation
in progress. Home's status strip shows DIR or RVS when space permits, after DUAL, SCAN and ROAM
and before MON. APRS TX hides the indicator.

Back, saving another temporary setting, or a normal channel or mode change ends the override.
A detour can restore it and its temporary tones when the same saved channel and pair remain eligible. Satellite tuning ends the override at the first safe
retune and restores the original pair after the pass. The automatic channel access burst is bypassed
while DIR or RVS is active. The manual Tone burst key keeps its own behavior.
Ordinary channel saves exclude the derived frequencies and tones. Temporary tone edits while DIR
or RVS is active apply to that operation. **Copy to VFO** and **New from current** explicitly copy the
frequencies and tones in use.

### 6.4 Talkaround and reverse in turn (Talkaround/Rev key)

One key for the same changes, beside the two keys of 6.3: `KEYFN_SPLIT` (36) steps through them in turn.

On a duplex channel (its TX frequency set and not its RX frequency), the radio can leave the repeater for now:
talkaround transmits on the receive frequency, to the stations that hear the repeater's output; reverse swaps the two
frequencies, to hear a station on the repeater's input; FM only. Both are temporary changes (`ux/principles.md` P7): the stored
channel never changes. `view.split` (`RADIO_SPLIT_OFF`, `_TALKAROUND`, `_REVERSE`) says which is in effect; `view.ch`
has the frequencies and tones in effect, set from the channel's own (`base_rx_hz`, `base_tx_hz`, `base_rx_tone`,
`base_tx_tone`) by `split_apply`.

| Rule | Detail |
|---|---|
| Request | `radio_req_split(split)`, RREQ_SPLIT. Refused while transmitting or in hotspot mode (busy), for a value past `RADIO_SPLIT_COUNT`, for reverse on a DMR channel, where `view.split_ok` is false and while a satellite pass is tracked or its restore waits (Doppler sets the frequencies). |
| Where | `view.split_ok` (`set_temporary`): a channel, not the VFO (its offset is its own setting), with a TX frequency other than its RX frequency, not RX only, not a trunked channel (the system says where). It doesn't follow a satellite pass, so the key's toast during one names a step the request refuses. A pass that starts while a split is on ends the split, and the pass ends on the channel's own frequencies and tones; a transmission under way keeps the split's until it ends. |
| Talkaround | TX on the RX frequency. FM: the TX tone becomes the RX tone, so the radios listening to the repeater with tone squelch open; a channel without an RX tone keeps its TX tone. DMR: one frequency, so the call stack runs direct (`cfg.rmo` false), as a direct mode channel does. |
| Reverse | RX on the TX frequency, TX on the RX frequency, the FM RX and TX tones swapped. Not on DMR: the call stack would keep repeater framing (`cfg.rmo`), and a radio heard on the repeater's output couldn't answer, with no repeater sync there. A mode change to DMR for now ends it (`split_dmr`): back to the repeater. |
| Tone burst | A channel's access burst (`channel_t.tone_burst`) is not sent at key-up while a split is on: the transmission doesn't go to the repeater's input. |
| Tones | Each change of the split sets both tones from the channel's own, so a tone chosen for now ends with it. While a split is on, no tone counts as a temporary change (no `RADIO_TEMP_*_TONE`), so Save to channel never writes one. |
| Ends | With the other temporary changes: a channel change (scan, dual watch, zone), BACK on Home, entering the VFO, a codeplug write. `view.temporary` is set while one is in effect, so Home shows the temporary dot. |
| Kept | Dual watch keeps it per channel, with a tone chosen for now under it, and a detour returns to it (`radio_dual_keep_t`). |
| Save to channel | Never saves it: frequencies are not saved fields, and tones aren't flagged while it is on. Offered, and Home's hint says "Hold OK save", only when another temporary change is in effect (`view.temp`); the save then ends the split with the other changes. |
| Copy to VFO, New from current | Copy what is in effect: talkaround gives a simplex VFO, reverse the swapped pair. |
| Home | The status strip's mode word: DIR for talkaround, RVS for reverse, after SCAN and ROAM, before MON (`ui_split_word`). |
| Key | The side key function Talkaround/Rev (`KEYFN_SPLIT`, [ui.md](ui.md) 3.1) steps repeat, talkaround, reverse and back (on DMR repeat and talkaround only), with a toast of the strip's word: RPT, DIR, RVS. On a channel without `split_ok`: "Not used here". In hotspot mode the Hotspot screen takes every key ("Hotspot on: OK stops it"). |
| Debug link | The `core` view's `split=` (0, 1, 2) and `split_ok=`. |

Host tests: `test_split`, `test_split_dmr`, the satellite pass in `test_satellite_override` and the P25 trunked channel in `test_p25_trunk_tx` in
`tests/host/radioCoreTest.c`; dual watch and the tone burst in `tests/host/radioFeaturesTest.c`; the key in
`tests/host/uiFlowTest.c`.

## 7. Verification status

Host-tested (`radioFeaturesTest`): scan engine and glue (zone, skip flags, nuisance, resume modes,
priority, dual watch with its wait and looks and the debug link's requests during it, VFO band scan, mixed FM / DMR, a DMR call already in progress with a direct mode carrier and a
late entry at every superframe phase, PTT and retune behavior), battery levels and power off, beep
patterns and mixing, vibration patterns and their timing through the radio core, TOT warning, BCL, inhibit, roger beep, burst, DTMF timing and refusals (`inputTest` for the key routing), VOX, battery save, DMR permit / call-end beeps.
On the radio (`docs/testing/on-air-coverage.md`, HIL 2026-10-10): zone scan stopping for DMR calls, VFO scan, dual
watch, the battery saver, the 1750 Hz burst and the roger beep on air; TX inhibit and the TOT warning on the radio's
state; VOX only in silence (the `mic_level` hook is unverified); whether PCM beeps play in FM mode is still open
(`beep.no_stream` / `beep.blocks` answer that).
