"""Linux integration test for the optional on-disk SPIR-V validation cache."""

import os
from pathlib import Path
import resource
import subprocess
import sys
import tempfile
import unittest

CORE = Path(__file__).resolve().parents[1]


@unittest.skipUnless(sys.platform == "linux", "requires Linux executable pinning")
class SpirvCache(unittest.TestCase):
    def test_warm_exact_bytes_and_validator_identity(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            checker, validator, calls = (d / s for s in ("checker", "validator", "calls"))
            cache = d / "cache"
            cache.mkdir()
            cc = os.environ.get("CC", "cc")
            subprocess.run([cc, "-D_GNU_SOURCE", "-DRL_CHECKS", "-Wl,--gc-sections",
                            "-ffunction-sections", "-I", str(CORE / "include"), "-I", str(CORE),
                            *(str(CORE / f) for f in ("spirvval.c", "datacheck.c", "filesave.c")),
                            "-x", "c", "-", "-o", checker], check=True, input=r'''
#include "spirvval.h"
#include <stdlib.h>
int main(int argc, char **argv) {
    uint32_t word = argc > 1 ? strtoul(argv[1], 0, 10) : 0;
    rl_spirv_check(&word, 1, "cache test module");
}
''', text=True)
            subprocess.run([cc, "-x", "c", "-", "-o", validator], check=True, input=r'''
#include <stdio.h>
#include <stdint.h>
int main(void) {
    uint32_t word;
    FILE *f = fopen("calls", "ab");
    if (!f || fputc('x', f) == EOF || fclose(f)) return 2;
    return fread(&word, sizeof word, 1, stdin) != 1 || word == 0;
}
''', text=True)
            env = dict(os.environ, RELIFT_SPIRV_VAL=str(validator), RELIFT_SPIRV_VAL_CACHE=str(cache))
            resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

            def check(word, expected_calls, valid=True, **overrides):
                p = subprocess.run([checker, str(word)], env=dict(env, **overrides), cwd=d,
                                   capture_output=True, text=True)
                self.assertEqual(p.returncode == 0, valid, p.stderr)
                self.assertEqual(calls.stat().st_size, expected_calls)

            check(1, 1)
            check(1, 1)
            check(2, 2)
            entries = [p for p in cache.iterdir() if p.read_bytes() == (1).to_bytes(4, sys.byteorder)]
            self.assertEqual(len(entries), 1)
            for suffix in (b"x", b"xx", b"xxx", b"xxxx"):
                with entries[0].open("ab") as f:
                    f.write(suffix)
                check(1, 3 + len(suffix) - 1)
            check(0, 7, valid=False)
            check(0, 8, valid=False)
            # Make a same-size change to executable bytes and preserve its mtime.
            s = validator.stat()
            with validator.open("r+b") as f:
                f.seek(-1, os.SEEK_END)
                last = f.read(1)
                f.seek(-1, os.SEEK_END)
                f.write(bytes([last[0] ^ 1]))
            os.utime(validator, ns=(s.st_atime_ns, s.st_mtime_ns))
            check(1, 9)
            check(1, 9)
            check(1, 10, RELIFT_SPIRV_VAL_CACHE="")
            check(1, 11, RELIFT_SPIRV_VAL_CACHE="")


if __name__ == "__main__":
    unittest.main()
