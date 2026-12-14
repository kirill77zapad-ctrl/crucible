# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# Every download the packaging makes, pinned by SHA-256 (packaging/README.md). Sourced by the other scripts.
# AppImage's own tools: appimagetool 1.9.1 and the type2 runtime 20251108 (its commit, its signature and signing key)
APPIMAGETOOL_URL=https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage
APPIMAGETOOL_SHA256=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
RUNTIME_COMMIT=dd6cebedcbddde9c82f89b011e8e1d40b6e43868
RUNTIME_URL=https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64
RUNTIME_SHA256=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d
RUNTIME_SIG_URL=$RUNTIME_URL.sig
RUNTIME_SIG_SHA256=de8262d60b5f82bcff11b77598aedef86d2c375fc246d6a675f6cac68b6dfda7
RUNTIME_KEY_URL=https://raw.githubusercontent.com/AppImage/type2-runtime/$RUNTIME_COMMIT/signing-pubkey.asc
RUNTIME_KEY_SHA256=db8b615eb5bbf5e8418d52906b4a492960926370e2c5041ad6acaccda56ef0c6
# The runtime's corresponding source: its own tree at that commit and the two libraries its build script fetches (the
# same SHA-256 its scripts/common/install-dependencies.sh checks)
RUNTIME_SRC_URL=https://github.com/AppImage/type2-runtime/archive/$RUNTIME_COMMIT.tar.gz
RUNTIME_SRC_SHA256=f5fec23be76e50e2445ed2d018bac49b367490fc483c62c4637e99ec705d27ba
FUSE_URL=https://github.com/libfuse/libfuse/releases/download/fuse-3.15.0/fuse-3.15.0.tar.xz
FUSE_SHA256=70589cfd5e1cff7ccd6ac91c86c01be340b227285c5e200baa284e401eea2ca0
SQUASHFUSE_URL=https://github.com/vasi/squashfuse/archive/0.5.2.tar.gz
SQUASHFUSE_SHA256=db0238c5981dabbd80ee09ae15387f390091668ca060a7bc38047912491443d3
# The runtime links static zstd, zlib, mimalloc and musl (from Alpine 3.21 when it was built, 2025-12-08): their license
# files, at the versions Alpine 3.21 shipped then
ZSTD_LICENSE_URL=https://raw.githubusercontent.com/facebook/zstd/v1.5.6/LICENSE
ZSTD_LICENSE_SHA256=7055266497633c9025b777c78eb7235af13922117480ed5c674677adc381c9d8
ZLIB_LICENSE_URL=https://raw.githubusercontent.com/madler/zlib/v1.3.1/LICENSE
ZLIB_LICENSE_SHA256=845efc77857d485d91fb3e0b884aaa929368c717ae8186b66fe1ed2495753243
MIMALLOC_LICENSE_URL=https://raw.githubusercontent.com/microsoft/mimalloc/v2.1.7/LICENSE
MIMALLOC_LICENSE_SHA256=19c99805e7a44a34b297a75d1edea9985e300066dfc024d5c99d4236d4573b5d
MUSL_LICENSE_URL='https://git.musl-libc.org/cgit/musl/plain/COPYRIGHT?h=v1.2.5'
MUSL_LICENSE_SHA256=f9bc4423732350eb0b3f7ed7e91d530298476f8fec0c6c427a1c04ade22655af

# fetch <url> <sha256> <file>: download and check, or fail
fetch() {
	curl -fsSL --retry 3 -o "$3" "$1"
	echo "$2  $3" | sha256sum -c - >/dev/null || { echo "fetch: $1 does not match its pinned SHA-256" >&2; return 1; }
}
