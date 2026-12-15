#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""splitBridgeTest: the virtual duplex modem (tools/split_duplex_bridge.py, docs/spec/split-duplex.md 8) between an
MMDVMHost-style client and two simulated radios.

    python3 splitBridgeTest.py ./splitSim

The radios are splitPairTest's: two splitSim processes in lockstep virtual time, each with its own crystal and clock
offset, behind the USB model with jitter and spikes. The bridge core runs on the same clock. The client does what
MMDVMHost does with a modem: GET_VERSION (six tries, 300 ms each), SET_FREQ and SET_CONFIG with 300 ms for each
answer, GET_STATUS every 250 ms, then idle. In duplex it keys only for a BS_Dwn_Act CSBK marked IDLE_RX (the first
sets DMR mode, the next keys with DMR_START, as MMDVMHost's processWakeup), and then repeats every RF call it hears
on its own slot (the bursts, written while the status says there is room, counted down between polls). The mobile
sends the wake-up before its calls, as a handheld does on a repeater. Checked:
- nothing answers MMDVMHost before the pair is ready; then the open sequence, with a new epoch after its SET_FREQ;
- the status answered at once, with the TX half's space;
- the mobile's wake-up reaches MMDVMHost marked IDLE_RX while the TX half is unkeyed, so it keys the repeater;
- two overlapping mobile calls go up labeled with their slots, are repeated by the client and are on the TX half's
  outbound, each whole on its own slot, with AT busy for the other;
- unknown commands NAK 2, DMR_START's ACK passed on; a CW ID through the TX half (uplink held, a new epoch after);
- the TX half goes quiet: the bridge stops answering, MMDVMHost's 2 s reset follows, the pair comes back and the
  client opens it again;
- the RX half goes quiet while the repeater transmits: the TX half unkeys when the pair goes down (not at its
  max_key) and gets nothing but the unkey until the RX half is back.
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "..", "..", "tools"))
import splitPairTest as spt  # noqa: E402  (SimRadio, World, schedule_calls, the call constants)
import split_duplex_bridge as sdb  # noqa: E402
import split_duplex_host as sdh  # noqa: E402

FIN, FOUT, CC = 433_000_000, 438_000_000, 1
WAKEUP_CONTROL = 0xC3   # IDLE_RX | SYNC_DATA | CSBK: what MMDVMHost's processWakeup takes
KIND_CSBK = 3
PTY_US = 200            # loopback UDP passes a frame on in well under a millisecond
checks = failures = 0


# MMDVMHost's P25 voice frame: core/hotspot/mmdvm.h has no P25 data, so the bridge NAKs it
P25_LDU = 0x31

def check(cond, what):
    global checks, failures
    checks += 1
    if not cond:
        failures += 1
        print(f"FAIL {what}")


def crc_ccitt(data):
    """CRC-CCITT as DMR uses it (ETSI TS 102 361-1 B.3.7): poly 0x1021, start 0, inverted"""
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else crc << 1
            crc &= 0xFFFF
    return crc ^ 0xFFFF


def bs_dwn_act(src_id, bs_id=0):
    """A BS_Dwn_Act CSBK as our radios send it (dmr_csbk_bs_activation: CSBKO 0x38, last block, any BS), its CRC
    masked with the CSBK mask A5A5 (B.3.12)"""
    d = bytes([0x80 | 0x38, 0x00, 0x00, 0x00]) + bs_id.to_bytes(3, "big") + src_id.to_bytes(3, "big")
    crc = crc_ccitt(d) ^ 0xA5A5
    return d + crc.to_bytes(2, "big")


def schedule_wakeups(w, epochs, t_from, n=6):
    """n BS_Dwn_Act on inbound TS1 from t_from, one a frame, timed from the TX half's outbound as schedule_calls does;
    returns the host time after the last"""
    h_ep, ep = epochs[-1]
    t1 = ep["t_us"] + (30_000 if ep["ts"] == 2 else 0)
    h_t1 = w.tx.host_of(t1, h_ep)
    frame_us = 60_000 / (1 + w.tx.ppm * 1e-6)
    k0 = int((t_from - h_t1) // frame_us) + 1
    payload = bs_dwn_act(0x987C11).hex()
    h_start = t_from
    for j in range(n):
        t_out = (t1 + (k0 + j) * 60_000) % spt.WRAP
        h_start = w.tx.host_of(t_out, t_from) + 2000.0
        t_rx = w.rx.modem(h_start)
        line = f"r {KIND_CSBK} 0 {t_rx} 0 {'00' * 9} {payload}"
        w.at(h_start + 31_000, (lambda ln: lambda: w.rx.cmd(ln, w.h))(line))
    return h_start + 60_000


def config23(cc):
    """MMDVMHost's protocol 1 SET_CONFIG for a DMR duplex repeater: duplex (simplex flag clear), DMR on"""
    return sdh.config_payload(cc)


class Client:
    """MMDVMHost's side of the modem port"""

    def __init__(self, w, bridge):
        self.w, self.b = w, bridge
        self.got = []           # (h, frame) from the bridge
        self.sent_status = []   # h of each GET_STATUS
        self.polling = False
        self.repeat = True
        self.keyed = False
        self.mode = 0           # MMDVMHost's mode: idle until a wake-up
        self.wakeups = 0
        self.space = [0, 0]
        self.queue = {1: [], 2: []}
        self.silent_since = None
        self.longest_silence = 0.0
        self.last_reply = None

    def write(self, f):
        self.w.at(self.w.h + PTY_US, lambda: self.b.from_up(f, self.w.h))

    def deliver(self, f):
        self.w.at(self.w.h + PTY_US, lambda: self.on(f))

    def on(self, f):
        h = self.w.h
        self.got.append((h, f))
        self.last_reply = h
        cmd = f[2]
        if cmd == sdh.GET_STATUS and len(f) >= 9:
            self.space = [f[7], f[8]]
        if cmd in (sdh.DMR_DATA1, sdh.DMR_DATA2) and self.repeat and len(f) >= 37:
            if not self.keyed:
                # MMDVMHost duplex, transmitter off: only a wake-up counts. In idle it sets DMR mode; in DMR mode it
                # keys (MMDVM-Host.cpp, processWakeup)
                if f[3] == WAKEUP_CONTROL:
                    self.wakeups += 1
                    if self.mode == 0:
                        self.mode = 2
                        self.write(sdh.frame(sdh.SET_MODE, b"\x02"))
                    else:
                        self.write(sdh.frame(sdh.DMR_START, b"\x01"))
                        self.keyed = True
                return
            if (f[3] & 0x4F) == 0x43:
                return      # a CSBK while keyed: not repeated here
            self.queue[1 if cmd == sdh.DMR_DATA1 else 2].append(sdh.frame(cmd, f[3:37]))
            self.pump()

    def pump(self):
        """MMDVMHost writes a slot's frame while its count of space is over 1, and counts it down itself"""
        for i, slot in ((0, 1), (1, 2)):
            while self.queue[slot] and self.space[i] > 1:
                self.write(self.queue[slot].pop(0))
                self.space[i] -= 1

    def poll(self):
        if not self.polling:
            return
        self.sent_status.append(self.w.h)
        self.write(sdh.frame(sdh.GET_STATUS))
        # MMDVMHost's inactivity timer: 2 s without anything from the modem
        if self.last_reply is not None and self.w.h - self.last_reply > self.longest_silence:
            self.longest_silence = self.w.h - self.last_reply
        self.w.at(self.w.h + 250_000, self.poll)

    def pump_tick(self):
        self.pump()
        self.w.at(self.w.h + 10_000, self.pump_tick)

    def ask(self, f, want, timeout=300_000):
        """Write f; the first answer for which want(frame) holds within timeout, with its delay, or (None, None)"""
        mark = len(self.got)
        t0 = self.w.h
        self.write(f)
        self.w.run_until(t0 + timeout)
        for h, r in self.got[mark:]:
            if want(r):
                return r, h - t0
        return None, None

    def open(self):
        """MMDVMHost's CModem::open: GET_VERSION up to six times, SET_FREQ, SET_CONFIG; True when it opened"""
        for _ in range(6):
            v, _ = self.ask(sdh.frame(sdh.GET_VERSION), lambda r: r[2] == sdh.GET_VERSION)
            if v is not None:
                break
        else:
            return None, "no version"
        f, _ = self.ask(sdh.frame(sdh.SET_FREQ, sdh.freq_payload(FIN, FOUT, 255)),
                        lambda r: r[2] in (sdh.ACK, sdh.NAK) and r[3] == sdh.SET_FREQ)
        if f is None or f[2] != sdh.ACK:
            return v, f"SET_FREQ {f and f.hex()}"
        c, _ = self.ask(sdh.frame(sdh.SET_CONFIG, config23(CC)),
                        lambda r: r[2] in (sdh.ACK, sdh.NAK) and r[3] == sdh.SET_CONFIG)
        if c is None or c[2] != sdh.ACK:
            return v, f"SET_CONFIG {c and c.hex()}"
        return v, None


def scenario(exe, seed, ppm_tx, ppm_rx, off_tx, off_rx, spike_ms, label):
    w = spt.World(exe, seed, ppm_tx, ppm_rx, off_tx, off_rx, spike_ms)
    cut = {"tx": False, "rx": False}    # a half's USB gone: nothing in or out
    tx_sent = []                # (h, frame) the bridge sent the TX half
    epochs = []                 # (h, GET_EPOCH reply) from TX, for the mobile calls' timing
    logs = []
    at_sent = []                # (h, mask) of the bridge's SET_AT to the TX half

    def send(dest, f):
        if dest == "tx" and f[2] == sdh.RFOUNDRY_SPLIT and f[3] == sdh.SUB_SET_AT:
            at_sent.append((w.h, f[4]))
        if dest == "tx":
            tx_sent.append((w.h, f))
        if dest == "up":
            client.deliver(f)
        elif not cut.get(dest):
            w.send(w.tx if dest == "tx" else w.rx, f)

    b = sdb.SplitBridge(send, FIN, FOUT, 255, CC, log=lambda m: logs.append((w.h, m)))
    client = Client(w, b)

    def on_radio(r, h, f):
        if cut.get(r.name):
            return
        if r.name == "tx" and f[2] == sdh.RFOUNDRY_SPLIT and f[3] == sdh.SUB_GET_EPOCH and f[4] == 0:
            epochs.append((h, sdh.parse_epoch(f[5:])))
        b.from_radio(r.name, f, h)
    w.handlers.append(on_radio)

    def tick():
        b.tick(w.h)
        w.at(w.h + 10_000, tick)
    try:
        b.start(0.0)
        w.at(10_000, tick)
        # MMDVMHost started too early: its GET_VERSION gets nothing while the pair starts
        w.run_until(100_000)
        mark = len(client.got)
        client.write(sdh.frame(sdh.GET_VERSION))
        w.run_until(100_000 + 3 * PTY_US)
        check(not b.ready and len(client.got) == mark, f"{label}: nothing answers before the pair is ready")
        w.run_until(3_000_000)
        check(b.ready, f"{label}: pair ready within 3 s ({logs[-2:]})")
        t_ready = next((h for h, m in logs if m.startswith("pair ready")), None)

        # MMDVMHost opens the modem
        before = b.counts["epochs"]
        v, err = client.open()
        check(err is None, f"{label}: MMDVMHost's open sequence ({err})")
        check(v is not None and v[3] == 1 and v.endswith(b" PAIR") and sdh.SUFFIX_RE.search(v[4:]),
              f"{label}: protocol 1, the TX half's description and PAIR ({v and v[4:]})")
        check(b.counts["epochs"] > before and not b.hold_uplink, f"{label}: a new epoch after MMDVMHost's SET_FREQ")
        mode, _ = client.ask(sdh.frame(sdh.SET_MODE, b"\x00"), lambda r: r[3] == sdh.SET_MODE)
        check(mode is not None and mode[2] == sdh.ACK, f"{label}: SET_MODE idle ACKed by both")
        client.polling = True
        client.poll()
        client.pump_tick()

        # The rate fit's 30 s, as splitPairTest
        w.run_until(w.h + 34_000_000)
        st = [(h, f) for h, f in client.got if f[2] == sdh.GET_STATUS]
        delays = []
        for t in client.sent_status[-21:-1]:     # the last may still be on its way
            nxt = [h for h, _ in st if h >= t]
            delays.append((nxt[0] - t) if nxt else None)
        check(len(st) >= 130 and all(d is not None and d <= 2 * PTY_US + 1 for d in delays),
              f"{label}: every GET_STATUS answered at once ({len(st)}, {delays[-3:]})")
        last = st[-1][1]
        check(last[3] == 0x02 and last[4] == 0x00 and last[7] > 1 and last[8] > 1,
              f"{label}: virtual status: DMR, state idle, the TX half's space ({last.hex()})")
        check(b.counts["epochs"] >= 10 and b.relay.rejected == 0, f"{label}: epochs relayed ({b.counts['epochs']})")
        check(b.counts["dead"] == 0, f"{label}: the pair stayed up ({logs[-2:]})")

        # Two mobile calls on the input, overlapping on TS1 and TS2
        mark_got, mark_air = len(client.got), len(w.tx.air)
        t_calls = schedule_wakeups(w, epochs, w.h + 200_000) + 400_000
        want, h_first = spt.schedule_calls(w, type("H", (), {"epochs": epochs})(), t_calls)
        w.run_until(w.h + 3_500_000)
        got = [f for _, f in client.got[mark_got:]]
        for slot, cmd in ((1, sdh.DMR_DATA1), (2, sdh.DMR_DATA2)):
            ups = [f for f in got if f[2] == cmd]
            hdr = [f for f in ups if f[3] == 0x41]
            term = [f for f in ups if f[3] == 0x42]
            voice = [f[4] for f in ups if (f[3] & 0x40) == 0]
            check(len(hdr) == 1 and len(term) == 1, f"{label} up TS{slot}: header {len(hdr)} terminator {len(term)}")
            check(voice == want[slot], f"{label} up TS{slot}: voice {[hex(x) for x in voice]}")
        wake = [f for f in got if f[2] == sdh.DMR_DATA1 and f[3] == WAKEUP_CONTROL]
        check(len(wake) >= 2 and client.keyed is True and client.wakeups >= 2,
              f"{label}: the wake-up marked IDLE_RX, MMDVMHost keyed ({len(wake)}, {client.wakeups})")
        naks = [f for f in got if f[2] == sdh.NAK]
        check(not naks, f"{label}: no NAK passed up during the calls ({[f.hex() for f in naks[:3]]})")
        air = w.tx.air[mark_air:]
        for slot in (1, 2):
            mine = [a for a in air if a["ts"] == slot and a["kind"] != spt.KIND_IDLE]
            kinds = [a["kind"] for a in mine]
            voice = [a["payload"][0] for a in mine if a["kind"] == spt.KIND_VOICE]
            check(kinds[:1] == [spt.KIND_HEADER] and kinds[-1:] == [spt.KIND_TERM],
                  f"{label} air TS{slot}: header first, terminator last ({kinds[:2]}..{kinds[-2:]})")
            check(voice == want[slot], f"{label} air TS{slot}: repeated voice {[hex(x) for x in voice]}")
            other = [a for a in air if a["ts"] == 3 - slot and a["kind"] != spt.KIND_IDLE]
            if other:
                span = [a for a in air if a["ts"] == slot and other[0]["counter"] < a["counter"] <= other[-1]["counter"]]
                busy = sum(1 for a in span if a["at"] == 1)
                check(busy >= 0.9 * len(span), f"{label} air TS{slot}: AT busy {busy}/{len(span)}")
        # The AT relay itself (8.4): the TX half also sets AT for a slot it is repeating, so the outbound alone
        # doesn't show it. Masks the bridge sent from the RX half's uplink: each slot, both, then idle again
        masks = [m for h, m in at_sent if h >= h_first - 100_000]
        check({1, 3}.issubset(masks) and masks[-1] == 0, f"{label}: SET_AT masks during the calls ({masks[:12]})")
        check(sum(a["underrun"] for a in air) == 0, f"{label}: no driver underrun")
        first_hdr = [a for a in air if a["ts"] == 1 and a["kind"] == spt.KIND_HEADER]
        if first_hdr:
            delay_ms = (first_hdr[0]["h"] - h_first) / 1000
            check(60 <= delay_ms <= 400, f"{label}: repeat delay through MMDVMHost {delay_ms:.0f} ms")

        # What the bridge answers itself
        r, _ = client.ask(sdh.frame(P25_LDU, bytes(10)), lambda r: r[2] in (sdh.ACK, sdh.NAK) and r[3] == P25_LDU)
        check(r is not None and r[2] == sdh.NAK and r[4] == 2, f"{label}: P25 data NAK 2 ({r and r.hex()})")
        r, _ = client.ask(sdh.frame(sdh.DMR_START, b"\x00"), lambda r: r[2] in (sdh.ACK, sdh.NAK) and
                          r[3] == sdh.DMR_START)
        check(r is not None and r[2] == sdh.ACK, f"{label}: DMR_START's ACK from the TX half passed on")
        client.keyed = False

        r, _ = client.ask(sdh.frame(sdb.SEND_CWID, b"N0CALL"), lambda r: r[2] in (sdh.ACK, sdh.NAK) and
                          r[3] == sdb.SEND_CWID)
        w.run_until(w.h + 1_000_000)       # unkeyed, its buffers empty
        # The TX half sends a CW ID inside its role (split-duplex.md 8.2): ACK at once; while the ID is keyed its slot
        # clock is stopped, the bridge holds the uplink and MMDVMHost sees TX with no space; a second SEND_CWID is
        # NAK 5; when the ID ends the clock runs again and a new epoch goes out before the uplink does
        check(r is not None and r[2] == sdh.ACK and w.tx.cw and w.tx.cw[-1][1] == "N0CALL",
              f"{label}: SEND_CWID ACKed by the TX half, the ID keyed ({r and r.hex()}, {w.tx.cw[-1:]})")
        w.run_until(w.h + 1_500_000)
        check(b.clock_down, f"{label}: CW ID: the TX half's slot clock stopped, uplink held")
        st, _ = client.ask(sdh.frame(sdh.GET_STATUS), lambda r: r[2] == sdh.GET_STATUS)
        check(st is not None and st[5] & 0x01 and st[7] == 0 and st[8] == 0,
              f"{label}: CW ID: MMDVMHost sees TX and no space ({st and st.hex()})")
        r2, _ = client.ask(sdh.frame(sdb.SEND_CWID, b"N0CALL"), lambda r: r[2] in (sdh.ACK, sdh.NAK) and
                           r[3] == sdb.SEND_CWID)
        check(r2 is not None and r2[2] == sdh.NAK and r2[4] == 5, f"{label}: CW ID: a second one NAK 5 "
              f"({r2 and r2.hex()})")
        epochs_before, h_end = b.counts["epochs"], w.h
        w.tx.cmd("c", w.h)                  # the ID is over
        w.run_until(w.h + 2_000_000)
        back = next((h for h, m in logs if h >= h_end and m.startswith("tx: slot clock running again")), None)
        check(back is not None and not b.clock_down and not b.hold_uplink and b.counts["epochs"] > epochs_before,
              f"{label}: CW ID over: clock back, a new epoch, uplink on ({back}, {b.clock_down}, {b.hold_uplink}, "
              f"{b.counts['epochs'] - epochs_before})")
        check(not any("pair down" in m for h, m in logs if h >= h_first), f"{label}: CW ID: the pair stays up")

        # The TX half's USB goes: the bridge goes quiet, MMDVMHost resets; back after 12 s (the lease is over)
        client.longest_silence = 0.0
        cut["tx"] = True
        w.run_until(w.h + 12_000_000)
        check(b.counts["dead"] >= 1 and not b.ready, f"{label}: the pair down without the TX half")
        check(client.longest_silence >= 2_000_000, f"{label}: MMDVMHost saw {client.longest_silence / 1e6:.1f} s "
              "of silence (its reset is at 2 s)")
        cut["tx"] = False
        w.run_until(w.h + 4_000_000)
        check(b.ready and b.counts["ready"] >= 2, f"{label}: the pair back ({logs[-3:]})")
        client.polling = False
        w.run_until(w.h + 2_000_000)        # MMDVMHost's 2 s before it opens again
        v, err = client.open()
        check(err is None, f"{label}: MMDVMHost opens the modem again ({err})")

        # The RX half's USB goes while the repeater transmits: the TX half must unkey once the pair is down, not
        # send idle bursts until its max_key, and gets nothing but the unkey while the RX half stays away
        r, _ = client.ask(sdh.frame(sdh.DMR_START, b"\x01"), lambda r: r[2] in (sdh.ACK, sdh.NAK) and
                          r[3] == sdh.DMR_START)
        check(r is not None and r[2] == sdh.ACK, f"{label}: MMDVMHost keys the repeater")
        w.run_until(w.h + 1_000_000)
        keyed_air = len(w.tx.air)
        dead_before = b.counts["dead"]
        mark_tx = len(tx_sent)
        cut["rx"] = True
        h_cut = w.h
        w.run_until(w.h + 8_000_000)
        # The first time down after the cut: each failed restart while the RX half is away logs another
        h_down = next((h for h, m in logs if h >= h_cut and m.startswith("pair down")), None)
        check(b.counts["dead"] > dead_before and h_down is not None, f"{label}: the pair down without the RX half")
        if h_down is not None:
            after = [a for a in w.tx.air[keyed_air:] if a["h"] > h_down + 200_000]
            before = [a for a in w.tx.air[keyed_air:] if a["h"] <= h_down]
            check(before and not after, f"{label}: the TX half sent until the pair went down, then unkeyed "
                  f"({len(before)} bursts before, {len(after)} after)")
            later = [f for h, f in tx_sent[mark_tx:] if h >= h_down]
            unkeys = {sdh.frame(sdh.DMR_START, b"\x00"), sdh.frame(sdh.SET_MODE, b"\x00")}
            check(later and all(bytes(f) in unkeys for f in later),
                  f"{label}: nothing but the unkey to the TX half while the RX half is away "
                  f"({sorted({bytes(f[:4]).hex() for f in later})})")
        cut["rx"] = False
        w.run_until(w.h + 4_000_000)
        check(b.ready, f"{label}: the pair back after the RX half ({logs[-3:]})")
        print(f"# {label}: ready at {t_ready / 1e6:.2f} s, {b.counts['epochs']} epochs, uplink "
              f"{b.counts['uplink']} (held {b.counts['uplink_held']}), start-ups {b.counts['ready']}")
    finally:
        w.close()


def main(argv):
    exe = argv[1] if len(argv) > 1 else os.path.join(HERE, "..", "splitSim")
    scenario(exe, 3, +18.0, -22.0, spt.WRAP - 20_000_000, 123_456_789, 8, "drift")
    scenario(exe, 4, -35.0, +30.0, 987_654_321, spt.WRAP - 40_000_000, 25, "jitter")
    print(f"# splitBridgeTest: {checks} checks, {'FAILED' if failures else 'PASSED'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
