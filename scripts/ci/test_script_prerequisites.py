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


    def test_desktop_release_rustflags(self):
        # Run the actual build lines, without needing Docker or a foreign target.
        workflow = (ROOT / ".github/workflows/launcher.yaml").read_text()
        cross = (ROOT / "scripts/ci/cross-image.sh").read_text()
        launcher_build = next(line.strip() for line in workflow.splitlines()
                              if "--release" in line and "--bin relift-launcher" in line)
        cross_build = next(line.strip() for line in cross.splitlines()
                           if "--release" in line and "-p relift" in line)
        local = (ROOT / "scripts/ci/all.sh").read_text()
        mac = next(line for line in local.splitlines() if 'mac-release-*) on_mac' in line)
        self.assertIn('scripts/ci/release-mac.sh relift ${1#mac-release-}', mac)
        with tempfile.TemporaryDirectory(prefix="release flags ", dir=os.environ.get("CI_WORK")) as work:
            cargo = Path(work) / "cargo"
            cargo.write_text('#!/bin/sh\nset -eu\nprintf "%s" "${CARGO_ENCODED_RUSTFLAGS-}"\n')
            cargo.chmod(0o755)
            cache = Path(work).resolve() / "Cargo Home"
            cache.mkdir()
            env = dict(os.environ, PATH=work + os.pathsep + os.environ["PATH"],
                       CI_WORK=work, CARGO_HOME=str(cache), TARGET="x86_64-unknown-linux-gnu",
                       CC_SHELL_ESCAPED_FLAGS="1",
                       CARGO_TARGET_DIR=str(cache / 'out'), CARGO_BUILD_BUILD_DIR=str(cache / 'build'),
                       RUSTFLAGS='--cfg   plain -C opt-level=1 --cfg feature="two\nlines"')
            env.pop("CARGO_ENCODED_RUSTFLAGS", None)
            recipes = [
                (ROOT, ["bash", "scripts/ci/release-mac.sh", stage, env["TARGET"]])
                for stage in ("crates", "relift")
            ] + [(ROOT, ["bash", "-ec", cross_build]),
                 (ROOT / "launcher", ["bash", "-ec", launcher_build])]
            cases = [(None, ['--cfg', 'plain', '-C', 'opt-level=1', '--cfg', 'feature="two\nlines"']),
                     ('', []), ('--cfg\x1ffeature="two words"', ['--cfg', 'feature="two words"'])]
            for cwd, command in recipes:
                target = ROOT / 'target/cross/x86_64-unknown-linux-gnu' if command[-1] == cross_build else cache / 'out'
                for encoded, expected in cases:
                    with self.subTest(command=command, encoded=encoded):
                        flags = env.copy()
                        if encoded is not None:
                            flags['CARGO_ENCODED_RUSTFLAGS'] = encoded
                        output = subprocess.check_output(command, cwd=cwd, env=flags, text=True)
                        actual = output.split('\x1f')
                        self.assertEqual([a for a in actual if not a.startswith('--remap-path-prefix=')],
                                         expected + ['-Ctarget-cpu=x86-64', '-Clink-arg=-march=x86-64'])
                        self.assertIn(f'--remap-path-prefix={ROOT}=/src', actual)
                        self.assertIn(f'--remap-path-prefix={cache}=/cargo', actual)
                        self.assertIn(f'--remap-path-prefix={target}=/target', actual)
                        self.assertIn(f'--remap-path-prefix={cache}/build=/target', actual)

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


    def test_linux_default_runtime_job_checks_the_sdl_menu(self):
        with tempfile.TemporaryDirectory(dir=os.environ.get("CI_WORK")) as work:
            root = Path(work)
            scripts = root / "scripts/ci"
            scripts.mkdir(parents=True)
            for name in ("runtime-tests.sh", "lib.sh", "sha256.sh"):
                shutil.copy(ROOT / "scripts/ci" / name, scripts / name)
            suite = root / "runtime/build/host/switch_tests"
            suite.parent.mkdir(parents=True)
            suite.write_text("#!/bin/sh\nexit 0\n")
            suite.chmod(0o755)
            bin_dir = root / "bin"
            bin_dir.mkdir()
            cargo = bin_dir / "cargo"
            cargo.write_text("#!/bin/sh\nexit 0\n")
            cargo.chmod(0o755)
            env = dict(os.environ, CI_WORK=work, PATH=f"{bin_dir}{os.pathsep}{os.environ['PATH']}")
            for name in ("CI", "RELIFT_VK_REQUIRE"):
                env.pop(name, None)
            shell = (
                'uname() { printf "Linux\\n"; }; pkg-config() { return 0; }; '
                'make() { printf "make %s\\n" "$*"; }; python3() { return 0; }; '
                'export -f uname pkg-config make python3; '
                'bash scripts/ci/runtime-tests.sh default'
            )
            result = subprocess.run(["bash", "-c", shell], cwd=root, env=env,
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(" test-menu-sdl3\n", result.stdout)

    def test_runtime_charter_runs_its_python_tests(self):
        with tempfile.TemporaryDirectory(dir=os.environ.get("CI_WORK")) as work:
            shell = ('make() { return 0; }; clang() { return 0; }; '
                     'python3() { printf "%s\\n" "$*" >> "$PYTHON_CALLS"; }; '
                     'export -f make clang python3; bash scripts/ci/runtime-charter.sh')
            calls = Path(work) / "python-calls"
            result = subprocess.run(["bash", "-c", shell], cwd=ROOT,
                                    env=dict(os.environ, CI_WORK=work, PYTHON_CALLS=str(calls)),
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("-B -m unittest discover -s runtime/charter -p test_*.py -v",
                          calls.read_text().splitlines())


if __name__ == "__main__":
    unittest.main()
