Crucible Debug Recorder @VERSION@ for macOS
=======================================

Crucible Debug Recorder records the diagnostics of a radio that runs Crucible or RadioFoundry over its USB cable,
for a support report. It only reads from the radio and sends nothing over the internet. You choose where to save the
recording, and you decide whether to attach it to an issue.

What you need
- macOS 13 Ventura or later, on a Mac with Apple silicon or an Intel processor.
- A USB cable for the radio, and a radio that runs Crucible or RadioFoundry.

Before you open it
The app is signed by its developer but not notarized by Apple, so macOS asks before it opens the app the first time.
Open it only if you downloaded the disk image from the official Crucible release and its SHA-256 checksum matches the
one published there:

  shasum -a 256 debug-recorder-v@VERSION@-macos-universal.dmg

Drag Crucible Debug Recorder to Applications, then open it. When macOS says it cannot open the app, close the message.
Open System Settings > Privacy & Security, scroll to Security, and select Open Anyway. Confirm, then the app opens.
Apple describes this in https://support.apple.com/en-us/102445

Use
Connect the radio, select Connect, then Start recording. Mark what happens while you record, select Stop, read the
summary, and select Save recording. Attach the ZIP file it saves to your issue.

Source and licenses
The recorder is free software under the GNU General Public License, version 3 or later (LICENSE.txt). Its window uses
files from RadioFoundry under the MIT license (LICENSE-MIT.txt), whose authors AUTHORS.txt and CONTRIBUTORS.txt
name. CREDITS.md says where the code comes from, and THIRD_PARTY_NOTICES.txt holds the license of every other part.
The source of this release, commit @COMMIT@, is debug-recorder-v@VERSION@-source.tar.gz on the release page, and at
https://github.com/wc8mi/crucible

Help: https://github.com/wc8mi/crucible/issues
