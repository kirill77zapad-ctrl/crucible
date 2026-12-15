// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

package recording

import (
	"regexp"
	"sort"
	"strings"
)

// The keys a recording may hold, by source: VERSION, SUPPORT INFO, and each GET_VIEW section (docs/spec/debuglink.md
// 3.1, 3.7, 3.29). Everything else a reply carries is dropped before it reaches the disk, and only counted. A key
// ending in "*" allows every key with that prefix.
//
// Left out on purpose: channel, zone and contact names, frequencies, DMR IDs and call fields, APRS and GPS position,
// network addresses, chip UIDs, the codeplug, keys, UI text that can carry names (toasts, banners, rows), the crash
// record's general registers (crash.r0 .. crash.r13), its raw stack words (crash.stack) and the other tasks' entries
// (crash.tasks, crash.t*). The crash record's pc, lr, sp, psr and status words are kept: they locate the fault.
var allow = map[string][]string{
	"version": {"proto", "view", "git", "git_time", "release", "source", "repo", "board", "features", "codec",
		"display", "inset", "uptime_ms", "req_max", "reply_max", "keys", "start", "preset", "off"},
	"support": hwKeys("source", "repo", "image.addr", "image.size", "voice.lang", "voice.version", "voice.name"),
	"core": {"view", "state", "tx_deny", "can_tx", "mode", "squelch", "monitor", "tone_ok", "rssi_dbm", "noise",
		"sql_close", "clock.utc", "clock.src", "clock.age_s", "clock.rtc", "power", "temporary", "split", "truncated"},
	"dmr": {"dmr.built", "dmr.active", "dmr.codec", "dmr.killed", "dmr.modem_voice", "dmr.state", "dmr.phase",
		"dmr.tx_error", "dmr.repeater_up", "truncated"},
	"link": {"uptime_ms", "ui.screen", "ui.depth", "ui.focus", "ui.count", "ui.locked", "ui.draws", "ui.dual",
		"input.idle_ms", "ui.backlight", "ui.backlight_level", "ui.backlight_ramp", "input.source",
		"display.panel_type", "display.panel_controller", "display.panel_source", "display.panel_raw", "truncated"},
	"features": {"scan.built", "scan", "scan_phase", "scan_skipped", "scan_probes", "scan_synced", "dual.built",
		"dual.sel", "dual.at", "dual.receivers", "truncated"},
	"scan":     {"scan.built", "scan.t_*", "scan.quiet", "scan.prio", "scan.peeks", "truncated"},
	"watchdog": {"watchdog.built", "watchdog.timeout_ms", "watchdog.feeds", "watchdog.starving", "watchdog.idle_age_ms", "watchdog.max_gap_ms", "watchdog.starved_ms", "truncated"},
	"reset":    {"reset.built", "reset.cause", "reset.flags", "reset.uptime_ms", "reset.warm", "reset.why", "truncated"},
	"crash": {"crash.built", "crash.valid", "crash.arch", "crash.kind", "crash.cause", "crash.flags", "crash.count",
		"crash.pc", "crash.lr", "crash.sp", "crash.psr", "crash.status", "crash.task", "crash.uptime_ms", "crash.build",
		"truncated"},
}

// KeyFields are the values a scan blackout report needs, as section.key; the summary names those a
// firmware never reported.
var KeyFields = []string{"link.uptime_ms", "link.input.idle_ms", "link.ui.backlight", "link.ui.backlight_level",
	"link.ui.screen", "features.scan", "features.scan_phase", "features.scan_probes", "core.state", "core.sql_close",
	"core.rssi_dbm", "dmr.dmr.state"}

// NeverIncluded is what the export says it leaves out.
var NeverIncluded = []string{
	"device serial numbers and chip UIDs",
	"serial port names and paths on this computer",
	"location (GPS, APRS)",
	"network addresses and network settings",
	"DMR IDs, call sources and destinations, talker alias and message text",
	"channel, zone and contact names, frequencies and other codeplug data",
	"encryption keys and passwords",
	"the radio's log, raw serial traffic, memory, screenshots and audio",
}

func hwKeys(extra ...string) []string {
	out := append([]string{}, extra...)
	for _, part := range []string{"mcu", "flash", "display", "dmr", "rf", "board"} {
		out = append(out, "hw."+part, "hw."+part+".2")
	}
	return out
}

// Allowed reports whether key may be kept for source.
func Allowed(source, key string) bool {
	for _, a := range allow[source] {
		if a == key || (strings.HasSuffix(a, "*") && strings.HasPrefix(key, strings.TrimSuffix(a, "*"))) {
			return true
		}
	}
	return false
}

// AllowedKeys lists the allowlist, for the export's manifest and the preview.
func AllowedKeys() map[string][]string {
	out := map[string][]string{}
	for k, v := range allow {
		out[k] = append([]string(nil), v...)
	}
	return out
}

// A firmware line can hold a second key=value after a space ("scan.prio=- scan.peeks=0"); key=value parsers keep it in
// the first value
var inline = regexp.MustCompile(`^(.*?)\s+([a-z][a-z0-9_.]*)=(.*)$`)

func splitInline(kv map[string]string) map[string]string {
	out := make(map[string]string, len(kv))
	for k, v := range kv {
		for {
			m := inline.FindStringSubmatch(v)
			if m == nil {
				break
			}
			if _, own := kv[m[2]]; !own { // a split value never overrides the key's own line
				out[m[2]] = m[3]
			}
			v = m[1]
		}
		out[k] = v
	}
	return out
}

const valueMax = 256

// A serial port's name in free text (an error, a status detail): the export never names this computer's devices
var portName = regexp.MustCompile(`(?i)(/dev/[^\s:,;)]+|\\\\\.\\[^\s:,;)]+|\bCOM\d+\b)`)

// scrub cleans free text the recorder did not take from the allowlist
func scrub(v string) string { return portName.ReplaceAllString(clean(v), "<port>") }

func clean(v string) string {
	if len(v) > valueMax {
		v = v[:valueMax]
	}
	return strings.Map(func(r rune) rune {
		if r < 0x20 || r == 0x7F {
			return '?'
		}
		return r
	}, v)
}

// Filter keeps the allowed keys of one source, cleaned, and returns how many it dropped. A source not in the
// allowlist keeps nothing.
func Filter(source string, kv map[string]string) (map[string]string, int) {
	kept := map[string]string{}
	dropped := 0
	for k, v := range splitInline(kv) {
		if k == "section" {
			continue
		}
		if Allowed(source, k) {
			kept[k] = clean(v)
		} else {
			dropped++
		}
	}
	return kept, dropped
}

func sortedKeys[V any](m map[string]V) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}
