// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

// Command vendorjs copies the site's debug link client (site/static/js/flasher/link.js and the modules it imports)
// into frontend/shared, so the app embeds the same code the web tools run, byte for byte, and keeps no protocol code
// of its own. frontend/shared is not committed: `make` (or `go generate ./...`) runs this before every build, and
// vendorjs_test.go fails when the copy differs from the site's.
//
//	go run ./cmd/vendorjs [-check]
package main

import (
	"bytes"
	"flag"
	"fmt"
	"os"
	"path/filepath"
)

// Files are link.js and everything it imports, relative to site/static/js.
var Files = []string{
	"flasher/link.js",
	"flasher/bytes.js",
	"flasher/usbserial.js",
	"flasher/adapter.js",
	"flasher/serialread.js",
	"diag.js",
}

// Source is site/static/js, seen from this module's directory (tools/debug-recorder).
const Source = "../../site/static/js"

// Dest is where the frontend imports them from.
const Dest = "frontend/shared"

// Brand is Crucible's mark, as the site uses it (docs/crucible/brand: the hot-core mark and its icon), copied the same
// way so the app shows the project's own logo and its source stays the one in docs: from -> to, from this module's
// directory. The window shows the SVG; scripts/macos-app.sh makes the app icon from the PNG.
var Brand = [][2]string{
	{"../../docs/crucible/brand/mark-hot-core.svg", "frontend/shared/brand/mark.svg"},
	{"../../docs/crucible/brand/hot-core-icon-512.png", "frontend/shared/brand/icon-512.png"},
}

func run(root string, check bool) error {
	copies := [][2]string{}
	for _, f := range Files {
		copies = append(copies, [2]string{filepath.Join(Source, f), filepath.Join(Dest, f)})
	}
	for _, c := range append(copies, Brand...) {
		src, err := os.ReadFile(filepath.Join(root, c[0]))
		if err != nil {
			return fmt.Errorf("read %s: %w (run from tools/debug-recorder inside the Crucible tree)", c[0], err)
		}
		dst := filepath.Join(root, c[1])
		if check {
			got, err := os.ReadFile(dst)
			if err != nil || !bytes.Equal(got, src) {
				return fmt.Errorf("%s differs from the site's copy: run go run ./cmd/vendorjs", dst)
			}
			continue
		}
		if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
			return err
		}
		if err := os.WriteFile(dst, src, 0o644); err != nil {
			return err
		}
	}
	return nil
}

func main() {
	check := flag.Bool("check", false, "only check that frontend/shared matches the site")
	flag.Parse()
	if err := run(".", *check); err != nil {
		fmt.Fprintln(os.Stderr, "vendorjs:", err)
		os.Exit(1)
	}
}
