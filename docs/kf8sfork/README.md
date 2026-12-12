<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 David Behnke -->

# KF8S Fork Usage and Testing

Updated for v0.6.0 (December 1, 2026). This is Crucible, KF8S's downstream build of RadioFoundry, maintained
by dbehnke (KF8S). Read the [changelog](CHANGELOG.md) for the history, the
[Crucible documentation](https://tinker.wc8mi.net/crucible/docs/) for how each feature works, and the
[RadioFoundry manual](../user/README.md) for inherited features. Menu labels below are the English labels; available
modes and options depend on the radio and build.

## Which build to test

Test the newest release, **v0.7.0**: a full release (not a pre-release) with MD-9600 power levels and power tuning,
programmable keys, a knob that steps channels, volume or zones, 32 volume steps, and new talk permit and call end
tones. The [Crucible flasher](https://tinker.wc8mi.net/crucible/) selects it by default. The ZIP is
`crucible-v0.7.0.zip` on the [GitHub release](https://github.com/wc8mi/crucible/releases/tag/v0.7.0), with its
`.zip.sha256` beside it. It has an
image and a manifest for each radio: RT3S / MD-UV380 (5 W and 10 W), MD9600, DM1701, DM32, DB25-D PRO and DM-36.

## Radios

Each release has an image for seven radios; the AnyTone AT-D578UV has two, one for each MCU version (GD32 and AT32). The DM-36 and the AT-D578UV are **EXPERIMENTAL** while testing continues.

| Radio | Mark | Known problems |
|---|---|---|
| RT3S / MD-UV380 (5 W and 10 W) | | |
| MD9600 | | |
| DM1701 | | |
| DM32 | | |
| DB25-D PRO | | |
| DM-36 | **EXPERIMENTAL** | FM and DMR voice testing is ongoing. |

The DB25-D PRO was paused after v0.5.1 and is back from v0.6.0. The DM-36 is new in v0.6.0 ([changelog](CHANGELOG.md)).

## Hotspot image to test (v0.8.1)

Each radio has a second image, the Hotspot image ([ADR 013](../crucible/adr/013-md9600-repeater-image.md) revision 2):
the MMDVM hotspot in DMR, YSF, NXDN and M17, the SFR and, where written, split duplex. The rows are on the
[v0.8.1 test sheet](../crucible/test-0.8.1.md). Nothing here keys the radio without you: use a dummy load for every
transmit test. The transmit limits keep the split guard's values; there is no duty test before a release (the owner,
2026-12-04): check the power, the duty cycle and the heat of your own station.

- **The flasher.** Update one radio to the Hotspot image and back to Normal: the warning, the confirm box, and the
  settings and channels kept. The About screen says "Hotspot build".
- **Pi-Star, simplex.** A USB MMDVM modem, one frequency, `Duplex=0`, network slot 2: calls both ways. Then YSF, NXDN
  and M17 with their gateways.
- **Cool-down.** Make one network call longer than 180 s. The radio stops it, the hotspot screen shows COOLING, and
  Pi-Star logs NAKs from the modem. After the cool-down the next call goes out.
- **MMDVMHost, SFR.** `Duplex=1` with equal frequencies: a call on timeslot 1 is repeated on timeslot 2 and goes to
  the network. Pi-Star cannot start the SFR (mmdvm-protocol.md 6).
- **Two radios.** `tools/split_duplex_bridge.py` with two radios of the same kind (not the DB25-D PRO) as one duplex
  repeater for MMDVMHost.
- The DM-1701, MD-UV380 and MD-9600 run the hotspot for the first time.

## New in v0.7.0 to test

- MD-9600: the five power levels -L, L, M, H and H+. Channels that were on 1 W are on -L. Check each level on a
  wattmeter and a dummy load, and the Codeplug Editor's Power tuning with Save to file and Load from file.
- MD-9600 P1 to P4 and the orange key, DB25-D P1, P2 and VOL: set a function on press and hold, and check it on Home
  and in menus.
- Settings > Keys > Knob: Channel, Volume and Zone, the Selector toggle key and Knob sticky.
- Volume: 32 steps. A stored volume keeps its loudness. On the DM-36, step 1 is for quiet rooms and the middle is
  quieter than before.
- Talk permit and call end tones in DMR, P25, NXDN, YSF and M17: heard on the speaker, never on air.
- DB25-D PRO: FM receive level (Settings > Sound), and Speaker: Radio or Both (the speaker microphone plays only
  together with the radio).
- Tools > Tone search on an FM signal with a known tone or code.
- Satellite: Track from a digital channel; the channel comes back after the pass.

## New in v0.6.0 to test

- TX level rows (DMR, P25, NXDN, YSF, M17): -40 to -10 dBFS in 1 dB steps. Each Up or Down press applies at once;
  Back restores the old level. Check the level on the meter line while you talk.
- P25 and YSF VW with a radio of another make: the level both ways, and the voice quality. P25 TX default is -30 dBFS.
- MD-UV380 10 W image: Mic input 0 is the old -1. Check for mic clipping.
- Zones list: All channels after the VFO; zone steps go VFO, All channels, zone 1 and on. A scan in All channels is
  refused.
- Zone and VFO scan: empty stops are left early. Check that a weak signal still stops the scan.
- P25 and NXDN: the talk group name from Contacts on Home. NXDN with no TX contact and no group list: RAN only.
- DB25-D PRO and DM-36 (experimental): install, receive and transmit in each mode you use.

## New in v0.5.1 to test

- Settings > Advanced > Freq trim UHF and VHF: 0.01 ppm steps, a held key steps 0.1 ppm, and the Hz shown is where
  the radio puts the carrier. Check the carrier on a counter or SDR on each band you use, on radios other than the
  DM32 especially.

## New in v0.5.0 to test

- Codeplug editor: bulk edit (shift-click a range), filters, drag to reorder, zones from the channel form, duplicate,
  the APRS form. With a radio connected, M17 is offered.
- Hold Up or Down on Home starts a zone scan; Settings > Keys > Hold Up/Down.
- Dual watch with Monitor by default on: both sides hear every call; Back on one side keeps it off.
- DM32 and DB25-D: transmit through a weak DMR repeater.
- MD9600: power levels on a meter (1, 5, 10, 25 W and the top); check channels you saved at 5 W, which now transmit
  at 10 W. FM with CTCSS or DCS on frequency; no speaker click when the display turns off.

## New in v0.4.0 to test

- Tools > Satellite: no clicks while tracking an FM satellite; passes predicted again on each open; the screen stays on
  while a tracked satellite is up (try Pass squelch Normal). On the MD9600, the radar beside the text and the large
  elevation.
- Monitor by default on NXDN, conventional P25 and M17 channels, and during a zone scan. P25 shows "NAC any".
- The DMR and P25 call screens show more of the caller's ID database record. Dual watch expands the active pane in
  every mode.
- Settings > Advanced > Freq trim UHF and Freq trim VHF.
- Codeplug editor: open a CHIRP CSV file. Append (the default) adds its FM channels in a new zone and lists the rows
  it left out.

## New in v0.3.0 to test

| What | Where to look | Docs page |
|---|---|---|
| YSF VW and V/D mode 1 | Channel **Voice mode** (DN, VW, V/D 1) and **Deviation**; quick setting 6 switches DN and VW | YSF |
| M17 voice | An M17 channel (kind 7) from the Codeplug page or CSV; **Settings > My radio > M17 callsign** | M17 |
| Call screen | A YSF or M17 call shows the caller's callsign in the large font, as P25 does; dual watch panes show it too | YSF, M17 |
| My radio | **Settings > My radio**: DMR ID, NXDN ID, P25 ID, YSF and M17 callsigns, YSF radio ID, radio name, boot lines | Settings |
| Quick menu | 3 = mode setting, 5 = TX freq (VFO), 6 = Monitor or DMon (YSF: Voice mode), 8 = Talk to, Talkgroup or Target; VOX and Privacy tiles gone | each mode's page |
| P25 radio default | **Settings > Talk & listen > P25**: NAC and Talkgroup, kept after a restart; P25 Talkgroup picker | P25 |
| M17 destinations | A "#" address (#ECHO) and @ALL in the destination | M17 |
| Privacy | **Settings > Privacy > Privacy** On/Off: Off after the update | DMR |
| Conventional NXDN | Repeater access with the channel's unit ID; digital monitor on NXDN and P25 | NXDN, P25 |
| Satellites | **Settings > Location > Date & time** on a radio without GPS; the pass list; pass squelch | Satellites |
| Dual watch | A digital call during a look is muted; DMR with no caller does not stop the look | Scan |
| P25 | A channel marked encrypted by the Open25 editor refuses PTT ("Encrypted: receive only") | P25 |
| First install | The flasher's Install on a radio with the manufacturer's firmware | Install and update |
| Backup and restore | Make a backup and Restore on the site | Install and update |
| Audio defaults | After the update, **Mic AGC**, **Digital AGC RX** and **Digital AGC TX** are On; DM32 DMR, NXDN and YSF transmit at -30 dBFS | Audio |

The [Crucible flasher](https://tinker.wc8mi.net/crucible/) installs Crucible on a radio with the manufacturer's
firmware (Install) and updates a radio that runs RadioFoundry or Crucible (Update). Each radio's install card lists
what you need, what to do if a problem occurs, and its update-mode keys. Use Crucible only if you accept opinionated
features that are sometimes not tested. Back up your current settings/codeplug first.
These images do not embed a stock AMBE codec; the manifests preserve the installed codec regions.

## New display features to test

The current ZIP includes the new signal meter and RSSI correction. Test these on each radio:

1. Receive FM, DMR and P25; check the bottom S meter, numeric dBm and return of ordinary hints after reception.
2. In dual watch, check that A/B identifies the receiving channel even when PTT selects the other pane. If both
   receive, the star identifies that condition while the letter identifies the meter source.
3. Check power labels for explicit channel power, Default TX power and temporary power, including a split channel.
4. Open **Settings > Advanced > RSSI correction**. Adjust each band independently; verify persistence after restart
   and that **Reset to default** clears both. A known −93 dBm input should reach S9 after correction.
5. Check normal caller identity, unknown caller IDs, large text, key lock, banners and menu navigation. Mono meters
   should use hollow S cells, filled over cells and inactive underlines, with no divider after S9.

Host tests cover scale thresholds, display correction, ownership/freshness, settings migration and UI navigation.
All four firmware images passed size, stack, provenance and warning checks. A separate firmware build with the
meter disabled also passed. The shared startup stack gained 64 bytes to retain its required margin. Radio
validation and RSSI calibration remain owner tests.

## Suggested test order

1. Confirm the build identity in **Settings > Advanced > About** and check ordinary channel/menu operation.
2. Test RX AGC and the caller display while receiving familiar calls.
3. Check power selection and inheritance without transmitting first.
4. Test microphone mappings and navigation on the MD9600.
5. Compare transmit audio and power only on a suitable permitted test channel or bench setup.
6. Restart and confirm that saved preferences remain. Report failures with the template below.

Changing one setting at a time makes comparisons useful. Keep listening volume, microphone distance and the test
phrase consistent when comparing audio.

## Digital receive audio AGC

**Settings > Talk & listen** provides **DMR RX AGC**, **P25 RX AGC** and **NXDN RX AGC** where built.
They start **Off**. Choose **-25 dBFS** as a starting point for the mode you are testing. This is separate from
microphone AGC and from RF signal strength. The speaker volume still controls listening volume; FM is unchanged.

Enable **Settings > Display > RX audio levels** to show averaged input/output levels where the layout supports
them. For example, `AGC -37 > -25 dBFS` means quiet decoded input was raised before volume. These are measured
levels, not promises that every syllable reaches the target. Gain and peak limits can prevent reaching it.

Test a quiet and a louder caller with AGC Off, then repeat with it enabled. Check intelligibility, consistent
average volume, the start of each call, pauses, and any pumping or bursts. Repeated calls can start using remembered
caller levels; ten recent callers are remembered in RAM until power-off. Compare a fresh restart as well.
A pause eventually changes the audio-level readings to dashes. See [RX AGC specification](../spec/rx-agc.md).

## P25 microphone AGC and manual gain

Use **Settings > Talk & listen > Mic AGC**:

- **On:** P25 removes incoming microphone DC bias and uses shared PCM AGC with a **-30 dBFS input target** before
  IMBE encoding. DMR uses the AMBE codec's own AGC, retaining its existing board calibration.
- **Off:** **Mic gain** is the manual control. It has steps 0-10, with 5 as the normal baseline and 2 dB per step.
  P25 still removes DC bias before manual gain. Applicable digital peak protection remains active.

While AGC applies, the manual gain row shows AGC and is dimmed. P25's -30 dBFS is an encoder-input target, not a
fixed decoded speech level and not an RF power value. It was -20 until the IMBE level fix, which made other radios
hear the encoder's input at about its own level; it is now the radio's TX default, as for DMR.
The previous DM32 AMBE-specific correction is not applied to the P25 path.

Compare the same normally spoken phrase with Mic AGC Off at gain 5, then On. Ask a receiving operator to compare
clarity and average level, or measure decoded audio with a consistent receiver setup. Report microphone type
(internal or speaker mic), distance, mode, gain/AGC, RX AGC on the receiving end and any clipping or distortion.
Test DMR separately; it does not use the P25 PCM target. Software cannot repair an input already clipped in hardware.

## DMR and YSF TX levels

**Settings > Talk & listen** has **DMR TX level**, **YSF TX level** and **Mic input**:

| Setting | Values | What it does |
|---|---|---|
| DMR TX level | Off, -40 to -10 dBFS (1 dB steps) | The level the leveler holds your voice at before the AMBE encoder, for DMR and NXDN. A level replaces the codec's own AGC. Off keeps Mic gain and Mic AGC |
| YSF TX level | the same | The same for YSF |
| Mic input | -3 to +12, default 0 | The microphone's analog input level for FM and digital voice. Lower it if your audio sounds distorted |

The new Mic input 0 corresponds to the previous -4. Updating keeps the hardware gain you saved. Use **Mic test**
to check for clipping on the digital audio path without transmitting. On the DB25-D PRO, Crucible's Digital AGC and
NXDN radio default have not been tested yet.

Set the digital TX levels with two radios:

1. On radio B, turn on **Settings > Display > RX audio levels** and that mode's **RX AGC**.
2. Talk on radio A at your normal voice and distance.
3. On B's main screen, read the first number in `AGC in > out dBFS`: the level B decoded. The second is after B's
   own AGC; ignore it.
4. Step A's TX level until B reads the level you want. Swap the radios and repeat, once on DMR and once on YSF.

Report the TX level each radio needed for the same decoded reading, with the mode and microphone used. If the radios
agree, that value can become the default AGC target.

## Restored receive display

The recent digital RF signal-display enhancement has been removed from the branch because it crowded the screen.
The earlier caller and dual-display layouts are restored. The added **RX details** setting, held-reading markers
and expanded digital numeric RF meter are removed. Existing signal displays from before that enhancement remain.
Digital RX AGC and its optional **RX audio levels** setting remain available.

Check caller names, destinations and dual panes in normal and large text, with RX audio levels on/off.
Confirm that text has the earlier spacing and that caller identity remains readable. RF dBm measures received
signal strength; audio dBFS measures audio level. Report which one a reading represents.

## Transmit power: radio default, channel override and temporary choice

1. Set **Settings > Talk & listen > Default TX power** to **Factory default** or a supported level.
2. In the [channel editor](../user/07-channels-zones-vfo.md), set **Power** to **Radio's (level)** to inherit it,
   or choose an explicit channel level. Save the channel with **Hold OK** or its **Save** row.
3. On Home, **\*** then **1** opens the full supported-level picker. **OK** applies; **Back** cancels.
   This is temporary on a saved channel. **Hold OK** on Home saves the temporary level to that channel.
4. The VFO retains its own power across restart. An explicit channel level is independent of the radio default.

Changing the radio default reloads the current channel and clears temporary overrides. The power key still cycles
supported levels on radios that expose that key. Labels follow the TX band where supported. The
[radio reference](../user/23-radios.md) lists each radio's levels; labels are nominal where wattmeter checks are pending.

Test an inherited channel and an explicit-power channel. Change the default and verify only the inherited power
follows it. Check picker cancel/save, restart persistence and VHF/UHF labels. On MD9600, the highest labels differ
by band. No arbitrary new wattage levels were added.

The connected **web codeplug editor** also offers the radio's actual level choices. Without known radio metadata,
it uses the generic codeplug scale; those generic level numbers are not watts. Compare a channel written from the
web editor with its on-radio Power row. See [Programming](../user/04-programming.md).

## P25 caller names and dual caller display

Enable **Settings > Talk & listen > P25 contact lookup**; its default is **Off**. P25 callers may then use a name
from private contacts or the installed DMR ID database. Unknown IDs stay numeric. This is a local convenience:
P25 and DMR IDs can identify different people, so do not treat a lookup as verified identity.

Test a known ID, an unknown ID and a long name with lookup On/Off. Check the active caller and destination in
single and dual views, including with RX audio levels enabled. Report missing,
misattributed or stale caller information, with the numeric ID and lookup source.

## MD9600 microphone keys

Open **Settings > Keys**. **Mic A**, **Mic B**, **Mic C** and **Mic D**, and their hold rows, follow P3, P4 and Orange.
Existing assignments are retained. Default microphone actions remain A = previous zone, B = next zone,
C = Monitor, D = Talk target.

Useful assignments include:

| Function | Behavior |
|---|---|
| Back | Normal Back navigation; a hold follows normal Home navigation, preserving unsaved-edit confirmation |
| Scan skip | Temporarily skips the channel that stopped a running scan, until scanning stops; not a permanent scan-list edit |
| Talk target | Opens the current DMR talk-target/contact picker; it does not edit the contact database |
| VFO/Channel | Switches between channel and VFO mode |

Scan skip does not perform nuisance deletion in dual watch, and has no channel to skip when scanning is stopped.
The Talk target picker is DMR-only. Press and hold assignments are independent: set both **Mic A = Back** and
**Mic A hold = Back** for Back/Home navigation on that key. Setting only the press action leaves the hold's
selected or default action unchanged. Available press/hold choices depend on the function; raw held Monitor and
emergency behavior retain their existing rules.

Microphone **A/B** has a dedicated behavior:

| Context | Press | Hold |
|---|---|---|
| Menu, dialog or editor | Normal OK/Select | Normal OK hold, including Save where offered |
| Home with dual display active | Normal OK | Select the other A/B pane |
| Home in standalone VFO mode | Normal OK | Select the other VFO memory without starting dual watch |
| Home on a channel, dual display off | Normal OK | Explains that A/B selection is unavailable |
| Frequency entry | Normal OK | Keeps normal entry/OK behavior |

A/B no longer directly means VFO/Channel. Assign that function to A-D if desired. A long press should not also
trigger the short action. Digits keep their existing entry/DTMF behavior; long-digit shortcuts were not added.
A-D still represent their DTMF symbols during FM transmit.

Try Mic A = Back and Mic A hold = Back, Mic B = Scan skip, Mic D = Talk target, and another slot = VFO/Channel. Confirm
assignment persistence after restart. Check A/B through lists, dialogs and an unsaved channel edit; cancel discard
and verify pending text survives. Verify distinct VFO A/B frequencies, selected dual pane, key lock, PTT and the
unchanged panel keys. The new behavior needs real microphone testing; host tests alone do not establish it.

## Legacy settings and AES recovery

Each firmware update turns Mic AGC, Digital AGC RX and Digital AGC TX On ([ADR 003, revision
1](../crucible/adr/003-digital-agc.md#revision-1-one-tx-default-and-on-after-every-update)); you can turn each Off
until the next update. Older settings layouts can hide RX audio levels: recheck that setting after upgrading. AES transmit-counter state is preserved separately; factory reset does not clear it.

If **AES recovery required** appears, follow the [AES recovery instructions](../user/09-dmr.md#aes-recovery).
**Keep AES counter** is only for a verified latest valid counter for that radio. **Use new AES keys** requires
retiring/replacing all previously used transmit keys first. Cancel leaves AES transmission blocked. Do not clear
or reset the counter simply to make a test proceed. Report an unexpected upgrade/recovery prompt to the maintainer.

## Optional P25 calibration: not in the standard package

The current four-image ZIP has `CONFIG_P25_PARROT=n`; no calibration screen is expected. A special build can
include **Settings > Advanced > P25 calibration**, at a substantial RAM cost and with a compact feature profile.
It is P25-only; the intermediate AMBE diagnostic was removed.

With a calibration-enabled build, choose **Record speech** and speak normally for the two-second capture. The radio
uses the same conditioned recording for five targets and a separate verification pass; allow about 80 seconds.
A verified recommendation targets decoded active speech near -25 dBFS and does not save a setting. Report the
status, suggested target, all AGC/Enc/Dec and Gain/Limited rows, microphone DC and rail counts. No recommendation
means the run did not verify a target. Playback is local; transmission, including Emergency, is suspended while
that screen is open. Raw captured audio is erased after the sweep or exit. See the
[calibration instructions](../user/17-settings.md#p25-calibration).

## Report a test result

Copy this template into your report to KF8S. For a display issue, a photo is useful; avoid publishing private
contacts, keys or personal data visible on the screen.

```text
Radio/model and hardware revision:
Firmware version (About, for example v0.1.0):
Internal microphone or speaker mic:
Mode, channel/VFO, single/dual display:
Feature and exact menu setting:
Steps to reproduce:
Expected behavior:
Actual behavior:
Readings (include units: RF dBm or audio dBFS):
Receiving radio/software and its RX AGC setting, if testing TX audio:
Reproduces after restart? Frequency of failure:
Photo/log or comparison with previous build, if available:
```

Useful results include successful checks. Record which combinations you tested; do not assume a pass on one radio
or one mode covers the others. Latest packages have size/stack checks, host tests and independent source review;
RF output accuracy, RSSI accuracy and hardware behavior still need owner verification.
