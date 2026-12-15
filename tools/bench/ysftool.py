#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 David Behnke
"""
ysftool: YSF voice on the bench, through the firmware's own code (core/ysf, core/air, core/fec, built for the
host from tools/bench/ysf: `make -C tools/bench/ysf`, done here when the program is missing or older than its sources).

    ysftool.py decode IN [--unpacked | --records] [--fich] [--json]
    ysftool.py fich IN.raw [--meta IN.json] [--rate HZ] [--full HZ] [--invert] [--profile auto|wide|narrow] [--json]
    ysftool.py gen OUT.dibits --call N0CALL --dgid 0 --frames 40 [--mode dn|vd1|vw] [--narrow]
    ysftool.py mod IN.dibits OUT.raw [--rate 48000] [--full 6000] [--dev 2700] [--noise 0]
    ysftool.py selftest   (or --self-test)

decode reads symbols through the framer and the call layer and prints the call's start, updates and end, then a
summary: frames, FICH and DCH failures, voice frames (voice_out: AMBE frames, DN and V/D mode 1; vw_out: VW's IMBE
frames, with vw_errs the bits their FEC corrected). The input is a dibit file (four symbols a byte, the first in
bits 7-6, as `fsk4_bench.py rx --out` writes it), one symbol a byte with --unpacked, or the bench receiver's records
(`fsk4_bench.py rx --records`) with --records. Exit code 0 when a call was heard, else 1.

--fich adds every frame's FICH (docs/spec/ysf.md 3.2) as the receive path read it.

fich reads an SDR recording of a YSF transmission: the FM discriminator, int16 LE, as `fsk4_bench.py disc` writes it
(FILE.raw and FILE.json beside it with `rate` and `full`, the Hz at full scale; --meta reads that file, and a FILE.json
next to IN is read without it), or a mono 16-bit WAV of discriminator audio (--full then, or the scale is followed).
The samples go through the firmware's soft modem, then the framer and call layer, and each frame's FICH is printed:
FI, DT, CM, DEV, SQL, DG-ID, MR, FN/FT, and with a known scale the deviation measured over the frame (the outer level,
Hz). --profile auto (the default) decodes with YSF's wide profile (2700 Hz) and its narrow one (1350 Hz, ADR 005 5)
and keeps the one that decoded more frames; with a known scale only the profile that matches the signal decodes, so
the one kept is itself a reading of the deviation. Exit code 0 when a frame was read, else 1. Recordings stay out of
the repository (AGENTS.md rule 2).

gen writes a voice transmission as the firmware's transmit path builds it, in DN, V/D mode 1 or VW (made-up voice
frames, radio ID K7Q2Z), --narrow with FICH DEV set. VW and V/D mode 1 follow docs/spec/ysf.md 4.4; on the bench they
stand in for a Yaesu radio. mod turns its symbols into discriminator samples (an RRC 0.2 4FSK transmitter, DEV the
outer level), for the self-test and for checking fich.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
SRC = os.path.join(HERE, "ysf")
BIN = os.path.join(ROOT, "build", "bench", "ysftool")


def build():
    srcs = [os.path.join(SRC, "ysftool.c"), os.path.join(SRC, "Makefile")]
    for d in ("core/ysf", "core/air", "core/fec"):
        p = os.path.join(ROOT, d)
        srcs += [os.path.join(p, f) for f in os.listdir(p) if f.endswith((".c", ".h"))]
    if not os.path.exists(BIN) or os.path.getmtime(BIN) < max(os.path.getmtime(s) for s in srcs):
        r = subprocess.run(["make", "-s", "-C", SRC], capture_output=True, text=True)
        if r.returncode:
            sys.exit("ysftool: build failed\n" + r.stderr)
    return BIN


def run(args):
    r = subprocess.run([build()] + [str(a) for a in args], capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stderr.strip() or "ysftool: failed")
    return [json.loads(line) for line in r.stdout.splitlines() if line.startswith("{")]


def decode(path, unpacked=False, records=False, fich=False):
    """The JSON lines of a decode; records: the bench receiver's records (JSON lines) instead of a symbol file"""
    extra = ["--fich"] if fich else []
    if not records:
        return run(["decode", path] + (["--unpacked"] if unpacked else []) + extra)
    import nxdntool         # the records' form is the bench's, not the mode's
    with tempfile.TemporaryDirectory() as tmp:
        return run(["decode", nxdntool.records_to_syms(path, tmp), "--unpacked"] + extra)


def wav_to_raw(path, tmp):
    """A mono 16-bit WAV's samples as int16 LE in tmp; (path, rate)"""
    import wave
    with wave.open(path) as w:
        if w.getnchannels() != 1 or w.getsampwidth() != 2:
            sys.exit("ysftool: a WAV must be mono, 16 bit (the discriminator)")
        out = os.path.join(tmp, "disc.raw")
        with open(out, "wb") as f:
            f.write(w.readframes(w.getnframes()))
        return out, w.getframerate()


def frames_read(lines):
    return sum(1 for x in lines if x["ev"] == "fich" and x["fich_errs"] >= 0)


def fich(path, rate=None, full=None, invert=False, profile="auto", meta=None):
    """The JSON lines of the decode of discriminator samples, with every frame's FICH; the input line names the
    profile kept"""
    if meta is None and not path.lower().endswith(".wav"):
        beside = os.path.splitext(path)[0] + ".json"
        meta = beside if os.path.exists(beside) else None
    if meta:
        with open(meta) as f:
            m = json.load(f)
        rate = rate or m.get("rate")
        full = full or m.get("full")
        invert = invert or bool(m.get("invert"))
    with tempfile.TemporaryDirectory() as tmp:
        if path.lower().endswith(".wav"):
            path, wrate = wav_to_raw(path, tmp)
            rate = rate or wrate
        if not rate:
            sys.exit("ysftool fich: --rate (or --meta, or a WAV)")
        tries = {"wide": [0], "narrow": [1], "auto": [0, 1]}[profile]
        best = None
        for narrow in tries:
            lines = run(["disc", path, int(round(float(rate))), float(full or 0), narrow, "--fich"]
                        + (["--invert"] if invert else []))
            if best is None or frames_read(lines) > frames_read(best):
                best = lines
        return best


def summary(lines):
    """(the last call's fields, the stats line), either None when absent"""
    calls = [x for x in lines if x["ev"] in ("call_start", "call_update")]
    stats = next((x for x in lines if x["ev"] == "stats"), None)
    return (calls[-1] if calls else None), stats


DT_NAME = {0: "V/D 1", 1: "data FR", 2: "V/D 2 (DN)", 3: "VW"}
FI_NAME = {0: "header", 1: "comms", 2: "term", 3: "test"}


def show(lines, as_json):
    for x in lines:
        if as_json:
            print(json.dumps(x))
        elif x["ev"] == "fich":
            if x["fich_errs"] < 0:
                print("%8.1f ms  FICH lost" % x["t_ms"])
                continue
            print("%8.1f ms  %-6s DT %d %-10s CM %d  DEV %d %-6s SQL %d  DG-ID %3d  MR %d  FN %d/%d%s%s" % (
                x["t_ms"], FI_NAME[x["fi"]], x["dt"], DT_NAME[x["dt"]], x["cm"], x["dev"],
                "narrow" if x["dev"] else "wide", x["sql"], x["dgid"], x["mr"], x["fn"], x["ft"],
                "  %4d Hz" % x["dev_hz"] if "dev_hz" in x else "",
                "  (%d bits fixed)" % x["fich_errs"] if x["fich_errs"] else ""))
        elif x["ev"] == "input":
            print("input: %d samples at %d Hz (%.2f s), full scale %s, decoded on the %s profile, %d syncs" % (
                x["samples"], x["rate"], x["seconds"], "%d Hz" % x["full_hz"] if x["full_hz"] else "unknown",
                x["profile"], x["softmodem_syncs"]))
        elif x["ev"] in ("call_start", "call_update"):
            print("%-11s %s -> %s  DG-ID %02d  radio ID %s%s" % (x["ev"], x["src"] or "?", x["dst"] or "?", x["dgid"],
                                                               x["src_id"] or "?", "  (late)" if x["late"] else ""))
        elif x["ev"] == "call_end":
            print("call_end")
        elif x["ev"] == "stats":
            c = x["call"]
            print("frames %d, FICH failed %d, DCH failed %d, voice frames %d, VW frames %d, FEC bits %d" % (
                c["frames"], c["fich_fail"], c["dch_fail"], x["voice_out"], x.get("vw_out", 0), c["fec_bits"]))


MODE_DT = {"dn": 2, "vd1": 0, "vw": 3}     # FICH DT (ysf.md 3.2)


def gen(path, call="N0CALL", dgid=0, frames=40, mode="dn", narrow=False):
    """A voice transmission's dibit file (gen); returns its gen line"""
    return run(["gen", path, call, dgid, frames, mode] + (["narrow"] if narrow else []))[0]


def mod(dibits, out, rate=48000, full=6000, dev=2700, noise=0):
    """Discriminator samples of a dibit file (mod); returns its mod line"""
    return run(["mod", dibits, out, rate, full, dev, noise])[0]


def voice_frames(stats, mode):
    """The voice frames a decode handed on for mode: IMBE for VW, else AMBE"""
    return stats["vw_out"] if mode == "vw" else stats["voice_out"]


def selftest():
    bad = []
    with tempfile.TemporaryDirectory() as tmp:
        for mode, dt in MODE_DT.items():
            path = os.path.join(tmp, mode + ".dibits")
            gen(path, "N0CALL", 12, 40, mode)
            call, stats = summary(decode(path))
            # The last frame is filled out with silence: 40 frames or a few more
            if not (call is not None and call["src"] == "N0CALL" and call["dgid"] == 12 and call["src_id"] == "K7Q2Z"
                    and call["dt"] == dt and 40 <= voice_frames(stats, mode) <= 44 and stats["call"]["fich_fail"] == 0
                    and stats["vw_errs"] == 0):
                bad.append((mode, call, stats))
        # The SDR path: our own DN and V/D mode 1, DEV either way, at the deviation it names, through mod and fich.
        # A known scale picks the matching profile; an unknown one still reads every FICH but the header's
        for mode in ("dn", "vd1"):
            for narrow in (False, True):
                name = "%s%s" % (mode, "-narrow" if narrow else "")
                dib, raw = os.path.join(tmp, name + ".dibits"), os.path.join(tmp, name + ".raw")
                dev = 1350 if narrow else 2700
                gen(dib, "N0CALL", 27, 20, mode, narrow)
                mod(dib, raw, 48000, 6000, dev, 150)
                for full, want_frames in ((6000, 6), (0, 5)):
                    lines = fich(raw, 48000, full)
                    fs = [x for x in lines if x["ev"] == "fich"]
                    inp = next(x for x in lines if x["ev"] == "input")
                    good = (len(fs) == want_frames and all(
                        x["fich_errs"] == 0 and x["dev"] == int(narrow) and x["dt"] == MODE_DT[mode] and
                        x["dgid"] == 27 and x["sql"] == 0 and x["cm"] == 1 for x in fs))
                    if full:
                        good = good and inp["profile"] == ("narrow" if narrow else "wide") and all(
                            abs(x["dev_hz"] - dev) < dev * 0.06 for x in fs)
                    if not good:
                        bad.append(("fich " + name, full, fs, inp))
        # The capture's two forms: fsk4_bench.py disc's JSON beside the samples, and a WAV of them
        raw = os.path.join(tmp, "dn-narrow.raw")
        with open(os.path.splitext(raw)[0] + ".json", "w") as f:
            json.dump({"rate": 48000, "full": 6000}, f)
        import wave
        wav = os.path.join(tmp, "dn-narrow.wav")
        with wave.open(wav, "wb") as w, open(raw, "rb") as f:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(48000)
            w.writeframes(f.read())
        for what, lines in (("meta beside", fich(raw)), ("wav", fich(wav, full=6000))):
            inp = next(x for x in lines if x["ev"] == "input")
            if not (frames_read(lines) == 6 and inp["profile"] == "narrow" and inp["full_hz"] == 6000):
                bad.append(("fich " + what, inp))
    print("ysftool selftest: %s" % ("ok" if not bad else "FAILED %r" % bad))
    return 0 if not bad else 1


def main():
    ap = argparse.ArgumentParser(description="YSF DN on the bench through the firmware's own code")
    sub = ap.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("decode")
    d.add_argument("path")
    d.add_argument("--unpacked", action="store_true")
    d.add_argument("--records", action="store_true")
    d.add_argument("--fich", action="store_true", help="every frame's FICH")
    d.add_argument("--json", action="store_true")
    f = sub.add_parser("fich", help="an SDR recording (discriminator samples): every frame's FICH")
    f.add_argument("path")
    f.add_argument("--meta", help="the JSON fsk4_bench.py disc writes beside the samples (rate, full)")
    f.add_argument("--rate", type=float)
    f.add_argument("--full", type=float, help="Hz at int16 full scale (unknown: the level is followed)")
    f.add_argument("--invert", action="store_true")
    f.add_argument("--profile", choices=("auto", "wide", "narrow"), default="auto")
    f.add_argument("--json", action="store_true")
    g = sub.add_parser("gen")
    g.add_argument("path")
    g.add_argument("--call", default="N0CALL")
    g.add_argument("--dgid", type=int, default=0)
    g.add_argument("--frames", type=int, default=40)
    g.add_argument("--mode", choices=sorted(MODE_DT), default="dn")
    g.add_argument("--narrow", action="store_true", help="FICH DEV set")
    m = sub.add_parser("mod")
    m.add_argument("path")
    m.add_argument("out")
    m.add_argument("--rate", type=int, default=48000)
    m.add_argument("--full", type=float, default=6000)
    m.add_argument("--dev", type=float, default=2700, help="the outer level, Hz")
    m.add_argument("--noise", type=float, default=0, help="Hz RMS")
    sub.add_parser("selftest")
    if sys.argv[1:] == ["--self-test"]:     # tools/ci.sh runs every tool's --self-test
        return selftest()
    a = ap.parse_args()
    if a.cmd == "selftest":
        return selftest()
    if a.cmd == "gen":
        show([gen(a.path, a.call, a.dgid, a.frames, a.mode, a.narrow)], True)
        return 0
    if a.cmd == "mod":
        show([mod(a.path, a.out, a.rate, a.full, a.dev, a.noise)], True)
        return 0
    if a.cmd == "fich":
        lines = fich(a.path, a.rate, a.full, a.invert, a.profile, a.meta)
        show(lines, a.json)
        return 0 if frames_read(lines) else 1
    lines = decode(a.path, a.unpacked, a.records, a.fich)
    show(lines, a.json)
    return 0 if summary(lines)[0] is not None else 1


if __name__ == "__main__":
    sys.exit(main())
