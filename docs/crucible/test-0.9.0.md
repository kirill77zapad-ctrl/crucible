<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->

# v0.9.0 radio test sheet

On December 6, Dave signed off the microphone input (u155), Last caller channel jump (u148), DMR talkgroups
(u78), and 18-site roaming (u153) for 0.9.0. The MD-9600 scan noise measurement (u97) moves to 0.9.1.

To repeat the checks below, install the release/0.9.0 build on each radio first. After the sitting, plug the
radio in and read the counters in the last column: `tools/rfoundry_debug.py view` prints every section; filter it,
for example `tools/rfoundry_debug.py view | grep -E '^(scan|dmr)\.'`. Read the counters before you power the radio
off. Results go in the card (Regula) and the bring-up records (`tools/bringup.py`).

| Mark | Needs |
|---|---|
| RX | Receive only. Nothing transmits |
| TX-load | Transmits into a dummy load, with a wattmeter |
| TX-2 | Transmits to a second radio, which listens |
| TX-air | Transmits to a repeater or a hotspot on the air |

Nothing on this sheet transmits until you run it. The 0.8.0 sheet ([test-0.8.0.md](test-0.8.0.md)) still holds the
rows of the 0.8.0 cards; this sheet adds the 0.9.0 cards only.

## DM-32 and DM-36 power tuning (u77)

Open **Codeplug Editor > Radio > Power tuning**. Confirm that **Guided calibration** opens and reads the radio's
factory values. Radios with a factory-point guide list the factory frequencies for each band.

The measurements below are follow-up checks for the DM-32 and DM-36. Use a wattmeter and a dummy load.
Start with factory defaults.

| # | Do | Expect | Mark |
|---|---|---|---|
| 1 | In simplex FM, measure -L, L, M, H, and H+ at 146.000, 436.000, and 446.000 MHz | Record the baseline. By default -L matches L, H+ matches H, and L, M, and H use the factory rows | TX-load |
| 2 | Follow [Guided calibration](../../site/crucible/docs/channels.md#guided-calibration) in each range. After preparing a test, record the first transmission. Key again before preparing another test | The second transmission uses the radio's selected power level. After saving, the five levels in that range reproduce the measured outputs | TX-load |
| 3 | Remove one range's calibration. Then open the Advanced power table and select **Back to factory** | Removing one calibration restores the underlying settings in that range. Back to factory restores the baseline across all three ranges | TX-load |

## DM-32 and DM-36 microphone input (u155)

| # | Do | Expect | Mark |
|---|---|---|---|
| 1 | From a digital channel, open **Settings > Talk & listen > Mic test**. On a radio that used Mic input auto, check the indicated step. Speak at your usual distance | Mic input starts at 0. The bar responds to speech without transmitting | RX |
| 2 | Press **Down** once, close the screen and reopen it. Press **Up** to return to 0 | The step shows -1 when you reopen the screen and goes back to 0 | RX |
| 3 | Make several normal DMR calls | The radio completes the calls without resetting. If it restarts, leave it powered on and read the retained watchdog record | TX-air |

## MD-9600

The FM scan noise measurement is scheduled for 0.9.1.

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u97 | A zone with FM channels you know are empty, squelch 5; start a zone scan and let it run a minute | A reading, not a pass: does the noise on an empty FM stop clear the squelch line plus 6 dB? The level 5 open line is 52 (64 minus 3 per level over 1). Same row as 0.8.0 MD-9600 row 1: do it once | `noise`, `rssi_dbm`, `squelch`, `sql_close`; `scan.t_same`, `scan.t_change`, `scan_phase`. The one tethered item: read `view` while the scan sits on an empty stop | RX |

## DM-32 or another radio: Last caller scan display (u148)

Use a zone with FM and DMR channels and leave Scan resume on Carrier.

| # | Do | Expect | Mark |
|---|---|---|---|
| 1 | Check **Settings > Display > Scan display**, switch from **Traditional** to **Last caller**, then start a zone scan | Home shows **Scanning**. **# > 4** leaves the scan running and says **No calls heard yet**. Press **Back** to close the menu | RX |
| 2 | Let the scan stop for an FM signal, then a DMR call. Wait for the scan to move on after each | The usual receive display appears during each call. **Last heard** then shows the FM channel on its own, or the DMR channel and caller. The footer shows which key opens **Last heard** | RX |
| 3 | While it is checking other channels, press the key shown by **Last heard**. Select **Go to last heard channel**. Then start another zone scan | The radio stops on the recorded channel without transmitting. A new scan starts with an empty **Last heard** display and the jump unavailable | RX |

## Any one radio: DMR talkgroups (u78, ADR 010)

A DMR channel on a repeater whose RX group list holds two or more talkgroups (for example TG 51 and 52), and one on a
hotspot (your own Pi-Star or any MMDVM hotspot). In Settings > Keys, set one key to Next talkgroup and one to Prev
talkgroup. Set Knob to Talkgroups on a radio with a knob. Map a key to Call back before step 2. You can reuse one of
the talkgroup keys after step 1.

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u78 | On the repeater channel, press Next talkgroup, then Prev talkgroup. Turn the knob on Talkgroups if the radio has a knob | The list starts with the channel's talkgroup, then follows the RX group list without duplicates. The selection wraps. Home's talk line shows an arrow while the target is chosen for now | `dmr.target_id`, `dmr.target_manual` | RX |
| 2 | u78 | Leave the target on TG 51. Wait for a group call on TG 52 (or have a second radio send one) | The call screen's talkgroup line is inverted. On screens with room for the hint, it reads "Call back: this TG" | `dmr.target_id` (still 51) | RX |
| 3 | u78 | During or just after that call, press Call back, then key up; press Call back a second time | The first press targets TG 52 and PTT goes there; the second press returns to the channel's talkgroup | `dmr.target_id`, `dmr.reply_active`, `dmr.reply_s` | TX-air |
| 4 | u78 | On the hotspot channel, with Digital monitor on, let calls on other talkgroups play; then Call back to one | Each call not on the talk target is inverted, digital monitor too; Call back takes the last talkgroup heard | `dmr.hear_all`, `dmr.target_id` | TX-air |
| 5 | u78 | During a group call on the talk target, then a private call (a second radio calls your ID) | The call screen shows its hint in the row above the receive meter: "PTT replies", or "MON: digital monitor" with Digital monitor on. On a radio with a small screen the meter keeps its row and the hint is not shown | `ui.screen`; `dmr.reply_active` | RX |
| 6 | u78 | Settings > Talk & listen > Reply window 0. A group call on another talkgroup of the list, then on the talk target | The hint never says "PTT replies": it names where PTT goes, for example "PTT: TG 51" | `set.reply_s` (0), `dmr.reply_active` (0), `dmr.target_id` | RX |

## Any one radio: the Codeplug Editor's key mapping (u117)

Use the Codeplug Editor of a site build from release/0.9.0
(`uv run --no-project --with-requirements site/requirements.txt python3 tools/crucible_site.py`), on a radio with
the release/0.9.0 build.

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u117 | Read the radio. In the editor's Keys section, set a side key's press to Scan and its hold to Monitor; set a home key if the radio has one. Review changes, Store in radio | Only the functions the radio's firmware offers are listed; Review shows the key changes. On the radio, Settings > Keys shows the same; the press starts a scan and the hold opens the squelch | `ui.screen`; `scan`; `monitor` | RX |

## Any one radio: DMR roaming with 18 repeaters (u153)

Use an 80-channel-format zone with 18 DMR repeater channels on the same contact. If the zone uses the Roaming flag,
set it on all 18 channels. Leave **Wake probe** off.

| # | Card | Do | Expect | Read after | Mark |
|---|---|---|---|---|---|
| 1 | u153 | Select the 18th channel. Open **Tools > Roaming** and turn on **Roam in this zone** | Roaming is active on the 18th channel. The view lists all 18 sites in zone order | `roam.sites` (18), `roam.home` (17), `site.17` in `roam_extra` | RX |
