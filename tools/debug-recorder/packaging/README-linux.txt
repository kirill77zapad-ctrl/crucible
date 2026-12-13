Crucible Debug Recorder @VERSION@ for Linux
=======================================

Crucible Debug Recorder records the diagnostics of a radio that runs Crucible or RadioFoundry over its USB cable,
for a support report. It only reads from the radio and sends nothing over the internet. You choose where to save the
recording, and you decide whether to attach it to an issue.

What you need
- A 64-bit x86 PC (x86_64) with glibc 2.34 or later.
- GTK 4.10 or later and WebKitGTK 6.0 from your distribution. Debian 13 and Ubuntu 24.04 have them:
    sudo apt install libgtk-4-1 libwebkitgtk-6.0-4
  Debian 12 and Ubuntu 22.04 are too old. Other distributions with these versions may work but have not been tested.
- Access to the radio's serial port. On most distributions, add yourself to the dialout group (on Arch Linux, uucp),
  then log out and back in:
    sudo usermod -aG dialout "$USER"
- A USB cable for the radio, and a radio that runs Crucible or RadioFoundry.

Before you open it
Open the AppImage only if you downloaded it from the official Crucible release and its SHA-256 checksum matches the
one published there:

  sha256sum debug-recorder-v@VERSION@-linux-x86_64.AppImage

Then make it executable and start it:

  chmod +x debug-recorder-v@VERSION@-linux-x86_64.AppImage
  ./debug-recorder-v@VERSION@-linux-x86_64.AppImage

If it says FUSE is missing, install libfuse2 (or fuse3), or start it with --appimage-extract-and-run instead.

Use
Connect the radio, select Connect, then Start recording. Mark what happens while you record, select Stop, read the
summary, and select Save recording. Attach the ZIP file it saves to your issue.

Source and licenses
The recorder is free software under the GNU General Public License, version 3 or later (LICENSE). Its window uses
files from RadioFoundry under the MIT license (LICENSE-MIT), whose authors AUTHORS and CONTRIBUTORS
name. CREDITS.md says where the code comes from, and THIRD_PARTY_NOTICES.txt holds the license of every other part.
The source of this release, commit @COMMIT@, is debug-recorder-v@VERSION@-source.tar.gz on the release page, and at
https://github.com/wc8mi/crucible

Help: https://github.com/wc8mi/crucible/issues
