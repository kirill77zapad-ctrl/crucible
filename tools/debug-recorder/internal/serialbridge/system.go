// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package serialbridge

import (
	"errors"
	"runtime"
	"strings"

	"go.bug.st/serial"
	"go.bug.st/serial/enumerator"
)

// System is the operating system's serial ports.
type System struct{}

func (System) List() ([]PortInfo, error) {
	ds, err := enumerator.GetDetailedPortsList()
	if err != nil {
		return nil, err
	}
	out := []PortInfo{}
	for _, d := range ds {
		// macOS lists each port twice: /dev/tty.* waits for carrier on open, /dev/cu.* is the one to use
		if runtime.GOOS == "darwin" && strings.HasPrefix(d.Name, "/dev/tty.") {
			continue
		}
		vid, pid := "", ""
		if d.IsUSB {
			vid, pid = d.VID, d.PID
		}
		out = append(out, PortInfo{ID: d.Name, Label: Label(d.Name, d.Product, vid, pid),
			Radio: strings.EqualFold(vid, RadioVID) && strings.EqualFold(pid, RadioPID)})
	}
	return out, nil
}

func (System) Open(id string) (Port, error) {
	// DTR and RTS on, as a browser's Web Serial opens the port: the radio's host link reads a dropped DTR as the host
	// leaving
	p, err := serial.Open(id, &serial.Mode{BaudRate: BaudRate, DataBits: 8, Parity: serial.NoParity,
		StopBits: serial.OneStopBit, InitialStatusBits: &serial.ModemOutputBits{DTR: true, RTS: true}})
	if err != nil {
		var pe *serial.PortError
		if errors.As(err, &pe) {
			switch pe.Code() {
			case serial.PortBusy:
				return nil, ErrBusy
			case serial.PortNotFound:
				return nil, ErrNotFound
			case serial.PermissionDenied:
				return nil, ErrPermission
			}
		}
		return nil, err
	}
	return p, nil
}
