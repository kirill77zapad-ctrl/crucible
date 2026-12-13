// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package guard

import (
	"errors"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"testing"
)

// repoFile reads a file of the Crucible tree this module sits in (tools/debug-recorder), or skips when the module was
// copied out of it.
func repoFile(t *testing.T, rel string) string {
	t.Helper()
	b, err := os.ReadFile(filepath.Join("..", "..", "..", "..", rel))
	if err != nil {
		t.Skipf("not inside the Crucible tree: %v", err)
	}
	return string(b)
}

func num(t *testing.T, s string) int {
	v, err := strconv.ParseInt(s, 0, 32)
	if err != nil {
		t.Fatal(err)
	}
	return int(v)
}

func TestCommandIDsMatchFirmware(t *testing.T) {
	h := repoFile(t, "core/debuglink/dl_frame.h") + repoFile(t, "core/debuglink/debuglink_proto.h")
	want := map[string]int{"VERSION": CmdVersion, "GET_VIEW": CmdGetView, "SUPPORT": CmdSupport,
		"SUPPORT_OP_INFO": SupportOpInfo, "SUPPORT_OP_HASH": SupportOpHash}
	for name, v := range want {
		m := regexp.MustCompile(`\bDL_(?:CMD_)?` + name + `\s*=\s*(0x[0-9A-Fa-f]+|\d+)`).FindStringSubmatch(h)
		if m == nil {
			t.Errorf("no DL_CMD_%s / DL_%s in the firmware headers", name, name)
			continue
		}
		if got := num(t, m[1]); got != v {
			t.Errorf("%s: firmware %d, guard %d", name, got, v)
		}
	}
}

func TestSectionsMatchViewTable(t *testing.T) {
	h := repoFile(t, "core/debuglink/debuglink.h")
	table := map[string]int{}
	for _, m := range regexp.MustCompile(`X\([A-Z0-9_]+,\s*(\d+),\s*"([a-z0-9_]+)"\)`).FindAllStringSubmatch(h, -1) {
		table[m[2]] = num(t, m[1])
	}
	if len(table) < 40 {
		t.Fatalf("DL_VIEW_TABLE not found (%d entries)", len(table))
	}
	for _, s := range append(append([]Section{}, Sections...), Display...) {
		if id, ok := table[s.Name]; !ok || id != s.ID {
			t.Errorf("section %s: table %d (present %v), guard %d", s.Name, id, ok, s.ID)
		}
	}
}

func frame(cmd byte, payload ...byte) []byte {
	f := []byte{sof1, sof2, cmd, 0x41, byte(len(payload)), byte(len(payload) >> 8)}
	f = append(f, payload...)
	return append(f, 0, 0) // CRC is not the guard's concern
}

func TestCheck(t *testing.T) {
	ok := [][]byte{
		frame(CmdVersion),
		frame(CmdSupport, SupportOpInfo),
		frame(CmdSupport, SupportOpHash),
		frame(CmdGetView, 6),
		frame(CmdGetView, 44),
		frame(CmdGetView, 3), // dmr_call, for the status line only
	}
	for _, f := range ok {
		if err := Check(f); err != nil {
			t.Errorf("% x: %v", f, err)
		}
	}
	bad := map[string][]byte{
		"ping":                frame(0x01, 1, 2),
		"key":                 frame(0x06, 1, 2),
		"ptt":                 frame(0x07, 1),
		"get_log":             frame(0x08),
		"screenshot":          frame(0x05),
		"read_mem":            frame(0x0C, 0, 0, 0, 8, 16, 0),
		"reboot":              frame(0x0D, 0, 1, 2, 3, 4),
		"info_chip uid":       frame(0x0B),
		"link_hold":           frame(0x2A, 1),
		"version payload":     frame(CmdVersion, 1),
		"support op 2":        frame(CmdSupport, 2),
		"support long":        frame(CmdSupport, 0, 0),
		"view aprs":           frame(CmdGetView, 13),
		"view channel":        frame(CmdGetView, 1),
		"view paged":          frame(CmdGetView, 6, 0, 0, 200, 0, 'u'),
		"view dmr_stats":      frame(CmdGetView, 4),
		"view dmr_call paged": frame(CmdGetView, 3, 0, 0, 200, 0, 'u'),
		"two frames":          append(frame(CmdVersion), frame(0x07, 1)...),
		"trailing byte":       append(frame(CmdVersion), 0x07),
		"short":               {sof1, sof2, CmdVersion},
		"wrong sof":           {0x7E, sof2, CmdVersion, 0, 0, 0, 0, 0},
		"cps":                 []byte("R\x00\x00\x00\x00\x00\x00\x00"),
		"length too large":    {sof1, sof2, CmdVersion, 0, 0xFF, 0, 0, 0},
	}
	for name, f := range bad {
		if err := Check(f); !errors.Is(err, ErrRefused) {
			t.Errorf("%s: %v", name, err)
		}
	}
}
