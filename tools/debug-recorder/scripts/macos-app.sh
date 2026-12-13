#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# Wraps the macOS binary in an application bundle, so it opens from Finder with its own name and menu. Unsigned:
# the first open needs Control-click > Open (README.md).
#   scripts/macos-app.sh <binary> <bundle.app>
set -eu
bin=$1
app=$2
rm -rf "$app"
mkdir -p "$app/Contents/MacOS"
cp "$bin" "$app/Contents/MacOS/crucible-debug-recorder"
version=$(sed -n 's/^const Version = "\(.*\)"/\1/p' "$(dirname "$0")/../main.go")
cat > "$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleName</key><string>Crucible Debug Recorder</string>
	<key>CFBundleDisplayName</key><string>Crucible Debug Recorder</string>
	<key>CFBundleIdentifier</key><string>net.wc8mi.crucible.debug-recorder</string>
	<key>CFBundleExecutable</key><string>crucible-debug-recorder</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>$version</string>
	<key>CFBundleVersion</key><string>$version</string>
	<key>LSMinimumSystemVersion</key><string>13.0</string>
	<key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
PLIST
echo "$app"
