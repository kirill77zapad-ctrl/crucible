// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package main

import (
	"archive/zip"
	"encoding/hex"
	"errors"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/wc8mi/crucible/tools/debug-recorder/internal/guard"
	"github.com/wc8mi/crucible/tools/debug-recorder/internal/recording"
	"github.com/wc8mi/crucible/tools/debug-recorder/internal/simpeer"
)

type events struct {
	mu     sync.Mutex
	data   []map[string]any
	closed []string
}

func (e *events) emit(name string, d any) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if name == "serial:data" {
		e.data = append(e.data, d.(map[string]any))
	} else {
		e.closed = append(e.closed, d.(string))
	}
}

// The window's calls, in the order a session makes them, against a simulated radio that is unplugged mid-way
func TestAppSession(t *testing.T) {
	radio := &simpeer.Radio{Start: time.Now()}
	a := newApp(&simpeer.Driver{Radio: radio}, t.TempDir(), true)
	ev := &events{}
	a.emit = ev.emit
	dest := filepath.Join(t.TempDir(), "report")
	a.saveAs = func(name string) (string, error) {
		if !strings.HasPrefix(name, "crucible-recording-SIM-RADIO-") {
			t.Errorf("suggested name %q", name)
		}
		return dest, nil
	}
	if err := a.StartRecording(10); err == nil {
		t.Fatal("an interval below the minimum was taken")
	}
	if err := a.Connect(simpeer.PortID); err != nil {
		t.Fatal(err)
	}
	if err := a.StartRecording(2000); err != nil {
		t.Fatal(err)
	}
	if err := a.Send(hex.EncodeToString(simpeer.Frame(guard.CmdVersion, 1, nil))); err != nil {
		t.Fatal(err)
	}
	for _, bad := range []string{"zz", hex.EncodeToString(simpeer.Frame(0x07, 2, []byte{1}))} {
		if err := a.Send(bad); !errors.Is(err, guard.ErrRefused) {
			t.Fatalf("%s: %v", bad, err)
		}
	}
	deadline := time.Now().Add(2 * time.Second)
	for {
		ev.mu.Lock()
		n := len(ev.data)
		ev.mu.Unlock()
		if n > 0 || time.Now().After(deadline) {
			break
		}
		time.Sleep(5 * time.Millisecond)
	}
	ev.mu.Lock()
	if len(ev.data) == 0 || ev.data[0]["n"] != 0 || !strings.HasPrefix(ev.data[0]["hex"].(string), "a55a82") {
		t.Fatalf("data events %v", ev.data)
	}
	ev.mu.Unlock()
	a.Facts(recording.Facts{Version: map[string]string{"board": "SIM-RADIO", "git": "5277f73a"}})
	a.Sample(recording.Sample{Sections: map[string]map[string]string{"link": {"uptime_ms": "100", "ui.backlight": "1"}}})
	a.Mark("screen went blank")
	// unplugged: the recording says so and keeps going
	radio.Unplug()
	for i := 0; i < 200 && a.Connected(); i++ {
		time.Sleep(10 * time.Millisecond)
	}
	if a.Connected() {
		t.Fatal("still connected after the unplug")
	}
	if p, err := a.Export(); !errors.Is(err, recording.ErrRecording) || p != "" {
		t.Fatalf("export while recording: %q %v", p, err)
	}
	if err := a.ServiceShutdown(); err != nil { // the window closed
		t.Fatal(err)
	}
	p, err := a.Export()
	if err != nil || p != dest+".zip" {
		t.Fatalf("export: %q %v", p, err)
	}
	z, err := zip.OpenReader(p)
	if err != nil {
		t.Fatal(err)
	}
	z.Close()
	pv, _ := a.Preview()
	for _, want := range []string{"connected", "disconnected  the port closed (the radio was unplugged or turned off)", "screen went blank"} {
		if !strings.Contains(pv.Summary, want) {
			t.Errorf("summary lacks %q:\n%s", want, pv.Summary)
		}
	}
	if strings.Contains(pv.Summary, simpeer.PortID) {
		t.Error("the summary names the port")
	}
	if len(a.Plan().Sections) == 0 || !a.Plan().Simulated {
		t.Fatal("plan")
	}
}

func TestAppCancelledSave(t *testing.T) {
	a := newApp(&simpeer.Driver{Radio: &simpeer.Radio{Start: time.Now()}}, t.TempDir(), false)
	a.saveAs = func(string) (string, error) { return "", nil }
	if _, err := a.Export(); !errors.Is(err, recording.ErrNothing) {
		t.Fatalf("export of nothing: %v", err)
	}
	a.StartRecording(2000)
	a.StopRecording()
	if p, err := a.Export(); p != "" || err != nil {
		t.Fatalf("cancelled: %q %v", p, err)
	}
}

func TestRefusedConnectIsRecorded(t *testing.T) {
	a := newApp(&simpeer.Driver{Radio: &simpeer.Radio{Start: time.Now()}, Refuse: true}, t.TempDir(), false)
	a.StartRecording(2000)
	if err := a.Connect(simpeer.PortID); err == nil {
		t.Fatal("a busy port opened")
	}
	a.StopRecording()
	pv, _ := a.Preview()
	if !strings.Contains(pv.Summary, "port_error  the port is in use by another program") {
		t.Fatalf("summary:\n%s", pv.Summary)
	}
}
