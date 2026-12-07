"""Cycles per guest function of a Windows image, native against lifted, from two `perf script` dumps.

    python3 -I win_profdiff.py --native NATIVE.script[.gz] --guest GUEST.dll
                               --lifted LIFTED.script[.gz] --image LIFTED.dll --host HOST.dll
                               (--pdb HOST.pdb | --procs PROCS.txt) [--top N] [--all]

Record both runs with `perf record -e cycles:u` and dump them with
`perf script --show-mmap-events -F comm,pid,tid,ip,dso,period`. GUEST.dll is the native image the guest loaded;
LIFTED.dll the lifted image of the same module (bin/), HOST.dll and HOST.pdb the module's host code it carries
(m/<n>/host.dll and host.pdb). PROCS.txt (`seg off size name` lines) replaces the PDB when there is none.

A native sample is named by the function of the guest's `.pdata` that holds it. A chained entry (UNW_FLAG_CHAININFO:
a hot/cold split, a shrink-wrapped part) is a part of its primary function, so its samples count there: read as a
function of its own, every split function shows a primary that native code seems never to run. A lifted sample is
named by the PDB procedure (S_GPROC32) that holds it, whose name `win_<guest address>[_partN]` gives the guest
function; the guest function counts under the `.pdata` primary that holds its entry. The two columns then name the
same functions, and `named` says what share of each side's samples got a name.
"""
import argparse
import bisect
import gzip
import re
import struct
import subprocess
import sys
from collections import Counter


class Pe:
    """Sections, image base and size, and exception directory of a PE32+ file."""

    def __init__(self, path):
        with open(path, "rb") as fh:
            self.b = fh.read()
        b = self.b
        pe = struct.unpack_from("<I", b, 0x3C)[0]
        nsec, opt = struct.unpack_from("<H", b, pe + 6)[0], struct.unpack_from("<H", b, pe + 20)[0]
        o = pe + 24
        self.base = struct.unpack_from("<Q", b, o + 24)[0]
        self.size = struct.unpack_from("<I", b, o + 56)[0]
        self.exc = struct.unpack_from("<II", b, o + 112 + 3 * 8)
        self.secs = []
        for i in range(nsec):
            s = o + opt + i * 40
            name = b[s:s + 8].rstrip(b"\0").decode("latin1")
            vs, va, rs, rp = struct.unpack_from("<IIII", b, s + 8)
            self.secs.append((name, va, vs, rp, rs))

    def off(self, rva):
        for _, va, vs, rp, rs in self.secs:
            if va <= rva < va + max(vs, rs):
                return rp + rva - va
        raise ValueError("rva %#x in no section" % rva)

    def section(self, name):
        found = [s for s in self.secs if s[0] == name]
        if len(found) != 1:
            raise ValueError("%d sections named %s" % (len(found), name))
        return found[0]


class Functions:
    """The .pdata functions of a PE, each part resolved to its primary entry."""

    def __init__(self, pe):
        rva, size = pe.exc
        ents = [struct.unpack_from("<III", pe.b, pe.off(rva) + i * 12) for i in range(size // 12)]
        self.ents = sorted((s, e) for s, e, _ in ents)
        self.starts = [s for s, _ in self.ents]
        unwind = {s: u for s, _, u in ents}
        self.primary = {}
        for s, _, _ in ents:
            p, hops = s, 0
            while hops < 32:
                u = pe.off(unwind[p] & ~1)
                flags, count = pe.b[u] >> 3, pe.b[u + 2]
                if not flags & 4:
                    break
                p = struct.unpack_from("<I", pe.b, u + 4 + ((count + 1) & ~1) * 2)[0]
                hops += 1
            self.primary[s] = p

    def of(self, rva):
        """The primary function holding rva, or None (a leaf function has no .pdata)."""
        i = bisect.bisect_right(self.starts, rva) - 1
        if i >= 0 and self.ents[i][0] <= rva < self.ents[i][1]:
            return self.primary[self.ents[i][0]]
        return None


def pdb_procs(pdb):
    out = subprocess.run(["llvm-pdbutil", "dump", "--symbols", pdb], capture_output=True, text=True, check=True).stdout
    procs, name = [], None
    for ln in out.splitlines():
        m = re.search(r"S_[GL]PROC32 \[size = \d+\] `([^`]*)`", ln)
        if m:
            name = m.group(1)
            continue
        m = re.search(r"addr = (\d+):(\d+), code size = (\d+)", ln)
        if m and name is not None:
            procs.append((int(m.group(1)), int(m.group(2)), int(m.group(3)), name))
            name = None
    return procs


def read_procs(path):
    with open(path) as fh:
        return [(int(a), int(b), int(c), d) for a, b, c, d in (ln.split() for ln in fh if ln.strip())]


class Lifted:
    """Names a sample of the lifted image by guest function entry (an rva of the guest image)."""

    def __init__(self, image, host, procs):
        self.image = image
        # The image carries host.dll whole, at one offset: the one that moves host.dll's lifted-code section (relift)
        # onto the image's.
        delta = image.section("relift")[1] - host.section("relift")[1]
        hs = {i + 1: s for i, s in enumerate(host.secs)}
        self.procs = sorted((hs[seg][1] + off + delta, size, name) for seg, off, size, name in procs if seg in hs)
        self.starts = [p[0] for p in self.procs]

    def of(self, rva):
        """('guest', entry rva) for lifted code, ('host', name) for other procedures, None for no procedure."""
        i = bisect.bisect_right(self.starts, rva) - 1
        if i < 0 or not self.procs[i][0] <= rva < self.procs[i][0] + self.procs[i][1]:
            return None
        name = self.procs[i][2]
        m = re.match(r"win_([0-9a-f]+)(?:_part\d+)?$", name)
        if m:
            return ("guest", int(m.group(1), 16) - self.image.base)
        return ("host", name)


SAMPLE = re.compile(r"^\s*(\S+)\s+(?:\d+/\d+\s+)?(\d+)\s+([0-9a-f]+) \((.*)\)\s*$")
MMAP = re.compile(r"\[0x([0-9a-f]+)\(0x[0-9a-f]+\) @ (?:0x0|0) .*\]: \S+ (.*)$")


def read_script(path, module):
    """The load address of the file named module (by basename) and the samples (comm, period, ip)."""
    op = gzip.open if path.endswith(".gz") else open
    base, samples = None, []
    with op(path, "rt", errors="replace") as fh:
        for ln in fh:
            if "PERF_RECORD_MMAP" in ln:
                m = MMAP.search(ln.rstrip())
                if m and base is None and re.split(r"[\\/]", m.group(2).strip())[-1].lower() == module.lower():
                    base = int(m.group(1), 16)
                continue
            m = SAMPLE.match(ln)
            if m:
                samples.append((m.group(1), int(m.group(2)), int(m.group(3), 16)))
    if base is None:
        raise SystemExit("%s: no mapping of %s" % (path, module))
    return base, samples


def tally(samples, base, size, name):
    cyc, cnt, named, total = Counter(), Counter(), 0, 0
    for _, period, ip in samples:
        if base <= ip < base + size:
            total += period
            k = name(ip - base)
            if k is not None:
                named += period
            cyc[k] += period
            cnt[k] += 1
    return cyc, cnt, named, total


def compare(guest, image, host, procs, native, lifted):
    fns = Functions(guest)
    low = Lifted(image, host, procs)

    def nat(rva):
        f = fns.of(rva)
        return ("fn", f) if f is not None else None

    def lif(rva):
        k = low.of(rva)
        if k is None:
            return None
        if k[0] == "guest":
            f = fns.of(k[1])
            return ("fn", f) if f is not None else ("leaf", k[1])
        return k

    nb, ns = native
    lb, ls = lifted
    n = tally(ns, nb, guest.size, nat)
    return n, tally(ls, lb, image.size, lif)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--native", required=True)
    ap.add_argument("--guest", required=True)
    ap.add_argument("--lifted", required=True)
    ap.add_argument("--image", required=True)
    ap.add_argument("--host", required=True)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--pdb")
    g.add_argument("--procs")
    ap.add_argument("--top", type=int, default=30)
    a = ap.parse_args(argv)
    guest, image, host = Pe(a.guest), Pe(a.image), Pe(a.host)
    procs = pdb_procs(a.pdb) if a.pdb else read_procs(a.procs)
    mod_n = re.split(r"[\\/]", a.guest)[-1]
    mod_l = re.split(r"[\\/]", a.image)[-1]
    (nc, ncnt, nnamed, ntot), (lc, lcnt, lnamed, ltot) = compare(
        guest, image, host, procs, read_script(a.native, mod_n), read_script(a.lifted, mod_l))
    print("native %s: %.1f Mcycles, %.1f%% named; lifted: %.1f Mcycles, %.1f%% named; lifted/native %.2f"
          % (mod_n, ntot / 1e6, 100.0 * nnamed / max(ntot, 1), ltot / 1e6, 100.0 * lnamed / max(ltot, 1),
             ltot / max(ntot, 1)))
    print("%-28s %12s %8s %12s %8s %7s" % ("function (guest rva)", "lifted Mcyc", "samples", "native Mcyc",
                                           "samples", "ratio"))
    keys = sorted(set(lc) | set(nc), key=lambda k: -(lc.get(k, 0)))
    for k in keys[:a.top]:
        label = "none" if k is None else ("%s %#x" % k if isinstance(k[1], int) else "%s %s" % k)
        r = lc.get(k, 0) / nc[k] if nc.get(k) else float("inf")
        print("%-28s %12.2f %8d %12.2f %8d %7.1f" % (label, lc.get(k, 0) / 1e6, lcnt.get(k, 0), nc.get(k, 0) / 1e6,
                                                    ncnt.get(k, 0), r))
    return 0


if __name__ == "__main__":
    sys.exit(main())
