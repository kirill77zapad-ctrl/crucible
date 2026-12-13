// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

// Package guard is the native side's allowlist for the debug link (docs/spec/debuglink.md). The frontend builds
// frames with the site's own link.js; Go writes a frame to the serial port only when it is one whole request for one
// of the read-only support operations the recorder uses. Anything else (keys, PTT, reboot, memory reads, logs,
// screenshots, audio, configuration) never reaches the port, whatever the frontend asks.
package guard

import (
	"errors"
	"fmt"
)

// Command numbers, from core/debuglink/dl_frame.h and debuglink_proto.h. guard_test.go reads those headers and fails
// when a value here differs, so the protocol has one source.
const (
	CmdVersion = 0x02 // DL_CMD_VERSION
	CmdGetView = 0x09 // DL_CMD_GET_VIEW
	CmdSupport = 0x25 // DL_CMD_SUPPORT

	SupportOpInfo = 0 // DL_SUPPORT_OP_INFO
	SupportOpHash = 1 // DL_SUPPORT_OP_HASH
)

// Section is one GET_VIEW section the recorder reads, by the number and name of DL_VIEW_TABLE
// (core/debuglink/debuglink.h). Every is how often it is read: 1 every sample, n every n-th sample. A reply whose
// section= line names another section is not recorded (a firmware whose table differs).
type Section struct {
	ID    int    `json:"id"`
	Name  string `json:"name"`
	Every int    `json:"every"`
}

// Sections lists the sections the recorder may read. Their numbers are the same in RadioFoundry and Crucible
// (debuglink.md 3.7), except scan, which only Crucible has at 44; the name check covers the rest.
var Sections = []Section{
	{0, "core", 1},
	{2, "dmr", 1},
	{6, "link", 1},
	{7, "features", 1},
	{44, "scan", 5},
	{22, "watchdog", 5},
	{23, "reset", 15},
	{21, "crash", 15},
}

// Display lists the sections the window may read for its status line only, never for the recording: the caller of a
// DMR call the radio is receiving (dmr_call, debuglink.md 3.7). The window reads it only while the sample it just took
// shows a DMR call being received, and keeps nothing of it; the recording's allowlist has no such section, so its
// values could not reach the file even if sent there.
var Display = []Section{
	{3, "dmr_call", 0},
}

const (
	sof1 = 0xA5
	sof2 = 0x5A
	// header (SOF, command, sequence, length) and CRC
	overhead = 8
)

// ErrRefused is wrapped by every error Check returns.
var ErrRefused = errors.New("request not allowed by the recorder")

func sectionAllowed(id byte) bool {
	for _, s := range append(Sections[:len(Sections):len(Sections)], Display...) {
		if s.ID == int(id) {
			return true
		}
	}
	return false
}

// Check returns nil when f is exactly one debug link request the recorder may send: VERSION with no payload,
// SUPPORT INFO or HASH, or GET_VIEW of an allowed section without paging. The CRC is the radio's to check: a frame
// with a wrong one is refused there, so it can't do more than an error frame.
func Check(f []byte) error {
	if len(f) < overhead || f[0] != sof1 || f[1] != sof2 {
		return fmt.Errorf("%w: not a debug link frame", ErrRefused)
	}
	n := int(f[4]) | int(f[5])<<8
	if len(f) != overhead+n {
		return fmt.Errorf("%w: frame length %d does not match payload %d", ErrRefused, len(f), n)
	}
	cmd, p := f[2], f[6:6+n]
	switch cmd {
	case CmdVersion:
		if n == 0 {
			return nil
		}
	case CmdSupport:
		if n == 1 && (p[0] == SupportOpInfo || p[0] == SupportOpHash) {
			return nil
		}
	case CmdGetView:
		if n == 1 && sectionAllowed(p[0]) {
			return nil
		}
	default:
		return fmt.Errorf("%w: command 0x%02x", ErrRefused, cmd)
	}
	return fmt.Errorf("%w: command 0x%02x with this payload", ErrRefused, cmd)
}
