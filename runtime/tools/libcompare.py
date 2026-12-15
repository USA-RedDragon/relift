#!/usr/bin/env python3
"""libcompare.py CASES.toml [--lib LIB] [--ref-lib LIB] [--report JSON]: run a library's exports on captured inputs
and compare what they write against a reference.

The library under test is a native host library: a lifted library built by `relift build` (library mode), or any
shared object. The reference is a captured output file per output buffer (`ref`) or another library run on the same
arguments (`--ref-lib`, the vendor's own build on a machine that may have it). Nothing about the library is assumed
beyond its C exports, so the same cases check a lifted library, a native rebuild or a mock.

A case file:

    lib = "libfoo.so"                  # optional, relative to the file; --lib wins

    [[case]]
    name = "scale"
    export = "scale"                   # the exported function
    args = ["in:input.f32", "out:16", "i32:4", "f32:2.0"]
    ret = "i32"                        # i32 (default), u32, i64, u64, f32, f64 or void
    expect_ret = 0                     # optional: the return value must be this
    ref = "scale.f32"                  # one captured output file per output buffer, in order (a string or a list)
    type = "f32"                       # element type of the outputs: bytes (default), u8, i16, u16, i32, u32, f16, f32, f64
    mode = "abs"                       # exact (default), abs (max |got - want| <= tol) or rms (rms of the difference <= tol)
    tol = 0.001

Arguments: `in:FILE` (a pointer to a copy of the file's bytes), `out:N` (a pointer to N zeroed bytes the export
writes; compared), `inout:FILE` (a copy of the file's bytes that the export writes; compared), and scalars
`i32:`, `u32:`, `i64:`, `u64:`, `f32:`, `f64:`. File names are relative to the case file.

Each output is compared as raw bytes in `exact` mode (a NaN compares equal to the same bits) and as numbers in `abs`
and `rms` (a NaN against a number is a difference). The line for a case gives the number of differing elements, the
largest absolute difference, the rms of the difference and of the reference, and where the first difference is.
Exit status: 0 all cases pass, 1 some case fails, 2 the case file, a file or the library could not be used.
"""
import argparse
import ctypes
import json
import math
import os
import struct
import sys
import tomllib

SCALARS = {
    "i32": (ctypes.c_int32, int),
    "u32": (ctypes.c_uint32, int),
    "i64": (ctypes.c_int64, int),
    "u64": (ctypes.c_uint64, int),
    "f32": (ctypes.c_float, float),
    "f64": (ctypes.c_double, float),
}
RETS = dict(SCALARS, void=(None, None))
# element type -> (struct format char, size)
ELEMS = {
    "bytes": ("B", 1),
    "u8": ("B", 1),
    "i16": ("h", 2),
    "u16": ("H", 2),
    "i32": ("i", 4),
    "u32": ("I", 4),
    "f16": ("e", 2),
    "f32": ("f", 4),
    "f64": ("d", 8),
}
MODES = ("exact", "abs", "rms")


class Bad(Exception):
    """The case file, a file it names or the library cannot be used (exit status 2)."""


def read_file(base, name):
    path = os.path.join(base, name)
    try:
        with open(path, "rb") as f:
            return f.read()
    except OSError as e:
        raise Bad(f"{name}: {e.strerror}")


def parse_args(case, base):
    """The argument list of `case`: (kind, value) with `in` and `out` buffers resolved."""
    out = []
    for a in case.get("args", []):
        kind, _, rest = str(a).partition(":")
        if kind in ("in", "inout"):
            out.append((kind, read_file(base, rest)))
        elif kind == "out":
            try:
                n = int(rest)
            except ValueError:
                raise Bad(f"case {case['name']}: out:{rest} is not a byte count")
            if n < 0 or n > 1 << 30:
                raise Bad(f"case {case['name']}: out:{rest} is not a byte count")
            out.append(("out", n))
        elif kind in SCALARS:
            try:
                out.append((kind, SCALARS[kind][1](rest)))
            except ValueError:
                raise Bad(f"case {case['name']}: {a} is not a {kind}")
        else:
            raise Bad(f"case {case['name']}: unknown argument kind {kind!r} in {a!r}")
    return out


def load_cases(path):
    try:
        with open(path, "rb") as f:
            doc = tomllib.load(f)
    except OSError as e:
        raise Bad(f"{path}: {e.strerror}")
    except tomllib.TOMLDecodeError as e:
        raise Bad(f"{path}: {e}")
    base = os.path.dirname(os.path.abspath(path))
    cases = []
    for i, c in enumerate(doc.get("case", [])):
        c = dict(c)
        c.setdefault("name", f"case{i + 1}")
        if "export" not in c:
            raise Bad(f"case {c['name']}: the key export is missing")
        c["ret"] = c.get("ret", "i32")
        if c["ret"] not in RETS:
            raise Bad(f"case {c['name']}: ret {c['ret']!r} is not one of {', '.join(RETS)}")
        c["type"] = c.get("type", "bytes")
        if c["type"] not in ELEMS:
            raise Bad(f"case {c['name']}: type {c['type']!r} is not one of {', '.join(ELEMS)}")
        c["mode"] = c.get("mode", "exact")
        if c["mode"] not in MODES:
            raise Bad(f"case {c['name']}: mode {c['mode']!r} is not one of {', '.join(MODES)}")
        if c["mode"] != "exact" and "tol" not in c:
            raise Bad(f"case {c['name']}: mode {c['mode']} needs tol")
        if c["mode"] != "exact" and c["type"] in ("bytes",):
            c["type"] = "u8"
        c["tol"] = float(c.get("tol", 0.0))
        refs = c.get("ref", [])
        c["ref"] = [refs] if isinstance(refs, str) else list(refs)
        c["_args"] = parse_args(c, base)
        c["_refs"] = [read_file(base, r) for r in c["ref"]]
        cases.append(c)
    return doc.get("lib"), base, cases


def open_lib(path):
    try:
        return ctypes.CDLL(os.path.abspath(path))
    except OSError as e:
        raise Bad(f"{path}: {e}")


def call(lib, case):
    """Runs the export once; returns (return value, [output bytes])."""
    try:
        fn = getattr(lib, case["export"])
    except AttributeError:
        raise Bad(f"case {case['name']}: no export {case['export']} in the library")
    rt = RETS[case["ret"]][0]
    fn.restype = rt
    cargs, bufs, types = [], [], []
    for kind, v in case["_args"]:
        if kind in SCALARS:
            cargs.append(SCALARS[kind][0](v))
        elif kind == "out":
            b = ctypes.create_string_buffer(max(v, 1))
            bufs.append((b, v))
            cargs.append(ctypes.cast(b, ctypes.c_void_p))
        else:
            b = ctypes.create_string_buffer(v, max(len(v), 1))
            if kind == "inout":
                bufs.append((b, len(v)))
            cargs.append(ctypes.cast(b, ctypes.c_void_p))
    for a in cargs:
        types.append(type(a) if not isinstance(a, ctypes.c_void_p) else ctypes.c_void_p)
    fn.argtypes = types
    r = fn(*cargs)
    return r, [bytes(b.raw[:n]) for b, n in bufs]


def elements(data, etype):
    ch, size = ELEMS[etype]
    n = len(data) // size
    return list(struct.unpack("<%d%s" % (n, ch), data[: n * size])), size


def compare(got, want, etype, mode, tol):
    """The numbers for one output: differing elements, max abs and rms difference, rms of the reference."""
    res = {"bytes": len(got), "expected_bytes": len(want), "differ": 0, "max_abs": 0.0, "rms": 0.0, "ref_rms": 0.0,
           "first": None, "ok": True, "unit": "bytes" if etype == "bytes" else "elements"}
    if len(got) != len(want):
        res["ok"] = False
        res["differ"] = abs(len(got) - len(want))
        res["why"] = f"{len(got)} bytes, expected {len(want)}"
        return res
    if mode == "exact":
        if etype == "bytes":
            for i, (a, b) in enumerate(zip(got, want)):
                if a != b:
                    res["differ"] += 1
                    if res["first"] is None:
                        res["first"] = {"index": i, "got": a, "want": b}
            ga, wa = elements(got, "u8")[0], elements(want, "u8")[0]
        else:
            ch, size = ELEMS[etype]
            ga, _ = elements(got, etype)
            wa, _ = elements(want, etype)
            for i in range(len(ga)):
                if got[i * size:(i + 1) * size] != want[i * size:(i + 1) * size]:
                    res["differ"] += 1
                    if res["first"] is None:
                        res["first"] = {"index": i, "got": ga[i], "want": wa[i]}
    else:
        ga, _ = elements(got, etype)
        wa, _ = elements(want, etype)
    sq = ref_sq = 0.0
    for i, (a, b) in enumerate(zip(ga, wa)):
        an, bn = isinstance(a, float) and math.isnan(a), isinstance(b, float) and math.isnan(b)
        if an or bn:
            if mode != "exact":
                if an and bn:
                    continue
                res["differ"] += 1
                res["max_abs"] = math.inf
                if res["first"] is None:
                    res["first"] = {"index": i, "got": a, "want": b}
            continue
        d = abs(a - b)
        if mode != "exact" and d > 0:
            res["differ"] += 1
            if res["first"] is None:
                res["first"] = {"index": i, "got": a, "want": b}
        res["max_abs"] = max(res["max_abs"], d)
        sq += d * d
        ref_sq += b * b
    n = max(len(ga), 1)
    res["rms"] = math.sqrt(sq / n)
    res["ref_rms"] = math.sqrt(ref_sq / n)
    if mode == "exact":
        res["ok"] = res["differ"] == 0
    elif mode == "abs":
        res["ok"] = res["max_abs"] <= tol
    else:
        res["ok"] = res["rms"] <= tol and res["max_abs"] != math.inf
    return res


def describe(res, etype, mode):
    unit = "bytes" if etype == "bytes" else "elements"
    if res.get("why"):
        return res["why"]
    if res["differ"] == 0 and res["ok"] and mode == "exact":
        return f"{unit} equal ({res['bytes']} bytes)"
    parts = [f"{res['differ']}/{res['bytes'] if etype == 'bytes' else res['bytes'] // ELEMS[etype][1]} {unit} differ",
             f"max abs {res['max_abs']:.6g}", f"rms {res['rms']:.6g} (reference rms {res['ref_rms']:.6g})"]
    if res["first"] is not None:
        f = res["first"]
        where = "byte" if etype == "bytes" else "element"
        parts.append(f"first at {where} {f['index']}: got {f['got']!r}, want {f['want']!r}")
    return ", ".join(parts)


def run_case(case, lib, ref_lib):
    r, outs = call(lib, case)
    out = {"name": case["name"], "export": case["export"], "ret": r, "ok": True, "outputs": [], "problems": []}
    if "expect_ret" in case and r != case["expect_ret"]:
        out["ok"] = False
        out["problems"].append(f"returned {r}, expected {case['expect_ret']}")
    if ref_lib is not None:
        want_ret, wants = call(ref_lib, case)
        if "expect_ret" not in case and want_ret != r:
            out["ok"] = False
            out["problems"].append(f"returned {r}, the reference returned {want_ret}")
    else:
        wants = case["_refs"]
        if wants and len(wants) != len(outs):
            raise Bad(f"case {case['name']}: {len(wants)} reference files for {len(outs)} output buffers")
    for i, want in enumerate(wants):
        res = compare(outs[i], want, case["type"], case["mode"], case["tol"])
        res["index"] = i
        out["outputs"].append(res)
        out["ok"] = out["ok"] and res["ok"]
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description="Compare a library's outputs on captured inputs against a reference.")
    ap.add_argument("cases", help="the case file (TOML)")
    ap.add_argument("--lib", help="the library under test (overrides lib in the case file)")
    ap.add_argument("--ref-lib", help="a reference library run on the same arguments, instead of ref files")
    ap.add_argument("--report", help="write the results as JSON to this file")
    a = ap.parse_args(argv)
    try:
        lib_name, base, cases = load_cases(a.cases)
        lib_path = a.lib or (os.path.join(base, lib_name) if lib_name else None)
        if not lib_path:
            raise Bad("no library: give --lib or lib = ... in the case file")
        lib = open_lib(lib_path)
        ref_lib = open_lib(a.ref_lib) if a.ref_lib else None
        results = []
        for c in cases:
            res = run_case(c, lib, ref_lib)
            results.append(res)
            if res["ok"]:
                detail = "; ".join(describe(o, c["type"], c["mode"]) for o in res["outputs"]) or "no outputs compared"
                print(f"ok   {res['name']}: {detail}")
            else:
                bits = list(res["problems"])
                for o in res["outputs"]:
                    if not o["ok"]:
                        bits.append(f"output {o['index']}: {describe(o, c['type'], c['mode'])}")
                print(f"FAIL {res['name']}: " + "; ".join(bits))
    except Bad as e:
        print(f"libcompare: {e}", file=sys.stderr)
        return 2
    if a.report:
        with open(a.report, "w") as f:
            json.dump({"lib": lib_path, "ref_lib": a.ref_lib, "cases": results}, f, indent=1, default=str)
    failed = sum(not r["ok"] for r in results)
    print(f"{len(results) - failed}/{len(results)} cases pass")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
