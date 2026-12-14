// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package main

import (
	"os"
	"path/filepath"
	"regexp"
	"testing"
)

const root = "../.."

// Every module link.js imports, and theirs, is in Files: a new import in the site breaks the embedded copy otherwise.
func TestFilesCoverImports(t *testing.T) {
	if _, err := os.Stat(filepath.Join(root, Source, "flasher/link.js")); err != nil {
		t.Skip("not inside the Crucible tree")
	}
	have := map[string]bool{}
	for _, f := range Files {
		have[f] = true
	}
	imp := regexp.MustCompile(`(?m)^import .* from "(\.[^"]+)";`)
	for _, f := range Files {
		b, err := os.ReadFile(filepath.Join(root, Source, f))
		if err != nil {
			t.Fatal(err)
		}
		for _, m := range imp.FindAllStringSubmatch(string(b), -1) {
			dep := filepath.ToSlash(filepath.Clean(filepath.Join(filepath.Dir(f), m[1])))
			if !have[dep] {
				t.Errorf("%s imports %s, which is not in Files", f, dep)
			}
		}
	}
}

func TestSharedCopyIsCurrent(t *testing.T) {
	if _, err := os.Stat(filepath.Join(root, Source, "flasher/link.js")); err != nil {
		t.Skip("not inside the Crucible tree")
	}
	if err := run(root, true); err != nil {
		t.Fatal(err)
	}
}
