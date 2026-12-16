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


    def test_launcher_linux_tools_source_ci_helpers_from_launcher_directory(self):
        workflow = (ROOT / ".github/workflows/launcher.yaml").read_text()
        step = workflow.split("- name: Linux build tools", 1)[1].split("- name:", 1)[0]
        body = step.split("run: |", 1)[1].split("ci_apt_sources", 1)[0]
        prefix = "\n".join(line[10:] for line in body.splitlines() if line.strip())
        parent = Path(os.environ.get("CI_WORK", Path.home() / ".cache" / "relift-ci"))
        parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="launcher-cwd-", dir=parent) as work:
            env = dict(os.environ, CI_WORK=work)
            result = subprocess.run(
                ["bash", "-eu", "-c", prefix + '\n'
                 'test "$PWD" = "$EXPECTED_LAUNCHER"\n'
                 'declare -F ci_apt_sources'],
                cwd=ROOT / "launcher", env=dict(env, EXPECTED_LAUNCHER=str(ROOT / "launcher")),
                capture_output=True, text=True, timeout=10,
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("ci_apt_sources", result.stdout)


    def test_all_gate_lock_survives_mac_token_fifo_open(self):
        source = (ROOT / "scripts/ci/all.sh").read_text()
        lock = source.split("# The lock goes with the process, so a killed run never leaves it held.", 1)[1]
        lock = lock.split('  rm -f "$logs"', 1)[0]
        tokens = source.split('mkfifo "$tokens"', 1)[1].splitlines()[1]
        parent = Path(os.environ.get("CI_WORK", Path.home() / ".cache" / "relift-ci"))
        parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix="all-lock-life-", dir=parent) as work:
            command = (
                'set -eu\ntokens="$CI_WORK/mac.tokens"\nmkfifo "$tokens"\n'
                + lock + '\n' + tokens + '\n'
                'status=0\nflock -n "$CI_WORK/all.lock" true || status=$?\n'
                'if [ "$status" -ne 1 ]; then\n'
                '  echo "want lock contention, got flock status $status" >&2; exit 1\nfi\n'
            )
            result = subprocess.run(["bash", "-c", command], cwd=ROOT,
                                    env=dict(os.environ, CI_WORK=work),
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
