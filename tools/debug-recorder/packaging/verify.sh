#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# Checks the release downloads before they are published (packaging/README.md). On a Mac, with Docker on an x86_64
# host (DOCKER_HOST, as for release.sh). Starts the apps with -simulate only: no radio, no serial port.
#   [DOCKER_HOST=ssh://<x86_64 host>] packaging/verify.sh <dist dir> [evidence dir]
set -eu
cd "$(dirname "$0")/.."
dist=$(cd "$1" && pwd)
ev=${2:-$dist/../evidence}
mkdir -p "$ev" && ev=$(cd "$ev" && pwd)
P=$(cd "$dist" && ls *-SHA256SUMS | sed 's/-SHA256SUMS$//')
VERSION=${P#debug-recorder-v}
ok() { echo "ok   $*"; }
bad() { echo "FAIL $*" >&2; exit 1; }

echo "== checksums"
(cd "$dist" && shasum -a 256 -c "$P-SHA256SUMS") || bad "SHA256SUMS"
[ "$(wc -l <"$dist/$P-SHA256SUMS")" -eq 4 ] || bad "SHA256SUMS should list four files"
ok "SHA256SUMS"

# forbidden <listing> <what>: no recording, key, certificate, radio image, codec or Git data in a download
forbidden='\.(jsonl|bin|hex|dfu|p12|pfx|pem|key|cer|mobileprovision|provisionprofile|wav|raw|pcm)$|(^|/)\.git(/|$)|(^|/)\.env$|id_(rsa|ed25519)|codecs?/|keychain'
forbidden() {
	if grep -Ei "$forbidden" "$1" >/dev/null; then grep -Ei "$forbidden" "$1" >&2; bad "$2 holds a file it must not"; fi
	ok "$2: no recording, key, radio image or Git data ($(wc -l <"$1" | tr -d ' ') files)"
}

echo "== source package"
tar -tzf "$dist/$P-source.tar.gz" >"$ev/source.files"
forbidden "$ev/source.files" "source package"
grep -q "^$P-source/tools/debug-recorder/vendor/modules.txt$" "$ev/source.files" || bad "the source package has no vendor/"
grep -q "^$P-source/appimage-runtime/fuse-3.15.0.tar.xz$" "$ev/source.files" || bad "the source package lacks the runtime source"

# the notices FORKING.md asks of RadioFoundry's code, as the source package holds them: every download must carry the
# same text (the Windows ZIP with CRLF line ends)
ref=$(mktemp -d)
tar -xzf "$dist/$P-source.tar.gz" -C "$ref" --strip-components 1 "$P-source/LICENSE" "$P-source/LICENSE-MIT" \
	"$P-source/AUTHORS" "$P-source/CONTRIBUTORS" "$P-source/CREDITS.md"
for f in LICENSE LICENSE-MIT AUTHORS CONTRIBUTORS CREDITS.md REUSE.toml LICENSES/GPL-3.0-or-later.txt LICENSES/MIT.txt; do
	grep -qx "$P-source/$f" "$ev/source.files" || bad "the source package has no $f"
done
grep -q 'The RadioFoundry Authors' "$ref/LICENSE-MIT" && grep -q 'The RadioFoundry Authors' "$ref/AUTHORS" || bad "attribution text"
ok "source package: LICENSE, LICENSE-MIT, AUTHORS, CONTRIBUTORS, CREDITS.md, LICENSES/ and REUSE.toml"
# attribution <dir> <suffix> <what>: LICENSE, LICENSE-MIT, AUTHORS, CONTRIBUTORS (each + suffix) and CREDITS.md match the
# source package's; the notices name each embedded file with its own license and RadioFoundry's authors
attribution() {
	for f in LICENSE LICENSE-MIT AUTHORS CONTRIBUTORS; do
		[ -f "$1/$f$2" ] || bad "$3 has no $f$2"
		tr -d '\r' <"$1/$f$2" | cmp -s - "$ref/$f" || bad "$3: $f$2 differs from the source package's $f"
	done
	cmp -s "$1/CREDITS.md" "$ref/CREDITS.md" || bad "$3: CREDITS.md differs from the source package's"
	n=$1/THIRD_PARTY_NOTICES.txt
	for want in 'site/static/js/flasher/link.js: MIT' 'site/static/js/flasher/serialread.js: GPL-3.0-or-later' \
		'site/static/js/diag.js: MIT' 'Copyright (c) 2026 The RadioFoundry Authors' 'docs/crucible/brand/mark-hot-core.svg: MIT'; do
		tr -d '\r' <"$n" | grep -qF "$want" || bad "$3: the notices lack \"$want\""
	done
	! grep -q "Crucible's debug link client" "$n" || bad "$3: the notices call RadioFoundry's files Crucible's"
	ok "$3: LICENSE, LICENSE-MIT, AUTHORS, CONTRIBUTORS and CREDITS.md match the source package; notices name each embedded file's license"
}

echo "== Windows ZIP"
unzip -Z1 "$dist/$P-windows-amd64.zip" | sort >"$ev/windows.files"
forbidden "$ev/windows.files" "Windows ZIP"
want=$(printf '%s\n' AUTHORS.txt CONTRIBUTORS.txt CREDITS.md LICENSE-MIT.txt LICENSE.txt README.txt THIRD_PARTY_NOTICES.txt \
	crucible-debug-recorder.exe | sed "s|^|crucible-debug-recorder-$VERSION/|" | sort)
[ "$(cat "$ev/windows.files")" = "$want" ] || bad "the ZIP should hold exactly: $want"
unzip -tq "$dist/$P-windows-amd64.zip" >/dev/null || bad "the ZIP does not test clean"
t=$(mktemp -d)
unzip -q "$dist/$P-windows-amd64.zip" -d "$t"
python3 -I - "$t/crucible-debug-recorder-$VERSION/crucible-debug-recorder.exe" <<'PY' | tee "$ev/windows-pe.txt"
import struct, sys
b = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', b, 0x3c)[0]
assert b[pe:pe + 4] == b'PE\0\0', 'no PE signature'
machine = struct.unpack_from('<H', b, pe + 4)[0]
magic = struct.unpack_from('<H', b, pe + 24)[0]
subsystem = struct.unpack_from('<H', b, pe + 24 + 68)[0]
assert machine == 0x8664, f'machine {machine:#x}, not x86-64'
assert magic == 0x20b, 'not PE32+'
assert subsystem == 2, f'subsystem {subsystem}, not the Windows GUI'
print(f'PE32+ x86-64, Windows GUI subsystem, {len(b)} bytes')
PY
go version -m "$t/crucible-debug-recorder-$VERSION/crucible-debug-recorder.exe" >"$ev/windows-buildinfo.txt"
grep -q 'GOOS=windows' "$ev/windows-buildinfo.txt" && grep -q 'GOARCH=amd64' "$ev/windows-buildinfo.txt" || bad "build info"
grep -q 'WebView2' "$t/crucible-debug-recorder-$VERSION/README.txt" || bad "the README does not name WebView2"
attribution "$t/crucible-debug-recorder-$VERSION" .txt "Windows ZIP"
rm -rf "$t"
ok "Windows ZIP: eight files, PE32+ x86-64 GUI, the README names WebView2 (not run: no Windows here)"

echo "== macOS disk image"
mnt=$(mktemp -d)
hdiutil attach -quiet -nobrowse -readonly -mountpoint "$mnt" "$dist/$P-macos-universal.dmg"
trap 'hdiutil detach -quiet "$mnt" 2>/dev/null || true' EXIT
app="$mnt/Crucible Debug Recorder.app"
(cd "$mnt" && find . | sed 's|^\./||') | sort >"$ev/macos.files"
forbidden "$ev/macos.files" "disk image"
for f in README.txt THIRD_PARTY_NOTICES.txt Applications; do [ -e "$mnt/$f" ] || bad "the disk image has no $f"; done
attribution "$mnt" .txt "disk image"
codesign --verify --strict --deep --verbose=2 "$app" 2>&1 | tee "$ev/macos-codesign-verify.txt"
codesign -dvv "$app" 2>&1 | grep -E '^(Identifier|Format|Authority|TeamIdentifier|Timestamp|Runtime Version|CodeDirectory)' | tee "$ev/macos-codesign.txt"
grep -q 'flags=0x10000(runtime)' "$ev/macos-codesign.txt" || bad "no hardened runtime"
spctl -a -vv -t exec "$app" >"$ev/macos-gatekeeper.txt" 2>&1 || true
archs=$(lipo -archs "$app/Contents/MacOS/crucible-debug-recorder")
[ "$archs" = "x86_64 arm64" ] || [ "$archs" = "arm64 x86_64" ] || bad "architectures: $archs"
echo "architectures: $archs" | tee "$ev/macos-archs.txt"
plutil -extract LSMinimumSystemVersion raw "$app/Contents/Info.plist" | tee -a "$ev/macos-archs.txt"
# start each architecture from the mounted image with a simulated radio; Intel through Rosetta when this Mac has it
for a in arm64 x86_64; do
	if [ $a = x86_64 ] && ! arch -x86_64 /usr/bin/true 2>/dev/null; then echo "skip x86_64 run: no Rosetta"; continue; fi
	arch -$a "$app/Contents/MacOS/crucible-debug-recorder" -simulate >"$ev/macos-run-$a.log" 2>&1 &
	pid=$!
	sleep 8
	kill -0 $pid 2>/dev/null || { cat "$ev/macos-run-$a.log" >&2; bad "the $a app exited"; }
	# no screen capture (it would take the whole desktop): the log shows the window's web view loaded app.js
	grep -q 'url=/app.js' "$ev/macos-run-$a.log" || { cat "$ev/macos-run-$a.log" >&2; bad "the $a app's window did not load its page"; }
	kill $pid; wait $pid 2>/dev/null || true
	ok "macOS $a: started from the mounted image with -simulate, ran 8 s, its window loaded the page"
done
hdiutil detach -quiet "$mnt"
trap - EXIT
ok "disk image: mounts, codesign --strict passes, hardened runtime, $archs (Gatekeeper's verdict: macos-gatekeeper.txt)"

echo "== Linux AppImage"
img=$P-linux-x86_64.AppImage
# run_linux <name> <image@digest> <packages>: start the AppImage in a fresh container with no FUSE device
run_linux() {
	tar -C "$dist" -cf - "$img" | docker run --rm -i --platform linux/amd64 -e IMG="$img" -e PKGS="$3" "$2" sh -c '
		set -eu
		mkdir /t && cd /t && tar -xf -
		export DEBIAN_FRONTEND=noninteractive
		apt-get update -qq >/dev/null
		apt-get install -qq -y --no-install-recommends $PKGS >/dev/null
		chmod +x "$IMG"
		. /etc/os-release
		{
		echo "system: $PRETTY_NAME, glibc $(ldd --version | head -1 | sed "s/.* //")"
		[ -e /dev/fuse ] && echo "fuse: /dev/fuse present" || echo "fuse: no /dev/fuse"
		echo "-- the AppImage without --appimage-extract-and-run:"
		timeout 20 ./"$IMG" --appimage-version 2>&1 | tail -2 || true
		} >log.txt
		if [ -n "${PKGS##*webkit*}" ]; then
			set +e; ./"$IMG" --appimage-extract-and-run -simulate >>log.txt 2>&1; echo "exit $?" >>log.txt; set -e
		else
			Xvfb :9 -screen 0 1280x900x24 >/dev/null 2>&1 & sleep 2
			# WebKit sandboxes its web process with bubblewrap, which cannot make namespaces in an unprivileged
			# container: turned off here only, for this smoke run, never in the app
			echo "note: WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1 for this container run only" >>log.txt
			DISPLAY=:9 WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1 ./"$IMG" --appimage-extract-and-run -simulate >run.txt 2>&1 & pid=$!
			sleep 25
			kill -0 $pid && echo "running after 25 s" >>log.txt || { echo "exited" >>log.txt; cat run.txt >>log.txt; }
			DISPLAY=:9 xwininfo -root -tree | grep -i "crucible debug recorder" | head -3 >>log.txt || echo "no window" >>log.txt
			DISPLAY=:9 import -window root shot.png
			kill $pid || true
			echo "-- binary needs:" >>log.txt
			./"$IMG" --appimage-extract >/dev/null
			objdump -T squashfs-root/usr/bin/crucible-debug-recorder | grep -o "GLIBC_[0-9.]*" | sort -uV | tail -1 >>log.txt
			ldd squashfs-root/usr/bin/crucible-debug-recorder | grep -E "gtk|webkit|not found" >>log.txt || true
			find squashfs-root | sort | sed "s|^squashfs-root/||" >files.txt
			cp -R squashfs-root/usr/share/doc/crucible-debug-recorder doc
		fi
		tar -cf - *.txt *.png doc 2>/dev/null' | (mkdir -p "$ev/linux-$1" && tar -xf - -C "$ev/linux-$1")
	cat "$ev/linux-$1/log.txt"
}
gui="libgtk-4-1 libwebkitgtk-6.0-4 dbus-x11 xvfb x11-utils imagemagick binutils ca-certificates"
run_linux debian13 debian@sha256:3cda3ca472ce45507a5109c6a3907093e24d9ae67d55954c9a07a45665dafba2 "$gui"
grep -q "running after 25 s" "$ev/linux-debian13/log.txt" && grep -qi "crucible debug recorder" "$ev/linux-debian13/log.txt" || bad "Debian 13 run"
run_linux ubuntu2404 ubuntu@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391 "$gui"
grep -q "running after 25 s" "$ev/linux-ubuntu2404/log.txt" && grep -qi "crucible debug recorder" "$ev/linux-ubuntu2404/log.txt" || bad "Ubuntu 24.04 run"
forbidden "$ev/linux-debian13/files.txt" "AppImage"
attribution "$ev/linux-debian13/doc" "" "AppImage"
run_linux nogtk debian@sha256:3cda3ca472ce45507a5109c6a3907093e24d9ae67d55954c9a07a45665dafba2 "ca-certificates"
grep -q "libgtk-4-1 libwebkitgtk-6.0-4" "$ev/linux-nogtk/log.txt" && grep -q "exit 127" "$ev/linux-nogtk/log.txt" || bad "no hint without GTK"
ok "AppImage: runs with no FUSE on Debian 13 and Ubuntu 24.04 and draws its window; names the packages without GTK"
echo "evidence: $ev"
