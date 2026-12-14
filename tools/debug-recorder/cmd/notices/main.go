// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

// Command notices writes THIRD_PARTY_NOTICES.txt for one build of the recorder: the license text of every Go module
// linked into the binary for that GOOS and GOARCH (go list -deps, so a module used on one system only is named only
// there), the Go standard library's, and extra sections from files given with -extra (the site's link.js is MIT, the
// AppImage runtime has its own components). A module without a license file fails the run: a notice is never left out.
//
//	go run ./cmd/notices -goos windows -goarch amd64 -o THIRD_PARTY_NOTICES.txt [-extra title=file ...]
package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
)

// Module is the part of go list's output this command reads.
type Module struct {
	Path    string
	Version string
	Dir     string
	Main    bool
}

// licenseNames are the file names taken as a module's license, in the order they are tried.
var licenseNames = []string{"LICENSE", "LICENSE.txt", "LICENSE.md", "LICENCE", "COPYING", "LICENSE-MIT"}

// modules lists the modules the packages of this module depend on for the target in the environment.
func modules(list func() ([]byte, error)) ([]Module, error) {
	out, err := list()
	if err != nil {
		return nil, err
	}
	seen := map[string]Module{}
	dec := json.NewDecoder(bytes.NewReader(out))
	for {
		var p struct{ Module *Module }
		if err := dec.Decode(&p); errors.Is(err, io.EOF) {
			break
		} else if err != nil {
			return nil, err
		}
		if p.Module != nil && !p.Module.Main {
			seen[p.Module.Path] = *p.Module
		}
	}
	mods := make([]Module, 0, len(seen))
	for _, m := range seen {
		mods = append(mods, m)
	}
	sort.Slice(mods, func(i, j int) bool { return mods[i].Path < mods[j].Path })
	return mods, nil
}

func license(dir string) (string, error) {
	for _, n := range licenseNames {
		if b, err := os.ReadFile(filepath.Join(dir, n)); err == nil {
			return string(b), nil
		}
	}
	return "", fmt.Errorf("no license file in %s", dir)
}

func section(w io.Writer, title, text string) {
	fmt.Fprintf(w, "%s\n%s\n\n%s\n\n", title, strings.Repeat("-", len(title)), strings.TrimSpace(text))
}

// write puts the notices together: the header, the standard library, each module, then the extras in order.
func write(w io.Writer, target, goroot, goversion string, mods []Module, extras [][2]string) error {
	fmt.Fprintf(w, "Crucible Debug Recorder: third-party notices (%s)\n\n", target)
	fmt.Fprint(w, "The recorder is GPL-3.0-or-later (LICENSE). Its binary contains the following software, each under its\n"+
		"own license, reproduced here as each license requires.\n\n")
	// an official Go archive has it in GOROOT; some packagers put GOROOT one folder down
	std, err := os.ReadFile(filepath.Join(goroot, "LICENSE"))
	if errors.Is(err, os.ErrNotExist) {
		std, err = os.ReadFile(filepath.Join(goroot, "..", "LICENSE"))
	}
	if err != nil {
		return fmt.Errorf("the Go license: %w", err)
	}
	section(w, "The Go standard library and runtime ("+goversion+")", string(std))
	for _, m := range mods {
		dir := m.Dir
		if dir == "" {
			return fmt.Errorf("%s: no module directory (run go mod download, or build from the source package)", m.Path)
		}
		text, err := license(dir)
		if err != nil {
			return fmt.Errorf("%s: %w", m.Path, err)
		}
		section(w, m.Path+" "+m.Version, text)
	}
	for _, e := range extras {
		b, err := os.ReadFile(e[1])
		if err != nil {
			return err
		}
		section(w, e[0], string(b))
	}
	return nil
}

// goEnv reads go env, so the target and toolchain named are the ones the build uses.
func goEnv(target []string, keys ...string) ([]string, error) {
	cmd := exec.Command("go", append([]string{"env"}, keys...)...)
	cmd.Env = append(os.Environ(), target...)
	out, err := cmd.Output()
	if err != nil {
		return nil, fmt.Errorf("go env: %w", err)
	}
	vals := strings.Split(strings.TrimRight(string(out), "\n"), "\n")
	if len(vals) != len(keys) {
		return nil, fmt.Errorf("go env: %d values for %d keys", len(vals), len(keys))
	}
	return vals, nil
}

type extraFlag [][2]string

func (e *extraFlag) String() string { return fmt.Sprint(*e) }
func (e *extraFlag) Set(v string) error {
	title, file, ok := strings.Cut(v, "=")
	if !ok || title == "" || file == "" {
		return fmt.Errorf("want title=file, got %q", v)
	}
	*e = append(*e, [2]string{title, file})
	return nil
}

func main() {
	out := flag.String("o", "THIRD_PARTY_NOTICES.txt", "the file to write")
	var extras extraFlag
	flag.Var(&extras, "extra", "title=file: one more section (repeat)")
	goos := flag.String("goos", "", "the target system (default: go env GOOS)")
	goarch := flag.String("goarch", "", "the target architecture (default: go env GOARCH)")
	label := flag.String("label", "", "the target as the header names it (default: GOOS/GOARCH), such as darwin/arm64+amd64")
	flag.Parse()
	// the target goes to the go commands this runs, not to this command's own build
	var target []string
	if *goos != "" {
		target = append(target, "GOOS="+*goos)
	}
	if *goarch != "" {
		target = append(target, "GOARCH="+*goarch)
	}
	// -mod=mod: the module cache holds each module whole, license included; vendor/ keeps only the packages used
	mods, err := modules(func() ([]byte, error) {
		cmd := exec.Command("go", "list", "-mod=mod", "-deps", "-json=Module", ".")
		cmd.Env = append(os.Environ(), target...)
		cmd.Stderr = os.Stderr
		return cmd.Output()
	})
	if err == nil {
		var buf bytes.Buffer
		var env []string
		if env, err = goEnv(target, "GOOS", "GOARCH", "GOROOT", "GOVERSION"); err == nil {
			name := env[0] + "/" + env[1]
			if *label != "" {
				name = *label
			}
			err = write(&buf, name, env[2], env[3], mods, extras)
		}
		if err == nil {
			err = os.WriteFile(*out, buf.Bytes(), 0o644)
		}
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "notices:", err)
		os.Exit(1)
	}
}
