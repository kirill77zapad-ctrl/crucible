Crucible Debug Recorder @VERSION@ for Windows
=========================================

Crucible Debug Recorder records the diagnostics of a radio that runs Crucible or RadioFoundry over its USB cable,
for a support report. It only reads from the radio and sends nothing over the internet. You choose where to save the
recording, and you decide whether to attach it to an issue.

What you need
- Windows 10 or Windows 11, 64-bit (x64).
- The Microsoft Edge WebView2 Runtime. Windows 11 includes it, and most Windows 10 computers have it from Windows
  Update. If the app does not open, install the Evergreen Runtime from
  https://developer.microsoft.com/microsoft-edge/webview2/
- A USB cable for the radio, and a radio that runs Crucible or RadioFoundry.

Before you open it
This app is not signed, so Windows can warn you about it. Open it only if you downloaded the ZIP file from the
official Crucible release and its SHA-256 checksum matches the one published there:

  Get-FileHash .\debug-recorder-v@VERSION@-windows-amd64.zip -Algorithm SHA256

Then extract the ZIP file and open crucible-debug-recorder.exe. If Microsoft Defender SmartScreen shows "Windows
protected your PC", select More info, then Run anyway. If your organization's policy or Smart App Control blocks the
app without that option, the app cannot run on this computer. Do not turn off those protections.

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
