#!/usr/bin/env python3
"""Runs the corpus cases of ci_cases.toml through relift: for each ROM,
`relift import` and `relift build` in a project of its own, then the built
program with `--case` (the case's pass protocol, graded by the device
library's harness). Both the release and development executables run
only lifted guest code.

  python3 -I ci_corpus.py --relift BIN --roms DIR --work DIR [--jobs N]

DIR for --roms holds the c-sp game-boy-test-roms v7.0 release; with
--fetch it is downloaded there first and its sha256 checked. The ROMs are
never part of the repository. A case with local = true names a ROM that gen_roms.py
writes. Exit status 0 when every case passes.
Each subprocess is limited by the CPU time it uses, not by wall-clock time, so
the result does not depend on machine load. Standard library only.
"""

import argparse
import concurrent.futures as cf
import hashlib
import os
import re
import resource
import runpy
import shutil
import subprocess
import sys
import tempfile
import time
import tomllib
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
RELEASE = "https://github.com/c-sp/game-boy-test-roms/releases/download/v7.0/game-boy-test-roms-v7.0.zip"
RELEASE_SHA256 = "b9a9d7a1075aa35a3d07c07c34974048672d8520dca9e07a50178f5860c3832c"
VERDICT = re.compile(r"relift-gb: (pass|fail|unsupported): (.*)")
STATS = re.compile(r"relift-gb stats: (.*)")


def fetch(roms, members=None):
    os.makedirs(roms, exist_ok=True)
    if members is None and os.path.isfile(os.path.join(roms, "README.md")):
        return
    with tempfile.TemporaryDirectory(dir=roms) as tmp:
        zpath = os.path.join(tmp, "release.zip")
        urllib.request.urlretrieve(RELEASE, zpath)
        with open(zpath, "rb") as f:
            digest = hashlib.file_digest(f, "sha256").hexdigest()
        if digest != RELEASE_SHA256:
            sys.exit(f"{RELEASE}: sha256 {digest}, expected {RELEASE_SHA256}")
        with zipfile.ZipFile(zpath) as z:
            z.extractall(roms, members=members)


CAPTURE_PREFIX = "gbc-hw-tests/"


def hardware_captures(roms, paths, fetch_missing):
    """Validate and fetch only explicitly pinned public hardware captures."""
    members = sorted({p for p in paths if p.startswith(CAPTURE_PREFIX)})
    if not members:
        return
    with open(os.path.join(HERE, "ci_hardware_captures.toml"), "rb") as f:
        catalogue = tomllib.load(f)
    for member in members:
        name = member.removeprefix(CAPTURE_PREFIX)
        expected = catalogue["sha256"].get(name)
        if expected is None:
            raise ValueError(f"hardware fixture is not pinned: {member}")
        path = os.path.join(roms, member)
        if os.path.isfile(path):
            with open(path, "rb") as f:
                digest = hashlib.file_digest(f, "sha256").hexdigest()
            if digest != expected:
                raise ValueError(f"{path}: sha256 {digest}, expected {expected}")
            continue
        if not fetch_missing:
            raise FileNotFoundError(f"{path}: use --fetch for the pinned hardware fixture")
        with urllib.request.urlopen(catalogue["source"] + name, timeout=30) as response:
            data = response.read(65537)
        if len(data) > 65536:
            raise ValueError(f"{member}: hardware fixture exceeds 64 KiB")
        digest = hashlib.sha256(data).hexdigest()
        if digest != expected:
            raise ValueError(f"{member}: sha256 {digest}, expected {expected}")
        parent = os.path.dirname(path)
        os.makedirs(parent, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=parent) as tmp:
            stage = os.path.join(tmp, "capture")
            with open(stage, "wb") as f:
                f.write(data)
            os.replace(stage, path)


def spec(case, roms):
    lines = [f"protocol={case['protocol']}"]
    if "timeout_frames" in case:
        lines.append(f"frames={case['timeout_frames']}")
    if "timeout_cycles" in case:
        lines.append(f"cycles={case['timeout_cycles']}")
    for k in ("marker", "addr", "expect", "clock_hz", "done_pc"):
        if k in case:
            lines.append(f"{k}={case[k]:#x}")
    for k in ("capture", "pass_text", "region", "input", "expect_hex", "cart", "mode", "gains", "edge_signs", "periods", "audio_samples", "device"):
        if k in case:
            lines.append(f"{k}={case[k]}")
    if "audible" in case:
        lines.append(f"audible={'true' if case['audible'] else 'false'}")
    texts = case.get("fail_text", [])
    for t in [texts] if isinstance(texts, str) else texts:
        lines.append(f"fail_text={t}")
    for r in case.get("refs", []):
        lines.append(f"ref={os.path.join(roms, r)}")
    for s, e in case.get("skip", []):
        lines.append(f"skip={s}-{e}")
    return "\n".join(lines) + "\n"


BUILD_CPU_SECONDS = 900
RUN_CPU_SECONDS = 300
BACKSTOP_SECONDS = 3600


def run(cmd, env, cwd=None, cpu=RUN_CPU_SECONDS):
    """Runs cmd with a limit on the CPU time each of its processes may use, so
    that a slow or busy machine does not fail a case; a hang that uses no CPU
    ends at the wall-clock backstop."""

    with subprocess.Popen(
        cmd, env=env, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, errors="replace"
    ) as p:
        resource.prlimit(p.pid, resource.RLIMIT_CPU, (cpu, cpu))
        try:
            so, se = p.communicate(timeout=BACKSTOP_SECONDS)
        except subprocess.TimeoutExpired:
            p.kill()
            p.communicate()
            return -9, "", "no progress within the wall-clock backstop"
        return p.returncode, so, se


def battery_cycle(game, proj, hw, case, env):
    """Check a fresh SRAM session, a saved reopen, and a no-save control."""
    want_size = case["save_size"]
    cells = case.get("save_cells", [])
    with tempfile.TemporaryDirectory(dir=proj) as work:
        save = os.path.join(work, "cart.sav")
        cmd = [game, "--headless", "--no-audio", "--no-learn", "--model", hw,
               "--frames", str(case["timeout_frames"])]

        def launched(label, flag, expected):
            rc, so, se = run(cmd + flag, env)
            result = VERDICT.search(so)
            want = rf"frame [0-9a-f]{{16}} serial {expected}"
            if rc or not result or result.group(1) != "pass" or not re.fullmatch(want, result.group(2)):
                got = result.group(2) if result else (se or so).strip()[-180:]
                return f"{label}: exit {rc}, want serial {expected}, got {got}"
            return None

        via_save = ["--save", save]
        if why := launched("fresh", via_save, "N"):
            return "fail", why
        if not want_size:
            if os.path.lexists(save):
                return "fail", "volatile cartridge created a save"
            if why := launched("volatile reopen", via_save, "N"):
                return "fail", why
            if os.path.lexists(save):
                return "fail", "volatile cartridge created a save on reopen"
        else:
            if not os.path.isfile(save) or os.stat(save).st_size != want_size:
                return "fail", f"battery save did not contain {want_size} bytes"
            with open(save, "rb") as f:
                before = f.read()
            mask = case.get("save_mask", 0xFF)
            for offset, value in cells:
                if before[offset] & mask != value:
                    return "fail", f"save byte {offset:#x}={before[offset]:02x}, want {value:02x} under {mask:02x}"
            if why := launched("battery reopen", via_save, "R"):
                return "fail", why
            with open(save, "rb") as f:
                reopened = f.read()
            if len(reopened) != want_size or any((a ^ b) & mask for a, b in zip(before, reopened)):
                return "fail", "reopen changed stored cartridge RAM bits"
            if why := launched("without save", ["--no-save"], "N"):
                return "fail", why
            with open(save, "rb") as f:
                if f.read() != reopened:
                    return "fail", "no-save control changed the battery file"
    return "pass", "battery reopen and no-save control agree"


def one_rom(args, index, rom, cases):
    env = dict(os.environ, RELIFT_CACHE_DIR=os.path.join(args.work, "cache"), RELIFT_JOBS="1")
    env.setdefault("RELIFT_PACKAGE_APPIMAGE", "never")
    name = f"rom{index:03d}"
    proj = os.path.join(args.work, "projects", name)
    os.makedirs(proj, exist_ok=True)
    path = os.path.join(args.local, rom) if cases[0].get("local") else os.path.join(args.roms, rom)
    cli = [args.relift, "-q"]
    if args.runtime_dir:
        cli.extend(["--runtime-dir", args.runtime_dir])
    import_rc, import_so, import_se = run(cli + ["import", path], env, proj, BUILD_CPU_SECONDS)
    game = os.path.join(args.work, "cache", "projects", name, "build", "host", name)
    results = []
    for dev in (False, True):
        kind = "dev" if dev else "release"
        t0 = time.monotonic()
        rc, so, se = import_rc, import_so, import_se
        if rc == 0:
            rc, so, se = run(cli + ["build"] + (["--dev"] if dev else []), env, proj, BUILD_CPU_SECONDS)
            if rc == 0:
                rc, so, se = run([sys.executable, "-I", os.path.join(HERE, "../../../../scripts/ci/check_gb_device_symbols.py"),
                                  os.environ.get("NM", "nm"), game], env)
        built = time.monotonic() - t0
        for case in cases:
            cid = case["id"]
            if rc != 0:
                results.append((cid, kind, "build", (se or so).strip()[-300:], ""))
                continue
            if "save_size" in case:
                hw = case.get("hardware", case["mode"])
                t1 = time.monotonic()
                verdict, detail = battery_cycle(game, proj, hw, case, env)
                print(f"{cid}: {kind} build {built:.0f}s run {time.monotonic() - t1:.0f}s", file=sys.stderr, flush=True)
                results.append((cid, kind, verdict, detail, ""))
                continue
            sp = os.path.join(proj, "case.txt")
            with open(sp, "w") as f:
                f.write(spec(case, args.local if case.get("local") else args.roms))
            hw = case.get("hardware", case["mode"])
            t1 = time.monotonic()
            run_args = [game, "--case", sp, "--model", hw, "--stats"]
            if case.get("expect_stop") or case.get("no_learn"):
                run_args.append("--no-learn")
            crc, cso, cse = run(run_args, env)
            print(f"{cid}: {kind} build {built:.0f}s run {time.monotonic() - t1:.0f}s", file=sys.stderr, flush=True)
            m = VERDICT.search(cso)
            verdict = m.group(1) if m else "crash"
            detail = m.group(2) if m else (cse or cso).strip()[-300:]
            if crc == 70:
                stop = re.search(r"^(?:summary: |\[relift error stop\] missed code: )(.*)$", cse, re.M)
                verdict, detail = "stopped", stop.group(1) if stop else cse.strip()[-300:]
            elif crc != 0 and verdict == "pass":
                verdict, detail = "error", f"the program printed pass but exited with {crc}: {detail}"
            if expected := case.get("expect_stop"):
                if verdict == "stopped" and expected in detail:
                    verdict = "pass"
                else:
                    verdict, detail = "fail", f"expected a stop naming {expected}, got {verdict}: {detail}"
            s = STATS.search(cse)
            results.append((cid, kind, verdict, detail, s.group(1) if s else ""))
    shutil.rmtree(proj, ignore_errors=True)
    return results


def dealt(roms, cost, parts):
    """Deals `roms` to `parts` lists, the costliest first, each to the part
    whose ROMs cost the least so far (`cost`: the seconds of ci_costs.toml),
    so the parts take about as long. The same ROMs always deal the same
    way."""
    out = [[] for _ in range(parts)]
    total = [0] * parts
    for r in sorted(roms, key=lambda r: (-cost(r), r)):
        i = total.index(min(total))
        out[i].append(r)
        total[i] += cost(r)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--relift", required=True)
    ap.add_argument("--runtime-dir", type=os.path.abspath, help="use this runtime checkout with a relocated CLI")
    ap.add_argument("--roms", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--fetch", action="store_true")
    source = ap.add_mutually_exclusive_group()
    source.add_argument("--cases")
    source.add_argument("--rustyboi-select", help="TOML selectors for pinned Rustyboi manifests")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    ap.add_argument("--only", help="run only the cases whose id this regular expression finds")
    ap.add_argument("--part", help="PART/PARTS: run only the ROMs dealt to part PART of PARTS")
    args = ap.parse_args()
    args.relift = os.path.abspath(args.relift)
    args.roms = os.path.abspath(args.roms)
    args.work = os.path.abspath(args.work)
    args.local = os.path.join(args.work, "local-roms")
    if args.rustyboi_select:
        adapter = runpy.run_path(os.path.join(HERE, "ci_rustyboi_manifest.py"))
        with open(args.rustyboi_select, "rb") as f:
            cases = adapter["selected_cases"](tomllib.load(f)["select"])
    else:
        subprocess.run([sys.executable, "-I", os.path.join(HERE, "gen_roms.py"), args.local], check=True)
        with open(args.cases or os.path.join(HERE, "ci_cases.toml"), "rb") as f:
            cases = tomllib.load(f)["case"]
    if args.only:
        cases = [c for c in cases if re.search(args.only, c["id"])]
    by_rom = {}
    for c in cases:
        by_rom.setdefault(c["rom"], []).append(c)

    def size(rom):
        base = args.local if by_rom[rom][0].get("local") else args.roms
        return os.path.getsize(os.path.join(base, rom))

    if args.part:
        part, parts = (int(n) for n in args.part.split("/"))
        if not 1 <= part <= parts:
            ap.error("--part requires 1 <= PART <= PARTS")
        with open(os.path.join(HERE, "ci_costs.toml"), "rb") as f:
            costs = tomllib.load(f)
        median = sorted(costs.values())[len(costs) // 2]
        mine = dealt(list(by_rom), lambda r: costs.get(r, median), parts)[part - 1]
        by_rom = {r: by_rom[r] for r in mine}
    if not by_rom:
        ap.error("no ROMs selected")
    if args.rustyboi_select:
        if args.fetch:
            fetch(args.roms, sorted(by_rom))
        for rom in by_rom:
            size(rom)
    else:
        paths = {
            name
            for group in by_rom.values()
            for case in group
            for name in ([case["rom"]] if not case.get("local") else []) + case.get("refs", [])
        }
        if args.fetch and any(not name.startswith(CAPTURE_PREFIX) for name in paths):
            fetch(args.roms)
        hardware_captures(args.roms, paths, args.fetch)
    first = sorted(by_rom)[0]
    results = one_rom(args, 0, first, by_rom.pop(first))

    queue = sorted(by_rom.items(), key=lambda kv: (-size(kv[0]), kv[0]))
    with cf.ThreadPoolExecutor(args.jobs) as ex:
        futs = [ex.submit(one_rom, args, i + 1, r, cs) for i, (r, cs) in enumerate(queue)]
        for fu in futs:
            results.extend(fu.result())
    failed = {"release": 0, "dev": 0}
    totals = {"release": 0, "dev": 0}
    for cid, kind, verdict, detail, stats in sorted(results):
        totals[kind] += 1
        if verdict != "pass":
            failed[kind] += 1
            print(f"{verdict:9} {kind:7} {cid}  {detail[:200]}")
        if stats and verdict != "pass":
            print(f"          {stats}")
    for kind in totals:
        print(f"{kind}: {totals[kind] - failed[kind]} of {totals[kind]} cases pass")
    return 1 if any(failed.values()) else 0


if __name__ == "__main__":
    sys.exit(main())
