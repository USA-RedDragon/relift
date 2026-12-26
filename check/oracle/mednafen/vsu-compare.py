#!/usr/bin/env python3
"""Compares relift's Virtual Boy VSU output with Mednafen's, case by case.

Usage: vsu-compare.py --mednafen FILE --relift FILE --dir DIR [--mode MODES]
                      [--seconds N] [--work DIR]

MODES is a comma-separated list of replay, native and resampled (default all
three). --cpu picks Mednafen's V810 timing: fast (its default, per-instruction
clocks and the load and store interlocks) or accurate (also instruction
fetch and the instruction cache).

--dir is the folder relift-vb's tests leave (`cargo test -p relift-vb --test
run the_vsu_cases_lift_and_play`): `vsu.vb` (a synthetic cartridge that plays fixed
VSU register sequences, one case after another with silence between) and
`cases.tsv` (each case's name, its nominal start, length and following
silence in output samples, and for a control case the case it imitates with
one register changed). --relift
is the program the test built (the path in `prog-path`); --mednafen is the binary
check/oracle/mednafen/build.sh builds.

Both run the cartridge from power on. Mednafen writes the native-rate stream
of `patches/0006-vsu-dump.patch` (the channel sum before mixing, one stereo
sample per 480 CPU clocks) to RELIFT_VSU_DUMP, each VSU write with its clock to RELIFT_VSU_WRITES and
its resampled sound to -soundrecord; relift writes the same channel sum to
RELIFT_VB_VSU_RAW.

replay: Mednafen's writes are played into relift's VSU at the same clocks by
`vsu-replay.c` (compiled here with the C compiler `CC` names, default cc,
against runtime/guests/vb/vsu.c), so the two streams differ only where the
two VSU models do; samples are compared at the same index, with no
alignment.

Cases are found in each stream as bursts of sound after a silence (the two
CPUs and timers reach each write at slightly different times): each case
takes the burst nearest its nominal start, shifted by where the first case
was found, then the streams are aligned within --search samples. In Mednafen's resampled recording, whose
high-pass leaves no exact silence, the cases are taken at the bursts of its
native dump when there is one (the recording and the dump both start at power
on) and aligned within --resampled-search samples; otherwise it is searched
with a level threshold.

native: relift's whole program against Mednafen's, which also measures where
the two CPUs reach each write (a few CPU clocks apart move a wave's phase by
part of a step); relift's program logs its writes to RELIFT_VB_VSU_WRITES, and
each case's line gives the range of relift's write clocks minus Mednafen's
(ticks of 5 MHz and CPU clocks); the samples must be equal; the report gives the samples compared and equal, the
first difference and the largest absolute difference per side.

resampled: Mednafen's sound path resamples and filters, so the streams cannot
be equal; each case of its recording is scored against relift's channel sums
(the native stream above) aligned the same way, the means removed, relift's
stream scaled by the least-squares gain, and the report gives the gain, the
largest absolute error and the RMS error as a share of relift's peak.

A control case pairs a case of Mednafen with relift's control case (the same
writes with one register changed) and must score clearly worse than the
case itself, which shows the comparison can tell them apart.

With --timing-relift PROG it runs the timing cart instead (timing.vb and
probes.tsv in DIR, as guests/vb/guest's the_timing_cart test keeps them) on
Mednafen and on PROG, and compares the VSU ticks between each probe's two
marks; exit 0 when every probe is equal.

Each of the replay and native modes also reports how many samples of the
whole streams are equal from power on, with no alignment (the control case is
in them); --whole fails on any difference.

Exit 0 when every case of the replay and native modes is equal and every
control scores worse, 1 otherwise, 2 when nothing could be compared.
"""

import argparse
import math
import os
import signal
import struct
import subprocess
import sys
import time

RATE = 20_000_000 / 480


def read_tsv(path):
    rows = []
    with open(path) as f:
        head = None
        for line in f:
            line = line.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            cols = line.split("\t")
            if head is None:
                head = cols
                continue
            rows.append(dict(zip(head, cols)))
    return rows


def read_raw(path):
    with open(path, "rb") as f:
        data = f.read()
    n = len(data) // 4
    v = struct.unpack("<%dh" % (2 * n), data[: 4 * n])
    return list(v[0::2]), list(v[1::2])


def read_wav(path):
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError(path + ": not a WAV file")
    at, rate, chans, bits, pcm = 12, None, None, None, None
    while at + 8 <= len(data):
        cid, size = data[at : at + 4], struct.unpack("<I", data[at + 4 : at + 8])[0]
        body = data[at + 8 : at + 8 + size] if cid != b"data" else data[at + 8 :]
        if cid == b"fmt ":
            _, chans, rate, _, _, bits = struct.unpack("<HHIIHH", body[:16])
        elif cid == b"data":
            pcm = body[: size] if size and size <= len(body) else body
            break
        at += 8 + size + (size & 1)
    if pcm is None or bits != 16:
        raise ValueError(path + ": no 16-bit PCM data")
    n = len(pcm) // (2 * chans)
    v = struct.unpack("<%dh" % (chans * n), pcm[: 2 * chans * n])
    if chans == 1:
        return rate, list(v), list(v)
    return rate, list(v[0::chans]), list(v[1::chans])


def starts(left, right, gap, level=0):
    """The first sample of each burst of sound after at least gap quiet samples."""
    out, quiet = [], gap
    for i, (a, b) in enumerate(zip(left, right)):
        if abs(a) > level or abs(b) > level:
            if quiet >= gap:
                out.append(i)
            quiet = 0
        else:
            quiet += 1
    return out


def read_writes(path):
    out = []
    with open(path) as f:
        for line in f:
            t, a, v = line.split()
            out.append((int(t), int(a, 16), int(v, 16)))
    return out


def write_offsets(med_path, rel_path):
    """Each write's tick in Mednafen's log, and relift's tick minus Mednafen's for it, over the writes both
    logs hold (the runs stop at different times)."""
    med, rel = read_writes(med_path), read_writes(rel_path)
    if not med or any(m[1:] != r[1:] for m, r in zip(med, rel)):
        return None
    return [(m[0], r[0] - m[0]) for m, r in zip(med, rel)]


def offsets_in(offsets, start, length):
    """The least and greatest clock offset of the writes inside a case's span (in output samples)."""
    lo = hi = None
    for t, d in offsets:
        if start * 120 - 2000 * 120 <= t < (start + length) * 120:
            lo = d if lo is None else min(lo, d)
            hi = d if hi is None else max(hi, d)
    return lo, hi


def pick(found, nominal, window):
    """The burst nearest each nominal start, shifted by where the first case was found."""
    shift = found[0] - nominal[0]
    out = []
    for n in nominal:
        best = min(found, key=lambda f: abs(f - (n + shift)))
        out.append(best if abs(best - (n + shift)) <= window else None)
    return out


def native_case(med, rel, m0, r0, n, search):
    best = None
    for lag in range(-search, search + 1):
        a = m0 + lag
        if a < 0 or a + n > len(med[0]) or r0 + n > len(rel[0]):
            continue
        eq = 0
        for s in (0, 1):
            ms, rs = med[s], rel[s]
            eq += sum(1 for i in range(n) if ms[a + i] == rs[r0 + i])
        if best is None or eq > best[0]:
            best = (eq, lag)
        if eq == 2 * n:
            break
    if best is None:
        return None
    eq, lag = best
    a = m0 + lag
    first, peak = None, [0, 0]
    for i in range(n):
        for s in (0, 1):
            d = med[s][a + i] - rel[s][r0 + i]
            if d and first is None:
                first = (i, "LR"[s], med[s][a + i], rel[s][r0 + i])
            peak[s] = max(peak[s], abs(d))
    return {"lag": lag, "n": 2 * n, "equal": eq, "first": first, "max": peak}


def centered(v):
    m = sum(v) / len(v)
    return [x - m for x in v]


def resampled_case(med, rel, m0, r0, n, search):
    best = None
    rs = [centered(rel[s][r0 : r0 + n]) for s in (0, 1)]
    for lag in range(-search, search + 1):
        a = m0 + lag
        if a < 0 or a + n > len(med[0]):
            continue
        ms = [centered(med[s][a : a + n]) for s in (0, 1)]
        num = sum(x * y for s in (0, 1) for x, y in zip(ms[s], rs[s]))
        den = math.sqrt(sum(x * x for s in (0, 1) for x in ms[s]) * sum(y * y for s in (0, 1) for y in rs[s]))
        c = num / den if den else 0.0
        if best is None or c > best[0]:
            best = (c, lag, ms)
    if best is None:
        return None
    c, lag, ms = best
    rr = sum(y * y for s in (0, 1) for y in rs[s])
    g = sum(x * y for s in (0, 1) for x, y in zip(ms[s], rs[s])) / rr if rr else 0.0
    peak = max((abs(y) * abs(g) for s in (0, 1) for y in rs[s]), default=0.0) or 1.0
    err = [x - g * y for s in (0, 1) for x, y in zip(ms[s], rs[s])]
    mx = max((abs(e) for e in err), default=0.0)
    rms = math.sqrt(sum(e * e for e in err) / len(err)) if err else 0.0
    return {"lag": lag, "corr": c, "gain": g, "max_pct": 100 * mx / peak, "rms_pct": 100 * rms / peak}


def run_replay(args, writes, samples, out):
    here = os.path.dirname(os.path.abspath(__file__))
    vb = os.path.join(here, "..", "..", "..", "runtime", "guests", "vb")
    exe = os.path.abspath(os.path.join(args.work, "vsu-replay"))
    cc = os.environ.get("CC", "cc")
    subprocess.run([cc, "-std=c11", "-O2", "-I", vb, os.path.join(vb, "vsu.c"), os.path.join(here, "vsu-replay.c"),
                    "-o", exe], check=True)
    subprocess.run([exe, writes, str(samples), out], check=True)


def run_mednafen(args, rom, med_raw, med_wav, need, med_writes=None):
    home = os.path.abspath(os.path.join(args.work, "home"))
    os.makedirs(home, exist_ok=True)
    env = dict(os.environ)
    env.update(HOME=home, MEDNAFEN_HOME=home, SDL_VIDEODRIVER="offscreen", SDL_AUDIODRIVER="dummy")
    if med_raw:
        env["RELIFT_VSU_DUMP"] = med_raw
    if med_writes:
        env["RELIFT_VSU_WRITES"] = med_writes
    cmd = [args.mednafen, "-sound", "1", "-sound.driver", "sdl", "-sound.rate", "41667", "-nothrottle", "1",
           "-video.driver", "softfb", "-video.fs", "0", "-cheats", "0", "-vb.cpu_emulation", args.cpu]
    if med_wav:
        cmd += ["-soundrecord", med_wav]
    cmd.append(os.path.abspath(rom))
    with open(os.path.join(args.work, "mednafen.log"), "w") as log:
        p = subprocess.Popen(cmd, env=env, stdout=log, stderr=subprocess.STDOUT)
        end = time.time() + args.seconds
        watch = med_raw or med_wav
        while p.poll() is None and time.time() < end:
            if watch and os.path.exists(watch) and os.path.getsize(watch) >= 4 * need + 4096:
                time.sleep(0.5)
                break
            time.sleep(0.2)
        if p.poll() is None:
            p.send_signal(signal.SIGTERM)
            try:
                p.wait(10)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()


def marks(path):
    """The ticks of the timing cart's marks (writes to the stop register 0x580) in a write log."""
    with open(path) as f:
        return [int(p[0]) for p in (l.split() for l in f) if len(p) == 3 and int(p[1], 16) == 0x580]


def timing(args):
    """Runs the timing cart (timing.vb and probes.tsv in --dir) on both and compares each probe's ticks."""
    probes = read_tsv(os.path.join(args.dir, "probes.tsv"))
    rom = os.path.join(args.dir, "timing.vb")
    med_writes = os.path.abspath(os.path.join(args.work, "mednafen-timing.writes"))
    rel_writes = os.path.abspath(os.path.join(args.work, "relift-timing.writes"))
    for f in (med_writes, rel_writes):
        if os.path.exists(f):
            os.remove(f)
    seconds, args.seconds = args.seconds, min(args.seconds, 10)
    run_mednafen(args, rom, None, None, 0, med_writes)
    args.seconds = seconds
    env = dict(os.environ, RELIFT_VB_VSU_WRITES=rel_writes)
    subprocess.run([args.timing_relift, "--headless", "--no-audio", "--no-save", "--frames", "2"], env=env,
                   check=True, stdout=subprocess.DEVNULL)
    med, rel = marks(med_writes), marks(rel_writes)
    want = 2 * len(probes)
    if len(med) < want or len(rel) < want:
        print(f"timing: {len(med)} Mednafen marks and {len(rel)} relift marks, {want} needed")
        return 1
    bad = 0
    for i, p in enumerate(probes):
        m, r = med[2 * i + 1] - med[2 * i], rel[2 * i + 1] - rel[2 * i]
        same = "equal" if m == r else f"differs by {r - m} ticks ({4 * (r - m)} CPU clocks)"
        print(f"  {p['name']}: Mednafen {m} ticks, relift {r} ticks, {same}")
        bad += m != r
    print(f"timing: {len(probes) - bad}/{len(probes)} probes equal")
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mednafen")
    ap.add_argument("--relift", required=True)
    ap.add_argument("--dir", required=True)
    ap.add_argument("--mode", default="replay,native,resampled")
    ap.add_argument("--seconds", type=float, default=120)
    ap.add_argument("--search", type=int, default=48)
    ap.add_argument("--resampled-search", type=int, default=400)
    ap.add_argument("--whole", action="store_true", help="also require the whole streams equal from power on")
    ap.add_argument("--cpu", choices=("fast", "accurate"), default="fast",
                    help="Mednafen's V810 timing (vb.cpu_emulation); accurate adds fetch and cache clocks")
    ap.add_argument("--work", default="vsu-compare-work")
    ap.add_argument("--timing-relift", help="the relift build of the timing cart: compare its probes and nothing else")
    ap.add_argument("--med-raw", help="an existing Mednafen dump instead of running Mednafen")
    ap.add_argument("--med-wav", help="an existing Mednafen -soundrecord WAV instead of running Mednafen")
    ap.add_argument("--med-writes", help="an existing Mednafen write log instead of running Mednafen")
    ap.add_argument("--frames", type=int, default=0, help="relift frames to run (default: enough for every case)")
    args = ap.parse_args()
    os.makedirs(args.work, exist_ok=True)
    if args.timing_relift:
        return timing(args)
    rom = os.path.join(args.dir, "vsu.vb")
    cases = read_tsv(os.path.join(args.dir, "cases.tsv"))
    if not cases:
        print("no cases")
        return 2
    modes = [m.strip() for m in args.mode.split(",") if m.strip()]
    if not modes or any(m not in ("replay", "native", "resampled") for m in modes):
        print("--mode takes replay, native and resampled")
        return 2
    total = max(int(c["start"]) + int(c["length"]) + int(c["gap"]) for c in cases)
    med_raw = args.med_raw or os.path.abspath(os.path.join(args.work, "mednafen.raw"))
    med_wav = args.med_wav or os.path.abspath(os.path.join(args.work, "mednafen.wav"))
    med_writes = args.med_writes or os.path.abspath(os.path.join(args.work, "mednafen.writes"))
    if not (args.med_raw or args.med_wav or args.med_writes):
        if not args.mednafen:
            print("--mednafen or --med-raw/--med-wav/--med-writes is needed")
            return 2
        for f in (med_raw, med_wav, med_writes):
            if os.path.exists(f):
                os.remove(f)
        want_raw = "native" in modes or "replay" in modes
        run_mednafen(args, rom, med_raw if want_raw else None, med_wav if "resampled" in modes else None, total,
                     med_writes if "replay" in modes else None)
    rel_raw = os.path.abspath(os.path.join(args.work, "relift.raw"))
    rel_writes = os.path.abspath(os.path.join(args.work, "relift.writes"))
    if "native" in modes or "resampled" in modes:
        env = dict(os.environ, RELIFT_VB_VSU_RAW=rel_raw, RELIFT_VB_VSU_WRITES=rel_writes)
        frames = args.frames or int(total / RATE * 50) + 60
        subprocess.run([args.relift, "--headless", "--no-audio", "--frames", str(frames)], env=env, check=True,
                       stdout=subprocess.DEVNULL)
    bad = 0
    compared = 0
    dump_starts = None
    offsets = None
    if "native" in modes and os.path.exists(med_writes) and os.path.exists(rel_writes):
        offsets = write_offsets(med_writes, rel_writes)
        if offsets is None:
            print("native: the two write logs do not hold the same writes; no clock offsets")
    if "resampled" in modes and os.path.exists(med_raw):
        raw = read_raw(med_raw)
        dump_starts = starts(*raw, min(int(c["gap"]) for c in cases) // 2)
    for mode in ("replay", "native", "resampled"):
        if mode not in modes:
            continue
        search = 0 if mode == "replay" else args.search
        if mode == "resampled":
            if not os.path.exists(med_wav):
                print("resampled: no Mednafen recording")
                bad += 1
                continue
            mrate, ml, mr = read_wav(med_wav)
            if abs(mrate - RATE) > 1:
                print(f"resampled: Mednafen recorded at {mrate} Hz, not {RATE:.1f}")
            med = (ml, mr)
            rel = read_raw(rel_raw)
        elif not os.path.exists(med_raw) or mode == "replay" and not os.path.exists(med_writes):
            print(f"{mode}: no Mednafen dump or write log (is 0006-vsu-dump.patch applied?)")
            bad += 1
            continue
        else:
            med = read_raw(med_raw)
            if mode == "replay":
                rep_raw = os.path.abspath(os.path.join(args.work, "replay.raw"))
                run_replay(args, med_writes, len(med[0]), rep_raw)
                rel = read_raw(rep_raw)
            else:
                rel = read_raw(rel_raw)
        if mode != "resampled":
            n = min(len(med[0]), len(rel[0]))
            diff = [i for i in range(n) if med[0][i] != rel[0][i] or med[1][i] != rel[1][i]]
            where = f", first difference at sample {diff[0]}" if diff else ""
            print(f"  whole stream: {n - len(diff)}/{n} stereo samples equal from power on{where}")
            if diff and args.whole:
                bad += 1
        gap = min(int(c["gap"]) for c in cases) // 2
        if mode == "resampled" and dump_starts:
            sm = list(dump_starts)
            search = args.resampled_search
        elif mode == "resampled":
            level = max(64, 4 * max(map(abs, med[0][:2000] + med[1][:2000]), default=0))
            sm = starts(*med, gap, level)
            search = args.resampled_search
        else:
            sm = starts(*med, gap)
            dump_starts = dump_starts or list(sm)
        sr = sm if mode == "replay" else starts(*rel, gap)
        print(f"{mode}: Mednafen {len(med[0])} samples, {len(sm)} bursts;"
              f" relift {len(rel[0])} samples, {len(sr)} bursts; {len(cases)} cases")
        if not sm or not sr:
            bad += 1
            continue
        nominal = [int(c["start"]) for c in cases]
        sm = pick(sm, nominal, int(cases[0]["length"]) // 2)
        sr = pick(sr, nominal, int(cases[0]["length"]) // 2)
        index = {c["name"]: k for k, c in enumerate(cases)}
        results = {}
        for k, c in enumerate(cases):
            target = c.get("control") or c["name"]
            if mode == "replay" and c.get("control"):
                continue
            if sr[k] is None or sm[index[target]] is None:
                print(f"  {c['name']}: not found")
                bad += 1
                continue
            length = int(c["length"])
            margin = min(length // 8, 400)
            n = length - 2 * margin
            r0 = sr[k] + margin
            m0 = sm[index[target]] + margin
            if mode == "resampled":
                res = resampled_case(med, rel, m0, r0, n, search)
            else:
                res = native_case(med, rel, m0, r0, n, search)
            results[c["name"]] = res
            if res is None:
                print(f"  {c['name']}: out of range")
                bad += 1
                continue
            compared += 1
            tag = f"{c['name']} vs Mednafen {target}" if c.get("control") else c["name"]
            if mode != "resampled":
                ok = res["equal"] == res["n"]
                first = "" if ok else (f", first difference at +{res['first'][0]} {res['first'][1]}:"
                                       f" Mednafen {res['first'][2]} relift {res['first'][3]}")
                clocks = ""
                if mode == "native" and offsets and not c.get("control"):
                    lo, hi = offsets_in(offsets, int(c["start"]), int(c["length"]) + int(c["gap"]))
                    if lo is not None:
                        clocks = f", write clock offsets {lo}..{hi} ticks ({4 * lo}..{4 * hi} CPU clocks)"
                print(f"  {tag}: lag {res['lag']}, {res['equal']}/{res['n']} equal,"
                      f" max |d| L {res['max'][0]} R {res['max'][1]}{first}{clocks}")
                if not ok and not c.get("control"):
                    bad += 1
            else:
                print(f"  {tag}: lag {res['lag']}, corr {res['corr']:.5f}, gain {res['gain']:.4f},"
                      f" max |e| {res['max_pct']:.2f}%, RMS {res['rms_pct']:.3f}% of peak")
        for c in cases:
            if not c.get("control"):
                continue
            a, b = results.get(c["control"]), results.get(c["name"])
            if not a or not b:
                continue
            if mode != "resampled":
                worse = b["equal"] / b["n"] < a["equal"] / a["n"] - 0.05
                print(f"  control {c['name']}: {b['equal']}/{b['n']} equal against {a['equal']}/{a['n']}"
                      f" for {c['control']}: {'worse' if worse else 'NOT WORSE'}")
            else:
                worse = b["rms_pct"] > 4 * a["rms_pct"] + 0.5
                print(f"  control {c['name']}: RMS {b['rms_pct']:.3f}% against {a['rms_pct']:.3f}%"
                      f" for {c['control']}: {'worse' if worse else 'NOT WORSE'}")
            if not worse:
                bad += 1
    if not compared:
        return 2
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
