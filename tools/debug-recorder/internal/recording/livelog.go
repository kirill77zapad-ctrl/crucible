// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package recording

import (
	"fmt"
	"sort"
	"strconv"
	"strings"
)

// The window's capture log: one line of text per record the recording keeps (start, facts, sample, marker, status,
// end), built from the values after the privacy allowlist, so it shows nothing the file would not hold. It lives in
// memory only, bounded to LogMax lines, and is not part of the file or the export. Each line has an id that only
// grows while the app runs, so the window asks for the lines after the last one it has and never gets one twice.

// LogMax is how many lines the log keeps; older ones go first.
var LogMax = 500

// LogEntry is one line of the capture log.
type LogEntry struct {
	ID        int64  `json:"id"`
	HostUTC   string `json:"host_utc"`
	ElapsedMs int64  `json:"elapsed_ms"`
	Kind      string `json:"kind"` // start, facts, sample, marker, status, stop
	Text      string `json:"text"`
}

// LogPage is the lines after a cursor. Capture numbers the recording they belong to: it grows with each Start.
// Skipped counts lines after the cursor that the log no longer held.
type LogPage struct {
	Capture int        `json:"capture"`
	Entries []LogEntry `json:"entries"`
	Skipped int64      `json:"skipped"`
}

func (r *Recorder) logLocked(hostUTC string, elapsedMs int64, kind, text string) {
	r.logID++
	r.log = append(r.log, LogEntry{ID: r.logID, HostUTC: hostUTC, ElapsedMs: elapsedMs, Kind: kind, Text: text})
	if n := len(r.log) - LogMax; n > 0 {
		r.log = append(r.log[:0:0], r.log[n:]...)
	}
}

func (r *Recorder) resetLogLocked() {
	r.capture++
	r.log = nil
	r.logFirst = r.logID + 1
}

// LogSince returns the lines with an id above after, oldest first.
func (r *Recorder) LogSince(after int64) LogPage {
	r.mu.Lock()
	defer r.mu.Unlock()
	p := LogPage{Capture: r.capture, Entries: []LogEntry{}}
	i := sort.Search(len(r.log), func(i int) bool { return r.log[i].ID > after })
	if i < len(r.log) {
		// lines of this capture between the cursor and the oldest line kept were dropped
		from := max(after+1, r.logFirst)
		p.Skipped = max(0, r.log[i].ID-from)
	}
	p.Entries = append(p.Entries, r.log[i:]...)
	return p
}

func clockText(ms int64) string {
	s := ms / 1000
	return fmt.Sprintf("%02d:%02d:%02d", s/3600, s/60%60, s%60)
}

// sampleText is one sample's line, from the values the file keeps.
func sampleText(seq int, durationMs int, sections map[string]map[string]string, errs map[string]string) string {
	parts := []string{fmt.Sprintf("#%d: %d of %d sections in %d ms", seq, len(sections), len(sections)+len(errs), durationMs)}
	get := func(sec, key string) (string, bool) { v, ok := sections[sec][key]; return v, ok && v != "" }
	if v, ok := get("link", "uptime_ms"); ok {
		if n, err := strconv.ParseInt(v, 10, 64); err == nil {
			parts = append(parts, "uptime "+clockText(n))
		}
	}
	if v, ok := get("link", "ui.screen"); ok {
		parts = append(parts, "screen "+v)
	}
	if v, ok := get("link", "ui.backlight"); ok {
		b := "backlight on"
		if v == "0" {
			b = "backlight off"
		}
		if l, ok := get("link", "ui.backlight_level"); ok {
			b += " (level " + l + ")"
		}
		parts = append(parts, b)
	}
	if v, ok := get("link", "input.idle_ms"); ok {
		if n, err := strconv.ParseInt(v, 10, 64); err == nil {
			parts = append(parts, fmt.Sprintf("last key %.1f s ago", float64(n)/1000))
		}
	}
	if v, ok := get("features", "scan"); ok {
		s := "scan " + v
		if p, ok := get("features", "scan_phase"); ok {
			s += " (" + p + ")"
		}
		parts = append(parts, s)
	}
	if v, ok := get("core", "state"); ok {
		parts = append(parts, "state "+v)
	}
	if v, ok := get("core", "rssi_dbm"); ok {
		parts = append(parts, v+" dBm")
	}
	if len(errs) > 0 {
		names := make([]string, 0, len(errs))
		for n := range errs {
			names = append(names, n)
		}
		sort.Strings(names)
		for i, n := range names {
			names[i] = n + " (" + errs[n] + ")"
		}
		parts = append(parts, "not read: "+strings.Join(names, ", "))
	}
	return strings.Join(parts, " · ")
}

// statusText is a status record's line.
func statusText(state, detail string) string {
	text, ok := map[string]string{
		"connected":       "Connected",
		"disconnected":    "Disconnected",
		"no_answer":       "The radio stopped answering",
		"answering":       "The radio answers again",
		"port_error":      "The port did not open",
		"paused":          "Paused",
		"resumed":         "Resumed",
		"gap":             "Gap in the samples",
		"radio_restarted": "The radio restarted",
		"size_limit":      "Size limit reached",
	}[state]
	if !ok {
		text = "Status: " + state
	}
	if detail != "" {
		text += ": " + detail
	}
	return text
}

// factsText is the radio identity line.
func factsText(ver map[string]string, errs map[string]string) string {
	board := ver["board"]
	if board == "" {
		board = "unknown radio"
	}
	text := "Radio: " + board
	if fw := firmware(ver); fw != "" {
		text += " · " + fw
	}
	if len(errs) > 0 {
		names := make([]string, 0, len(errs))
		for n, e := range errs {
			names = append(names, n+" ("+e+")")
		}
		sort.Strings(names)
		text += " · not read: " + strings.Join(names, ", ")
	}
	return text
}
