#!/usr/bin/env python3
"""Exercise packaging without the historical lifted x86 ordering toolchain."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
FUNCTIONS = "sb_t0 sb_t1 sbf_t0 sbf_t1 mp_t0 mp_t1 lb_t0 lb_t1 iriw_t0 iriw_t1 iriw_t2 iriw_t3 w22_t0 w22_t1 mpu_t0 mpu_t1 mpx_t0 mpx_t1 k_copy k_repmovs k_xxh32 k_mutex".split()


class BundleTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"])
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.elf = self.root / "guest"
        self.cdir = self.root / "lifted C"
        self.out = self.root / "output bundle"

    def bundle(self):
        return subprocess.run(["sh", HERE / "bundle.sh", self.elf, self.cdir, self.out],
                              text=True, capture_output=True, timeout=30)

    def test_nonempty_output_is_left_alone(self):
        self.make_inputs()
        self.out.mkdir()
        sentinel = self.out / ".keep"
        sentinel.write_text("user data\n")
        result = self.bundle()
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertTrue(sentinel.is_file(), "bundle.sh deleted a pre-existing file")
        self.assertEqual(sentinel.read_text(), "user data\n")
        self.assertEqual(list(self.out.iterdir()), [sentinel])

    def test_invalid_inputs_leave_missing_output_untouched(self):
        result = self.bundle()
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertFalse(self.out.exists(), "bundle.sh created output before checking inputs")

    def make_inputs(self):
        subprocess.run([*shlex.split(os.environ.get("CC", "cc")), "-O0", "-fno-builtin",
                        "-pthread", HERE / "litmus.c", "-o", self.elf], check=True, timeout=30)
        nm = subprocess.check_output(["nm", self.elf], text=True, timeout=10)
        addrs = {row[2]: row[0] for line in nm.splitlines() if len(row := line.split()) == 3}
        unit = self.cdir / "unit" / "0"
        unit.mkdir(parents=True)
        (unit / "relift_prelude.h").write_text("/* Fixture prelude */\n")
        (unit / "shard0.c").write_text("".join(
            f"RL_TEXT RL_LIFTED(linux_{addrs[name]})\n{{\n    return 0;\n}}\n"
            for name in FUNCTIONS
        ))

    def test_success_includes_documented_matrix_script(self):
        self.make_inputs()
        self.out.mkdir()  # An empty directory is also a valid output destination.
        result = self.bundle()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.out / "guest.elf").read_bytes(), self.elf.read_bytes())
        self.assertTrue((self.out / "fns.h").is_file())
        self.assertEqual((self.out / "rounds.h").read_bytes(), (HERE / "rounds.h").read_bytes())
        self.assertTrue((self.out / "matrix.sh").is_file(), "bundle is missing matrix.sh")
        self.assertEqual((self.out / "matrix.sh").read_bytes(), (HERE / "matrix.sh").read_bytes())


if __name__ == "__main__":
    unittest.main()