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

func run(root string, check bool) error {
	for _, f := range Files {
		src, err := os.ReadFile(filepath.Join(root, Source, f))
		if err != nil {
			return fmt.Errorf("read the site's %s: %w (run from tools/debug-recorder inside the Crucible tree)", f, err)
		}
		dst := filepath.Join(root, Dest, f)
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
