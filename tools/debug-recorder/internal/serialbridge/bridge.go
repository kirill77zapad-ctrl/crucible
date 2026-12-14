// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

// Package serialbridge owns the serial port for the recorder: it lists ports, opens one at the project's 115200 8N1,
// hands every received byte to the frontend's link.js stream, and writes only the frames the guard allows. It knows
// nothing of the protocol beyond the guard: framing, sequence numbers and replies stay in link.js.
package serialbridge

import (
	"errors"
	"fmt"
	"io"
	"sort"
	"strings"
	"sync"
	"time"

	"github.com/wc8mi/crucible/tools/debug-recorder/internal/guard"
)

// The radio's USB CDC port when it runs RadioFoundry or Crucible (site/static/js/flasher/link.js RFOUNDRY_USB)
const (
	RadioVID = "1FC9"
	RadioPID = "0094"
	BaudRate = 115200
)

// Port is an open serial port. A Read that times out returns 0 and no error.
type Port interface {
	io.ReadWriteCloser
	SetReadTimeout(time.Duration) error
}

// PortInfo is one port the chooser offers. ID opens it; it is a local device path, so it stays out of every export.
type PortInfo struct {
	ID    string `json:"id"`
	Label string `json:"label"`
	Radio bool   `json:"radio"`
}

// Driver opens and lists ports: the operating system's, or a simulated radio's.
type Driver interface {
	List() ([]PortInfo, error)
	Open(id string) (Port, error)
}

// Open failures the frontend explains to the user
var (
	ErrBusy         = errors.New("the port is in use by another program")
	ErrNotFound     = errors.New("the port is no longer there")
	ErrPermission   = errors.New("this user may not open the port")
	ErrNotConnected = errors.New("no port is open")
	ErrConnected    = errors.New("a port is already open")
	ErrWriteStalled = errors.New("the port took no data")
)

const (
	readPoll     = 100 * time.Millisecond
	writeTimeout = 2 * time.Second
	readChunk    = 4096
)

// Bridge is one connection at a time. OnData gets each chunk as it arrives, in order; OnClosed is called once when a
// connection ends, with why ("closed" when Disconnect ended it).
type Bridge struct {
	Driver   Driver
	OnData   func([]byte)
	OnClosed func(reason string)

	mu      sync.Mutex
	port    Port
	done    chan struct{}
	closing bool
	sent    uint64
	refused uint64
}

// Ports lists the ports, the radio's first.
func (b *Bridge) Ports() ([]PortInfo, error) {
	ps, err := b.Driver.List()
	if err != nil {
		return nil, err
	}
	sort.SliceStable(ps, func(i, j int) bool { return ps[i].Radio && !ps[j].Radio })
	return ps, nil
}

// Connect opens the port and starts reading.
func (b *Bridge) Connect(id string) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.port != nil {
		return ErrConnected
	}
	p, err := b.Driver.Open(id)
	if err != nil {
		return err
	}
	if err := p.SetReadTimeout(readPoll); err != nil {
		p.Close()
		return fmt.Errorf("set read timeout: %w", err)
	}
	b.port, b.done, b.closing = p, make(chan struct{}), false
	go b.read(p, b.done)
	return nil
}

func (b *Bridge) read(p Port, done chan struct{}) {
	defer close(done)
	buf := make([]byte, readChunk)
	for {
		n, err := p.Read(buf)
		if n > 0 && b.OnData != nil {
			b.OnData(append([]byte(nil), buf[:n]...))
		}
		if err != nil {
			b.end(p, describe(err))
			return
		}
	}
}

// end closes p once, if it is still the open port, and reports why.
func (b *Bridge) end(p Port, reason string) {
	b.mu.Lock()
	if b.port != p {
		b.mu.Unlock()
		return
	}
	if b.closing {
		reason = "closed"
	}
	b.port = nil
	b.mu.Unlock()
	p.Close()
	if b.OnClosed != nil {
		b.OnClosed(reason)
	}
}

func describe(err error) string {
	if errors.Is(err, io.EOF) {
		return "the port closed (the radio was unplugged or turned off)"
	}
	return "the port stopped: " + err.Error()
}

// Disconnect closes the port and waits for the reader to stop. Closing a port that is not open is not an error.
func (b *Bridge) Disconnect() {
	b.mu.Lock()
	p, done := b.port, b.done
	if p == nil {
		b.mu.Unlock()
		return
	}
	b.closing = true
	b.mu.Unlock()
	p.Close() // ends a blocked Read
	select {
	case <-done:
	case <-time.After(2 * time.Second):
	}
	b.end(p, "closed")
}

// Connected tells whether a port is open.
func (b *Bridge) Connected() bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.port != nil
}

// Counts returns the frames written and the frames the guard refused since start.
func (b *Bridge) Counts() (sent, refused uint64) {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.sent, b.refused
}

// Send writes one guarded frame. A write the port doesn't take within writeTimeout ends the connection.
func (b *Bridge) Send(f []byte) error {
	b.mu.Lock()
	p := b.port
	if err := guard.Check(f); err != nil {
		b.refused++
		b.mu.Unlock()
		return err
	}
	if p == nil {
		b.mu.Unlock()
		return ErrNotConnected
	}
	b.sent++
	b.mu.Unlock()
	res := make(chan error, 1)
	go func() {
		_, err := p.Write(f)
		res <- err
	}()
	select {
	case err := <-res:
		if err != nil {
			b.end(p, describe(err))
			return fmt.Errorf("write: %w", err)
		}
		return nil
	case <-time.After(writeTimeout):
		b.end(p, ErrWriteStalled.Error())
		return ErrWriteStalled
	}
}

// Label names a port for the chooser.
func Label(name, product, vid, pid string) string {
	parts := []string{}
	if strings.EqualFold(vid, RadioVID) && strings.EqualFold(pid, RadioPID) {
		parts = append(parts, "Radio running Crucible or RadioFoundry")
	} else if product != "" {
		parts = append(parts, product)
	}
	if vid != "" {
		parts = append(parts, fmt.Sprintf("USB %s:%s", strings.ToUpper(vid), strings.ToUpper(pid)))
	}
	parts = append(parts, name)
	return strings.Join(parts, " · ")
}
