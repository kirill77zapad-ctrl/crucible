#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# The macOS download, called by release.sh on a Mac: a universal app (arm64 and x86_64, macOS 13 or later) built from
# the source package alone, signed with SIGN_ID and the hardened runtime, in a disk image with its README and notices.
# Not notarized. Needs Go 1.27.4 and Xcode's command line tools.
#   SIGN_ID="<identity>" packaging/macos.sh <out dir> <version> <commit>
set -eu
out=$(cd "$1" && pwd)
VERSION=$2
COMMIT=$3
P=debug-recorder-v$VERSION
: "${SIGN_ID:?name the code signing identity (security find-identity -v -p codesigning)}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
tar -C "$tmp" -xzf "$out/$P-source.tar.gz"
cd "$tmp/$P-source/tools/debug-recorder"
go run -mod=vendor ./cmd/vendorjs
export CGO_ENABLED=1 CGO_CFLAGS=-mmacosx-version-min=13.0 CGO_LDFLAGS=-mmacosx-version-min=13.0 GOOS=darwin
for arch in arm64 amd64; do
	cc=$arch && [ $arch = amd64 ] && cc=x86_64
	GOARCH=$arch CC="clang -arch $cc" go build -mod=vendor -trimpath -buildvcs=false -ldflags "-s -w -buildid=" \
		-o "$tmp/bin-$arch" .
done
lipo -create -output "$tmp/crucible-debug-recorder" "$tmp/bin-arm64" "$tmp/bin-amd64"
lipo "$tmp/crucible-debug-recorder" -verify_arch arm64 && lipo "$tmp/crucible-debug-recorder" -verify_arch x86_64
sh packaging/embedded-notice.sh "$tmp/$P-source" >"$tmp/embedded.txt"
EMBEDDED="Files of the Crucible tree in the app's window (RadioFoundry and Crucible)=$tmp/embedded.txt"
for arch in arm64 amd64; do
	GOARCH= go run ./cmd/notices -goos darwin -goarch $arch -label darwin/arm64+amd64 -o "$tmp/notices-$arch.txt" -extra "$EMBEDDED"
	got=$(go version -m "$tmp/bin-$arch" | awk '$1 == "dep" { print $2 " " $3 }' | sort)
	want=$(grep -E '^[a-z0-9.-]+\.[a-z]+/[^ ]+ v[0-9][^ ]*$' "$tmp/notices-$arch.txt" | sort)
	[ "$got" = "$want" ] || { printf 'notices do not match the %s binary:\n%s\n--\n%s\n' $arch "$got" "$want" >&2; exit 1; }
done
cmp "$tmp/notices-arm64.txt" "$tmp/notices-amd64.txt"
stage=$tmp/stage
mkdir "$stage"
scripts/macos-app.sh "$tmp/crucible-debug-recorder" "$stage/Crucible Debug Recorder.app"
ln -s /Applications "$stage/Applications"
sed -e "s/@VERSION@/$VERSION/g" -e "s/@COMMIT@/$COMMIT/g" packaging/README-macos.txt >"$stage/README.txt"
cp "$tmp/$P-source/LICENSE" "$stage/LICENSE.txt"
cp "$tmp/notices-arm64.txt" "$stage/THIRD_PARTY_NOTICES.txt"
for f in LICENSE-MIT AUTHORS CONTRIBUTORS; do cp "$tmp/$P-source/$f" "$stage/$f.txt"; done
cp "$tmp/$P-source/CREDITS.md" "$stage/CREDITS.md"
rm -f "$out/$P-macos-universal.dmg"
hdiutil create -quiet -volname "Crucible Debug Recorder $VERSION" -srcfolder "$stage" -fs HFS+ -format UDZO \
	-imagekey zlib-level=9 "$out/$P-macos-universal.dmg"
echo "$out/$P-macos-universal.dmg"
