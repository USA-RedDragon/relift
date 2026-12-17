"""Inventory first-party raw exits. Optional BASE OVERLAY args support a sparse proof checkout."""
from collections import Counter
from pathlib import Path
import re
import subprocess
import sys

base, overlay = (tuple(map(Path, sys.argv[1:])) if sys.argv[1:]
                 else (Path(__file__).resolve().parents[3],) * 2)

allowed = {
    "runtime/core/fault.c": 1,  # async self-write fault: don't acquire runtime locks
    "runtime/core/fault_exit.h": 1,  # POSIX signal/fault helper: must terminate without stdio or sinks
    "runtime/core/finish.c": 1,  # final hard-stop primitive
    "runtime/core/sched.c": 3,  # FP/stack/fiber corruption guards
    "runtime/core/wstamp.c": 1,  # failure restoring a protected mapping
    "runtime/cpus/arm64/fp.c": 1,  # checked-build MXCSR invariant
    "runtime/guests/gc/gxvk.c": 1,  # fault callback: copy worker returned without publishing
    "runtime/guests/linux/hostproc_posix.c": 2,  # failed dup2 or execve after committing guest fd map
    "runtime/guests/switch/nvn/nvn_obj.c": 1,  # fault handlers can enter lookups
    "runtime/guests/wasm/webgpu.c": 1,  # broken static API binding table
    "runtime/host/ios_sdl3.c": 1,  # outer CRT exit after generated finish and iOS flush
    "runtime/hosts/ps4/personality.c": 1,  # unsupported unwinding
}
# Required calls in the reviewed unsafe contexts, not just file-wide totals.
required = {
    ("runtime/guests/gc/gxvk.c", "rendezvous"): ("rl_fault_fatal", 1),  # land_copy runs inside a fault handler
    ("runtime/core/fault_exit.h", "rl_fault_fatal"): ("_exit", 1),  # do not enter cleanup or the CRT
    ("runtime/guests/linux/hostproc_posix.c", "hio_exec"): ("_exit", 2),  # runtime FILEs can now name guest files
}
strip = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\[\s\S]|[^"\\])*"|\'(?:\\[\s\S]|[^\'\\])*\'')
raw = re.compile(r'\b(?:exit|_exit|abort)\s*\(')
finalizing = re.compile(r'\b(?:rl_finish_exit|rl_process_exit|rl_finish_main|exit)\s*\(')
paths = set(subprocess.check_output(["git", "-C", base, "ls-files", "runtime"], text=True).splitlines())
paths.update(allowed)
counts = Counter()
missing_sites = []
for name in sorted(paths):
    p = Path(name)
    if p.suffix not in ('.c', '.h', '.cpp', '.cc', '.inc') or set(p.parts) & {'tests', 'devtests', 'third_party', 'tools', 'demo', 'assets'}:
        continue
    src = overlay / name if (overlay / name).is_file() else base / name
    c = strip.sub(lambda m: '\n' * m[0].count('\n') + ' ', src.read_text(errors='replace')) if src.is_file() else ""
    for m in raw.finditer(c):
        counts[name] += 1
        print(f'{name}:{c.count(chr(10), 0, m.start()) + 1}: {m[0]}')
    for (path, fn), (callee, n) in required.items():
        if path != name:
            continue
        body = re.search(rf'^\S[^\n]*\b{fn}\s*\([^\n;]*\)\s*\{{(.*?)^\}}', c, re.M | re.S)
        if not body or len(re.findall(rf'\b{callee}\s*\(', body[1])) != n or finalizing.search(body[1]):
            missing_sites.append(f'{name}:{fn} must use {callee} ({n}) without finalizing')
extra = counts - Counter(allowed)
missing = Counter(allowed) - counts
for site in missing_sites:
    print(site)
print(f'Checked {sum(counts.values())} direct calls; unexpected={dict(extra)} missing={dict(missing)}')
raise SystemExit(bool(extra or missing or missing_sites))
