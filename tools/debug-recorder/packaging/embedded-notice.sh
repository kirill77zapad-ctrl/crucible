#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# Prints the notice section for the files of the Crucible tree the app embeds (cmd/vendorjs): each file with the
# license and copyright lines of its own header, so a notice can never call a RadioFoundry file Crucible's or give a
# GPL file another license; then the MIT license text. Fails on a file without an SPDX line.
#   packaging/embedded-notice.sh <source root>      (the folder that holds site/, docs/ and tools/debug-recorder)
set -eu
root=$1
mod=$root/tools/debug-recorder
cat <<'TXT'
The app's window embeds these files of the Crucible tree unchanged, with the license and copyright of each file's
own header. The RadioFoundry Authors are everyone who has contributed to RadioFoundry: AUTHORS and CONTRIBUTORS,
included with this download, name them.

TXT
for f in $(sed -n 's/^\t"\(.*\.js\)",$/\1/p' "$mod/cmd/vendorjs/main.go"); do
	file=$root/site/static/js/$f
	# the tag is split so this script's own header stays the only one REUSE reads here
	spdx=$(sed -n "1,5s|^// SPDX""-License-Identifier: ||p" "$file")
	[ -n "$spdx" ] || { echo "embedded-notice.sh: site/static/js/$f has no SPDX line" >&2; exit 1; }
	echo "site/static/js/$f: $spdx"
	sed -n '1,6s|^// \(Copyright .*\)|    \1|p' "$file"
done
# Crucible's mark has no room for a header: REUSE.toml gives its license ("docs/crucible/brand/**")
for f in $(sed -n 's|^\t{"\.\./\.\./\(docs/crucible/brand/[^"]*\)".*|\1|p' "$mod/cmd/vendorjs/main.go"); do
	grep -q '^path = \["docs/crucible/brand/\*\*"\]' "$root/REUSE.toml" || { echo "embedded-notice.sh: REUSE.toml lost the mark" >&2; exit 1; }
	echo "$f: MIT"
	echo "    Copyright (c) 2026 David Behnke"
done
printf '\nThe GPL-3.0-or-later text is LICENSE. The MIT license, as LICENSE-MIT gives it:\n\n'
cat "$root/LICENSE-MIT"
