// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package main

import (
	"bytes"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestModulesDropsMainAndRepeats(t *testing.T) {
	out := `{"Module":{"Path":"example.com/main","Main":true}}
{}
{"Module":{"Path":"b.example/x","Version":"v1.0.0","Dir":"/b"}}
{"Module":{"Path":"a.example/y","Version":"v2.0.0","Dir":"/a"}}
{"Module":{"Path":"b.example/x","Version":"v1.0.0","Dir":"/b"}}`
	mods, err := modules(func() ([]byte, error) { return []byte(out), nil })
	if err != nil {
		t.Fatal(err)
	}
	if len(mods) != 2 || mods[0].Path != "a.example/y" || mods[1].Path != "b.example/x" {
		t.Fatalf("got %+v", mods)
	}
}

func TestWriteHasEveryLicenseAndFailsWithoutOne(t *testing.T) {
	d := t.TempDir()
	must := func(p, s string) {
		if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(p, []byte(s), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	must(filepath.Join(d, "goroot", "LICENSE"), "GO LICENSE")
	must(filepath.Join(d, "a", "COPYING"), "A LICENSE")
	must(filepath.Join(d, "extra.txt"), "EXTRA LICENSE")
	mods := []Module{{Path: "a.example/y", Version: "v2.0.0", Dir: filepath.Join(d, "a")}}
	var buf bytes.Buffer
	err := write(&buf, "linux/amd64", filepath.Join(d, "goroot"), "go1.0", mods, [][2]string{{"Extra", filepath.Join(d, "extra.txt")}})
	if err != nil {
		t.Fatal(err)
	}
	for _, want := range []string{"(linux/amd64)", "GO LICENSE", "a.example/y v2.0.0", "A LICENSE", "Extra\n-----", "EXTRA LICENSE"} {
		if !strings.Contains(buf.String(), want) {
			t.Errorf("notices lack %q", want)
		}
	}
	mods = append(mods, Module{Path: "b.example/x", Version: "v1", Dir: filepath.Join(d, "b")})
	if err := write(&bytes.Buffer{}, "linux/amd64", filepath.Join(d, "goroot"), "go1.0", mods, nil); err == nil {
		t.Fatal("a module with no license file passed")
	}
}
