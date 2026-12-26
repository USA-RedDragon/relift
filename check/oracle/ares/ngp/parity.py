#!/usr/bin/env python3
"""Frame and audio parity of relift's Neo Geo Pocket guest against ngp-oracle.

For each cartridge: builds it with relift, runs the build headless with
--frame-log and --audio-log, runs ngp-oracle (ares) with the same input
script, and reports the first frame whose picture differs, the first frame
whose work RAM differs, and the first audio sample of the TLCS-900/H driven
sound (T6W28 writes and DAC) that differs. Local only: the carts are not
redistributable. Run with python3 -I.
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
DEFAULT_INPUT = HERE / "default-input.txt"


def read_log(path):
    rows = []
    with open(path) as f:
        next(f, None)
        for line in f:
            c = line.rstrip("\n").split("\t")
            if len(c) >= 5:
                rows.append({"picture": c[1], "ram": c[2], "samples": int(c[3]), "audio": c[4]})
    return rows


def first_sample_diff(a, b):
    try:
        x = Path(a).read_bytes()
        y = Path(b).read_bytes()
    except OSError:
        return None
    n = min(len(x), len(y)) // 4
    if x[:4 * n] == y[:4 * n]:
        return None
    lo, hi = 0, n
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if x[4 * lo:4 * mid] == y[4 * lo:4 * mid]:
            lo = mid
        else:
            hi = mid
    return lo


def first(rows_r, rows_a, key):
    for i, (r, a) in enumerate(zip(rows_r, rows_a)):
        if r[key] != a[key]:
            return i
    if len(rows_r) != len(rows_a):
        return min(len(rows_r), len(rows_a))
    return None


def build(relift, cache, cart, work, log):
    name = cart.stem
    d = work / "build" / name
    shutil.rmtree(d, ignore_errors=True)
    d.mkdir(parents=True)
    shutil.rmtree(cache / "projects" / name, ignore_errors=True)
    with open(log, "w") as out:
        for args in (["import", str(cart)], ["--package.appimage", "never", "build"]):
            r = subprocess.run([relift, "--cache-dir", str(cache)] + args, cwd=d, stdout=out, stderr=subprocess.STDOUT)
            if r.returncode != 0:
                return None
    exe = None
    for line in Path(log).read_text(errors="replace").splitlines():
        if line.strip().startswith("output:"):
            exe = Path(line.split("output:", 1)[1].strip())
    return exe if exe and exe.exists() else None


def run_cart(a, cart, work):
    name = cart.stem
    w = work / name
    shutil.rmtree(w, ignore_errors=True)
    w.mkdir(parents=True)
    res = {"cart": name}
    script = a.input.read_text() if a.input else ""
    script = ",".join(s.strip() for s in script.replace("\n", ",").split(",") if s.strip() and not s.strip().startswith("#"))
    ores = subprocess.run(
        [a.oracle, "--rom", str(cart), "--out", str(w / "ares"), "--frames", str(a.frames)] + (["--input", script] if script else [])
        + (["--no-bus-wait", "--bus-speed", "1"] if a.no_bus_wait else []),
        capture_output=True, text=True, timeout=a.timeout)
    if ores.returncode != 0:
        res["error"] = "oracle: " + ores.stderr.strip()[-200:]
        return res
    meta = json.loads((w / "ares" / "meta.json").read_text())
    res["oracle_stop"] = meta.get("stop", "")
    res["z80_psg_writes"] = meta.get("z80_psg_writes", 0)
    res["cpu_psg_writes"] = meta.get("cpu_psg_writes", 0)
    exe = a.exe_dir / cart.stem if a.exe_dir else None
    if exe is None or not exe.exists():
        exe = build(a.relift, a.cache, cart, work, w / "build.log")
    if exe is None or not Path(exe).exists():
        res["error"] = "relift build failed (see build.log)"
        return res
    env = dict(os.environ, RELIFT_REPORT_DIR=str(w))
    if script:
        env["RELIFT_INPUT_SCRIPT"] = script
    rr = subprocess.run(
        [str(exe), "--headless", "--frames", str(a.frames), "--no-audio", "--stats", "--frame-log", str(w / "relift.tsv"),
         "--audio-log", str(w / "relift.s16"), "--picture-log", str(w / "relift.rgb")], cwd=w, env=env, capture_output=True, text=True, timeout=a.timeout)
    res["relift_rc"] = rr.returncode
    m = re.search(r"repeat interrupts (\d+)", rr.stderr)
    res["repeat_irqs"] = int(m.group(1)) if m else None
    rows_r = read_log(w / "relift.tsv")
    rows_a = read_log(w / "ares" / "frames.tsv")
    res["frames"] = [len(rows_r), len(rows_a)]
    res["picture"] = first(rows_r, rows_a, "picture")
    res["ram"] = first(rows_r, rows_a, "ram")
    res["audio_sample"] = first_sample_diff(w / "relift.s16", w / "ares" / "audio-cpu.s16")
    res["samples"] = [sum(r["samples"] for r in rows_r), sum(r["samples"] for r in rows_a)]
    res["pictures_equal"] = sum(1 for r, o in zip(rows_r, rows_a) if r["picture"] == o["picture"])
    return res


def fmt(v):
    return "-" if v is None else str(v)


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("carts", nargs="+", type=Path)
    p.add_argument("--oracle", default=os.environ.get("RELIFT_NGP_ORACLE", str(Path.home() / ".cache/relift/ngp-oracle/bin/ngp-oracle")))
    p.add_argument("--relift", default="relift")
    p.add_argument("--cache", type=Path, help="relift --cache-dir for the builds")
    p.add_argument("--exe-dir", type=Path, help="use built programs <dir>/<cart stem> instead of building")
    p.add_argument("--work", type=Path, required=True)
    p.add_argument("--frames", type=int, default=300)
    p.add_argument("--input", type=Path, default=DEFAULT_INPUT)
    p.add_argument("--no-input", action="store_true")
    p.add_argument("--no-bus-wait", action="store_true", help="ares with relift's bus timing: no wait states, one clock per fetch (a measurement, not parity)")
    p.add_argument("--timeout", type=int, default=600)
    p.add_argument("--json", type=Path)
    a = p.parse_args()
    if a.no_input:
        a.input = None
    if a.exe_dir:
        a.exe_dir = a.exe_dir.resolve()
    a.oracle = str(Path(a.oracle).resolve())
    if a.cache is None:
        a.cache = a.work / "cache"
    a.work.mkdir(parents=True, exist_ok=True)
    results = []
    print("cart\tframes\tfirst_picture_diff\tpictures_equal\tfirst_ram_diff\tfirst_sample_diff\tsamples\tcpu_psg_writes\tz80_psg_writes\tnote")
    for cart in a.carts:
        r = run_cart(a, cart.resolve(), a.work.resolve())
        results.append(r)
        note = r.get("error", "") or r.get("oracle_stop", "")
        if r.get("relift_rc"):
            note = (note + " relift rc %d" % r["relift_rc"]).strip()
        if r.get("repeat_irqs"):
            note = (note + " %d interrupts between repeat rounds" % r["repeat_irqs"]).strip()
        fr = r.get("frames", [0, 0])
        sm = r.get("samples", [0, 0])
        print("%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s" % (
            r["cart"], "%d/%d" % (fr[0], fr[1]), fmt(r.get("picture")), fmt(r.get("pictures_equal")), fmt(r.get("ram")),
            fmt(r.get("audio_sample")), "%d/%d" % (sm[0], sm[1]), fmt(r.get("cpu_psg_writes")), fmt(r.get("z80_psg_writes")),
            note), flush=True)
    differ = [r for r in results if r.get("pictures_equal") != r.get("frames", [0, 0])[0] or r.get("ram") is not None]
    print("# %d carts differ from ares, all unexplained until traced; the repeat-interrupt count is a note, not a cause"
          % len(differ), flush=True)
    if a.json:
        a.json.write_text(json.dumps(results, indent=1) + "\n")
    return 0 if all("error" not in r for r in results) else 1


if __name__ == "__main__":
    sys.exit(main())
