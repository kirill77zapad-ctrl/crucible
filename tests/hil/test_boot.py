# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 David Behnke
"""The radio is up and the debug link works: version and features, screenshot geometry, no stalls, error replies."""
import struct
import time

import pytest

from rfoundry_hil import DebugLinkError, as_int
from rfoundry_debug import DETOUR, DMRIP, ST_BAD_ARG, VIEW_SECTIONS
from rfoundry_debug import PING, UNUSED_COMMAND, frame


# The section map is shared by released views 6, 7 and 8 (debuglink.md 3.7).
SUPPORTED_VIEW_VERSIONS = ("6", "7", "8")


@pytest.mark.feature("debuglink")
def test_version_and_features(radio):
    v = radio.version(fresh=True)
    assert v.get("proto") == "1"
    assert v.get("board"), "board name"
    assert v.get("git") and v["git"] != "unknown", "firmware built from a git tree"
    feats = radio.features()
    assert {"HOSTLINK", "DEBUGLINK"} <= feats, feats    # USB too on radios that have it (not the DM-32)
    assert "FM" in feats or "DMR" in feats


@pytest.mark.feature("debuglink")
def test_ping_latency(radio):
    times = [radio.ping() for _ in range(20)]
    assert max(times) < 0.15, f"slowest ping {max(times) * 1000:.0f} ms"


@pytest.mark.feature("debuglink")
def test_screenshot_geometry(radio, shots):
    w, h, bpp = (int(x) for x in radio.version()["display"].split("x"))
    if bpp == 4:
        bpp = 16        # a 16-color panel is sent as RGB565 (debuglink.md 3.3)
    info, data, stable = radio.screenshot()
    assert (info["width"], info["height"], info["bpp"]) == (w, h, bpp)
    stride = w * 2 if bpp == 16 else (w + 7) // 8
    assert len(data) == info["total"] == stride * h
    assert stable, "the screen kept changing during the capture"
    assert info.get("packed"), "the firmware sent only the RGB565 form, not the packed one (debuglink.md 3.3)"
    radio.save_screenshot(f"{shots}/boot.png")


@pytest.mark.feature("debuglink")
def test_no_stalls(radio):
    """The firmware clock advances with wall time, the link answers throughout, nothing timed out."""
    link0 = radio.view(["link"])
    t0, m0 = time.monotonic(), as_int(link0["uptime_ms"])
    for _ in range(10):
        radio.ping()
        time.sleep(0.2)
    link1 = radio.view(["link"])
    dt_fw = (as_int(link1["uptime_ms"]) - m0) / 1000
    dt = time.monotonic() - t0
    assert abs(dt_fw - dt) < 0.3, f"firmware clock {dt_fw:.2f} s vs wall {dt:.2f} s"
    assert link1["dl.timeouts"] == link0["dl.timeouts"], "partial frames timed out"
    assert link1["dl.bad_crc"] == link0["dl.bad_crc"]


@pytest.mark.feature("debuglink")
def test_view_sections(radio):
    v = radio.view()
    for k in ("view", "state", "rx_hz", "ch.name", "dmr.built", "hostlink", "ui.screen", "input.idle_ms"):
        assert k in v, k
    version = radio.version()["view"]
    assert v["view"] == version
    # View 8 (RadioFoundry's 7): bands moved from the core section to board.bands (debuglink.md 3.7)
    if int(version) >= 8:
        assert "bands" not in radio.core() and radio.link.view(["board"]).get("board.bands"), "board.bands"
    # Extra diagnostics can fill the core reply before the final serial key. The firmware marks a short reply.
    core = radio.core()
    assert core.get("view") == version and "state" in core and "rx_hz" in core, core
    if "truncated" in core:
        assert core["truncated"] == "1" and "serial" not in core, core
    else:
        assert "serial" in core, core


@pytest.mark.feature("debuglink")
def test_view_wire_map(radio):
    version = radio.version()["view"]
    assert version in SUPPORTED_VIEW_VERSIONS
    views = []
    for section, name in enumerate(VIEW_SECTIONS):
        _, nxt, view = radio.link.view_section(section)
        assert nxt == (section + 1 if section + 1 < len(VIEW_SECTIONS) else 0xFF)
        assert view["section"] == name, (section, view)
        views.append(view)
    with pytest.raises(DebugLinkError) as exc:
        radio.link.view_section(len(VIEW_SECTIONS))
    assert exc.value.status == ST_BAD_ARG
    assert views[0]["view"] == version

    for section, key in ((37, "p25t.built"), (46, "vprompt.built"), (47, "hsair.built")):
        assert views[section][key] in ("0", "1")
        if views[section][key] == "0":
            assert views[section] == {"section": VIEW_SECTIONS[section], key: "0"}
    if int(views[12].get("roam.sites", 0)) <= 16:
        assert views[49] == {"section": "roam_extra"}
    # VERSION can omit DEBUGLINK_DMRIP, so confirm the transport through its registered view and opcodes.
    if views[48]["dmrip.built"] == "0":
        assert views[48] == {"section": "dmrip", "dmrip.built": "0"}
        for cmd, status_op in ((DMRIP, 0), (DETOUR, 4)):
            with pytest.raises(DebugLinkError) as exc:
                radio.link.request(cmd, bytes([status_op]))
            assert exc.value.status == 1  # unknown command
    else:
        assert views[48]["dmrip.built"] == "1" and "dmrip.port" in views[48]
        radio.link.request(DMRIP, b"\x00")  # STATUS
        radio.link.request(DETOUR, b"\x04")  # STATUS


@pytest.mark.feature("debuglink")
def test_diag_has_clock_and_lines(radio):
    ms0, lines = radio.link.diag()
    assert len(lines) >= 2 and lines[0].startswith("radio ")
    time.sleep(0.5)
    ms1, _ = radio.link.diag()
    assert 300 < ms1 - ms0 < 1500


@pytest.mark.feature("debuglink")
def test_reset_counters_returns_clock(radio):
    t = radio.reset_counters()
    assert abs(t - as_int(radio.view(["link"])["uptime_ms"])) < 1000


@pytest.mark.feature("debuglink")
def test_log_readable(radio):
    dropped, text = radio.log()
    assert dropped >= 0
    assert all(line.split(" ", 1)[0].isdigit() for line in text.splitlines()), text[:200]


@pytest.mark.feature("debuglink")
def test_unknown_command_and_bad_crc(radio):
    with pytest.raises(DebugLinkError) as e:
        radio.link.request(UNUSED_COMMAND)
    assert e.value.status == 1
    # A frame with a broken CRC gets an error frame (command 0xFF, status 5)
    f = bytearray(frame(PING, 0x33, b"x"))
    f[-1] ^= 0xFF
    radio.link.s.write(bytes(f))
    r = radio.link._read_frame(time.monotonic() + 1.0)
    assert r is not None and r[0] == 0xFF and r[1] == 0x33 and r[2][0] == 5, r
    radio.ping()   # still fine afterwards


@pytest.mark.feature("debuglink")
def test_oversized_request_rejected(radio):
    hdr = bytes([0xA5, 0x5A, 0x01, 0x44]) + struct.pack("<H", 65)
    radio.link.s.write(hdr)
    r = radio.link._read_frame(time.monotonic() + 1.0)
    assert r is not None and r[0] == 0xFF and r[2][0] == 6, r
    radio.ping()
