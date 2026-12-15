<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (c) 2026 David Behnke -->

# Debug Recorder release downloads

How the recorder's downloads are made. Nothing here runs in the firmware build, the site build or `tools/ci.sh`:
only whoever makes a recorder release needs Docker and a Mac.

```
SIGN_ID="Apple Development: <name> (<team>)" packaging/release.sh      # dist/debug-recorder-v<version>/
```

It refuses a tree with uncommitted changes and uploads nothing. The output:

| File | What |
|---|---|
| `debug-recorder-v<version>-linux-x86_64.AppImage` | Linux x86_64. Uses the system's GTK 4.10+ and WebKitGTK 6.0 |
| `debug-recorder-v<version>-windows-amd64.zip` | `crucible-debug-recorder-<version>/`: the `.exe` (unsigned), `README.txt` and the notices (below) |
| `debug-recorder-v<version>-macos-universal.dmg` | The app (arm64 and x86_64, macOS 13+), signed with `SIGN_ID` and the hardened runtime, not notarized; `README.txt` and the notices (below) |
| `debug-recorder-v<version>-source.tar.gz` | The corresponding source of all three ([SOURCE.txt](SOURCE.txt)) |
| `debug-recorder-v<version>-SHA256SUMS` | The SHA-256 of the four files above |

Each package carries the notices [FORKING.md](../../../FORKING.md) asks of RadioFoundry's code beside the GPL:
`LICENSE`, `LICENSE-MIT`, `AUTHORS`, `CONTRIBUTORS` (`.txt` on Windows and in the disk image, the AppImage in
`usr/share/doc/crucible-debug-recorder/`), `CREDITS.md`, and `THIRD_PARTY_NOTICES.txt`: every Go module in the binary
and each embedded file of the Crucible tree with the license and copyright of its own header
([embedded-notice.sh](embedded-notice.sh)). The source package adds `LICENSES/` and `REUSE.toml`. `verify.sh` checks
that each package's copies match the source package's.

Every name starts with `debug-recorder-`, so the site's firmware release reader (`github_releases` in
`tools/crucible_site.py`, which takes only `crucible-*.zip` with a `.sha256` sidecar) never takes a recorder release
for a firmware release.

## Steps

1. **Source package** (builder image). `git archive` of the commit: `tools/debug-recorder`, the site's debug link
   client and Crucible's mark that `cmd/vendorjs` copies, `LICENSE` and `LICENSE-MIT`. Then `go mod vendor` (checked
   by `go mod verify` against `go.sum`) and the AppImage runtime's source ([RUNTIME.txt](RUNTIME.txt)). GNU tar with
   sorted names, the commit's time and no owner, so the same commit gives the same bytes.
2. **Linux and Windows** (builder image), from the source package alone, with `-mod=vendor`, `-trimpath` and no
   build id. `cmd/notices` writes each target's `THIRD_PARTY_NOTICES.txt` from `go list -deps`; the build fails if
   the modules `go version -m` finds in the binary differ from those the notices name.
3. **AppImage**: the binary, `AppRun` (names the packages to install when GTK or WebKitGTK is missing), the desktop
   file, the icon and the docs, packed by appimagetool 1.9.1 with the type2 runtime 20251108. Both are downloads
   pinned by SHA-256 in [pins.sh](pins.sh); the runtime's signature is checked with gpg against the signing key at its
   release commit.
4. **macOS** ([macos.sh](macos.sh), on the Mac): arm64 and amd64 builds from the source package, `lipo`, the bundle
   from `scripts/macos-app.sh`, `hdiutil` (HFS+, UDZO).
5. `shasum -a 256` of the four downloads.

The builder image ([Dockerfile](Dockerfile)) is Ubuntu 24.04 by digest, packages from an Ubuntu archive snapshot,
and the official Go 1.27.4 archive by SHA-256. Ubuntu 24.04 is the oldest common release with GTK 4.10 and WebKitGTK
6.0, so the binary can need no newer glibc than 2.39 (verify.sh reports what it does need: 2.34 for 0.1.0). The AppImage and the ZIP are reproducible from the same commit; the disk
image is not (`hdiutil` and the signature differ on each run), so its checksum is the one published.

## Checks before a release

```
packaging/verify.sh dist/debug-recorder-v<version>
```

It checks the sums, that no download holds a recording, key or radio image, the ZIP's files and the `.exe`'s PE
header (x86-64, GUI), the AppImage in clean Debian 13 and Ubuntu 24.04 containers with no FUSE (it starts with
`--appimage-extract-and-run -simulate` under Xvfb and draws its window, with WebKit's bubblewrap sandbox off for
that container run only, since an unprivileged container cannot make its namespaces, and names the missing packages in a container
without GTK), and the disk image (it mounts, `codesign --verify --strict` passes, both architectures start with
`-simulate`). Windows is not run here: someone checks it on a Windows computer.

## Publishing

A recorder release is a GitHub release of its own, apart from the firmware's:

```
gh -R wc8mi/crucible release create debug-recorder-v<version> --target <the commit release.sh printed, on main> --latest=false \
	--title "Crucible Debug Recorder <version>" --notes-file <notes> dist/debug-recorder-v<version>/*
```

`--latest=false` keeps the newest firmware release the latest. The site's Tools page names the files from
[site/crucible/tools/tools.toml](../../../site/crucible/tools/tools.toml), and links them only after the site build
checked them against the release's assets (CRUCIBLE.md, [Desktop tools](../../../CRUCIBLE.md#desktop-tools)).
