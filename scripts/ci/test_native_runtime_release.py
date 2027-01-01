from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
GUESTS = ('gb', 'gba', 'gc', 'linux', 'macos', 'n64', 'nds', 'sms', 'supervision', 'switch', 'windows')
WORKSPACE = {'gc', 'linux', 'macos', 'switch', 'windows'}
DEVICES = {'gb', 'n64'}


def run(*args, env=None):
    return subprocess.check_output(args, cwd=ROOT, env=env, text=True, timeout=60)


class NativeRuntimeRelease(unittest.TestCase):
    def test_native_release_source_lists(self):
        tracked = run('git', 'ls-files', '-z').split('\0')[:-1]
        with tempfile.TemporaryDirectory(prefix='relift-native-layout-') as tmp:
            work = Path(tmp)
            cargo = work / 'cargo'
            cargo.write_text('#!/bin/sh\nset -eu\nwhile [ "$1" != --target ]; do shift; done\n'
                             'lib="$CARGO_TARGET_DIR/$2/release"\nmkdir -p "$lib"\n'
                             'printf fixture > "$lib/librelift_gb_devices.a"\n')
            nm = work / 'llvm-nm'
            nm.write_text('#!/bin/sh\nprintf "00000000 T rlgbd_new_with\\n"\n')
            python = work / 'python3'
            python.write_text('#!/bin/sh\ncase "$2" in\n  */gb-device-notices.py) test -s "$5" ;;\n'
                              '  *) exec "$REAL_PYTHON" "$@" ;;\nesac\n')
            for tool in (cargo, nm, python):
                tool.chmod(0o755)
            env = dict(os.environ, RUNNER_TEMP=tmp, LLVM_NM=str(nm), REAL_PYTHON=shutil.which('python3'),
                       PATH=tmp + os.pathsep + os.environ['PATH'])
            for guest in GUESTS:
                with self.subTest(guest=guest):
                    out = work / guest
                    run('bash', 'scripts/ci/release-components.sh', 'runtime', f'runtime-{guest}-v0.0.0',
                        out, 'linux-x64', env=env)
                    qualifier = '-linux-x64' if guest in DEVICES else ''
                    actual = set(run('tar', '--zstd', '-tf', out / f'runtime-{guest}{qualifier}.tar.zst').splitlines())
                    expected = {p for p in tracked if p == 'LICENSE' or (
                        p.startswith(('runtime/assets/', 'runtime/core/', 'runtime/cpus/', 'runtime/gpuapi/',
                                      'runtime/host/', 'runtime/third_party/', f'runtime/guests/{guest}/'))
                        and not {'tests', 'devtests'}.intersection(Path(p).parts[1:-1]))}
                    if guest in WORKSPACE:
                        expected.update(p for p in tracked if p.startswith(('core/', 'cpus/', 'gpus/', 'guests/',
                                                                             'relift/', 'testguest/')))
                        expected.update(('Cargo.toml', 'Cargo.lock', 'rust-toolchain.toml'))
                    if guest in DEVICES:
                        expected.update(p for p in tracked if p.startswith('guests/gb/devices/'))
                        expected.update(('runtime/lib/runtime-NOTICES',
                                         'runtime/lib/x86_64-unknown-linux-gnu/librelift_gb_devices.a'))
                    if guest == 'supervision':
                        notices = work / 'runtime/licenses'
                        run('bash', 'scripts/stage-runtime-notices.sh', notices, env=env)
                        for path in [notices, *notices.rglob('*')]:
                            expected.add(str(path.relative_to(work)) + ('/' if path.is_dir() else ''))
                        self.assertIn('runtime/licenses/runtime-NOTICES', actual)
                    if guest == 'sms':
                        expected.update(('runtime/guests/genesis/mdpad.h', 'runtime/guests/genesis/mdpins.h',
                                         'runtime/guests/genesis/run/ports_gen.c'))
                    if guest == 'gc':
                        expected.add('runtime/Makefile')
                    self.assertFalse(expected - actual, f'{guest} missing archive members: {sorted(expected - actual)}')
                    self.assertFalse(actual - expected, f'{guest} unexpected archive members: {sorted(actual - expected)}')


if __name__ == '__main__':
    unittest.main()
