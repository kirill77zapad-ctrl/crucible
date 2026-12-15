#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""split_duplex_bridge: two radios as one duplex MMDVM modem for MMDVMHost (Pi-Star, WPSD), the virtual duplex modem
of docs/spec/split-duplex.md 8. The TX half and the RX half are RadioFoundry radios with the split duplex extension
(" SPLIT1"), each on its own USB port. MMDVMHost reaches the bridge as a UDP modem ([Modem] Protocol=udp): a
serial port won't do, since MMDVMHost always sets RTS on its modem UART and no pty takes that ioctl.

    split_duplex_bridge.py --tx PORT --rx PORT [--mmdvm-ini FILE] [--freq-in MHZ --freq-out MHZ] [--cc N]
                           [--rf-level PCT] [--power-cap N] [--modem ADDR:PORT] [--host ADDR:PORT] [--verbose]
    split_duplex_bridge.py --self-test

MMDVMHost's [Modem] keys: Protocol=udp, ModemAddress and ModemPort are the bridge's --modem (127.0.0.1:3334),
LocalAddress and LocalPort are MMDVMHost's own, the bridge's --host (127.0.0.1:3335). The bridge takes datagrams
only from --host. An MMDVMHost older than its UDP modem (February 2021) can't use the bridge.

Start-up (8.1): both radios are set up and take their roles, the clocks are synced and the first epoch goes to the
RX half; until then MMDVMHost gets no answer, and only then does systemd hear READY=1, because MMDVMHost gives up
at once when its first open of the modem fails (tools/split-duplex/ orders MMDVMHost after it). The frequencies,
color code and RF level come from MMDVMHost's own file
(--mmdvm-ini, [Modem] or [Info] RXFrequency / TXFrequency / RFLevel, [DMR] ColorCode) or the options. MMDVMHost
then sends its own SET_FREQ and SET_CONFIG, which go to both radios.

While running, GET_VERSION and GET_STATUS are answered here (8.2, 8.3); SET_FREQ, SET_CONFIG and SET_MODE go to
both radios and are ACKed when both ACK; DMR frames, DMR_START, DMR_SHORTLC and DMR_ABORT go to the TX half at
once; the RX half's uplink goes up unchanged (8.4), held only while a new epoch is relayed after a retune (8.5),
except that a CSBK heard while the TX half is unkeyed gets the IDLE_RX mark a duplex board's idle receiver sets:
MMDVMHost keys the repeater only for a BS_Dwn_Act so marked.
Time sync runs every 1 s and the epoch every 2 s for the first 30 s, then every 10 s (6). If a radio stops
answering (3 s), loses its role or sends a malformed reply, the bridge unkeys the TX half and stops answering
MMDVMHost, which resets its modem after 2 s and opens it again every 5 s. Each restart asks the RX half first and
sends nothing else to the TX half until the RX half answers; the bridge answers MMDVMHost again once the pair is
back. A serial write that stalls 0.5 s fails its port; the loop sends systemd WATCHDOG=1 every second.

SEND_CWID goes to the TX half, which sends the ID inside its role when it is safe and ACKs, else NAKs 5; its
answer goes up. During the ID the TX half's slot clock stops (STATUS flag 08 clear) and its own TX flag and zero
space hold MMDVMHost back. The bridge holds the uplink while the clock is stopped and relays a new epoch when it runs
again, as after a retune (8.5): every time the TX half's slot clock restarts, for whatever reason.

SplitBridge, the core, has no threads, sleeps or I/O: frames and the clock go in, frames come out. The host test
(tests/host/sim/splitBridgeTest.py) runs it in virtual time against two simulated radios; main() runs it in real
time on the UDP socket and two serial ports (tests/host/sim/splitBridgeLive.py, opt-in, runs that against
simulated radios and MMDVMHost itself). Needs pyserial for the radios (python3-serial).
"""
import argparse
import collections
import configparser
import os
import select
import signal
import socket
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import split_duplex_host as sdh  # noqa: E402  (the frames, ClockSync, EpochRelay, VirtualStatus, the AT mask)

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "bench"))
from mmdvm_cmd import SEND_CWID  # noqa: E402
TIME_EVERY_US = 1_000_000
STATUS_EVERY_US = 100_000       # GET_STATUS to both (8.2: every 60-250 ms)
BUSY_EVERY_US = 250_000         # the RX half's STATUS block: inbound busy for the AT relay
DEAD_AFTER_US = 3_000_000       # no TIME reply for this long: the radio is gone (8.1 step 4)
REPLY_US = 500_000              # a radio's reply to a request
RESTART_US = 1_000_000          # from dead to the next start-up
CLOCK_HOLD_US = 190_000_000     # the TX half's slot clock stopped this long: the role's max_key (180 s, the bridge
                                # sends the default) cuts any ID before it, so the radio is stuck (split-duplex.md 8.7)
ROLE_WAIT_US = 2_000_000        # SET_ROLE result 2 is asked again for this long (3.2)
EPOCH_TRY_US = 10_000_000       # start-up: an epoch good enough to relay within this long
UPLINK = (sdh.DMR_DATA1, sdh.DMR_DATA2, sdh.DMR_LOST1, sdh.DMR_LOST2)
TO_TX = (sdh.DMR_START, sdh.DMR_SHORTLC, sdh.DMR_ABORT, SEND_CWID)
TO_BOTH = (sdh.SET_FREQ, sdh.SET_CONFIG, sdh.SET_MODE)
IDLE_RX, SYNC_DATA, DT_CSBK = 0x80, 0x40, 0x03     # an uplink frame's control byte (mmdvm-protocol.md 2.8)


class FrameReader:
    """MMDVM frames (E0 len cmd ...) out of a byte stream"""

    def __init__(self):
        self.buf = bytearray()

    def feed(self, data):
        self.buf += data
        out = []
        while True:
            while self.buf and self.buf[0] != sdh.FRAME_START:
                del self.buf[0]
            if len(self.buf) < 2:
                break
            n = self.buf[1]
            if n < 3:
                del self.buf[0]
                continue
            if len(self.buf) < n:
                break
            out.append(bytes(self.buf[:n]))
            del self.buf[:n]
        return out


def ack(cmd):
    return bytes([sdh.FRAME_START, 4, sdh.ACK, cmd])


def nak(cmd, reason):
    return bytes([sdh.FRAME_START, 5, sdh.NAK, cmd, reason])


class Req:
    """A task waits for a radio's reply: key as reply_key() gives it"""

    def __init__(self, dest, frame, key, timeout_us=REPLY_US):
        self.dest, self.frame, self.key, self.timeout_us = dest, frame, key, timeout_us


class Sleep:
    def __init__(self, us):
        self.us = us


class Fail(Exception):
    pass


def parse(fn, data, what):
    """A radio reply's payload through an sdh parser; a short or bad one is a Fail, not an exception out of the task"""
    try:
        return fn(bytes(data))
    except (ValueError, IndexError, struct.error) as e:
        raise Fail(f"{what}: bad reply ({len(data)} bytes: {e})") from None


def reply_key(f):
    """What a radio's frame answers: a key that Req names, or None"""
    cmd = f[2]
    if cmd == sdh.GET_VERSION:
        return ("ver",)
    if cmd in (sdh.ACK, sdh.NAK) and len(f) >= 4:
        return ("split", None) if cmd == sdh.NAK and f[3] == sdh.RFOUNDRY_SPLIT else ("ack", f[3])
    if cmd == sdh.RFOUNDRY_SPLIT and len(f) >= 5:
        if f[3] == sdh.SUB_TIME and len(f) >= 13:
            return ("time", bytes(f[5:13]))
        return ("split", f[3])
    return None


class SplitBridge:
    """The virtual duplex modem's logic (split-duplex.md 8). send(dest, frame): dest "up" (MMDVMHost), "tx" or "rx".
    Feed it from_up(bytes, now), from_radio(name, frame, now) and tick(now) at least every 10 ms; now in µs."""

    def __init__(self, send, fin_hz, fout_hz, level=255, cc=1, power_cap=0, log=None):
        self.send = send
        self.fin, self.fout, self.level, self.cc, self.power_cap = fin_hz, fout_hz, level, cc, power_cap
        self.log = log or (lambda msg: None)
        self.now = 0
        self.state = "idle"     # idle, starting, ready, dead, stopped
        self.up = FrameReader()
        self.tasks = []         # [generator, wake time or None]
        self.pending = {"tx": collections.defaultdict(collections.deque),
                        "rx": collections.defaultdict(collections.deque)}
        self.desc = {"tx": b"", "rx": b""}
        self.times = {}         # TIME token -> (radio, t1)
        self.token = 0
        self.counts = collections.Counter()
        self._reset()

    def _reset(self):
        self.sync = {"tx": sdh.ClockSync(), "rx": sdh.ClockSync()}
        self.relay = sdh.EpochRelay()
        self.last_time = {"tx": self.now, "rx": self.now}
        self.st = {"tx": None, "rx": None}       # last GET_STATUS reply
        self.split_st = {"tx": None, "rx": None}  # last STATUS block
        self.space = [0, 0]
        self.vstate = 0         # upstream's last SET_MODE
        self.open_calls = set()
        self.rx_busy = 0
        self.at_sent = None
        self.hold_uplink = False
        self.retunes = 0        # retune epoch tasks running: the uplink is held while any is
        self.tx_clock = None    # the TX half's slot clock running (STATUS flag 08), once ready; None: not seen yet
        self.clock_down = False     # it stopped (a CW ID): the uplink is held until it runs and a new epoch is out
        self.clock_down_at = 0
        self.ready_at = None
        self.next = {"time": 0, "status": 0, "busy": 0, "epoch": 0, "restart": None}
        self.epoch_task = False

    # ── entry points ──

    def start(self, now):
        self.now = now
        self.state = "starting"
        self._spawn(self._startup())

    @property
    def ready(self):
        return self.state == "ready"

    def from_up(self, data, now):
        """One datagram from MMDVMHost: it sends each frame whole, so a datagram starts a frame and a broken one
        doesn't spoil the next"""
        self.now = now
        self.up = FrameReader()
        for f in self.up.feed(data):
            if self.ready:
                self._upstream(f)
            else:
                self.counts["up_ignored"] += 1      # silent until ready: MMDVMHost retries

    def from_radio(self, name, f, now):
        self.now = now
        cmd = f[2]
        if name == "rx" and cmd in UPLINK:
            self._uplink(f)
            return
        if cmd == sdh.GET_STATUS:
            self.st[name] = f
            if name == "tx" and len(f) >= 9:
                self.space = [f[7], f[8]]
        if cmd == sdh.RFOUNDRY_SPLIT and len(f) >= 5:
            if f[3] == sdh.SUB_STATUS and f[4] == 0 and len(f) >= 5 + 32:
                self.split_st[name] = sdh.parse_status(f[5:])
                if name == "rx":
                    self.rx_busy = self.split_st[name]["inbound_busy"]
                    self._send_at()     # inbound busy reaches the TX half within one RX poll (250 ms)
                elif self.ready:
                    self._tx_clock(bool(self.split_st[name]["flags"] & sdh.FLAG_CLOCK))
            elif f[3] == sdh.SUB_TIME and f[4] == 0 and len(f) >= 21:
                tok = bytes(f[5:13])
                if tok in self.times:
                    rn, t1 = self.times.pop(tok)
                    t_rx, t_tx = struct.unpack_from("<II", f, 13)
                    self.sync[rn].add(t1, now, t_rx, t_tx)
                    self.last_time[rn] = now
        key = reply_key(f)
        if key == ("split", None):
            # A NAK of the vendor command doesn't say which sub it refuses: it answers the oldest one waiting
            waiting = [(q[0][1], k) for k, q in self.pending[name].items() if k[0] == "split" and q]
            key = min(waiting)[1] if waiting else None
        q = self.pending[name].get(key) if key is not None else None
        if q:
            task, _ = q.popleft()
            self._resume(task, f)
        elif name == "tx" and cmd in (sdh.ACK, sdh.NAK) and len(f) >= 4 and self.ready and \
                f[3] in (sdh.DMR_DATA1, sdh.DMR_DATA2):
            self.send("up", f)      # TX's NAK of a frame from upstream (buffer full, cool-down): MMDVMHost logs it

    def tick(self, now):
        self.now = now
        expired = []
        for name in ("tx", "rx"):
            for q in self.pending[name].values():
                while q and q[0][1] <= now:
                    expired.append(q.popleft()[0])
        for task in expired:
            self._resume(task, None)
        for t in list(self.tasks):
            if t[1] is not None and t[1] <= now:
                t[1] = None
                self._step(t, None)
        if self.state == "dead" and self.next["restart"] is not None and now >= self.next["restart"]:
            self.next["restart"] = None
            self.log("restarting the pair")
            self.start(now)
        if not self.ready:
            return
        if self.clock_down and now - self.clock_down_at > CLOCK_HOLD_US:
            self._die(f"tx: slot clock stopped for {CLOCK_HOLD_US // 1_000_000} s")
            return
        for name in ("tx", "rx"):
            if now - self.last_time[name] > DEAD_AFTER_US:
                self._die(f"{name}: no TIME reply for {DEAD_AFTER_US // 1_000_000} s")
                return
            st = self.split_st[name]
            want = sdh.ROLE_TX if name == "tx" else sdh.ROLE_RX
            if st is not None and st["role"] != want:
                self._die(f"{name}: role {sdh.ROLE_NAMES.get(st['role'], st['role'])}, not {sdh.ROLE_NAMES[want]}")
                return
        if now >= self.next["time"]:
            self.next["time"] = now + TIME_EVERY_US
            for name in ("tx", "rx"):
                self._time(name)
                self.send(name, sdh.split_frame(sdh.SUB_STATUS))
            self._send_at(force=True)       # the TX half drops a mask older than 2 s
        if now >= self.next["status"]:
            self.next["status"] = now + STATUS_EVERY_US
            self.send("tx", sdh.frame(sdh.GET_STATUS))
            self.send("rx", sdh.frame(sdh.GET_STATUS))
        if now >= self.next["busy"]:
            self.next["busy"] = now + BUSY_EVERY_US
            self.send("rx", sdh.split_frame(sdh.SUB_STATUS))
            if self.clock_down:     # its return is seen within 250 ms, not at the next 1 s poll
                self.send("tx", sdh.split_frame(sdh.SUB_STATUS))
        if now >= self.next["epoch"] and not self.epoch_task:
            self.next["epoch"] = now + (2_000_000 if now - self.ready_at < 30_000_000 else 10_000_000)
            self._spawn(self._epoch_once())

    # ── tasks: generators that yield Req (resumed with the reply frame, or None after the timeout) or Sleep ──

    def _spawn(self, gen):
        t = [gen, None]
        self.tasks.append(t)
        self._step(t, None)

    def _resume(self, task, value):
        if task in self.tasks:
            self._step(task, value)

    def _step(self, t, value):
        try:
            y = t[0].send(value)
        except StopIteration:
            self.tasks.remove(t)
            return
        except Fail as e:
            self.tasks.remove(t)
            self._die(str(e))
            return
        except (IndexError, ValueError, struct.error) as e:    # a malformed reply: the pair restarts, the bridge stays
            self.tasks.remove(t)
            self._die(f"bad reply from a radio ({type(e).__name__}: {e})")
            return
        if isinstance(y, Sleep):
            t[1] = self.now + y.us
        else:
            if y.frame:     # empty: the frame went already (a TIME request)
                self.send(y.dest, y.frame)
            self.pending[y.dest][y.key].append((t, self.now + y.timeout_us))

    def stop(self, now):
        """A clean stop (systemctl stop, Ctrl-C): unkey the TX half and give both radios back their normal role, so
        neither waits out its host silence or a lease. Nothing is asked: the replies would come after the exit"""
        self.now = now
        if self.state != "stopped":
            self.log("stopping: TX unkeyed, both radios back to normal")
        self.send("tx", sdh.frame(sdh.DMR_START, b"\x00"))
        self.send("tx", sdh.frame(sdh.SET_MODE, b"\x00"))
        for name in ("tx", "rx"):
            self.send(name, sdh.split_frame(sdh.SUB_SET_ROLE, sdh.role_payload(sdh.ROLE_NORMAL)))
        for t in self.tasks:
            t[0].close()
        self.tasks = []
        for name in ("tx", "rx"):
            self.pending[name].clear()
        self.times.clear()
        self._reset()
        self.next["restart"] = None
        self.state = "stopped"

    def _die(self, why):
        if self.state in ("dead", "stopped"):
            return
        self.log(f"pair down: {why}; MMDVMHost gets no answer until it is back")
        self.counts["dead"] += 1
        self.state = "dead"
        # MMDVMHost's own unkey can't reach the TX half now (upstream is ignored), and the TX half unkeys by itself
        # only after 2 s without a host frame: unkey it here, so it doesn't send idle bursts until its max_key
        self.send("tx", sdh.frame(sdh.DMR_START, b"\x00"))
        self.send("tx", sdh.frame(sdh.SET_MODE, b"\x00"))
        for t in self.tasks:
            t[0].close()
        self.tasks = []
        for name in ("tx", "rx"):
            self.pending[name].clear()
        self.times.clear()
        self._reset()
        self.next["restart"] = self.now + RESTART_US

    def _ask(self, dest, f, key, what):
        r = yield Req(dest, f, key)
        if r is None:
            raise Fail(f"{dest}: no reply to {what}")
        return r

    def _startup(self):
        # The RX half first: while it doesn't answer, nothing goes to the TX half, whose host-silence unkey (2 s) the
        # set-up frames would otherwise keep resetting on every restart
        for name, role in (("rx", sdh.ROLE_RX), ("tx", sdh.ROLE_TX)):
            v = yield from self._ask(name, sdh.frame(sdh.GET_VERSION), ("ver",), "GET_VERSION")
            if not sdh.SUFFIX_RE.search(v[4:]):
                raise Fail(f"{name}: no SPLIT suffix in {bytes(v[4:])!r}: not a split duplex firmware")
            self.desc[name] = bytes(v[4:])
            for cmd, p in ((sdh.SET_FREQ, sdh.freq_payload(self.fin, self.fout, self.level)),
                           (sdh.SET_CONFIG, sdh.config_payload(self.cc)), (sdh.SET_MODE, b"\x02")):
                r = yield from self._ask(name, sdh.frame(cmd, p), ("ack", cmd), f"command 0x{cmd:02X}")
                if r[2] == sdh.NAK:
                    raise Fail(f"{name}: command 0x{cmd:02X} NAK {r[4] if len(r) > 4 else '?'}")
            r = yield from self._ask(name, sdh.split_frame(sdh.SUB_INFO), ("split", sdh.SUB_INFO), "INFO")
            if r[2] == sdh.NAK or r[4] != 0 or not (parse(sdh.parse_info, r[5:], f"{name}: INFO")["offered"]
                                                    >> (role - 1)) & 1:
                raise Fail(f"{name}: the {sdh.ROLE_NAMES[role]} role is not offered")
            end = self.now + ROLE_WAIT_US
            while True:
                r = yield from self._ask(name, sdh.split_frame(sdh.SUB_SET_ROLE, sdh.role_payload(
                    role, power_cap=self.power_cap if role == sdh.ROLE_TX else 0)), ("split", sdh.SUB_SET_ROLE),
                    "SET_ROLE")
                if r[2] != sdh.NAK and r[4] == 2 and self.now < end:
                    yield Sleep(50_000)     # still taking the modem (3.2)
                    continue
                break
            if r[2] == sdh.NAK or r[4] != 0:
                raise Fail(f"{name}: SET_ROLE {sdh.ROLE_NAMES[role]}: "
                           f"{sdh.RESULTS.get(r[4], r[4]) if r[2] != sdh.NAK else 'NAK'}")
            self.log(f"{name}: {self.desc[name].decode('ascii', 'replace')}, role {sdh.ROLE_NAMES[role]}")
        for _ in range(8):
            yield from self._time_both()
            yield Sleep(20_000)
        end = self.now + EPOCH_TRY_US
        while not (yield from self._relay_epoch()):
            if self.now >= end:
                raise Fail(f"no epoch good enough to relay in {EPOCH_TRY_US // 1_000_000} s "
                           f"(bound {(self.sync['tx'].bound_us() + self.sync['rx'].bound_us()) / 1000:.1f} ms)")
            yield from self._time_both()
            yield Sleep(200_000)
        self.state = "ready"
        self.ready_at = self.now
        self.last_time = {"tx": self.now, "rx": self.now}
        self.next.update(time=self.now + TIME_EVERY_US, status=self.now, busy=self.now,
                         epoch=self.now + 2_000_000)
        self.counts["ready"] += 1
        self.log("pair ready: answering MMDVMHost")

    def _time(self, name):
        """A TIME request; its reply goes to the clock fit in from_radio"""
        self.token += 1
        tok = struct.pack("<Q", self.token)
        self.times[tok] = (name, self.now)
        self.send(name, sdh.split_frame(sdh.SUB_TIME, tok))
        return tok

    def _time_both(self):
        for name in ("tx", "rx"):
            tok = self._time(name)
            yield Req(name, b"", ("time", tok))     # the frame went in _time; wait for its reply

    def _relay_epoch(self):
        """GET_EPOCH from TX, carried into the RX clock, SET_EPOCH when EpochRelay agrees; True if it went"""
        r = yield Req("tx", sdh.split_frame(sdh.SUB_GET_EPOCH), ("split", sdh.SUB_GET_EPOCH))
        if r is None or r[2] == sdh.NAK or r[4] != 0 or not (self.sync["tx"].ready() and self.sync["rx"].ready()):
            return False
        ep = parse(sdh.parse_epoch, r[5:], "tx: GET_EPOCH")
        t_rx, period = sdh.epoch_for_rx(self.sync["tx"], self.sync["rx"], ep, self.now)
        bound = self.sync["tx"].bound_us() + self.sync["rx"].bound_us()
        if not self.relay.decide(t_rx, period, bound, h=self.now, epoch=ep):
            return False
        r = yield Req("rx", sdh.split_frame(sdh.SUB_SET_EPOCH, sdh.epoch_payload(t_rx, period)),
                      ("split", sdh.SUB_SET_EPOCH))
        ok = r is not None and r[2] != sdh.NAK and r[4] == 0
        self.counts["epochs"] += ok
        return ok

    def _epoch_once(self):
        self.epoch_task = True
        try:
            yield from self._relay_epoch()
        finally:
            self.epoch_task = False

    def _retune_epoch(self):
        """After a retune the TX half's slot clock restarts (8.5): a new epoch before the uplink goes on"""
        self.retunes += 1
        self.hold_uplink = True
        self.relay = sdh.EpochRelay()       # the old epoch no longer holds: nothing to agree with
        end = self.now + 2_000_000
        try:
            while not (yield from self._relay_epoch()):
                if self.now >= end:
                    raise Fail("no epoch after the retune")
                yield Sleep(100_000)
            # GET_EPOCH answered, so the clock runs: this epoch covers a stop seen during the retune, and the next
            # STATUS that sees it running must not relay a second one
            self.clock_down = False
        finally:
            self.retunes -= 1
            self.hold_uplink = self.retunes > 0

    def _clock_stopped(self, why):
        if not self.clock_down:
            self.clock_down = True
            self.clock_down_at = self.now
            self.counts["clock_stops"] += 1
            self.next["busy"] = self.now        # the TX STATUS every 250 ms from now, not at the next 1 s poll
            self.log(f"tx: slot clock stopped ({why}): uplink held")

    def _tx_clock(self, running):
        """The TX half's slot clock stops for a CW ID (and a retune): hold the uplink, and when it runs again relay a
        new epoch before the uplink goes on, unless a retune's task is already doing that. The SEND_CWID ACK marks it
        stopped too, so a clock that stops and runs again between two polls still gets its epoch"""
        if not running and self.tx_clock is not False:
            self._clock_stopped("CW ID")
        elif running and self.clock_down:
            self.clock_down = False
            self.log("tx: slot clock running again: a new epoch")
            if not self.retunes:
                self._spawn(self._retune_epoch())
        self.tx_clock = running

    def _both(self, f):
        """An upstream command to both halves; one answer up when both have answered"""
        cmd = f[2]
        rs = []
        for name in ("tx", "rx"):
            r = yield Req(name, f, ("ack", cmd))
            if r is None:
                self.log(f"{name}: no reply to command 0x{cmd:02X} from MMDVMHost")
                return      # no answer up: MMDVMHost treats it as the failure it is
            rs.append(r)
        bad = [r for r in rs if r[2] == sdh.NAK]
        self.send("up", bad[0] if bad else ack(cmd))
        if cmd == sdh.SET_FREQ and not bad:
            self._spawn(self._retune_epoch())

    def _to_tx(self, f):
        r = yield Req("tx", f, ("ack", f[2]))
        if r is not None:
            if f[2] == SEND_CWID and r[2] == sdh.ACK:
                self._clock_stopped("CW ID ACKed")      # the ID starts at the ACK (split-duplex.md 4.1)
            self.send("up", r)

    # ── upstream ──

    def _upstream(self, f):
        cmd = f[2]
        self.counts[f"up_{cmd:02X}"] += 1
        if cmd == sdh.GET_VERSION:
            self.send("up", sdh.frame(sdh.GET_VERSION, b"\x01" + self.desc["tx"] + b" PAIR"))
        elif cmd == sdh.GET_STATUS:
            vs = sdh.VirtualStatus()
            vs.state = self.vstate
            tx = bytearray(self.st["tx"] or bytes(9))
            if len(tx) >= 9:
                tx[7], tx[8] = self.space
            vs.tx, vs.rx = bytes(tx), self.st["rx"]
            self.send("up", vs.reply())
        elif cmd in TO_BOTH:
            if cmd == sdh.SET_MODE and len(f) >= 4:
                self.vstate = f[3]
            self._spawn(self._both(f))
        elif cmd in (sdh.DMR_DATA1, sdh.DMR_DATA2):
            i = 0 if cmd == sdh.DMR_DATA1 else 1
            self.space[i] = max(0, self.space[i] - 1)       # as MMDVMHost counts between status polls
            self.send("tx", f)
        elif cmd in TO_TX:
            self._spawn(self._to_tx(f))
        else:
            self.send("up", nak(cmd, 2))

    # ── the RX half's uplink and the AT relay (8.4) ──

    def _mask(self):
        return self.rx_busy | (1 if 1 in self.open_calls else 0) | (2 if 2 in self.open_calls else 0)

    def _send_at(self, force=False):
        m = self._mask()
        if self.ready and (force or m != self.at_sent):
            self.at_sent = m
            self.send("tx", sdh.split_frame(sdh.SUB_SET_AT, bytes([m])))

    def tx_keyed(self):
        st = self.st["tx"]
        return st is not None and len(st) > 5 and (st[5] & 0x01) != 0

    def _uplink(self, f):
        sdh.busy_mask_from_uplink(self.open_calls, f[2], f[3] if len(f) > 3 else 0)
        self._send_at()
        if f[2] in (sdh.DMR_DATA1, sdh.DMR_DATA2) and len(f) > 3 and (f[3] & 0x4F) == SYNC_DATA | DT_CSBK and \
                not self.tx_keyed():
            # A duplex MMDVM board hears only CSBKs while its transmitter is idle (its idle receiver), and marks them
            # IDLE_RX; MMDVMHost keys the repeater only for such a BS_Dwn_Act. The RX half hears everything and marks
            # nothing, so the mark is set here
            f = f[:3] + bytes([f[3] | IDLE_RX]) + f[4:]
        if self.ready and not (self.hold_uplink or self.clock_down):
            self.send("up", f)
            self.counts["uplink"] += 1
        else:
            self.counts["uplink_held"] += 1


# ── configuration ──

def rf_level_byte(pct):
    """MMDVMHost's SET_FREQ level byte for RFLevel pct: (unsigned char)(pct * 2.55F + 0.5F), in float32"""
    f32 = lambda x: struct.unpack("<f", struct.pack("<f", x))[0]     # noqa: E731
    return int(f32(f32(f32(pct) * f32(2.55)) + 0.5))


def read_ini(path):
    """(rx Hz, tx Hz, RF level 0-255, color code) from MMDVMHost's file; None for what it lacks"""
    cp = configparser.ConfigParser(strict=False, interpolation=None, inline_comment_prefixes=None)
    with open(path, encoding="utf-8", errors="replace") as f:
        cp.read_file(f)

    def get(key, sections):
        for s in sections:
            if cp.has_option(s, key) and cp.get(s, key).strip():
                return cp.get(s, key).strip()
        return None
    rx, tx = get("RXFrequency", ("Modem", "Info")), get("TXFrequency", ("Modem", "Info"))
    lvl, cc = get("RFLevel", ("Modem",)), get("ColorCode", ("DMR",))
    return (int(rx) if rx else None, int(tx) if tx else None,
            rf_level_byte(float(lvl)) if lvl else None, int(cc) if cc else None)


# ── the real-time runner: a UDP socket for MMDVMHost, two serial ports ──

def addr(text, default_port):
    """"host:port", "host" or ":port" as a resolved (IPv4 address, port): MMDVMHost's source address is compared
    with it, so "localhost" must become 127.0.0.1"""
    host, sep, port = text.rpartition(":")
    if not sep:
        host, port = text, ""
    return socket.gethostbyname(host or "127.0.0.1"), int(port) if port else default_port


class Udp:
    """The modem port MMDVMHost reaches: a UDP socket bound at modem, sending to MMDVMHost at host and taking
    datagrams from there only (MMDVMHost's CUDPController does the same the other way)"""

    def __init__(self, modem, host):
        self.host = host
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(modem)
        self.sock.setblocking(False)
        self.dropped = 0

    def fileno(self):
        return self.sock.fileno()

    def read(self):
        """The datagrams waiting from MMDVMHost, each whole"""
        out = []
        for _ in range(64):     # bounded: the loop's other work goes on under a flood
            try:
                data, src = self.sock.recvfrom(4096)
            except (BlockingIOError, InterruptedError):
                break
            except OSError:     # an ICMP error from an earlier send (MMDVMHost not running): reported once
                break
            if src == self.host:
                out.append(data)
            else:
                self.dropped += 1
        return out

    def write(self, f):
        try:
            self.sock.sendto(f, self.host)
        except OSError:
            pass        # MMDVMHost not running: dropped, as on a modem with no host

    def close(self):
        self.sock.close()


def sd_notify(msg):
    path = os.environ.get("NOTIFY_SOCKET")
    if not path:
        return
    if path.startswith("@"):
        path = "\0" + path[1:]
    with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as s:
        try:
            s.connect(path)
            s.send(msg.encode())
        except OSError:
            pass


class Port:
    """A radio's serial port, reopened after an error"""

    def __init__(self, name, path, log):
        self.name, self.path, self.log = name, path, log
        self.ser = None
        self.reader = FrameReader()
        self.retry = 0.0

    def open(self):
        import serial
        if self.ser is not None or time.monotonic() < self.retry:
            return
        try:
            # A write that can't finish in 0.5 s (a stalled USB endpoint) is a failed port, not a frozen loop
            self.ser = serial.serial_for_url(self.path, 115200, timeout=0, write_timeout=0.5)
            try:
                self.ser.set_low_latency_mode(True)
            except (AttributeError, NotImplementedError, OSError, ValueError):
                pass
            self.reader = FrameReader()
        except Exception as e:      # noqa: BLE001 (serial's errors vary by platform)
            self.log(f"{self.name}: {self.path}: {e}")
            self.retry = time.monotonic() + 1.0

    def fail(self, e):
        self.log(f"{self.name}: {e}")
        try:
            self.ser.close()
        except Exception:     # noqa: BLE001
            pass
        self.ser = None
        self.retry = time.monotonic() + 1.0

    def write(self, f):
        if self.ser is None:
            return
        try:
            self.ser.write(f)
        except Exception as e:      # noqa: BLE001 (SerialTimeoutException included: the port is closed, reopened)
            self.fail(e)

    def read(self):
        try:
            return self.reader.feed(self.ser.read(self.ser.in_waiting or 1))
        except Exception as e:      # noqa: BLE001
            self.fail(e)
            return []


def run(a):
    def log(msg):
        print(f"{time.strftime('%H:%M:%S')} {msg}", flush=True)

    fin, fout, level, cc = (None,) * 4
    if a.mmdvm_ini:
        fin, fout, level, cc = read_ini(a.mmdvm_ini)
    fin = int(round(a.freq_in * 1e6)) if a.freq_in else fin
    fout = int(round(a.freq_out * 1e6)) if a.freq_out else fout
    level = rf_level_byte(a.rf_level) if a.rf_level is not None else (level if level is not None else 255)
    cc = a.cc if a.cc is not None else (cc if cc is not None else 1)
    if not fin or not fout:
        sys.exit("split_duplex_bridge: the repeater's frequencies: --mmdvm-ini, or --freq-in and --freq-out")
    ports = {"tx": Port("tx", a.tx, log), "rx": Port("rx", a.rx, log)}
    modem, host = addr(a.modem, 3334), addr(a.host, 3335)
    up = Udp(modem, host)

    def send(dest, f):
        if a.verbose:
            log(f"-> {dest} {f.hex()}")
        if dest == "up":
            up.write(f)
        else:
            ports[dest].write(f)
    b = SplitBridge(send, fin, fout, level, cc, a.power_cap, log)
    log(f"TX {fout / 1e6:.4f} MHz, RX {fin / 1e6:.4f} MHz, color code {cc}, RF level {level}/255")
    stop = []
    for sig in (signal.SIGTERM, signal.SIGHUP):     # systemctl stop; a closed terminal
        signal.signal(sig, lambda *_: stop.append(1))
    notified = False
    next_watchdog = 0
    try:
        for p in ports.values():
            p.open()
        b.start(time.monotonic_ns() // 1000)
        while not stop:
            for p in ports.values():
                p.open()
            fds = [p.ser.fileno() for p in ports.values() if p.ser is not None] + [up.fileno()]
            try:
                rd, _, _ = select.select(fds, [], [], 0.01)
            except InterruptedError:
                rd = []
            now = time.monotonic_ns() // 1000
            for name, p in ports.items():
                if p.ser is not None and p.ser.fileno() in rd:
                    for f in p.read():
                        if a.verbose:
                            log(f"<- {name} {f.hex()}")
                        b.from_radio(name, f, now)
            if up.fileno() in rd:
                for data in up.read():
                    if a.verbose:
                        log(f"<- up {data.hex()}")
                    b.from_up(data, now)
            b.tick(now)
            if now >= next_watchdog:
                next_watchdog = now + 1_000_000
                sd_notify("WATCHDOG=1")     # the unit's WatchdogSec: a frozen loop is restarted
            if b.ready and not notified:
                notified = True
                log(f"MMDVMHost's modem: Protocol=udp, ModemAddress={modem[0]}, ModemPort={modem[1]}, "
                    f"LocalAddress={host[0]}, LocalPort={host[1]}")
                sd_notify("READY=1")
    except KeyboardInterrupt:
        pass
    finally:
        shutdown(b, up, time.monotonic_ns() // 1000, log)
    return 0


def shutdown(b, up, now, log):
    """run()'s exit: the clean stop, then the socket closed whatever the stop did. No flush of the ports: a tcdrain
    has no timeout and would hang the exit on a stalled USB endpoint; each write is already bounded by write_timeout"""
    try:
        b.stop(now)
    except Exception as e:      # noqa: BLE001 (the exit must go on)
        log(f"stop: {type(e).__name__} {e}")
    finally:
        up.close()


# ── self-test: the parts that need no radio (tests/host/sim/splitBridgeTest.py runs the pair) ──

def self_test():
    import tempfile
    bad = []

    def check(cond, what):
        if not cond:
            bad.append(what)
    r = FrameReader()
    v = sdh.frame(sdh.GET_VERSION)
    out = r.feed(b"\x00\x11" + v[:2]) + r.feed(v[2:] + sdh.frame(sdh.GET_STATUS))
    check(out == [v, sdh.frame(sdh.GET_STATUS)], f"framing: split and junk ({out})")
    check(r.feed(b"\xE0\x01\xE0\x03\x01") == [sdh.frame(sdh.GET_STATUS)], "framing: a bad length skipped")
    check(reply_key(ack(sdh.SET_FREQ)) == ("ack", sdh.SET_FREQ), "key: ACK")
    check(reply_key(nak(sdh.RFOUNDRY_SPLIT, 1)) == ("split", None), "key: 0xD6 NAKed")
    check(reply_key(sdh.split_frame(sdh.SUB_TIME, b"\x00" + bytes(range(8)) + bytes(8))) == ("time", bytes(range(8))),
          "key: TIME token")
    with tempfile.TemporaryDirectory() as tmp:
        p = os.path.join(tmp, "MMDVM.ini")
        with open(p, "w") as f:
            f.write("[General]\nDuplex=1\n[Info]\nRXFrequency=438800000\nTXFrequency=433800000\n[Modem]\n"
                    "# a comment\nRFLevel=50\n[DMR]\nEnable=1\nColorCode=3\n")
        # 50 % is 128 as MMDVMHost sends it: 50 x 2.55F is 127.5 in float32 (in double, 127.49999, so 127)
        check(read_ini(p) == (438800000, 433800000, 128, 3), f"ini: Pi-Star's [Info] ({read_ini(p)})")
        with open(p, "w") as f:
            f.write("[Modem]\nRXFrequency=145000000\nTXFrequency=145600000\n[DMR]\nColorCode=1\n")
        check(read_ini(p) == (145000000, 145600000, None, 1), f"ini: MMDVMHost's [Modem] ({read_ini(p)})")
    # Before the pair is ready, MMDVMHost gets nothing back
    sent = []
    b = SplitBridge(lambda d, f: sent.append((d, f)), 438_800_000, 433_800_000)
    b.start(0)
    b.from_up(sdh.frame(sdh.GET_VERSION), 1000)
    check(not [f for d, f in sent if d == "up"] and sent == [("rx", sdh.frame(sdh.GET_VERSION))],
          f"not ready: silent upstream, the RX half asked first and nothing to the TX half ({sent[:2]})")
    # No reply from the RX half: down, the TX half unkeyed, then a new start-up a second later that again asks only
    # the RX half (the TX half's host-silence unkey isn't reset)
    b.tick(REPLY_US + 1000)
    unkey = [("tx", sdh.frame(sdh.DMR_START, b"\x00")), ("tx", sdh.frame(sdh.SET_MODE, b"\x00"))]
    check(b.state == "dead" and sent[1:] == unkey, f"no reply: dead, the TX half unkeyed ({b.state}, {sent[1:]})")
    b.tick(REPLY_US + 1000 + RESTART_US)
    check(b.state == "starting" and sent[3:] == [("rx", sdh.frame(sdh.GET_VERSION))],
          f"dead: started again, the RX half only ({sent[3:]})")

    def to_info(b, info_payload):
        """A start-up driven as far as the RX half's INFO reply"""
        b.start(0)
        b.from_radio("rx", sdh.frame(sdh.GET_VERSION, b"\x01RadioFoundry Test SPLIT1"), 10)
        for cmd in (sdh.SET_FREQ, sdh.SET_CONFIG, sdh.SET_MODE):
            b.from_radio("rx", ack(cmd), 20)
        b.from_radio("rx", sdh.split_frame(sdh.SUB_INFO, b"\x00" + info_payload), 30)
    # A short INFO reply: the pair goes down and starts again; the process doesn't crash
    sent.clear()
    b = SplitBridge(lambda d, f: sent.append((d, f)), 438_800_000, 433_800_000)
    try:
        to_info(b, b"\x01")
        check(b.state == "dead" and ("tx", sdh.frame(sdh.DMR_START, b"\x00")) in sent, f"short INFO: dead ({b.state})")
    except Exception as e:      # noqa: BLE001
        check(False, f"short INFO: {type(e).__name__} {e}")
    # A NAK of the vendor command answers the request waiting (here SET_ROLE): a clean failure, not a timeout
    sent.clear()
    logs = []
    b = SplitBridge(lambda d, f: sent.append((d, f)), 438_800_000, 433_800_000, log=logs.append)
    to_info(b, bytes([1, 0x02]) + bytes(14))
    b.from_radio("rx", nak(sdh.RFOUNDRY_SPLIT, 1), 40)
    check(b.state == "dead" and any("SET_ROLE" in m and "NAK" in m for m in logs),
          f"0xD6 NAK: answers SET_ROLE ({b.state}, {logs[-1:]})")
    # A clean stop mid start-up: the TX half unkeyed, both radios told ROLE_NORMAL, no task left, no restart later
    sent.clear()
    b = SplitBridge(lambda d, f: sent.append((d, f)), 438_800_000, 433_800_000)
    to_info(b, bytes([1, 0x02]) + bytes(14))
    b.stop(50)
    normal = sdh.split_frame(sdh.SUB_SET_ROLE, sdh.role_payload(sdh.ROLE_NORMAL))
    check(b.state == "stopped" and not b.tasks and ("tx", sdh.frame(sdh.DMR_START, b"\x00")) in sent
          and ("tx", normal) in sent and ("rx", normal) in sent, f"stop: unkey and normal roles ({b.state}, {sent[-4:]})")
    sent.clear()
    b.tick(50 + 10 * RESTART_US)
    check(b.state == "stopped" and not sent, f"stop: no restart after it ({b.state}, {sent})")
    # A short GET_EPOCH reply: down, no crash

    class Ready:
        def ready(self):
            return True
    sent.clear()
    b = SplitBridge(lambda d, f: sent.append((d, f)), 438_800_000, 433_800_000)
    b.state, b.ready_at = "ready", 0
    b.sync = {"tx": Ready(), "rx": Ready()}
    b._spawn(b._epoch_once())
    try:
        b.from_radio("tx", sdh.split_frame(sdh.SUB_GET_EPOCH, b"\x00\x01\x02"), 10)
        check(b.state == "dead", f"short GET_EPOCH: dead ({b.state})")
    except Exception as e:      # noqa: BLE001
        check(False, f"short GET_EPOCH: {type(e).__name__} {e}")
    # Two retunes at once: the uplink stays held until the last one's epoch is sent
    b = SplitBridge(lambda d, f: None, 438_800_000, 433_800_000)
    b.state, b.ready_at = "ready", 0
    b._spawn(b._retune_epoch())
    b._spawn(b._retune_epoch())
    b.from_radio("tx", nak(sdh.RFOUNDRY_SPLIT, 1), 10)       # the first one's GET_EPOCH refused: it tries again
    b.tasks[0][0].close()                                    # the first one ends
    check(b.hold_uplink and b.retunes == 1, f"retunes: held while one runs ({b.hold_uplink}, {b.retunes})")
    # Addresses: resolved, so MMDVMHost's source compares equal
    check(addr("localhost:3335", 1) == ("127.0.0.1", 3335) and addr(":3334", 1) == ("127.0.0.1", 3334) and
          addr("127.0.0.1", 3335) == ("127.0.0.1", 3335), "addresses: localhost, port only, host only")
    # Ready: the virtual status counts the TX half's space down per frame forwarded until its next status (8.3)
    sent.clear()
    b = SplitBridge(lambda d, f: sent.append((d, f)), 438_800_000, 433_800_000)
    b.state, b.ready_at = "ready", 0
    b.from_radio("tx", sdh.frame(sdh.GET_STATUS, bytes([2, 2, 1, 0, 10, 12, 0, 0, 0, 0])), 0)
    b.from_up(sdh.frame(sdh.DMR_DATA1, bytes(34)) * 2 + sdh.frame(sdh.GET_STATUS), 10)
    st = [f for d, f in sent if d == "up" and f[2] == sdh.GET_STATUS]
    check(st and st[-1][7] == 8 and st[-1][8] == 12 and st[-1][5] & 0x01,
          f"status: space counted down, TX flag ({st and st[-1].hex()})")
    check([f for d, f in sent if d == "tx"] == [sdh.frame(sdh.DMR_DATA1, bytes(34))] * 2, "DMR_DATA1 to the TX half")
    # A CW ID: SEND_CWID goes to the TX half and its NAK comes up; while its slot clock is stopped the uplink is
    # held, and when it runs again a new epoch goes out before the uplink does
    sent.clear()
    b = SplitBridge(lambda d, f: sent.append((d, f)), 438_800_000, 433_800_000)
    b.state, b.ready_at = "ready", 0
    b.sync = {"tx": Ready(), "rx": Ready()}

    def tx_status(flags, t):
        b.from_radio("tx", sdh.split_frame(sdh.SUB_STATUS, bytes([0, 1, flags]) + bytes(46)), t)

    b.from_up(sdh.frame(SEND_CWID, b"N0CALL"), 10)
    check([f for d, f in sent if d == "tx"] == [sdh.frame(SEND_CWID, b"N0CALL")], "CW ID: SEND_CWID to the TX half")
    b.from_radio("tx", nak(SEND_CWID, 5), 20)
    check([f for d, f in sent if d == "up"] == [nak(SEND_CWID, 5)], "CW ID: the TX half's NAK 5 goes up")
    burst = sdh.frame(sdh.DMR_DATA1, bytes([SYNC_DATA | 0x01]) + bytes(33))

    def uplinked():
        return sum(1 for d, f in sent if d == "up" and f == burst)

    tx_status(sdh.FLAG_CLOCK, 30)
    b.from_radio("rx", burst, 40)
    check(uplinked() == 1, "CW ID: uplink passes while the slot clock runs")
    tx_status(0, 50)
    b.from_radio("rx", burst, 60)
    check(b.clock_down and uplinked() == 1, f"CW ID: clock stopped, uplink held ({b.clock_down}, {uplinked()})")
    b.from_radio("tx", nak(sdh.RFOUNDRY_SPLIT, 2), 70)      # a stray GET_EPOCH refusal changes nothing
    tx_status(sdh.FLAG_CLOCK, 80)
    b.from_radio("rx", burst, 90)
    check(not b.clock_down and b.retunes == 1 and b.hold_uplink and uplinked() == 1,
          f"CW ID: clock back, a new epoch before the uplink ({b.clock_down}, {b.retunes}, {b.hold_uplink})")
    check(any(d == "tx" and f[2] == sdh.RFOUNDRY_SPLIT and f[3] == sdh.SUB_GET_EPOCH for d, f in sent[-3:]),
          "CW ID: GET_EPOCH asked once the clock runs")
    # Review of #330, each case failing without its fix:
    # (1) The RX half's STATUS pushes SET_AT at once: inbound busy reaches the TX half within one RX poll
    sent.clear()
    b = SplitBridge(lambda d, f: sent.append((d, f)), 438_800_000, 433_800_000)
    b.state, b.ready_at = "ready", 0
    b.from_radio("rx", sdh.split_frame(sdh.SUB_STATUS, bytes([0, sdh.ROLE_RX, 0, 0b01]) + bytes(45)), 10)
    check(("tx", sdh.split_frame(sdh.SUB_SET_AT, bytes([0b01]))) in sent,
          f"busy: RX STATUS sends SET_AT to the TX half at once ({sent})")
    # (2) The SEND_CWID ACK holds the uplink at once and polls the TX STATUS every 250 ms; a clock that stops and runs
    # again between two polls still gets a new epoch
    sent.clear()
    b = SplitBridge(lambda d, f: sent.append((d, f)), 438_800_000, 433_800_000)
    b.state, b.ready_at = "ready", 0
    b.sync = {"tx": Ready(), "rx": Ready()}
    tx_status(sdh.FLAG_CLOCK, 5)
    b.next.update(time=10**12, status=10**12, busy=10**12, epoch=10**12)
    b.from_up(sdh.frame(SEND_CWID, b"N0CALL"), 10)
    b.from_radio("tx", ack(SEND_CWID), 20)
    check(b.clock_down and ("up", ack(SEND_CWID)) in sent, f"CW ID ACK: uplink held at once ({b.clock_down})")
    b.last_time = {"tx": 20, "rx": 20}
    sent.clear()
    b.tick(30)
    check(("tx", sdh.split_frame(sdh.SUB_STATUS)) in sent, f"CW ID ACK: the TX STATUS polled at once ({sent})")
    sent.clear()
    tx_status(sdh.FLAG_CLOCK, 40)       # the next poll finds the clock running: the stop fell between polls
    check(not b.clock_down and b.retunes == 1 and
          any(d == "tx" and f[3:4] == bytes([sdh.SUB_GET_EPOCH]) for d, f in sent if f[2] == sdh.RFOUNDRY_SPLIT),
          f"CW ID ACK: a stop between polls still relays an epoch ({b.clock_down}, {b.retunes})")
    # (3) A clock that never runs again while TIME answers: the pair goes down after CLOCK_HOLD_US, not held forever
    b = SplitBridge(lambda d, f: None, 438_800_000, 433_800_000)
    b.state, b.ready_at = "ready", 0
    b.next.update(time=10**12, status=10**12, busy=10**12, epoch=10**12)
    tx_status_b = lambda flags, t: b.from_radio("tx", sdh.split_frame(sdh.SUB_STATUS, bytes([0, 1, flags]) + bytes(46)), t)
    tx_status_b(sdh.FLAG_CLOCK, 0)
    tx_status_b(0, 10)
    t = 10 + CLOCK_HOLD_US - 1
    b.last_time = {"tx": t, "rx": t}
    b.tick(t)
    check(b.state == "ready", f"clock hold: still up before the limit ({b.state})")
    t += 2
    b.last_time = {"tx": t, "rx": t}
    b.tick(t)
    check(b.state == "dead", f"clock hold: down after {CLOCK_HOLD_US // 1_000_000} s with the clock stopped ({b.state})")
    # (4) A stop seen during a retune: the retune's epoch covers it, and the STATUS after it relays no second one
    sent.clear()
    b = SplitBridge(lambda d, f: sent.append((d, f)), 438_800_000, 433_800_000)
    b.state, b.ready_at = "ready", 0
    asks = []

    def relay_once():
        asks.append(1)
        yield Req("tx", sdh.split_frame(sdh.SUB_GET_EPOCH), ("split", sdh.SUB_GET_EPOCH))
        return True
    b._relay_epoch = relay_once
    tx_status(sdh.FLAG_CLOCK, 0)
    b._spawn(b._retune_epoch())
    tx_status(0, 10)                    # SET_FREQ's clock restart caught by a STATUS
    b.from_radio("tx", sdh.split_frame(sdh.SUB_GET_EPOCH, bytes(1 + 12)), 20)     # the retune's epoch goes
    check(b.retunes == 0 and not b.clock_down, f"retune: its epoch clears the stop ({b.retunes}, {b.clock_down})")
    tx_status(sdh.FLAG_CLOCK, 30)
    check(len(asks) == 1 and b.retunes == 0, f"retune: no second epoch relay after it ({len(asks)}, {b.retunes})")
    # (5) The exit closes the socket even when the stop raises (a dead port)
    class Up:
        closed = False

        def close(self):
            self.closed = True

    class Broken:
        def stop(self, now):
            raise OSError("port gone")
    up, logs = Up(), []
    try:
        shutdown(Broken(), up, 0, logs.append)
        check(up.closed and logs and "port gone" in logs[0], f"exit: socket closed after a failed stop ({logs})")
    except Exception as e:      # noqa: BLE001
        check(False, f"exit: a failed stop escaped ({type(e).__name__} {e})")
    dead = SplitBridge(lambda d, f: (_ for _ in ()).throw(OSError("write failed")), 438_800_000, 433_800_000)
    up = Up()
    shutdown(dead, up, 0, lambda m: None)
    check(up.closed, "exit: socket closed after a stop whose writes fail")
    print("split_duplex_bridge self-test: %s" % ("ok" if not bad else "FAILED " + "; ".join(bad)))
    return 0 if not bad else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description="two split duplex radios as one duplex MMDVM modem for MMDVMHost")
    ap.add_argument("--tx", help="the TX half's port")
    ap.add_argument("--rx", help="the RX half's port")
    ap.add_argument("--mmdvm-ini", help="MMDVMHost's file (Pi-Star: /etc/mmdvmhost): frequencies, color code, level")
    ap.add_argument("--freq-in", type=float, help="MHz, the repeater's input (the RX half)")
    ap.add_argument("--freq-out", type=float, help="MHz, the repeater's output (the TX half)")
    ap.add_argument("--cc", type=int, help="color code")
    ap.add_argument("--rf-level", type=float, help="percent, as MMDVMHost's RFLevel")
    ap.add_argument("--power-cap", type=int, default=0, help="the TX half's cap on the RF level (0: none)")
    ap.add_argument("--modem", default="127.0.0.1:3334", help="the bridge's address: MMDVMHost's ModemAddress, ModemPort")
    ap.add_argument("--host", default="127.0.0.1:3335", help="MMDVMHost's own: its LocalAddress, LocalPort")
    ap.add_argument("--verbose", action="store_true", help="every frame")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args(argv)
    if a.self_test:
        return self_test()
    if not a.tx or not a.rx:
        ap.error("--tx and --rx")
    return run(a)


if __name__ == "__main__":
    sys.exit(main())
