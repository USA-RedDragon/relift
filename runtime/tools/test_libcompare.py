"""Tests libcompare.py: python3 -I runtime/tools/test_libcompare.py

Builds small C libraries in a scratch folder (a reference and variants of it), writes case files and input captures
beside them, and checks the verdict, the numbers and the exit status libcompare gives for each.
"""
import io
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from contextlib import redirect_stdout, redirect_stderr

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import libcompare  # noqa: E402

REF_C = r"""
#include <stdint.h>
#include <string.h>
int scale(const float *in, float *out, int n, float k) {
    for (int i = 0; i < n; i++) out[i] = in[i] * k;
    return 0;
}
int copy(const uint8_t *in, uint8_t *out, int n) { memcpy(out, in, n); return n; }
int two(const uint8_t *in, uint8_t *a, uint8_t *b, int n) {
    for (int i = 0; i < n; i++) { a[i] = in[i]; b[i] = (uint8_t)(in[i] + 1); }
    return 0;
}
int64_t big(int64_t x, double d) { return x * 2 + (int64_t)d; }
int inplace(uint8_t *buf, int n) { for (int i = 0; i < n; i++) buf[i] ^= 0xff; return 0; }
"""

# The candidate differs: scale is off by a tiny amount, copy flips one byte, two is the same, big the same.
CAND_C = REF_C.replace("out[i] = in[i] * k;", "out[i] = in[i] * k + 0.001f;").replace(
    "memcpy(out, in, n); return n;", "memcpy(out, in, n); if (n > 3) out[3] ^= 1; return n;"
)

NAN_C = r"""
#include <math.h>
int scale(const float *in, float *out, int n, float k) {
    for (int i = 0; i < n; i++) out[i] = NAN;
    return 0;
}
"""


def build(d, name, src):
    c = os.path.join(d, name + ".c")
    so = os.path.join(d, name + ".so")
    with open(c, "w") as f:
        f.write(src)
    subprocess.run(["clang", "-O1", "-shared", "-fPIC", "-o", so, c, "-lm"], check=True)
    return so


def floats(*xs):
    return struct.pack("<%df" % len(xs), *xs)


def write(d, name, data, mode="wb"):
    with open(os.path.join(d, name), mode) as f:
        f.write(data)


def run(d, case_text, *extra):
    write(d, "cases.toml", case_text, "w")
    out, err = io.StringIO(), io.StringIO()
    with redirect_stdout(out), redirect_stderr(err):
        code = libcompare.main([os.path.join(d, "cases.toml"), *extra])
    return code, out.getvalue(), err.getvalue()


def main():
    d = tempfile.mkdtemp(prefix="libcompare-")
    try:
        ref = build(d, "ref", REF_C)
        cand = build(d, "cand", CAND_C)
        nan = build(d, "nan", NAN_C)
        write(d, "in.f32", floats(1.0, 2.0, 3.0, 4.0))
        write(d, "in.bin", bytes(range(16)))
        write(d, "ref_scale.f32", floats(2.0, 4.0, 6.0, 8.0))
        write(d, "ref_copy.bin", bytes(range(16)))

        scale = """
[[case]]
name = "scale"
export = "scale"
args = ["in:in.f32", "out:16", "i32:4", "f32:2.0"]
ref = "ref_scale.f32"
type = "f32"
%s
"""
        # an exact match against a captured reference file
        code, out, _ = run(d, scale % 'mode = "exact"', "--lib", ref)
        assert code == 0 and "ok   scale" in out and "equal (16 bytes)" in out, (code, out)

        # a tiny difference: exact fails with counts, abs and rms pass inside their tolerance
        code, out, _ = run(d, scale % 'mode = "exact"', "--lib", cand)
        assert code == 1 and "FAIL scale" in out and "4/4 elements differ" in out, (code, out)
        assert "max abs 0.001" in out, out
        code, out, _ = run(d, scale % 'mode = "abs"\ntol = 0.01', "--lib", cand)
        assert code == 0 and "ok   scale" in out, (code, out)
        code, out, _ = run(d, scale % 'mode = "abs"\ntol = 0.0001', "--lib", cand)
        assert code == 1 and "max abs" in out, (code, out)
        code, out, _ = run(d, scale % 'mode = "rms"\ntol = 0.01', "--lib", cand)
        assert code == 0 and "rms" in out, (code, out)
        code, out, _ = run(d, scale % 'mode = "rms"\ntol = 0.0001', "--lib", cand)
        assert code == 1, (code, out)

        # NaN against a number fails in a numeric mode, NaN against NaN does not
        code, out, _ = run(d, scale % 'mode = "abs"\ntol = 1.0', "--lib", nan)
        assert code == 1 and "4/4 elements differ" in out, (code, out)

        # the reference can be a library: the same export and arguments run on both
        refl = """
[[case]]
name = "scale-vs-lib"
export = "scale"
args = ["in:in.f32", "out:16", "i32:4", "f32:2.0"]
type = "f32"
mode = "abs"
tol = 0.01
"""
        code, out, _ = run(d, refl, "--lib", cand, "--ref-lib", ref)
        assert code == 0 and "ok   scale-vs-lib" in out, (code, out)
        code, out, _ = run(d, refl.replace("0.01", "0.0001"), "--lib", cand, "--ref-lib", ref)
        assert code == 1, (code, out)

        # bytes: a flipped byte is named by offset; a return value is checked when asked
        cp = """
[[case]]
name = "copy"
export = "copy"
args = ["in:in.bin", "out:16", "i32:16"]
expect_ret = 16
ref = "ref_copy.bin"
"""
        code, out, _ = run(d, cp, "--lib", ref)
        assert code == 0, (code, out)
        code, out, _ = run(d, cp, "--lib", cand)
        assert code == 1 and "1/16 bytes differ" in out and "first at byte 3" in out, (code, out)
        code, out, _ = run(d, cp.replace("expect_ret = 16", "expect_ret = 5"), "--lib", ref)
        assert code == 1 and "returned 16, expected 5" in out, (code, out)

        # more than one output buffer: each against its own reference file
        write(d, "ref_a.bin", bytes(range(16)))
        write(d, "ref_b.bin", bytes(range(1, 17)))
        two = """
[[case]]
name = "two"
export = "two"
args = ["in:in.bin", "out:16", "out:16", "i32:16"]
ref = ["ref_a.bin", "ref_b.bin"]
"""
        code, out, _ = run(d, two, "--lib", ref)
        assert code == 0, (code, out)
        write(d, "ref_b.bin", bytes(range(2, 18)))
        code, out, _ = run(d, two, "--lib", ref)
        assert code == 1 and "output 1" in out, (code, out)

        # scalars of every kind and an in-out buffer
        sc = """
[[case]]
name = "big"
export = "big"
args = ["i64:21", "f64:3.75"]
ret = "i64"
expect_ret = 45
[[case]]
name = "inplace"
export = "inplace"
args = ["inout:in.bin", "i32:16"]
ref = "ref_inplace.bin"
"""
        write(d, "ref_inplace.bin", bytes(b ^ 0xFF for b in range(16)))
        code, out, _ = run(d, sc, "--lib", ref)
        assert code == 0 and "ok   big" in out and "ok   inplace" in out, (code, out)

        # f16 elements
        h = struct.pack("<4e", 1.0, 2.0, 3.0, 4.0)
        write(d, "in.f16", h)
        write(d, "ref_f16.bin", h)
        f16 = """
[[case]]
name = "f16"
export = "copy"
args = ["in:in.f16", "out:8", "i32:8"]
ref = "ref_f16.bin"
type = "f16"
mode = "abs"
tol = 0.0
"""
        code, out, _ = run(d, f16, "--lib", ref)
        assert code == 0, (code, out)

        # a library named in the case file, relative to it
        shutil.copy(ref, os.path.join(d, "named.so"))
        code, out, _ = run(d, 'lib = "named.so"\n' + cp)
        assert code == 0, (code, out)

        # malformed input is exit 2 with the reason, never a traceback
        for text, why in [
            (cp.replace("in:in.bin", "wat:in.bin"), "unknown argument kind"),
            (cp.replace('export = "copy"', 'export = "nope"'), "no export nope"),
            (cp.replace("in:in.bin", "in:missing.bin"), "missing.bin"),
            (cp.replace('ref = "ref_copy.bin"', 'mode = "rms"'), "tol"),
            (cp.replace('ref = "ref_copy.bin"', 'ref = "ref_copy.bin"\ntype = "f128"'), "type"),
            ('[[case]]\nname = "x"\n', "export"),
        ]:
            code, out, err = run(d, text, "--lib", ref)
            assert code == 2 and why in err, (why, code, out, err)
        code, out, err = run(d, cp)
        assert code == 2 and "--lib" in err, (code, out, err)
        code, out, err = run(d, cp, "--lib", os.path.join(d, "absent.so"))
        assert code == 2 and "absent.so" in err, (code, out, err)

        # a report is machine readable
        rep = os.path.join(d, "report.json")
        run(d, cp, "--lib", cand, "--report", rep)
        import json

        with open(rep) as f:
            r = json.load(f)
        assert r["cases"][0]["name"] == "copy" and r["cases"][0]["ok"] is False
        assert r["cases"][0]["outputs"][0]["differ"] == 1
        print("libcompare: ok")
    finally:
        shutil.rmtree(d, ignore_errors=True)


main()
