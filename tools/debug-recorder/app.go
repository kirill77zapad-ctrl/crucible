// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package main

import (
	"encoding/hex"
	"errors"
	"fmt"
	"strings"
	"sync"

	"github.com/wailsapp/wails/v3/pkg/application"

	"github.com/wc8mi/crucible/tools/debug-recorder/internal/guard"
	"github.com/wc8mi/crucible/tools/debug-recorder/internal/recording"
	"github.com/wc8mi/crucible/tools/debug-recorder/internal/serialbridge"
)

// Interval bounds, in ms: fast enough to catch a short blackout, slow enough to leave the radio's host link alone
const (
	intervalMin     = 1000
	intervalMax     = 60000
	intervalDefault = 2000
)

// Plan is what the frontend samples.
type Plan struct {
	Sections          []guard.Section `json:"sections"`
	Display           []guard.Section `json:"display"` // read only for the status line, never recorded
	DefaultIntervalMs int             `json:"default_interval_ms"`
	MinIntervalMs     int             `json:"min_interval_ms"`
	MaxIntervalMs     int             `json:"max_interval_ms"`
	Simulated         bool            `json:"simulated"`
	Version           string          `json:"version"`
	WorkDir           string          `json:"work_dir"`
}

// App is the one service the window calls (as main.App.<Method>). It connects the serial bridge to the window's
// link.js and the window's samples to the recording on disk.
type App struct {
	bridge    *serialbridge.Bridge
	rec       *recording.Recorder
	simulated bool
	emit      func(name string, data any)
	saveAs    func(name string) (string, error)

	mu    sync.Mutex
	chunk int // the next data chunk's number
}

func newApp(d serialbridge.Driver, dir string, simulated bool) *App {
	a := &App{rec: &recording.Recorder{Dir: dir, AppVersion: Version}, simulated: simulated,
		emit: func(string, any) {}}
	a.bridge = &serialbridge.Bridge{Driver: d, OnData: a.onData, OnClosed: a.onClosed}
	return a
}

func (a *App) onData(b []byte) {
	a.mu.Lock()
	n := a.chunk
	a.chunk++
	a.emit("serial:data", map[string]any{"n": n, "hex": hex.EncodeToString(b)})
	a.mu.Unlock()
}

func (a *App) onClosed(reason string) {
	if reason == "closed" {
		a.rec.Status("disconnected", "closed by the operator")
	} else {
		a.rec.Status("disconnected", reason)
	}
	a.emit("serial:closed", reason)
}

// ServiceShutdown keeps what was recorded when the window closes.
func (a *App) ServiceShutdown() error {
	a.bridge.Disconnect()
	return a.rec.Stop()
}

func (a *App) Plan() Plan {
	return Plan{Sections: guard.Sections, Display: guard.Display, DefaultIntervalMs: intervalDefault, MinIntervalMs: intervalMin,
		MaxIntervalMs: intervalMax, Simulated: a.simulated, Version: Version, WorkDir: a.rec.Dir}
}

func (a *App) Ports() ([]serialbridge.PortInfo, error) { return a.bridge.Ports() }

// Connect opens a port. Chunk numbers start again, as the window's stream does.
func (a *App) Connect(id string) error {
	a.mu.Lock()
	a.chunk = 0
	a.mu.Unlock()
	if err := a.bridge.Connect(id); err != nil {
		if a.rec.Live().Recording {
			a.rec.Status("port_error", err.Error())
		}
		return err
	}
	if a.rec.Live().Recording {
		a.rec.Status("connected", "")
	}
	return nil
}

func (a *App) Disconnect() { a.bridge.Disconnect() }

func (a *App) Connected() bool { return a.bridge.Connected() }

// Send writes one frame link.js built, if the guard allows it.
func (a *App) Send(frameHex string) error {
	b, err := hex.DecodeString(frameHex)
	if err != nil {
		return fmt.Errorf("%w: not hex", guard.ErrRefused)
	}
	return a.bridge.Send(b)
}

func (a *App) StartRecording(intervalMs int) error {
	if intervalMs < intervalMin || intervalMs > intervalMax {
		return fmt.Errorf("the interval must be %d to %d ms", intervalMin, intervalMax)
	}
	if err := a.rec.Start(intervalMs, map[string]any{"sections": guard.Sections}); err != nil {
		return err
	}
	if a.bridge.Connected() {
		a.rec.Status("connected", "")
	}
	return nil
}

func (a *App) Facts(f recording.Facts) error   { return a.rec.Facts(f) }
func (a *App) Sample(s recording.Sample) error { return a.rec.Sample(s) }
func (a *App) Status(state, detail string) error {
	return a.rec.Status(state, detail)
}
func (a *App) Mark(label string) (recording.Marker, error) { return a.rec.Mark(label) }
func (a *App) StopRecording() error                        { return a.rec.Stop() }
func (a *App) Live() recording.Live                        { return a.rec.Live() }
func (a *App) Preview() (recording.Preview, error)         { return a.rec.Preview() }
func (a *App) Discard() error                              { return a.rec.Discard() }

// LogSince is the capture log's lines after the id the window has (internal/recording/livelog.go).
func (a *App) LogSince(after int64) recording.LogPage { return a.rec.LogSince(after) }

// Export asks where to save the ZIP and writes it. An empty path: the user cancelled.
func (a *App) Export() (string, error) {
	p, err := a.rec.Preview()
	if err != nil {
		return "", err
	}
	if a.saveAs == nil {
		return "", errors.New("no save dialog")
	}
	dest, err := a.saveAs(p.SuggestedName)
	if err != nil || dest == "" {
		return "", err
	}
	if !strings.HasSuffix(strings.ToLower(dest), ".zip") {
		dest += ".zip"
	}
	if err := a.rec.Export(dest); err != nil {
		return "", err
	}
	return dest, nil
}

var _ application.ServiceShutdown = (*App)(nil)
