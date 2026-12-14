// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

// Package recording keeps a support recording on disk as it is made: one JSON Lines file, each record flushed when it
// is written, so a crash, an unplugged radio or a recording of hours keeps everything captured so far and memory stays
// flat. Every value passes the privacy allowlist (privacy.go) before it is written. Export packs the file with a
// readable summary into a ZIP the user saves and attaches to a report.
package recording

import (
	"bufio"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"
)

// Schema names the record format; bump it when a record changes meaning.
const Schema = "crucible-debug-recording/1"

// Limits: the file stops taking samples at MaxBytes (about 100 hours at 2 s), markers stop at MaxMarkers.
var (
	MaxBytes   int64 = 512 << 20
	MaxMarkers       = 2000
)

const (
	labelMax = 120
	syncEach = 30 * time.Second
	// samples further apart than gapFactor intervals count as a gap
	gapFactor = 3
)

var (
	ErrNotRecording = errors.New("not recording")
	ErrRecording    = errors.New("a recording is running")
	ErrNothing      = errors.New("nothing recorded yet")
	ErrMarkers      = errors.New("too many markers")
)

// Facts is what the radio says of itself once, at the start (or again after it restarted).
type Facts struct {
	Version     map[string]string `json:"version"`
	Support     map[string]string `json:"support"`
	ImageSHA256 string            `json:"image_sha256"`
	Errors      map[string]string `json:"errors"` // source -> why it is missing ("unknown command", "no answer")
}

// Sample is one round of GET_VIEW reads, as the frontend parsed them.
type Sample struct {
	Seq        int                          `json:"seq"`
	Sections   map[string]map[string]string `json:"sections"`
	RadioMs    map[string]uint32            `json:"radio_ms"` // each reply's firmware clock
	Errors     map[string]string            `json:"errors"`
	DurationMs int                          `json:"duration_ms"`
}

// Marker is an operator's note at a moment.
type Marker struct {
	HostUTC   string `json:"host_utc"`
	ElapsedMs int64  `json:"elapsed_ms"`
	UptimeMs  *int64 `json:"uptime_ms,omitempty"`
	Label     string `json:"label"`
}

// Change is a status record: connection, restart, gap, limit.
type Change struct {
	HostUTC   string `json:"host_utc"`
	ElapsedMs int64  `json:"elapsed_ms"`
	State     string `json:"state"`
	Detail    string `json:"detail,omitempty"`
}

// Live is the recording's state for the window.
type Live struct {
	Recording   bool              `json:"recording"`
	HaveData    bool              `json:"have_data"`
	ElapsedMs   int64             `json:"elapsed_ms"`
	Samples     int               `json:"samples"`
	SampleErrs  int               `json:"sample_errors"`
	Markers     int               `json:"markers"`
	Restarts    int               `json:"restarts"`
	Gaps        int               `json:"gaps"`
	Bytes       int64             `json:"bytes"`
	Board       string            `json:"board"`
	Firmware    string            `json:"firmware"`
	Last        map[string]string `json:"last"` // the latest key fields
	LastSampled string            `json:"last_sampled"`
	Full        bool              `json:"full"`
}

// Recorder is one recording at a time, kept in Dir.
type Recorder struct {
	Dir        string
	AppVersion string
	Now        func() time.Time

	mu         sync.Mutex
	f          *os.File
	w          *bufio.Writer
	path       string
	recording  bool
	start, end time.Time
	intervalMs int
	bytes      int64
	lastSync   time.Time
	full       bool

	facts      *Facts
	samples    int
	sampleErrs int
	markers    []Marker
	changes    []Change // bounded like markers
	restarts   int
	gaps       int
	dropped    int
	lastUptime int64
	haveUptime bool
	lastSample time.Time
	seen       map[string]bool // key fields seen
	missing    map[string]string
	last       map[string]string

	// the window's capture log (livelog.go): memory only
	log      []LogEntry
	logID    int64
	logFirst int64
	capture  int
}

func (r *Recorder) now() time.Time {
	if r.Now != nil {
		return r.Now()
	}
	return time.Now()
}

func utc(t time.Time) string { return t.UTC().Format("2006-01-02T15:04:05.000Z") }

// Path is the working file, while there is one.
func (r *Recorder) Path() string {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.path
}

// Start begins a recording in a new file, removing the last one (its export, if any, is the user's copy).
func (r *Recorder) Start(intervalMs int, plan any) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.recording {
		return ErrRecording
	}
	r.discardLocked()
	if err := os.MkdirAll(r.Dir, 0o700); err != nil {
		return err
	}
	now := r.now()
	path := filepath.Join(r.Dir, "recording-"+now.UTC().Format("20060102-150405")+".jsonl")
	f, err := os.OpenFile(path, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o600)
	if err != nil {
		return err
	}
	r.f, r.w, r.path, r.recording, r.full = f, bufio.NewWriter(f), path, true, false
	r.start, r.end, r.intervalMs, r.bytes, r.lastSync = now, time.Time{}, intervalMs, 0, now
	r.facts, r.samples, r.sampleErrs, r.markers, r.changes = nil, 0, 0, nil, nil
	r.restarts, r.gaps, r.dropped, r.lastUptime, r.haveUptime, r.lastSample = 0, 0, 0, 0, false, time.Time{}
	r.seen, r.missing, r.last = map[string]bool{}, map[string]string{}, map[string]string{}
	r.resetLogLocked()
	r.logLocked(utc(now), 0, "start", fmt.Sprintf("Recording started: a sample every %g s", float64(intervalMs)/1000))
	return r.writeLocked(map[string]any{"type": "header", "schema": Schema, "app": "crucible-debug-recorder",
		"app_version": r.AppVersion, "host_utc": utc(now), "interval_ms": intervalMs, "plan": plan,
		"note": "Diagnostic values only, filtered by an allowlist; see manifest.json"})
}

func (r *Recorder) elapsed(t time.Time) int64 { return t.Sub(r.start).Milliseconds() }

// writeLocked appends one record and flushes it, so the file always ends with a whole line.
func (r *Recorder) writeLocked(rec map[string]any) error {
	b, err := json.Marshal(rec)
	if err != nil {
		return err
	}
	b = append(b, '\n')
	if _, err := r.w.Write(b); err != nil {
		return err
	}
	if err := r.w.Flush(); err != nil {
		return err
	}
	r.bytes += int64(len(b))
	if now := r.now(); now.Sub(r.lastSync) >= syncEach {
		r.lastSync = now
		r.f.Sync()
	}
	return nil
}

func (r *Recorder) changeLocked(state, detail string) error {
	now := r.now()
	c := Change{HostUTC: utc(now), ElapsedMs: r.elapsed(now), State: state, Detail: scrub(detail)}
	if len(r.changes) < MaxMarkers {
		r.changes = append(r.changes, c)
	}
	r.logLocked(c.HostUTC, c.ElapsedMs, "status", statusText(c.State, c.Detail))
	return r.writeLocked(map[string]any{"type": "status", "host_utc": c.HostUTC, "elapsed_ms": c.ElapsedMs,
		"state": c.State, "detail": c.Detail})
}

// Facts records what the radio says of itself.
func (r *Recorder) Facts(f Facts) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if !r.recording {
		return ErrNotRecording
	}
	ver, d1 := Filter("version", f.Version)
	sup, d2 := Filter("support", f.Support)
	r.dropped += d1 + d2
	sha := ""
	if len(f.ImageSHA256) == 64 && strings.Trim(strings.ToLower(f.ImageSHA256), "0123456789abcdef") == "" {
		sha = strings.ToLower(f.ImageSHA256)
	}
	errs := map[string]string{}
	for _, k := range []string{"version", "support", "image_sha256"} {
		if e, ok := f.Errors[k]; ok {
			errs[k] = scrub(e)
		}
	}
	r.facts = &Facts{Version: ver, Support: sup, ImageSHA256: sha, Errors: errs}
	now := r.now()
	r.logLocked(utc(now), r.elapsed(now), "facts", factsText(ver, errs))
	return r.writeLocked(map[string]any{"type": "facts", "host_utc": utc(now), "elapsed_ms": r.elapsed(now),
		"version": ver, "support": sup, "image_sha256": sha, "missing": errs, "omitted_keys": d1 + d2})
}

// Sample records one round of reads. It notices a radio restart (uptime went back) and a gap (samples too far
// apart), and stops taking samples at MaxBytes.
func (r *Recorder) Sample(s Sample) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if !r.recording {
		return ErrNotRecording
	}
	if r.full {
		return nil
	}
	if r.bytes >= MaxBytes {
		r.full = true
		return r.changeLocked("size_limit", fmt.Sprintf("the recording reached %d MB; later samples are not kept", MaxBytes>>20))
	}
	now := r.now()
	sections := map[string]map[string]string{}
	omitted := 0
	for name, kv := range s.Sections {
		if _, known := allow[name]; !known || name == "version" || name == "support" {
			omitted += len(kv)
			continue
		}
		kept, d := Filter(name, kv)
		omitted += d
		sections[name] = kept
		for k, v := range kept {
			key := name + "." + k
			for _, want := range KeyFields {
				if want == key {
					r.seen[key] = true
					r.last[key] = v
				}
			}
		}
	}
	errs := map[string]string{}
	for name, e := range s.Errors {
		if _, known := allow[name]; known {
			errs[name] = scrub(e)
			r.missing[name] = errs[name]
		}
	}
	radioMs := map[string]uint32{}
	for name, ms := range s.RadioMs {
		if _, known := allow[name]; known {
			radioMs[name] = ms
		}
	}
	r.dropped += omitted
	if !r.lastSample.IsZero() && r.intervalMs > 0 &&
		now.Sub(r.lastSample) > time.Duration(gapFactor*r.intervalMs)*time.Millisecond {
		r.gaps++
		if err := r.changeLocked("gap", fmt.Sprintf("%.1f s since the previous sample", now.Sub(r.lastSample).Seconds())); err != nil {
			return err
		}
	}
	if len(sections) > 0 {
		r.lastSample = now
	}
	if up, ok := uptime(sections); ok {
		if r.haveUptime && up < r.lastUptime {
			r.restarts++
			if err := r.changeLocked("radio_restarted", fmt.Sprintf("uptime went from %d ms to %d ms", r.lastUptime, up)); err != nil {
				return err
			}
		}
		r.lastUptime, r.haveUptime = up, true
	}
	r.samples++
	if len(errs) > 0 {
		r.sampleErrs++
	}
	r.logLocked(utc(now), r.elapsed(now), "sample", sampleText(s.Seq, s.DurationMs, sections, errs))
	return r.writeLocked(map[string]any{"type": "sample", "seq": s.Seq, "host_utc": utc(now), "elapsed_ms": r.elapsed(now),
		"duration_ms": s.DurationMs, "radio_ms": radioMs, "sections": sections, "errors": errs, "omitted_keys": omitted})
}

func uptime(sections map[string]map[string]string) (int64, bool) {
	if v, ok := sections["link"]["uptime_ms"]; ok {
		if n, err := strconv.ParseInt(v, 10, 64); err == nil {
			return n, true
		}
	}
	return 0, false
}

// Mark records an operator's marker with the latest radio uptime known.
func (r *Recorder) Mark(label string) (Marker, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if !r.recording {
		return Marker{}, ErrNotRecording
	}
	if len(r.markers) >= MaxMarkers {
		return Marker{}, ErrMarkers
	}
	label = strings.TrimSpace(scrub(label))
	if len([]rune(label)) > labelMax {
		label = string([]rune(label)[:labelMax])
	}
	if label == "" {
		label = "marker"
	}
	now := r.now()
	m := Marker{HostUTC: utc(now), ElapsedMs: r.elapsed(now), Label: label}
	if r.haveUptime {
		up := r.lastUptime
		m.UptimeMs = &up
	}
	r.markers = append(r.markers, m)
	r.logLocked(m.HostUTC, m.ElapsedMs, "marker", "Marker: "+m.Label)
	rec := map[string]any{"type": "marker", "host_utc": m.HostUTC, "elapsed_ms": m.ElapsedMs, "label": m.Label}
	if m.UptimeMs != nil {
		rec["last_uptime_ms"] = *m.UptimeMs
	}
	return m, r.writeLocked(rec)
}

// Status records a change the frontend saw: connected, disconnected, no_answer, answering again, stopped.
func (r *Recorder) Status(state, detail string) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if !r.recording {
		return ErrNotRecording
	}
	switch state {
	case "connected", "disconnected", "no_answer", "answering", "port_error", "paused", "resumed":
	default:
		state = "other"
	}
	return r.changeLocked(state, detail)
}

// Stop ends the recording; the file stays for Export.
func (r *Recorder) Stop() error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if !r.recording {
		return nil
	}
	now := r.now()
	r.end = now
	err := r.writeLocked(map[string]any{"type": "end", "host_utc": utc(now), "elapsed_ms": r.elapsed(now),
		"samples": r.samples, "markers": len(r.markers), "restarts": r.restarts, "gaps": r.gaps, "omitted_keys": r.dropped})
	r.recording = false
	r.logLocked(utc(now), r.elapsed(now), "stop", fmt.Sprintf("Recording stopped: %d samples, %d markers", r.samples, len(r.markers)))
	r.f.Sync()
	if cerr := r.f.Close(); err == nil {
		err = cerr
	}
	r.f, r.w = nil, nil
	return err
}

// Discard removes the working file.
func (r *Recorder) Discard() error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.recording {
		return ErrRecording
	}
	r.discardLocked()
	r.resetLogLocked()
	return nil
}

func (r *Recorder) discardLocked() {
	if r.path != "" {
		os.Remove(r.path)
	}
	r.path = ""
	r.samples, r.markers, r.facts = 0, nil, nil
}

// Live returns the state for the window.
func (r *Recorder) Live() Live {
	r.mu.Lock()
	defer r.mu.Unlock()
	l := Live{Recording: r.recording, HaveData: r.path != "", Samples: r.samples, SampleErrs: r.sampleErrs,
		Markers: len(r.markers), Restarts: r.restarts, Gaps: r.gaps, Bytes: r.bytes, Last: map[string]string{}, Full: r.full}
	if r.path != "" {
		end := r.now()
		if !r.recording {
			end = r.end
		}
		l.ElapsedMs = end.Sub(r.start).Milliseconds()
	}
	if r.facts != nil {
		l.Board = r.facts.Version["board"]
		l.Firmware = firmware(r.facts.Version)
	}
	for k, v := range r.last {
		l.Last[k] = v
	}
	if !r.lastSample.IsZero() {
		l.LastSampled = utc(r.lastSample)
	}
	return l
}

func firmware(v map[string]string) string {
	parts := []string{}
	if v["release"] != "" {
		parts = append(parts, v["release"])
	}
	if v["git"] != "" {
		parts = append(parts, "git "+v["git"])
	}
	if v["source"] != "" {
		parts = append(parts, "source "+v["source"])
	}
	return strings.Join(parts, ", ")
}
