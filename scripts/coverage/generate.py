#!/usr/bin/env python3
"""Regenerate the OS-guest coverage tables of docs/coverage from pinned upstream sources.

    generate.py write  [--table T ...] [--pins FILE] [--set KEY=VALUE ...]
    generate.py check  [--table T ...]
    generate.py latest [--json]
    generate.py bump   [--date YYYY-MM-DD]

Spec rows and the three header lines of each table come from the pinned
sources named in pins.tsv. Source files are fetched into the cache directory
at run time and never committed. The group column of the Linux and Windows
tables is relift's own grouping by name: groups/*.tsv holds the committed
names, and a name it does not know is grouped by a name rule.
"""
import argparse
import datetime
import json
import os
import re
import subprocess
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
COVERAGE = os.path.join(ROOT, "docs", "coverage")
PINS = os.path.join(HERE, "pins.tsv")
HEADERS = os.path.join(HERE, "headers")
GROUPS = os.path.join(HERE, "groups")

RAW = {
    "linux": "https://raw.githubusercontent.com/torvalds/linux/{pin}/{path}",
    "xnu": "https://raw.githubusercontent.com/apple-oss-distributions/xnu/{pin}/{path}",
    "windows": "https://raw.githubusercontent.com/j00ru/windows-syscalls/{pin}/{path}",
    "wasi": "https://raw.githubusercontent.com/WebAssembly/WASI/{pin}/{path}",
    "wasm": "https://raw.githubusercontent.com/WebAssembly/spec/{pin}/{path}",
}
REMOTE = {
    "linux": "https://github.com/torvalds/linux",
    "xnu": "https://github.com/apple-oss-distributions/xnu",
    "windows": "https://github.com/j00ru/windows-syscalls",
    "wasi": "https://github.com/WebAssembly/WASI",
    "wasm": "https://github.com/WebAssembly/spec",
}

LINUX_TABLES = {
    "syscalls-x86_64": ("arch/x86/entry/syscalls/syscall_64.tbl", None),
    "syscalls-i386": ("arch/x86/entry/syscalls/syscall_32.tbl", None),
    "syscalls-arm": ("arch/arm/tools/syscall.tbl", None),
    "syscalls-ppc32": ("arch/powerpc/kernel/syscalls/syscall.tbl", None),
    "syscalls-arm64": ("scripts/syscall.tbl", "arch/arm64/kernel/Makefile.syscalls"),
    "syscalls-riscv32": ("scripts/syscall.tbl", "arch/riscv/kernel/Makefile.syscalls"),
    "syscalls-riscv64": ("scripts/syscall.tbl", "arch/riscv/kernel/Makefile.syscalls"),
    "syscalls-mips-o32": ("arch/mips/kernel/syscalls/syscall_o32.tbl", None),
    "syscalls-mips-n32": ("arch/mips/kernel/syscalls/syscall_n32.tbl", None),
    "syscalls-mips-n64": ("arch/mips/kernel/syscalls/syscall_n64.tbl", None),
}
LINUX_ABIS = {
    "syscalls-x86_64": {"common", "64"},
    "syscalls-i386": {"i386"},
    "syscalls-arm": {"common", "eabi"},
    "syscalls-ppc32": {"common", "nospu", "32"},
    "syscalls-mips-o32": {"o32"},
    "syscalls-mips-n32": {"n32"},
    "syscalls-mips-n64": {"n64"},
}
MIPS_OFFSET = {"syscalls-mips-o32": 4000, "syscalls-mips-n32": 6000, "syscalls-mips-n64": 5000}

TABLES = {}
for _t in LINUX_TABLES:
    TABLES[_t] = ("linux", "linux/" + _t + ".tsv")
TABLES.update({
    "bsd-syscalls": ("xnu", "macos/bsd-syscalls.tsv"),
    "mach-traps": ("xnu", "macos/mach-traps.tsv"),
    "mig": ("xnu", "macos/mig.tsv"),
    "ntdll-syscalls": ("windows", "windows/ntdll-syscalls.tsv"),
    "wasi": ("wasi", "wasm/wasi.tsv"),
    "sections": ("wasm", "wasm/sections.tsv"),
})

BSD_OPTIONS_ON = {
    "SOCKETS", "SYSV_SEM", "SYSV_MSG", "SYSV_SHM", "NFSSERVER", "CONFIG_PERSONAS", "CONFIG_COALITIONS",
    "CONFIG_VFORK", "PSYNCH", "CONFIG_EXT_RESOLVER", "NETWORKING", "NECP", "SKYWALK", "SENDFILE",
    "CONFIG_MACF", "CONFIG_MEMORYSTATUS", "CONFIG_PROC_UUID_POLICY", "CONFIG_TELEMETRY", "CONFIG_CSR",
    "CONFIG_CODE_DECRYPTION",
}
MACH_DEFS_ON = {"__LP64__", "__arm64__"}
MIG_SUBSYSTEMS = [
    "mach_vm", "vm_map", "task", "thread_act", "mach_host", "host_priv", "host_security", "mach_port",
    "clock", "clock_priv", "processor", "processor_set", "semaphore", "mach_voucher", "restartable",
    "task_access", "mach_eventlink",
]
MACH_ARM_TRAP_NAMES = {"ABSTIME": "mach_absolute_time", "CONTTIME": "mach_continuous_time"}
WASI_THREADS_ROW = ("thread-spawn", "wasi.thread-spawn", "threads")


def read_pins(path=PINS):
    pins = {}
    with open(path, encoding="utf-8") as f:
        for line in f:
            if not line.strip() or line.startswith("#"):
                continue
            k, v = line.rstrip("\n").split("\t", 1)
            pins[k] = v
    return pins


def write_pins(pins, path=PINS):
    with open(path, encoding="utf-8") as f:
        lines = f.read().splitlines()
    out = []
    for line in lines:
        if line.strip() and not line.startswith("#"):
            k = line.split("\t", 1)[0]
            line = k + "\t" + pins[k]
        out.append(line)
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(out) + "\n")


class Fetcher:
    def __init__(self, cache, offline=False):
        self.cache = cache
        self.offline = offline

    def get(self, kind, pin, path):
        local = os.path.join(self.cache, kind, pin, path)
        if not os.path.exists(local):
            if self.offline:
                raise SystemExit("not in the cache: " + local)
            url = RAW[kind].format(pin=pin, path=path)
            os.makedirs(os.path.dirname(local), exist_ok=True)
            data = None
            for attempt in range(4):
                try:
                    req = urllib.request.Request(url, headers={"User-Agent": "relift-coverage-generate"})
                    with urllib.request.urlopen(req, timeout=120) as r:
                        data = r.read()
                    break
                except Exception as e:
                    last = e
            if data is None:
                raise SystemExit("cannot fetch %s: %s" % (url, last))
            with open(local + ".part", "wb") as f:
                f.write(data)
            os.replace(local + ".part", local)
        with open(local, encoding="utf-8") as f:
            return f.read()


def load_groups(name):
    exact = {}
    over = {}
    with open(os.path.join(GROUPS, name + ".tsv"), encoding="utf-8") as f:
        next(f)
        for line in f:
            t, n, g = line.rstrip("\n").split("\t")
            if t == "*":
                exact[n] = g
            else:
                over[(t, n)] = g
    return exact, over


LINUX_RULES = [
    (r"sock|send|recv|bind|listen|accept|connect|shutdown", "net"),
    (r"^(msg|sem|shm|mq_|futex)|ipc", "ipc"),
    (r"sig|kill", "signals"),
    (r"key", "keys"),
    (r"time|clock|timer|sleep|alarm|nanosleep", "time"),
    (r"mmap|munmap|mprotect|mremap|madvise|mlock|munlock|mincore|brk|mbind|membarrier|msync|pkey|numa|page|mseal|memfd|^mem", "memory"),
    (r"stat|open|read|write|seek|dir|mount|link|attr|notify|sync|chmod|chown|mkdir|rename|unlink|file|^fs|^fd|^io_|splice|dup|pipe|poll|select|truncate|fallocate|fadvise|access|chroot|chdir|quota|swap|^tee$|^cachestat$", "file system"),
]
WINDOWS_RULES = [
    (r"Alpc|Port", "ALPC and LPC ports"),
    (r"Transaction|Enlistment|ResourceManager|Tm[A-Z]", "Transactions"),
    (r"Key|Registry|Hive", "Registry"),
    (r"Thread|Wait|Worker|Apc|Yield|Delay", "Threads"),
    (r"Virtual|Memory|Section|Page|Allocate", "Memory"),
    (r"Process|Job", "Processes"),
    (r"Debug", "Debug"),
    (r"File|Io|Directory|Pipe|Mailslot|Device", "File and I/O"),
    (r"Token|Security|Access|Privilege|Audit", "Security"),
    (r"Power|Boot|Shutdown|Firmware", "Power and system"),
    (r"Event|Mutant|Semaphore|Timer|Object|Handle|Close|Duplicate", "Objects and synchronization"),
]


def rule_group(name, rules, default):
    for pat, g in rules:
        if re.search(pat, name):
            return g
    return default


def split_tbl(text):
    for line in text.splitlines():
        if line.strip() and not line.lstrip().startswith("#"):
            yield line.split()


def makefile_abis(text, bits):
    abis = {"common", bits}
    for line in text.splitlines():
        m = re.match(r"syscall_abis_(32|64)\s*\+=\s*(.*)", line)
        if m and m.group(1) == bits:
            abis.update(m.group(2).split())
    return abis


def linux_rows(table, pin, fetch, groups):
    exact, over = groups
    path, makefile = LINUX_TABLES[table]

    def group(name):
        if (table, name) in over:
            return over[(table, name)]
        if name in exact:
            return exact[name]
        return rule_group(name, LINUX_RULES, "process")

    if makefile:
        bits = "32" if table == "syscalls-riscv32" else "64"
        abis = makefile_abis(fetch.get("linux", pin, makefile), bits)
    else:
        abis = LINUX_ABIS[table]
    offset = MIPS_OFFSET.get(table, 0)
    rows = []
    for f in split_tbl(fetch.get("linux", pin, path)):
        if f[1] in abis:
            rows.append((str(int(f[0]) + offset), f[2], group(f[2])))
    if table == "syscalls-arm":
        text = fetch.get("linux", pin, "arch/arm/include/uapi/asm/unistd.h")
        base = int(re.search(r"#define\s+__ARM_NR_BASE\s+\(__NR_SYSCALL_BASE\+(0x[0-9a-fA-F]+)\)", text).group(1), 16)
        for m in re.finditer(r"#define\s+__ARM_NR_(\w+)\s+\(__ARM_NR_BASE\+(\d+)\)", text):
            rows.append((hex(base + int(m.group(2))), m.group(1), group(m.group(1))))
        entry = fetch.get("linux", pin, "arch/arm/kernel/entry-armv.S")
        for name, address in re.findall(r"^(__kuser_\w+):[ \t]*@[ \t]*(0x[0-9a-fA-F]{8})\b", entry, re.M):
            rows.append((hex(int(address, 16)), name, group(name)))
    return rows


def conditional(lines, truth):
    stack = []
    active = True
    for line in lines:
        m = re.match(r"\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)", line)
        if not m:
            yield active, line
            continue
        kind, rest = m.group(1), re.sub(r"/\*.*?\*/", "", m.group(2)).strip()
        if kind in ("if", "ifdef", "ifndef"):
            c = truth(kind, rest)
            stack.append([active, c, c])
            active = active and c
        elif kind == "elif":
            outer, taken, _ = stack[-1]
            c = (not taken) and truth("if", rest)
            stack[-1] = [outer, taken or c, c]
            active = outer and c
        elif kind == "else":
            outer, taken, _ = stack[-1]
            stack[-1] = [outer, True, not taken]
            active = outer and not taken
        else:
            active = stack.pop()[0]
        yield None, line


def bsd_rows(pin, fetch):
    text = fetch.get("xnu", pin, "bsd/kern/syscalls.master")

    def truth(kind, rest):
        sym = re.findall(r"\w+", rest)[0]
        return (sym not in BSD_OPTIONS_ON) if kind == "ifndef" else (sym in BSD_OPTIONS_ON)

    rows = {}
    for active, line in conditional(text.splitlines(), truth):
        m = re.match(r"(\d+)\s+(\w+)\s+(\w+)\s+\{\s*[^;{}]*?\b(\w+)\s*\(", line)
        if not active or not m:
            continue
        num = int(m.group(1))
        name = m.group(4)
        if num == 0:
            rows[num] = (num, "syscall", "indirect")
        elif name in ("enosys", "nosys"):
            rows[num] = (num, name, "unused")
        else:
            rows[num] = (num, name, m.group(2))
    return [(str(k),) + rows[k][1:] for k in sorted(rows)]


def mach_rows(pin, fetch):
    text = fetch.get("xnu", pin, "osfmk/kern/syscall_sw.c")
    body = text.split("mach_trap_table[MACH_TRAP_TABLE_COUNT] = {", 1)[1].split("\n};", 1)[0]

    def truth(kind, rest):
        return any(t in MACH_DEFS_ON for t in re.findall(r"\w+", rest))

    rows = []
    for active, line in conditional(body.splitlines(), truth):
        m = re.match(r"/\*\s*(\d+)\s*\*/\s*MACH_TRAP\((\w+),", line.strip())
        if active and m and m.group(2) != "kern_invalid":
            rows.append((m.group(1), m.group(2), "mach_trap_table"))
    traps = fetch.get("xnu", pin, "osfmk/mach/arm/traps.h")
    for m in re.finditer(r"#define\s+MACH_ARM_TRAP_(\w+)\s+\((-\d+)\)", traps):
        name = MACH_ARM_TRAP_NAMES.get(m.group(1), m.group(1).lower())
        rows.append((m.group(2), name + " (arm64 trap)", "machine-dependent"))
    return rows


class Cpp:
    def __init__(self, defs):
        self.defs = dict(defs)
        self.funcs = {}

    def known(self, name):
        return name in self.defs or name in self.funcs

    def define(self, rest):
        m = re.match(r"(\w+)\(([^)]*)\)\s*(.*)", rest)
        if m:
            self.funcs[m.group(1)] = ([a.strip() for a in m.group(2).split(",")], m.group(3).strip())
            self.defs.pop(m.group(1), None)
            return
        m = re.match(r"(\w+)\s*(.*)", rest)
        self.defs[m.group(1)] = m.group(2).strip()
        self.funcs.pop(m.group(1), None)

    def truth(self, kind, rest):
        if kind == "ifdef":
            return self.known(rest.split()[0])
        if kind == "ifndef":
            return not self.known(rest.split()[0])
        expr = re.sub(r"defined\s*\(\s*(\w+)\s*\)|defined\s+(\w+)",
                      lambda m: "1" if self.known(m.group(1) or m.group(2)) else "0", rest)

        def ident(m):
            v = self.defs.get(m.group(0))
            return "1" if v is not None and v in ("", "1") else (v if v and v.isdigit() else "0")

        expr = re.sub(r"[A-Za-z_]\w*", ident, expr)
        expr = expr.replace("&&", " and ").replace("||", " or ")
        expr = re.sub(r"!(?!=)", " not ", expr)
        return bool(eval(expr, {"__builtins__": {}}))

    def expand(self, text, depth=0):
        if depth > 30:
            return text
        out = []
        i = 0
        word_re = re.compile(r"[A-Za-z_]\w*")
        while i < len(text):
            m = word_re.match(text, i)
            if not m:
                out.append(text[i])
                i += 1
                continue
            word = m.group(0)
            j = m.end()
            if word in self.funcs:
                k = j
                while k < len(text) and text[k] in " \t\n":
                    k += 1
                if k < len(text) and text[k] == "(":
                    level = 0
                    args = []
                    cur = ""
                    n = k
                    while n < len(text):
                        c = text[n]
                        if c == "(":
                            level += 1
                            if level > 1:
                                cur += c
                        elif c == ")":
                            level -= 1
                            if level == 0:
                                args.append(cur.strip())
                                break
                            cur += c
                        elif c == "," and level == 1:
                            args.append(cur.strip())
                            cur = ""
                        else:
                            cur += c
                        n += 1
                    params, body = self.funcs[word]
                    args = [self.expand(a, depth + 1) for a in args]
                    sub = dict(zip(params, args))
                    body = re.sub(r"\b(\w+)\b", lambda mm: sub.get(mm.group(1), mm.group(1)), body)
                    body = re.sub(r"\s*##\s*", "", body)
                    out.append(self.expand(body, depth + 1))
                    i = n + 1
                    continue
            if self.defs.get(word):
                out.append(self.expand(self.defs[word], depth + 1))
            else:
                out.append(word)
            i = j
        return "".join(out)


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def mig_rows(pin, fetch):
    rows = []
    for name in MIG_SUBSYSTEMS:
        text = strip_comments(fetch.get("xnu", pin, "osfmk/mach/%s.defs" % name))
        cpp = Cpp({"PRIVATE": "1", "__LP64__": "1"})
        kept = []
        for active, line in conditional(text.splitlines(), cpp.truth):
            if active is None:
                continue
            if not active:
                continue
            m = re.match(r"\s*#\s*define\s+(.*)", line)
            if m:
                cpp.define(m.group(1).strip())
            elif not re.match(r"\s*#", line):
                kept.append(line)
        flat = cpp.expand("\n".join(kept))
        sub = re.search(r"\bsubsystem\b(.*?)\b(\d+)\s*;", flat, re.S)
        pos = int(sub.group(2))
        for m in re.finditer(r"^\s*(simpleroutine|routine|skip)\b\s*(\w*)", flat[sub.end():], re.M):
            if m.group(1) != "skip":
                rows.append((str(pos), m.group(2), name))
            pos += 1
    return rows


def windows_rows(pins, fetch, groups):
    exact, _ = groups
    data = json.loads(fetch.get("windows", pins["windows.head"], "x64/json/nt-per-system.json"))
    build = data[pins["windows.family"]][pins["windows.build"]]
    out = []
    for n, i in sorted(build.items(), key=lambda kv: kv[1]):
        g = exact.get(n) or rule_group(n, WINDOWS_RULES, "System and other")
        out.append(("0x%04x" % i, n, g))
    return out


def wasi_rows(pins, fetch):
    text = fetch.get("wasi", pins["wasi.commit"], pins["wasi.path"])
    rows = []
    for m in re.finditer(r"\(@interface func \(export \"(\w+)\"\)", text):
        n = m.group(1)
        rows.append((n, "wasi_snapshot_preview1." + n, n.split("_")[0]))
    rows.sort()
    rows.append(WASI_THREADS_ROW)
    return rows


def section_rows(pins, fetch):
    text = fetch.get("wasm", pins["wasm.tag"], "document/core/binary/modules.rst")
    block = text.split("The following section ids are used:", 1)[1]
    rows = []
    for m in re.finditer(r"^\s*(\d+)\s+:ref:`([^<`]*?)\s*<", block, re.M):
        name = "".join(w.capitalize() for w in m.group(2).replace(" section", "").split())
        rows.append((m.group(1), name, "module"))
    return rows


def rows_for(table, pins, fetch):
    kind = TABLES[table][0]
    if kind == "linux":
        return linux_rows(table, pins["linux.tag"], fetch, load_groups("linux"))
    if table == "bsd-syscalls":
        return bsd_rows(pins["xnu.tag"], fetch)
    if table == "mach-traps":
        return mach_rows(pins["xnu.tag"], fetch)
    if table == "mig":
        return mig_rows(pins["xnu.tag"], fetch)
    if table == "ntdll-syscalls":
        return windows_rows(pins, fetch, load_groups("windows"))
    if table == "wasi":
        return wasi_rows(pins, fetch)
    return section_rows(pins, fetch)


def windows_build_number(column):
    with open(os.path.join(HERE, "windows-builds.tsv"), encoding="utf-8") as f:
        next(f)
        for line in f:
            c, n = line.rstrip("\n").split("\t")
            if c == column:
                return n
    raise SystemExit("windows-builds.tsv has no build number for column " + column)


def derive(pins):
    pins = dict(pins)
    if "windows.build" in pins:
        pins["windows.label"] = pins["windows.build"].split(" ", 1)[1]
        pins["windows.number"] = windows_build_number(pins["windows.build"])
        pins["windows.head8"] = pins["windows.head"][:8]
    return pins


def render(table, pins, rows):
    pins = derive(pins)
    with open(os.path.join(HEADERS, table + ".hdr"), encoding="utf-8") as f:
        text = f.read()
    values = dict(pins)
    values["count"] = str(len(rows))
    values["last_id"] = rows[-1][0] if table == "bsd-syscalls" else ""
    values["wasi_count"] = str(len(rows) - 1)
    values["wasm_major"] = pins.get("wasm.tag", "wg-0.0").split("-")[1].split(".")[0]
    values["wasm_version"] = pins.get("wasm.tag", "wg-0.0").split("-")[1]
    text = re.sub(r"\{([a-z0-9_.]+)\}", lambda m: values[m.group(1)], text)
    return text + "".join("\t".join(r) + "\n" for r in rows)


def generate(table, pins, fetch):
    return render(table, pins, rows_for(table, pins, fetch))


def tags(remote, pattern):
    out = subprocess.run(["git", "ls-remote", "--tags", remote, pattern], check=True,
                         capture_output=True, text=True).stdout
    return [l.split("refs/tags/", 1)[1] for l in out.splitlines() if "^{}" not in l]


def head(remote, ref):
    out = subprocess.run(["git", "ls-remote", remote, ref], check=True, capture_output=True, text=True).stdout
    return out.split("\t", 1)[0] if out else ""


def vkey(s):
    return [int(x) for x in re.findall(r"\d+", s)]


def newest_linux(tag_list):
    c = [t for t in tag_list if re.fullmatch(r"v\d+\.\d+", t)]
    return max(c, key=vkey)


def newest_xnu(tag_list):
    c = [t for t in tag_list if re.fullmatch(r"xnu-\d+(\.\d+)*", t)]
    return max(c, key=vkey)


def newest_wasm(tag_list):
    c = [t for t in tag_list if re.fullmatch(r"wg-\d+\.\d+", t)]
    return max(c, key=vkey)


def latest(pins, fetch):
    out = {}
    out["linux.tag"] = newest_linux(tags(REMOTE["linux"], "v[0-9]*"))
    out["xnu.tag"] = newest_xnu(tags(REMOTE["xnu"], "xnu-*"))
    head_sha = head(REMOTE["windows"], "HEAD")
    data = json.loads(fetch.get("windows", head_sha, "x64/json/nt-per-system.json"))
    family = pins["windows.family"]
    out["windows.head"] = head_sha
    out["windows.family"] = family
    out["windows.build"] = list(data[family])[-1]
    out["wasi.commit"] = pins["wasi.commit"]
    out["wasi.path"] = pins["wasi.path"]
    branch = head(REMOTE["wasi"], "refs/heads/wasi-0.1")
    new_path = "preview1/witx/wasi_snapshot_preview1.witx"
    have = re.findall(r'\(@interface func \(export "(\w+)"\)', fetch.get("wasi", pins["wasi.commit"], pins["wasi.path"]))
    want = re.findall(r'\(@interface func \(export "(\w+)"\)', fetch.get("wasi", branch, new_path))
    if have != want:
        out["wasi.commit"] = branch
        out["wasi.path"] = new_path
    out["wasm.tag"] = newest_wasm(tags(REMOTE["wasm"], "wg-*"))
    return out


def table_paths(selected):
    return selected or list(TABLES)


def cmd_write(args, pins, fetch):
    for k, v in (s.split("=", 1) for s in args.set or []):
        pins[k] = v
    for t in table_paths(args.table):
        text = generate(t, pins, fetch)
        path = os.path.join(args.out or COVERAGE, TABLES[t][1])
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(text)
        print("wrote", path)


def cmd_check(args, pins, fetch):
    bad = 0
    for t in table_paths(args.table):
        with open(os.path.join(COVERAGE, TABLES[t][1]), encoding="utf-8", newline="") as f:
            have = f.read()
        want = generate(t, pins, fetch)
        if have != want:
            bad += 1
            print("differs:", t)
        else:
            print("same:", t)
    return 1 if bad else 0


def cmd_bump(args, pins, fetch):
    new = latest(pins, fetch)
    today = args.date or datetime.date.today().isoformat()
    touched = {k for k, v in new.items() if pins.get(k) != v}
    if not touched:
        print("pins are current")
        return 0
    pins.update(new)
    if touched & {"xnu.tag"}:
        pins["xnu.retrieved"] = today
    if touched & {"windows.head", "windows.build"}:
        pins["windows.retrieved"] = today
    if touched & {"wasi.commit", "wasi.path"}:
        pins["wasi.threads_date"] = today
    write_pins(pins, args.pins)
    for k in sorted(touched):
        print("bumped %s to %s" % (k, new[k]))
    args.table = None
    cmd_write(args, pins, fetch)
    return 0


def cmd_latest(args, pins, fetch):
    new = latest(pins, fetch)
    changed = {k: v for k, v in new.items() if pins.get(k) != v}
    if args.json:
        print(json.dumps(changed, sort_keys=True))
    else:
        for k in sorted(new):
            print("%s\t%s\t%s" % (k, pins.get(k, ""), new[k]))
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("command", choices=["write", "check", "latest", "bump"])
    p.add_argument("--table", action="append", choices=sorted(TABLES))
    p.add_argument("--cache", default=os.environ.get("RELIFT_COVERAGE_CACHE", os.path.join(os.environ.get("XDG_CACHE_HOME") or os.path.join(os.path.expanduser("~"), ".cache"), "relift-coverage-sources")))
    p.add_argument("--offline", action="store_true")
    p.add_argument("--out")
    p.add_argument("--pins", default=PINS)
    p.add_argument("--set", action="append")
    p.add_argument("--json", action="store_true")
    p.add_argument("--date")
    args = p.parse_args(argv)
    pins = read_pins(args.pins)
    fetch = Fetcher(args.cache, args.offline)
    return {"write": cmd_write, "check": cmd_check, "latest": cmd_latest, "bump": cmd_bump}[args.command](args, pins, fetch) or 0


if __name__ == "__main__":
    sys.exit(main())
