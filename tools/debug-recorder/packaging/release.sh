#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# Makes the Debug Recorder's release downloads from the committed tree (packaging/README.md): the source package, the
# Linux AppImage and the Windows ZIP in the builder image (Docker, linux/amd64), the macOS disk image on this Mac,
# and their SHA-256 sums. Uploads nothing. The builder's files go in and out as tar streams, so DOCKER_HOST may name
# another machine: Go crashes under amd64 emulation on Apple silicon, so give it an x86_64 Docker host there.
#   SIGN_ID="<identity>" [DOCKER_HOST=ssh://<x86_64 host>] packaging/release.sh [out dir]
#   (default out dir: dist/debug-recorder-v<version>)
set -eu
cd "$(dirname "$0")/.."
root=$(git rev-parse --show-toplevel)
VERSION=$(sed -n 's/^const Version = "\(.*\)"/\1/p' main.go)
P=debug-recorder-v$VERSION
OUT=${1:-dist/$P}
if [ -n "$(git status --porcelain)" ]; then
	echo "release.sh: the tree has uncommitted changes; the downloads are made from the commit only" >&2
	exit 1
fi
: "${SIGN_ID:?name the code signing identity for the macOS app (security find-identity -v -p codesigning)}"
COMMIT=$(git rev-parse HEAD)
EPOCH=$(git log -1 --format=%ct HEAD)
rm -rf "$OUT" && mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
in=$(mktemp -d)
trap 'rm -rf "$in"' EXIT
# The tree the source package holds: the recorder, and the files of the Crucible tree it builds from (cmd/vendorjs)
# with the notices FORKING.md asks of RadioFoundry's code (LICENSE-MIT, AUTHORS, CONTRIBUTORS, CREDITS.md) and the
# license texts and REUSE.toml that give the license of each file without a header
files="tools/debug-recorder LICENSE LICENSE-MIT AUTHORS CONTRIBUTORS CREDITS.md LICENSES REUSE.toml"
files="$files docs/crucible/brand/mark-hot-core.svg docs/crucible/brand/hot-core-icon-512.png"
for f in $(sed -n 's/^\t"\(.*\.js\)",$/\1/p' cmd/vendorjs/main.go); do files="$files site/static/js/$f"; done
(cd "$root" && git archive --format=tar -o "$in/tree.tar" HEAD $files)
tar -xOf "$in/tree.tar" tools/debug-recorder/packaging/pins.sh >"$in/pins.sh"
tar -xOf "$in/tree.tar" tools/debug-recorder/packaging/in-container.sh >"$in/in-container.sh"
docker build -q --platform linux/amd64 -t crucible-debug-recorder-builder packaging >/dev/null
tar -C "$in" -cf - tree.tar pins.sh in-container.sh |
	docker run --rm -i --platform linux/amd64 -e VERSION="$VERSION" -e EPOCH="$EPOCH" -e COMMIT="$COMMIT" \
		crucible-debug-recorder-builder sh -c 'mkdir -p /in /out && tar -xf - -C /in && sh /in/in-container.sh >&2 &&
			tar -C /out -cf - .' | tar -xf - -C "$OUT"
for f in "$P-source.tar.gz" "$P-linux-x86_64.AppImage" "$P-windows-amd64.zip"; do
	[ -s "$OUT/$f" ] || { echo "release.sh: the builder made no $f" >&2; exit 1; }
done
packaging/macos.sh "$OUT" "$VERSION" "$COMMIT"
(cd "$OUT" && shasum -a 256 "$P-linux-x86_64.AppImage" "$P-macos-universal.dmg" "$P-windows-amd64.zip" \
	"$P-source.tar.gz" >"$P-SHA256SUMS")
echo "commit $COMMIT"
cat "$OUT/$P-SHA256SUMS"
