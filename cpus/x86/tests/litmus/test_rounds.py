#!/usr/bin/env python3
"""Exercise run.c's real CLI without the historical x86 lifting toolchain."""
import collections
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
RUNTIME = HERE.parents[3] / "runtime"
FUNCTIONS = "sb_t0 sb_t1 sbf_t0 sbf_t1 mp_t0 mp_t1 lb_t0 lb_t1 iriw_t0 iriw_t1 iriw_t2 iriw_t3 w22_t0 w22_t1 mpu_t0 mpu_t1 mpx_t0 mpx_t1 k_copy k_repmovs k_xxh32 k_mutex".split()


class RoundsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"])
        cls.addClassCleanup(tmp.cleanup)
        root = Path(tmp.name)
        cls.exe = root / "run"
        cls.guest = root / "guest.elf"
        cls.guest.write_bytes(b"\0" * 52)  # ELF32-sized stub, no loadable segments.
        # Layout with 100000 uint32_t words per result array, as in litmus.c.
        data = "lt_iter bar x y r0 r1 r2 r3 k_src k_rounds k_hash k_count k_lock_iter ul".split()
        header = "".join(f"#define G_{name} {i * 400000}u\n" for i, name in enumerate(data, 1))
        for i, name in enumerate(FUNCTIONS, 1):
            body = ""
            if name == "sbf_t0":
                body = "uint32_t n; memcpy(&n, mem + G_lt_iter, 4); memset(mem + G_r0, 1, 4 * (size_t)n);"
            header += f"#define G_{name} {i * 4}u\nstatic RL_LIFTED(F_{name}) {{ (void)c; (void)mem; {body} return 0; }}\n"
        (root / "fns.h").write_text(header)
        # The donor harness has its own REP MOVS entry with a historical ABI.
        abi = root / "relift/x86/abi.h"
        abi.parent.mkdir(parents=True)
        abi.write_text("#define rl_x86_str unused_modern_rl_x86_str\n"
                       "#include_next <relift/x86/abi.h>\n"
                       "#undef rl_x86_str\n")
        hook = root / "mmap.c"
        hook.write_text("""#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/types.h>
void *__real_mmap(void *, size_t, int, int, int, off_t);
void *__wrap_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    if (getenv("REJECT_MMAP")) {
        fputs("mapped guest memory before rejecting count\\n", stderr);
        exit(99);
    }
    return __real_mmap(addr, len, prot, flags, fd, off);
}
""")
        subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-O0", "-pthread",
                        "-I", root, "-I", RUNTIME / "core/include", "-I", RUNTIME / "cpus/x86/include",
                        HERE / "run.c", hook, "-Wl,--wrap=mmap", "-o", cls.exe], check=True, timeout=30)

    def test_accepts_maximum_rounds(self):
        result = subprocess.run([self.exe, "litmus", "100000"], text=True, capture_output=True,
                                env={**os.environ, "GUEST": str(self.guest)}, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        totals = collections.Counter()
        for line in result.stdout.splitlines():
            name, *_, count = line.split()
            totals[name] += int(count)
        self.assertEqual(totals, dict.fromkeys(("SB", "SB+mfences", "MP", "LB", "IRIW", "2+2W", "MPU", "MPX"), 100000))

    def test_rejects_invalid_rounds_before_mapping_guest_memory(self):
        for count in ("100001", "-1", "0", "garbage", "12junk", "", " 1", "+1", "9999999999999999999999999"):
            with self.subTest(count=count):
                result = subprocess.run([self.exe, "litmus", count], text=True, capture_output=True,
                                        env={**os.environ, "REJECT_MMAP": "1"}, timeout=10)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn("rounds must be an integer from 1 to 100000", result.stderr)
                self.assertEqual(result.stdout, "")


if __name__ == "__main__":
    unittest.main()