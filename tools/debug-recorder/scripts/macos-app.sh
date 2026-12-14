#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# Wraps the macOS binary in an application bundle, so it opens from Finder with its own name, menu and Crucible's
# icon (made here from frontend/shared/brand/icon-512.png, which cmd/vendorjs copies from docs/crucible/brand).
# Unsigned unless SIGN_ID names a code signing identity: then it is signed with the hardened runtime. Either way it is
# not notarized, so Gatekeeper still asks on first open (README.md).
#   scripts/macos-app.sh <binary> <bundle.app>
#   SIGN_ID="Apple Development: Name (TEAMID)" scripts/macos-app.sh <binary> <bundle.app>
set -eu
bin=$1
app=$2
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
cp "$bin" "$app/Contents/MacOS/crucible-debug-recorder"
png=$(dirname "$0")/../frontend/shared/brand/icon-512.png
tmp=$(mktemp -d)
set=$tmp/icon.iconset
mkdir "$set"
for s in 16 32 128 256 512; do
	sips -z $s $s "$png" --out "$set/icon_${s}x${s}.png" >/dev/null
	d=$((s * 2))
	[ $d -le 512 ] && sips -z $d $d "$png" --out "$set/icon_${s}x${s}@2x.png" >/dev/null
done
iconutil -c icns "$set" -o "$app/Contents/Resources/icon.icns"
rm -rf "$tmp"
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
	<key>CFBundleIconFile</key><string>icon</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>$version</string>
	<key>CFBundleVersion</key><string>$version</string>
	<key>LSMinimumSystemVersion</key><string>13.0</string>
	<key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
PLIST
if [ -n "${SIGN_ID:-}" ]; then
	codesign --force --options runtime --timestamp=none --sign "$SIGN_ID" "$app"
	codesign --verify --strict --verbose=2 "$app"
fi
echo "$app"
