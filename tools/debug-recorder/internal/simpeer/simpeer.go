// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

// Package simpeer is a simulated radio on a fake serial port, for the tests and for the app's --simulate mode (a GUI
// smoke test without hardware). It answers the read-only requests the recorder sends, like a radio running Crucible
// would (docs/spec/debuglink.md 2, 3.1, 3.7, 3.29), and puts private keys in its replies so the tests can check
// they never reach an export. It is a test double, not a client: the app's own requests come from link.js.
package simpeer

import (
	"errors"
	"fmt"
	"io"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/wc8mi/crucible/tools/debug-recorder/internal/guard"
	"github.com/wc8mi/crucible/tools/debug-recorder/internal/serialbridge"
)

// Status bytes (debuglink.md 2)
const (
	statusOK          = 0
	statusUnknown     = 1
	statusBadArg      = 2
	statusUnavailable = 4
	statusBadCRC      = 5
)

// Options shape the simulated radio.
type Options struct {
	Old         bool          // firmware before SUPPORT and the scan section: SUPPORT unknown, section 44 bad argument
	BlankAfter  time.Duration // the backlight goes off and the scan stops after this long (0: never)
	RebootAfter time.Duration // uptime starts again from 0 after this long (0: never)
	DropAfter   time.Duration // the port ends as if unplugged after this long (0: never)
	Silent      bool          // never answers
	// Traffic, when set, repeats a minute of radio activity: 40 s scanning, 12 s receiving a call (squelch open,
	// -85 dBm, the scan holding), 5 s transmitting, 3 s idle. For the window's status line; off, the radio only scans.
	Traffic bool
	// Mangle, when set, may change a reply before it is sent (tests: wrong sequence, bad CRC, split chunks)
	Mangle func(reply []byte) [][]byte
}

// Radio is one simulated radio. Start is its power-on time.
type Radio struct {
	Opts  Options
	Start time.Time
	Now   func() time.Time

	mu        sync.Mutex
	asked     []byte
	unplugged atomic.Bool
}

// Unplug ends every open port of this radio as a pulled cable does.
func (r *Radio) Unplug() { r.unplugged.Store(true) }

// Driver offers one simulated port.
type Driver struct {
	Radio *Radio
	// Refuse makes Open fail as a busy port would.
	Refuse bool
}

const PortID = "simulated"

func (d *Driver) List() ([]serialbridge.PortInfo, error) {
	return []serialbridge.PortInfo{{ID: PortID, Label: "Simulated radio (no hardware)", Radio: true}}, nil
}

func (d *Driver) Open(id string) (serialbridge.Port, error) {
	if id != PortID {
		return nil, serialbridge.ErrNotFound
	}
	if d.Refuse {
		return nil, serialbridge.ErrBusy
	}
	return newPort(d.Radio), nil
}

func (r *Radio) now() time.Time {
	if r.Now != nil {
		return r.Now()
	}
	return time.Now()
}

// Asked returns the commands received, in order.
func (r *Radio) Asked() []byte {
	r.mu.Lock()
	defer r.mu.Unlock()
	return append([]byte(nil), r.asked...)
}

// CRC16 is CRC-16/CCITT-FALSE (debuglink.md 2).
func CRC16(b []byte) uint16 {
	crc := uint16(0xFFFF)
	for _, x := range b {
		crc ^= uint16(x) << 8
		for i := 0; i < 8; i++ {
			if crc&0x8000 != 0 {
				crc = crc<<1 ^ 0x1021
			} else {
				crc <<= 1
			}
		}
	}
	return crc
}

// Frame builds one frame.
func Frame(cmd, seq byte, payload []byte) []byte {
	body := append([]byte{cmd, seq, byte(len(payload)), byte(len(payload) >> 8)}, payload...)
	c := CRC16(body)
	return append(append([]byte{0xA5, 0x5A}, body...), byte(c), byte(c>>8))
}

func (r *Radio) uptime() uint32 {
	d := r.now().Sub(r.Start)
	if r.Opts.RebootAfter > 0 && d >= r.Opts.RebootAfter {
		d -= r.Opts.RebootAfter
	}
	return uint32(d / time.Millisecond)
}

func (r *Radio) blank() bool {
	return r.Opts.BlankAfter > 0 && r.now().Sub(r.Start) >= r.Opts.BlankAfter
}

// activity is what the radio does now: "scan", "rx", "tx" or "idle"
func (r *Radio) activity() string {
	if !r.Opts.Traffic {
		return "scan"
	}
	switch t := r.now().Sub(r.Start) % time.Minute; {
	case t < 40*time.Second:
		return "scan"
	case t < 52*time.Second:
		return "rx"
	case t < 57*time.Second:
		return "tx"
	}
	return "idle"
}

func text(status byte, s string) []byte { return append([]byte{status}, s...) }

func (r *Radio) view(id byte) []byte {
	up := r.uptime()
	head := []byte{statusOK, byte(up), byte(up >> 8), byte(up >> 16), byte(up >> 24), 0xFF}
	var s string
	act := r.activity()
	switch id {
	case 0:
		state, sql, rssi := "rx", 1, -112
		switch act {
		case "rx":
			sql, rssi = 0, -85
		case "tx":
			state = "tx"
		case "idle":
			state = "idle"
		}
		s = fmt.Sprintf("section=core\nview=8\nstate=%s\ntx_deny=none\ncan_tx=1\nmode=dmr\nzone_name=Home zone\nchannel_name=W8XYZ rptr\n"+
			"rx_hz=442100000\ntx_hz=447100000\nsquelch=3\nmonitor=0\nrssi_dbm=%d\nnoise=40\nsql_close=%d\nclock.utc=1797100000\nclock.src=host\n",
			state, rssi, sql)
	case 2:
		dmr := map[string]string{"rx": "rx", "tx": "tx"}[act]
		if dmr == "" {
			dmr = "idle"
		}
		s = "section=dmr\ndmr.built=1\ndmr.active=1\ndmr.codec=1\ndmr.state=" + dmr + "\ndmr.own_id=3112345\ndmr.cc=1\n"
	case 3:
		// a received call's caller: a name, a talker alias, a number and the last call, all of which the window must
		// keep out of the recording
		if r.Opts.Old {
			return []byte{statusBadArg}
		}
		if act == "rx" {
			s = "section=dmr_call\ncall.src=3119999\ncall.dst=91\ncall.group=1\ncall.src_name=SIM CALLER\ncall.dst_name=Sim group\n" +
				"call.alias=SIM ALIAS\ncall.alias_complete=1\ncall.gps_valid=0\nlast.src=3118888\nlast.src_name=OLD CALLER\n"
		} else {
			s = "section=dmr_call\ncall.src=0\ncall.dst=0\ncall.src_name=\ncall.alias=\ncall.alias_complete=0\n" +
				"last.src=3119999\nlast.src_name=SIM CALLER\n"
		}
	case 6:
		bl, lvl := 1, 8
		if r.blank() {
			bl, lvl = 0, 0
		}
		s = fmt.Sprintf("section=link\nuptime_ms=%d\nui.screen=home\nui.depth=0\nui.locked=0\nui.toast=Call from KF8S\n"+
			"input.idle_ms=%d\nui.backlight=%d\nui.backlight_level=%d\nui.backlight_ramp=0\ninput.source=keys\n", up, up%60000, bl, lvl)
	case 7:
		scan, phase := "zone", "listen"
		if r.blank() || act == "rx" {
			phase = "hold"
		}
		if act == "tx" || act == "idle" {
			scan, phase = "off", "listen"
		}
		s = fmt.Sprintf("section=features\nscan.built=1\nscan=%s\nscan_phase=%s\nscan_skipped=0\nscan_probes=%d\nscan_synced=3\n"+
			"dual.built=1\ndual.a=-\n", scan, phase, up/250)
	case 44:
		if r.Opts.Old {
			return []byte{statusBadArg}
		}
		s = "section=scan\nscan.built=1\nscan.heard_number=4\nscan.t_dmr=10/120/300/1200/0\nscan.quiet=2\nscan.prio=- scan.peeks=0\n"
	case 22:
		s = "section=watchdog\nwatchdog.built=1\nwatchdog.timeout_ms=4000\nwatchdog.feeds=1200\nwatchdog.starving=0\nwatchdog.regs=0x1,0x2\n"
	case 23:
		s = "section=reset\nreset.built=1\nreset.cause=power\nreset.flags=0x0c000000\nreset.uptime_ms=0\nreset.warm=0\nreset.why=none\n"
	case 21:
		s = "section=crash\ncrash.built=1\ncrash.valid=0\n"
	default:
		return []byte{statusBadArg}
	}
	return append(head, s...)
}

func (r *Radio) answer(cmd byte, p []byte) []byte {
	switch cmd {
	case guard.CmdVersion:
		feat := "FM,DMR,SCAN,DEBUGLINK"
		if r.Opts.Old {
			return text(statusOK, fmt.Sprintf("proto=1\ngit=1a2b3c4d\nboard=SIM-RADIO\nfeatures=%s\nuptime_ms=%d\n", feat, r.uptime()))
		}
		return text(statusOK, fmt.Sprintf("proto=1\nview=8\ngit=5277f73a\ngit_time=1765500000\nrelease=v0.14.0\nsource=official\n"+
			"repo=wc8mi/crucible\nboard=SIM-RADIO\nfeatures=%s\ncodec=present\ndisplay=160x128x16\nuptime_ms=%d\npreset=full\noff=\n", feat, r.uptime()))
	case guard.CmdSupport:
		if r.Opts.Old {
			return []byte{statusUnknown}
		}
		if len(p) == 1 && p[0] == guard.SupportOpInfo {
			return text(statusOK, "source=official\nrepo=wc8mi/crucible\nhw.mcu=STM32F4 1024K\nhw.flash=ef4018\nhw.uid=0123456789abcdef01234567\nimage.addr=0x0800c000\nimage.size=917504\n")
		}
		if len(p) == 1 && p[0] == guard.SupportOpHash {
			return text(statusOK, "image.state=done\nimage.sha256="+strings.Repeat("ab", 32)+"\n")
		}
		return []byte{statusBadArg}
	case guard.CmdGetView:
		if len(p) != 1 {
			return []byte{statusBadArg}
		}
		return r.view(p[0])
	}
	return []byte{statusUnknown}
}

// port is the simulated radio's end of a serial line.
type port struct {
	r       *Radio
	mu      sync.Mutex
	in      []byte // what the host wrote, not yet a whole frame
	out     chan []byte
	closed  chan struct{}
	once    sync.Once
	timeout time.Duration
	opened  time.Time
	pending []byte // the rest of a chunk a short Read left (only the reader touches it)
}

func newPort(r *Radio) *port {
	return &port{r: r, out: make(chan []byte, 64), closed: make(chan struct{}), timeout: time.Second, opened: r.now()}
}

func (p *port) SetReadTimeout(d time.Duration) error { p.timeout = d; return nil }

func (p *port) dropped() bool {
	return p.r.unplugged.Load() || p.r.Opts.DropAfter > 0 && p.r.now().Sub(p.opened) >= p.r.Opts.DropAfter
}

func (p *port) Read(b []byte) (int, error) {
	if p.dropped() {
		return 0, io.EOF
	}
	if len(p.pending) > 0 {
		n := copy(b, p.pending)
		p.pending = p.pending[n:]
		return n, nil
	}
	select {
	case c := <-p.out:
		n := copy(b, c)
		p.pending = append(p.pending[:0], c[n:]...)
		return n, nil
	case <-p.closed:
		return 0, errors.New("port has been closed")
	case <-time.After(p.timeout):
		if p.dropped() {
			return 0, io.EOF
		}
		return 0, nil
	}
}

func (p *port) Write(b []byte) (int, error) {
	select {
	case <-p.closed:
		return 0, errors.New("port has been closed")
	default:
	}
	if p.dropped() {
		return 0, io.EOF
	}
	p.mu.Lock()
	p.in = append(p.in, b...)
	var replies [][]byte
	for len(p.in) >= 8 {
		if p.in[0] != 0xA5 || p.in[1] != 0x5A {
			p.in = p.in[1:]
			continue
		}
		n := int(p.in[4]) | int(p.in[5])<<8
		if len(p.in) < 8+n {
			break
		}
		f := p.in[:8+n]
		p.in = p.in[8+n:]
		cmd, seq := f[2], f[3]
		p.r.mu.Lock()
		p.r.asked = append(p.r.asked, cmd)
		p.r.mu.Unlock()
		if p.r.Opts.Silent {
			continue
		}
		var reply []byte
		if uint16(f[6+n])|uint16(f[7+n])<<8 != CRC16(f[2:6+n]) {
			reply = Frame(0xFF, seq, []byte{statusBadCRC, cmd})
		} else {
			reply = Frame(cmd|0x80, seq, p.r.answer(cmd, f[6:6+n]))
		}
		replies = append(replies, reply)
	}
	p.mu.Unlock()
	for _, reply := range replies {
		chunks := [][]byte{reply}
		if p.r.Opts.Mangle != nil {
			chunks = p.r.Opts.Mangle(reply)
		}
		for _, c := range chunks {
			select {
			case p.out <- c:
			case <-p.closed:
			}
		}
	}
	return len(b), nil
}

func (p *port) Close() error {
	p.once.Do(func() { close(p.closed) })
	return nil
}
