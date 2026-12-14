// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package recording

import (
	"archive/zip"
	"io"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func kinds(p LogPage) string {
	out := []string{}
	for _, e := range p.Entries {
		out = append(out, e.Kind)
	}
	return strings.Join(out, ",")
}

func TestLogFollowsTheRecording(t *testing.T) {
	r, c := newRec(t)
	if p := r.LogSince(0); len(p.Entries) != 0 || p.Capture != 0 {
		t.Fatalf("before a recording: %+v", p)
	}
	r.Start(2000, nil)
	r.Facts(Facts{Version: map[string]string{"board": "SIM-RADIO", "release": "v0.14.0"}, Errors: map[string]string{"support": "status 1 (unknown command)"}})
	c.step(2 * time.Second)
	r.Sample(sample(0, 5000, "1"))
	c.step(time.Second)
	r.Mark("screen went blank")
	r.Status("disconnected", "the port closed")
	r.Status("connected", "")
	c.step(time.Second)
	s := sample(1, 7000, "0")
	s.Errors = map[string]string{"scan": "status 2 (bad argument)"}
	r.Sample(s)
	p := r.LogSince(0)
	if got := kinds(p); got != "start,facts,sample,marker,status,status,sample" {
		t.Fatalf("kinds %s", got)
	}
	for i, e := range p.Entries {
		if i > 0 && e.ID <= p.Entries[i-1].ID {
			t.Fatalf("ids not rising: %+v", p.Entries)
		}
		if e.HostUTC == "" {
			t.Fatalf("no time: %+v", e)
		}
	}
	if p.Capture != 1 || p.Skipped != 0 {
		t.Fatalf("page %+v", p)
	}
	want := map[int]string{
		0: "Recording started: a sample every 2 s",
		1: "Radio: SIM-RADIO · v0.14.0 · not read: support (status 1 (unknown command))",
		3: "Marker: screen went blank",
		4: "Disconnected: the port closed",
		5: "Connected",
	}
	for i, w := range want {
		if p.Entries[i].Text != w {
			t.Errorf("line %d: %q, want %q", i, p.Entries[i].Text, w)
		}
	}
	if e := p.Entries[2]; e.ElapsedMs != 2000 || !strings.Contains(e.Text, "#0: 6 of 6 sections") ||
		!strings.Contains(e.Text, "uptime 00:00:05") || !strings.Contains(e.Text, "backlight on (level 8)") ||
		!strings.Contains(e.Text, "scan zone (listen)") || !strings.Contains(e.Text, "-112 dBm") {
		t.Errorf("sample line %q", e.Text)
	}
	if e := p.Entries[6]; !strings.Contains(e.Text, "backlight off") || !strings.Contains(e.Text, "not read: scan (status 2 (bad argument))") {
		t.Errorf("sample line %q", e.Text)
	}
	// a cursor at the last line: nothing again, however often the window asks
	last := p.Entries[len(p.Entries)-1].ID
	for i := 0; i < 3; i++ {
		if q := r.LogSince(last); len(q.Entries) != 0 {
			t.Fatalf("repeat: %+v", q)
		}
	}
	// stop keeps the history and adds its line
	r.Stop()
	q := r.LogSince(last)
	if kinds(q) != "stop" || q.Entries[0].Text != "Recording stopped: 2 samples, 1 markers" {
		t.Fatalf("after stop: %+v", q)
	}
	if n := len(r.LogSince(0).Entries); n != 8 {
		t.Fatalf("history after stop: %d lines", n)
	}
	// a new recording starts a new capture with only its own lines, whatever the cursor
	r.Start(1000, nil)
	for _, after := range []int64{0, last, q.Entries[0].ID} {
		n := r.LogSince(after)
		if n.Capture != 2 || kinds(n) != "start" || n.Skipped != 0 {
			t.Fatalf("new capture from %d: %+v", after, n)
		}
	}
	r.Stop()
	r.Discard()
	if d := r.LogSince(0); d.Capture != 3 || len(d.Entries) != 0 {
		t.Fatalf("after discard: %+v", d)
	}
}

func TestLogIsBounded(t *testing.T) {
	old := LogMax
	LogMax = 5
	defer func() { LogMax = old }()
	r, c := newRec(t)
	r.Start(1000, nil)        // id 1
	for i := 0; i < 20; i++ { // ids 2..21
		c.step(time.Second)
		r.Sample(sample(i, int64(i)*1000+1000, "1"))
	}
	p := r.LogSince(0)
	if len(p.Entries) != 5 || p.Entries[0].ID != 17 || p.Entries[4].ID != 21 || p.Skipped != 16 {
		t.Fatalf("first page: ids %d..%d skipped %d (%d lines)", p.Entries[0].ID, p.Entries[len(p.Entries)-1].ID, p.Skipped, len(p.Entries))
	}
	if q := r.LogSince(3); q.Skipped != 13 || len(q.Entries) != 5 {
		t.Fatalf("from 3: %+v", q)
	}
	if q := r.LogSince(18); q.Skipped != 0 || len(q.Entries) != 3 || q.Entries[0].ID != 19 {
		t.Fatalf("from 18: %+v", q)
	}
}

// The log shows what the file keeps and nothing else, and the file and the export hold no log line.
func TestLogPrivacyAndExportUnchanged(t *testing.T) {
	r, c := newRec(t)
	r.Start(2000, nil)
	r.Facts(Facts{
		Version: map[string]string{"board": "SIM-RADIO", "uid": "0123456789abcdef01234567", "port": "/dev/cu.usbmodem1101"},
		Support: map[string]string{"hw.uid": "0123456789abcdef01234567"},
		Errors:  map[string]string{"version": "read COM7: gone"},
	})
	for i := 0; i < 3; i++ {
		c.step(2 * time.Second)
		s := sample(i, int64(i)*2000+1000, "1")
		s.Errors = map[string]string{"watchdog": "write /dev/cu.usbmodem1101: COM7 gone", "aprs": "Home zone"}
		// a section for the status line only, should a window ever send it on: not in the allowlist
		s.Sections["dmr_call"] = map[string]string{"call.src_name": "SIM CALLER", "call.alias": "SIM ALIAS", "call.src": "3119999"}
		r.Sample(s)
	}
	r.Mark("pressed Enter on /dev/cu.usbmodem1101")
	r.Status("port_error", "open /dev/cu.usbmodem1101: busy")
	r.Stop()
	all := ""
	for _, e := range r.LogSince(0).Entries {
		all += e.Text + "\n"
	}
	secret := append(append([]string{}, privateStrings...), "SIM CALLER", "SIM ALIAS", "3119999", "442.1", "447.1")
	for _, s := range secret {
		if strings.Contains(all, s) {
			t.Errorf("the log shows %q", s)
		}
	}
	dest := filepath.Join(t.TempDir(), "out.zip")
	if err := r.Export(dest); err != nil {
		t.Fatal(err)
	}
	z, err := zip.OpenReader(dest)
	if err != nil {
		t.Fatal(err)
	}
	defer z.Close()
	zipped := ""
	names := []string{}
	for _, f := range z.File {
		names = append(names, f.Name)
		rc, _ := f.Open()
		b, _ := io.ReadAll(rc)
		rc.Close()
		zipped += string(b)
	}
	if strings.Join(names, ",") != "summary.txt,recording.jsonl,manifest.json" {
		t.Fatalf("files %v", names)
	}
	for _, s := range append(secret, "Recording started:", "Recording stopped:", "dmr_call", `"type":"log"`) {
		if strings.Contains(zipped, s) {
			t.Errorf("the export holds %q", s)
		}
	}
	types := map[string]bool{}
	for _, rec := range lines(t, r.Path()) {
		types[rec["type"].(string)] = true
	}
	for typ := range types {
		switch typ {
		case "header", "facts", "sample", "marker", "status", "end":
		default:
			t.Errorf("a record of type %q", typ)
		}
	}
}
