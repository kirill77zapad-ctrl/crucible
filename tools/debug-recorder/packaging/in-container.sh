#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# Runs in the builder image (Dockerfile), called by release.sh: makes the source package from the tree at /in/tree.tar,
# then builds the Linux AppImage and the Windows ZIP from that source package alone, offline, so the source package is
# the corresponding source of both. Writes to /out. Needs VERSION, EPOCH (the commit time) and COMMIT.
set -eu
. /in/pins.sh
: "${VERSION:?}" "${EPOCH:?}" "${COMMIT:?}"
P=debug-recorder-v$VERSION
W=/work
export TZ=UTC SOURCE_DATE_EPOCH=$EPOCH LC_ALL=C.UTF-8
mkdir -p $W && cd $W

# tar_dir <dir in $W> <out.tar.gz>: the same bytes from the same files, whoever builds it
tar_dir() {
	tar --sort=name --mtime="@$EPOCH" --owner=0 --group=0 --numeric-owner --mode='u+rwX,go+rX,go-w' \
		--pax-option=exthdr.name=%d/PaxHeaders/%f,delete=atime,delete=ctime -C $W -cf - "$1" | gzip -n -9 >"$2"
}
crlf() { sed 's/\r*$/\r/' "$1" >"$2"; }
from_template() { sed -e "s/@VERSION@/$VERSION/g" -e "s/@COMMIT@/$COMMIT/g" "$1"; }

echo "== source package"
S=$W/$P-source
mkdir -p "$S" && tar -C "$S" -xf /in/tree.tar
(cd "$S/tools/debug-recorder" && go mod download && go mod verify && go mod vendor)
mkdir "$S/appimage-runtime"
fetch "$RUNTIME_SRC_URL" "$RUNTIME_SRC_SHA256" "$S/appimage-runtime/type2-runtime-$RUNTIME_COMMIT.tar.gz"
fetch "$FUSE_URL" "$FUSE_SHA256" "$S/appimage-runtime/fuse-3.15.0.tar.xz"
fetch "$SQUASHFUSE_URL" "$SQUASHFUSE_SHA256" "$S/appimage-runtime/squashfuse-0.5.2.tar.gz"
from_template "$S/tools/debug-recorder/packaging/SOURCE.txt" >"$S/SOURCE.txt"
tar_dir "$P-source" "/out/$P-source.tar.gz"

echo "== build from the source package"
B=$W/build
mkdir -p $B && tar -C $B -xzf "/out/$P-source.tar.gz"
M=$B/$P-source/tools/debug-recorder
cd "$M"
go run -mod=vendor ./cmd/vendorjs
LDFLAGS="-s -w -buildid="
CGO_ENABLED=1 GOOS=linux GOARCH=amd64 go build -mod=vendor -buildvcs=false -ldflags "$LDFLAGS" -o $W/linux/crucible-debug-recorder .
CGO_ENABLED=0 GOOS=windows GOARCH=amd64 go build -mod=vendor -buildvcs=false -ldflags "$LDFLAGS -H windowsgui" -o $W/windows/crucible-debug-recorder.exe .
sh packaging/embedded-notice.sh "$B/$P-source" >$W/embedded.txt
EMBEDDED="Files of the Crucible tree in the app's window (RadioFoundry and Crucible)=$W/embedded.txt"
# attribution <dir> <suffix>: the notices every download carries beside LICENSE (FORKING.md)
attribution() {
	for f in LICENSE-MIT AUTHORS CONTRIBUTORS; do cp "$B/$P-source/$f" "$1/$f$2"; done
	cp "$B/$P-source/CREDITS.md" "$1/CREDITS.md"
}

# check_notices <binary> <notices>: every module go version -m finds in the binary has its section, and no other
check_notices() {
	got=$(go version -m "$1" | awk '$1 == "dep" { print $2 " " $3 }' | sort)
	want=$(grep -E '^[a-z0-9.-]+\.[a-z]+/[^ ]+ v[0-9][^ ]*$' "$2" | sort)
	[ "$got" = "$want" ] || { printf 'notices do not match %s:\nbinary:\n%s\nnotices:\n%s\n' "$1" "$got" "$want" >&2; exit 1; }
}

echo "== Linux AppImage"
T=$W/tools && mkdir -p $T/lic
fetch "$APPIMAGETOOL_URL" "$APPIMAGETOOL_SHA256" $T/appimagetool && chmod +x $T/appimagetool
fetch "$RUNTIME_URL" "$RUNTIME_SHA256" $T/runtime-x86_64
fetch "$RUNTIME_SIG_URL" "$RUNTIME_SIG_SHA256" $T/runtime-x86_64.sig
fetch "$RUNTIME_KEY_URL" "$RUNTIME_KEY_SHA256" $T/signing-pubkey.asc
G=$(mktemp -d) && gpg -q --homedir "$G" --import $T/signing-pubkey.asc
gpg --homedir "$G" --verify $T/runtime-x86_64.sig $T/runtime-x86_64
fetch "$ZSTD_LICENSE_URL" "$ZSTD_LICENSE_SHA256" $T/lic/zstd
fetch "$ZLIB_LICENSE_URL" "$ZLIB_LICENSE_SHA256" $T/lic/zlib
fetch "$MIMALLOC_LICENSE_URL" "$MIMALLOC_LICENSE_SHA256" $T/lic/mimalloc
fetch "$MUSL_LICENSE_URL" "$MUSL_LICENSE_SHA256" $T/lic/musl
R=$B/$P-source/appimage-runtime
tar -xOzf $R/type2-runtime-$RUNTIME_COMMIT.tar.gz type2-runtime-$RUNTIME_COMMIT/LICENSE >$T/lic/runtime
tar -xOJf $R/fuse-3.15.0.tar.xz fuse-3.15.0/LGPL2.txt >$T/lic/fuse
tar -xOzf $R/squashfuse-0.5.2.tar.gz squashfuse-0.5.2/LICENSE >$T/lic/squashfuse
RT="AppImage type2 runtime 20251108"
CGO_ENABLED=1 go run ./cmd/notices -goos linux -goarch amd64 -o $W/linux/THIRD_PARTY_NOTICES.txt -extra "$EMBEDDED" \
	-extra "The AppImage runtime: the start of the .AppImage file (packaging/README.md)=$M/packaging/RUNTIME.txt" \
	-extra "$RT: type2-runtime, commit $RUNTIME_COMMIT (MIT)=$T/lic/runtime" \
	-extra "$RT: libfuse 3.15.0, the library (LGPL-2.1)=$T/lic/fuse" \
	-extra "$RT: squashfuse 0.5.2 (BSD-2-Clause)=$T/lic/squashfuse" \
	-extra "$RT: zstd (BSD-3-Clause)=$T/lic/zstd" \
	-extra "$RT: zlib (Zlib)=$T/lic/zlib" \
	-extra "$RT: mimalloc (MIT)=$T/lic/mimalloc" \
	-extra "$RT: musl libc (MIT)=$T/lic/musl"
check_notices $W/linux/crucible-debug-recorder $W/linux/THIRD_PARTY_NOTICES.txt
A=$W/AppDir
D=$A/usr/share/doc/crucible-debug-recorder
install -Dm755 $W/linux/crucible-debug-recorder $A/usr/bin/crucible-debug-recorder
install -Dm755 packaging/appimage/AppRun $A/AppRun
install -Dm644 packaging/appimage/crucible-debug-recorder.desktop $A/crucible-debug-recorder.desktop
install -Dm644 packaging/appimage/crucible-debug-recorder.desktop $A/usr/share/applications/crucible-debug-recorder.desktop
install -Dm644 frontend/shared/brand/icon-512.png $A/crucible-debug-recorder.png
install -Dm644 frontend/shared/brand/icon-512.png $A/usr/share/icons/hicolor/512x512/apps/crucible-debug-recorder.png
install -d $D
from_template packaging/README-linux.txt >$D/README.txt
cp $B/$P-source/LICENSE $D/LICENSE
cp $W/linux/THIRD_PARTY_NOTICES.txt $D/THIRD_PARTY_NOTICES.txt
attribution $D ""
desktop-file-validate $A/crucible-debug-recorder.desktop
find $A -exec touch -h -d "@$EPOCH" {} +
(cd $T && ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 ./appimagetool --no-appstream --runtime-file $T/runtime-x86_64 \
	$A "/out/$P-linux-x86_64.AppImage")
chmod 755 "/out/$P-linux-x86_64.AppImage"

echo "== Windows ZIP"
CGO_ENABLED=0 go run ./cmd/notices -goos windows -goarch amd64 -o $W/windows/THIRD_PARTY_NOTICES.txt -extra "$EMBEDDED"
check_notices $W/windows/crucible-debug-recorder.exe $W/windows/THIRD_PARTY_NOTICES.txt
Z=$W/zip/crucible-debug-recorder-$VERSION
mkdir -p $Z
cp $W/windows/crucible-debug-recorder.exe $Z/
from_template packaging/README-windows.txt >$W/readme.txt && crlf $W/readme.txt $Z/README.txt
crlf $B/$P-source/LICENSE $Z/LICENSE.txt
crlf $W/windows/THIRD_PARTY_NOTICES.txt $Z/THIRD_PARTY_NOTICES.txt
attribution $W ".win"
for f in LICENSE-MIT AUTHORS CONTRIBUTORS; do crlf $W/$f.win $Z/$f.txt; done
cp $W/CREDITS.md $Z/CREDITS.md
find $W/zip -exec touch -h -d "@$EPOCH" {} +
(cd $W/zip && find crucible-debug-recorder-$VERSION -type f | sort | zip -X -D -9 -q -@ "/out/$P-windows-amd64.zip")

echo "== done"
ls -l /out >&2
