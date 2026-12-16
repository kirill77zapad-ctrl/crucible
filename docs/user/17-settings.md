<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 David Behnke -->

# Settings

Open Settings with **OK**, **7**, or with **\***, **0**. Settings are grouped by what they are for. A number key opens
a group directly. Find also reaches each setting by name: type its first letters on Home.

<img src="../ux/screens/160x120i5/settings.png" width="200" alt="Settings">
<img src="../ux/screens/160x120i5/settings_display.png" width="200" alt="Settings, Display">

## Changing a setting

Each row shows its current value.

- On/off and list settings change with **OK**: each press goes to the next value.
- Number settings open an editor on **OK**. Change the value with **Up** and **Down** (or the channel knob), or type
  it with the number keys, press **OK** to keep it, **Back** to leave it unchanged. A typed value outside the range,
  or between steps, isn't taken: the radio says "Not changed" with the range.
- A setting takes effect and is saved as soon as you change it. There is no separate save step.

<img src="../ux/screens/160x120i5/settings_editor.png" width="200" alt="Editing a number setting">

Some settings are on the menu before the feature behind them exists, or don't apply to this radio. They are dimmed.
**OK** on a dimmed row says why. The Status column of each table shows this:

| Status | Meaning |
|---|---|
| Works | Acts now and is kept across power off |
| Works, not kept | Acts now, back to the default after power off |
| Dimmed | Not built yet, or not on this radio. **OK** says why |

## Reference

### Sound (key 1)

| Setting | Values | Default | What it does | Status |
|---|---|---|---|---|
| Key tones | On, Off | On | A short beep on each key press | Works |
| Volume | 0 to 32 | 16 | The speaker volume, on radios without a volume knob only (the row is not shown on the others). 0 is mute. A level saved by an older build (16 steps) is carried over: step 8 becomes 16. The **Volume** key opens a screen that changes it faster ([Radio reference](23-radios.md#key-roles)) | Works |
| Tone volume | 0 to 10 | 5 | The loudest the radio's beeps get. Beeps follow the speaker volume up to this level, so turning the volume down makes them quieter too. On some radios beeps stop getting louder above volume step 14, so voice can be turned up without louder beeps | Works |
| Talk permit tone | On, Off | On | The beep when a DMR, P25, NXDN, YSF or M17 transmission starts ([DMR](09-dmr.md)) | Works |
| Call end tone | On, Off | On | The two-note beep when a digital call you heard ends | Works |
| TOT warning tone | On, Off | On | The beep a few seconds before the transmit time-out cuts a transmission | Works |
| Battery tone | On, Off | On | The beeps for a low and a critical battery | Works |
| TX denied tone | On, Off | On | The low tone when the radio refuses PTT or the time-out cuts a transmission | Works |
| Scan stop tone | On, Off | Off | A short beep when a scan stops on a signal | Works |
| Emergency tone | On, Off | On | The warble when the radio hears someone's emergency. Dimmed in a build without DMR emergency | Works |
| Voice prompts | Off, 1, 2, 3 | Off | How much the radio speaks from its voice pack. 1: the channel number on a change, and the mode. 2: also the zone and channel names, the VFO frequency and the channel a scan stops on. 3: also the caller after a received call. At every level but Off, a menu says its title, the row you move to and its value; a list of channels, contacts or zones says the name only; each letter or digit you type is said, and a deleted one. At 2 and 3, a new talk target is said. Any key stops a prompt; on DMR the call is quieter while one plays. Say again and Say status (a key function, or hold SK3) speak at every level, Off included. A build without voice prompts shows this row dimmed. Load a pack on the site's Voice prompts page (Tools > Voice prompts) or with `tools/cps_fast.py voice <file.cvp>` while the radio is on: no restart; with this setting Off, a loaded pack turns it to 1 | Needs a voice pack |
| Callsigns | Letters, Phonetic | Letters | How a spoken callsign or name is spelled: "K F 8 S" or "Kilo Foxtrot Eight Sierra". Shown in builds with voice prompts | Needs a voice pack |
| Message tone | On, Off | On | A three-note tone when a text message arrives | Works |
| Click suppress | On, Off | On | Holds the speaker amplifier part way off while it is quiet instead of switching it off, so it does not click each time sound starts. A quiet click can remain. Only on radios that offer it ([feature matrix](../feature-matrix.md)) | Works |
| Speaker | Radio, Mic speaker, Both | The radio's choice | Where sound plays: the radio's own speaker, the speaker in a speaker microphone, or both. Volume and tones are the same on each. Crucible sets the radio's choice again after each firmware update. Only on radios that offer it ([feature matrix](../feature-matrix.md)) | Host tested |
| FM receive level | 0 dB to +12 dB (the levels the radio offers) | The radio's default | The gain of FM receive audio, on radios with an output stage after the receiver: how loud FM is next to digital voice at the same volume. Only on radios that offer it ([feature matrix](../feature-matrix.md)) | Host tested |
| Vibrate | On, Off | On | The radio vibrates for a text message, a call alert, a private call to you and an emergency it hears. Only on radios with a vibration motor ([Radio reference](23-radios.md)) | Works |

### Display (key 2)

| Setting | Values | Default | What it does | Status |
|---|---|---|---|---|
| Brightness | 10 to 100 %, steps of 10 | 100 % | Backlight brightness. Also in quick settings, tile 9 | Works |
| LCD clock | 18 MHz, 4.5 MHz | 18 MHz | On a radio that offers this choice, changes only the display transfer rate. The choice is saved across restarts. | Built; radio check pending |
| Backlight Dim/Off | 5s/20s, 10s/40s, 30s/2m, 1m/4m, 2m/8m, 10s/dim, 30s/dim, 1m/dim, 2m/dim, Never | 30s/2m on a handheld; **Never** on a radio made for vehicle power, which is read at a glance while driving ([radio notes](23-radios.md)) | Without a key press, the backlight dims to a fifth after the first time and goes off after the second. The "dim" choices dim and never go off | Works |
| Theme | Dark, Light, High contrast, Night (red) | Dark | The screen colors. Night (red) uses only shades of red on black, so your eyes stay adapted to the dark; RX, TX and warnings differ by brightness and their word, not color. The power-on screen keeps its own colors. Not on radios with a monochrome screen | Works |
| Highlight color | Default, Red, Orange, Yellow, Teal, Light blue, Purple, Pink | Default | The color of the selected row or tile and of the channel number on Home. Not in the Night theme, which is always red. Not on radios with a monochrome screen | Works |
| Filled status bar | On, Off | On | Fills the top status line with the highlight color (light gray with Default, white in the high-contrast theme, bright red in Night) and draws its text black. Not on radios with a monochrome screen | Works |
| Large text | On, Off | Off | Home shows only the status line, the channel and the talk target, large | Works |
| Hint row | On, Off | On | The bottom line with key hints | Works |
| Menu style | Grid, List | Grid | The hub, Tools and Settings as a grid of icons, or as lists. The number keys are the same in both ([Keys](05-keys-and-navigation.md)). Not on radios with a monochrome screen | Works |
| Talkgroup name first | On, Off | Off | Home's talk line reads "World TG 91" instead of "TG 91 World": on a small screen the name is what fits. A side key set to **TG name / number** switches it too. On radios with DMR | Works |
| Scan display | Traditional, Last caller | Traditional | Traditional shows the channel being checked. Last caller shows Scanning and the last channel heard in this zone scan, with a digital caller when known. Active calls use the usual receive display. See [While scanning](12-scan.md#while-scanning) | Host tested |
| Language | English, Español, Italiano, 中文 | English, or the Radio language picked in the web installer | The language of the menus and messages. A factory reset goes back to that default. The list shows every language RadioFoundry has; one that isn't in your firmware is dimmed. Firmware with English alone has no Language setting. Pick it when you install with the web flasher to get it ([Installing](02-installing.md)). Chinese is off by default and needs a 16 px line ([Radio Reference](23-radios.md)). Names, callsigns and the standard radio abbreviations (TG, CC, VFO) stay as they are | Works |

### Talk & listen (key 3)

| Setting | Values | Default | What it does | Status |
|---|---|---|---|---|
| Reply window | 0 to 30 s | The codeplug's hang time, else 10 s | How long **PTT** answers the last call ([DMR](09-dmr.md#replying)). 0 turns it off | Works |
| TX timeout | Off, 30 s, 1, 2, 3, 5, 10 min | 3 min | Longest transmission, for channels without their own timeout in the codeplug | Works |
| Default TX power | Factory default, each supported level | Factory default | Power inherited by channels set to Radio's. Explicit channel levels and the VFO keep their own power. A change reloads the current channel, clearing temporary changes. Requires `CONFIG_TX_POWER_MENU` | Host tested; hardware checks pending |
| Default squelch | 0 to 9 | 5 | The FM squelch level when a channel doesn't set one | Works |
| Default power | The radio's power levels | The radio's default level ([Radio reference](23-radios.md)) | The transmit power of channels whose power is the radio's ("Radio's" in the channel editor, 0 in the codeplug). Channels with a power of their own keep it. Dimmed on a radio with one level | Works |
| VFO step | Auto, 2.5, 5, 6.25, 8.33, 10, 12.5, 20, 25, 50, 100 kHz | Auto | The step of Up, Down and the knob in the VFO. Auto is 25 kHz at width 25K and in AM, else 12.5 kHz. 8.33 kHz, the air band spacing, is listed only on radios with air band receive. Only on radios with a VFO | Works |
| FM broadcast step | 200 kHz, 100 kHz | 200 kHz | The VFO step in the broadcast band. 200 kHz lands on the odd tenths (88.1, 88.3), the stations in the Americas. You can still type any frequency. Only on radios with a broadcast receiver ([Air band and FM broadcast](07-channels-zones-vfo.md#air-band-and-fm-broadcast)) | Works |
| Mic gain | 0 to 10 | 5 | Microphone level, 2 dB a step. 5 is the radio's normal level. Sets DMR and P25, and FM on the radios that set the level in their microphone path ([Radio reference](23-radios.md)). Digital peak protection holds back loud peaks before encoding when built in. A change counts from the next transmission. The row stays editable in FM on radios with an FM gain control. In digital modes it shows "AGC" and is dimmed when the codec's Mic AGC or P25 TX level takes over. P25 uses the saved step when its TX level is Off or compiled out | Works (DMR); FM not checked on air |
| Mic test | (action) | | Shows how loud your voice reaches the digital encoder, without transmitting. Talk at your normal distance: the screen says Too quiet, Good, Too loud or Clipping, with a bar from -60 to 0 dBFS that marks the good band (-45 to -20) and the -30 target. With **Mic input** shown, use Up and Down to change the analog input step while you talk. The default is 0 and the radio saves your adjustment. Where the screen shows **Mic gain**, you can adjust it with the same keys while Mic AGC is off. Receive resumes when you leave the screen. On an FM channel the screen says FM isn't measured. Requires `CONFIG_MIC_TEST` | Host tested; on-device checks pending |
| Mic AGC | On, Off | Off | A build with `CONFIG_AUDIO_AGC_ON_UPDATE` sets it On at the first start after a firmware change, with Digital AGC RX and TX; you can turn each Off until the next change. The codec's own microphone AGC for DMR, on radios whose codec has one (dimmed elsewhere). It keeps the board's fixed AMBE calibration, unless a DMR or YSF TX level is in force: then the TX level levels instead. When AGC applies, it takes over from the manual step. Software cannot repair audio already clipped by the microphone input. P25 has its own leveling: the P25 TX level | Host tested; on-device checks pending |
| Digital AGC TX | On, Off | On | On: the radio's own TX level for every digital mode (-30 dBFS), and -30 dBFS for M17 ([which levels](../feature-matrix.md)). The TX level rows below are dimmed and show the level in use. Off: each row's value applies. Your values are kept while it is On | M17 checked on air; the other modes host tested, on-air checks pending |
| DMR TX level | Off, -40 to -10 dBFS | Off | With Digital AGC TX Off: the level the radio holds your voice at before the DMR encoder, 1 dB a step. OK opens the row; each Up or Down press changes the level at once, so PTT sends what the row shows. OK closes the row, Back puts the old level back. Off uses Mic gain and Mic AGC as above. A level replaces the codec's AGC. To choose one, see [Setting a TX level](#setting-a-tx-level). Requires `CONFIG_TX_MIC_LIMITER` | Host tested; on-air checks pending |
| P25 TX level | Off, -40 to -10 dBFS | -30 dBFS | The same for P25. While leveling, builds with `CONFIG_TX_RUMBLE_FILTER` reduce sustained low-frequency rumble before encoding. Off uses Mic gain. Only in builds with `CONFIG_P25_TX_AGC` | Host tested; on-air checks pending |
| NXDN TX level | Off, -40 to -10 dBFS | the DMR TX level's | The same for NXDN. Only in builds with NXDN | Host tested; on-air checks pending |
| YSF TX level | Off, -40 to -10 dBFS | Off | The same for YSF. Only in builds with YSF | Host tested; on-air checks pending |
| M17 TX level | Off, -40 to -10 dBFS | -30 dBFS | The same for M17. M17 starts at -30, the lowest of the modes' defaults, which leaves its codec headroom. Use **Mic test** to check for clipping. Only in builds with M17 | Works |
| Mic input auto | On, Off | On | Sets **Mic input** for you while you talk in a digital mode, and in FM on radios that can measure their FM microphone ([which radios](../feature-matrix.md)). It lowers the input gain when peaks approach clipping or the input clips. It raises gain only when it detects quiet speech, up to one step per second of speech, toward -25 dBFS. The radio keeps the level it learned after power-off, and FM transmits at it too. **My radio > Mic level** shows it. On radios without Mic input it is dimmed. In builds with `CONFIG_MIC_AUTO` | Host tested; on-air checks pending |
| Mic input | -3 to +12 | 0 | The analog input level for digital voice and FM. The default 0 is four hardware steps below the original factory level. Upgrading keeps a saved input's actual gain. In builds with Mic test and without Mic input auto, adjust it in **Mic test**. Other builds offer this row on radios with analog input adjustment. Lower it if **Mic test** shows **Clipping** | Host tested; on-air checks pending |

| NXDN | | | Opens the [NXDN radio default](#nxdn-radio-default). On radios with NXDN | Host tested |
| P25 | | | Opens the [P25 radio default](#p25-radio-default). On radios with P25 | Host tested |
| MDC-1200 | | | Opens the [MDC-1200 radio-wide ID](#mdc-1200-radio-wide-id). Only in builds with MDC-1200 | Host tested |
| M17 | | | Opens the VFO's M17 settings: **CAN**, **Hear every CAN** and **Destination** ([M17 in the VFO](07-channels-zones-vfo.md#m17-in-the-vfo)). Only in builds with M17 | Host tested |
| Mic noise reduction | On, Off | On | Reduces steady background noise (fans, engines, wind) in what you send on DMR, also between words. Turn it off if a steady sound you want heard is cut. Dimmed on radios whose voice codec can't do it | Needs an on-air check (DMR) |
| Monitor by default | On, Off | Off | Digital monitor (DMR: every talkgroup, promiscuous; NXDN: every RAN and group; P25: every NAC and talkgroup; M17: every CAN; Tier III: every talkgroup's call on the system) goes on each time you select a DMR, NXDN, conventional P25 or M17 channel. A zone scan keeps it on at every digital channel, from whatever channel you start it, FM too. Turned on during a zone scan, it applies for the rest of the scan. In dual watch, each channel gets it the first time the radio listens there. **Back** on Home turns it off until the next channel; in dual watch, on the selected channel until the watch ends. Not in the VFO | Works |
| Show talker alias | On, Off | On | Show received talker aliases (names) under the caller's ID | Works |
| Scan resume | Carrier, Time, Stop | Carrier | When a scan leaves a signal. Carrier: Scan delay after the signal ends. Time: moves on after Scan hold of continuous signal (the count restarts with each over), or Scan delay after the signal ends. Stop: the scan ends on the signal and stays on that channel. Takes effect at once, in a scan already running too. Dual watch always waits for the signal to end ([Scan](12-scan.md#how-the-scan-moves)) | Host tested |
| Scan delay | 1 s, 2 s, 3 s, 5 s, 10 s, 15 s | 5 s | How long a scan stays on a channel after the signal ends before it moves on, so it hears the reply. Takes effect at once, in a scan already running too. A radio updated from older firmware keeps 2 s if a setting such as Key tones, TX timeout or Backlight was changed since its last factory reset ([Scan](12-scan.md#how-the-scan-moves)). A wait set over the debug link that isn't in the list is shown in seconds until you pick one. Dimmed when Scan resume is Stop. Dual watch has its own delay, below | Host tested |
| Scan hold | 3 s, 5 s, 10 s, 15 s, 30 s | 5 s | With Scan resume Time: how long a scan stays on a continuous signal before it moves on, even if the signal goes on. The count restarts with each over. Dimmed with Carrier or Stop, and OK says why. A hold set over the debug link that isn't in the list is shown in seconds until you pick one | Host tested |
| Pass squelch | Open, 1 to 9, Normal | Open | The FM squelch while a tracked satellite is up, from AOS to LOS, so a fading satellite signal isn't chopped. Open: the receiver plays the whole pass, no need to hold Monitor. 1 to 9: that level. Normal: the radio's own squelch. Changing the squelch during a pass gives you your own level until the pass ends. Applies at once. Satellite builds ([Satellite tracking](18-satellite.md#pass-squelch)) | Host tested; on-air check pending |
| P25 contact lookup | On, Off | Off | On P25 Home and dual watch, use a private contact or the installed DMR ID database to name the caller; unknown IDs stay numeric. Rich caller display keeps the numeric ID alongside a known label. Useful when callers use their DMR IDs on P25. Names are local labels; P25 IDs can belong to different people. Available with P25 caller lookup built in | Host tested; radio listening check pending |
| Dual watch talk back | On, Off | Off | Off: a call on the other channel never moves **PTT**. On: when a call ends on the other channel, that channel becomes the selected one for 10 s (restarting with each reply and call there), so **PTT** answers there ([Dual watch](12-scan.md#talk-back)) | Works |
| Dual watch delay | 0.5 s, 1 s, 1.5 s, 2 s, 3 s, 5 s | 1 s | How long dual watch stays on a channel after a call ends, for the reply. It looks at the other channel meanwhile and shows **Busy** there ([Dual watch](12-scan.md#the-wait-after-a-call)) | Works |
| SFR receive | Repeater, First copy, Dual-path RX | Repeater | Experimental. What a single frequency repeater user plays ([Standalone SFR](14-hotspot.md#standalone-sfr)). Repeater: only the repeater's copy. First copy: the talker's or the repeater's copy, whichever arrives first. Dual-path RX: both copies, with each damaged voice frame taken from the other copy. Dual-path RX is missing from builds without it | Works (Repeater). First copy and Dual-path RX depend on the radio: some hear only one copy at a time ([Radio reference](23-radios.md)) |
| SFR CW ID | Off, 5, 10, 15, 30 min | Off | Experimental. How often a single frequency repeater channel sends its callsign in Morse ([Standalone SFR](14-hotspot.md#standalone-sfr)). The callsign is the radio name's first word (before a space, `-` or `/`), and only if it looks like one: 4 to 7 letters and digits, at least one of each. Otherwise nothing is sent. The ID goes out in FM on the channel once the repeater has carried traffic and has been quiet for 2 s, at most once per interval. Missing from builds without it | Works |

On builds with `TX_AGC2` and `TX_DEESS`, a nonzero TX level selects the adaptive level and sharp S control for DMR,
NXDN, YSF V/D and VW, P25 or M17 when that mode is built. To use the manual gain instead, turn **Digital AGC TX**
off and set that mode's TX level to Off. Turning **Digital AGC TX** off alone can leave a saved nonzero level active.
YSF V/D uses the YSF TX level row, while YSF VW uses the P25 TX level row.
M17 applies a level change on the next transmission. These expanded mode paths have simulation evidence only.

### Privacy (key 9, 2)

If the firmware was built without privacy, Settings has no Privacy entry.

| Setting | Values | Default | What it does | Status |
|---|---|---|---|---|
| Key type | Off, 8-bit (1-255), 16-bit (0-65535) | Off | The kind of basic privacy key ([DMR](09-dmr.md#privacy)). Off removes the key | Works |
| Key | 8-bit 1 to 255, 16-bit 0 to 65535 | | The key value, typed with the number keys. Dimmed until a type is chosen | Works |
| Privacy | On, Off | Off | Scrambles your DMR calls with the key. Refuses On without a key type. Off once after a firmware update; the key stays | Host tested |

<img src="../ux/screens/160x120i5/privacy.png" width="200" alt="Settings, Privacy">

### Location (key 6)

| Setting | Values | Default | What it does | Status |
|---|---|---|---|---|
| GPS | On, Off | On | The GPS receiver, on radios that have one ([Radio reference](23-radios.md)). Off powers the module down and the radio has no fix (APRS and DMR use the computer's or the fixed position); the change takes effect at once. Without GPS the row is dimmed and says "No GPS on this radio" | Dimmed without GPS |
| Position format | Degrees, Deg min sec, Grid, UTM | Degrees | Coordinate format on Tools > Position > Status. UTM shows WGS 84 zone, hemisphere, easting and northing in meters when included in the build | Dimmed without GPS |
| Send position | Off, 1 min, 5 min, 15 min | Off | Send your position at this interval | Dimmed without GPS |
| Answer GPS requests | On, Off | On | Answer LRRP location requests (Find also finds it as "position"). With no position the answer is "no fix" | Works |
| Position source | Auto, GPS, Computer, Fixed | Auto | Where your position comes from, for DMR calls, location requests and APRS. See Position below | Works |
| Fixed position | Latitude, Longitude, Grid | Not set | A position you type in, for a radio without GPS or one that stays in place: degrees, or a Maidenhead grid square such as EN82mn ([how to type it](13-aprs.md#position)) | Works |
| Save GPS position | Action | | Save the current GPS fix as the fixed-position fallback. Requires a fresh fix | GPS builds |
| Send in DMR calls | On, Off | Off | Put your position into your DMR voice calls ([DMR](09-dmr.md#position-in-calls)) | Works |
| Send in YSF calls | On, Off | Off | Put your position into your YSF voice calls (DN and V/D mode 1). A gateway may pass it on to APRS, where anyone can see it. Off again after every firmware update ([YSF](07-channels-zones-vfo.md#ysf-in-the-vfo)) | Untested on air |
| Date & time | UTC date, UTC time | Not set | The clock satellite prediction uses. A GPS or computer fix sets it; type it here when neither has. See Date & time below | Satellite builds |
| Fix beep | On, Off | Off | Play one tone when the GPS receiver gets its first fix after power-on. The tone waits until the radio is idle. Set **Tone volume** in **Settings > Sound** | Radios with GPS and sound |

#### Date & time

The radio keeps one UTC clock. A GPS fix or a computer's NMEA sets it, and so does a time you type here. The last one
set wins, so a typed time holds until the next fix. The **Source** row says where the time came from and how long ago
(GPS, Computer, Typed or RTC). On radios with a real-time clock the time is saved there and comes back after a restart.

| Key | In the editor |
|---|---|
| **OK** | Open the row; then the next field; on the last field, save |
| Long **OK** | Save at once |
| Digits | Type the field. It moves on when full |
| Up / Down, knob | Step the field |
| **Back** | Take back a digit, then go to the field before, then leave unchanged |

Type UTC, not local time. Saving the date keeps the clock's time of day; saving the time keeps its date. Years 2020 to
2099 are accepted.

#### Position

Your position is used by DMR calls (Send in DMR calls), by location requests from a dispatcher (Answer GPS requests)
and by APRS. None of them needs the others: a radio without APRS still reports its position over DMR.

- **Auto** takes a fresh GPS position, else the computer's, else the fixed one. Use **Save GPS position** while you
  have a fix to store your current coordinates there; the radio can then use them after reboot while GPS is acquiring.
- **GPS**, **Computer** and **Fixed** take only that one.
- Computer is offered on firmware with APRS, which reads the computer's GPS over USB ([APRS](13-aprs.md#position)).
- The settings are saved and are back after the radio restarts.

### Connections (key 7)

| Setting | Values | Default | What it does | Status |
|---|---|---|---|---|
| Hotspot allowed | On, Off | On | Lets a hotspot host on USB put the radio in hotspot mode ([Hotspot](14-hotspot.md)) | Works |
| Answer radio checks | On, Off | On | Answer radio checks from other radios ([Radio check](10-messages-and-signaling.md#radio-check)) | Works |
| Answer call alerts | On, Off | On | Acknowledge call alerts, so the caller knows the page arrived | Works |
| TFTP codeplug write | On, Off | On | Lets a computer write the codeplug over TFTP in USB network mode ([USB network](15-usb-network.md#programming-over-the-network)). Reading is always possible | Works |
| Message format | Automatic, ETSI, ETSI short, TMS (where built) | Automatic | The encoding of new DMR text messages ([Messages](10-messages-and-signaling.md#message-formats)) | Works |
| Accept zone shares | On, Off | On | On shows a zone or channel another radio sends you, to import or reject ([Sharing a zone](07-channels-zones-vfo.md#sharing-a-zone)). Off ignores them | Works |
| USB network at start | On, Off | Off | The radio starts as a USB network adapter instead of a serial port ([USB network](15-usb-network.md#starting-in-network-mode)) | Works |
| PC answers data | On, Off | Off | Control station mode: while the computer is connected in USB network mode, it answers the data sent to your radio instead of the radio ([USB network](15-usb-network.md#control-station-for-dispatch-software)) | Works |
| USB address | By DMR ID, 192.168.10.x | By DMR ID | The addresses of the USB network link: from your DMR ID, or the fixed pair 192.168.10.1 (radio) and 192.168.10.2 (computer) | Works |
| Bluetooth | On, Off | On | Uses the Bluetooth module, on radios with one ([Radios](23-radios.md)). Off makes the radio ignore a paired PTT button or hand mic; the module stays powered. Dimmed until a module answers | Works |
| Data services | ARS server, IP gateway: a DMR ID or Off | Off | Opens a screen with the ARS presence server ([ARS](10-messages-and-signaling.md#registration-ars-and-location-lrrp)) and the gateway radio for other networks ([USB network](15-usb-network.md#other-networks-through-a-gateway-radio)). Type an ID and press **OK**; 0 is Off. Both are saved in the codeplug | Works |

### Power saving (key 5)

| Setting | Values | Default | What it does | Status |
|---|---|---|---|---|
| Battery saver | On, Off | Off | On an idle FM channel the receiver sleeps between short listening windows ([Battery and power](16-battery-and-power.md)) | Works |
| Auto power off | Off, 30 min, 1 h, 2 h | Off | Switch off after this time without use ([Battery and power](16-battery-and-power.md#auto-power-off)) | Works |
| Low battery warning | 5 to 30 %, steps of 5 | 15 % | Warn when the battery falls to this level ([Battery and power](16-battery-and-power.md)) | Works |

### Keys (key 4)

**Talkaround** and **Repeater reverse** can each be assigned to a side or Home key's press or
long press. See [Talkaround and Repeater Reverse](07-channels-zones-vfo.md#talkaround-and-repeater-reverse).

**Tone burst** opens FM repeaters that need a 1750 Hz access tone. Assign it to a side key's press slot: tap for
1 second, or hold for longer. It uses the whole key, so its long-press assignment does not run. During PTT the tone
replaces the microphone temporarily; releasing PTT stops it. The usual transmit restrictions apply. It gives an
error beep on DMR channels or hardware without transmit tones. Availability is in the
[feature matrix](../feature-matrix.md).
PTT when locked also controls the Tone burst key; power-off ends the burst immediately without a roger beep.
During VOX, the burst runs to completion before the full VOX quiet tail begins.
Pressing and releasing the key during a debug-link burst leaves that burst running until its own limit or stop.
For a repeater that always needs the tone, turn on **Tone burst** in the channel's settings instead
([Editing a channel](07-channels-zones-vfo.md#editing-a-channel)): every PTT on that channel then starts with 1 s of
1750 Hz, no key needed.

<img src="../ux/screens/160x120i5/settings_keys_hold.png" width="200" alt="Settings, Keys, with Hold Up/Down">

| Setting | Values | Default | What it does | Status |
|---|---|---|---|---|
| Long press time | 400 to 1200 ms, steps of 100 | 600 ms | How long you hold a key for a long press | Works |
| Key repeat | 60 to 300 ms, steps of 20 | 120 ms | The repeat rate of **Up** and **Down** while held | Works |
| Up/Down on Home | Channel, Zone, Talk target | Channel | What **Up** and **Down** change on Home. Talk target steps through the channel's contact and its listen list on DMR channels. On FM channels they change the channel | Works |
| Hold Up/Down | Scan, Fast step, Nothing | Scan | What holding **Up** or **Down** does on Home. Scan: a tap steps once, a hold starts a [scan](12-scan.md) of the zone (in the VFO, the band), and a hold while scanning stops it. Fast step: the step repeats while you hold the key. Nothing: a hold does nothing. The channel knob, the menus and dual watch are not affected. A programmable arrow key with its own function keeps that function | Works |
| One row per key, named as on the radio (SK1, SK2, ...) | Default, Nothing, Monitor, Monitor (hold), Talk target, Power level, Next zone, Prev zone, Scan, Scan skip, Monitor toggle, Back, Key lock, Home zone, Tone burst, Copy to VFO, VFO/Channel, Call back, TG name / number, Next talkgroup, Prev talkgroup, Knob: zones, Selector toggle, Rooms, Satellite, Quick menu, OK, Talkaround, Repeater reverse, Talkaround/Rev, Say again, Say status, DG-ID up, DG-ID down, LCD reset | Default | What a press of the key does. Default is what the [key roles](23-radios.md#key-roles) say. Monitor opens the squelch while you hold the key on FM, and turns digital monitor on or off on DMR, NXDN and P25. Monitor (hold) opens the squelch while you hold the key on FM, and on DMR, NXDN, P25 and M17 keeps digital monitor on only while you hold the key ([DMR](09-dmr.md#digital-monitor)); a call that started meanwhile plays to its end. If digital monitor was already on, the key does nothing. It can't go on a hold or on a home key. Scan skip skips the channel that stopped the scan until the scan stops, as **Skip channel for now** does ([scanning](12-scan.md#while-scanning)); it does nothing when no scan is running. Monitor toggle does what **\***, **6** does: on FM it latches the squelch open or closes it again, on DMR, NXDN and P25 it turns digital monitor on or off ([FM](08-fm.md#monitor), [DMR](09-dmr.md#digital-monitor)); unlike Monitor, it needs no held key. Back follows the normal Back navigation, including any unsaved-edit confirmation. Holding a key assigned Back follows normal Home navigation. Key lock locks and unlocks the keys. Call back talks to the last call heard; pressed again, it goes back to the channel's talk target ([DMR](09-dmr.md#call-back)). Next talkgroup and Prev talkgroup step the talk target through the channel's talkgroups ([DMR](09-dmr.md#stepping-through-talkgroups)). Home zone goes to the codeplug's first zone: put your home zone first in the CPS. Copy to VFO copies the channel to the VFO and opens it ([the VFO](07-channels-zones-vfo.md#copy-a-channel-to-the-vfo)); in the VFO it says "Already in VFO". VFO/Channel goes between the channel and the VFO, as a **VFO/MR** key does ([the VFO](07-channels-zones-vfo.md#the-vfo)). TG name / number switches Home's talk line between the talkgroup's name first and its number first (Settings > Display > Talkgroup name first). Say again speaks the last voice prompt again, or stops one that plays; Say status speaks the channel, the mode and the battery (builds with voice prompts). The list offers both on radios with a VFO. Quick menu opens quick settings, as **\*** does. OK is the **OK** key: it opens the menu on Home and selects in a list. DG-ID up and DG-ID down change the DG-ID of a YSF channel by one, from 99 to 00 and from 00 to 99, as quick settings tile **8** does ([YSF in the VFO](07-channels-zones-vfo.md#ysf-in-the-vfo)); on other channels they only show "DG-ID needs a YSF channel" (builds with YSF) | Works |
| The key's name and "hold" (SK1 hold, ...) | Default, Nothing, Talk target, Power level, Next zone, Prev zone, Scan, Scan skip, Monitor toggle, Back, Emergency, Key lock, Home zone, Copy to VFO, VFO/Channel, Call back, TG name / number, Next talkgroup, Prev talkgroup, Knob: zones, Selector toggle, Rooms, Satellite, OK, Talkaround, Repeater reverse, Talkaround/Rev, Say again, Say status, DG-ID up, DG-ID down, LCD reset | Default | What holding the key does. Emergency needs a 1.5 s hold. With Monitor as the press, the hold works on DMR channels; on FM holding the key keeps the squelch open (for an open squelch that stays, use **\***, **6**) | Works |
| Number keys | Search, Shortcuts | Search | What the number keys and **#** do on Home. Search: a digit starts Find. Shortcuts: each key does its own job ([The number keys as shortcuts](05-keys-and-navigation.md#the-number-keys-as-shortcuts)) | Not yet checked on a radio |
| Key 1 to Key 9 | Scan, Power, Talkgroup, Zones, Channels, Contacts, Dual watch, Monitor, Satellite, Nothing | In that order | What each number key does. Shown only while Number keys is Shortcuts. Kept in the codeplug | Not yet checked on a radio |
| Key 1 hold to Key 9 hold | As Key 1 to Key 9 | Nothing | What each number key does when held. Shown only while Number keys is Shortcuts | Not yet checked on a radio |
| Knob | Channel, Volume, Zone, Talkgroup | Channel | What the knob changes on Home. Shown on a radio with a channel knob, or with a key that does Selector toggle (set here, or its [default](23-radios.md#key-roles)). Volume only on a radio without a volume knob: the Volume key (on some radios, holding it) then lends the knob to the channels for 3 s. Zone shows ZONE in the status line. Talkgroup steps the DMR talk target ([DMR](09-dmr.md#stepping-through-talkgroups)) and shows TG | Works |
| Knob sticky | Off, On | Off | Shown only with a key that does Selector toggle. Off: Back on Home and power-on go back to the Knob job. On: the job the key picked stays, also over a power-off | Works |

The list has a row pair for each key the menus don't need; [the radio's list](23-radios.md#key-roles) says which. On a
radio whose arrows, or whose **\*** and **#** keys, are printed P1 and P2, they have rows too: what you set works on
Home, and in the menus they stay arrows, or **\*** and **#**. They can't take Monitor or Tone burst, which need the key
held, or Emergency, which needs a 1.5 s hold. Left at Default they show what they do on Home (Prev zone, Next zone;
Quick and, held, Key lock; Context and, held, Talk target). When the **\*** key's press does something else on Home,
holding OK on Home opens quick settings. When the **#** key's press does something else on Home and its hold is left at
Default, holding the key on Home opens the actions **#** opens there, and its hold row shows Context. With both its
press and its hold set, Home has no **#** key: call back, the talk target, scan skip and Rooms are functions a key can
have. The key settings are also in the codeplug, so a codeplug
written to the radio can set them, and a change here is written to the codeplug.

**Selector toggle** changes the knob's job on Home: each press goes to the next one (Channel, Volume, Zone, Talkgroup; Volume only
where the Knob row offers it) and shows "Knob: Channels", "Knob: Volume", "Knob: Zones" or "Knob: Talkgroups". With
**Up/Down on Home** set to **Channel**, **Up** and **Down** change channels on a radio with a knob. On a radio without
a knob, the arrows do the selector's job, one step per press. **Zone** and **Talk target** keep their own arrow jobs.
Holding the arrows still does what **Hold Up/Down** says: with **Scan**, a hold starts or stops a scan whatever the
knob's job. A key left at Default whose default is Selector toggle ([key roles](23-radios.md#key-roles)) counts as set to it. **Knob: zones** goes straight to Zone.

**Satellite** opens Tools > Satellite, the pass list, from any screen; **Back** goes back to where you were. While
a satellite is tracked, the key goes back to its tracking screen. On a satellite screen, the key goes to Home, which
stops tracking as **Back** does there ([Satellite](18-satellite.md#track-a-satellite)). Offered in builds with satellite
tracking.

On a radio that offers **LCD reset**, assign it under **Settings > Keys** to any programmable key or hold. It resets the display controller and redraws the screen without restarting the radio or stopping a scan. No key is assigned to it by default.
A saved **LCD redraw** assignment from v0.15.4 now uses that key's default action. A saved **LCD reset** assignment from that version still resets the display.

### Key lock (key 9, 1)

When the keys lock by themselves and what still works while they are locked ([Key lock](05-keys-and-navigation.md#key-lock)).

| Setting | Values | Default | What it does | Status |
|---|---|---|---|---|
| Auto lock | Off, 30 s, 1 min, 5 min | Off | Locks the keys after this time without a key press | Works |
| PTT when locked | On, Off | On | Whether **PTT** works while the keys are locked. Off: **PTT** does nothing until you unlock | Works |
| Knob when locked | On, Off | On | On radios whose volume follows a knob the firmware reads only (the row is not shown on the others; see the [feature matrix](../feature-matrix.md)). Whether the volume knob works while the keys are locked. Off: turning it does nothing and shows the unlock hint, and when you unlock, the volume goes straight to where the knob is | Works |

### My radio (key 8)

| Setting | What it does |
|---|---|
| DMR ID | Your DMR ID, as stored in the codeplug. Type a new ID with the digit keys (up to 16776415; the IDs above it are reserved for the network) and press **OK**: the radio writes it into the codeplug and uses it at once, and the Codeplug Editor or qdmr shows it on the next read. **Back** takes back the last digit, and with none left leaves the ID unchanged |
| NXDN ID | In builds with NXDN: the unit ID NXDN sends on every channel without its own. Until you set one it shows "Same as DMR ID", or **1** when the DMR ID is above 65519 (or not set): NXDN then sends unit 1. Type an ID up to 65519 and press **OK**. Type **0** and **OK** to go back to the DMR ID. The Codeplug Editor shows it as the NXDN unit ID |
| P25 ID | In builds with P25: the unit ID P25 sends on every channel without its own. Until you set one it shows "Same as DMR ID" ("Not set" without a DMR ID). Type an ID up to 16777214 and press **OK**; **0** and **OK** goes back to the DMR ID. The Codeplug Editor shows it as the P25 unit ID |
| YSF callsign | On a radio that runs YSF: what YSF sends (the codeplug's, else the first word of the radio name). **OK** types a new one, up to 10 letters, digits, - and /. Saved blank goes back to the radio name's |
| M17 callsign | In builds with M17: what M17 sends (the codeplug's, else the YSF callsign, else the first word of the radio name). **OK** types a new one, up to 9 letters, digits, - and /. Saved blank goes back to the others |
| D-STAR callsign | In builds with D-STAR: your callsign for D-STAR (the codeplug's, else the YSF callsign when it has 8 characters or fewer). **OK** types a new one, up to 8 letters, digits and /. The radio receives D-STAR only, so it isn't sent yet. Dimmed on a radio that can't receive D-STAR |
| D-STAR suffix | Up to 4 letters, digits and spaces after your callsign. **OK** types it. "None" when blank |
| D-PRS position | On, Off (default Off). On: the call screen shows a D-STAR caller's grid square from the position the caller sends. In builds with APRS and GPS position |
| YSF RID | On a radio that runs YSF: the radio ID, made from the radio's chip, the same on every start and never editable. **About** shows it too ([Your radio ID](07-channels-zones-vfo.md#your-radio-id)) |
| Radio name, Boot 1, Boot 2 | The radio name and the two boot screen lines from the codeplug. **OK** opens text entry ([Text entry](07-channels-zones-vfo.md#text-entry)); **OK** there saves it, up to 16 characters |
| Mic level | Read only. With **Mic input auto** On: the step it learned and your speech level in the last transmission, for example `Auto +2, -27 dBFS` (small screens show `Auto +2`). With it Off: `Fixed` and the Mic input step. In builds with `CONFIG_MIC_AUTO` |
| Reset mic level | Forgets the learned level. The radio asks first, with **No, keep it** selected; **Yes, reset** sets the step to 0 and Auto learns again from your next transmission. Dimmed on radios without Mic input |
| About | The firmware version, its date and the radio model: the same page as **Settings > Advanced > About** (below) |

### Advanced (last row)

| Item | What it does |
|---|---|
| About | One line each: Firmware ("RadioFoundry"), Release (the release name, such as v26.11; not shown for a build between releases), Build (the commit it was built from), Date (the commit's date, or the build's for a build with local changes) and Radio (the radio model). Then the support info a bug report needs ([Support info](../spec/support-info.md)): Source (where the firmware was built: CI build for RadioFoundry's own builds, Build service, Pull request, a local build or a fork), Image (the start of the firmware's fingerprint, which shows whether it is one of our release images; it reads "checking" for a second or two after the page opens), and the radio's chips: MCU, Flash, Display, DMR chip, RF chip, Hardware and any hardware options. A photo of these lines, or the web site's **Download support info** on the Support page, goes with a bug report. Then RadioFoundry's license (MIT), its maintainers, where its contributors are listed, and the license of each other part: the third-party libraries and the AMBE+2 codec. The codec shows as "stock": it comes from your radio's own firmware and isn't part of RadioFoundry. The page is text in small print, with nothing cut short and no status bar. The status bar comes back during a call. **Up**, **Down** or the knob scroll a page longer than the screen |
| Codeplug | Where the channels come from (built-in or from the CPS), the number of zones and channels |
| Diagnostics | The diagnostics page (also **OK**, **6**, **9**, **4**) |
| Backlight tests | Only in builds with `CONFIG_BACKLIGHT_TEST` ([Build configuration](../build-config.md)): a bench tool for measuring the backlight, in English only. **OK** steps through the pages the radio supports. **Raw duty** (the radio's own duty setting, 0 to its maximum): the knob steps 1, **Up** / **Down** 50 (1 on a radio whose channel knob has end stops), digits type a value (it applies when it has as many digits as the maximum; **#** applies a shorter one, **Back** deletes a digit), **\*** changes the PWM rate, holding **OK** switches to full and back; it shows the duty and the rate, and under them the setting over the radio's maximum (`937/1800`) with the on and off time each period. **Brightness**: 0 to 100 % in steps of 10, kept as the Brightness setting (10 % for 0). **PWM rate**: the rates the radio has, at that brightness; the standard rate again on leaving. How to use them: [Backlight curve](../testing/backlight-curve.md) |
| Factory reset | Restores the default preferences and keeps the AES counter and recovery state ([below](#factory-reset)) |
| Crash log | What the last crash left, and sending it to the developers ([below](#crash-log)) |
| RX past bands | Only on radios with a range for it: receive above the radio's rated bands, FM only. Off by default. Sensitivity isn't rated there, and the radio never transmits there |
| P25 calibration | A local microphone and IMBE test in builds with `CONFIG_P25_PARROT`. It recommends a P25 input AGC target for -25 dBFS decoded speech. Press **OK** on **Record speech** and speak normally. The radio compares input targets using the same recording. **Back** exits and restores the channel. Transmission, including Emergency, is suspended while this screen is open |
| Freq trim UHF, Freq trim VHF | Move the radio's receive and transmit frequency together, for a radio that is off frequency: Freq trim VHF below 300 MHz, Freq trim UHF above. Measure the error on each band you use (a frequency counter, a service monitor, or a hotspot's BER test) and enter it with the sign reversed. The page shows what the trim comes to in Hz at 440 MHz (UHF) or 144 MHz (VHF): a radio 2 kHz high at 440 MHz takes about -4.5 ppm (-1980 Hz) on UHF. After an update from a release with one Freq trim, both start at its value. The page shows the trim in large type over a slider from -10 to +10, with "+ to increase frequency" under it where the display has room. Up and Down (or the knob) step 0.01 ppm, holding them steps 0.1 ppm, # flips the sign, digits type it in hundredths (# 4 5 0 OK is -4.50 ppm). The Hz shown is where the radio can put the carrier: most radios move it in steps of several Hz, so a 0.01 ppm step can show no change ([each radio's step](23-radios.md)). Takes effect once you stop changing it. Only on radios that have it ([which radios](../feature-matrix.md)). Range -10.00 to +10.00 ppm in 0.01 ppm steps, default 0 |
| Hardware | Only on radios that need it: facts about the radio the firmware can't detect, such as a board revision (one the radio detects isn't listed). **OK** steps through the choices, holding **OK** stores the one shown. "Not set" shows in the warning color until one is stored, and the radio won't transmit until then. A choice other than the one the radio runs applies from the next start-up |
| AES recovery | Appears in AES builds when the radio cannot verify a legacy transmit counter. Follow [AES recovery](09-dmr.md#aes-recovery) before resuming AES transmission |

<img src="../ux/screens/160x120i5/about.png" width="200" alt="Settings > Advanced > About">

<img src="../ux/screens/160x120i5/settings_advanced.png" width="200" alt="Settings, Advanced">

#### NXDN radio default

**Settings > Talk & listen > NXDN.** What the VFO and a channel in NXDN for now use. A saved NXDN channel keeps its
own. The radio keeps these when switched off; a change applies at once.

| Setting | Values | Default | What it does |
|---|---|---|---|
| Rate | 4800 bit/s, 9600 bit/s | 4800 bit/s | Also quick settings tile 3 in NXDN |
| RX RAN | Any, 1 to 63 | Any | The radio access number heard. Any receives every RAN |
| TX RAN | 0 to 63 | 1 | The RAN sent |
| Talkgroup | 1 to 65519, All | 1 | The group **PTT** calls. **Up** past 65519 is All. Talk to a group (hold **OK**) sets it too |

A new NXDN channel made on the radio starts with this rate and these RANs.

#### P25 radio default

**Settings > Talk & listen > P25.** What the VFO and a channel in P25 for now use. A saved P25 channel keeps its own.
The radio keeps these when switched off; a change applies at once.

| Setting | Values | Default | What it does |
|---|---|---|---|
| NAC | 000 to FFF | 293 | The NAC sent and heard (F7E hears every NAC, shown as "any"). **Up** and **Down** step the digit in brackets through 0 to F; digits type it and move on. Also quick settings tile 3 in P25 |
| Talkgroup | 1 to 65534, All | 1 | The group **PTT** calls. **Up** past 65534 is All. Talk to a group (hold **OK**) sets it too |

<img src="../ux/screens/160x120i5/settings_p25.png" width="200" alt="Settings, P25"> <img src="../ux/screens/160x120i5/settings_p25_nac.png" width="200" alt="Editing the NAC">

#### MDC-1200 radio-wide ID

**Settings > Talk & listen > MDC-1200.** The MDC-1200 ID that the FM VFO and FM channels without their own ID send.
A channel with its own MDC-1200 ID (the channel's **ID type**, [FM](08-fm.md#mdc-1200-ptt-id)) uses its own ID and
timing. The radio keeps these when switched off; a change applies at once.

| Setting | Values | Default | What it does |
|---|---|---|---|
| Send ID | Off, At start, At end, Start and end | Off | When the ID is sent: when you press **PTT**, when you let go, or both |
| Own ID | None, 0001 to FFFF | None | The ID, four hex digits. **Up** and **Down** step the digit in brackets through 0 to F; digits type it and move on. 0000 is None: nothing is sent |
| MDC roger | On, Off | Off | When you let go of **PTT** on FM, the radio sends the ID in place of the roger beep, the classic two-way radio chirp: the channel's own ID, else this one, even when Send ID doesn't say At end. With no ID, the roger beep plays as before |

#### Setting a TX level

You need two radios. Do this once on a DMR channel and once on a YSF channel. Turn **Digital AGC TX** Off on the
transmitting radio and **Digital AGC RX** Off on the receiving one first.

1. On the receiving radio, turn on **Settings > Display > RX audio levels** and that mode's **RX AGC**
   ([Digital receive audio levels](#digital-receive-audio-levels)). The row reads `AGC in > out dBFS`.
2. Transmit from the other radio, speaking normally at your usual distance, for a few seconds.
3. Read **in** on the receiving radio: the level it decoded. **out** is after its own AGC, so ignore it.
4. Step the transmitting radio's **DMR TX level** or **YSF TX level** (or **P25** or **NXDN**) and repeat until **in** reads the level you
   want.
5. Swap the radios and set the other one the same way.

#### P25 calibration

<img src="../ux/screens/160x120i5/p25_parrot_report.png" width="320" alt="P25 calibration showing the suggested AGC target">

Hold the radio at your usual speaking distance in a quiet room. Press **OK** on **Record speech** and speak
normally for the two-second capture. Press **OK** on **Stop recording** to finish early. The radio removes
microphone DC bias and tests several AGC targets with that recording. **Measuring** shows the number of completed passes. A full run can take about 80 seconds. The
radio reports a target only after a separate encode and decode pass verifies decoded active speech within 1 dB
of -25 dBFS. It then plays that pass through its speaker. The recommendation is for review and does not save or
change any settings.

Scroll down to read **AGC / Enc / Dec dBFS** and **AGC / Gain / Limited**. Each row starts with the AGC input target.
The first table shows the active encoder and decoded speech levels. The second shows final PCM gain and the
number of blocks the peak limiter adjusted. An asterisk marks the verification pass. Decoded measurements are
taken before speaker volume. **Mic rail samples** counts samples at the digital limits in the measured recording.
**Startup rails** counts samples at those limits during the brief interval before the capture.

If the radio reports too little speech, microphone clipping, too much limiting, or no verified target, it leaves
the recommendation blank. Press **OK** on **Record speech** to try again. For comparisons, repeat the same phrase
at the same distance and volume.

## Signaling tones

**Settings > Signaling tones** has three events, each with its own tone: the **start** of your transmission, its **end**,
and the **idle** moment when a reception ends and the channel is free again. The digital modes (DMR, P25, NXDN, YSF and
M17) share one setting, and FM has its own. For each you pick where the tone sounds, and you build the tone yourself,
step by step.

**Where it sounds** (Digital start tone, Digital end tone, Digital idle tone, FM start tone, FM end tone, FM idle tone):

| Output | The tone sounds |
|---|---|
| Default | As before: the talk permit and the call end tone, with their switches in Settings > Sound, and the FM roger beep, which has no menu row yet (a developer turns it on over the debug link, and it is off otherwise). The default is not a fifth place: it means "leave this event as it was before this setting existed" |
| Off | Never, the radio's own tone for that event included |
| Speaker | On your speaker only |
| On air | FM only: in your transmission, as a tone on the carrier, so the other stations hear it |
| Speaker + air | FM only: both |

The digital tones sound on your speaker only, never on air: the Digital rows offer Default, Off and Speaker. A
codeplug that says On air for a digital tone (from older firmware or another tool) plays it on your speaker. The idle
tone has no On air choice: nothing is sent at that moment. An FM start tone on air plays right after the radio keys, before your voice goes out; let go of PTT and it stops.

**The tone itself** is a chain of up to ten steps per event, like the Frequency and Period rows of a CPS alert tone
page. The rows **Start steps**, **End steps** and **Idle steps** show how many steps each chain has
("Standard" when it has none) and open its ten steps. A chain with no step shows the standard sound's steps, so you
can change one note of it: the first step you save keeps the others.

| Step | Shown as | Values |
|---|---|---|
| Frequency | `1570 Hz` | 0 to 3400, in steps of 10. 0 is a pause |
| Length | `40 ms` | 0 to 900, in steps of 10. 0 ends the chain: later steps are ignored |

To set a step, press **OK** on it, type the frequency with the keypad (`1 5 7 0`) or step it with Up and Down, press
**OK**, then do the same for the length and press **OK** again. **Back** leaves the step as it was. A number off the
steps or out of the range is refused and the message says what fits. A step that was off starts at 40 ms. The whole
chain is cut at 900 ms; the line above the steps shows the length so far. With no step the event plays its **standard
sound** (the talk permit at the start, the call end tone at the end and when idle). The FM end tone is how you get a roger beep from the menu: set it to On air (or Speaker + air); to match the roger beep exactly, set End steps to 1200 Hz 100 ms and 900 Hz 100 ms. The standard start sound is a
classic chirp: a 40 ms pause, then 1570, 1050, 1570 and 1320 Hz at 40 ms each. The standard end sound is 640 Hz for
100 ms, then 950 Hz for 50 ms. A five tone or ZVEI-style selective call of up to ten tones fits the same way: one step per tone, for example 70 ms each.

- The tones are also saved in the codeplug, so the Codeplug Editor shows them under **Radio > Signaling tones**, and a
  codeplug written to the radio sets them. In the editor each event is **Not set** (the radio keeps its own setting) or
  **Set**, with the two outputs and the ten steps. **Not set** has a Play button for the radio's own sound, and
  **Customize** starts from it. A change from the radio's menu is written to the codeplug as well.
- A channel with **Talk permit beeps** off has none of these tones.
- An FM end tone on air counts in the transmit time-out.
- On a radio that cannot beep while it transmits, the digital start tone plays just before the radio keys.
  The FM start tone on the speaker comes from the radio's own tone sidetone where it has one: you hear the tone that
  goes on air, as it goes. Without that, such a radio has no FM start tone on the speaker.
- Output Default always plays the radio's own tone, whatever the chain says: pick Speaker (or, in FM, On air or both)
  to use it.

## Factory reset

**Settings > Advanced > Factory reset** asks "Reset all settings to factory defaults? Channels stay. This can't be
undone." The focus starts on "No, keep settings". Focus "Yes, reset" and press **OK**.

<img src="../ux/screens/160x120i5/factory_reset.png" width="200" alt="Factory reset confirmation">

The reset restores the default brightness, radio settings, basic privacy key, channel position, and other
preferences. It erases RadioFoundry's own data area and restarts the radio. The codeplug, calibration, AES counter,
and AES recovery state are retained.

## Crash log

When the firmware crashes, the radio keeps a short record of where and why, and restarts. A radio that stops
responding for about 3 seconds counts as a crash too: the record says "Hang". **Settings > Advanced >
Crash log** shows the record: what happened, how many crashes in a row, how long the radio ran and the firmware
build. Without a record it says "No crash recorded." Switching the radio off may lose the record: look before you
turn it off.

After a crash, the radio starts in the VFO in FM if it was on P25, NXDN, YSF or M17, so a mode that crashes it can't
do so again at every power-up. Your channel and the VFO's mode stay saved: select the channel or the mode to go back.
The next start, once you've seen the crash, is normal.

<img src="../ux/screens/160x120i5/crash_log.png" width="200" alt="Settings > Advanced > Crash log">

| Item | What it does |
|---|---|
| Send report | Sends the record over DMR to the Send to contact, on the current channel. Takes a few seconds on the air; "Crash report sent" or "Crash report not sent" follows |
| Send to | The contact the report goes to, private or group: pick it from your contacts (type to find) |
| After a crash | Off: nothing happens at the restart. Ask: the radio asks whether to send the report. Auto: it sends the report without asking. Off is the default |
| Clear | Forgets the record |

<img src="../ux/screens/160x120i5/crash_send_to.png" width="200" alt="Crash log, Send to">

With **After a crash** at Ask, the radio asks once after the restart:

<img src="../ux/screens/160x120i5/crash_prompt.png" width="200" alt="The question after a crash">

Ask and Auto need a Send to contact and a DMR channel the radio may transmit on. The report is at most about 150 bytes and
holds no audio, messages or location: only the crash record and the firmware build. Nothing on the air confirms
that it arrived.

## Settings without a menu

A few settings exist in the radio but not yet on the menu:

- busy channel lockout and the roger beep;
- the scan's resume mode and timing;
- VOX sensitivity;
- the emergency settings;
- the IP data settings (header compression, confirmed data) and the SNMP communities;
- the roaming threshold, hysteresis and periodic search;
- the SFR idle beacon.

Developers change them over the debug link (`tools/rfoundry_debug.py radio set ...`, `data settings ...`,
`data ip-settings ...`, `snmp ...`). The radio keeps them. The roaming survey and beacon settings are in **Tools >
Roaming** ([DMR](09-dmr.md#roaming)).

A build without the Settings menu (`CONFIG_UI_SETTINGS=n`) shows "Set them with qdmr" instead, and keeps the stored
values.

## Digital receive audio levels

**P25 RX smooth (exp.)** under **Settings > Talk & listen** changes how the radio plays received P25 speech.
It may make a hollow voice sound more natural. The [default depends on the radio](23-radios.md). A change applies
to the next P25 call.
To compare the two settings, listen to the same caller at the same volume.

**Settings > Talk & listen** has **Digital AGC RX**, On by default: every digital mode uses the radio's own receive
target ([which targets](../feature-matrix.md)), and the rows below it are dimmed and show it. Turn it Off to set
separate **DMR RX AGC**, **P25 RX AGC**, **NXDN RX AGC**, **YSF RX AGC** and **M17 RX AGC** targets for the modes included in the
build (Off by default). Try **-25 dBFS** to bring quiet and loud callers toward the same average level. Volume still controls the speaker. FM is unchanged.

The controller adjusts quickly over the first 300 ms of active audio, then tracks a speech-energy average over
about 1.5 seconds. Gain increases gently, about 1 dB per second, but decreases quickly when a voice is too loud.
It holds during pauses so individual syllables retain their natural level differences. It remembers ten recent caller IDs
until power-off. A caller without history starts from the last level heard in that mode. Gain and peak limits
can keep the audio below the target. A separate startup loudness guard limits each audio block to the target while
the controller acquires the voice. Afterward it allows about 6 dB of headroom for normal speech. The guard also
limits garbled or lost-frame audio; it cannot repair the sound.

Enable **Settings > Display > RX audio levels** to see a compact row such as `AGC -37 > -25 dBFS`
while receiving: input on the left, output on the right. These are averaged audio levels before volume,
not RF signal strength. Pauses show dashes after one second. `AGC Off` means the AGC really is off: Digital AGC RX
is off and that mode's RX AGC is Off. Use **Settings > Talk & listen > Mic test** to check the microphone level and
clipping without transmitting. To set levels between two radios, step the TX level on one until the other's `AGC`
input figure reads what you want. The caller's ID tops the screen, or the callsign on YSF and M17. Small screens give this
row space by hiding optional alias or location details. P25/NXDN large-text and all dual-watch layouts retain their
usual information. See [receive AGC](../spec/rx-agc.md) for the measurement and limits.

## RSSI correction

When included in the build, **Advanced > RSSI correction** adjusts the receive signal display. VHF and UHF each
have a separate setting from **−20 to +20 dB**, in **1 dB steps**, initially **0 dB**. Positive raises the reading;
negative lowers it. **Reset to default** returns both to zero. Values are saved across power cycles.

Use a known RF input level to choose a correction. If a known −93 dBm input reads −99 dBm, set +6 dB for that band.
Both numeric dBm and meter segments use the correction. It does not change squelch, scanning, receiver gain or
factory calibration. A constant correction cannot fix an error that changes with signal strength. Audio dBFS
measurements cannot calibrate this RF meter.
