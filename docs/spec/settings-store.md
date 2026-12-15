<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 David Behnke -->

# Settings store and safe flash writes

How the radio keeps its own state across power cycles (`core/settings`) and how the codeplug's flash sectors are
rewritten without a power cut corrupting them (`core/storage`). Both live in the board's SPI NOR. Both are generic:
the board gives the addresses in its `hal_flash_map_t` (`board.flash->map`) and core code never names a radio.

| Section | Topic |
|---|---|
| 1, 2, 3 | Areas, settings records, fields and the append-only rule |
| 4, 5 | The sector journal, the foreign region guard |
| 6 | Testing |

## 1. Areas

The board's flash map (`hal/hal_flash.h`) names these areas. A board without a map runs everything from RAM: the
settings start from the defaults at every boot and nothing can be written.

| Field | Use |
|---|---|
| `settings_addr` / `settings_size` | the settings ring (2), at least 2 sectors |
| `journal_addr` | the sector journal (4), 2 sectors |
| `openfw_eeprom` | the open-firmware 64 KB "EEPROM" image (`open-firmware-cps.md` 7) |
| `openfw_flash` | the open-firmware 1 MB "flash" image |
| `openfw_end` | the end of the area an open-firmware CPS may write |
| `calibration_addr` / `_size` | the calibration working copy (the CPS window, `cps-protocol.md` 2.4); 0 when the board has none |
| `native_addr` / `native_size` | reserved for the native codeplug (`codeplug-native.md` 4) |
| `staging_addr` / `staging_size` | a new codeplug image waits here, checked, before it replaces the stored one (the TFTP write, `tftp.md` 4); never written by the open-firmware CPS (above `openfw_end`); 0 when the board has none |

The settings ring and journal go where no open-firmware tool reads or writes, and the CPS shim refuses to write there.
Each board fixes the values in its `hal_flash_map_t`, and its hardware page lists the map. The usual order, low to
high, is the open-firmware EEPROM image, the settings ring (32 KB, 8 sectors), the journal (2 sectors), the
open-firmware flash image (up to `openfw_end`), the native codeplug (1 MB) and, on boards with room, a 256 KB staging
area. A board that keeps its calibration in the vendor layout lists no calibration window. A map assumes its chip's
size: when the probed chip is smaller than the map's highest area (`hal_flash_map_end`), the driver offers the board's
map for a smaller part if it has one and the chip holds it (`hal_flash_map_for`), else no map, and an address past the
chip fails rather than wrapping to a lower one. A map without a native area makes the factory reset skip that step. The boards are in
[feature-matrix.md](../feature-matrix.md).

The core works in 4 KB erase units (`STORAGE_SECTOR`). A board whose flash erases in other units gets no writes. A
NAND board puts `drivers/flash/nand_sectors` in between, which gives NOR behavior in 4 KB sectors
([nand-sectors.md](nand-sectors.md)).

## 2. Settings records

The settings area is a ring of sectors. Each sector holds 16 slots of 256 bytes, and each slot holds at most one
record (little endian):

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `0x5445534F` ("OSET") |
| 4 | 4 | sequence number, +1 per record (compared modulo 2^32) |
| 8 | 2 | bits 0-11: layout (`SETTINGS_LAYOUT`, now 1); bits 12-15: the page (2.1) |
| 10 | 2 | payload length n (at most 236) |
| 12 | n | payload: the page's bytes of `settings_t` as it is in RAM (fixed-width fields, no padding) |
| 12 + n | 4 | CRC-32 (IEEE 802.3) of bytes 0 to 11 + n |
| 252 | 4 | commit word: programmed to 0 last |

**Load** (`settings_init`, once at boot, after `storage_init`): every slot is read. A slot is free when all its
bytes are 0xFF. It is valid when the magic, the length and the CRC match and the commit word is 0. Anything else
(a torn write) is counted in `settings.skipped` and ignored. The valid page 0 record with the highest sequence
number is in force (2.1 has the other pages). When its layout is not `SETTINGS_LAYOUT`, or no page 0 record is
valid, the radio starts from the defaults (`settings.load=defaults`). A shorter or longer payload of the same layout
fills the fields both firmwares know, and the rest keep their defaults (`upgraded`).

**Save**: the records go to the next free slots after the newest record. When a sector is full, the next sector of
the ring is erased first. Each record is programmed, then its commit word, then the slot is read back. A cut before
page 0's commit word leaves the previous set in force. A slot that doesn't read back is skipped and the next one is
tried, up to 4 slots per record. No save erases a sector that holds a page of the set in force, or a page this save
already wrote: the walk passes over such a sector to the next one. When every sector is protected that way the save
fails, and the set in force stays. Erases go round the ring: 8 sectors (every board's ring today) hold 128 records,
so with two pages a sector is erased once every 64 saves.

### 2.1 Pages

`settings_t` is longer than one slot's payload, so it is stored as pages: page k holds bytes `236 * k` on.
`SETTINGS_PAGES` is the number its size needs (3 now, 572 bytes). The page field allows 16 (3776 bytes). Each page is
a record with its own length, so `settings_t` grows by appending fields, and a short page fills the fields it has.

| Rule | Why |
|---|---|
| A save writes pages in descending order, each with the next sequence number. It writes the 40-byte page 2 when there is a copied VFO or an exact-frequency power profile, and page 3 only for power profiles | Page 0's commit makes the set the one in force. A cut before it leaves the previous set |

The power calibration editor can replace one exact-frequency preset by slot index
([Debug link](debuglink.md#331-patune)). Comparison and replacement hold the storage lock through the commit.
The on-flash settings format stays the same.
| Load: the newest page 0, then for each other page k the newest page k older than that page 0 | A page newer than page 0 belongs to a save that was cut |
| `loaded` requires exact, full records for pages 0 and 1 and the matching page 2 when the stamp asks for it | An older one-page firmware can reuse page 1 from a prior set. A missing or invalid optional page leaves that page at its defaults |
| The next save numbers past the newest record of any page | Sequence numbers stay unique |
| No save erases a sector holding a page of the set in force (up to 32 sectors are tracked) | A page that an older firmware left behind stays readable until the next full save |

Firmware from before pages reads a page 1 record as an ordinary record of layout 0x1001, which it doesn't know, and
never sees it as newest: page 0 is always written last.

For page 2, page 1 must be part of the same save. Its stamp has bit 15 set and the low 15 bits of the committing page
0's sequence number. Page 2 must have the full profile payload and a sequence exactly two before page 0. Older
firmware writes zero in the stamp field. These checks reject an orphaned page 2 left by a cut or an older writer.
Page 3 additionally requires its own sequence at page 0 minus 3 and a marker in page 0's former DMR ID word, ignored by
older readers. That marker has bit 31 set and the low 31 bits of the page 0 sequence XORed with `0x50414C56`.
The copied VFO page stays byte-compatible with older releases. Firmware without power profiles uses its underlying
calibration and can save its settings without page 3.

**When**: `settings_begin()` returns the live copy under a short RAM-only lock (`storage_quick_lock`) and
`settings_end(now)` releases it. If anything changed, it notes the time. No flash operation happens inside, so the
radio task may change settings. The housekeeping task calls `settings_poll()` every 100 ms. It saves once the
changes have rested `SETTINGS_SAVE_DELAY_MS` (2 s), so turning the knob through 20 channels writes one record.
`settings_flush()` saves at once: at power-off, on the CPS's "save" (`C 6 0` and `C 6 2`), and before a debug link
restart or boot stub entry (a change still in its save delay would otherwise be lost).

**Reading**: `settings_read(&copy)` takes the whole record, a few hundred bytes. A caller deep in a task's stack (a menu's
value getter, the debug link) reads one field instead: `SETTINGS_FIELD(brightness)` is `settings_read_field(offset, size)`
with the field's own type, a 1, 2 or 4 byte value copied under the same lock. A rule or a mapping the record's readers
share (`settings_theme`, `settings_crash_contact`) has an `_of` form that takes the field values.

**Who writes what**:

- The radio core (`radio_sm.c` `persist()`): VFO or channel mode, the zone, the channel number and its position,
  the VFO's frequency and settings, the privacy key in use, and `squelch` when it was changed in the VFO (squelch is
  radio-wide, so a VFO change is the default; a saved channel writes it the same way).
- The radio core, for `radio_set_settings()`: the `rs_*` fields (TOT, busy channel lockout, scan, beeps, VOX,
  battery saving, backlight times; `radio-features.md` 1). `rs_stored` 0 means the radio core's defaults.
- The radio core's data tick, for the DMR data service (`dmr-data.md`; the ARS server and IP gateway follow the
  codeplug's settings area when it has their keys, [codeplug-settings.md](codeplug-settings.md) 5): the `ds_*` fields (ARS server, radio
  check reply, call alert ACK, LRRP reply, the formats). `ds_stored` 0 means the service's defaults.
- The UI and the debug link's radio op 27: `usb_mode`, `net_flags`, `net_link_ip` (`usb-network.md` 5.4); the host
  link reads them at start and on `hostlink_settings_changed()`.
- The UI: brightness, Bluetooth on or off (`sound_flags` bit 2, `SETTINGS_BT_OFF`).
- The CPS shim: the VFO when a CPS writes a changed VFO A record (`cps-protocol.md` 2.3).

At boot, `apply_prefs` and `restore_vfo` read the squelch, the master power, the VFO step, the radio
name override and the privacy key. The radio name override is the talker alias text; empty means the codeplug's
callsign. The own DMR ID is always the codeplug's.

## 3. Fields and the append-only rule

`settings_t` (`core/settings/settings.h`) is the payload. The rules that keep old records readable:

1. **Fields are only appended.** A new field goes at the end, before nothing. Its default comes from
   `settings_defaults()`, which a record written by an older firmware doesn't overwrite.
2. **No padding.** Members are fixed width and ordered so the compiler adds none. `sizeof` is a multiple of 4, which
   a static assert checks. Page 1 starts at byte 236 (a field there must not straddle the page boundary; a static
   assert checks the first page 1 field's offset).
3. **Reserved bytes stay 0** in records we write. A later firmware may give them a meaning only if 0 means "as
   before".
4. **`SETTINGS_LAYOUT` is bumped only when a field moves or changes meaning.** Old records are then ignored and the
   radio starts from the defaults. Avoid this: append a new field instead.
5. 8-bit "not set" is `SETTINGS_UNSET8` (0xFF), meaning the radio's or the codeplug's default applies.

| Group | Fields |
|---|---|
| position | `vfo`, `squelch`, `zone_index`, `channel`, `zone_pos` (used when the channel number is gone after a codeplug write) |
| VFO | `vfo_rx_hz` (0 = never set), `vfo_tx_hz`, `vfo_step_hz` (0 = auto: the width's step), `vfo_mode` (bits 0-3: FM, DMR or P25 (`radio_mode_t`); a record from before the DMR VFO holds FM, a build without the DMR VFO reads DMR as FM, and one without P25, or a board that can't run it, reads P25 as its default mode), `vfo_bw` (bits 0-3), `vfo_power`, `vfo_cc` (bits 0-3, the color code), `vfo_ts` (bits 0-1, the slot), tone types and values; the DMR VFO's talk target (a 24-bit ID and a private call flag) is packed into bytes that were reserved or hold a small number, so the record stays 236 bytes and an old record reads as no target (ID 0, talkgroup 9): ID bits 0-7 in `vfo_talk_lo` (the old `reserved1`'s second byte; `accent` has the first), bits 8-11 in `vfo_mode` bits 4-7, bits 12-15 in `vfo_bw` bits 4-7, bits 16-19 in `vfo_cc` bits 4-7, bits 20-23 in `vfo_ts` bits 2-5, private call in `vfo_ts` bit 7 (always through `settings_vfo_mode` / `_bw` / `_cc` / `_ts` / `_talk_id` / `_talk_private` and the setters in `settings.h`; appended for the DMR VFO); `net_flags` sits in the VFO block's spare byte (was `reserved0`; 0 = as before): bit 0 refuses TFTP codeplug writes (`tftp.md` 4, appended for mdnstftp), bit 1 control station passthrough, bit 2 the fixed link (`usb-network.md` 5.4, appended for dispatch) |
| preferences | `brightness`, `backlight_s`, `beeps` (0 or 1), `hotspot_allowed`, `master_power`, `usb_mode` (the USB personality at power-on: 0 serial, 1 network; `usb-network.md` 1), `accent` (in the old `reserved1`'s first byte: bits 0-2 the highlight color, 0 the theme's own, 1 red, 2 orange, 3 yellow, 4 teal, 5 light blue, 6 purple, 7 pink; bit 3 set: the status strip not filled; bits 4-5 the crash report mode; bits 6-7 the vocoder's mic options, bit 6 noise reduction off and bit 7 AGC on (`dmr-voice.md` 6), so a record from before them reads as noise reduction on and AGC off; 0 = the defaults, the theme's highlight and the strip filled with it; `ui.md` 8) |
| identity | `unused_dmr_id` (was an own DMR ID override; ignored: the own ID is the codeplug's, which Settings > My radio writes), `radio_name[16]` ("" = the codeplug's callsign) |
| privacy keys | `privacy_key[4]`, `privacy_type[4]`, `privacy_active` (appended for dmr-voice) |
| radio core settings | `rs_tot_s rs_tot_warn_s rs_bcl rs_flags` (roger beep, TX inhibit, scan priority, scan beep, key beep, no talk permit tone: 0 = on, as before) `rs_scan_resume rs_scan_hold_s rs_beep_level rs_scan_delay_ms rs_scan_dwell_ms rs_vox rs_vox_level rs_vox_tail_ms rs_rx_save rs_stored rs_rx_save_idle_s rs_battery_off_s rs_backlight_dim_s rs_backlight_off_s` (appended for radio-features) |
| DMR data settings | `ds_ars_server ds_flags` (radio check reply, call alert ACK, LRRP reply, SMS format ETSI short data, radio check ETSI form, UDP compression off, UDP compression all, SMS format ETSI IP text) `ds_stored` (appended for dmr-data; the ETSI bits for dmr-ext and dispatch, 0 = as before: a record with neither SMS format bit sends TMS, while the default without a record is ETSI IP text, `dmr-data.md` 8), `ds_ip_cnf` (in the old reserved4: confirmed IP tries in bits 0-3, 0 = the default 4; bits 4-5 0 rules, 1 off, 2 all; bit 6 set: the radio check reply bit is the user's choice, clear: a record from before the reply default became On, which answers) and `ds_ip_rule[2]` (appended at the end for sap3: 0 unused, a radio ID, or 0x80000000 \| a UDP port); the two compression bits 0 = auto ([dmr-data.md](dmr-data.md) 11, 12). Page 1: `ds_ip_gateway`, the IP gateway's off-net route (`ipGatewayId`: a gateway radio's DMR ID in bits 0-23, 0 = off-net packets dropped; a record without it reads 0, as before; [usb-network.md](usb-network.md) 3.1) |
| UI settings | `rs_reply_s` (the reply window in s, 0..30; `SETTINGS_UNSET8` = the codeplug's hang times; a radio core setting), `mic_gain` (0..10, default 5 = the board's levels; `radio_set_mic_gain`, radio-features.md 3.6), `auto_lock_s` (0 = off), `long_press_ms`, `repeat_ms` (0 = the input layer's defaults), `gps` (Settings > Location > GPS: `ui_svc_apply` hands it to `board_gps_enable` and `position_gps_enable`, at start-up and on each change, see position.md 2), `pos_format`, `pos_send_s` (stored for a GPS owner, act on nothing yet) (appended for glue) |
| DMR emergency | `em_dst em_mode em_flags` (target is a radio, ETSI alarm FID, no alert tone) `em_alarm_tries em_hot_mic_s em_stored` (appended for dmr-ext, `dmr-emergency.md` 5) |
| hotspot CW ID | `cw_wpm cw_tone_hz` (0 = 20 wpm / 800 Hz; appended for dmr-ext) |
| DMR roaming | `roam_rssi_dbm roam_hyst_db roam_probe roam_stored roam_check_s` (the radio core's roaming settings, taken when `roam_stored` is 1) and `roam_zones[10]` (bit z: zone z is a roaming zone, zones 0..79; written by the radio core on RREQ_ROAM) (appended for roaming, `dmr-roaming.md` 5.1) |
| more UI settings | `theme` (bits 0-1: 0 dark, 1 light, 2 high contrast, 3 night; firmware from before night reads 3 as dark), `ui_flags` (large text, hint row, message tone, talker alias shown, PTT when locked, hear all by default, 0x40 vibrate off, 0x80 `SETTINGS_UI_DUAL_TALK_BACK` dual watch talk back; default hint row, message tone, talker alias and PTT when locked on, and the vibrate-off and talk back bits clear, so vibrate is on and talk back is off), `updown_home` (0 channel, 1 zone, 2 talk target; bit 7 `SETTINGS_HOME_LABEL_FIRST`, Home's talk line with the talkgroup's name first, 0 in older records: the number first), `low_batt_pct` (5..30, default 15; 0 = the radio core's voltage levels only), `auto_off_min` (0 = never) and a reserved u16, now `aprsis_port` (appended for uifix; a record without them keeps these defaults) |
| roaming survey | `roam_beacon_s` (the repeaters' beacon interval, 0 = none, else 10..600, default 60), `roam_beacon_len_s` (1..10, default 4), `roam_survey` (0 off, 1 synced, 2 per site; default 1), `rpt_beacon` (bit 0: our repeater roles' idle beacon, default 0; bits 1-2: an SFR user's receive mode `sfr_rx`, 0 repeater only (default), 1 first copy, 2 dual-path RX, `sfr.md` 4; bits 3-5: the SFR repeater's CW ID interval `sfr_cwid`, 0 off (default), 1 5 min, 2 10 min, 3 15 min, 4 30 min, `sfr.md` 4; a record from before reads 0), `aprs_power` (APRS's RF power, `aprs.md` 11; 0 = the radio's current level, which a record from before it reads as), `aprs_cp_path` (what was last taken from the codeplug APRS record,
`aprs.md` 11: bits 0-2 the path into `aprs_path`, bits 3-7 the SSID into `aprs_ssid`, each + 1, 0 = none yet; through
`settings_aprs_cp_path` / `_ssid`, so a record from before the SSID reads none), `volume` (the speaker volume of a radio without a knob; in the old `reserved6`, so a record from before it reads as the default. 0 = the default step; bits 7 and 6 set = `0xC0 | (step + 1)` for step 0..32 (0 = mute); bit 7 alone = `0x80 | (step + 1)` of the 16-step version, read as step * 2; 1..11 = step + 1 of the first version's 0..10 range, read as round(step * 32 / 10) (the default 5 is 16, 10 is 32); an older form is rewritten in the new one at the next save; `radio-features.md` 4.2) |
| APRS | `aprs_flags aprs_flags2` (TX, SmartBeaconing, compressed, after PTT, boot, KISS, narrow, RX; iGate, iGate TX, messaging, UDT, to APRS-IS, DMR GPS Info, mute) `aprs_region aprs_ssid aprs_freq_hz aprs_lat aprs_lon aprs_dmr_dst aprs_alt_m aprs_interval_s aprs_distance_m aprs_symbol[2] aprs_path aprs_pos_src aprs_level aprs_txdelay aprs_misc aprs_stored` and a reserved u16, now `snmp_rf_gap_s`; taken when `aprs_stored` is 1 (appended for aprs, `aprs.md` 11) |
| position | In the APRS block, owned by the position service (`position.md` 5): `aprs_pos_src aprs_lat aprs_lon aprs_alt_m`, the DMR GPS Info flag in `aprs_flags2`, `aprs_misc` bits 4-6 (ambiguity). Taken when `aprs_misc` bit 7 (`SETTINGS_APRS_MISC_POSITION`, the position's own stored marker) is set or `aprs_stored` is 1. A record written before the marker has bit 7 clear and reads as before |
| APRS-IS client | `aprsis_ip` (the server's IPv4 address, 0 = off; appended for tcp), `aprsis_port` (0 = 14580; in the old `reserved5`), `aprsis_range_km` (the filter `m/<km>`, 0 = none; in the old `reserved3`) (`tcp-services.md` 7) |
| control station | `net_link_ip` (the radio's fixed link address, 0 = 192.168.10.1; in force with `net_flags` bit 2), 0 = off, the link by DMR ID (appended for dispatch after `aprsis_ip`, `usb-network.md` 5.4) |
| SNMP agent | `snmp_read_hash snmp_write_hash` (FNV-1a hashes of the communities, 0 = "public" / none; appended for snmp after `net_link_ip`), `snmp_rf_manager[3]` (the RF manager's DMR ID, little endian, 0 = none; in the old `reserved2[3]`), `snmp_flags` (in the old `reserved4`), `snmp_rf_gap_s` (0 = 60; in the APRS block's old `reserved7`); all zero = the defaults (`snmp.md` 6) |
| dual watch | `ui_flags` bit 7 (0x80) is talk back (Settings > Talk > Dual watch talk back; off = the bit clear, as in a record from before). Page 1: `dual_b`, the last B: 0 none, 1..1024 a codeplug channel number, 1025 the first VFO, 1026 the second. The UI looks the channel number up again at power-on, in A's zone first, then in the first zone that holds it; if it is gone, the picker opens ([dual-watch.md](../ux/dual-watch.md) 5). `dual_state` bit 0 (`SETTINGS_DUAL_ON`) says the watch was on: the UI starts it again at power-on, with `dual_b` as the channel that wasn't selected and bit 1 (`SETTINGS_DUAL_B_SEL`) set when B was the selected one |
| second VFO | Page 1: `vfo_index` (the VFO in use at power off, 0 or 1) and `vfo2_rx_hz` (0 = never set), `vfo2_tx_hz`, `vfo2_talk` (the DMR talk target: ID in bits 0-23, bit 31 private call), tone values and types, `vfo2_mode`, `vfo2_bw`, `vfo2_power` (`SETTINGS_UNSET8` = default), `vfo2_cc`, `vfo2_ts`: the first VFO's fields, unpacked. Dual watch gives each channel its own VFO ([radio-features.md](radio-features.md) 2.1). A record without page 1 reads as the first VFO in use and no second VFO frequency |
| dual watch wait | Page 1: `rs_dual_delay`, `radio_settings_t.dual_delay_ms` as n - 1 steps of 100 ms (1 = no wait, 11 = 1 s); 0 (never set, or no page 1) = the default, 1 s. Settings > Talk > Dual watch delay |
| scan resume, scan hold | `rs_scan_resume` (0 time, 1 carrier, 2 stop) and `rs_scan_hold_s` in the radio core settings above, taken only when `rs_stored` is 1; else carrier and `RADIO_SCAN_HOLD_S`, 5 s. Settings > Talk & listen > Scan resume, Scan hold ([radio-features.md](radio-features.md) 1) |
| scan delay | `rs_scan_delay_ms` in the radio core settings above, taken only when `rs_stored` is 1; else `RADIO_SCAN_DELAY_MS`, 5 s. Settings > Talk & listen > Scan delay. Firmware from before the 5 s default wrote 2000 with any radio core setting, so a record with `rs_stored` 1 from it keeps 2 s ([radio-features.md](radio-features.md) 1) |
| broadcast step | Page 1: `rs_bcast_step`, `radio_settings_t.bcast_step` + 1 (1 = 200 kHz on the odd tenths, 2 = 100 kHz); 0 (never set, or no page 1) = the default, 200 kHz. Settings > Talk & listen > FM broadcast step ([airband-and-broadcast.md](airband-and-broadcast.md) 4.4) |
| zone journal | Page 1, appended for the zone editor: `zone_jrn_kind` (0 none, 1 add, 2 delete), `zone_jrn_index` (the index added at or deleted from), `zone_jrn_count` (the stored zone count before it, 0 with only the built-in zone). Written before a zone write that moves zone indexes and cleared in the record that moves `zone_index` and `roam_zones` to match; set at power on, the change is finished from the zone list (`zone_edit_settle`, [ui.md](ui.md) 2.2). 0 (no page 1, an older record) = none |
| language | Page 1, after the zone journal (was reserved): `lang`, the UI's language as its two ISO 639-1 letters (`es`), English `en`; both 0 = never picked, which reads as the build's default language (`CONFIG_LANG_DEFAULT_<CODE>`, else English). A language this image wasn't built with reads as English ([ui.md](ui.md) 4) |
| receive past the band table | Page 1: `cp_flags` bit 1 (`SETTINGS_CP_RX_EXT`), [radio-features.md](radio-features.md) 6.2. Cleared by a factory reset. |
| codeplug acceptance | Page 1, after `lang` (was reserved): `cp_flags` bit 0 (`SETTINGS_CP_ACCEPTED`), the user chose Use anyway for another firmware's codeplug ([codeplug-native.md](codeplug-native.md) 2). Cleared when a CPS or TFTP write of the codeplug commits and by a factory reset. 0 (an older record) = not accepted |
| zone sharing | Page 1: `zs_offers` (zone shares accepted: 0 the default and what an older record reads as, On; 1 On, as the old Ask; 2 Off. A record from before On became the default reads On whatever it stored), then `ref_trim_ppb` (an int16, the reference trim in ppb, -10000..+10000, on UHF since the VHF one came (`ref_trim_vhf_ppb`, in the P25 block below), `radio-features.md` 6.1; in the old `reserved8`, so an older record reads 0, no trim) and `ds_ip_gateway` (DMR data settings). `zs_import[4]` (appended, after the zone journal): the last four zone imports, newest first, each a key (an FNV-1a hash of the sender's ID and the zone ID; 0 unused), the 16-byte name the zone got (not terminated at 16), `sig` (the XOR of the written channels' hashes) and `count` (how many it wrote), then three reserved bytes. Settings > Connections > Zone offers ([zone-share.md](zone-share.md) 5.1, 5.4) |
| volume knob | Page 1, appended after `zs_import`: `sound_flags` (was `knob_flags`) bit 0 (`SETTINGS_KNOB_LOCK`) ignores the knob while the keys are locked, bit 1 (`SETTINGS_GPS_FIX_BEEP`) enables Settings > Location > Fix beep, bit 2 (`SETTINGS_BT_OFF`) turns Bluetooth off (Settings > Connections > Bluetooth, [radio-features.md](radio-features.md) 3.9; an older record reads 0: Bluetooth on), bit 3 the hand mic speaker (`SETTINGS_SOUND_HANDSET_SPK`, upstream's bit 1, which the fix beep already holds; unused while `CONFIG_SPEAKER_SELECT` is off), bits 4..7 the Settings > Sound tones (below). Then the VFO SFR bytes, `power_levels`, `t3_stun`, `t3_kill` and `satellite_index`. An older record keeps its knob-lock choice and has the GPS fix beep off. Settings > Key lock > Knob when locked is shown inverted (On = bit clear) on a radio whose MCU reads the knob |
| Settings > Sound tones | Page 1, `sound_flags` bits 4..7 (`settings_tones_off`): `radio_settings_t.tones_off`, the radio's own copy of the tone keys of the codeplug's settings area ([codeplug-settings.md](codeplug-settings.md) 3, 5.2). Bit 4 call end, 5 TOT warning, 6 battery, 7 TX denied: set = the tone is off. 0 (an older record) = every tone on. Firmware from before them changes only bit 0, so it keeps them |
| VFO SFR role | Page 1, after `sound_flags` in the old `reserved9[0..1]`: `vfo_sfr` (the first VFO) and `vfo2_sfr` (the second), each byte A of a codeplug channel's SFR bytes ([sfr.md](sfr.md) 4: role, framing, inbound slot, hang); role bits 0-2 0 = none, as an older record reads. No byte B: the VFO's outbound color code is its own. Written with the VFO, set by RREQ_VFO_SFR and Copy to VFO; then `power_levels` |
| power level count | Page 1, after `vfo2_sfr` (was `reserved9`): `power_levels`, the board's power level count (`board_t.power_count`) that `vfo_power`, `vfo2_power`, `master_power` and `aprs_power` count against. A level is an index into the board's levels, so when a board's levels change the same index names another power, possibly a higher one. A record whose count isn't the board's, an older record's 0 included, loads with those four back to their defaults (not set, and `aprs_power` 0, the current level) and the board's count, which the next save stores (the record counts as changed). The count the record held also tells the codeplug which channel power bytes to rewrite (`board_t.power_legacy`, [open-firmware-cps.md](open-firmware-cps.md) 7.3.3); the start-up saves the settings right after that rewrite. A rewrite that failed keeps the record's old count in every save, so the next start-up runs the rewrite again. A board that sets `board_t.power_bytes` ([open-firmware-cps.md](open-firmware-cps.md) 7.3.3) remaps the four levels instead: each level, from a record of 1 to 10 levels, goes to its byte on the ten-step scale spread over the old count, then to the highest level whose byte is not above it, so it keeps its power or goes lower. A level past the old count, or a record of count 0, goes to the default |
| Tier III stun | Page 1, after `power_levels` at offset 396: `t3_stun`, a stun kept across a restart ([dmr-trunking.md](dmr-trunking.md) 7.9). Bit 7 (`SETTINGS_T3_STUN`) set: stunned on the codeplug system in slot bits 4-6, whose network ID and model hash to bits 0-3. Written by the radio core when a stun is taken or revived. 0 (an older record) = not stunned. Cleared by a factory reset |
| Tier III kill | Page 1, offset 397: `t3_kill`, bit 0 (`SETTINGS_T3_KILLED`) a kill taken ([dmr-trunking.md](dmr-trunking.md) 7.9): no DMR at all, in any build, until a factory reset clears it; bits 1-7 reserved (0). 0 (an older record) = not killed |
| Satellite selection | Page 1, offset 398 (`reserved10[0]`): `satellite_index`, the installed TLE record index selected in Tools > Satellite; 0 selects the first record. Older records read as 0, not `SETTINGS_UNSET8`. The selection is saved when changed. TLE records and frequency pairs are stored separately ([satellite.md](satellite.md) 5) |
| signaling tones | Page 1, offsets 400-405: `sig_dmr[3]` and `sig_fm[3]`, where the start, end and idle tone sound in DMR and in FM (0 default, 1 off, 2 speaker, 3 on air, 4 speaker + air). Offset 399 is `aprs_cp_freq` ([aprs.md](aprs.md) 11); offset 407 is `tx_level_dmr`, the DMR TX level choice (0 Off,
1..31 -40..-10 dBFS; out of range reads Off). Older records read these as 0, the radio's own tone. The chains of steps are not here: each event's is its codeplug record (`CODEPLUG_KEY_SIG_BEGIN` + event, [codeplug-settings.md](codeplug-settings.md) 3.3), read at start and on every change, so `settings_t` copies on task stacks stay small. `radio_settings_t.sig_dmr`, `sig_fm`, `sig_hz`, `sig_ms` ([radio-features.md](radio-features.md) 4.3) |
| P25 receive preferences | Page 1, offset 406. In `caller_flags`, bit 0 (`SETTINGS_CALLER_P25_DMR`) enables caller names from private contacts and the DMR ID database. Bit 1 (`SETTINGS_P25_RX_SMOOTHING`) enables experimental voiced phase reconstruction. Bit 2 (`SETTINGS_P25_RX_SMOOTHING_SET`) distinguishes a saved Off from a record without a preference. Caller lookup defaults to Off. Smoothing defaults to `board_t.p25_rx_smoothing_default`; On from a pre-release record is kept. See [p25.md](p25.md) 5 and 7.3.1. |
| DMR AES MI reservation | Page 1, offsets 408-411. `aes_mi_res` is the end of the MI positions reserved for AES voice transmissions. Zero means no position yet. The first AES channel with a key seeds one. The radio writes a reservation before first use after power-up and renews it as the reservation runs low. Factory reset preserves it. See [Receive audio preferences](#receive-audio-preferences) and [DMR voice](dmr-voice.md) 5.1.1. |
| Receive audio preferences | Page 1, offsets 412-414 hold `rx_agc[3]` in DMR, P25, NXDN order. Offset 415 holds `rx_audio_levels`. Offset 422 holds `rx_agc_ysf`, the YSF target. All five default to 0; an older record reads offset 422 as 0, Off. |
| Digital AGC (Crucible) | Page 1, offsets 424-427: `agc_marker` (`SETTINGS_AGC_MARKER`, 0xAA), `agc_manual` (bit 0 RX, bit 1 TX: set = the switch is Off), `tx_level_p25` and `tx_level_nxdn` (a TX level choice + 1; 0 = unset: P25 reads the radio's TX default, NXDN reads `tx_level_dmr`). A record shorter than 428 bytes, or with another byte at 424, loads these four as the defaults (both switches On); no save is forced. A record marked 0xA6 (`SETTINGS_AGC_MARKER_2DB`) was written with the 2 dB TX level list (0 Off, 1..10 -30..-12 dBFS): at load every TX level byte (`tx_level_dmr`, `tx_level_ysf`, `tx_level_p25`, `tx_level_nxdn`, `tx_level_m17`) moves to the same dB in the 1 dB list (choice 2c + 9), Off and unset stay, a byte past the old list reads Off or unset, and the block is marked 0xAA in RAM. A record without the block moves `tx_level_dmr` and `tx_level_ysf` the same way. See [ADR 003](../crucible/adr/003-digital-agc.md) revision 3 |
| NXDN radio default (Crucible) | Page 1, offsets 428-435: `nxdn_marker` (`SETTINGS_NXDN_MARKER`, 0xA8), `nxdn_flags` (bit 0 `SETTINGS_NXDN_9600`: 9600 bit/s, else 4800; bits 1-3 the Knob, [ui.md](ui.md) 3; bit 4 `SETTINGS_HOME_KEYS`: Number keys on Shortcuts, else Search; bit 5 `SETTINGS_MENU_LIST`: Menu style on List, else Grid; the others are cleared at load), `nxdn_rx_ran` (0 any), `nxdn_tx_ran`, `nxdn_tg` (u16 at 432: 1..65519, or 0xFFFF all), `mic_input` at 434 (the signed hardware step, [radio-features.md](radio-features.md) 3.6; outside `HAL_MIC_INPUT_MIN`..`HAL_MIC_INPUT_MAX` reads the default hardware step -4, shown as 0) and `ysf_vfo` at 435 (the VFO in YSF, [ysf.md](ysf.md) 5: bits 0-1 the voice mode, 0 DN, 1 VW, 2 V/D mode 1, 3 reads DN; bit 2 Narrow; bits 3-7 our position in YSF calls, [ysf.md](ysf.md) 4.5: exactly `B0` is On, anything else reads Off and is cleared, so are all of them in a build without `CONFIG_YSF_POSITION`, at a firmware's first start on the record (`fw_build`) and at every start of a build without a commit; it was the reserved byte every release wrote 0, so it reads DN Wide, Off). The radio core seeds the NXDN settings from them at start-up ([nxdn.md](nxdn.md) 6.2). A record shorter than 436 bytes, or with another byte at 428, loads the defaults (4800 bit/s, RX any, TX RAN 1, group 1, Mic input at the default, YSF DN Wide); a RAN above 63 or a group of 0 or above 65519 (not 0xFFFF) reads as its default; no save is forced. `mic_input` was at offset 399 until upstream took that byte for `aprs_cp_freq`: a record longer than upstream's 412 bytes (every Crucible release wrote 420 or more) without 0xA8 at 428 has `mic_input` read from offset 399 (range-checked as above) and `aprs_cp_freq` read as 0, none yet. A record of 412 bytes or fewer (upstream's) keeps its `aprs_cp_freq` and uses the default Mic input. If upstream's record ever grows past 412 bytes, a record cross-flashed from it reads byte 399 as a clamped Mic input and the APRS frequency is taken from the codeplug once more. See [ADR 004](../crucible/adr/004-nxdn-radio-default.md) |
| Pass squelch (Crucible) | Page 1, offset 436: `sat_squelch`, the FM squelch from AOS to LOS ([satellite.md](satellite.md)): 0 Open (the default), 1-9 a level, 10 (`SETTINGS_SAT_SQUELCH_NORMAL`) the radio's own; past 10 reads Open. Appended after the NXDN block and kept only with its marker: a record shorter than 437 bytes (every release before it wrote 436), or without 0xA8 at 428, reads Open; no save is forced. Offset 437 onward is the M17 block (next row) |
| M17 VFO (Crucible) | Page 1, offsets 437-448 ([m17-codeplug.md](m17-codeplug.md) 4): `m17_vfo` at 437 is a channel block's byte 0 (bits 0-3 the CAN, bit 4 hear every CAN; other bits read 0); `m17_dest` at 438-446 is the destination, 9 characters space or NUL padded (blank or `ALL` is BROADCAST; a character outside `0-9`, `A-Z`, `-`, `/`, `.` and space reads BROADCAST); `tx_level_m17` at 447 is M17's TX level, as `tx_level_p25` a choice + 1 (0 = unset: -30 dBFS, `DAGC_M17_TX_DB`) and `rx_agc_m17` at 448 its receive AGC target (`settings_rx_agc` maps `RX_AGC_M17` to it). A record shorter than 449 bytes (every release before it wrote 440), or without 0xA8 at 428, reads CAN 0, only CAN 0, BROADCAST, both levels Off; no save is forced. The radio core seeds the VFO from them at start-up. Offsets 449-451 (`fw_build`, Crucible, `CONFIG_AUDIO_AGC_ON_UPDATE`): the low 24 bits of the commit (`RFOUNDRY_GIT_ID`) of the firmware that last started with this record, little-endian; 0 = none (every release before wrote 0 here; a record without 0xA8 at 428 reads 0). At start-up `settings_init` compares it with this build: when they differ, Mic AGC (`accent` bit 0x80) and both Digital AGC switches (`agc_manual` bits 0x01 and 0x02 clear) are set On, the build is written, and the record is saved once. The same build changes nothing, so the user's Off stays until the next firmware change. The same check turns DMR basic privacy off (`privacy_active` 0, the key kept; [ADR 009](../crucible/adr/009-quick-menu-and-identity.md) 6). A build without a commit (0) or with the switch off never sets them |
| P25 radio default (Crucible) | Page 1, offsets 452-459 ([ADR 009](../crucible/adr/009-quick-menu-and-identity.md) 4): `p25_marker` at 452 is 0xA9 when this firmware wrote the block; `trim_flags` at 453 (bit 0 `SETTINGS_TRIM_VHF`: 458-459 hold the VHF trim; reserved and written 0 before it); `p25_nac` at 454 (u16) is the NAC sent and received (0 to 0xFFF, default 0x293); `p25_tg` at 456 (u16) the talk group PTT calls (1 to 65535, 0xFFFF all; default 1); `ref_trim_vhf_ppb` at 458 (int16) is the reference trim below 300 MHz (`radio-features.md` 6.1; reserved before). A record shorter than 460 bytes, or without 0xA9 at 452, reads the defaults; a NAC past 0xFFF or talk group 0 reads its default. A record without `SETTINGS_TRIM_VHF` (every one from before the VHF trim) reads `ref_trim_vhf_ppb` as `ref_trim_ppb`, the single trim it had, and is marked; bit 3 (`SETTINGS_NO_CLICK_SUPPRESS`, `radio-features.md` 4.5) set turns Click suppress off, so an older record reads On; bits 1-2 are Hold Up/Down; bits 4-5 (`SETTINGS_SPEAKER_*`, `radio-features.md` 4.6) are the Speaker set, 0 the board's default; other bits of 453 are dropped. The radio core takes them at start-up and the P25 page sets them |
| FM receive level (Crucible) | Page 1, offset 460: `fm_rx_level`, Settings > Sound > FM receive level (`radio-features.md` 4.7) as the gain in dB + 1; 0 = none chosen, the board's top level. A record shorter than 461 bytes, or without 0xA9 at 452 (another firmware's bytes), reads 0 |
| Scan display (Crucible) | Page 1, offset 462: `scan_last_caller`, Settings > Display > Scan display. 1 = Last caller, 0 = Traditional. Previous releases wrote 0 to this reserved byte. A record shorter than 463 bytes, without 0xA9 at 452, or with any other value reads Traditional |
| Mic input auto (Crucible) | Page 1, offset 461: `mic_auto` (`radio-features.md` 3.6). Bit 7 (`SETTINGS_MIC_AUTO_MARK`) is set when this firmware wrote it; bit 6 (`_ON`) is Mic input auto; bits 0-4 are the learned step + 7 (`_STEP_BIAS`), -7 to +8; a value past +8 reads hardware step 0. With Auto built, the default is on at hardware step -4 (displayed as 0). An unmarked record reads Auto on when it has no saved Mic input field or the old hardware step is 0. A record shorter than 462 bytes or without 0xA9 at 452 reads as unmarked. The learned step is saved after a transmission when it changed. Without Auto built, a record marked Auto on returns Mic input to the default hardware step -4. Manual hardware steps are preserved |
| FM flags (Crucible) | Page 1, offset 463: `fm_flags`, bit 0 `SETTINGS_FM_TONE_HOLD` the Experimental squelch On (`radio-features.md` 3.5), bit 1 `SETTINGS_FM_FLOOR_MANUAL` with bit 0 On-Manual (without it On-Auto, as an earlier release's On reads), bits 2-4 the voice prompts (`settings_voice_flags`: bits 2-3 Settings > Sound > Voice prompts, 0 Off, 1-3; bit 4 Callsigns, 0 Letters, 1 Phonetic; `voice-prompts.md` 10; a record without bit 7 reads Off, Letters, and a release before them drops these bits and keeps the others), bit 7 `SETTINGS_FM_SET` bit 0 is this firmware's (a default or the user's choice); other bits read 0. A record without bit 7 (the release before wrote 463 as 0), shorter than 464 bytes, or without 0xA9 at 452, reads the board's default once: bit 7, and bit 0 where `board_t.sql_tone_hold_default` is set |
| MDC-1200 radio-wide ID (Crucible) | Page 1, offsets 464-467 (`radio-features.md` 3.8): `mdc_id` at 464 (u16) is the ID the FM VFO and FM channels without their own send (0 none); `mdc_when` at 466 is when (bit 0 at the start, bit 1 at the end; 0 off); `mdc_roger` at 467 is the MDC roger (1 on, 0 off; written 0 before it, so an older record reads off, and any other value reads off). A record shorter than 468 bytes reads none and off. Other bits of 466 are dropped at load |
| Squelch floors (Crucible) | Page 1, offsets 468-469 (`radio-features.md` 3.5). `sql_floor` at 468 (VHF) and 469 (UHF) is the Experimental squelch's On-Manual floor as minus dBm (60 to 130). A short record or a value out of range reads 0 (unset) |
| Copied VFO stamp (Crucible) | Page 1, offsets 470-471, as described in 2.1. The on-disk stamp is cleared in the live settings |
| Copied VFO profiles (Crucible) | Optional page 2, offsets 472-511. Two 20-byte `radio_vfo_memory_t` records carry their mode, receive-only flag and applicable mode settings or key references. See [Copy to VFO](dmr-voice.md#22-copy-to-vfo) |
| Exact-frequency power profiles (Crucible) | Optional page 3, bytes 0–59 of that record. Three 20-byte records hold a little-endian transmit frequency in Hz followed by eight little-endian 16-bit drive values in radio power-level order. Frequency zero marks a free slot. Drive zero keeps the board's ordinary calibration for that level. Page 2 always holds just the 40 copied VFO bytes |
| DMR AES recovery state | Page 1, offsets 416-419 hold `aes_migration`, a u32 marker. Factory reset preserves it. See [Receive audio preferences](#receive-audio-preferences). |
| crash report | packed into spare bits, so an older record reads as off with no target: the mode (0 off, 1 ask, 2 send at once) in `accent` bits 4-5; the target's codeplug contact number (0 none, else 1..1024, 11 bits) bits 0-5 in `theme` bits 2-7 and bits 6-10 in `updown_home` bits 2-6. `theme` and `updown_home` keep their value in bits 0-1; read and write them through `settings_theme` / `settings_updown_home` and `settings_crash_*` (`settings.h`). Firmware from before reads a `theme` or `updown_home` with these bits as out of range: the dark theme and Up/Down = channel ([crash-log.md](crash-log.md) 5.2) |

All of these are still layout 1: they were appended before any firmware with the settings store shipped. Page 0
is full: its later fields went into reserved bytes where 0 already meant
"as before" (`net_flags`, `snmp_rf_manager[3]`, `aprsis_range_km`, `snmp_flags`, `aprsis_port`, `snmp_rf_gap_s`, `aprs_power`, `aprs_cp_path`, `volume`, `vfo_talk_lo`), or the new defaults (`accent`: the filled status strip, a new look on purpose). No reserved byte is left. One-byte
fields that hold small numbers (`hotspot_allowed`, `usb_mode`) still have free upper bits (`theme` and `updown_home` hold the crash report's target, `updown_home` bit 7 the talk line order;
`accent` bits 6-7 are free); `vfo_power` does not (its "not set" is 0xFF). New settings are appended to page 1 as
plain fields; a page 2 follows when page 1 is full (2.1).

### 3.0 Who writes, and storage jobs

The settings are written through `settings_save` (debounced, written by `settings_poll` on the housekeeping task in
`app.c`). Other flash writes that a screen asks for (save to channel, the permanent talk target, factory reset) are
storage jobs: `storage_job_post(fn, ctx)` hands a function to the housekeeping task, which runs it from
`storage_job_poll` right after `settings_poll`. There is one slot: a second post while a job is pending is refused
(the UI says so), and `storage.job_busy` on the debug link shows a pending job. A job runs with no UI lock held, so
the UI keeps drawing during the flash write; the job reports back through `ui_notify`.

Factory reset (a job): `settings_defaults` into the live copy and save it at once, then `storage_native_erase`.
That erases the native area only when its first word is the native magic `STORAGE_NATIVE_MAGIC` (0x4E52444F, bytes 4F 44 52 4E)
or when it is blank already; anything else is reported as foreign and left alone. The open-firmware codeplug, the
calibration and the foreign-guarded regions (section 5) are never touched; a reset of those would need its own
second confirmation and is not offered.

### 3.1 Privacy key slots (the hook for DMR basic privacy)

The key store for `core/dmr/dmrPrivacy.c` (`dmr-voice.md` 5). System traffic keys use the codeplug settings area
([channel-modes.md](channel-modes.md) 5.4). Four slots, each a key value (`privacy_key[i]`,
u32: 16 bits are used today by Motorola and Anytone basic privacy, and the slot is wide enough for a 32-bit key
later) and a type (`privacy_type[i]`, `dmrPrivacyType_t`). `privacy_active` picks the slot in use radio-wide: 1 to
4, or 0 for privacy off. Turning privacy off keeps the key in its slot.

Today the radio core writes slot 1 when the key is set (the debug link's `RADIO` privacy op) and loads the
active slot at boot, checking it with `dmrPrivacyKeyIsValid`. A per-channel choice of key will be a slot number in
the native channel record (`codeplug-native.md` 3: 0 = the radio-wide choice, 1 to 4 = that slot). The keys
themselves stay in the settings and never go into a codeplug file, so a codeplug can be shared without its keys.

**Open: the keys are stored in plain text in the SPI NOR.** Anyone with the radio and a flash reader, or with the
CPS shim's area 1 reads, can see them. The settings area is outside what the open-firmware CPS reads by region, but area 1
reads any address. Options: refuse area 1 reads of the settings area, or obfuscate with a key from the MCU's UID.
Neither stops a determined reader, and basic privacy is weak anyway.

## 4. The sector journal

A codeplug edit, or a CPS commit, rewrites a whole 4 KB sector: erase, then program. A cut between the two would
leave the sector erased: channels, zones or contacts gone. The journal (`core/storage/storage.c`) makes the rewrite
repeatable. It uses two sectors at `journal_addr`:

| Sector | Content |
|---|---|
| J0 | header, 16 bytes: magic `0x4C4E4A4F` ("OJNL"), target address, CRC-32 of the copy, CRC-32 of the first 12 bytes; then a "done" byte at offset 16 (0xFF = pending, 0x00 = done) |
| J1 | the new content of the target sector |

`storage_sector_write(addr, data)`:

1. If the target already holds exactly `data`, nothing is done (`storage.sector_skips`).
2. Erase J1, program the copy, read it back and check its CRC.
3. Erase J0, program the header.
4. Erase the target, program `data`, read it back.
5. Program the done byte to 0.

`storage_init()` at boot, before the settings and the codeplug are read: a J0 with a valid header and a pending
done byte means a cut after step 3. If J1's CRC matches, steps 4 and 5 run again (`storage.replays`). A cut before
the header is complete leaves the target untouched, because the header is the commit point. A cut during the replay
is replayed again at the next boot.

`storage_write(addr, buf, len)` writes any range (the codeplug editor's records, names and bitmaps). Open-firmware
channel, zone and contact records don't divide 4 KB, so some cross a sector end; two separate sector rewrites would
leave such a record half old, half new after a cut between them (a channel with the new frequency and the old
timeslot). So a write of up to 4072 bytes, which touches one or two sectors, is one transaction:

| J0 offset | Content |
|---|---|
| 0 | magic `0x324E4A4F` ("OJN2"), then the address, the length and the CRC-32 of bytes 0 to 11 and the data |
| 16 | marks, 0xFF = not yet: first sector staged, first sector done, second sector staged, second sector done |
| 20 | all done |
| 24 | the data |

1. If the flash already holds exactly the data, nothing is done.
2. Erase J0, program the header and the data, read them back (the commit point).
3. For each sector: J1 erased and programmed with the sector merged with the data, "staged"; the sector erased and
   programmed from J1, read back, "done".
4. Program "all done".

Replay: a header with a good CRC and "all done" pending finishes the sectors not done. A sector not staged has not
been erased yet, so it is merged with the data from J0 again; a staged one is copied from J1. A longer write
(none of the core's callers makes one) goes sector by sector through `storage_sector_write`. The bytes are merged
in the shared 4 KB buffer, which is shared with the CPS shim's pending sector (`storage_buffer_acquire`), so an edit
while a CPS write is going on fails cleanly instead of waiting.

A flash that is copy on write underneath offers `hal_flash_t.replace` (a NAND flash, `nand-sectors.md` 5): the
sector rewrite then calls it and checks the result. There is no journal on such a flash (J0 and J1 stay blank), because
the replace is one atomic record, and the replay at boot finds nothing to finish. The patch transaction of
`storage_write` (up to 4 KB across one or two sectors) still uses the journal.

Wear: J0 and J1 are erased once per sector rewrite. A full qdmr write is about 46 sectors, so the journal sectors
take 46 erases per write. At 100,000 cycles, that is about 2,000 full codeplug writes. Spreading the journal over a
ring is possible later. The map has room after 0x01B000.

**Locks**: `storage_lock()` is a recursive FreeRTOS mutex around every flash sequence of the core: the codeplug
calls, a settings save, a CPS commit. `storage_quick_lock()` guards only RAM: the live settings copy. The radio task
takes only the quick lock on its own, so it never waits for an erase. A codeplug read from the radio task (a channel
change) does take `storage_lock` and may wait out a sector rewrite (about 100 ms) during a CPS write.

A run of writes (a zone import, a CPS commit) takes and gives `storage_lock` once per record, from a task above the
waiters. A give alone only makes a lower-priority waiter ready, and the writer takes the lock again before it runs, so
the waiter would wait out the whole run (6 s for a zone import on an SPI NOR radio). The last give therefore yields
one tick when a task is waiting: each waiter waits one record at most.

## 5. Foreign region guard

The flash of a radio that ran other firmware may hold that firmware's data where our settings ring and journal go.
Before anything is erased or programmed
there, `storage_init()` classifies the region:

| Part | Ours | Anything else |
|---|---|---|
| settings slot | all 0xFF; a valid record; our magic with a torn rest; a save cut inside the magic (the bytes so far on their way to "OSET", the rest 0xFF) | other bytes |
| J0 | all 0xFF; our header (magic "OJNL"), nothing after the done byte; our patch header ("OJN2"), nothing after its data | other bytes |
| J1 | all 0xFF, or anything once J0 holds our header | non-blank while J0 is blank |

**Foreign** = some part holds other bytes **and** no valid record of ours (a settings record or a J0 header with
a good CRC) exists anywhere in the region. Then:

- `storage_init()` returns false, `storage_ready()` is false, nothing is replayed.
- Every erase and program in the region is refused. `storage_sector_write` and `storage_write` fail
  (`storage.foreign_refusals`), so codeplug edits and CPS commits fail too (the journal is the region). The CPS
  shim refuses `X 1` (`cps-protocol.md` 2.3).
- An edit on the radio that fails to write the codeplug says why: the toast is "Storage not set up: use the Codeplug
  Editor" (`STORE_ERR_STORAGE_FOREIGN`) instead of "Couldn't write the codeplug: not saved"
  (`ui_svc_storage.c` `cp_write_text`).
- `settings_init()` returns `SETTINGS_FOREIGN` and the radio runs on the defaults in RAM; changes are kept in RAM
  and not saved.
- The debug link's view shows `settings.load=foreign`, `storage.region=foreign`, `storage.journal=foreign` and
  `storage.foreign_slots` (slots and journal sectors with other bytes).

Junk beside a valid record of ours (a torn erase of our own ring) is not foreign: the slots are skipped and
reused once their sector comes round.

**Ownership mark.** When the region is ours but holds no valid record (a blank flash), `storage_init()` programs
one valid settings slot of layout 0 and sequence 0 (no payload) in the first free slot. The settings load their
defaults past it (no settings layout is 0) and the first real save gets sequence 1. From then on a valid record
always exists, because saves never erase the sector with the newest record, so a power cut inside a journal
rewrite (J0 erased, J1 full) can't make the region look foreign at the next boot.

**Claim.** Only through the debug link, behind the chip UID token like REBOOT (`debuglink.md` 3.13). Two clients
send it:

- The web radio programming utility, right after a full backup (the backup holds the whole SPI flash, the region
  included), when `STORAGE INFO` reports the region foreign. After a firmware update it checks `STORAGE INFO` and, on a
  foreign region, explains, offers a backup of the whole memory first (the only scope that holds the region) and
  claims only when the user confirms after it; going on without a backup is a button of its own that says it erases,
  "Not now" leaves the region as it is, and no claim starts while the backup reads (`storageclaim.js`). The Codeplug Editor
  checks before every write and, on a foreign region, explains and claims only when the user confirms. All poll INFO
  until the region is ours (20 s limit).
- `rfoundry_debug.py storage claim --out DIR`:


1. `rfoundry_debug.py storage claim` reads the settings ring, the journal and the calibration copy through the debug
   link's read-only SPI flash window (twice, compared) into `--out DIR` (refused inside any git
   work tree), then sends the claim with the token.
2. The firmware notes the request (`storage.claim_pending`). The housekeeping task (`settings_poll`) erases every
   settings sector and both journal sectors, checks they read blank, marks the region ours and writes the
   ownership mark, then saves the settings the radio is running with.
3. The tool polls until `storage.region=ours`.

`rfoundry_debug.py storage dump` saves the same files without claiming; `storage info` shows the state and addresses.

## 6. Testing

| Test | What |
|---|---|
| `tests/host/settingsTest.c` | load, save, debounce, ring wrap, layout change, older and newer payload sizes; pages (a page 0 alone from an older firmware, a page newer than page 0, a save that passes over a sector holding an old page); power levels stored against another level count reset, and that count reported and replaced by the next save; a power cut at every flash operation of a save (the previous or the new set is in force, never neither, and never pages of two saves) |
| AES migration in `settingsTest.c` | Layout-1 records before AES, old ambiguous records, truncated reservations or markers, and current records. Tests cover preservation of unrelated settings, recovery choices, and an interrupted recovery write before page 0 commits. |
| the journal part of `settingsTest.c` | a power cut at every one of the 701 flash operations of a sequence of sector rewrites, then a boot: every sector holds either its old or its new content, and the replayed ones the new |
| `tests/host/sim/sim_flash.c` | the simulated NOR: program only clears bits (violations counted), erase per 4 KB, a power cut after N operations (a torn program or erase leaves random bits) |
| `tests/host/radioCoreTest.c` `test_persist` | the radio core saves the zone, the channel and the VFO and comes back to them after a reboot |
| `tests/hil/test_cps.py` `test_settings_saved` | on the radio: a channel change is saved within 2 s (the debug link's `storage` view section, `debuglink.md` 3.7) |
| `settingsTest.c` `test_foreign` | another firmware's bytes in the ring / J0 / J1: foreign, no flash operation at all, writes refused, RAM defaults, the read window's limits; claim erases and saves; junk beside our record, our J0 header beside junk, a cut inside a journal rewrite after the mark, a cut inside the first mark: ours |
| `cpsTest.c` `test_foreign` | a foreign region: reads answered, `X 1` and codeplug edits refused, flash unchanged; after a claim, CPS writes work |
| `tests/hil/test_cps.py` `test_storage_region` | on the radio: the region state matches the view, reads inside the window work and outside it are refused (skips with instructions when foreign) |
| `tests/hil/test_cps.py` `test_settings_survive_restart` | opt-in `--allow-reboot`: the channel position survives a restart |

## Receive audio preferences

The private firmware keeps `aes_mi_res` at offsets 408-411 and stores the DMR, P25 and NXDN
[receive AGC targets](rx-agc.md) at offsets 412-414. Each target defaults to Off. Offset 415 is
`rx_audio_levels`, with 0 hidden and 1 shown. The layout stays at 1. Current saves write 472 payload bytes across
two pages of 236 bytes each. Offsets 420 and 421 hold signed VHF/UHF display RSSI corrections in dB;
422 holds `rx_agc_ysf`, the YSF receive AGC target (it was a reserved zero byte, so an older record reads Off), and
423 holds `tx_level_ysf`, the YSF TX level choice (it was a reserved zero byte, so an older record reads Off).
M17's are at 448 (`rx_agc_m17`) and 447 (`tx_level_m17`), in the M17 block. `settings_rx_agc` and `settings_rx_agc_offset` map an `rx_agc_mode_t` to its
byte. Older records read zero corrections. Values outside −20 to +20
are displayed as zero; menu writes reject them. The AES marker and every preceding field retain their offsets.

Earlier private AGC firmware put four audio settings at 408-411, where upstream firmware stores the AES
reservation. The 412-byte settings format cannot identify the source of those bytes. An unmarked 416-byte record
may also carry those bytes forward. Identical audio preferences interpreted as AES reservations can reuse the same
keystream when radios share a key.

At boot the selected page 1 establishes the AES recovery state. An unmarked record or a malformed marker resets
the three receive AGC targets to Off and hides the audio levels display. Any recorded reservation bytes and
unrelated preferences are preserved.

| Selected settings data | AES recovery state |
|---|---|
| Defaults, legacy record before offset 408, or a zero reservation with no marker bytes | `SETTINGS_AES_READY` (`ARDY`). No old position is present. |
| Complete nonzero reservation with no marker, or complete reservation with a partial or unknown marker | `SETTINGS_AES_BLOCKED` (`ABLK`). AES TX requires owner recovery. |
| One to three reservation bytes | `SETTINGS_AES_REKEY` (`ARKY`). AES TX requires owner recovery with new keys. A partial reservation cannot be kept. |
| Recognized four-byte marker at offsets 416-419 | Honors the stored state and preserves the four audio preferences. |

A normal settings save records the state, so later saves and reboots retain any recovery requirement. Factory
reset preserves both the reservation and the recovery state because open-firmware codeplug keys can survive it.
On AES-enabled images, **Settings > Advanced > AES recovery** offers **Keep AES counter** when a complete
reservation can be verified as this radio's latest genuine AES reservation. If its provenance is unknown or it is
incomplete, retire every AES transmit key previously used on the radio. Install new key material, then choose
**Use new AES keys** to clear the reservation. Recovery takes effect after a successful save and restart. AES
transmission stays blocked until then. Avoid downgrade to firmware without this migration and older settings
restores after AES use, which can roll back a reservation.

`tools/kf8s_build.py` uses each board's AES default. `--without-aes` sets `CONFIG_DMR_AES=n` for every image.
In that profile AES channels are unavailable and PTT on them is rejected. `--parrot` enables the codec diagnostic
where P25 is built. The wrapper retries diagnostic images that exceed RAM with `CONFIG_DMR_IP_GATEWAY=n` if the
gateway was on. `build.json` records each image's overrides and each image manifest lists its enabled features.
