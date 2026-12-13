// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package recording

import (
	"archive/zip"
	"bufio"
	"encoding/json"
	"errors"
	"io"
	"os"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"testing"
	"time"
)

type fakeClock struct{ t time.Time }

func (c *fakeClock) now() time.Time       { return c.t }
func (c *fakeClock) step(d time.Duration) { c.t = c.t.Add(d) }
func newRec(t *testing.T) (*Recorder, *fakeClock) {
	c := &fakeClock{time.Date(2026, 12, 13, 14, 0, 0, 0, time.UTC)}
	return &Recorder{Dir: t.TempDir(), AppVersion: "test", Now: c.now}, c
}

// private values a radio may send in the sections the recorder reads, or in sections it never asks for
var private = map[string]map[string]string{
	"core":    {"zone_name": "Home zone", "channel_name": "W8XYZ rptr", "rx_hz": "442100000", "tx_hz": "447100000"},
	"dmr":     {"dmr.own_id": "3112345"},
	"link":    {"ui.toast": "Call from KF8S", "ui.banner": "KF8S", "ui.row": "Contact Bob"},
	"crash":   {"crash.stack": "deadbeefcafebabe", "crash.r4": "0x13371337"},
	"aprs":    {"aprs.lat": "42.1234567", "aprs.lon": "-83.7654321"},
	"channel": {"ch.name": "Secret ch", "ch.dmr_id": "3112345"},
}

var privateStrings = []string{"Home zone", "W8XYZ", "442100000", "447100000", "3112345", "KF8S", "Contact Bob",
	"deadbeefcafebabe", "13371337", "42.1234567", "-83.7654321", "Secret ch", "0123456789abcdef01234567",
	"/dev/cu.usbmodem", "COM7"}

func sample(seq int, uptime int64, backlight string) Sample {
	s := Sample{Seq: seq, Sections: map[string]map[string]string{
		"core":     {"state": "rx", "sql_close": "1", "rssi_dbm": "-112"},
		"dmr":      {"dmr.state": "idle"},
		"link":     {"uptime_ms": strconv.FormatInt(uptime, 10), "input.idle_ms": "1200", "ui.backlight": backlight, "ui.backlight_level": "8", "ui.screen": "home"},
		"features": {"scan": "zone", "scan_phase": "listen", "scan_probes": "33"},
		"scan":     {"scan.prio": "- scan.peeks=0", "scan.quiet": "2"},
	}, RadioMs: map[string]uint32{"link": uint32(uptime)}}
	for sec, kv := range private {
		if s.Sections[sec] == nil {
			s.Sections[sec] = map[string]string{}
		}
		for k, v := range kv {
			s.Sections[sec][k] = v
		}
	}
	return s
}

func lines(t *testing.T, path string) []map[string]any {
	t.Helper()
	f, err := os.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	var out []map[string]any
	sc := bufio.NewScanner(f)
	sc.Buffer(make([]byte, 1<<20), 1<<20)
	for sc.Scan() {
		var m map[string]any
		if err := json.Unmarshal(sc.Bytes(), &m); err != nil {
			t.Fatalf("line %d is not whole JSON: %v", len(out)+1, err)
		}
		out = append(out, m)
	}
	return out
}

func TestFilterAllowlist(t *testing.T) {
	kept, dropped := Filter("link", map[string]string{"section": "link", "uptime_ms": "5", "ui.toast": "x",
		"ui.backlight": "1\x07", "unknown.key": "1"})
	if len(kept) != 2 || kept["ui.backlight"] != "1?" || dropped != 2 {
		t.Fatalf("kept %v dropped %d", kept, dropped)
	}
	if k, _ := Filter("scan", map[string]string{"scan.prio": "- scan.peeks=0", "scan.t_dmr": "1/2/3/4/5"}); k["scan.prio"] != "-" || k["scan.peeks"] != "0" || k["scan.t_dmr"] == "" {
		t.Fatalf("inline split: %v", k)
	}
	if k, _ := Filter("aprs", map[string]string{"aprs.lat": "1"}); len(k) != 0 {
		t.Fatal("a section off the allowlist keeps nothing")
	}
	if k, _ := Filter("support", map[string]string{"hw.uid": "0123", "hw.mcu": "STM32F4", "hw.rf.2": "AT1846S"}); len(k) != 2 {
		t.Fatalf("support: %v", k)
	}
}

func TestLongRecordingStaysOnDisk(t *testing.T) {
	r, c := newRec(t)
	if err := r.Start(2000, nil); err != nil {
		t.Fatal(err)
	}
	r.Facts(Facts{Version: map[string]string{"board": "SIM-RADIO", "git": "5277f73a", "release": "v0.14.0"}})
	var before runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)
	// 2 hours at 2 s, three times the 40 minutes the field reports run
	n := 3600
	for i := 0; i < n; i++ {
		c.step(2 * time.Second)
		if err := r.Sample(sample(i, int64(i)*2000+5000, "1")); err != nil {
			t.Fatal(err)
		}
		if i%600 == 0 {
			if _, err := r.Mark("checkpoint " + strconv.Itoa(i)); err != nil {
				t.Fatal(err)
			}
		}
	}
	var after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&after)
	if grew := int64(after.HeapAlloc) - int64(before.HeapAlloc); grew > 4<<20 {
		t.Errorf("heap grew %d bytes over %d samples: samples are being kept in memory", grew, n)
	}
	l := r.Live()
	if l.Samples != n || l.Markers != 6 || l.Restarts != 0 || l.Gaps != 0 || l.ElapsedMs != int64(n)*2000 {
		t.Fatalf("live %+v", l)
	}
	if err := r.Stop(); err != nil {
		t.Fatal(err)
	}
	recs := lines(t, r.Path())
	if got := len(recs); got != n+6+3 { // header, facts, samples, markers, end
		t.Fatalf("%d records", got)
	}
	if recs[0]["schema"] != Schema || recs[len(recs)-1]["type"] != "end" {
		t.Fatalf("first %v last %v", recs[0], recs[len(recs)-1])
	}
}

func TestPrefixSurvivesWithoutStop(t *testing.T) {
	r, c := newRec(t)
	r.Start(1000, nil)
	for i := 0; i < 50; i++ {
		c.step(time.Second)
		r.Sample(sample(i, int64(i)*1000, "1"))
	}
	r.Status("disconnected", "the port closed (the radio was unplugged or turned off)")
	// the app is killed here: no Stop, no Close. Every record so far is on disk and whole
	recs := lines(t, r.Path())
	if len(recs) != 52 || recs[51]["state"] != "disconnected" {
		t.Fatalf("%d records, last %v", len(recs), recs[len(recs)-1])
	}
}

func TestRestartAndGap(t *testing.T) {
	r, c := newRec(t)
	r.Start(2000, nil)
	c.step(2 * time.Second)
	r.Sample(sample(0, 600000, "1"))
	c.step(2 * time.Second)
	r.Sample(sample(1, 602000, "1"))
	c.step(30 * time.Second) // the radio went away, came back after a restart
	r.Sample(sample(2, 1500, "1"))
	m, _ := r.Mark("screen went blank")
	if m.UptimeMs == nil || *m.UptimeMs != 1500 {
		t.Fatalf("marker %+v", m)
	}
	r.Stop()
	l := r.Live()
	if l.Restarts != 1 || l.Gaps != 1 {
		t.Fatalf("live %+v", l)
	}
	p, err := r.Preview()
	if err != nil {
		t.Fatal(err)
	}
	for _, want := range []string{"radio_restarted", "gap", "screen went blank", "uptime 1500 ms", "Restarts:    1"} {
		if !strings.Contains(p.Summary, want) {
			t.Errorf("summary lacks %q:\n%s", want, p.Summary)
		}
	}
}

func TestMissingFieldsAreNamed(t *testing.T) {
	r, c := newRec(t)
	r.Start(2000, nil)
	r.Facts(Facts{Version: map[string]string{"board": "SIM-RADIO", "git": "1a2b3c4d"}, Errors: map[string]string{"support": "unknown command (older firmware)"}})
	c.step(2 * time.Second)
	r.Sample(Sample{Sections: map[string]map[string]string{"link": {"uptime_ms": "10"}},
		Errors: map[string]string{"scan": "status 2 (bad argument)", "nonsense": "x"}})
	r.Stop()
	p, _ := r.Preview()
	for _, want := range []string{"support (unknown command (older firmware))", "scan: status 2", "link.ui.backlight_level", "features.scan_phase"} {
		if !strings.Contains(p.Summary, want) {
			t.Errorf("summary lacks %q:\n%s", want, p.Summary)
		}
	}
	if strings.Contains(p.Summary, "nonsense") {
		t.Error("an unknown section name reached the summary")
	}
}

func TestExportPrivacy(t *testing.T) {
	r, c := newRec(t)
	r.Start(2000, map[string]any{"sections": []string{"core", "link"}})
	r.Facts(Facts{
		Version:     map[string]string{"board": "SIM-RADIO", "git": "5277f73a", "uid": "0123456789abcdef01234567", "port": "/dev/cu.usbmodem1101"},
		Support:     map[string]string{"source": "official", "hw.mcu": "STM32F4", "hw.uid": "0123456789abcdef01234567"},
		ImageSHA256: strings.Repeat("AB", 32),
	})
	for i := 0; i < 5; i++ {
		c.step(2 * time.Second)
		s := sample(i, int64(i)*2000, "1")
		s.Errors = map[string]string{"watchdog": "write /dev/cu.usbmodem1101: COM7 gone"}
		r.Sample(s)
	}
	r.Mark("pressed Enter")
	r.Status("port_error", "open /dev/cu.usbmodem1101: busy")
	if err := r.Export(filepath.Join(t.TempDir(), "x.zip")); !errors.Is(err, ErrRecording) {
		t.Fatalf("export while recording: %v", err)
	}
	r.Stop()
	dest := filepath.Join(t.TempDir(), "out.zip")
	if err := r.Export(dest); err != nil {
		t.Fatal(err)
	}
	z, err := zip.OpenReader(dest)
	if err != nil {
		t.Fatal(err)
	}
	defer z.Close()
	names := []string{}
	all := ""
	for _, f := range z.File {
		names = append(names, f.Name)
		rc, _ := f.Open()
		b, _ := io.ReadAll(rc)
		rc.Close()
		all += string(b)
	}
	if strings.Join(names, ",") != "summary.txt,recording.jsonl,manifest.json" {
		t.Fatalf("files %v", names)
	}
	for _, s := range privateStrings {
		if strings.Contains(all, s) {
			t.Errorf("the export holds %q", s)
		}
	}
	for _, want := range []string{"SIM-RADIO", "5277f73a", "pressed Enter", `"ui.backlight":"1"`, `"scan.peeks":"0"`, strings.Repeat("ab", 32)} {
		if !strings.Contains(all, want) {
			t.Errorf("the export lacks %q", want)
		}
	}
}

func TestSizeLimitAndMarkers(t *testing.T) {
	r, c := newRec(t)
	old, oldM := MaxBytes, MaxMarkers
	MaxBytes, MaxMarkers = 4096, 3
	defer func() { MaxBytes, MaxMarkers = old, oldM }()
	r.Start(1000, nil)
	for i := 0; i < 100; i++ {
		c.step(time.Second)
		r.Sample(sample(i, int64(i)*1000, "1"))
	}
	l := r.Live()
	if !l.Full || l.Samples >= 100 {
		t.Fatalf("live %+v", l)
	}
	for i := 0; i < 3; i++ {
		if _, err := r.Mark("m"); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := r.Mark("m"); !errors.Is(err, ErrMarkers) {
		t.Fatalf("fourth marker: %v", err)
	}
	long, _ := r.Mark(strings.Repeat("x", 500))
	_ = long
	r.Stop()
	if p, _ := r.Preview(); !strings.Contains(p.Summary, "Size limit:  reached") {
		t.Error("the summary does not say the limit was reached")
	}
}

func TestMarkerLabelCleaned(t *testing.T) {
	r, _ := newRec(t)
	if _, err := r.Mark("x"); !errors.Is(err, ErrNotRecording) {
		t.Fatal(err)
	}
	r.Start(1000, nil)
	m, _ := r.Mark("line\nbreak " + strings.Repeat("y", 300))
	if strings.ContainsAny(m.Label, "\n") || len([]rune(m.Label)) != labelMax {
		t.Fatalf("label %q", m.Label)
	}
	if m.UptimeMs != nil {
		t.Fatal("no uptime known yet")
	}
}

func TestNewRecordingDiscardsLast(t *testing.T) {
	r, c := newRec(t)
	r.Start(1000, nil)
	first := r.Path()
	r.Stop()
	c.step(time.Minute)
	r.Start(1000, nil)
	if _, err := os.Stat(first); !os.IsNotExist(err) || r.Path() == first {
		t.Fatalf("first file %s still there (%v)", first, err)
	}
	if err := r.Discard(); !errors.Is(err, ErrRecording) {
		t.Fatal(err)
	}
	r.Stop()
	p := r.Path()
	r.Discard()
	if _, err := os.Stat(p); !os.IsNotExist(err) {
		t.Fatal("discard left the file")
	}
	if _, err := r.Preview(); !errors.Is(err, ErrNothing) {
		t.Fatal(err)
	}
}

// Every key field names an allowed key of its section: one that can't be recorded would always read as missing
func TestKeyFieldsAreAllowed(t *testing.T) {
	for _, f := range KeyFields {
		sec, key, ok := strings.Cut(f, ".")
		if !ok || !Allowed(sec, key) {
			t.Errorf("key field %s is not on the allowlist", f)
		}
	}
}
