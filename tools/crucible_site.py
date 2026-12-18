#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 David Behnke
"""Build Crucible's flasher page: one static folder for tinker.wc8mi.net/crucible/ (CRUCIBLE.md, "Flasher page").

  python3 tools/crucible_site.py [--out build/crucible-site] [--package ZIP ...] [--no-github]

It builds the shared site (site/build.py), keeps its flasher page and the files that page loads, gives it Crucible's
shell and look (site/crucible/), and turns on its two Crucible switches: updates come from prebuilt releases
(releases/index.json, release-index/1) and nothing is reported to RadioFoundry's services. The releases are
wc8mi/crucible's GitHub releases (through the gh CLI: the repository may be private) and any --package ZIP, each
checked against its .zip.sha256 sidecar and its SHA256SUMS before a byte is copied. Only crucible.toml's radios are
offered. Run it with site/requirements.txt available, as site/build.py says (uv run --with-requirements ...).
"""
import argparse
import datetime
import hashlib
import html
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
import urllib.parse
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import boards  # noqa: E402
import crucible  # noqa: E402
import crucible_testlinks as testlinks  # noqa: E402
import voice_pack  # noqa: E402

FORMAT = 'release-index/1'
SAFE = re.compile(r'^[A-Za-z0-9._-]+$')

# The single-cut mark (docs/crucible/brand/mark-single-cut.svg) drawn in the band's iron
MARK = ('<svg viewBox="0 0 70 80" aria-hidden="true" focusable="false"><path fill="currentColor" fill-rule="evenodd" '
        'd="M9 0H22V18H55Q65 18 65 28V34H70V47H65V70Q65 80 55 80H14Q4 80 4 70V49H0V35H4V26Q4 21 9 19Z M15 44H25Q23 36 '
        '38 26Q36 33 42 36Q47 38 46 44H55L49 65Q47 70 41 70H29Q22 70 20 64Z"/></svg>')
# Light and dark: a disc half filled
THEME_ICON = ('<svg viewBox="0 0 20 20" aria-hidden="true" focusable="false"><circle cx="10" cy="10" r="7.5" fill="none" '
              'stroke="currentColor" stroke-width="1.8"/><path d="M10 2.5a7.5 7.5 0 0 1 0 15z" fill="currentColor"/></svg>')

# The update page's words in ASD-STE100 (ADR 001, "Words"): one term for one thing, imperative steps, CAUTION and
# STOP alerts. They replace the shared page's English after RadioFoundry is renamed; each key must be in the shared
# catalog with the same {placeholders} (self_test)
WORDS = {
    'flash.release.title': 'Your radio',
    'flash.release.lead': 'The installer reads the radio and finds the correct update.',
    'flash.release.first_install': 'Use this page for a radio with Crucible or RadioFoundry. For a radio with the manufacturer\'s firmware, use Install.',
    'flash.release.running': 'On the radio now',
    'flash.release.choose': 'Select a version',
    'flash.release.installed': 'On your radio',
    'flash.release.test': 'Test release',
    'flash.release.notes': 'What changes in {name}',
    'flash.release.older_title': 'CAUTION: This version is older than the firmware on your radio.',
    'flash.release.older_text': 'Make a backup first. An older version can erase settings from a newer version. It can also make AES transmit keys unusable.',
    'flash.release.older_ok': 'I have a backup and I accept the risk',
    'flash.release.older_first': 'Select the checkbox for the older version first.',
    'flash.release.unknown_age': 'The radio does not show the date of its firmware. The installer cannot tell if this version is older.',
    'flash.release.none': 'STOP: No version is available for the {radio}.',
    'flash.release.show_tests': 'Show test releases',
    'flash.release.show_tests_text': 'Test releases have less testing.',
    'flash.release.loading': 'Wait',
    'flash.release.go': 'Update to {name}',
    'flash.release.reinstall': 'Update again',
    'flash.release.missing': 'STOP: The firmware file is not on this site (HTTP {status}).',
    'flash.release.bootloader': 'This radio cannot get the update through the cable now. Do the steps below to put the radio in update mode.',
    'flash.update.step_on': 'Set the radio to ON. Do not hold a key.',
    'flash.update.step_cable': 'Connect the programming cable to the radio and to the computer.',
    'flash.update.step_choose': 'Click Connect and select the radio in the list.',
    'flash.update.first_install': 'Radio with the manufacturer\'s firmware?',
    'flash.update.to_install': 'Go to Install',
    'flash.update.not_rfoundry': 'STOP: The radio does not have Crucible or RadioFoundry. You cannot update it. Use Install.',
    'flash.update.backup': 'Make a backup first',
    'flash.update.backup_text': 'Optional. An update keeps the channels, settings, calibration and voice codec.',
    'flash.write.bootloader_title': 'Put the radio in update mode',
    'flash.write.then_connect': 'Click Connect.',
    'flash.write.found': 'The radio is in update mode.',
    'flash.write.writing': 'Do not disconnect the cable',
    'flash.write.finished': 'The update is complete. The radio starts again.',
    'flash.write.failed': 'STOP: The update stopped ({error}). Put the radio in update mode and do the update again.',
    'flash.write.unexpected': 'STOP: The radio reports “{what}”. This is not the radio you selected.',
    'flash.done.title': 'Check the radio',
    'flash.done.lead': 'When the radio shows its screen again, click Check the radio.',
    'flash.done.lead_noscreen': 'When the radio starts again, click Check the radio.',
    'flash.done.check': 'Check the radio',
    # The Check step: the check, the backup after the install and the channel transfer. No "codeplug", "stock" or
    # Codeplug Editor (the Crucible site has no editor)
    'flash.done.pick_port': 'The radio now has Crucible. The browser shows it as a new device. Click Check the radio '
                            'again and select {radio} in the list. If the list is empty, wait until the radio starts.',
    'flash.done.no_codec': "STOP: The radio has no voice codec. DMR voice is not available. FM operates. Go back to "
                           "Firmware file and select the manufacturer's firmware file.",
    'flash.backup.title_after': 'Make a backup of the radio',
    'flash.backup.after_lead': 'The radio has its original channels and calibration. Make a backup of them now.',
    'flash.backup.after_channels': 'After the backup, the installer changes your channels, zones and contacts for '
                                   'Crucible and writes them to the radio. The backup keeps the original channels.',
    'flash.backup.opt.all_text': 'Firmware, voice codec, calibration, channels and all other data in the memory chip.',
    'flash.backup.opt.firmware_text': 'The firmware, the voice codec and the factory calibration.',
    'flash.backup.opt.codeplug': 'Channels and calibration',
    'flash.backup.opt.codeplug_text': 'Channels, contacts, zones, settings and the factory calibration.',
    'flash.backup.opt.calibration_text': 'Only the factory calibration. This is the tuning data of the radio.',
    'flash.backup.run': 'Make the backup',
    'flash.backup.saved': 'The backup is saved as “{name}” ({size} KB). Keep it in a safe place.',
    'flash.nav.finish_no_backup': 'Finish without a backup',
    'flash.storage.preparing': 'The radio prepares its settings area. The backup has the data of the previous firmware.',
    'flash.storage.done': 'The settings area is ready. The radio keeps its settings and accepts channels.',
    'flash.storage.failed': 'STOP: The radio did not prepare its settings area. It does not keep settings or accept '
                            'channels. Open the Codeplug Editor and select Write to Radio. It prepares the radio.',
    'flash.storage.claim.title': 'Prepare the settings area of the radio',
    'flash.storage.claim.lead': 'The settings area of the radio has data from the previous firmware. Until you prepare '
                                'it, the radio does not keep settings. Each channel or zone change on the radio shows '
                                '"Storage not set up".',
    'flash.storage.claim.erases': 'CAUTION: The preparation erases that data. To keep a copy, make a backup of all data '
                                  'first. The backup is the only copy.',
    'flash.storage.claim.backup_first': 'Make a backup first',
    'flash.storage.claim.skip_backup': 'Erase without a backup',
    'flash.storage.claim.not_now': 'Not now',
    'flash.storage.claim.later': 'The settings area did not change. Changes on the radio fail until you prepare it. '
                                 'Update the radio again, or write to the radio from the Codeplug Editor.',
    'flash.storage.claim.backed_up': 'The backup is saved. Prepare the settings area now. This erases the data of the '
                                     'previous firmware on the radio.',
    'flash.storage.claim.run': 'Prepare the settings area',
    'flash.storage.claim.working': 'Wait',
    'flash.storage.claim.working_text': 'The radio prepares its settings area. This takes some seconds.',
    'flash.storage.claim.retry': 'Try again',
    'flash.nav.finish_no_channels': 'Finish without channels',
    'report.something_wrong': 'Is there a problem?',
    # Troubleshooting's reassurance: the shared words promise every radio a way back, but no one has confirmed one on
    # each radio (help/index.html, Recovery by radio: Not confirmed)
    'flash.help.calm_title': 'Update mode stays available.',
    'flash.help.calm_text': 'The installer does not change the part of the radio that runs update mode. From update '
                            'mode, the installer can usually write Crucible, your backup or the original firmware. '
                            'Recovery and support, in the Help menu, gives the limits of your radio.',
    # Report a Problem saves a file only (data-reporting="off"): the shared words say it never holds firmware files or
    # backups, but the dialog offers them, selected, and the saved file holds each one left selected (report.js bundle)
    'report.text': 'The report is a .zip file on your computer. It contains the steps of this page, the errors and the '
                   'details of your browser. It also contains each file that you select below.',
    'report.attach_note': 'A backup, a firmware file and the firmware of the radio contain the voice codec of the '
                          'manufacturer. A backup also contains your channels and contacts. Clear each file before you '
                          'share the report in public.',
    'flash.channels.reading': 'Reading the channels',
    'flash.channels.writing': 'Writing the channels',
    'flash.channels.done': 'Your channels are on the radio: {counts}.',
    'flash.channels.found': 'The radio has your channels from the manufacturer\'s firmware: {counts}. The installer can '
                            'change them for Crucible and write them to the radio.',
    'flash.channels.no_backup': 'CAUTION: You do not have a backup of your channels. If the write stops, you cannot '
                                'restore them.',
    'flash.channels.go': 'Write the channels',
    'flash.channels.none': 'The radio has no channels to write.',
    'flash.channels.no_storage': 'The memory chip of this radio is too small for Crucible channels. The installer did '
                                 'not write them.',
    'flash.channels.read_failed': 'The installer cannot read the channels. Crucible operates without them. The backup '
                                  'has your channels.',
    'flash.channels.convert_failed': 'The installer cannot change the channels for Crucible. Crucible operates without '
                                     'them. The backup has your channels.',
    'flash.channels.write_failed': 'STOP: The channel write stopped. Crucible operates without channels. The backup has '
                                   'your channels. Report the problem.',
    'flash.channels.check_failed': 'STOP: The radio did not accept the channels. It expected {want} and has {have}. The '
                                   'backup has your channels. Report the problem.',
    'flash.channels.read_failed_no_backup': 'The installer cannot read the channels. Crucible operates without them. '
                                            'The channels are still in the radio. Make a backup to keep them.',
    'flash.channels.convert_failed_no_backup': 'The installer cannot change the channels for Crucible. Crucible '
                                               'operates without them. Make a backup to keep them.',
    'flash.channels.write_failed_no_backup': 'STOP: The channel write stopped. Part of your channels can be lost. '
                                             'Report the problem.',
    'flash.channels.check_failed_no_backup': 'STOP: The radio did not accept the channels. It expected {want} and has '
                                             '{have}. Report the problem.',
    'flash.c7.channels.replace': 'The radio has Crucible channels: {have}. The original channels ({want}) replace them.',
    'flash.c7.channels.keep': 'Keep these channels',
    'flash.c7.channels.go': 'Write the original channels',
    'flash.c7.channels.failed': 'STOP: The channel write stopped. The original channels are on the radio. They did not '
                                'change.',
    'flash.c7.channels.check_failed': 'STOP: The radio did not accept the channels. It expected {want} and has {have}. '
                                      'The original channels are on the radio. Report the problem.',
    'flash.c7.check.title': 'Back up and check the radio',
    'flash.c7.check.run': 'Back up and check',
    'flash.done.ready': 'Crucible operates. DMR voice is available.',
    'flash.step.update': 'Find',
    'flash.step.write': 'Update',
    'flash.step.done': 'Check',
    'flash.step.c7_done': 'Check',
    'flash.f4.title': 'Update',
    'flash.f4.go': 'Update',
    'flash.c7.write.title': 'Update',
    'flash.c7.write.go': 'Update',
    'flash.stay_on_page': 'CAUTION: Keep this page open and the computer screen on until this step is complete.',
    'flash.start_over': 'Start again',
    'flash.step.check': 'Backup',
    'flash.codec.title': 'Firmware file',
    'flash.codec.lead': "Crucible uses the voice codec from the manufacturer's firmware file. The file stays on your computer.",
    'flash.codec.action_title': "Select the manufacturer's firmware file",
    'flash.codec.stock_title': "The manufacturer's firmware file",
    'flash.codec.stock_pick': 'Select the file',
    'flash.codec.ready_title': 'The installer accepts this file',
    'flash.codec.mode.merge': "Use the voice codec from the manufacturer's firmware file",
    'flash.codec.why.unverified_stock': 'the radio cannot show its voice codec',
    'flash.codec.need_key': 'The installer uses this file to open update mode.',
    'flash.codec.need_codec': 'Crucible uses the voice codec from this file.',
    'flash.codec.stock_files': 'Files the installer accepts: {files}.',
    'flash.codec.key_saved': 'This browser keeps the update key of the radio.',
    'flash.codec.image': 'Crucible: {what}, {size} bytes.',
    'flash.codec.why_not.unknown': "The installer cannot read the voice codec of a radio with the manufacturer's firmware.",
    'flash.codec.or_connect': 'If the radio has Crucible or RadioFoundry, use Update.',
    'flash.write.title': 'Install',
    'flash.write.go': 'Install',
    # backup and restore (update.html#backup, #restore): "make a backup", never "back up"; the installer, not the
    # programming utility; Channels, not the Codeplug Editor
    'flash.task.backup': 'Make a backup',
    'flash.task.backup.text': 'Save the firmware, channels, settings and calibration in a file.',
    'flash.task.restore.text': 'Put a backup file back on a radio.',
    'flash.step.backup': 'Backup',
    'flash.step.bundle': 'Backup file',
    'flash.backup.task_title': 'Make a backup of a {name}',
    'flash.backup.task_lead': 'Connect the radio and set it to ON. The radio must have Crucible or RadioFoundry.',
    'flash.backup.title_before': 'Make a backup before the install',
    'flash.backup.no_security': 'The installer cannot read the factory calibration of this radio (the security '
                                'registers of its SPI memory). The backup does not include it.',
    'flash.backup.from.stock_text': "The manufacturer's firmware. The installer cannot make a backup of it yet.",
    'flash.backup.from.openfw_text': 'All data, read through the programming connection of that firmware. The radio '
                                     'does not change.',
    'flash.backup.from.unknown_text': 'Other firmware, or you do not know the firmware on the radio.',
    'flash.backup.add_stock': "Add my manufacturer's firmware file to the backup. You need it to restore the "
                              "manufacturer's firmware.",
    'flash.backup.stock_none': "The installer cannot make a backup of a radio with the manufacturer's firmware. Use "
                               'Install. The install makes a backup immediately after it writes Crucible.',
    'flash.restore.lead': 'Select the .zip file that the installer saved when it made the backup.',
    'flash.restore.lead_or_file': 'Select the .zip file that the installer saved when it made the backup. Without a '
                                  "backup, select the original firmware file of the {radio} (.bin, or the "
                                  "manufacturer's .zip). Any version for this radio is correct.",
    'flash.restore.pick_or_file': 'Backup file (.zip) or original firmware file',
    'flash.restore.err.part': '{file} is one of the files in a backup, not the backup. Select the .zip file of the '
                              "backup. Its name is the radio's model, _Backup_ and the date.",
    'flash.restore.err.parts': 'This .zip has files from a backup, but not its backup.json. A restore needs that file. '
                               'Select the .zip file as the installer saved it.',
    'flash.restore.err.codeplug': '{file} is a channel file, not a backup. To write it to the radio, open it in '
                                  'Channels.',
    'flash.restore.err.firmware': '{file} is the original firmware of the {radio}, not a backup. Without a backup, use '
                                  'Troubleshooting to put the original firmware back.',
    'flash.restore.err.other': "{file} is not a backup from the installer. A backup is a .zip file with the radio's "
                               'model, _Backup_ and the date in its name. It is in your downloads folder.',
    'flash.restore.to_rfoundry_text': 'The firmware and voice codec from the backup, then the channels and settings.',
    'flash.restore.to_stock_text': "The manufacturer's firmware from your firmware file, with the voice codec.",
    'flash.restore.stock_needed': "Select the manufacturer's firmware file. It has the original firmware and the key "
                                  'for update mode. Any version for this radio is correct.',
    'flash.restore.to_codeplug_text': 'The channels, contacts and settings from the backup. The firmware does not '
                                      'change.',
    'flash.restore.to_openfw_text': 'The other open firmware that the radio had before Crucible or RadioFoundry, from the backup.',
    'flash.restore.fw_before': 'Earlier firmware',
    'flash.restore.done_fw': 'The radio starts again with the firmware from the backup. The backup has no channels or '
                             'settings, so they do not change.',
    'flash.restore.done_fw_only': 'The radio starts again with the firmware from the backup.',
    'flash.restore.done_stock': 'The radio starts again with its original firmware.',
    'flash.restore.done_openfw': 'The radio starts again with its earlier firmware. The installer did not write '
                                 "the channels and settings. If they are missing, write them with that firmware's "
                                 'programming software.',
    'flash.restore.codeplug_not_rfoundry': 'The channels in the backup use the layout of the original firmware. The '
                                           'installer does not write them to the radio. To use them with Crucible, '
                                           'open the backup file in Channels.',
    'flash.restore.codeplug_lead': 'When the radio starts again, connect it. The installer compares the channels and '
                                   'settings with the backup. Then it writes the differences.',
    # Windows "Access denied": Zadig alone may not replace the manufacturer's driver (field report, 2026-12-02). The
    # docs section has the full steps (site/crucible/docs/update.md, "Windows: the update mode driver")
    'flash.win.step2': 'Put the radio in update mode and connect it. In Device Manager, uninstall Digital Radio in USB '
                       'mode. Select "Delete the driver software for this device". Then connect the radio again.',
    'flash.err.usb_busy': "The radio's USB connection is in use or not permitted. Close other programs that use the "
                          'radio, then try again. On Windows, update mode must have the WinUSB driver. Refer to Docs, '
                          '"Windows: the update mode driver". On Linux, your user must have access to the USB device.',
}

# Each radio's own words (site/crucible/radios/<id>/, the radio's place: check_generic): update-mode.toml, the steps
# that put it in update mode, which replace the shared ones (radios.json flash.bootloader); install.toml, its install card
RADIO_WORDS = ROOT / 'site' / 'crucible' / 'radios'


def update_mode():
    return modes_in(RADIO_WORDS)


def modes_in(folder):
    return {f.parent.name: tomllib.loads(f.read_text())['steps'] for f in sorted(Path(folder).glob('*/update-mode.toml'))}


# The install card (ADR 001, decision 4, revision 2): a first install from the manufacturer's firmware as one numbered
# list on the shared install steps (data-card). Every radio in crucible.toml [radios] gets one, built from its
# install.toml and update-mode.toml; a radio without them fails the build. The shared steps a backend runs come from
# its source (backend_steps), in their order; "now" is answered by the card ("stock"). Words as WORDS
SAVE_CPS = {
    'id': 'save', 'title': 'Save your channels', 'kind': 'checklist', 'result': 'Saved',
    'lead': 'Save your channels in a file before the install. Crucible changes the channel memory of the radio.',
    'do': ['Set the radio to ON.', 'Connect the radio to the computer with the programming cable.', 'Open the CPS.',
           'In the CPS, click Read. The CPS copies the channels from the radio.', 'Save the file on your computer.'],
    'confirm': 'I saved my channels in a file.',
    'alt': {'summary': 'I do not have the CPS', 'result': 'Not saved', 'confirm': 'I continue without a channel file.',
            'caution': 'CAUTION: Without a channel file, you cannot restore your channels. You must enter them again.'},
}
CPS_NEED = {'text': "The manufacturer's programming software (CPS)",
            'note': 'The installer asks you to save your channels with the CPS. Most CPS programs operate only on '
                    'Windows.'}
# What can go wrong, and the repair, shown before the first step (an idea from another web flasher, ADR 001
# revision 2): every radio, then the radio's own (install.toml problems), then the way back to the manufacturer's firmware of its backend
PROBLEMS = [
    {'text': 'The install stops before it is complete.',
     'note': 'Click Troubleshooting under the error. Put the radio in update mode and do the install again. '
             'The installer does not change update mode.'},
    {'text': 'The radio does not start after the install.',
     'note': 'Put the radio in update mode with the steps below. Then open this page and do the install again.'},
    {'text': 'DMR voice is not available after the install.',
     'note': "The installer did not get the voice codec. Do the install again with the manufacturer's firmware file."},
]
GO_BACK = {
    'anyroad-dfu': {'text': "You want the manufacturer's firmware again.",
                    'note': "Put the radio in update mode. Then write the manufacturer's firmware file with the "
                            "manufacturer's update tool. Your channel file puts back your channels."},
    'c7000-stub': {'text': "You want the manufacturer's firmware again.",
                   'note': 'Keep the backup that the installer makes. Troubleshooting writes it back to the radio. '
                           'Your channel file puts back your channels.'},
    'anytone-update': {'text': "You want the manufacturer's firmware again.",
                       'note': "Put the radio in update mode. Then use Restore on this page with the manufacturer's "
                               "firmware file. Your channel file puts back your channels."},
}
STEP_TITLES = {'radio': 'Radio', 'build': 'Version', 'codec': 'Firmware file', 'at_channels': 'Channels', 'connect': 'Update mode',
               'check': 'Backup', 'write': 'Install', 'done': 'Check'}
# a shared step's fixed result shows whatever the step did: only results no route can skip (the HR_C7000 check step
# takes no backup on the factory update-mode route, so it says Checked, not Saved)
STEP_RESULTS = {'write': 'Installed', 'check': 'Checked'}
CARD_PAGE = {'install': {'title': 'Install Crucible',
                         'lead': "Install Crucible on a radio with the manufacturer's firmware."},
             'update': {'title': 'Update Crucible',
                        'lead': 'Your voice codec, channels and settings stay on the radio.'},
             'backup': {'title': 'Make a backup',
                        'lead': 'Save the firmware, channels, settings and calibration of the radio in a file.'},
             'restore': {'title': 'Restore',
                         'lead': 'Put a backup file back on the radio.'},
             'help': {'title': 'Troubleshooting',
                      'lead': 'Select the problem. The installer shows the recovery for your radio.'}}


def backend_steps(js=ROOT / 'site' / 'static' / 'js' / 'flasher'):
    """{backend id: its install steps} as the shared flasher's sources list them: app.js STEPS.install (the AnyRoad
    DFU radios), c7000ui.js INSTALL (the HR_C7000 radios), anytoneui.js INSTALL (the AnyTone update mode radios)."""
    def js_list(path, pattern):
        m = re.search(pattern, path.read_text())
        if not m:
            raise SiteError(f'{path.name}: its install steps moved (the shared flasher changed?)')
        return re.findall(r'"([a-z_]+)"', m.group(1))
    return {'anyroad-dfu': js_list(js / 'app.js', r'const STEPS = \{\n\tinstall: \[([^\]]*)\]'),
            'c7000-stub': js_list(js / 'c7000ui.js', r'const INSTALL = \[([^\]]*)\]'),
            'anytone-update': js_list(js / 'anytoneui.js', r'export const INSTALL = \[([^\]]*)\]')}


def radio_card(rid, backend, shared, words, mode):
    """One radio's card: its shared steps with the card's own between Version and the first step on the radio."""
    if backend not in shared or backend not in GO_BACK:
        raise SiteError(f'install card {rid}: no install steps for its backend {backend!r}')
    if not mode:
        raise SiteError(f'install card {rid}: no update-mode steps (site/crucible/radios/{rid}/update-mode.toml)')
    unknown = set(words) - {'version_notice', 'need', 'problems'}
    if unknown or not words.get('need'):
        raise SiteError(f'install card {rid}: install.toml needs "need", knows version_notice and problems '
                        f'(has {sorted(words)})')
    ids = [x for x in shared[backend] if x != 'now']
    if ids[:2] != ['radio', 'build'] or ids[-2:] != ['write', 'done']:
        raise SiteError(f'install card {rid}: {backend} install steps {ids} (the shared flasher changed?)')
    def step(x):
        out = {'id': x, 'title': STEP_TITLES[x]}
        if x in STEP_RESULTS:
            out['result'] = STEP_RESULTS[x]
        if x == 'build' and words.get('version_notice'):
            out['notice'] = words['version_notice']
        return out
    need = {'id': 'need', 'title': 'Things you need', 'kind': 'checklist', 'result': 'Ready',
            'lead': 'Get these items before you start.', 'items': [dict(i) for i in words['need']] + [CPS_NEED]}
    problems = {'id': 'problems', 'title': 'If a problem occurs', 'kind': 'checklist', 'result': 'Read',
                'lead': 'Read the problems and their repairs before you start. The numbered steps put the radio in '
                        'update mode.',
                'items': PROBLEMS + [dict(i) for i in words.get('problems', [])] + [GO_BACK[backend]],
                'do': list(mode), 'confirm': 'I know what to do if a problem occurs.'}
    steps = [step('radio'), step('build'), need, problems, SAVE_CPS] + [step(x) for x in ids[2:]]
    return {'now': 'stock', 'steps': steps}


def install_card(boards, radios, shared=None, words_dir=RADIO_WORDS):
    """The card for every offered radio (crucible.toml [radios]): boards the board ids, radios radios.json's entries."""
    shared = shared or backend_steps()
    modes = modes_in(words_dir)
    by_board = {r.get('flash', {}).get('board') or r['id']: r for r in radios}
    card = {'page': CARD_PAGE, 'count': 'Step {n} of {total}',
            'start': {'steps': [{'id': 'radio', 'title': 'Radio'}, {'id': 'build', 'title': 'Version'},
                                {'id': 'need', 'title': 'Things you need'},
                                {'id': 'problems', 'title': 'If a problem occurs'},
                                {'id': 'save', 'title': 'Save your channels'}, {'id': 'write', 'title': 'Install'},
                                {'id': 'done', 'title': 'Check', 'result': 'Installed'}]},
            'radios': {}}
    # A board that only runs as a variant of another radio (radios.json variants[].runs.board, the AT32 build of a radio
    # the flasher lists once) shares that radio's card: the card asks which version, and the flasher picks the image
    variant_boards = {v['runs']['board'] for r in radios for v in r.get('variants', [])
                      if v.get('runs', {}).get('board') not in (None, r['id'])}
    for b in boards:
        if b in variant_boards:
            continue
        r = by_board.get(b)
        if r is None:
            raise SiteError(f'install card {b}: not in radios.json')
        f = Path(words_dir) / b / 'install.toml'
        if not f.is_file():
            raise SiteError(f'install card {b}: no site/crucible/radios/{b}/install.toml')
        words = tomllib.loads(f.read_text())
        card['radios'][r['id']] = radio_card(b, r['flash'].get('backend'), shared, words, modes.get(b))
    return card


def card_texts(card):
    """Every string of the card a user reads, with its key: a step ("do") is an instruction (at most 20 words)."""
    out = []
    def walk(v, key=''):
        if isinstance(v, dict):
            for k, x in v.items():
                if k not in ('id', 'kind', 'now'):
                    walk(x, k)
        elif isinstance(v, list):
            for x in v:
                walk(x, key)
        elif isinstance(v, str):
            out.append((key, v))
    walk(card)
    return out


# RadioFoundry's own first install stays a choice: a plain link to its flasher page, never a request
RF_FLASH = 'https://radiofoundry.org/flash/index.html'

# Crucible sends nothing to RadioFoundry or any other service: the browser allows requests and scripts from this
# site only (inline scripts: the theme and terms lines in the head), whatever a shared module tries. The one frame
# allowed is the explainer video's player, which the visitor opens with a click (youtube-nocookie.com)
CSP = ('<meta http-equiv="Content-Security-Policy" content="default-src \'self\'; connect-src \'self\'; '
       'script-src \'self\' \'unsafe-inline\'; style-src \'self\' \'unsafe-inline\'; img-src \'self\' data:; '
       'font-src \'self\'; frame-src https://www.youtube-nocookie.com; object-src \'none\'; base-uri \'self\'; form-action \'none\'">')
# The shared flasher's build service; the copy Crucible serves has none (no_upstream_api)
UPSTREAM_API = 'const API = "https://api.radiofoundry.org/v1/";'

# The update page sends a visitor who has not accepted the terms on this computer to the front page (ADR 001)
TERMS_FIRST = ('<script>try{if(localStorage.getItem("crucible-terms")!=="1"){try{sessionStorage.setItem("crucible-next",location.href)}'
               'catch(e){}location.replace("./#terms")}}catch(e){}</script>')


class SiteError(Exception):
    pass


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def sidecar_digest(text, name):
    """The digest a .sha256 sidecar gives for name: 'HEX  name' or a bare 'HEX'."""
    for line in text.splitlines():
        parts = line.split()
        if parts and re.fullmatch(r'[0-9a-f]{64}', parts[0]) and (len(parts) == 1 or parts[-1].lstrip('*') == name):
            return parts[0]
    raise SiteError(f'{name}: its .sha256 sidecar names no digest for it')


def read_package(zip_path, digest, boards):
    """One release package: build.json, its images for these boards, and its voice packs ([(entry, bytes)], build.json
    'voice': each in SHA256SUMS, matching its entry, and a pack the firmware would accept)."""
    data = Path(zip_path).read_bytes()
    if sha256(data) != digest:
        raise SiteError(f'{Path(zip_path).name}: SHA-256 does not match its sidecar')
    with zipfile.ZipFile(zip_path) as z:
        names = {Path(n).name: n for n in z.namelist() if not n.endswith('/')}
        def member(name):
            if name not in names:
                raise SiteError(f'{Path(zip_path).name}: {name} missing')
            return z.read(names[name])
        build = json.loads(member('build.json'))
        sums = {}
        for line in member('SHA256SUMS').decode().splitlines():
            if line.strip():
                hexd, name = line.split(None, 1)
                sums[name.strip().lstrip('*')] = hexd
        images = []
        for entry in build.get('images', []):
            if entry.get('board') not in boards:
                continue
            files = {}
            for key in ('image', 'manifest'):
                name = entry[key]
                if not SAFE.match(name):
                    raise SiteError(f'{Path(zip_path).name}: unsafe file name {name!r}')
                blob = member(name)
                if sums.get(name) != sha256(blob):
                    raise SiteError(f'{Path(zip_path).name}: {name} does not match SHA256SUMS')
                files[key] = (name, blob)
            manifest = json.loads(files['manifest'][1])
            if manifest.get('board') != entry['board'] or manifest.get('image', {}).get('size') != len(files['image'][1]):
                raise SiteError(f'{Path(zip_path).name}: {files["manifest"][0]} does not describe its image')
            # A Crucible variant image (ADR 013 D6): build.json and its manifest must agree; none is the full build
            # (kf8s's normal images report custom: it sets switches on the make command line)
            variant = entry.get('variant') or None
            said = manifest.get('variant') or 'full'
            if (variant is None and said not in ('full', 'custom')) or (variant is not None and said != variant):
                raise SiteError(f'{Path(zip_path).name}: {files["manifest"][0]} is variant {manifest.get("variant")!r}, '
                                f'build.json says {variant or "full"!r}')
            images.append({'board': entry['board'], 'options': dict(entry.get('options') or {}), 'files': files,
                           'manifest': manifest, **({'variant': variant} if variant else {})})
        packs = []
        for entry in build.get('voice', []):
            name = entry.get('file', '')
            if not (name.startswith('voice/') and SAFE.match(name[6:]) and name.endswith('.cvp')) or name not in z.namelist():
                raise SiteError(f'{Path(zip_path).name}: voice pack {name!r} missing or unsafe')
            blob = z.read(name)
            if sums.get(name) != sha256(blob) or entry.get('sha256') != sha256(blob):
                raise SiteError(f'{Path(zip_path).name}: {name} does not match SHA256SUMS and build.json')
            try:
                info, _ = voice_pack.parse(blob)
            except voice_pack.PackError as error:
                raise SiteError(f'{Path(zip_path).name}: {name}: {error}') from None
            if any(entry.get(k) != info[k] for k in ('lang', 'name', 'version', 'size')):
                raise SiteError(f'{Path(zip_path).name}: build.json does not describe {name}')
            packs.append((entry, blob))
    return build, images, packs


def github_releases(repo, cache):
    """wc8mi/crucible's releases with a crucible-*.zip and its sidecar, downloaded into cache."""
    out = subprocess.run(['gh', 'api', '--paginate', f'repos/{repo}/releases'], capture_output=True, text=True)
    if out.returncode:
        raise SiteError('gh api: ' + (out.stderr.strip() or 'failed'))
    releases = []
    for r in json.loads(out.stdout or '[]'):
        if r.get('draft'):
            continue
        assets = {a['name']: a for a in r.get('assets', [])}
        zips = [n for n in assets if n.startswith('crucible-') and n.endswith('.zip') and n + '.sha256' in assets]
        if not zips:
            continue
        tag = r['tag_name']
        folder = cache / tag
        folder.mkdir(parents=True, exist_ok=True)
        name = zips[0]
        if not (folder / name).exists() or not (folder / (name + '.sha256')).exists():
            subprocess.run(['gh', 'release', 'download', tag, '--repo', repo, '--clobber', '--dir', str(folder),
                            '--pattern', name, '--pattern', name + '.sha256'], check=True)
        releases.append({'tag': tag, 'name': r.get('name') or tag, 'prerelease': bool(r.get('prerelease')),
                         'published': r.get('published_at') or '', 'url': r.get('html_url') or '',
                         'notes': r.get('body') or '', 'zip': folder / name})
    return releases


def local_release(zip_path):
    path = Path(zip_path)
    tag = path.name.removesuffix('.zip')
    tag = tag.removeprefix('crucible-') if tag.startswith(('crucible-crucible-', 'crucible-v')) else tag
    # build.json says whether a Crucible version is a test release (crucible.toml [release] prerelease); the old
    # dated labels always were
    prerelease = True
    if crucible.parse_tag(tag) is not None:
        try:
            with zipfile.ZipFile(path) as z:
                prerelease = bool(json.loads(z.read('build.json')).get('prerelease', True))
        except (OSError, KeyError, ValueError, zipfile.BadZipFile):
            pass
    return {'tag': tag, 'name': tag, 'prerelease': prerelease, 'published': '', 'url': '', 'notes': '', 'zip': path}


def write_releases(releases, out, boards, repo, paused=(), variants=(), unlisted=(), keep=None):
    """Copy each release's images for Crucible's radios under out/releases/<tag>/ and write the index. A radio is
    offered the releases whose package holds its image; a paused one ([[paused]]: {id, last}) only those up to last,
    so no newer release lists it or reads as its update. A variant image only while crucible.toml [[variants]]
    (variants: {board, id}) still names it for its board: one taken out of the table is not offered, as a radio taken
    out of [radios] is not. unlisted: the tags offered only through their test links (crucible_testlinks.py), left
    out of the index, the voice packs and the documentation. keep: a dict that gets each package read, {tag: {rel,
    images}}, for the test links."""
    known = {(v['board'], v['id']) for v in variants}
    rdir = out / 'releases'
    rdir.mkdir(parents=True, exist_ok=True)
    index = {'format': FORMAT, 'repo': repo, 'releases': []}
    voice = []			# every release's voice packs, for voice_index
    features = {}		# (tag, image path): the switches its manifest records, for the documentation
    for rel in releases:
        if not SAFE.match(rel['tag']):
            raise SiteError(f'unsafe tag {rel["tag"]!r}')
        side = Path(str(rel['zip']) + '.sha256')
        digest = sidecar_digest(side.read_text(), rel['zip'].name)
        build, images, packs = read_package(rel['zip'], digest, boards)
        version = build.get('version', '') or rel['tag']
        images = [i for i in images if crucible.offered(i['board'], version, pause=list(paused))
                  and (not i.get('variant') or (i['board'], i['variant']) in known)]
        if keep is not None:
            keep.setdefault(rel['tag'], {'rel': rel, 'images': images})
        if not images or rel['tag'] in unlisted:
            continue
        folder = rdir / rel['tag']
        folder.mkdir(exist_ok=True)
        for entry, blob in packs:
            (folder / 'voice').mkdir(exist_ok=True)
            (folder / entry['file']).write_bytes(blob)
            voice.append({k: entry[k] for k in ('lang', 'name', 'version', 'size', 'sha256')}
                         | {'file': f'{rel["tag"]}/{entry["file"]}', 'release': rel['tag'],
                            'prerelease': rel['prerelease'], 'published': rel['published']})
        entries = []
        for img in images:
            for name, blob in img['files'].values():
                (folder / name).write_bytes(blob)
            m = img['manifest']
            features[(rel['tag'], f'{rel["tag"]}/{img["files"]["image"][0]}')] = m.get('features', '')
            entries.append({'board': img['board'], 'options': img['options'],
                            **({'variant': img['variant']} if img.get('variant') else {}),
                            'image': f'{rel["tag"]}/{img["files"]["image"][0]}',
                            'manifest': f'{rel["tag"]}/{img["files"]["manifest"][0]}',
                            'git': m.get('git', ''), 'git_time': m.get('git_time', 0), 'size': m['image']['size']})
        index['releases'].append({k: rel[k] for k in ('tag', 'name', 'prerelease', 'published', 'url', 'notes')}
                                 | {'version': build.get('version', ''), 'images': entries})
    (rdir / 'index.json').write_text(json.dumps(index, indent=1) + '\n')
    packs = voice_index(voice)
    if packs:
        (rdir / VOICE_INDEX).write_text(json.dumps({'format': VOICE_FORMAT, 'packs': packs}, indent=1) + '\n')
    return index, features


# The Voice prompts page's pack list (releases/voice.json, the page's data-packs): one entry for each language and
# pack name, the newest version any release carries, preferring a full release's copy of that version over a test
# release's. Files are relative to the list
VOICE_INDEX = 'voice.json'
VOICE_FORMAT = 'voice-packs/1'


def voice_index(voice):
    best = {}
    for p in voice:
        key = (p['lang'], p['name'])
        rank = (p['version'], not p['prerelease'], p['published'])
        if key not in best or rank > best[key][0]:
            best[key] = (rank, p)
    return [{k: p[k] for k in ('file', 'lang', 'name', 'version', 'size', 'sha256', 'release')}
            for _, p in sorted(best.values(), key=lambda x: (x[1]['lang'], x[1]['name']))]


def offer_packs(out):
    """Point the Voice prompts page at the release packs, when there are any; else it offers the file picker alone."""
    if not (out / 'releases' / VOICE_INDEX).exists():
        return False
    page = out / VOICE_PAGE
    text = page.read_text()
    old = '<section class="wrap section voice-pack" id="voice-pack"'
    one(re.escape(old), text, 'voice form')
    page.write_text(text.replace(old, old + f' data-packs="../../releases/{VOICE_INDEX}"', 1))
    return True


def docs(out, project, boards, radios, assets, built, index=None, features=None):
    """The documentation under out/docs/ (tools/crucible_docs.py): the pages in Crucible's shell, their search
    index, and the audit, which fails the build."""
    import crucible_docs
    index = {'releases': [dict(r, images=[dict(i, features=features.get((r['tag'], i['image']), ''))
                                          for i in r['images']]) for r in index['releases']]} if index else None
    # crucible.toml [radios] order, not a set's: the pages list the radios the same way on every build
    order = (crucible.config(ROOT) or {}).get('radios', {}).get('boards', [])
    boards = sorted(boards, key=lambda b: (order.index(b) if b in order else len(order), b))
    ctx = crucible_docs.context(project, boards, radios, assets, latest=newest(index), index=index,
                                update_mode=update_mode(), variants=crucible.variants(ROOT))

    def page(doc, title, body):
        return shell(doc, project, assets, built, '../', title, body,
                     help_more='Search uses a file of this site. ', own=('docs.css',), terms=False, here='docs/index.html')
    problems = crucible_docs.build(out / 'docs', ctx, page)
    todo = crucible_docs.unsure(crucible_docs.read_pages())
    if todo:
        print(f'crucible docs: {len(todo)} statements to confirm (<!-- unsure: -->):\n  ' + '\n  '.join(todo),
              file=sys.stderr)
    if problems:
        raise SiteError('the documentation failed its audit:\n  ' + '\n  '.join(problems))


def newest(index):
    """The newest release's name, a full release before a test release."""
    rels = (index or {}).get('releases') or []
    full = [r for r in rels if not r.get('prerelease')]
    return ((full or rels)[0].get('name') or (full or rels)[0].get('tag')) if rels else None


def current_release(index):
    """The release the front page names: the newest full release in the index, the one the update page selects for a
    radio. None when there is none: a test release is never "current"."""
    for r in (index or {}).get('releases') or []:
        if not r.get('prerelease') and r.get('tag'):
            return r
    return None


def release_line(index):
    """The front page's "Current release: vX.Y.Z" line, linked to the release's notes (the GitHub release when the index
    knows it, else the Releases page of the documentation); empty when no full release is offered."""
    r = current_release(index)
    if not r:
        return ''
    name = html.escape(r['tag'])
    href = html.escape(r.get('url') or 'docs/releases.html', quote=True)
    return f'<p class="hero-release">Current release: <a href="{href}">{name}</a></p>'


def one(pattern, text, what, flags=re.S):
    found = re.findall(pattern, text, flags)
    if len(found) != 1:
        raise SiteError(f'flash page: expected one {what}, found {len(found)} (the shared page changed?)')
    return re.search(pattern, text, flags)


def words(catalog):
    """WORDS, each checked against the shared catalog: the key is there and keeps its {placeholders}."""
    for k, v in WORDS.items():
        if k not in catalog:
            raise SiteError(f'flash page: {k} is not in the shared catalog (renamed upstream?)')
        if set(re.findall(r'\{\w+\}', v)) != set(re.findall(r'\{\w+\}', catalog[k])):
            raise SiteError(f'flash page: {k} changes the placeholders of "{catalog[k]}"')
    return WORDS


def catalog_words(page, project, extra=None):
    """The page's string catalog with Crucible's name, plus extra (each key checked against the catalog)."""
    i18n = one(r'(<script type="application/json" id="i18n">)(.*?)(</script>)', page, 'string catalog')
    strings = json.loads(i18n.group(2))
    # an experimental radio's note names RadioFoundry as the project it waits on (crucible.toml [[experimental]])
    strings = {k: v if k.startswith(EXPERIMENTAL_KEY) else v.replace('RadioFoundry', project['name'])
               for k, v in strings.items()}
    if extra is not None:
        strings.update(extra(strings))
    catalog = json.dumps(strings, ensure_ascii=False).replace('</', '<\\/')
    return page[:i18n.start(2)] + catalog + page[i18n.end(2):]


# The site menu in the band: the tools beside the update flow (the mark leads home to Install and Update)
NAV = (('channels/index.html', 'Codeplug'), ('tools/satellite/index.html', 'Satellites'), ('tools/voice/index.html', 'Voice'),
       ('tools/index.html', 'Tools'), ('try/index.html', 'Try it'), ('docs/index.html', 'Docs'), ('help/index.html', 'Help'))
# The recovery and support page (site/crucible/help/page.html): open to every browser, no terms, no script needed
HELP_PAGE = 'help/index.html'
# On a page that holds work (an install, an update, a channel file), a link to the help page opens a new tab, so the
# work and the browser's port stay where they are: these pages have no guard against leaving
NEW_TAB = ' target="_blank" rel="noopener"'
NEW_TAB_NOTE = '<span class="visually-hidden"> (opens in a new tab)</span>'


# The band's last link, on every page as on the front page: with it, each band holds eight links, so the phone grid
# (three, two or one to a row) never leaves one link alone on a row (#506)
GITHUB_LINK = ('<a class="cx-out" href="{repo}">GitHub<svg viewBox="0 0 24 24" aria-hidden="true" focusable="false">'
               '<path fill="none" stroke="currentColor" stroke-width="2.2" stroke-linecap="round" stroke-linejoin="round" '
               'd="M7 17 17 7M9 7h8v8"/></svg></a>')


def nav(root, here=None, skip=(), extra='', keep=False):
    """The band's menu; root leads to the site root, here is the NAV page this page belongs to (aria-current), skip
    the pages left out (the front page's hero has its own Try it link), extra links after them (the front page's
    GitHub link, so that phones lay the menu out as one grid). keep: the page holds work, so Help opens a new tab."""
    def link(href, label):
        tab = keep and href == HELP_PAGE
        return (f'<a href="{root}{href}"' + (' aria-current="page"' if href == here else '') + (NEW_TAB if tab else '')
                + f'>{label}{NEW_TAB_NOTE if tab else ""}</a>')
    links = ''.join(link(href, label) for href, label in NAV if href not in skip)
    return f'<nav class="cx-nav" aria-label="Site">{links}{extra}</nav>'


def shell(page, project, assets, built, root, title, body, help_more='', styles=(), own=(), terms=True, here=None, keep=False):
    """A shared site page in Crucible's head, band and foot. root leads from the page to the site root ('' or
    '../../'); body is the new body tag; help_more follows the help line in the foot; styles are the page's own
    stylesheets under static/, loaded before the shared ones; own are stylesheets under crucible/, loaded after
    crucible.css. terms sends a visitor who has not accepted the terms to them first (not on the documentation). here
    marks the page's menu item (NAV). keep: the page holds work (an install, a channel file), so its help links open
    a new tab."""
    name = html.escape(project['name'])
    head = (f'<head>\n<meta charset="utf-8">\n{CSP}\n<meta name="viewport" content="width=device-width, initial-scale=1">\n'
            f'<title>{title}</title>\n<meta name="description" content="{html.escape(project["tagline"])}">\n'
            f'<meta name="theme-color" content="#ff7738">\n<meta name="robots" content="noindex">\n'
            f'<link rel="icon" href="{root}crucible/icon-32.png?v={assets}" type="image/png" sizes="32x32">\n'
            f'<link rel="apple-touch-icon" href="{root}crucible/icon-180.png?v={assets}">\n'
            f'<link rel="preload" href="{root}crucible/fonts/barlow-condensed-700-latin.woff2" as="font" type="font/woff2" crossorigin>\n'
            + ''.join(f'<link rel="stylesheet" href="{root}static/{x}?v={assets}">\n' for x in styles) +
            f'<link rel="stylesheet" href="{root}static/css/tokens.css?v={assets}">\n'
            f'<link rel="stylesheet" href="{root}static/css/site.css?v={assets}">\n'
            f'<link rel="stylesheet" href="{root}crucible/crucible.css?v={assets}">\n'
            + ''.join(f'<link rel="stylesheet" href="{root}crucible/{x}?v={assets}">\n' for x in own) +
            '<script>try{var t=localStorage.getItem("rfoundry-theme");if(t)document.documentElement.dataset.theme=t}catch(e){}</script>\n'
            + (f'{TERMS_FIRST.replace("./#terms", (root or "./") + "#terms")}\n' if terms else '')
            + '</head>')
    m = one(r'<head>.*?</head>', page, 'head')
    page = page[:m.start()] + head + page[m.end():]
    m = one(r'<body [^>]*>', page, 'body tag')
    page = page[:m.start()] + body + page[m.end():]
    band = ('<header class="cx-band">\n\t<div class="wrap">\n'
            f'\t\t<a class="cx-brand" href="{root or "./"}">{MARK}<span class="cx-word">{name}</span></a>\n'
            f'\t\t{nav(root, here, keep=keep, extra=GITHUB_LINK.format(repo=html.escape(project["repo"])))}\n'
            f'\t\t<button class="theme-toggle" type="button" aria-label="Switch light and dark" title="Switch light and dark">{THEME_ICON}</button>\n'
            '\t</div>\n</header>')
    m = one(r'<header class="site-header">.*?</header>', page, 'site header')
    page = page[:m.start()] + band + page[m.end():]
    repo, issues, upstream, community = (html.escape(project[k]) for k in ('repo', 'issues', 'upstream', 'community'))
    foot = ('<footer class="cx-foot">\n\t<div class="wrap">\n'
            f'\t\t<p><strong>Help:</strong> <a href="{root}{HELP_PAGE}"{NEW_TAB if keep else ""}>Recovery and support{NEW_TAB_NOTE if keep else ""}</a>. '
            f'Ask in the <a href="{community}">Crucible Community on Discord</a>, or <a href="{issues}">open an issue on {html.escape(project["repo"].removeprefix("https://github.com/"))}</a>. '
            f'{help_more}This page sends nothing to a server.</p>\n'
            f'\t\t<p>{name} is maintained by {html.escape(project["maintainer"])}. It is based on '
            f'<a href="{upstream}">RadioFoundry</a> (MIT) and is not affiliated with it. Do not ask RadioFoundry about {name}. '
            f'<a href="{repo}">Source</a>.</p>\n'
            + (f'\t\t<p class="cx-support">{support_link(project, root, assets)}</p>\n' if project.get('support') else '') +
            f'\t\t<p class="build-stamp">{html.escape(built)}</p>\n'
            '\t</div>\n</footer>')
    m = one(r'<footer class="site-footer">.*?</footer>', page, 'site footer')
    return page[:m.start()] + foot + page[m.end():]


# The update page's way to the help page, under its lead: always there, before any step, and in a new tab so the
# step the visitor is on stays open (the flasher has no guard against leaving)
HELP_LINE = (f'\n\t<p class="cx-help"><a href="{HELP_PAGE}"{NEW_TAB}><svg viewBox="0 0 24 24" aria-hidden="true" focusable="false">'
             '<g fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><circle cx="12" cy="12" r="9"/>'
             '<path d="M9.6 9.3a2.5 2.5 0 1 1 3.4 2.4c-.6.3-1 .8-1 1.5v.6"/><path d="M12 17h.01"/></g></svg>'
             f'<span>My radio does not start: recovery and support</span>{NEW_TAB_NOTE}</a></p>')


def crucible_page(flash, project, assets, built):
    """The shared flasher page with Crucible's head, shell, words and switches."""
    page = catalog_words(flash, project, words)
    name = html.escape(project['name'])
    page = shell(page, project, assets, built, '', f'{name} · Update',
                 '<body class="page-flash" data-root="" data-home="" data-gl-more="More" '
                 'data-releases="releases/index.json" data-card="data/install-card.json" data-reporting="off">',
                 'Report a Problem saves a file. Attach the file to the issue. ', keep=True)
    lead = 'Your voice codec, channels and settings stay on the radio.'
    m = one(r'(<section class="wrap section page-head">\s*<h1>)(.*?)(</h1>\s*<p class="lead">)(.*?)(</p>)', page, 'page head')
    page = page[:m.start()] + m.group(1) + f'Update {name}' + m.group(3) + lead + m.group(5) + HELP_LINE + page[m.end():]
    m = one(r'<dialog id="beta-notice".*?</dialog>\s*', page, 'beta notice')
    page = page[:m.start()] + page[m.end():]
    page = page.replace('"../static/', '"static/')
    if '../' in re.sub(r'<script type="application/json" id="i18n">.*?</script>', '', page, flags=re.S):
        raise SiteError('flash page: a ../ link is left')
    return page


# The satellite page: the AMSAT bulletin and PE0SAT's amateur list come through this site's proxies
# (/crucible/api/amsat-tle and /crucible/api/pe0sat-tle on the tinker host), named relative to the page so the folder
# can move; the frequencies are the page's own table (satellite-tle.js)
SAT_PAGE = 'tools/satellite/index.html'
SAT_API = '../../api/amsat-tle'
SAT_PE0SAT_API = '../../api/pe0sat-tle'
SAT_LEAD = ('Load new satellite data on a radio with RadioFoundry or {name}. A firmware update is not necessary. '
            'The radio must have the satellite feature. Select up to 18 FM satellites. Send them to the radio over USB, '
            'or save a bundle file.')


def satellite_page(tle, project, assets, built):
    """The shared Satellite TLE page (site/templates/satellite_tle.html) in Crucible's shell."""
    page = catalog_words(tle, project)
    name = html.escape(project['name'])
    page = shell(page, project, assets, built, '../../', f'{name} · Satellites',
                 '<body class="page-tools" data-root="../../" data-home="../../" data-gl-more="More">',
                 "The Load latest TLEs button gets the AMSAT and PE0SAT lists through this site. ", here=SAT_PAGE, keep=True)
    m = one(r'(<section class="wrap section page-head">)\s*<p class="eyebrow">.*?</p>(\s*<h1>)(.*?)(</h1>\s*<p class="lead">)(.*?)(</p>)',
            page, 'satellite page head')
    page = (page[:m.start()] + m.group(1) + m.group(2) + 'Satellites' + m.group(4) + SAT_LEAD.format(name=name)
            + m.group(6) + page[m.end():])
    m = one(r'<section class="wrap section satellite-tle" id="satellite-tle"', page, 'satellite form')
    page = page[:m.end()] + f' data-amsat-api="{SAT_API}" data-pe0sat-api="{SAT_PE0SAT_API}"' + page[m.end():]
    return page


# The Voice prompts page: the shared page (site/templates/voice_pack.html) in Crucible's shell. A pack comes from a
# file; the page reads it in the browser and sends it to the radio over USB, nothing else
VOICE_PAGE = 'tools/voice/index.html'
VOICE_LEAD = ('Load a voice pack into a {name} radio over USB. The radio keeps running and only the changed parts are '
              'written. The radio needs a {name} build with voice prompts.')


def voice_page(voice, project, assets, built):
    """The shared Voice prompts page in Crucible's shell."""
    page = catalog_words(voice, project)
    name = html.escape(project['name'])
    page = shell(page, project, assets, built, '../../', f'{name} · Voice prompts',
                 '<body class="page-tools" data-root="../../" data-home="../../" data-gl-more="More">',
                 'The pack you choose stays on your computer and goes to the radio only. ', here=VOICE_PAGE, keep=True)
    m = one(r'(<section class="wrap section page-head">)\s*<p class="eyebrow">.*?</p>(\s*<h1>)(.*?)(</h1>\s*<p class="lead">)(.*?)(</p>)',
            page, 'voice page head')
    page = (page[:m.start()] + m.group(1) + m.group(2) + 'Voice prompts' + m.group(4) + VOICE_LEAD.format(name=name)
            + m.group(6) + page[m.end():])
    one(r'<section class="wrap section voice-pack" id="voice-pack"', page, 'voice form')
    return page


# The Tools page (site/crucible/tools/page.html): the browser tools, then each desktop tool of tools.toml with its
# downloads. A desktop tool is a GitHub release of its own, tagged <id>-v<version>, never a firmware release: its file
# names start with that tag, so github_releases (crucible-*.zip with a sidecar) never reads one as firmware. The page
# names the pinned files, sizes and SHA-256 sums and links the release's download URLs; the build never downloads or
# runs a tool. With GitHub it checks the pins against the release's assets (tool_release).
TOOLS_PAGE = 'tools/index.html'
TOOLS_DIR = ROOT / 'site' / 'crucible' / 'tools'
TOOLS_SYSTEMS = ('Windows', 'macOS', 'Linux')
TOOLS_FRAME = ('<!doctype html>\n<html lang="en">\n<head></head>\n<body >\n'
               '<a class="skip" href="#main">Skip to content</a>\n<header class="site-header"></header>\n{main}\n'
               '<footer class="site-footer"></footer>\n'
               '<script type="module" src="../static/js/site.js?v={assets}"></script>\n</body>\n</html>\n')
SHA256_HEX = re.compile(r'^[0-9a-f]{64}$')


def read_tools(path=TOOLS_DIR / 'tools.toml'):
    """tools.toml's desktop tools, checked: each pins its tag, files, sizes and sums, one download per system."""
    tools = tomllib.loads(Path(path).read_text()).get('tool', [])
    if not tools:
        raise SiteError(f'{path}: no tool')
    for t in tools:
        where = f'{Path(path).name}: {t.get("id", "?")}'
        for k in ('id', 'name', 'version', 'tag', 'readme', 'status', 'source', 'sums', 'download'):
            if not t.get(k):
                raise SiteError(f'{where}: no {k}')
        if t['tag'] != f'{t["id"]}-v{t["version"]}' or crucible.parse_tag(t['tag']) is not None:
            raise SiteError(f'{where}: the tag must be {t["id"]}-v{t["version"]}, apart from the firmware tags')
        if not (ROOT / t['readme']).is_file():
            raise SiteError(f'{where}: {t["readme"]} is not in the tree')
        if [d.get('system') for d in t['download']] != list(TOOLS_SYSTEMS):
            raise SiteError(f'{where}: one download each for {", ".join(TOOLS_SYSTEMS)}, in that order')
        for f in [t['source'], t['sums'], *t['download']]:
            name = f.get('file', '')
            if not name.startswith(t['tag'] + '-') or name.startswith('crucible-') or '/' in name:
                raise SiteError(f'{where}: {name!r} must start with {t["tag"]}-')
            if not isinstance(f.get('size'), int) or f['size'] <= 0 or not SHA256_HEX.match(f.get('sha256', '')):
                raise SiteError(f'{where}: {name} needs its size and SHA-256')
        for d in t['download']:
            for k in ('arch', 'needs', 'tested'):
                if not d.get(k):
                    raise SiteError(f'{where}: the {d["system"]} download has no {k}')
    return tools


def tool_files(tool):
    return [tool['source'], tool['sums'], *tool['download']]


def tool_release(repo, tag, api=None):
    """The release's assets {name: (size, sha256)}, or None while there is no such release (not published yet)."""
    if api is None:
        def api(path):
            out = subprocess.run(['gh', 'api', path], capture_output=True, text=True)
            if out.returncode:
                if 'Not Found' in out.stdout + out.stderr:
                    return None
                raise SiteError('gh api: ' + (out.stderr.strip() or 'failed'))
            return json.loads(out.stdout)
    r = api(f'repos/{repo}/releases/tags/{urllib.parse.quote(tag)}')
    if r is None:
        return None
    if r.get('draft'):
        return None
    return {a['name']: (a.get('size'), (a.get('digest') or '').removeprefix('sha256:')) for a in r.get('assets', [])}


def check_tool_release(tool, assets):
    """True when the release holds every pinned file with its size and SHA-256; a difference fails the build."""
    if assets is None:
        return False
    for f in tool_files(tool):
        got = assets.get(f['file'])
        if got != (f['size'], f['sha256']):
            raise SiteError(f'{tool["tag"]}: {f["file"]} on the release is {got}, tools.toml pins {(f["size"], f["sha256"])}')
    return True


def tools_page(tools, project, assets, built, published=None):
    """The Tools page in Crucible's shell. published: {tool id: True} for a tool whose release the build checked against
    tools.toml (check_tool_release). Fails closed: a tool not named True (no GitHub, or no release yet) gets no link to
    its release, its files or its tag, so the page never points at a file that may not be there."""
    published = published or {}
    t = tools[0]
    repo = project['repo'].rstrip('/')
    url = f'{repo}/releases/download/{urllib.parse.quote(t["tag"])}/'
    e = html.escape
    out = published.get(t['id']) is True
    if out:
        plates = []
        for d in t['download']:
            plates.append(
                f'<article class="download" aria-labelledby="dl-{d["system"].lower()}">\n'
                f'\t\t<h4 id="dl-{d["system"].lower()}">{e(d["system"])}</h4>\n'
                f'\t\t<a class="btn btn-primary" href="{url}{e(d["file"])}">Download for {e(d["system"])}</a>\n'
                f'\t\t<dl>\n'
                f'\t\t\t<div><dt>File</dt><dd class="tool-file">{e(d["file"])} · {d["size"] / 1e6:.1f} MB</dd></div>\n'
                f'\t\t\t<div><dt>For</dt><dd>{e(d["arch"])}</dd></div>\n'
                f'\t\t\t<div><dt>Needs</dt><dd>{e(d["needs"])}</dd></div>\n'
                f'\t\t\t<div><dt>Tested</dt><dd>{e(d["tested"])}</dd></div>\n'
                f'\t\t\t<div><dt>SHA-256</dt><dd><code class="tool-sum">{d["sha256"]}</code></dd></div>\n'
                f'\t\t</dl>\n\t</article>')
        downloads = '<div class="downloads">\n\t' + '\n\t'.join(plates) + '\n\t</div>'
        files = ('<ul class="tool-files">\n'
                 + ''.join(f'\t\t<li><a href="{url}{e(f["file"])}">{label}</a> <span class="tool-file">{e(f["file"])}</span></li>\n'
                           for label, f in (('Source code of this version', t['source']), ('Checksum file', t['sums'])))
                 + f'\t\t<li><a href="{repo}/tree/{urllib.parse.quote(t["tag"])}/{e(t["readme"].rsplit("/", 1)[0])}">The source on GitHub</a></li>\n'
                 '\t</ul>')
    else:
        downloads = '<div class="notice"><p>The downloads of this version are not on the release page yet.</p></div>'
        files = f'<ul class="tool-files">\n\t\t<li><a href="{repo}">The source on GitHub</a></li>\n\t</ul>'
    by = {d['system']: d['file'] for d in t['download']}
    # the release page and the README at the tag only once the release is checked; before, the README on main (the site
    # is built from main, which holds it)
    readme = f'{repo}/blob/{urllib.parse.quote(t["tag"]) if out else "main"}/{e(t["readme"])}'
    links = (f'<a href="{repo}/releases/tag/{urllib.parse.quote(t["tag"])}">Release page</a> · ' if out else '') + \
        f'<a href="{readme}">What it records</a>'
    fill = {'name': e(project['name']), 'version': e(t['version']), 'tested': e(t['status']), 'links': links,
            'downloads': downloads, 'files': files,
            'file_windows': e(by['Windows']), 'file_macos': e(by['macOS']), 'file_linux': e(by['Linux'])}
    main = re.sub(r'\{\{(\w+)\}\}', lambda m: fill[m.group(1)], (TOOLS_DIR / 'page.html').read_text())
    main = one(r'<main id="main">.*</main>', main, 'tools main').group(0)
    name = e(project['name'])
    return shell(TOOLS_FRAME.replace('{main}', main).replace('{assets}', e(assets)), project, assets, built, '../',
                 f'{name} · Tools', '<body class="page-tools" data-root="../" data-home="../">',
                 'Each download is a file from a GitHub release. ', own=('tools.css',), terms=False, here=TOOLS_PAGE)


# The recovery and support page (site/crucible/help/page.html): symptoms first, then each radio's own recovery words
# (site/crucible/radios/<id>/recovery.toml) with its update-mode steps. Every radio in crucible.toml [radios] needs
# its file, as for the install card; a board that runs as a variant of another (board.toml variant_of) is covered by
# its radio's file. The page holds no script it needs: help.js only sends the installer links through the browser gate
# and the terms, as the front page does. The words are linted as the documentation (ste_lint)
HELP_DIR = ROOT / 'site' / 'crucible' / 'help'
RESTORE_STATES = {'site': 'Steps on this site', 'maker': 'Manufacturer’s tool', 'unconfirmed': 'Not confirmed'}
HELP_FRAME = TOOLS_FRAME.replace('</body>', '<script type="module" src="../crucible/help.js?v={assets}"></script>\n</body>')


def read_recovery(rid, words_dir=RADIO_WORDS):
    """A radio's recovery.toml, checked: a restore state and its words, for the radio or for each of its versions."""
    f = Path(words_dir) / rid / 'recovery.toml'
    if not f.is_file():
        raise SiteError(f'{f.relative_to(ROOT) if f.is_relative_to(ROOT) else f}: missing (every radio has its recovery words)')
    rec = tomllib.loads(f.read_text())
    parts = rec.get('variant') or [rec]
    for part in parts:
        if part.get('restore_state') not in RESTORE_STATES or not part.get('restore'):
            raise SiteError(f'{f.name} of {rid}: restore_state must be one of {", ".join(RESTORE_STATES)}, with restore')
    if rec.get('variant') and any(not v.get('code') or not v.get('title') for v in rec['variant']):
        raise SiteError(f'{f.name} of {rid}: each variant has a code and a title')
    if not rec.get('codec'):
        raise SiteError(f'{f.name} of {rid}: no codec words')
    return rec


def words_html(text):
    """recovery.toml words as HTML: **a name** (a key, a menu, a button) is bold and `a file` is code, as on the docs."""
    out = html.escape(text, quote=False)
    out = re.sub(r'\*\*(.+?)\*\*', r'<b>\1</b>', out)
    return re.sub(r'`(.+?)`', r'<code>\1</code>', out)


def help_radio(r, rec, names, modes, own=False):
    """One radio's part of Recovery by radio. own: only the words of recovery.toml and this page, for the lint (the
    experimental note and the update-mode steps are other files' words, checked where they are written)."""
    e = words_html
    rid = r['id']
    note = None if own else (r.get('experimental') or {}).get('note')

    def facts(part, codec=True):
        state = part.get('restore_state')		# a radio of two versions has it in each version's part
        rows = [f'<div><dt>Return to the manufacturer’s firmware</dt><dd><span class="hx-state hx-state-{state}">'
                f'{e(RESTORE_STATES[state])}</span> {e(part["restore"])}</dd></div>'] if state else []
        if codec and part.get('codec'):
            rows.append(f'<div><dt>Voice codec</dt><dd>{e(part["codec"])}</dd></div>')
        if part.get('limits'):
            rows.append('<div><dt>Know this</dt><dd><ul>' + ''.join(f'<li>{e(x)}</li>' for x in part['limits']) + '</ul></dd></div>')
        return '<dl class="hx-facts">' + ''.join(rows) + '</dl>'

    out = [f'<article class="hx-radio" id="radio-{rid}" aria-labelledby="radio-{rid}-title">',
           f'<h3 id="radio-{rid}-title">{html.escape(names[rid])}' + (' <span class="radio-flag">Experimental</span>' if note else '') + '</h3>']
    if note:
        out.append(f'<p class="hx-note">{e(note)}</p>')
    out.append(facts(rec))
    for v in rec.get('variant', []):
        out.append(f'<section class="hx-variant" aria-labelledby="radio-{rid}-{v["code"].lower()}">'
                   f'<h4 id="radio-{rid}-{v["code"].lower()}">{e(v["title"])}</h4>{facts(v, codec=False)}</section>')
    steps = None if own else modes.get(rid)
    if steps:
        out.append(f'<details class="hx-mode"><summary>Update mode steps</summary><ol>'
                   + ''.join(f'<li>{e(x)}</li>' for x in steps) + '</ol></details>')
    out.append(f'<p class="hx-links"><a href="../update.html#help&amp;radio={rid}" data-flow>Open <b>Troubleshooting</b> for this radio</a>'
               f'<a href="../docs/radios.html#{rid}">{html.escape(names[rid])} on the Radios page</a>'
               f'<a href="../{MATRIX_PAGE}#{"find" if rec.get("variant") else "radio-" + rid}">Features, releases and tests</a></p>')
    out.append('</article>')
    return '\n'.join('\t' + x for x in out)


def help_page(project, radios, assets, built, words_dir=RADIO_WORDS, modes=None, own=False):
    """The recovery and support page in Crucible's shell: no terms, every browser. own: the page with Crucible's own
    words only (help_radio), for the lint."""
    e = html.escape
    modes = update_mode() if modes is None else modes
    names = radio_names(radios)
    shown = sorted((r for r in radios if not r.get('variant_of')), key=lambda r: r.get('order', 0))
    if not shown:
        raise SiteError('help page: no radios')
    blocks = [help_radio(r, read_recovery(r['id'], words_dir), names, modes, own) for r in shown]
    links = '\n'.join(f'\t\t<li><a href="#radio-{r["id"]}">{e(names[r["id"]])}</a></li>' for r in shown)
    fill = {'name': e(project['name']), 'community': e(project['community']),
            'issues_new': e(project['issues'].rstrip('/') + '/new/choose'), 'radios': '\n'.join(blocks), 'radio_links': links}
    main = re.sub(r'\{\{(\w+)\}\}', lambda m: fill[m.group(1)], (HELP_DIR / 'page.html').read_text())
    main = one(r'<main id="main" class="hx">.*</main>', main, 'help main').group(0)
    name = e(project['name'])
    return shell(HELP_FRAME.replace('{main}', main).replace('{assets}', e(assets)), project, assets, built, '../',
                 f'{name} · Recovery and support', '<body class="page-help" data-root="../" data-home="../">',
                 'This page works in each browser. ', own=('help.css',), terms=False, here=HELP_PAGE)


# The radio compatibility page (tools/crucible_matrix.py, site/crucible/compatibility/page.html): every radio build of
# crucible.toml [radios] beside the others, from the board registry, the bring-up records and the release index this
# build wrote. Open to every browser, no terms, as the help page; compat.js adds the search and the column choice only
MATRIX_PAGE = 'compatibility/index.html'
MATRIX_FRAME = TOOLS_FRAME.replace('</body>', '<script type="module" src="../crucible/compat.js?v={assets}"></script>\n</body>')


def matrix_page(project, model, assets, built):
    """The compatibility page in Crucible's shell, and its main alone (for the word check)."""
    import crucible_matrix
    main = crucible_matrix.main_html(model, project)
    name = html.escape(project['name'])
    page = shell(MATRIX_FRAME.replace('{main}', main).replace('{assets}', html.escape(assets)), project, assets, built,
                 '../', f'{name} · Radio compatibility', '<body class="page-compat" data-root="../" data-home="../">',
                 'This page works in each browser. ', own=('help.css', 'compat.css'), terms=False)
    return page, main


def write_matrix(out, project, boards, index, assets, built):
    """compatibility/index.html and data/compatibility.json: the page's words checked (ste_lint, its own words only),
    and no private string in either."""
    import crucible_matrix
    commit = subprocess.run(['git', 'rev-parse', 'HEAD'], cwd=ROOT, capture_output=True, text=True).stdout.strip()
    model = crucible_matrix.model(crucible_matrix.gather(project, boards, index, commit, built.rsplit('page built ', 1)[-1]))
    page, main = matrix_page(project, model, assets, built)
    lint_page(crucible_matrix.own_words(main), MATRIX_PAGE)
    data = json.dumps({k: v for k, v in model.items() if not k.startswith('_')}, indent=1, default=str) + '\n'
    found = crucible_matrix.private(page) + crucible_matrix.private(data)
    if found:
        raise SiteError(f'{MATRIX_PAGE}: private data: {", ".join(sorted(set(found)))}')
    (out / MATRIX_PAGE).parent.mkdir(parents=True, exist_ok=True)
    (out / MATRIX_PAGE).write_text(page)
    (out / 'data' / 'compatibility.json').write_text(data)
    return model


def page_text(main):
    """A page's <main> as the Markdown the STE lint reads: each block (heading, paragraph, list item, table cell, term,
    span) one to a paragraph, the innermost first, so a title and the line under it stay two sentences; ordered items
    as steps; bold and code kept as the lint's technical names."""
    text = re.sub(r'<(script|style|svg)\b.*?</\1>', '', main, flags=re.S)
    text = re.sub(r'<(?:b|strong)>(.*?)</(?:b|strong)>', r'**\1**', text, flags=re.S)
    text = re.sub(r'<code[^>]*>(.*?)</code>', r'`\1`', text, flags=re.S)
    tags = 'p|li|h[1-4]|td|th|dd|dt|span|summary'
    inner = re.compile(rf'<({tags})\b([^>]*)>((?:(?!<(?:{tags}|ol|ul)\b).)*?)</\1>', re.S)
    out = []

    def take(m):
        line = ' '.join(re.sub(r'<[^>]+>', ' ', html.unescape(re.sub(r'<br\s*/?>', ' ', m.group(3)))).split())
        if line:
            step = m.group(1) == 'li' and m.string.rfind('<ol', 0, m.start()) > m.string.rfind('</ol>', 0, m.start())
            out.append(('1. ' if step else '') + line)
        return ' '
    while True:
        text, n = inner.subn(take, text)
        if not n:
            break
    return '\n\n'.join(out) + '\n'


def lint_page(main, what):
    """The page's words against ASD-STE100's checkable rules, as the documentation (tools/ste_lint.py)."""
    import ste_lint
    problems = ste_lint.lint(page_text(main))
    if problems:
        raise SiteError(f'{what}: ' + '; '.join(str(x) for x in problems[:10]))


def page_anchors(out, page):
    """Every link of a page to an anchor of a local page names an id that is there."""
    f = out / page
    bad = []
    text = f.read_text()
    for ref in re.findall(r'href="([^"]*#[^"]*)"', text):
        if re.match(r'^[a-z][a-z0-9+.-]*:|^//', ref, re.I):
            continue
        path, frag = html.unescape(ref).split('#', 1)
        target = (f.parent / path) if path else f
        if not frag or target.resolve() == (out / 'update.html').resolve():
            continue		# the installer's hash is a route (#install&radio=...), never an id: page_routes checks it
        ids = set(re.findall(r'\bid="([^"]+)"', target.read_text())) if target.is_file() else set()
        if frag not in ids:
            bad.append(ref)
    if bad:
        raise SiteError(f'{page}: a link names a missing anchor: ' + ', '.join(bad))


def flasher_tasks(out):
    """The tasks a release page takes from its hash, read from the flasher's own releaseTask, so a link and the page
    that reads it cannot drift apart."""
    app = (out / 'static' / 'js' / 'flasher' / 'app.js').read_text()
    m = one(r'const releaseTask = \(\) => location\.hash\.match\(/\(\?:\^#\|&\)\(([a-z|]+)\)', app, 'releaseTask')
    return set(m.group(1).split('|'))


def page_routes(out, page, radio_ids):
    """Every link of a page to the installer's route (update.html#<task>&radio=<id>), which page_anchors skips: the
    task is one the release page takes from its hash and the radio is one it offers. A wrong one opens the plain
    update page, with no error, so only this check finds it."""
    tasks = flasher_tasks(out)
    bad = []
    f = out / page
    for ref in re.findall(r'href="([^"#]*update\.html#[^"]*)"', f.read_text()):
        if (f.parent / ref.split('#')[0]).resolve() != (out / 'update.html').resolve():
            continue		# the documentation's update page has headings, which page_anchors checks
        parts = html.unescape(ref).split('#', 1)[1].split('&')
        radio = [x.split('=', 1)[1] for x in parts if x.startswith('radio=')]
        if parts[0] not in tasks or any(r not in radio_ids for r in radio) or len(radio) > 1:
            bad.append(ref)
    if bad:
        raise SiteError(f'{page}: a link names a task or radio the installer does not take: ' + ', '.join(bad))


# The channel editor: the shared Codeplug Editor (site/templates/codeplug.html) in Crucible's shell. One file serves
# every Crucible radio (data-targets="all" checks a channel on each); RadioFoundry's releases are not offered
# (data-update="off"), and the DMR ID database comes from a user.csv file only, since the RadioID API needs a proxy
# the page's policy does not allow (data-rid="file")
EDITOR_PAGE = 'channels/index.html'
EDITOR_LEAD = ('Edit channels, zones and contacts for every {name} radio. One file works on each radio. Read the radio '
               'over USB, or open a file. Write the radio, or save a file or a CSV list. Your data stays on your computer.')


def editor_page(editor, project, assets, built):
    """The shared Codeplug Editor page in Crucible's shell."""
    page = catalog_words(editor, project)
    name = html.escape(project['name'])
    page = shell(page, project, assets, built, '../', f'{name} · Codeplug',
                 '<body class="page-codeplug" data-root="../" data-home="../" data-gl-more="More">',
                 'Report a Problem saves a file. Attach the file to the issue. ',
                 styles=('vendor/tom-select/tom-select.default.css',), here=EDITOR_PAGE, keep=True)
    m = one(r'(<section class="wrap section page-head compact">\s*<h1>)(.*?)(</h1>\s*<p class="lead">)(.*?)(</p>)',
            page, 'editor page head')
    page = page[:m.start()] + m.group(1) + 'Codeplug' + m.group(3) + EDITOR_LEAD.format(name=name) + m.group(5) + page[m.end():]
    m = one(r'<div id="editor" class="editor"', page, 'editor root')
    page = page[:m.end()] + ' data-targets="all" data-update="off" data-rid="file"' + page[m.end():]
    if 'tom-select.complete.min.js' not in page:
        raise SiteError('editor page: tom-select is not loaded (the shared page changed?)')
    return page


# The emulator (tools/crucible_emulator.py): site/crucible/emulator/index.html in Crucible's shell. Its modules are
# WebAssembly, which the site's policy does not let run: this page alone may compile it
TRY_PAGE = 'try/index.html'
TRY_CSP = CSP.replace("script-src 'self'", "script-src 'self' 'wasm-unsafe-eval'")
TRY_FRAME = ('<!doctype html>\n<html lang="en">\n<head></head>\n<body >\n'
             '<a class="skip" href="#main">Skip to content</a>\n<header class="site-header"></header>\n{main}\n'
             '<footer class="site-footer"></footer>\n'
             '<script type="module" src="emulator.mjs?v={assets}"></script>\n</body>\n</html>\n')


def try_page(emulator, project, assets, built):
    """The emulator's page in Crucible's shell. No terms first: it installs nothing."""
    main = one(r'<main id="main" class="emu">.*</main>', emulator, 'emulator main').group(0)
    name = html.escape(project['name'])
    page = shell(TRY_FRAME.replace('{main}', main).replace('{assets}', html.escape(assets)), project, assets, built, '../',
                 f'Try {name}', '<body class="page-try">', own=('emulator.css',), terms=False, here=TRY_PAGE)
    if page.count(CSP) != 1 or TRY_CSP == CSP:
        raise SiteError('emulator page: no policy to widen')
    return page.replace(CSP, TRY_CSP)


def emulator(out, project, assets, built):
    """try/: the page, and each radio's module and photo, built in build/emulator-site."""
    import crucible_emulator
    work, to = ROOT / 'build' / 'emulator-site', out / 'try'
    shutil.rmtree(work, ignore_errors=True)
    try:
        radios = crucible_emulator.build_all(work)
    except crucible_emulator.EmulatorError as e:
        raise SiteError(e) from e
    to.mkdir()
    for f in ['radios.json', *(r['wasm'] for r in radios), *(r['photo']['image'] for r in radios if r['photo'])]:
        shutil.copyfile(work / f, to / f)
    for f in ('emulator.mjs', 'core.mjs'):
        shutil.copyfile(crucible_emulator.SRC / f, to / f)
    shutil.copyfile(crucible_emulator.SRC / 'emulator.css', out / 'crucible' / 'emulator.css')
    (out / TRY_PAGE).write_text(try_page((crucible_emulator.SRC / 'index.html').read_text(), project, assets, built))


def local_links(out):
    """Every href and src in the served pages that names a local file names one that is there."""
    bad = []
    pages = [(f, re.sub(r'<script type="application/json" id="i18n">.*?</script>', '', f.read_text(), flags=re.S))
             for f in sorted(out.rglob('*.html'))]
    feed = out / 'data' / 'news.json'
    if feed.exists():		# the posts More adds go into index.html
        pages.append((out / 'index.html', '\n'.join(x['html'] for x in json.loads(feed.read_text())['posts'])))
    for f, text in pages:
        for ref in re.findall(r'(?:href|src)="([^"]*)"', text):
            if not ref or re.match(r'^(?:[a-z][a-z0-9+.-]*:|//|#)', ref, re.I):
                continue
            target = (f.parent / ref.split('#')[0].split('?')[0])
            if target.is_dir():
                target = target / 'index.html'
            if not target.resolve().is_relative_to(out.resolve()) or not target.exists():
                bad.append(f'{f.relative_to(out)}: {ref}')
    if bad:
        raise SiteError('a page links to a missing local file: ' + ', '.join(bad))


def no_upstream_api(out):
    """Take the build service's address out of the served flasher, then fail if any RadioFoundry service is left."""
    app = out / 'static' / 'js' / 'flasher' / 'app.js'
    src = app.read_text()
    if src.count(UPSTREAM_API) != 1:
        raise SiteError('flash page: the API line of app.js changed (the shared page changed?)')
    app.write_text(src.replace(UPSTREAM_API, 'const API = "";	// Crucible: no build service (tools/crucible_site.py)'))
    site = out / 'data' / 'site.json'
    if site.exists() and (json.loads(site.read_text()).get('reports') or {}).get('sentry_dsn'):
        raise SiteError('data/site.json: error reporting is on (reports.sentry_dsn)')
    for f in out.rglob('*'):
        if f.suffix in ('.js', '.html', '.json') and re.search(r'api\.radiofoundry\.org', f.read_text(errors='replace')):
            raise SiteError(f'{f.relative_to(out)}: names a RadioFoundry service')


# News: one Markdown post per update in site/crucible/news/ (CRUCIBLE.md, "News"), newest first on the front page
NEWS_FORMAT = 'crucible-news/1'
NEWS_FIRST = 5			# posts in the page itself; More loads the next NEWS_FIRST from data/news.json
NEWS_NAME = re.compile(r'^(\d{4}-\d{2}-\d{2})-([a-z0-9]+(?:-[a-z0-9]+)*)\.md$')
# {{boards/<id>}} in a post is that radio's name (radio_names): a post names a radio without a radio id in its text
NEWS_BOARD = re.compile(r'\{\{boards/([a-z0-9_]+)\}\}')
# ADR 001's words: no banned term (titles, the front page, the update page). "Codeplug" with a capital C is the editor
# page's name and passes (ADR 001 revision 3); the word for the file stays "channel file"
BANNED = r"\b(flash|bootloader|DFU|stock|(?-i:c)odeplug|beta|upgrade|OEM)\b|n't"


def radio_names(radios):
    """{board id: 'Maker Model'} for the offered radios, as the front page's radio list names them."""
    out = {}
    for r in radios:
        maker = r.get('maker', '')
        model = r.get('model') or r['name'].removeprefix(maker + ' ')
        out.setdefault(r.get('flash', {}).get('board') or r['id'], f'{maker} {model}'.strip())
    return out


def parse_post(name, text, names=None):
    """One post file: the SPDX comment, a front matter (date, title, optional release and seq) and a Markdown body.
    {id, date, title, release, seq, body}; seq orders posts of one day (higher is newer). names (radio_names) fills
    {{boards/<id>}}; an id not in it fails."""
    m = NEWS_NAME.match(name)
    if not m:
        raise SiteError(f'news/{name}: name it YYYY-MM-DD-slug.md (lowercase, digits, hyphens)')
    rest = re.sub(r'^(\s*<!--.*?-->)*\s*', '', text, flags=re.S)
    fm = re.match(r'---\n(.*?)\n---\n', rest, re.S)
    if not fm:
        raise SiteError(f'news/{name}: no front matter between --- lines')
    meta = {}
    for line in fm.group(1).splitlines():
        if line.strip():
            k, sep, v = line.partition(':')
            if not sep or k.strip() not in ('date', 'title', 'release', 'seq'):
                raise SiteError(f'news/{name}: front matter line {line!r} (date, title, release, seq)')
            meta[k.strip()] = v.strip()
    date, slug = m.groups()
    def radio(t):
        if (names or {}).get(t.group(1)) is None:
            raise SiteError(f'news/{name}: {t.group(0)} is not a Crucible radio')
        return names[t.group(1)]
    meta = {k: NEWS_BOARD.sub(radio, v) for k, v in meta.items()}
    if meta.get('date') != date:
        raise SiteError(f'news/{name}: date {meta.get("date")!r} differs from the file name')
    try:
        datetime.date.fromisoformat(date)
    except ValueError:
        raise SiteError(f'news/{name}: {date} is not a date')
    title, release = meta.get('title', ''), meta.get('release', '')
    if not title or len(title.split()) > 10:
        raise SiteError(f'news/{name}: a title of 1 to 10 words')
    if re.search(BANNED, title, re.I):
        raise SiteError(f'news/{name}: the title uses a word ADR 001 does not allow')
    if release and not SAFE.match(release):
        raise SiteError(f'news/{name}: unsafe release tag {release!r}')
    body = NEWS_BOARD.sub(radio, rest[fm.end():]).strip()
    if not body:
        raise SiteError(f'news/{name}: no text')
    return {'id': f'news-{date}-{slug}', 'date': date, 'title': title, 'release': release,
            'seq': int(meta.get('seq') or 0), 'body': body}


def read_news(folder, names=None):
    """Every post in folder, newest first; ids unique."""
    posts = [parse_post(f.name, f.read_text(), names) for f in sorted(Path(folder).glob('*.md'))]
    ids = [x['id'] for x in posts]
    if len(set(ids)) != len(ids):
        raise SiteError('news: two posts with one name')
    return sorted(posts, key=lambda x: (x['date'], x['seq'], x['id']), reverse=True)


def news_date(date):
    d = datetime.date.fromisoformat(date)
    return f'{d.day} {d.strftime("%b")} {d.year}'


def news_html(posts, repo, render):
    """Each post as an <article>: render(markdown) gives the body's HTML (raw HTML in a post is escaped)."""
    out = []
    for x in posts:
        rel = (f'\n\t<p class="news-rel">Release <a href="{html.escape(repo)}/releases/tag/{x["release"]}">'
               f'<code>{x["release"]}</code></a></p>') if x['release'] else ''
        out.append(f'<article class="news-post" id="{x["id"]}">\n\t<p class="news-date"><time datetime="{x["date"]}">'
                   f'{news_date(x["date"])}</time></p>\n\t<h3><a href="#{x["id"]}">{html.escape(x["title"])}</a></h3>\n'
                   f'\t<div class="news-body">{render(x["body"])}</div>{rel}\n</article>')
    return out


def markdown_renderer():
    from markdown_it import MarkdownIt		# site/requirements.txt
    md = MarkdownIt('commonmark', {'html': False, 'linkify': False}).enable('table')	# CommonMark has no tables
    return md.render


def news_atom(posts, items, project):
    """An Atom feed of the posts (news.xml), their HTML as content."""
    base = project['flasher'].rstrip('/') + '/'
    esc = lambda v: html.escape(v, quote=True)
    updated = (posts[0]['date'] if posts else '2026-01-01') + 'T00:00:00Z'
    def absolute(item):		# a feed reader has no page to be relative to: every link in a post is made absolute
        return re.sub(r'((?:href|src)=")([^"]*)"',
                      lambda m: m.group(1) + html.escape(urllib.parse.urljoin(base, html.unescape(m.group(2)))) + '"', item)
    entries = ''.join(
        f'<entry><id>{esc(base)}#{x["id"]}</id><title>{esc(x["title"])}</title><updated>{x["date"]}T00:00:00Z</updated>'
        f'<link href="{esc(base)}#{x["id"]}"/><content type="html">{esc(absolute(item))}</content></entry>\n'
        for x, item in zip(posts, items))
    return (f'<?xml version="1.0" encoding="utf-8"?>\n<feed xmlns="http://www.w3.org/2005/Atom">\n'
            f'<id>{esc(base)}news.xml</id><title>{esc(project["name"])} news</title><updated>{updated}</updated>\n'
            f'<link href="{esc(base)}"/><link rel="self" href="{esc(base)}news.xml"/>'
            f'<author><name>{esc(project["maintainer"])}</name></author>\n{entries}</feed>\n')


EXPERIMENTAL_KEY = 'flash.experimental.note.'
# The Support link (crucible.toml [project] support, Ko-fi): its words in every site/i18n catalog. The pages are English;
# the build takes en.json's text and fails when a language lacks a key or changes its placeholders
SUPPORT_KEYS = ('crucible.support.link', 'crucible.support.line', 'crucible.support.line_link')
KOFI_LOGO = 'crucible/kofi.svg'		# Ko-fi's cup, self-hosted (REUSE.toml): the site loads nothing from other sites


def support_words(catalogs=None):
    """The Support words in English, after checking that every catalog has each key with the same placeholders."""
    catalogs = catalogs or {p.stem: json.loads(p.read_text()) for p in (ROOT / 'site' / 'i18n').glob('[a-z][a-z].json')}
    en = catalogs.get('en', {})
    for key in SUPPORT_KEYS:
        if not en.get(key):
            raise SiteError(f'site/i18n/en.json: {key} missing')
        want = set(re.findall(r'\{\w+\}', en[key]))
        missing = sorted(lang for lang, cat in catalogs.items() if not cat.get(key))
        if missing:
            raise SiteError(f'site/i18n: {key} missing in {", ".join(missing)}')
        bad = sorted(lang for lang, cat in catalogs.items() if set(re.findall(r'\{\w+\}', cat[key])) != want)
        if bad:
            raise SiteError(f'site/i18n: {key} changes its placeholders in {", ".join(bad)}')
    return {k: en[k] for k in SUPPORT_KEYS}


def support_link(project, root, assets, words=None):
    """The footer's Support link with the Ko-fi cup: a plain link, nothing loaded from Ko-fi."""
    words = words or support_words()
    name = html.escape(project['name'])
    text = html.escape(words['crucible.support.link']).replace('{name}', name)
    return (f'<a class="support-link" href="{html.escape(project["support"])}" rel="noopener">'
            f'<img src="{root}{KOFI_LOGO}?v={html.escape(assets)}" alt="" width="16" height="16">{text}</a>')


def support_line(project, words=None):
    """The front page's line: the project is free, and the Ko-fi link."""
    words = words or support_words()
    name = html.escape(project['name'])
    link = (f'<a href="{html.escape(project["support"])}" rel="noopener">'
            f'{html.escape(words["crucible.support.line_link"]).replace("{name}", name)}</a>')
    return html.escape(words['crucible.support.line']).replace('{name}', name).replace('{link}', link)


def experimental_notes(radios, catalogs=None):
    """Each experimental radio's note has its site/i18n key (EXPERIMENTAL_KEY + id), the English the same as
    crucible.toml's, so the flasher and the editor show it in every language; a stale or missing key fails the build."""
    catalogs = catalogs or {p.stem: json.loads(p.read_text()) for p in (ROOT / 'site' / 'i18n').glob('[a-z][a-z].json')}
    for r in radios:
        note = (r.get('experimental') or {}).get('note')
        if not note:
            continue
        key = EXPERIMENTAL_KEY + r['id']
        if catalogs.get('en', {}).get(key) != note:
            raise SiteError(f'site/i18n/en.json {key}: must be crucible.toml [[experimental]] {r["id"]}\'s note')
        missing = sorted(lang for lang, cat in catalogs.items() if not cat.get(key))
        if missing:
            raise SiteError(f'site/i18n: {key} missing in {", ".join(missing)}')


IMAGE_TITLE_KEY = 'flash.image.title.'
IMAGE_NOTE_KEY = 'flash.image.note.'


def image_texts(radios, variants, catalogs=None):
    """A radio's second images (crucible.toml [[variants]], ADR 013 D6) as radios.json images: [{id, title, note}],
    for the flasher's Image choice. Each title has its site/i18n key (IMAGE_TITLE_KEY + id) and each note its own
    (IMAGE_NOTE_KEY + board.id), the English the same as crucible.toml's, in every language; else the build fails."""
    catalogs = catalogs or {p.stem: json.loads(p.read_text()) for p in (ROOT / 'site' / 'i18n').glob('[a-z][a-z].json')}
    by_id = {r['id']: r for r in radios}
    for v in variants:
        r = by_id.get(v['board'])
        if r is None:
            continue
        for key, english in ((IMAGE_TITLE_KEY + v['id'], v['title']), (IMAGE_NOTE_KEY + f'{v["board"]}.{v["id"]}', v['note'])):
            if catalogs.get('en', {}).get(key) != english:
                raise SiteError(f'site/i18n/en.json {key}: must be crucible.toml [[variants]] {v["board"]}:{v["id"]}\'s '
                                f'{"title" if key.startswith(IMAGE_TITLE_KEY) else "note"}')
            missing = sorted(lang for lang, cat in catalogs.items() if not cat.get(key))
            if missing:
                raise SiteError(f'site/i18n: {key} missing in {", ".join(missing)}')
        r.setdefault('images', []).append({'id': v['id'], 'title': v['title'], 'note': v['note']})


def front_page(template, project, radios, assets, built, news='', news_more='', release=''):
    """Crucible's front page (site/crucible/installer/page.html): the browser gate, the terms, the Install and Update
    doors and the news (the newest posts as HTML; news_more the More button's markup, or empty when every post is shown)."""
    items = []
    for r in sorted(radios, key=lambda r: r.get('order', 0)):
        maker, model = r.get('maker', ''), r.get('model') or r['name'].removeprefix(r.get('maker', '') + ' ')
        also = ', '.join(a.removeprefix(maker + ' ') for a in r.get('also', []))
        small = html.escape(maker + (f' · also {also}' if also else ''))
        # crucible.toml [[experimental]] and [[paused]]: the Experimental mark, with the note on the line under it
        note = (r.get('experimental') or r.get('paused') or {}).get('note')
        tag = ' <span class="radio-flag">Experimental</span>' if note else ''
        line = f'<span class="radio-note">{html.escape(note)}</span>' if note else ''
        cls = ' class="radio-experimental"' if note else ''
        items.append(f'\t\t\t<li{cls}>{html.escape(model)}{tag} <small>{small}</small>{line}</li>')
    fill = {k: html.escape(project[k]) for k in ('name', 'tagline', 'repo', 'issues', 'upstream', 'maintainer', 'community')}
    fill.update(csp=CSP, rf_flash=RF_FLASH, nav=nav('', extra=f'<a class="band-out" href="{html.escape(project["repo"])}">GitHub'
                                 '<svg viewBox="0 0 24 24" aria-hidden="true"><use href="#out"/></svg></a>'), news=news, news_more=news_more, release=release, assets=html.escape(assets), built=html.escape(built), radios='\n'.join(items),
                repo_slug=html.escape(project['repo'].removeprefix('https://github.com/')))
    if project.get('support'):
        fill.update(support_line=f'<p class="support-line">{support_line(project)}</p>',
                    support_link=f'<p class="support">{support_link(project, "", assets)}</p>')
    else:
        fill.update(support_line='', support_link='')
    page = re.sub(r'\{\{(\w+)\}\}', lambda m: fill[m.group(1)], template)
    if not items:
        raise SiteError('front page: no radios')
    return page


def build(out, packages, github, site_out=None):
    cfg = crucible.config(ROOT)
    project = cfg['project']
    boards = crucible.listed_ids(ROOT)		# the radios Crucible ships and the paused ones ([[paused]])
    repo_slug = project['repo'].removeprefix('https://github.com/')
    with tempfile.TemporaryDirectory() as tmp:
        site = Path(site_out) if site_out else Path(tmp) / 'site'
        if not site_out:
            subprocess.run([sys.executable, str(ROOT / 'site' / 'build.py'), '--out', str(site),
                            '--repo-url', project['repo']], check=True, stdout=subprocess.DEVNULL)
        if out.exists():
            shutil.rmtree(out)
        out.mkdir(parents=True)
        shutil.copytree(site / 'static', out / 'static')
        (out / 'data').mkdir()
        for name in ('features.json', 'variants.json', 'flash-boards.json', 'f4-stub.json', 'c7000-stub.json', 'releases.json'):
            shutil.copy2(site / 'data' / name, out / 'data' / name)
        radios = json.loads((site / 'data' / 'radios.json').read_text())
        everything = radios['radios']
        radios['radios'] = [r for r in radios['radios'] if r.get('id') in boards or r.get('flash', {}).get('board') in boards]
        radios['planned'] = []
        # radios Crucible packages but never lists ([[hidden]]): a key of their own, which only the flasher reads, to
        # install one when the radio connected for its under radio turns out to be it. Its board's bring-up notice
        # is for an owner's supervised first write, not this path, so it is left out
        under = {e['id']: e['under'] for e in crucible.hidden(ROOT)}
        radios['hidden'] = [dict(r, hidden={'under': under[r['id']]},
                                 flash={k: v for k, v in r['flash'].items() if k != 'notice'})
                            for r in everything if r.get('id') in under]
        crucible.mark_paused(radios['radios'])
        # experimental radios ([[experimental]]): the mark and the note; the note replaces the board's bring-up notice,
        # which is for an owner's supervised first write, not a release
        crucible.mark_experimental(radios['radios'])
        experimental_notes(radios['radios'])
        for r in radios['radios']:
            if r.get('experimental'):
                r['flash'].pop('notice', None)
        # second images ([[variants]]): the Image choice of a release install or update, in every language
        image_texts(radios['radios'], crucible.variants(ROOT))
        # radios the editor reads and writes with no image of ours: a key of their own, which the flasher never reads
        radios['editor'] = crucible.editor_radios(radios['radios'])
        modes = update_mode()
        for r in radios['radios'] + radios['hidden']:		# the update-mode steps in Crucible's words replace the shared ones
            mode = modes.get(r.get('id'))
            if mode:
                r['flash']['bootloader'] = mode
        (out / 'data' / 'radios.json').write_text(json.dumps(radios))
        card = install_card(boards, radios['radios'])
        (out / 'data' / 'install-card.json').write_text(json.dumps(card, indent=1) + '\n')
        info = json.loads((site / 'data' / 'site.json').read_text())
        commit = subprocess.run(['git', 'rev-parse', '--short=8', 'HEAD'], cwd=ROOT, capture_output=True,
                                text=True).stdout.strip()
        info.update({'version': f'crucible-{commit}', 'branch': '', 'repo': project['repo'], 'community': '', 'release': '', 'beta': '', 'reports': {'sentry_dsn': ''}})
        info.pop('tool', None)
        (out / 'data' / 'site.json').write_text(json.dumps(info, indent=1))
        shutil.copytree(ROOT / 'site' / 'crucible', out / 'crucible',
                        ignore=shutil.ignore_patterns('page.html', 'radios', 'news', 'docs', 'emulator', 'tools', 'help',
                                                       'compatibility', *PRIVATE))
        brand = ROOT / 'docs' / 'crucible' / 'brand'
        for size in (32, 180, 512):
            shutil.copy2(brand / f'hot-core-icon-{size}.png', out / 'crucible' / f'icon-{size}.png')
        flash = (site / 'flash' / 'index.html').read_text()
        assets = re.search(r'\?v=([0-9a-f]+)', flash).group(1)
        built = f'{project["name"]} {commit} · page built {info.get("built", "")}'
        (out / 'update.html').write_text(crucible_page(flash, project, assets, built))
        (out / SAT_PAGE).parent.mkdir(parents=True)
        (out / SAT_PAGE).write_text(satellite_page((site / SAT_PAGE).read_text(), project, assets, built))
        (out / VOICE_PAGE).parent.mkdir(parents=True)
        (out / VOICE_PAGE).write_text(voice_page((site / VOICE_PAGE).read_text(), project, assets, built))
        (out / EDITOR_PAGE).parent.mkdir(parents=True)
        (out / EDITOR_PAGE).write_text(editor_page((site / 'codeplug' / 'index.html').read_text(), project, assets, built))
        emulator(out, project, assets, built)
        no_upstream_api(out)
        template = (ROOT / 'site' / 'crucible' / 'installer' / 'page.html').read_text()
        posts = read_news(ROOT / 'site' / 'crucible' / 'news', radio_names(radios['radios']))
        items = news_html(posts, project['repo'], markdown_renderer())
        feed = {'format': NEWS_FORMAT, 'first': NEWS_FIRST,
                'posts': [{k: x[k] for k in ('id', 'date', 'title', 'release')} | {'html': item}
                          for x, item in zip(posts, items)]}
        (out / 'data' / 'news.json').write_text(json.dumps(feed, ensure_ascii=False, indent=1) + '\n')
        (out / 'news.xml').write_text(news_atom(posts, items, project))
        more = ('<button class="btn quiet" type="button" id="news-more" data-feed="data/news.json">More notes</button>'
                if len(items) > NEWS_FIRST else '')
        front = (template, '\n'.join(items[:NEWS_FIRST]), more)
    releases = [local_release(p) for p in packages]
    tools = read_tools()
    published = {}		# fails closed: without GitHub no tool counts as released (tools_page)
    if github:
        releases += github_releases(repo_slug, ROOT / 'build' / 'crucible-releases')
        for t in tools:
            published[t['id']] = check_tool_release(t, tool_release(repo_slug, t['tag']))
            if not published[t['id']]:
                print(f'crucible site: {t["tag"]} is not released yet; the Tools page shows no downloads', file=sys.stderr)
    else:
        print('crucible site: no GitHub check; the Tools page shows no downloads', file=sys.stderr)
    (out / TOOLS_PAGE).write_text(tools_page(tools, project, assets, built, published))
    help_html = help_page(project, radios['radios'], assets, built)
    lint_page(one(r'<main id="main" class="hx">.*</main>', help_page(project, radios['radios'], assets, built, own=True),
                  'help main').group(0), HELP_PAGE)
    (out / HELP_PAGE).parent.mkdir(parents=True, exist_ok=True)
    (out / HELP_PAGE).write_text(help_html)
    links = testlinks.read_catalog(testlinks.CATALOG, set(boards) | set(under), crucible.variants(ROOT), project)
    read = {}
    index, features = write_releases(releases, out, set(boards) | set(under), repo_slug, crucible.paused(ROOT),
                                     crucible.variants(ROOT), testlinks.unlisted(links), read)
    (out / 'index.html').write_text(front_page(front[0], project, radios['radios'], assets, built, front[1], front[2],
                                               release_line(index)))
    test_links(out, links, read, index, project, radios['radios'], assets, built)
    docs(out, project, boards, radios['radios'], assets, built, index, features)
    write_matrix(out, project, boards, {'releases': [dict(r, images=[dict(i, features=features.get((r['tag'], i['image'])))
                                                               for i in r['images']]) for r in index['releases']]},
                 assets, built)
    offer_packs(out)
    after_update(out)
    local_links(out)
    no_private_files(out)
    for page in (HELP_PAGE, MATRIX_PAGE, 'index.html', 'update.html'):
        page_anchors(out, page)
        page_routes(out, page, {r['id'] for r in radios['radios']})
    return index


# A test link's page (crucible_testlinks.py): test/<tag>/<slug>/index.html, three folders under the root
TEST_FRAME = (TOOLS_FRAME.replace('"../static/', '"../../../static/')
              .replace('</body>', '<script type="module" src="../../../crucible/testlink.js?v={assets}"></script>\n</body>'))


# Source files under site/crucible/ that are never served: the test link catalog (its source is in the public
# repository, but the site does not hand out a list of its links) and editor or tool leftovers beside it
PRIVATE = ('*.toml', '*.bak', '*.orig', '*.rej', '*.tmp', '*.swp', '*~', '.*')


def no_private_files(out):
    """Fail the build if the served folder holds a catalog, a TOML file or a backup or hidden file."""
    bad = sorted(str(f.relative_to(out)) for f in out.rglob('*')
                 if f.is_file() and any(f.match(p) for p in PRIVATE))
    if bad:
        raise SiteError('private or backup files in the served folder: ' + ', '.join(bad[:10]))


def test_links(out, catalog, read, index, project, radios, assets, built):
    """Each test link's page and link.json (crucible_testlinks.py). A link whose release this build has no package of
    gets its page all the same, saying the firmware is not here: a build without a local package still passes."""
    try:
        items = testlinks.resolve(catalog, read, index)
    except testlinks.LinkError as e:
        raise SiteError(str(e)) from None
    names = radio_names(radios)
    images = {(v['board'], v['id']): v['title'] for v in crucible.variants(ROOT)}
    for item in items:
        if item['state'] == 'missing':
            print(f'crucible site: test link {testlinks.link_id(item["entry"])}: release {item["entry"]["release"]} '
                  'is not in this build (no --package for it?); its page says the firmware is not here', file=sys.stderr)

    def page(main, title):
        frame = TEST_FRAME.replace('{main}', main).replace('{assets}', html.escape(assets))
        return shell(frame, project, assets, built, '../../../', html.escape(title),
                     '<body class="page-help page-test" data-root="../../../" data-home="../../../">',
                     'This page works in each browser. ', own=('help.css', 'testlink.css'), terms=False)
    labels = {r['flash']['board']: r['flash'].get('build_options') or [] for r in radios if r.get('flash', {}).get('board')}
    for item in items:
        lint_page(testlinks.page_main(item, names, project, images, own=True, labels=labels), 'test link page')
    testlinks.write_site(out, items, names, project, page, images, labels)


def after_update(out):
    """The flasher's offer after a satellite-capable install (`${HOME}tools/satellite/index.html`, from update.html
    with data-home="") lands on the page this build made."""
    for js in ('app.js', 'c7000ui.js'):
        if '`${HOME}' + SAT_PAGE + '`' not in (out / 'static' / 'js' / 'flasher' / js).read_text():
            raise SiteError(f'{js}: the satellite offer changed (the shared page changed?)')
    if 'data-home=""' not in (out / 'update.html').read_text() or not (out / SAT_PAGE).is_file():
        raise SiteError(f'update.html: the satellite offer does not reach {SAT_PAGE}')


def test_voice_packs(d, man):
    """Release voice packs: copied under releases/<tag>/voice/, one list entry per language and name (the newest
    version, a full release's copy over a test release's), a tampered pack refused, the page pointed at the list."""
    clips = voice_pack.say_fixture_clips()
    def pack(lang, version):
        return voice_pack.pack_bytes(clips, lang, 'Crucible', version)
    def release(tag, prerelease, packs, entries=None):
        f = {'i.bin': b'\x01\x02\x03', 'i.json': json.dumps(man).encode()}
        f.update({f'voice/{n}': b for n, b in packs.items()})
        voice = entries if entries is not None else [
            {'file': f'voice/{n}', 'sha256': sha256(b)} | {k: voice_pack.parse(b)[0][k] for k in ('lang', 'name', 'version', 'size')}
            for n, b in packs.items()]
        f['build.json'] = json.dumps({'version': tag, 'prerelease': prerelease, 'voice': voice, 'images': [
            {'board': 'b1', 'options': {}, 'image': 'i.bin', 'manifest': 'i.json'}]}).encode()
        f['SHA256SUMS'] = ''.join(f'{sha256(f[n])}  {n}\n' for n in f if n not in ('build.json',)).encode()
        z = d / f'crucible-{tag}.zip'
        with zipfile.ZipFile(z, 'w') as zf:
            for n, b in f.items():
                zf.writestr(n, b)
        Path(str(z) + '.sha256').write_text(f'{sha256(z.read_bytes())}  {z.name}\n')
        return local_release(z)
    rels = [release('v0.9.0', False, {'en.cvp': pack('en', 1)}), release('v0.10.0', True, {'en.cvp': pack('en', 2), 'es.cvp': pack('es', 1)}),
            release('v0.10.1', False, {'es.cvp': pack('es', 1)})]
    out = d / 'vout'
    write_releases(rels, out, {'b1'}, 'o/r')
    listed = json.loads((out / 'releases' / VOICE_INDEX).read_text())
    assert listed['format'] == VOICE_FORMAT
    assert [(p['lang'], p['version'], p['release'], p['file']) for p in listed['packs']] == [
        ('en', 2, 'v0.10.0', 'v0.10.0/voice/en.cvp'), ('es', 1, 'v0.10.1', 'v0.10.1/voice/es.cvp')]
    assert sha256((out / 'releases' / 'v0.10.0' / 'voice' / 'en.cvp').read_bytes()) == listed['packs'][0]['sha256']
    # the page: pointed at the list when there is one; the file picker alone when not
    page = out / VOICE_PAGE
    page.parent.mkdir(parents=True)
    page.write_text('<section class="wrap section voice-pack" id="voice-pack" hidden>')
    assert offer_packs(out) and 'id="voice-pack" data-packs="../../releases/voice.json" hidden' in page.read_text()
    bare = d / 'vbare'
    write_releases([local_release(d / 'crucible-t-1.zip')], bare, {'b1'}, 'o/r')
    assert not (bare / 'releases' / VOICE_INDEX).exists() and not offer_packs(bare)
    # refused: a pack whose bytes are not the ones listed, an unsafe name, a pack the firmware would not accept
    good = pack('en', 3)
    entry = {'file': 'voice/en.cvp', 'sha256': sha256(good)} | {k: voice_pack.parse(good)[0][k] for k in ('lang', 'name', 'version', 'size')}
    cut = good[:-1]
    for tag, packs, entries in (('v1.0.0', {'en.cvp': good}, [dict(entry, sha256='0' * 64)]),
                                ('v1.0.1', {'en.cvp': good}, [dict(entry, file='voice/../en.cvp')]),
                                ('v1.0.2', {'en.cvp': cut}, [dict(entry, sha256=sha256(cut))]),
                                ('v1.0.3', {'en.cvp': good}, [dict(entry, version=4)])):
        r = release(tag, False, packs, entries)
        try:
            read_package(r['zip'], sha256(r['zip'].read_bytes()), {'b1'})
        except SiteError:
            pass
        else:
            raise AssertionError(f'{tag}: a bad voice pack accepted')


def test_tools(proj, banned, sentences):
    """The Tools page: the pins, the release check, the words, and no download link before the release is out."""
    tools = read_tools()
    t = tools[0]
    assert t['tag'] == f'{t["id"]}-v{t["version"]}' and not t['tag'].startswith('crucible-')
    names = [f['file'] for f in tool_files(t)]
    # the firmware reader takes only crucible-*.zip with a .sha256 sidecar: a tool release is never firmware
    assert not [n for n in names if n.startswith('crucible-') and n.endswith('.zip')], names
    page = tools_page(tools, proj, '1', 'v', {t['id']: True})		# the release checked against tools.toml
    url = f'{proj["repo"].rstrip("/")}/releases/download/{t["tag"]}/'
    assert f'{proj["repo"]}/releases/tag/{t["tag"]}' in page and f'{proj["repo"]}/blob/{t["tag"]}/{t["readme"]}' in page
    for f in tool_files(t):
        assert f'href="{url}{f["file"]}"' in page, f'the Tools page links {f["file"]}'
    for d in t['download']:
        assert d['sha256'] in page and f'Download for {d["system"]}' in page
    assert page.count('aria-current="page"') == 1 and f'href="../{TOOLS_PAGE}" aria-current="page"' in page
    assert CSP in page and 'crucible/tools.css' in page and '<script src=' not in page and TERMS_FIRST[:20] not in page
    assert re.search(r'Version <b>' + re.escape(t['version']) + '</b>', page)
    main = one(r'<main id="main">.*</main>', page, 'tools main').group(0)
    for para in re.findall(r'<(?:p|li|h[1-4]|dd|span)[^>]*>(.*?)</(?:p|li|h[1-4]|dd|span)>', main, re.S):
        for x in sentences(re.sub(r'<code[^>]*>.*?</code>', 'X', para, flags=re.S)):
            assert not re.search(banned, x, re.I) and len(x.split()) <= 25, f'Tools page: {x}'
    # fails closed: no GitHub check (None, as --no-github builds), no release yet (False), or anything but True
    for state in (None, {}, {t['id']: False}, {t['id']: 'yes'}):
        quiet = tools_page(tools, proj, '1', 'v', state)
        main = one(r'<main id="main">.*</main>', quiet, 'tools main').group(0)
        assert '/releases/' not in main and t['tag'] not in re.sub(r'<code>.*?</code>', '', main), f'{state}: a link to the release'
        assert 'not on the release page yet' in main and f'{proj["repo"]}/blob/main/{t["readme"]}' in main, state
        assert not [f for f in tool_files(t) if f'href="{url}{f["file"]}"' in quiet], state
    assets = {f['file']: (f['size'], f['sha256']) for f in tool_files(t)}
    assert check_tool_release(t, assets) and check_tool_release(t, None) is False
    for bad in ({**assets, names[0]: (1, assets[names[0]][1])}, {k: v for k, v in assets.items() if k != names[-1]}):
        try:
            check_tool_release(t, bad)
        except SiteError:
            pass
        else:
            raise AssertionError('a release that differs from tools.toml passed')
    assert tool_release('o/r', t['tag'], lambda path: None) is None
    assert tool_release('o/r', t['tag'], lambda path: {'draft': True, 'assets': []}) is None
    got = tool_release('o/r', t['tag'], lambda path: {'assets': [{'name': 'a', 'size': 2, 'digest': 'sha256:' + 'f' * 64}]})
    assert got == {'a': (2, 'f' * 64)}
    with tempfile.TemporaryDirectory() as d:
        src = (TOOLS_DIR / 'tools.toml').read_text()
        for old, new, why in ((f'tag = "{t["tag"]}"', 'tag = "v9.9.9"', 'a firmware tag'),
                              (f'file = "{names[0]}"', 'file = "crucible-x.zip"', 'a firmware file name'),
                              ('system = "Windows"', 'system = "Solaris"', 'an unknown system'),
                              (f'sha256 = "{t["download"][0]["sha256"]}"', 'sha256 = ""', 'no SHA-256')):
            assert old in src, old
            (Path(d) / 'tools.toml').write_text(src.replace(old, new, 1))
            try:
                read_tools(Path(d) / 'tools.toml')
            except SiteError:
                pass
            else:
                raise AssertionError(f'tools.toml with {why} passed')


def test_matrix(proj):
    """The compatibility page from made-up builds (crucible_matrix.fixture, offline): in Crucible's shell with no
    terms, its own words pass the STE lint, no private string, each build its own anchor, and the help page's link
    lands on the radio or on the version choice."""
    import crucible_matrix
    crucible_matrix.self_test()
    model = crucible_matrix.model(crucible_matrix.fixture())
    page, main = matrix_page(proj, model, '1', 'v')
    lint_page(crucible_matrix.own_words(main), MATRIX_PAGE)
    assert not crucible_matrix.private(page), crucible_matrix.private(page)
    assert CSP in page and TERMS_FIRST[:20] not in page, 'the compatibility page asks for no terms'
    assert 'crucible/compat.js' in page and 'crucible/compat.css' in page and 'crucible/help.css' in page
    for b in ('za', 'zb', 'zc'):
        assert f'id="radio-{b}"' in page and f'data-col="{b}"' in page
    assert 'id="find"' in page and 'id="matrix"' in page
    assert f'href="../{HELP_PAGE}#radio-za-gd"' in page and f'href="../{HELP_PAGE}#radio-za-at"' in page


def test_help(proj, real_radios):
    """The recovery and support page: every radio has its words, a radio of two versions shows both, an unconfirmed
    way back says so, the page needs no terms, its words pass the STE lint, and pages that hold work open it in a new
    tab."""
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        radios = [{'id': 'r1', 'maker': 'M', 'model': 'One', 'name': 'M One', 'order': 1, 'flash': {'board': 'r1'}},
                  {'id': 'r2', 'maker': 'M', 'model': 'Two', 'name': 'M Two', 'order': 2, 'flash': {'board': 'r2'},
                   'experimental': {'note': 'Still in tests.'}}]
        (d / 'r1').mkdir()
        (d / 'r1' / 'recovery.toml').write_text('restore_state = "site"\nrestore = "Click **Troubleshooting**."\ncodec = "C."\n')
        try:
            help_page(proj, radios, '1', 'v', words_dir=d, modes={})
        except SiteError as e:
            assert 'r2' in str(e) and 'missing' in str(e), e
        else:
            raise AssertionError('a radio without recovery words was accepted')
        (d / 'r2').mkdir()
        (d / 'r2' / 'recovery.toml').write_text('codec = "C."\nlimits = ["L."]\n[[variant]]\ncode = "A"\ntitle = "A version"\n'
                                                'restore_state = "unconfirmed"\nrestore = "Ask."\n[[variant]]\ncode = "B"\n'
                                                'title = "B version"\nrestore_state = "site"\nrestore = "Do it."\n')
        page = help_page(proj, radios, '1', 'v', words_dir=d, modes={'r1': ['Hold a key.']})
        assert '<b>Troubleshooting</b>' in page and 'Hold a key.' in page
        assert page.index('id="radio-r1"') < page.index('id="radio-r2"'), 'radios in their order'
        assert 'id="radio-r2-a"' in page and 'id="radio-r2-b"' in page and 'Not confirmed' in page
        assert 'Still in tests.' in page and 'radio-flag' in page
        assert 'href="../update.html#help&amp;radio=r1" data-flow' in page, 'Troubleshooting for the radio, through the gate'
        (d / 'r1' / 'recovery.toml').write_text('restore_state = "maybe"\nrestore = "x"\ncodec = "C."\n')
        try:
            help_page(proj, radios, '1', 'v', words_dir=d, modes={})
        except SiteError:
            pass
        else:
            raise AssertionError('an unknown restore state was accepted')
    page = help_page(proj, real_radios, '1', 'v')
    # a way back that no person has confirmed on the radio says so, for each version of it, and points to a person
    for r in real_radios:
        if r.get('variant_of'):
            continue
        rec = read_recovery(r['id'])
        for v in rec.get('variant') or [rec]:
            if v['restore_state'] == 'unconfirmed':
                part = f'radio-{r["id"]}' + (f'-{v["code"].lower()}' if v is not rec else '')
                block = one(rf'id="{part}".*?</dl>', page, part).group(0)
                assert 'hx-state-unconfirmed' in block and 'ask ' in block.lower(), f'{part}: unconfirmed, and asks for a person'
    assert CSP in page and TERMS_FIRST[:20] not in page, 'the help page asks for no terms'
    assert 'crucible/help.js' in page and 'crucible/help.css' in page
    assert f'href="../{HELP_PAGE}" aria-current="page"' in page
    main = one(r'<main id="main" class="hx">.*</main>', help_page(proj, real_radios, '1', 'v', own=True), 'help main').group(0)
    lint_page(main, HELP_PAGE)
    for rid in ('does-not-start', 'update-stopped', 'not-found', 'manufacturer', 'no-voice', 'ask', 'radios'):
        assert f'id="{rid}"' in page, f'the help page has #{rid}'
    # a page that holds work opens help in a new tab; the others do not
    assert f'href="{HELP_PAGE}"{NEW_TAB}' in nav('', keep=True) and NEW_TAB not in nav('')
    # the band's links on a phone: three, two or one to a row, and never one link alone on a row (#506): eight, on the
    # shell pages and the front page alike
    band = one(r'<nav class="cx-nav".*?</nav>', page, 'help band').group(0)
    n = band.count('<a ')
    assert n == len(NAV) + 1 and n % 3 != 1 and n % 2 == 0, f'{n} links in the band leave one alone on a phone row'
    assert NEW_TAB in HELP_LINE and f'href="{HELP_PAGE}"' in HELP_LINE
    assert 'help' in CARD_PAGE, 'the #help route has its page title'
    # the installer's routes the help page links (page_anchors skips them): each task is one releaseTask takes, each
    # radio one the page offers, and a wrong one fails the build
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / 'static' / 'js' / 'flasher').mkdir(parents=True)
        (d / 'static' / 'js' / 'flasher' / 'app.js').write_bytes((ROOT / 'site' / 'static' / 'js' / 'flasher' / 'app.js').read_bytes())
        assert {'install', 'backup', 'restore', 'help'} <= flasher_tasks(d), 'the flasher takes #help'
        ids = {r['id'] for r in real_radios}
        (d / 'help').mkdir()
        (d / HELP_PAGE).write_text(page)
        page_routes(d, HELP_PAGE, ids)
        routes = set(re.findall(r'update\.html#help&amp;radio=(\w+)', page))
        assert routes == {r['id'] for r in real_radios if not r.get('variant_of')}, f'Troubleshooting for each radio: {routes}'
        assert 'href="../update.html#help" data-flow' in page, 'Troubleshooting without a radio'
        one_id, two_id = sorted(ids)[:2]
        for wrong in ('../update.html#helper', '../update.html#help&amp;radio=nosuch',
                      f'../update.html#help&amp;radio={one_id}&amp;radio={two_id}'):
            (d / HELP_PAGE).write_text(f'<a href="{wrong}">x</a>')
            try:
                page_routes(d, HELP_PAGE, ids)
            except SiteError:
                pass
            else:
                raise AssertionError(f'a wrong installer route passed: {wrong}')
    try:
        lint_page('<main><p>Please use the flashing tool.</p></main>', 'x')
    except SiteError:
        pass
    else:
        raise AssertionError('the help lint passed unapproved words')


def self_test():
    assert sidecar_digest('a' * 64 + '  x.zip\n', 'x.zip') == 'a' * 64
    # the test link catalog and leftovers never reach the served folder (the copy ignores them, the guard fails)
    ignored = shutil.ignore_patterns(*PRIVATE)('.', ['test-links.toml', 'crucible.css', 'testlink.js', 'a.bak',
                                                     '.test-links.toml.x.tmp', 'b~', 'c.swp', 'page.orig'])
    assert ignored == {'test-links.toml', 'a.bak', '.test-links.toml.x.tmp', 'b~', 'c.swp', 'page.orig'}, ignored
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / 'crucible').mkdir()
        (Path(d) / 'crucible' / 'crucible.css').write_text('x')
        no_private_files(Path(d))
        (Path(d) / 'crucible' / 'test-links.toml').write_text('x')
        try:
            no_private_files(Path(d))
        except SiteError as e:
            assert 'test-links.toml' in str(e)
        else:
            raise AssertionError('a served catalog passed')
    assert sidecar_digest('b' * 64 + '\n', 'x.zip') == 'b' * 64
    try:
        sidecar_digest('c' * 64 + '  y.zip\n', 'x.zip')
    except SiteError:
        pass
    else:
        raise AssertionError('sidecar for another file accepted')
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        man = {'board': 'b1', 'git': 'abc1234', 'git_time': 5, 'image': {'size': 3}}
        files = {'i.bin': b'\x01\x02\x03', 'i.json': json.dumps(man).encode()}
        files['build.json'] = json.dumps({'version': 'v', 'images': [
            {'board': 'b1', 'options': {'POWER': '5w'}, 'image': 'i.bin', 'manifest': 'i.json'},
            {'board': 'other', 'options': {}, 'image': 'i.bin', 'manifest': 'i.json'}]}).encode()
        files['SHA256SUMS'] = ''.join(f'{sha256(files[n])}  {n}\n' for n in ('i.bin', 'i.json')).encode()
        zpath = d / 'crucible-t-1.zip'
        with zipfile.ZipFile(zpath, 'w') as z:
            for n, b in files.items():
                z.writestr(n, b)
        digest = sha256(zpath.read_bytes())
        Path(str(zpath) + '.sha256').write_text(f'{digest}  {zpath.name}\n')
        out = d / 'out'
        index, _ = write_releases([local_release(zpath)], out, {'b1'}, 'o/r')
        assert index['releases'][0]['tag'] == 'crucible-t-1'
        assert local_release('x/crucible-v0.1.0.zip') | {'zip': None} == {'tag': 'v0.1.0', 'name': 'v0.1.0', 'prerelease': True,
                                                                       'published': '', 'url': '', 'notes': '', 'zip': None}
        for flag in (True, False):
            vzip = d / f'crucible-v0.1.{int(flag)}.zip'
            with zipfile.ZipFile(vzip, 'w') as z:
                z.writestr('build.json', json.dumps({'version': vzip.stem[9:], 'prerelease': flag}))
            assert local_release(vzip)['tag'] == vzip.stem[9:] and local_release(vzip)['prerelease'] is flag
        assert [i['board'] for i in index['releases'][0]['images']] == ['b1'], 'only Crucible boards'
        assert (out / 'releases' / 'crucible-t-1' / 'i.bin').read_bytes() == b'\x01\x02\x03'
        assert index['releases'][0]['images'][0]['options'] == {'POWER': '5w'}
        assert 'variant' not in index['releases'][0]['images'][0], 'the normal image has no variant key'
        # a variant image ([[variants]]): build.json and its manifest name it; the normal image may report custom
        def variant_zip(name, entries):
            vf = {'i.bin': files['i.bin']}
            for (fname, said) in entries:
                vf[fname] = json.dumps(dict(man, variant=said)).encode()
            vf['build.json'] = json.dumps({'version': 'v', 'images': [
                {'board': 'b1', 'options': {}, 'image': 'i.bin', 'manifest': fname, **({'variant': v} if v else {})}
                for (fname, said), v in zip(entries, (None, 'repeater'))]}).encode()
            vf['SHA256SUMS'] = ''.join(f'{sha256(vf[n])}  {n}\n' for n in vf if n != 'build.json').encode()
            vz = d / name
            with zipfile.ZipFile(vz, 'w') as z:
                for n, blob in vf.items():
                    z.writestr(n, blob)
            Path(str(vz) + '.sha256').write_text(f'{sha256(vz.read_bytes())}  {vz.name}\n')
            return vz
        vrel = [local_release(variant_zip('crucible-v0.9.1.zip', [('n.json', 'custom'), ('r.json', 'repeater')]))]
        vix, _ = write_releases(vrel, d / 'vout', {'b1'}, 'o/r', variants=[{'board': 'b1', 'id': 'repeater'}])
        assert [i.get('variant') for i in vix['releases'][0]['images']] == [None, 'repeater']
        for other in ([], [{'board': 'b2', 'id': 'repeater'}], [{'board': 'b1', 'id': 'other'}]):
            vix, _ = write_releases(vrel, d / 'vout2', {'b1'}, 'o/r', variants=other)
            assert [i.get('variant') for i in vix['releases'][0]['images']] == [None], 'a variant not in [[variants]]'
        try:
            write_releases([local_release(variant_zip('crucible-v0.9.2.zip', [('n.json', 'custom'), ('r.json', 'custom')]))],
                           d / 'vbad', {'b1'}, 'o/r', variants=[{'board': 'b1', 'id': 'repeater'}])
        except SiteError:
            pass
        else:
            raise AssertionError('a variant image whose manifest is not that variant accepted')
        # a paused radio ([[paused]] last 0.5.1): offered from v0.5.1, not from v0.5.2 even when its package has it
        pz = []
        for v in ('v0.5.1', 'v0.5.2'):
            pf = {'i.bin': files['i.bin'], 'build.json': json.dumps({'version': v, 'images': [
                {'board': b, 'options': {}, 'image': 'i.bin', 'manifest': f'{b}.json'} for b in ('b1', 'p1')]}).encode()}
            pf.update({f'{b}.json': json.dumps(dict(man, board=b)).encode() for b in ('b1', 'p1')})
            pf['SHA256SUMS'] = ''.join(f'{sha256(pf[n])}  {n}\n' for n in ('i.bin', 'b1.json', 'p1.json')).encode()
            pzip = d / f'crucible-{v}.zip'
            with zipfile.ZipFile(pzip, 'w') as z:
                for n, b in pf.items():
                    z.writestr(n, b)
            Path(str(pzip) + '.sha256').write_text(f'{sha256(pzip.read_bytes())}  {pzip.name}\n')
            pz.append(local_release(pzip))
        pix, _ = write_releases(pz, d / 'pout', {'b1', 'p1'}, 'o/r', [{'id': 'p1', 'last': '0.5.1', 'note': 'n'}])
        assert {r['tag']: [i['board'] for i in r['images']] for r in pix['releases']} == {
            'v0.5.1': ['b1', 'p1'], 'v0.5.2': ['b1']}, 'a paused radio stops at its last release'
        try:
            read_package(zpath, '0' * 64, {'b1'})
        except SiteError:
            pass
        else:
            raise AssertionError('wrong zip digest accepted')
        bad = d / 'bad.zip'
        files['i.bin'] = b'\x09\x02\x03'
        with zipfile.ZipFile(bad, 'w') as z:
            for n, b in files.items():
                z.writestr(n, b)
        try:
            read_package(bad, sha256(bad.read_bytes()), {'b1'})
        except SiteError:
            pass
        else:
            raise AssertionError('image not matching SHA256SUMS accepted')
        test_voice_packs(d, man)
    flash = ('<html><head><title>x</title></head><body class="page-flash" data-root="../" data-home="../">'
             '<header class="site-header">nav</header><main><section class="wrap section page-head">\n<h1>Install</h1>\n'
             '<p class="lead">l</p></section><dialog id="beta-notice">b</dialog>\n<link href="../static/css/x.css?v=1">'
             '<div id="flasher"></div></main><footer class="site-footer">f</footer>'
             '<script type="application/json" id="i18n">' + json.dumps({'a': 'Runs RadioFoundry', **{k: v for k, v in
             json.loads((ROOT / 'site' / 'i18n' / 'en.json').read_text()).items() if k in WORDS}}) + '</script>'
             '<script type="module" src="../static/js/flasher/app.js?v=1"></script></body></html>')
    proj = {'name': 'Crucible', 'tagline': 't', 'repo': 'https://github.com/o/r', 'issues': 'https://github.com/o/r/issues',
            'upstream': 'https://github.com/u/u', 'maintainer': 'M', 'community': 'https://discord.gg/c'}
    page = crucible_page(flash, proj, '1', 'v')
    assert 'data-releases="releases/index.json"' in page and 'data-reporting="off"' in page
    assert '"Your radio"' in page and '<h1>Update Crucible</h1>' in page and 'Runs Crucible' in page and 'beta-notice' not in page and 'site-header' not in page
    assert '"static/js/flasher/app.js' in page and '../' not in page and 'not affiliated' in page
    assert 'href="https://discord.gg/c">Crucible Community on Discord</a>' in page, 'the update page links the Discord community'
    assert CSP in page and "connect-src 'self'" in CSP, 'the update page allows requests to this site only'
    with tempfile.TemporaryDirectory() as d:
        js = Path(d) / 'static' / 'js' / 'flasher'
        js.mkdir(parents=True)
        (js / 'app.js').write_text(f'x\n{UPSTREAM_API}\ny\n')
        no_upstream_api(Path(d))
        assert 'radiofoundry' not in (js / 'app.js').read_text()
        (Path(d) / 'data.json').write_text('"https://api.radiofoundry.org/v1/samples"')
        try:
            no_upstream_api(Path(d))
        except SiteError:
            pass
        else:
            raise AssertionError('a RadioFoundry service left in the output')
    assert 'location.replace("./#terms")' in page, 'the update page asks for the terms first'
    # the satellite page: the shared template in Crucible's shell; the TLE lists come through this site's proxies only
    tle = ('<html><head><title>x</title></head><body class="page-tools" data-root="../../" data-home="../../">'
           '<header class="site-header">nav</header><main><section class="wrap section page-head">\n'
           '<p class="eyebrow"><a href="../../tools/index.html">Tools</a></p>\n<h1>Satellite TLE Update</h1>\n<p class="lead">l</p>'
           '</section><section class="wrap section satellite-tle" id="satellite-tle"><button id="tle-latest">a</button></section>'
           '</main><footer class="site-footer">f</footer><script type="application/json" id="i18n">{"b": "RadioFoundry"}</script>'
           '<script type="module" src="../../static/js/tletool.js?v=1"></script></body></html>')
    sat = satellite_page(tle, proj, '1', 'v')
    assert '<h1>Satellites</h1>' in sat and 'eyebrow' not in sat and 'tools/index.html' not in sat.replace(nav('../../', SAT_PAGE, extra=GITHUB_LINK.format(repo=html.escape(proj['repo'])), keep=True), '') and 'site-header' not in sat
    assert f'id="satellite-tle" data-amsat-api="{SAT_API}" data-pe0sat-api="{SAT_PE0SAT_API}"' in sat
    assert not any(a.startswith(('/', 'http')) for a in (SAT_API, SAT_PE0SAT_API))
    # the voice page: the shared template in Crucible's shell, with Crucible's head
    vp = ('<html><head><title>x</title></head><body class="page-tools" data-root="../../" data-home="../../">'
          '<header class="site-header">nav</header><main><section class="wrap section page-head">\n'
          '<p class="eyebrow"><a href="../../tools/index.html">Tools</a></p>\n<h1>Voice Prompts</h1>\n<p class="lead">l</p>'
          '</section><section class="wrap section voice-pack" id="voice-pack"></section>'
          '</main><footer class="site-footer">f</footer><script type="application/json" id="i18n">{"b": "RadioFoundry"}</script>'
          '<script type="module" src="../../static/js/voicetool.js?v=1"></script></body></html>')
    vpage = voice_page(vp, proj, '1', 'v')
    assert '<h1>Voice prompts</h1>' in vpage and 'eyebrow' not in vpage and 'site-header' not in vpage and CSP in vpage
    assert f'href="../../{VOICE_PAGE}" aria-current="page"' in vpage and '"Crucible"' in vpage
    # the channel editor: the shared page in Crucible's shell, set for every Crucible radio, with no update offer and
    # no RadioID API; tom-select's stylesheet survives the new head
    ed = ('<html><head><title>x</title><link rel="stylesheet" href="../static/vendor/tom-select/tom-select.default.css"></head>'
          '<body class="page-codeplug" data-root="../"><header class="site-header">h</header><main>'
          '<section class="wrap section page-head compact">\n\t<h1>Codeplug Editor</h1>\n\t<p class="lead">Edit RadioFoundry.</p>\n</section>'
          '<div id="editor" class="editor"></div></main><footer class="site-footer">f</footer>'
          '<script src="../static/vendor/tom-select/tom-select.complete.min.js"></script>'
          '<script type="application/json" id="i18n">{"editor.title": "RadioFoundry Codeplug Editor"}</script></body></html>')
    edp = editor_page(ed, proj, '1', 'v')
    assert '<h1>Codeplug</h1>' in edp and 'Codeplug Editor</h1>' not in edp and CSP in edp
    assert '<div id="editor" class="editor" data-targets="all" data-update="off" data-rid="file"' in edp
    assert 'href="../static/vendor/tom-select/tom-select.default.css?v=1"' in edp and '"Crucible Codeplug Editor"' in edp
    try:
        editor_page(ed.replace('tom-select.complete.min.js', 'x.js'), proj, '1', 'v')
    except SiteError:
        pass
    else:
        raise AssertionError('an editor page without tom-select passed')
    assert CSP in sat and 'amsat.org' not in CSP and 'pe0sat' not in CSP and 'location.replace("../../#terms")' in sat and '"Crucible"' in sat
    assert 'href="../../crucible/crucible.css?v=1"' in sat and 'class="cx-brand" href="../../"' in sat
    assert '<a href="../../tools/satellite/index.html" aria-current="page">' in sat and sat.count('aria-current="page"') == 1
    assert all(len(x.split()) <= 25 for x in re.split(r'(?<=\.) ', SAT_LEAD))
    # every page that talks to a radio over USB (an install or update, a TLE write, a voice pack, a channel file) opens
    # the help page in a new tab, in the band and in the foot, so the work on the radio stays open
    for label, p in (('update', page), ('satellites', sat), ('voice', vpage), ('codeplug', edp)):
        assert p.count(f'{HELP_PAGE}"{NEW_TAB}') == (3 if label == 'update' else 2), f'the {label} page keeps its work: help in a new tab'
    with tempfile.TemporaryDirectory() as d:
        out = Path(d)
        (out / 'a').mkdir()
        (out / 'a' / 'x.css').write_text('')
        (out / 'index.html').write_text('<a href="a/x.css?v=1">x</a><a href="#n">n</a><a href="https://e/">e</a><a href="a/">d</a>'
                                        '<script type="application/json" id="i18n">{"k": "<a href=\\"gone.html\\">"}</script>')
        try:
            local_links(out)
        except SiteError as e:
            assert 'a/' in str(e) and 'x.css' not in str(e) and 'gone' not in str(e)
        else:
            raise AssertionError('a link to a folder without index.html passed')
        (out / 'a' / 'index.html').write_text('<a href="../index.html">up</a>')
        local_links(out)
        (out / 'data').mkdir()
        (out / 'data' / 'news.json').write_text(json.dumps({'posts': [{'html': '<a href="gone.html">g</a>'}]}))
        try:
            local_links(out)
        except SiteError as e:
            assert 'gone.html' in str(e)
        else:
            raise AssertionError('a missing link in a post only in news.json passed')
        (out / 'data' / 'news.json').write_text(json.dumps({'posts': [{'html': '<a href="a/">a</a>'}]}))
        local_links(out)
        js = out / 'static' / 'js' / 'flasher'
        js.mkdir(parents=True)
        for f in ('app.js', 'c7000ui.js'):
            (js / f).write_text('location.assign(`${HOME}' + SAT_PAGE + '`);')
        (out / 'update.html').write_text('<body data-home="">')
        try:
            after_update(out)
        except SiteError:
            pass
        else:
            raise AssertionError('the satellite offer passed without its page')
        (out / SAT_PAGE).parent.mkdir(parents=True)
        (out / SAT_PAGE).write_text('')
        after_update(out)
        (out / 'b.html').write_text('<a href="../outside.html">o</a>')
        try:
            local_links(out)
        except SiteError:
            pass
        else:
            raise AssertionError('a link out of the site passed')
    shared = json.loads((ROOT / 'site' / 'i18n' / 'en.json').read_text())
    assert words(shared) is WORDS, 'every Crucible word replaces a shared key with the same placeholders'
    for bad in ({'flash.release.go': 'x'}, {}):
        try:
            words({**{k: shared[k] for k in WORDS if k in shared}, **bad} if bad else {})
        except SiteError:
            pass
        else:
            raise AssertionError('a lost key or placeholder accepted')
    # ADR 001's words: no banned term, at most 20 words for a step, 25 for anything else (per sentence)
    banned = BANNED
    def sentences(text):
        return [x for x in re.split(r'(?<=[.?!])\s+', re.sub(r'<[^>]+>|\{\{\w+\}\}', 'X', text)) if x.strip()]
    offered = crucible.listed_ids(ROOT)
    modes = update_mode()
    assert modes, 'no update-mode words'
    for rid, steps in modes.items():
        assert (ROOT / 'boards' / rid / 'board.toml').is_file() and rid in offered, f'update mode {rid}: not a Crucible board'
        for v in steps:
            assert not re.search(banned, v, re.I) and len(v.split()) <= 20, f'update mode {rid}: {v}'
    # A first install from the manufacturer's firmware (ADR 001, revision 2): the update page carries the install card,
    # and the front page has the Install door beside Update, with RadioFoundry's own flasher as a plain link
    assert 'data-card="data/install-card.json"' in page, 'the update page has the install card'
    tpl_real = (ROOT / 'site' / 'crucible' / 'installer' / 'page.html').read_text()
    assert 'href="update.html#install"' in tpl_real and 'href="update.html"' in tpl_real, 'both doors'
    assert '{{rf_flash}}' in tpl_real, 'the front page names RadioFoundry\'s own first install'
    # the card: one for every offered radio, built from its own words, its backend's steps in their order
    shared = backend_steps()
    assert shared['c7000-stub'][-2:] == ['write', 'done'] and 'codec' in shared['anyroad-dfu'], shared
    tomls = {b: tomllib.loads((ROOT / 'boards' / b / 'board.toml').read_text()) for b in offered}
    fams = {b: t['flash']['family'] for b, t in tomls.items()}
    # a board with variant_of runs as a variant of that radio, as radios.json lists it
    var_of = {b: t['variant_of'] for b, t in tomls.items() if t.get('variant_of')}
    fake = [{'id': b, 'flash': {'board': b, 'backend': boards.FAMILIES[fams[b]]['web']},
             'variants': [{'code': v, 'runs': {'board': v}} for v, p in var_of.items() if p == b]}
            for b in offered if b not in var_of]
    card = install_card(offered, fake, shared)
    assert sorted(card['radios']) == sorted(r['id'] for r in fake), 'a card for every crucible.toml radio'
    # the help page: every crucible.toml radio (a variant board under its radio) has its recovery words
    test_help(proj, [dict(r, maker=tomls[r['id']].get('maker', ''), model=tomls[r['id']].get('model', ''),
                          name=tomls[r['id']]['name'], order=tomls[r['id']].get('order', 0)) for r in fake])
    test_matrix(proj)
    def in_order(need, ids):
        it = iter(ids)
        return all(x in it for x in need)
    for rid, r in card['radios'].items():
        ids = [s['id'] for s in r['steps']]
        b = next(x for x in fake if x['id'] == rid)['flash']
        assert r['now'] == 'stock' and 'now' not in ids and ids[0] == 'radio' and ids[-2:] == ['write', 'done'], ids
        assert in_order([x for x in shared[b['backend']] if x != 'now'], ids), f'{rid}: {ids}'
        assert ids[2:5] == ['need', 'problems', 'save'], f'{rid}: the card\'s own steps before the radio is reached'
        probs = next(s for s in r['steps'] if s['id'] == 'problems')
        assert probs['do'] == modes[b['board']] and probs['items'][-1] == GO_BACK[b['backend']], f'{rid}: recovery'
        for st in r['steps']:
            if st.get('kind') != 'checklist' and 'result' in st:
                assert STEP_RESULTS.get(st['id']) == st['result'], f'{rid}: {st}'
    for key, v in card_texts(card):
        assert not re.search(banned, v, re.I), f'install card: {v}'
        assert all(len(x.split()) <= (20 if key == 'do' else 25) for x in sentences(v)), f'install card, too long: {v}'
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / 'b1').mkdir()
        (Path(d) / 'b1' / 'update-mode.toml').write_text('steps = ["Set the radio to OFF."]\n')
        one_radio = [{'id': 'b1', 'flash': {'board': 'b1', 'backend': 'anyroad-dfu'}}]
        for body, why in (('', 'no need'), ('need = [{ text = "x" }]\nother = 1\n', 'an unknown key')):
            (Path(d) / 'b1' / 'install.toml').write_text(body)
            try:
                install_card(['b1'], one_radio, shared, d)
            except SiteError:
                pass
            else:
                raise AssertionError(f'an install.toml with {why} passed')
        (Path(d) / 'b1' / 'install.toml').write_text('need = [{ text = "x" }]\n')
        assert install_card(['b1'], one_radio, shared, d)['radios']['b1']['steps'][-1]['id'] == 'done'
        # a variant board (another radio's variants[].runs.board) has no card of its own and needs none
        two = [dict(one_radio[0], variants=[{'code': 'X', 'runs': {'board': 'b1x'}}])]
        assert list(install_card(['b1', 'b1x'], two, shared, d)['radios']) == ['b1']
        no_backend = [{'id': 'b1', 'flash': {'board': 'b1', 'backend': 'x'}}]
        for boards_, radios_ in ((['b2'], one_radio), (['b1'], no_backend)):
            try:
                install_card(boards_, radios_, shared, d)
            except SiteError:
                pass
            else:
                raise AssertionError('a radio without words or a backend passed')
    real_front = front_page(tpl_real, proj, [{'name': 'M X', 'maker': 'M', 'model': 'X'}], '1', 'v')
    # the front page names the newest full release only: test releases and an index with none leave it out
    idx = {'releases': [{'tag': 'v0.2.0', 'name': 'v0.2.0', 'prerelease': True, 'url': ''},
                        {'tag': 'v0.1.1', 'name': 'v0.1.1', 'prerelease': False, 'url': 'https://x.test/r/v0.1.1'},
                        {'tag': 'v0.1.0', 'name': 'v0.1.0', 'prerelease': False, 'url': ''}]}
    assert release_line(idx) == '<p class="hero-release">Current release: <a href="https://x.test/r/v0.1.1">v0.1.1</a></p>'
    assert 'docs/releases.html' in release_line({'releases': [dict(idx['releases'][2])]}), 'no release page: the docs page'
    assert release_line({'releases': idx['releases'][:1]}) == '' and release_line(None) == ''
    assert 'v0.2.0' not in front_page(tpl_real, proj, [{'name': 'M X', 'maker': 'M', 'model': 'X'}], '1', 'v', '', '',
                                      release_line(idx)), 'a test release is not current'
    assert 'Current release' in front_page(tpl_real, proj, [{'name': 'M X', 'maker': 'M', 'model': 'X'}], '1', 'v', '', '',
                                           release_line(idx))
    front_band = one(r'<nav class="cx-nav".*?</nav>', real_front, 'front band').group(0).count('<a ')
    assert front_band == len(NAV) + 1, f'the front page band has {front_band} links: one alone on a phone row (#506)'
    home = re.search(r'<div data-screen="home".*?<!-- /home -->', tpl_real, re.S).group(0)
    for _, para in re.findall(r'<(p|li|h2|h3)\b[^>]*>(.*?)</\1>', home, re.S):	# \b: not <path>
        for x in sentences(para):
            assert not re.search(banned, x, re.I) and len(x.split()) <= 25, f'front page: {x}'
    assert f'href="{SAT_PAGE}"' in home, 'the front page links the satellite page'
    assert f'href="{EDITOR_PAGE}"' in home, 'the front page links the channel editor'
    assert f'href="{VOICE_PAGE}"' in home, 'the front page links the voice page'
    assert f'href="{TRY_PAGE}"' in home, 'the front page links the emulator'
    assert f'href="{TOOLS_PAGE}#debug-recorder"' in home, 'the front page links the Debug Recorder'
    test_tools(proj, banned, sentences)
    trial = try_page((ROOT / 'site' / 'crucible' / 'emulator' / 'index.html').read_text(), proj, '1', 'v')
    assert trial.count("'wasm-unsafe-eval'") == 1 and "'wasm-unsafe-eval'" not in CSP, 'WebAssembly on the emulator page only'
    assert 'id="picker"' in trial and 'crucible/emulator.css' in trial and TERMS_FIRST[:20] not in trial
    assert 'href="update.html#backup"' in home and 'href="update.html#restore"' in home, 'the front page links backup and restore'
    assert not re.search(banned, EDITOR_LEAD, re.I) and all(len(x.split()) <= 25 for x in sentences(EDITOR_LEAD))
    assert not re.search(banned, SAT_LEAD, re.I)
    assert not re.search(banned, VOICE_LEAD, re.I) and all(len(x.split()) <= 25 for x in sentences(VOICE_LEAD))
    for v in [*WORDS.values(), *(w for p in CARD_PAGE.values() for w in p.values())]:
        assert not re.search(banned, v, re.I), v
        assert all(len(x.split()) <= 25 for x in sentences(v)), f'too long: {v}'
    tpl = '{{csp}}<a href="{{rf_flash}}">R</a><h1>{{name}}</h1><ul>\n{{radios}}\n</ul><p>{{built}}</p><a href="{{issues}}">{{repo_slug}}</a><a href="{{community}}">D</a>'
    radios = [{'name': 'TYT X-2', 'maker': 'TYT', 'model': 'X-2', 'also': ['TYT X-3', 'Other Y'], 'order': 2},
              {'name': 'B Z-1', 'maker': 'B', 'model': 'Z-1', 'also': [], 'order': 1}]
    front = front_page(tpl, proj, radios, '1', 'v <b>')
    assert front.startswith(CSP) and '{{' not in front and '<h1>Crucible</h1>' in front and 'v &lt;b&gt;' in front
    assert front.index('Z-1') < front.index('X-2'), 'radios in their order'
    assert '<li>X-2 <small>TYT · also X-3, Other Y</small></li>' in front and '>o/r</a>' in front
    paused = front_page(tpl, proj, [dict(radios[1], paused={'last': '0.5.1', 'note': 'Paused <now>.'})], '1', 'v')
    assert ('<li class="radio-experimental">Z-1 <span class="radio-flag">Experimental</span> <small>B</small>'
            '<span class="radio-note">Paused &lt;now&gt;.</span></li>') in paused, 'a paused radio is marked'
    exp = front_page(tpl, proj, [dict(radios[1], experimental={'note': 'Hiss <now>.'})], '1', 'v')
    assert ('<li class="radio-experimental">Z-1 <span class="radio-flag">Experimental</span> <small>B</small>'
            '<span class="radio-note">Hiss &lt;now&gt;.</span></li>') in exp, 'an experimental radio is marked'
    assert 'radio-flag' not in front, 'only a paused or experimental radio is marked'
    # the Support words: every catalog, the same placeholders; the link is plain, with the self-hosted cup
    sw = {'crucible.support.link': 'Support {name}', 'crucible.support.line': '{name} is free: {link}.',
          'crucible.support.line_link': 'Ko-fi'}
    sw_en = support_words({'en': sw, 'es': {**sw, 'crucible.support.link': 'Apoya {name}'}})
    for bad in ({'en': sw, 'es': {k: v for k, v in sw.items() if k != 'crucible.support.line'}},
                {'en': sw, 'es': {**sw, 'crucible.support.line': '{name} es gratuito.'}}, {'en': {}}):
        try:
            support_words(bad)
            raise AssertionError(f'support words accepted {bad}')
        except SiteError:
            pass
    sp = {'name': 'C<x>', 'support': 'https://ko-fi.com/w'}
    a = support_link(sp, '../', 'v1', sw_en)
    assert a == ('<a class="support-link" href="https://ko-fi.com/w" rel="noopener"><img src="../crucible/kofi.svg?v=v1" '
                 'alt="" width="16" height="16">Support C&lt;x&gt;</a>'), a
    line = support_line(sp, sw_en)
    assert line == 'C&lt;x&gt; is free: <a href="https://ko-fi.com/w" rel="noopener">Ko-fi</a>.', line
    assert (ROOT / 'site' / KOFI_LOGO).is_file()
    cats = {'en': {EXPERIMENTAL_KEY + 'e': 'Hiss.'}, 'es': {EXPERIMENTAL_KEY + 'e': 'Siseo.'}}
    experimental_notes([{'id': 'e', 'experimental': {'note': 'Hiss.'}}, {'id': 'a'}], cats)
    # a second image's title and note, from crucible.toml, in every language
    icats = {lang: {'flash.image.title.rep': 'Rep', 'flash.image.note.e.rep': 'For a repeater.'} for lang in ('en', 'es')}
    rads = [{'id': 'e'}, {'id': 'a'}]
    image_texts(rads, [{'id': 'rep', 'board': 'e', 'title': 'Rep', 'note': 'For a repeater.'},
                       {'id': 'rep', 'board': 'gone', 'title': 'Rep', 'note': 'x'}], icats)
    assert rads == [{'id': 'e', 'images': [{'id': 'rep', 'title': 'Rep', 'note': 'For a repeater.'}]}, {'id': 'a'}]
    for bad in ({'en': dict(icats['en'], **{'flash.image.note.e.rep': 'Old.'}), 'es': icats['es']},
                {'en': icats['en'], 'es': {'flash.image.title.rep': 'Rep'}}):
        try:
            image_texts([{'id': 'e'}], [{'id': 'rep', 'board': 'e', 'title': 'Rep', 'note': 'For a repeater.'}], bad)
        except SiteError:
            pass
        else:
            raise AssertionError('a stale or missing image text accepted: %s' % bad)
    for bad in ({'en': {}, 'es': cats['es']}, {'en': {EXPERIMENTAL_KEY + 'e': 'Old.'}, 'es': cats['es']},
                {'en': cats['en'], 'es': {}}):
        try:
            experimental_notes([{'id': 'e', 'experimental': {'note': 'Hiss.'}}], bad)
        except SiteError:
            continue
        raise AssertionError('a stale or missing experimental note accepted: %s' % bad)
    assert '<a href="https://discord.gg/c">D</a>' in front, 'the front page links the Discord community'
    assert f'<a href="{RF_FLASH}">R</a>' in front and RF_FLASH.startswith('https://radiofoundry.org/'), 'a plain link'
    # news: the repository's posts parse, newest first with unique anchors; a bad file is refused; raw HTML is escaped
    posts = read_news(ROOT / 'site' / 'crucible' / 'news', {b: b for b in crucible.listed_ids(ROOT)})
    assert posts and [(x['date'], x['seq']) for x in posts] == sorted(((x['date'], x['seq']) for x in posts), reverse=True)
    assert len({x['id'] for x in posts}) == len(posts)
    head = '<!-- SPDX-' 'License-Identifier: MIT -->\n<!-- c -->\n'  # split so REUSE doesn't read it as this file's
    good = parse_post('2026-01-02-a-b.md', head + '---\ndate: 2026-01-02\ntitle: Hello\nrelease: crucible-x-1\n---\nText.\n')
    assert good['id'] == 'news-2026-01-02-a-b' and good['release'] == 'crucible-x-1' and good['body'] == 'Text.'
    for name, text in (('2026-01-02-A.md', '---\ndate: 2026-01-02\ntitle: T\n---\nx'),
                       ('2026-02-30-a.md', '---\ndate: 2026-02-30\ntitle: T\n---\nx'),
                       ('2026-01-02-a.md', '---\ndate: 2026-01-03\ntitle: T\n---\nx'),
                       ('2026-01-02-a.md', '---\ndate: 2026-01-02\ntitle: ' + 'w ' * 11 + '\n---\nx'),
                       ('2026-01-02-a.md', '---\ndate: 2026-01-02\ntitle: T\nrelease: a/b\n---\nx'),
                       ('2026-01-02-a.md', '---\ndate: 2026-01-02\ntitle: T\nauthor: x\n---\nx'),
                       ('2026-01-02-a.md', 'date: 2026-01-02\ntitle: T\nx'),
                       ('2026-01-02-a.md', '---\ndate: 2026-01-02\ntitle: A beta build\n---\nx'),
                       ('2026-01-02-a.md', '---\ndate: 2026-01-02\ntitle: T\n---\nThe {{boards/nope}} radio.')):
        try:
            parse_post(name, text)
        except SiteError:
            pass
        else:
            raise AssertionError(f'bad post accepted: {name} {text!r}')
    item = news_html([good], 'https://github.com/o/r', lambda b: '<p>' + html.escape(b) + '</p>')[0]
    assert 'id="news-2026-01-02-a-b"' in item and 'href="#news-2026-01-02-a-b"' in item and '2 Jan 2026' in item
    assert 'href="https://github.com/o/r/releases/tag/crucible-x-1"' in item
    try:
        render = markdown_renderer()
    except ImportError:
        render = None			# rendering is checked where site/requirements.txt is installed
    if render:
        assert '&lt;script' in render('<script>x</script>') and 'href="javascript' not in render('[a](javascript:alert(1))')
    feed = news_atom([good], [item], {**proj, 'flasher': 'https://h/c/'})
    assert '<id>https://h/c/#news-2026-01-02-a-b</id>' in feed and '&lt;article' in feed
    assert 'href=&quot;https://h/c/#news-2026-01-02-a-b&quot;' in feed and 'href=&quot;#' not in feed, 'feed links are absolute'
    # {{boards/<id>}}: the radio's name, in the title (words counted after) and the body
    names = radio_names([{'id': 'r1', 'maker': 'Acme', 'model': 'X-1', 'name': 'Acme X-1'},
                         {'id': 'r2x', 'flash': {'board': 'r2'}, 'maker': 'Acme', 'name': 'Acme Y 2'}])
    assert names == {'r1': 'Acme X-1', 'r2': 'Acme Y 2'}
    named = parse_post('2026-01-02-n.md', '---\ndate: 2026-01-02\ntitle: The {{boards/r2}} joins\n---\nOn the {{boards/r1}}.', names)
    assert named['title'] == 'The Acme Y 2 joins' and named['body'] == 'On the Acme X-1.'
    try:
        parse_post('2026-01-02-n.md', '---\ndate: 2026-01-02\ntitle: {{boards/r2}} ' + 'w ' * 8 + '\n---\nx', names)
    except SiteError:
        pass
    else:
        raise AssertionError('a title over 10 words after the radio name passed')
    front = front_page('{{news}}|{{news_more}}', proj, radios, '1', 'v', item, '<button>')
    assert front == item + '|<button>'
    print('crucible site: package checks, index, voice packs, page shell, front page, news checks passed')


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', default=str(ROOT / 'build' / 'crucible-site'))
    ap.add_argument('--package', action='append', default=[], help='a release ZIP (with its .zip.sha256 beside it) to offer')
    ap.add_argument('--no-github', action='store_true', help="don't fetch wc8mi/crucible's GitHub releases")
    ap.add_argument('--site', help='a site/build.py output to use instead of building one')
    ap.add_argument('--docs-only', action='store_true',
                    help='build and check only the documentation (docs/ under --out), without the shared site')
    ap.add_argument('--self-test', action='store_true')
    args = ap.parse_args()
    if args.self_test:
        self_test()
        return
    if args.docs_only:
        sys.path.insert(0, str(ROOT / 'site'))
        from rfoundrysite import repo as site_repo
        out = Path(args.out)
        shutil.rmtree(out / 'docs', ignore_errors=True)
        cfg = crucible.config(ROOT)
        docs(out, cfg['project'], crucible.listed_ids(ROOT), site_repo.registry('site')['boards'], 'docs', 'docs only')
        print(f'crucible site: {out / "docs"} (documentation only)')
        return
    index = build(Path(args.out), args.package, not args.no_github, args.site)
    n = sum(len(r['images']) for r in index['releases'])
    print(f'crucible site: {args.out} ({len(index["releases"])} releases, {n} images)')


if __name__ == '__main__':
    try:
        main()
    except (SiteError, subprocess.CalledProcessError, OSError) as e:
        raise SystemExit(f'crucible site: {e}')
