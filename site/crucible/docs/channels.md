<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->
---
title: Channels, zones and contacts
group: Operate
order: 10
requires: CHANNEL_LIST
summary: Channels, zones, contacts and the VFO on the radio, and how to edit them on the Crucible site.
---
You can change channels, zones and contacts on the radio. For many changes, use the
[**Codeplug** page](../channels/index.html) of the Crucible site.

## The channel list

Push **OK**, then **5**. The list shows each channel by number and name. Each row shows the receive frequency and
the talk group or **FM**. Push letters to find a channel.

- Push **OK** on a channel to open its settings.
- Push **#** to go to the channel.
- **New from current** makes a new channel from the current channel or the VFO.

The radio has space for 1024 channels.

## The channel editor
<!-- requires: CHANNEL_EDIT -->

- Push **OK** on a row with two values to change it.
- On a row with more values, turn the knob or push **Up** or **Down**. Then push **OK**.
- Write a tone with the number keys. **8 8 5** is 88.5 Hz. A first **0** gives a DCS code.

Hold **OK**, or select **Save**, to save the channel. If you push **Back** before you save, the radio asks first.
The radio does not save a channel without a name or with a receive frequency outside its bands.

To write a name, push the number keys as on a telephone. Push **#** to change between ABC, 123 and abc. **Back**
deletes a character. A name has up to 16 characters.

## Talkaround and repeater reverse
<!-- requires: REPEATER_OPERATION -->

Assign **Talkaround** or **Repeater reverse** in [Settings > Keys](settings.md#keys). Stop scan or dual watch
before you use either function.

On a saved FM or conventional DMR repeater channel, **Talkaround** transmits on the receive frequency. Nearby
stations can hear you directly. On a saved FM repeater channel, **Repeater reverse** swaps the receive and
transmit frequencies and tones.

Home shows **DIR** or **RVS** when there is room. Push the same key again, push **Back** on Home, or change
channels to return to the stored settings. A channel save keeps the stored frequencies and tones. **Copy to VFO**
and **New from current** use the frequencies and tones in use.

## Zones
<!-- requires: ZONE_EDIT -->

Push **OK**, then **4**. The list shows the VFO first, then each zone. The last row is **Create New Zone**.

To change a zone, push **#** on it. The radio saves each change immediately.

- **Add channel** adds a channel to the zone.
- Push **#** on a channel to move it up or down, copy it, change it or remove it from the zone.
- **Zone options** renames, copies or deletes the zone.

## Contacts
<!-- requires: CONTACT_EDIT -->

You can make a contact in three ways:

- Open **Contacts** and select **New contact**.
- In **Find**, write a number and select **Create contact**.
- In the actions of a call, select **Save as contact**.

A contact has a name, an ID, a type and a timeslot. Hold **OK** to save. The radio has space for 1024 contacts. You
cannot change or delete a contact on the radio yet. When you write channels from a computer, the radio replaces the
contacts that you made on the radio.

## The VFO
<!-- requires: VFO VFO_FM VFO_DMR -->

The VFO lets you write a frequency. To go to the VFO, push **VFO/MR**, or push **OK**, **4** and select the VFO.

1. Write the frequency from the hundreds of MHz down. Below 100 MHz, start with **0**.
2. Push **OK**.

**Settings > Talk & listen > VFO step** sets the step. To copy a channel to the VFO, push **\***, then **4**. In the
VFO, **\*** and **4** change the mode. For a repeater offset, push **\*** and **5**.

## Identify a signal
<!-- requires: MODE_SEARCH -->

The radio can find the digital mode of a signal on the VFO frequency. The radio only receives during the search.

1. Go to the VFO. Stop the scan and dual watch.
2. Write the frequency of the signal.
3. Push **OK**, then select **Tools > Identify signal**.
4. Select **Start search** while a station transmits.
5. When the screen shows the mode, select **Use on VFO** to keep it.

The screen also shows the code of the signal, for example **P25 NAC 293**. For DMR, **Use on VFO** also sets the color
code and the timeslot. For the other modes, set the code.

The search stops after 30 seconds and shows **Not identified** if it finds no mode. **PTT** and **BACK** stop the
search. **PTT** does not transmit during the search.
<!-- spec: docs/spec/radio-features.md -->

## The **Codeplug** page
<!-- requires: CPS_FAST -->

The [**Codeplug** page](../channels/index.html) edits the channels of the radio in your browser. It sends nothing to a
server. Use Google Chrome, Microsoft Edge or Opera on a computer.

1. Connect the radio with the programming cable. Set the radio to USB serial mode, not network mode.
2. Click **Read from Radio** and select the port.
3. Change the channels, zones and contacts.
4. Click **Write to Radio**.
5. Select the data to write, then click **Write to Radio** again.

| Data | Contents |
|---|---|
| **Channels, zones, contacts and other data** | Also the group lists, DTMF contacts, APRS and systems |
| **Identity** | The name, DMR ID, start text and call signs |
| **Radio settings** | The hang times and tones |
| **Key mappings** | The functions of the keys |
| **DMR ID database** | The names for the DMR IDs |

The data that you do not select stays the same on the radio. The page selects the radio settings, the keys or the
database only if you changed them in the editor. A row that is the same on the radio is not available.

For **Identity**, select one of these options:

| Option | Result |
|---|---|
| **The radio's own** | The radio keeps its identity |
| **This codeplug's** | The radio gets the identity from the editor |
| **Someone else's, for this write only** | The radio gets the identity that you enter on this page |

The page selects **This codeplug's** if you changed the identity in the editor, or if the radio has no DMR ID.

Use the last option to program the radio of a different person. The data in the editor does not change. Some channels
can have a DMR ID of their own. The page shows a warning for these channels.

The page writes only the changed data and examines it after the write. The radio does not start again. Errors in
**Problems** stop the write. Warnings do not stop the write.

**Duplicate** copies the selected rows. Each copy goes directly after its original. The rows after it go one place
down the list, with a number one higher. The copy gets the name of the original with the next free number:
`Repeater` gives `Repeater 2`, then `Repeater 3`. If the name is too long, the page shortens it to 16 characters and
keeps the number.

A copy of a channel goes into each zone of the original, directly after the original. A zone with 80 channels is
full: the page does not put the copy in it and shows the names of these zones. After **Duplicate**, the copies are
selected. **Undo** removes all the copies.

**Made for** examines each channel against each Crucible radio. Select one radio, or **All radios**. **Problems**
then shows the radios that cannot use a channel. **Mode** shows only the modes that one of the selected radios has.

### Find channels

Use the filters above the table to show only some rows:

| Filter | Shows |
|---|---|
| **Mode** (Channels only) | The channels of one mode. |
| **Zone** (Channels only) | The channels of one zone. **In no zone** shows the channels that are not in a zone. |
| Column list and text | The rows that contain the text. **All columns** looks in all of the columns. Select a column to look only in that column. |

The filters work together. When a filter is on, the page shows the number of rows, for example "124 of 860 shown".
Click **Clear filters** to show all rows again. The filters stay when you change tabs. They go away when the page
starts again.

The check boxes, **Bulk Edit**, **Delete** and the other buttons change only the rows that you can see. A filter
removes the check from the rows that it hides. **Move Up** and **Move Down** do not
work while a filter is on.

### The zones of a channel

Open a channel. **Zones** shows a box for each zone, with the number of channels in the zone.

- Select a box to add the channel to the end of that zone.
- Clear a box to remove the channel from that zone.
- The page changes the zones when you click **Save**. One **Undo** removes all of the change.

A zone holds 80 channels. If a zone is full, the page does not add the channel and shows the name of the zone. On the
**Zones** tab, **Add** does not add more channels than the zone holds. The page shows how many channels it did not
add. These channels stay in **Available**.

If there are zones, **Problems** shows a warning for each channel that is in no zone.

### Change the order of rows

You can move rows in each table of the **Codeplug** page, and the channels of a zone or the contacts of an RX list.

| To do this | Do this |
|---|---|
| Move one row | Drag the row by its handle (the six dots at its left side). A line shows where the row goes. |
| Move many rows | Select the rows, then drag one of them by its handle. The rows move together and keep their order. |
| Move with the keyboard | Select the rows. Push Alt+Up or Alt+Down. **Move Up** and **Move Down** do the same. |
| Move to a number | Select the rows and click **Move To**. Type the number of the first row. |
| Stop a drag | Push Esc before you release the row. |

On a touch screen, put your finger on the handle and move it. Touch the row in a different area to scroll.

The rows keep the numbers of the table. Zones, RX lists and channels that refer to a moved row keep the same row.
Click **Undo** once to put the rows back.

You cannot drag rows when a sort or a filter is on: the rows do not show in their true order. Click **Clear
sort and filter** to drag again.

## Change many rows

1. Select the rows. Click the box at the start of a row. To select a range, click the first row, then hold
   **Shift** and click the last row. To add or remove one row, hold **Ctrl** (**Cmd** on a Mac) and click it. The box
   at the top selects all of the rows that the filter shows.
2. Click **Bulk Edit**.
3. Select the box of each field that you want to change, and set its value. A field without a selected box does not
   change.
4. Click **Apply**.

From the keyboard, hold **Shift** and push the up arrow or the down arrow to select rows.

For channels, **Bulk Edit** shows all of the fields of the channel form. Some fields apply only to one mode, or only
to channels that transmit. Below each selected field, the dialog shows how many channels the field skips. If you also
change **Mode**, the dialog uses the new mode.

If the selected rows have different values in a field, the field shows **Mixed**. The fields that apply to none of the
selected rows are in a closed list. Click the list to open it.

**Add to zone** and **Remove from zone** put the selected channels in a zone or remove them from a zone. A zone holds
80 channels. When a zone is full, the dialog shows how many channels the page does not add.

**Undo** removes all of the change. **Problems** examines the channels again.

## Set the transmit power
<!-- requires: PA_TUNE -->

On some radios, you can set the transmit power values yourself. The radio keeps its factory values and does not
change them. It uses your values in their place. The radios with this feature are in the features table.

**WARNING:** An incorrect value can make the power amplifier too hot. This can cause permanent damage to the radio.

**WARNING:** Too much power can be more than your license permits. You are responsible for the power and the
frequencies that you transmit on.

**CAUTION:** A change to the transmit power can cancel the warranty of the radio. Measure the power with a wattmeter
and a dummy load after each change, before you use the radio on the air.

Only one program at a time can use the port of the radio. Close all other programs that use the radio before you
start, for example the manufacturer's CPS or a debug tool.

1. Click **Read from Radio**.
2. Open the **Radio** tab. Below **Connected Radio**, click **Power tuning…**.
3. Read the warnings. Select **I understand these risks**, then click **Continue**.

### Guided calibration

The editor opens **Guided calibration** after the warnings. The radio determines the available controls.

### Exact-frequency calibration
<!-- requires: PA_LEVEL_GUIDE -->

With supported firmware, use **Guided power calibration** for one power level or all available levels.
An adjustment applies only at the frequency shown. At 446.000 MHz on a {{boards/md9600}}, you can adjust
**−L** without a change to **L**. To keep the other adjustments, use the same slot and frequency.
The radio can keep up to three exact frequencies.

1. Connect the wattmeter and dummy load. Set the radio to simplex FM without a transmit tone.
2. If the wizard shows three slots, select an empty slot or the saved frequency you want to change.
   Open **Saved adjustments** to see the levels and their saved drive values.
   Choose the test frequency, tune the radio to it, and select **Verify radio frequency**.
3. Choose one power level or **All available levels**. Select **Start calibration**.
   Enter the desired watts if you want the editor to suggest a new drive after the first test.
4. Select **Prepare for manual PTT**, then press and release PTT on the radio. Where **Timed transmission**
   is available, you can open it, confirm the load is connected, and select **Start timed transmission**.
   Use **Stop test** to end either test. The radio also stops if the editor loses contact.
5. Enter the watts shown on the meter. Use that value or select **Try a different value**. A zero can be
   below the meter's range. If you miss the watts, select **Repeat missed reading** to prepare another test.
6. Review the frequency and levels. If you change a slot's frequency, confirm which saved values the radio will
   remove. Select **Save to radio**. **Cancel** leaves the saved values in place.

**Undo last save** is available while the wizard is open. After a frequency change, tune back to the previous
frequency before you verify and save the undo. **Restore selected level** and **Restore all levels** remove
adjustments for this frequency. The radio then uses its normal calibration for the restored levels.

When the wizard does not show slots, the radio uses the slot for the tuned frequency or the first empty slot.
To make room when all slots are in use, tune to a saved frequency, select **All available levels**, then
review and save a restore.

#### Radios with one-transmission tests

On the {{boards/dm32}} and {{boards/dm36}}, each range has its own profile.

| Range | Default frequency |
|---|---:|
| 144–148 MHz | 146.000 MHz |
| 430 MHz to below 440 MHz | 436.000 MHz |
| 440–450 MHz | 446.000 MHz |

1. Connect the wattmeter to the radio. Connect the dummy load to the wattmeter.
2. Select a calibration range. Enter a frequency in that range.
3. Set the radio to simplex FM at that frequency. Select **Start measurements**.
4. Select **Prepare FM test**. Wait for the ready message.
5. Within 30 seconds, press and hold the push-to-talk (PTT) button. Read the wattmeter when the value is steady.
6. Release PTT. Enter the value in watts. Select **Record reading**.
7. To measure again, select **Prepare FM test** again. To accept the result, select **Use this reading**.
8. Review the power values. Select **Store calibration** to save the profile for this range.

The test value applies to the first transmission only. The next transmission uses the radio's usual power setting.
Prepare a new test for each measurement.

Aim for 1 W on **L** and 5 W on **H**, within your radio's limit. **M** aims halfway between your measured **L** and
**H** in watts. For **-L**, seek the lowest reliable output. **H+** uses the highest verified drive. It can be the same
as **H**. If you use a hotspot, the review screen lets you test **-L** in simplex DMR before you save.

The radio uses the measured drive at your calibration frequency. It estimates drive at other frequencies in
the same range from its factory data. Measure power at the frequencies you use. A saved profile takes priority
over the power table in that range. **Remove calibration** clears the selected profile.
**Back to factory** in the power table clears all profiles and power table changes.

#### Radios with factory frequency points

1. Connect the wattmeter to the radio. Connect the dummy load to the wattmeter.
2. Select a band, a factory frequency, and a factory power row.
3. Set the radio to simplex FM at the selected frequency. Select a power level that uses that row.
4. Adjust the drive. Select **Review changes**. Select **Store in radio**.
5. Press and hold PTT. Read the wattmeter when the value is steady. Release PTT.
6. Adjust the drive again if necessary. To restore a row at this frequency, select **Use factory drive**. Review and
   store the change.

The drive stays in use after measurement. A percentage of factory drive does not specify a percentage of RF power.
Use the wattmeter to check output at the frequencies and power levels you use.

### Edit the power table

In **Guided calibration**, select **Advanced power table**.

1. Select the band. Write your values in the boxes.
2. Click **Review changes**. Read the list of changes.
3. Click **Store in radio**.
4. Use a wattmeter and dummy load to measure the output at each power level after a change.

The table has a row for each factory power row and a column for each frequency. Each box shows your value. The
factory value is below the box. An empty box uses the factory value. Each row has the name of its power level and
the factory name, for example **L (5 W)**. A factory name does not tell you the power of the row.

Some radios show **Radio power levels** above **Factory calibration rows**. An entry in the upper group sets that
level's drive directly. For a blank box the radio calculates the drive from its calibration and any row overrides
in the lower group. The radio checks the order of the power levels before it stores changes.

The values are drive steps, not watts. One step does not give the same change in power on each band or on each row.
For example, the row with the name H (25 W) can give 20 W on one band and 15 W on the other band. A decrease of 8 steps can
decrease the power by 20 % on one band and by 33 % on the other band. Measure the power after each change.

| Rule | Result |
|---|---|
| A value outside the range of the band | The page does not let you store it. The range is above the table. |
| At a frequency, a row that is not higher than the row above it | The page does not let you store it. |
| At a frequency, a value in the first row that is less than the minimum of that row | The power level of that row does not transmit at that frequency. The page does not let you store it. The minimum is above the table. |
| A factory value that does not obey a rule | The radio does not store a change to that band. Write a correct value in that box. |
| The radio finds a problem with your values when it starts | The radio uses the factory values for that band. The band shows **Ignored**. |

The page checks the values as the radio uses them: your value, or the factory value where the box is empty. It
shows each box with a problem in red. Below the table, it tells you the problem in each box and the values that you
can write in it. **Review changes** stays off while a band that you changed has a problem.

**Set row** scales one row by a percentage of its factory drive steps. If the band has only one editable row, the
**Factory drive (%)** slider does this for that row. Click **Apply** to fill the frequency boxes. You can then
edit each box. The percentage sets the drive and the measured watts can change by a different amount.
**Use factory values for this band** empties all of the boxes of the band.

The radio calculates the drive of each power level from the rows. **Drive of each power level now** shows these
values. They show the values in use now, not the values in the table. A level that cannot transmit at a frequency
shows **does not transmit**.

On some radios, the lowest power levels have a fixed drive. Your values do not change these levels. The page shows
these levels as **Fixed**, and gives their numbers above the table.

On some radios, a band has rows that no power level uses. A value in such a row does not change the power, so the
radio does not accept it. The page shows these rows in gray with **not used**, and their boxes are off. The rows above
and below such a row must still go up. A value that you load from a file into such a row shows as a problem. Empty
that box.

The {{boards/dm32}} and {{boards/dm36}} use the factory **Low**, **Mid**, and **High** drives on both bands.
These are **L**, **M**, and **H**. **-L** follows **L** and **H+** follows **H** until you set a value.
The letters do not specify watts.

You can set a value for any of the five levels or any of the three calibration rows at each frequency. Use a
wattmeter and dummy load to check the output after a change.

To remove all of your values, click **Back to factory** and then **Back to factory** again. The radio then uses its
factory values on all bands. The radio does not store a change while it transmits.

### Keep your values in a file

You can keep a copy of the power table in a file on your computer. Then you can put the table back after a
firmware update or after **Back to factory**. Guided calibration profiles stay in the radio and are separate from
the table file.

1. Open **Power tuning…** and accept the warnings. If guided calibration opens, select **Advanced power table**.
2. Below the table, click **Save to file**. The file has the values that are in the radio now, and the factory values
   of the radio. It does not have changes that you did not store.

To put the values back:

1. Open **Power tuning…** and accept the warnings. If guided calibration opens, select **Advanced power table**.
2. Click **Load from file…** and select the file. The values go into the boxes only. The radio does not get them yet.
3. Click **Review changes**, then **Store in radio**.
4. Measure the power on each level that changed.

| The file | Result |
|---|---|
| Is for a different type of radio | The page does not load it. |
| Has a different number of rows, or bands or frequencies that are not the same as the radio | The page does not load it. |
| Has factory values that are not the factory values of this radio | The page shows a warning first. Click **Cancel**, or **Load anyway** to put the values in the boxes. |
| Has a value outside the range | The page shows the value and an error. You cannot store it. |

**WARNING:** Each radio has its own factory values. Values from a different radio can give too much power and cause
damage. If you load them, measure each level with a wattmeter and a dummy load. Do this before you use the radio on the
air.

The page does not write the factory values from a file to the radio. Only your own values go to the radio.

## Set the keys
<!-- requires: KEY_ASSIGN -->
<!-- spec: docs/spec/ui.md#31-key-assignment -->

The **Keys** section of the **Radio** tab is the same as Settings > Keys on the radio. It shows the function of each
key for a short push and for a long push. **Default** keeps the usual function of the key.

1. Click **Read from Radio**.
2. Open the **Radio** tab and go to **Keys**.
3. For each key to change, select a function for a short push or a long push.
4. Click **Write to Radio**. Make sure that **Key mappings** is selected. The page shows each key that the write
   changes, with its old and new function.
5. Make sure that the list is correct, then click **Write to Radio** again.

Each radio has its own keys. The table shows the keys of the radio that you connected. With no radio connected, it
shows the keys of the radio in **Made for**, or of the radio that you select above the table.

A list shows only the functions that the firmware of that radio has. An older firmware has fewer functions.

| You see | What it tells you |
|---|---|
| **(on Home)** after a key | The key does the function on the Home screen only. On other screens, it does its usual function. |
| "(not on this radio)" | The channel file has a function that this radio does not have. The radio uses **Default** for that key. Select a different function to remove the message. |

To set all keys back to **Default**, click **All keys to Default**. A change that you make on the radio in Settings >
Keys is in the channel file too. The next read shows it.

## CSV files

The **Codeplug** page opens and saves CSV files: one file for each table. For example, `channels.csv` and
`contacts.csv`. Records refer to each other by name.

An import deletes rows absent from the file. Rows the file names keep any values from columns it omits.
The editor sets a new channel to receive-only if its TX frequency is absent, blank, or invalid. The import report
lists each affected row. For a new simplex channel that should transmit, enter its RX frequency in **TX Frequency (MHz)** as well.
CSV files do not contain systems or keys.

For conventional P25, **RX NAC** and **TX NAC** hold the receive and transmit codes. Use hexadecimal digits.
If **TX NAC** is blank, the editor keeps a separate TX code. A TX code that uses the default follows the RX code.
To transmit on a receive-only P25 channel, set **RX Only** to **No** and supply a valid **TX Frequency (MHz)**.

If P25 encryption is necessary on a channel, the editor exports its CSV row as receive-only.
Save a **codeplug file** to keep the encryption requirement.

## CHIRP files

The **Codeplug** page opens a CHIRP CSV file with **Open File**. If the radio has channels, select one of two
methods:

| Method | Result |
|---|---|
| **Add to the codeplug** (default) | The channels, zones and contacts stay. The new channels go after the last channel, in a new zone with the name of the file. |
| **Replace channels and zones** | The page deletes the channels and zones. The new channels go in their place. The contacts stay. |

A CHIRP file contains only FM settings. The page uses only the FM and NFM rows. A list shows each row that the page
does not use, by row number. DMR, DN, P25 and NXDN rows are in that list: add them manually.

The radio holds 1024 channels and 68 zones. The list also shows the rows that do not fit. **Undo** removes all of the import.

To save the FM channels for CHIRP, click **Save** and then **CHIRP channel list (.csv)**. The file does not contain
DMR, P25, NXDN, YSF or M17 channels.

## qdmr YAML files
<!-- spec: docs/spec/qdmr-yaml.md -->

The **Codeplug** page opens and saves the YAML files of qdmr.

An import replaces all of the channels, zones, contacts, RX group lists and APRS configurations on the page. To keep
a copy, save a file before you open the qdmr file. **Undo** removes all of the import.

- To open a file, click **Open File** and select a `.yaml` or `.yml` file.
- To save a file, click **Save** and then **qdmr YAML (.yaml)**.

The page writes the file in the format of qdmr 0.15.1. The page also opens files of other qdmr versions. If the
file is not a qdmr file, the page shows an error and does not change the data.

The import also sets the DMR ID, the radio name, the boot text and the DMR hang times from the file. The VFOs keep
their frequencies, but lose their contacts, RX group lists and APRS configurations.

The page saves P25, NXDN, YSF and M17 channels as FM channels. Their mode and their systems go in a
`radioFoundry` block. Open the file on the page again, and these channels return. If you save the file in qdmr,
these channels become FM channels, because qdmr does not keep the block.

If the page changes a part of the file or does not use it, a list shows it.

### Open a file

The radio holds 1024 channels, 1024 contacts, 76 RX group lists, 63 DTMF contacts, 68 zones and 8 APRS
configurations.

| In the file | Result |
|---|---|
| A channel that is not FM or DMR, or has no valid frequency | The page does not use the channel. |
| A sub-tone that is not CTCSS or DCS | The page uses the channel without the tone. |
| A channel with the TX timeout off | The channel uses the TX timeout of the radio. Set it in **Settings > Talk & listen > TX timeout**. |
| A name that is too long | The page shortens the name. A channel, zone or contact name has up to 16 characters. The radio name and an APRS name have up to 8 characters. An APRS comment has up to 23 characters. |
| A radio ID that is not a DMR ID | The page does not use the ID. |
| A contact that is not a DMR or DTMF contact | The page does not use the contact. |
| A zone with channels in list A and list B | The page makes two zones: "*name* A" and "*name* B". |
| A zone with more than 80 channels | The page keeps the first 80 channels. |
| An RX group list with more than 32 contacts | The page keeps the first 32 contacts. |
| More rows than the radio holds | The list shows the number of rows that do not fit. |
| An APRS path with more than two entries | The page keeps the first two entries. |
| A qdmr APRS icon that the radio does not have | The page uses the car symbol. |
| APRS beacon periods | The page does not use them. Set the period on the radio. |
| DMR position reports, scan lists, roaming channels and zones, encryption keys | The page does not use them. The radio scans zones. |

### Save a file

| On the page | Result in the file |
|---|---|
| A channel location | A 6-character grid locator. The accuracy is about 5 km. |
| The 1750 Hz tone burst | The file does not contain it. |
| A power level that qdmr does not name | The default power of the radio. |
| The keys of a system | The file does not contain keys. If you open the file on a page that has the same system, the system keeps its keys. If not, add the keys again. |
| The fixed positions of APRS configurations | Only the first fixed position. When you open the file, all of the APRS configurations use that position. |
| The APRS call sign | The first 6 letters and digits of the radio name. If the radio name has no letters or digits, the file uses N0CALL. |
| An APRS frequency with no FM channel on that frequency | No APRS channel for that configuration. |
| An APRS symbol with no qdmr icon | No icon for that configuration. |
| The silent beacon and position ambiguity of APRS | The file does not contain them. |

## Write the radio with qdmr
<!-- requires: CPS_OPENFW -->

qdmr can read and write the channels of a Crucible radio. After a write from qdmr, the radio starts again.

## DMR ID database
<!-- requires: IDDB_COMPACT -->

The DMR ID database gives names to the DMR IDs of callers. On the **Codeplug** page, open **Caller ID**.

1. Download `user.csv` from RadioID.
2. Open the file on the page.
3. Select the regions, the prefixes or an ID range.
4. Click **Write ID Database**.

The radio keeps the database in a compact format. Thus the same space holds about two times the names. If the
database is too large, the page shows **Cut to Fit**.

The DMR ID database has priority over the NXDN callsigns, which use the same area. If a larger DMR ID database leaves
less space for them, the page asks you first ([NXDN](nxdn.md)).
