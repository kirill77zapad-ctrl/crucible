// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package serialbridge_test

import (
	"errors"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/wc8mi/crucible/tools/debug-recorder/internal/guard"
	sb "github.com/wc8mi/crucible/tools/debug-recorder/internal/serialbridge"
	"github.com/wc8mi/crucible/tools/debug-recorder/internal/simpeer"
)

type sink struct {
	mu     sync.Mutex
	data   []byte
	closed chan string
}

func newBridge(d sb.Driver) (*sb.Bridge, *sink) {
	s := &sink{closed: make(chan string, 4)}
	b := &sb.Bridge{Driver: d,
		OnData:   func(p []byte) { s.mu.Lock(); s.data = append(s.data, p...); s.mu.Unlock() },
		OnClosed: func(r string) { s.closed <- r }}
	return b, s
}

func (s *sink) waitFor(t *testing.T, n int) []byte {
	t.Helper()
	until := time.Now().Add(2 * time.Second)
	for time.Now().Before(until) {
		s.mu.Lock()
		if len(s.data) >= n {
			d := append([]byte(nil), s.data...)
			s.mu.Unlock()
			return d
		}
		s.mu.Unlock()
		time.Sleep(5 * time.Millisecond)
	}
	t.Fatalf("got %d bytes, want %d", len(s.data), n)
	return nil
}

func TestExchangeAndGuard(t *testing.T) {
	radio := &simpeer.Radio{Start: time.Now()}
	b, s := newBridge(&simpeer.Driver{Radio: radio})
	ps, _ := b.Ports()
	if len(ps) != 1 || !ps[0].Radio {
		t.Fatalf("ports %v", ps)
	}
	if err := b.Send(simpeer.Frame(guard.CmdVersion, 1, nil)); !errors.Is(err, sb.ErrNotConnected) {
		t.Fatalf("send before connect: %v", err)
	}
	if err := b.Connect(simpeer.PortID); err != nil {
		t.Fatal(err)
	}
	if err := b.Connect(simpeer.PortID); !errors.Is(err, sb.ErrConnected) {
		t.Fatalf("second connect: %v", err)
	}
	if err := b.Send(simpeer.Frame(guard.CmdVersion, 7, nil)); err != nil {
		t.Fatal(err)
	}
	d := s.waitFor(t, 8)
	if d[0] != 0xA5 || d[2] != guard.CmdVersion|0x80 || d[3] != 7 || !strings.Contains(string(d), "board=SIM-RADIO") {
		t.Fatalf("reply % x", d[:8])
	}
	// commands the recorder never sends do not reach the radio
	for _, f := range [][]byte{simpeer.Frame(0x07, 8, []byte{1}), simpeer.Frame(0x0D, 9, []byte{0, 1, 2, 3, 4}), simpeer.Frame(0x08, 10, nil)} {
		if err := b.Send(f); !errors.Is(err, guard.ErrRefused) {
			t.Fatalf("% x: %v", f, err)
		}
	}
	time.Sleep(50 * time.Millisecond)
	if asked := radio.Asked(); len(asked) != 1 || asked[0] != guard.CmdVersion {
		t.Fatalf("the radio was asked % x", asked)
	}
	if sent, refused := b.Counts(); sent != 1 || refused != 3 {
		t.Fatalf("sent %d refused %d", sent, refused)
	}
	b.Disconnect()
	if r := <-s.closed; r != "closed" {
		t.Fatalf("closed: %q", r)
	}
	if b.Connected() {
		t.Fatal("still connected")
	}
	b.Disconnect() // twice is fine
}

func TestRefusedPort(t *testing.T) {
	b, _ := newBridge(&simpeer.Driver{Radio: &simpeer.Radio{Start: time.Now()}, Refuse: true})
	if err := b.Connect(simpeer.PortID); !errors.Is(err, sb.ErrBusy) {
		t.Fatalf("busy port: %v", err)
	}
	if err := b.Connect("nonexistent"); !errors.Is(err, sb.ErrBusy) && !errors.Is(err, sb.ErrNotFound) {
		t.Fatalf("missing port: %v", err)
	}
}

func TestUnplugEndsConnection(t *testing.T) {
	radio := &simpeer.Radio{Start: time.Now(), Opts: simpeer.Options{DropAfter: 150 * time.Millisecond}}
	b, s := newBridge(&simpeer.Driver{Radio: radio})
	if err := b.Connect(simpeer.PortID); err != nil {
		t.Fatal(err)
	}
	select {
	case r := <-s.closed:
		if !strings.Contains(r, "unplugged") {
			t.Fatalf("reason %q", r)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("no close after the port went away")
	}
	if b.Connected() {
		t.Fatal("still connected")
	}
	if err := b.Send(simpeer.Frame(guard.CmdVersion, 1, nil)); !errors.Is(err, sb.ErrNotConnected) {
		t.Fatalf("send after unplug: %v", err)
	}
	// and it can connect again
	radio.Opts.DropAfter = 0
	if err := b.Connect(simpeer.PortID); err != nil {
		t.Fatal(err)
	}
	b.Disconnect()
}

// stallPort takes no writes, as a hung USB-serial driver does
type stallPort struct{ closed chan struct{} }

func (p *stallPort) Read(b []byte) (int, error) {
	select {
	case <-p.closed:
		return 0, errors.New("closed")
	case <-time.After(50 * time.Millisecond):
		return 0, nil
	}
}
func (p *stallPort) Write(b []byte) (int, error) { <-p.closed; return 0, errors.New("closed") }
func (p *stallPort) Close() error {
	select {
	case <-p.closed:
	default:
		close(p.closed)
	}
	return nil
}
func (p *stallPort) SetReadTimeout(time.Duration) error { return nil }

type stallDriver struct{}

func (stallDriver) List() ([]sb.PortInfo, error) { return nil, nil }
func (stallDriver) Open(string) (sb.Port, error) { return &stallPort{closed: make(chan struct{})}, nil }

func TestWriteStall(t *testing.T) {
	b, s := newBridge(stallDriver{})
	b.Connect("x")
	start := time.Now()
	if err := b.Send(simpeer.Frame(guard.CmdVersion, 1, nil)); !errors.Is(err, sb.ErrWriteStalled) {
		t.Fatalf("stalled write: %v", err)
	}
	if time.Since(start) > 4*time.Second {
		t.Fatal("the stall held the caller")
	}
	if r := <-s.closed; r != sb.ErrWriteStalled.Error() {
		t.Fatalf("reason %q", r)
	}
}

func TestLabel(t *testing.T) {
	if l := sb.Label("/dev/cu.usbmodem1", "", "1fc9", "0094"); !strings.HasPrefix(l, "Radio running") || !strings.Contains(l, "1FC9:0094") {
		t.Fatal(l)
	}
	if l := sb.Label("COM3", "USB Serial", "067B", "2303"); !strings.HasPrefix(l, "USB Serial") {
		t.Fatal(l)
	}
}
