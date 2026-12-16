#!/usr/bin/env python3
"""CI shell entry points must run on clean hosted-runner homes."""
import os
from pathlib import Path
import subprocess
import shutil
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class ScriptPrerequisites(unittest.TestCase):
    def test_release_extras_with_no_home_cache(self):
        parent = Path(os.environ.get("CI_WORK", Path.home() / ".cache" / "relift-ci"))
        parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="fresh-home-", dir=parent) as work:
            home = Path(work) / "home"
            home.mkdir()
            env = dict(os.environ, HOME=str(home))
            env.pop("TMPDIR", None)
            result = subprocess.run(
                ["bash", "scripts/ci/test_release_extras.sh"],
                cwd=ROOT, env=env, capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("test_release_extras: ok", result.stdout)


    def test_glx_check_without_zig_reports_a_prerequisite_skip(self):
        parent = Path(os.environ.get("CI_WORK", Path.home() / ".cache" / "relift-ci"))
        parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="no-zig-", dir=parent) as work:
            env = dict(os.environ, CI_WORK=work, ZIG=str(Path(work) / "absent-zig"))
            result = subprocess.run(
                ["bash", "scripts/ci/glx-check-test.sh"],
                cwd=ROOT, env=env, capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("skipped: no zig compiler", result.stdout)


    @unittest.skipUnless(shutil.which("bsdtar") and shutil.which("zstd"),
                         "runtime archive fixture needs bsdtar and zstd")
    def test_runtime_archive_script_uses_current_packager_interface(self):
        parent = Path(os.environ.get("CI_WORK", Path.home() / ".cache" / "relift-ci"))
        parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="runtime-pack-", dir=parent) as work:
            work = Path(work)
            binary = work / "bin"
            binary.mkdir()
            cargo = binary / "cargo"
            # This test exercises the real shell packaging and archive validation,
            # not the separate Rust archive reader (tested by the CI entry point).
            cargo.write_text(
                '#!/bin/sh\nset -eu\n'
                'test "$1" = test\n'
                'test -s "$RELIFT_ARCHIVES/runtime-gc.tar.zst"\n'
                'test -s "$RELIFT_ARCHIVES/manifest.json"\n'
                'tar --zstd -tf "$RELIFT_ARCHIVES/runtime-gc.tar.zst" '
                '| /usr/bin/grep -Fx runtime/core/core.h\n'
                ': > "$CARGO_SEEN"\n'
            )
            cargo.chmod(0o755)
            seen = work / "cargo-seen"
            env = dict(os.environ, RUNNER_TEMP=str(work), CARGO_SEEN=str(seen),
                       PATH=str(binary) + os.pathsep + os.environ["PATH"])
            result = subprocess.run(
                ["bash", "scripts/ci/tests-launcher-components.sh"],
                cwd=ROOT, env=env, capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue(seen.exists(), "the archive was not passed to the reader")


if __name__ == "__main__":
    unittest.main()
