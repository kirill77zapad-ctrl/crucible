// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package recording

import (
	"archive/zip"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"time"
)

// Preview is what the window shows before the user saves: the summary, the files and the allowlist.
type Preview struct {
	Summary       string              `json:"summary"`
	Files         []string            `json:"files"`
	Allowed       map[string][]string `json:"allowed"`
	NeverIncluded []string            `json:"never_included"`
	Bytes         int64               `json:"bytes"`
	SuggestedName string              `json:"suggested_name"`
}

var exportFiles = []string{"summary.txt", "recording.jsonl", "manifest.json"}

func clock(ms int64) string {
	d := time.Duration(ms) * time.Millisecond
	return fmt.Sprintf("%02d:%02d:%02d", int(d.Hours()), int(d.Minutes())%60, int(d.Seconds())%60)
}

func (r *Recorder) summaryLocked() string {
	var b strings.Builder
	end := r.end
	if r.recording {
		end = r.now()
	}
	fmt.Fprintf(&b, "Crucible Debug Link recording\n")
	fmt.Fprintf(&b, "Made with Crucible Debug Recorder %s. It holds diagnostic values only (see \"Not included\").\n\n", r.AppVersion)
	if r.facts != nil {
		v := r.facts.Version
		fmt.Fprintf(&b, "Radio:       %s\n", orNone(v["board"]))
		fmt.Fprintf(&b, "Firmware:    %s\n", orNone(firmware(v)))
		if r.facts.Support["hw.mcu"] != "" {
			fmt.Fprintf(&b, "MCU:         %s\n", r.facts.Support["hw.mcu"])
		}
		if r.facts.ImageSHA256 != "" {
			fmt.Fprintf(&b, "Image hash:  %s\n", r.facts.ImageSHA256)
		}
		for _, k := range sortedKeys(r.facts.Errors) {
			fmt.Fprintf(&b, "Not read:    %s (%s)\n", k, r.facts.Errors[k])
		}
	} else {
		fmt.Fprintf(&b, "Radio:       not identified (the radio never answered VERSION)\n")
	}
	fmt.Fprintf(&b, "Started:     %s (host clock, UTC)\n", utc(r.start))
	fmt.Fprintf(&b, "Ended:       %s, after %s\n", utc(end), clock(end.Sub(r.start).Milliseconds()))
	fmt.Fprintf(&b, "Interval:    a sample every %.1f s\n", float64(r.intervalMs)/1000)
	fmt.Fprintf(&b, "Samples:     %d (%d with a section missing)\n", r.samples, r.sampleErrs)
	fmt.Fprintf(&b, "Markers:     %d\n", len(r.markers))
	fmt.Fprintf(&b, "Restarts:    %d (radio uptime went back)\n", r.restarts)
	fmt.Fprintf(&b, "Gaps:        %d (more than %d intervals without a sample)\n", r.gaps, gapFactor)
	if r.full {
		fmt.Fprintf(&b, "Size limit:  reached; later samples were not kept\n")
	}
	fmt.Fprintf(&b, "Omitted:     %d values not on the allowlist were dropped\n", r.dropped)

	fmt.Fprintf(&b, "\nMarkers (elapsed, host UTC, last radio uptime):\n")
	if len(r.markers) == 0 {
		fmt.Fprintf(&b, "  none\n")
	}
	for _, m := range r.markers {
		up := "uptime unknown"
		if m.UptimeMs != nil {
			up = fmt.Sprintf("uptime %d ms", *m.UptimeMs)
		}
		fmt.Fprintf(&b, "  +%s  %s  %s  %s\n", clock(m.ElapsedMs), m.HostUTC, up, m.Label)
	}
	fmt.Fprintf(&b, "\nConnection and radio changes:\n")
	if len(r.changes) == 0 {
		fmt.Fprintf(&b, "  none\n")
	}
	for _, c := range r.changes {
		fmt.Fprintf(&b, "  +%s  %s  %s  %s\n", clock(c.ElapsedMs), c.HostUTC, c.State, c.Detail)
	}
	fmt.Fprintf(&b, "\nSections this firmware did not give (last reason):\n")
	if len(r.missing) == 0 {
		fmt.Fprintf(&b, "  none\n")
	}
	for _, k := range sortedKeys(r.missing) {
		fmt.Fprintf(&b, "  %s: %s\n", k, r.missing[k])
	}
	fmt.Fprintf(&b, "\nKey fields never reported by this firmware:\n")
	n := 0
	for _, k := range KeyFields {
		if !r.seen[k] {
			fmt.Fprintf(&b, "  %s\n", k)
			n++
		}
	}
	if n == 0 {
		fmt.Fprintf(&b, "  none\n")
	}
	fmt.Fprintf(&b, "\nFiles:\n  summary.txt      this summary\n  recording.jsonl  one JSON record per line (%s): header, facts, sample, marker, status, end\n  manifest.json    the format and the allowlist of keys\n", Schema)
	fmt.Fprintf(&b, "\nNot included:\n")
	for _, s := range NeverIncluded {
		fmt.Fprintf(&b, "  %s\n", s)
	}
	return b.String()
}

func orNone(s string) string {
	if s == "" {
		return "not reported"
	}
	return s
}

var unsafeName = regexp.MustCompile(`[^A-Za-z0-9_-]+`)

func (r *Recorder) suggestedLocked() string {
	board := "radio"
	if r.facts != nil && r.facts.Version["board"] != "" {
		board = unsafeName.ReplaceAllString(r.facts.Version["board"], "-")
	}
	return fmt.Sprintf("crucible-recording-%s-%s.zip", board, r.start.UTC().Format("20060102-1504"))
}

// Preview describes the export of the last recording.
func (r *Recorder) Preview() (Preview, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.path == "" {
		return Preview{}, ErrNothing
	}
	return Preview{Summary: r.summaryLocked(), Files: exportFiles, Allowed: AllowedKeys(), NeverIncluded: NeverIncluded,
		Bytes: r.bytes, SuggestedName: r.suggestedLocked()}, nil
}

// Export writes the ZIP to dest: first to a temporary file beside it, then renamed, so a failed export never leaves a
// half file under the user's name.
func (r *Recorder) Export(dest string) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.recording {
		return ErrRecording
	}
	if r.path == "" {
		return ErrNothing
	}
	tmp, err := os.CreateTemp(filepath.Dir(dest), ".crucible-recording-*.zip")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	if err := r.writeZipLocked(tmp); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmp.Name(), dest)
}

func (r *Recorder) writeZipLocked(w io.Writer) error {
	z := zip.NewWriter(w)
	modified := r.end
	add := func(name string) (io.Writer, error) {
		return z.CreateHeader(&zip.FileHeader{Name: name, Method: zip.Deflate, Modified: modified})
	}
	f, err := add("summary.txt")
	if err != nil {
		return err
	}
	if _, err := io.WriteString(f, r.summaryLocked()); err != nil {
		return err
	}
	f, err = add("recording.jsonl")
	if err != nil {
		return err
	}
	src, err := os.Open(r.path)
	if err != nil {
		return err
	}
	_, err = io.Copy(f, src)
	src.Close()
	if err != nil {
		return err
	}
	f, err = add("manifest.json")
	if err != nil {
		return err
	}
	man, _ := json.MarshalIndent(map[string]any{"schema": Schema, "app_version": r.AppVersion, "files": exportFiles,
		"allowed_keys": AllowedKeys(), "never_included": NeverIncluded,
		"records": map[string]string{
			"header": "the recorder, its version, the sample interval and the sections it reads",
			"facts":  "VERSION and SUPPORT INFO (allowed keys only) and the image hash, with what was missing",
			"sample": "one round of GET_VIEW sections: host_utc, elapsed_ms, each reply's radio clock (radio_ms), the allowed keys, and the errors",
			"marker": "an operator's marker, with the last radio uptime known",
			"status": "connection changes, radio restarts, gaps and limits",
			"end":    "the totals",
		}}, "", "  ")
	if _, err := f.Write(man); err != nil {
		return err
	}
	return z.Close()
}
