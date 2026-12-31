#!/usr/bin/env python3
"""Exercise actual six-host CLI packaging and compare each locked graph."""
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


notices = runpy.run_path(str(ROOT / 'scripts/ci/rust_notices.py'))


class ReleaseNotices(unittest.TestCase):
    def test_spdx_allows_ordinary_version_bumps_but_detects_new_expression(self):
        old = {'demo': {'1.0': 'MIT'}}
        self.assertEqual(notices['spdx_changes'](old, {'demo': {'1.1': 'MIT'}, 'new': {'1.0': 'ISC'}}), [])
        self.assertEqual(notices['spdx_changes'](old, {'demo': {'1.1': 'GPL-3.0-only'}}),
                         ['demo 1.0 -> 1.1: MIT -> GPL-3.0-only'])

    def test_spdx_checks_the_replaced_version_not_the_union_of_licenses(self):
        old = {'x': {'1.0': 'MIT', '2.0': 'Apache-2.0'}}
        new = {'x': {'1.1': 'Apache-2.0', '2.0': 'Apache-2.0'}}
        self.assertEqual(notices['spdx_changes'](old, new), ['x 1.0 -> 1.1: MIT -> Apache-2.0'])

    def test_spdx_does_not_treat_an_unrelated_removed_version_as_the_predecessor(self):
        old = {'x': {'1.0': 'MIT', '2.0': 'Apache-2.0'}}
        new = {'x': {'1.0': 'MIT', '1.1': 'MIT'}}
        self.assertEqual(notices['spdx_changes'](old, new), [])

    def test_spdx_comparison_preserves_artifact_and_target_scope(self):
        linux = ('cli', 'x86_64-unknown-linux-gnu')
        targets = (linux, ('cli', 'x86_64-apple-darwin'), ('launcher', linux[1]))
        old = {target: {'x': {'1.0.0': 'MIT' if target == linux else 'Apache-2.0'}}
               for target in targets}
        new = {target: {'x': {'1.1.0' if target == linux else '1.0.0': 'Apache-2.0'}}
               for target in targets}
        self.assertEqual(notices['release_spdx_changes'](old, new), [
            'cli/x86_64-unknown-linux-gnu: x 1.0.0 -> 1.1.0: MIT -> Apache-2.0',
        ])
    def cargo_frame(self, data):
        match = re.search(
            rb'<!-- relift:cargo-identities-v1 cli-cargo-identities ([0-9]+) ([0-9a-f]{64}) -->\n<!--\n'
            rb'(.*?)-->\n<!-- relift:end-cargo-identities-v1 cli-cargo-identities -->\n',
            data, re.DOTALL,
        )
        self.assertIsNotNone(match, 'CLI Cargo inventory needs a framed identity manifest')
        count, digest, payload = match.groups()
        self.assertEqual(int(count), len(payload))
        self.assertEqual(digest, hashlib.sha256(payload).hexdigest().encode())
        self.assertLess(match.end(), data.index(b'| Name | Version |'))
        return json.loads(payload)

    def test_cargo_frame_records_exact_target_identities_before_the_table(self):
        render = runpy.run_path(str(ROOT / 'scripts/ci/rust_notices.py'))['render_markdown']
        targets = ('aarch64-apple-darwin', 'x86_64-unknown-linux-gnu')
        entries = [
            ({'name': 'test-b', 'version': '2.0.0', 'license': 'MIT'}, {'LICENSE': b'grant'}, targets),
            ({'name': 'test-a', 'version': '1.0.0', 'license': 'MIT'}, {'LICENSE': b'grant'}, targets[1:]),
        ]
        with tempfile.TemporaryDirectory() as scratch:
            lock = b'version = 4\n'
            (Path(scratch) / 'Cargo.lock').write_bytes(lock)
            frame = self.cargo_frame(render([('cli', None, entries)], Path(scratch)))
        self.assertEqual(frame, {
            'lock_sha256': hashlib.sha256(lock).hexdigest(),
            'targets': {targets[0]: [['test-b', '2.0.0']],
                        targets[1]: [['test-a', '1.0.0'], ['test-b', '2.0.0']]},
        })

    def test_shared_grant_keeps_each_source_label(self):
        render = runpy.run_path(str(ROOT / 'scripts/ci/rust_notices.py'))['render_markdown']
        grant = b'identical grant text\n'
        entries = [({'name': name, 'version': '1', 'license': 'MIT'}, {path: grant}, ['test'])
                   for name, path in [('alpha', 'LICENSE-MIT'), ('beta', 'COPYING')]]
        with tempfile.TemporaryDirectory() as scratch:
            lock = b'version = 4\n'
            (Path(scratch) / 'Cargo.lock').write_bytes(lock)
            page = render([('cli', None, entries)], Path(scratch))
        self.assertIn(b'Lockfile SHA-256: ' + hashlib.sha256(lock).hexdigest().encode(), page)
        rows = re.findall(rb'^\| (alpha|beta) .*?\[([^]]+)\]\(#([^)]+)\)', page, re.MULTILINE)
        self.assertEqual([(name, path) for name, path, _ in rows],
                         [(b'alpha', b'LICENSE-MIT'), (b'beta', b'COPYING')])
        self.assertEqual(rows[0][2], rows[1][2])
        self.assertEqual(page.count(grant), 1)

    def test_nested_grant_covers_only_bundled_work(self):
        texts = runpy.run_path(str(ROOT / 'scripts/ci/rust_notices.py'))['license_texts']
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            package = {'name': 'demo', 'version': '1', 'manifest_path': str(root / 'Cargo.toml')}
            nested = root / 'vendor/LICENSES/MIT.txt'
            nested.parent.mkdir(parents=True)
            nested.write_bytes(b'bundled grant\r\n')
            with self.assertRaisesRegex(ValueError, 'demo 1: no license text for the crate'):
                texts(package, {})
            (root / 'COPYING').write_bytes(b'crate grant')
            self.assertEqual(texts(package, {}), {'COPYING': b'crate grant',
                                                  'vendor/LICENSES/MIT.txt': b'bundled grant\r\n'})

    def test_launcher_identity_export_includes_browser_and_rejects_stale_output(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            launcher = root / 'launcher'
            browser = launcher / 'vendor/browser-only'
            for path, name in [(launcher, 'relift-launcher'), (browser, 'browser-only')]:
                (path / 'src').mkdir(parents=True)
                (path / 'src/lib.rs').touch()
                (path / 'Cargo.toml').write_text(f'[package]\nname = "{name}"\nversion = "1.2.3"\n')
            with (launcher / 'Cargo.toml').open('a') as manifest:
                manifest.write('[target.wasm32-unknown-unknown.dependencies]\n'
                               'browser-only = { path = "vendor/browser-only" }\n')
            subprocess.run(['cargo', 'generate-lockfile', '--offline'], cwd=launcher, check=True)
            output = root / 'identities.json'
            command = ['python3', '-IB', ROOT / 'scripts/ci/rust_notices.py', '--identities',
                       'launcher', '--repository', root, output]
            result = subprocess.run(command, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            lock = launcher / 'Cargo.lock'
            self.assertEqual(json.loads(output.read_bytes()), {
                'lock_sha256': hashlib.sha256(lock.read_bytes()).hexdigest(),
                'targets': {target: [['browser-only', '1.2.3']] if target == 'wasm32-unknown-unknown' else []
                            for target in ('aarch64-unknown-linux-gnu', 'x86_64-unknown-linux-gnu',
                                           'aarch64-apple-darwin', 'x86_64-apple-darwin',
                                           'aarch64-pc-windows-msvc', 'x86_64-pc-windows-msvc',
                                           'aarch64-linux-android', 'wasm32-unknown-unknown')},
            })
            subprocess.run([*command, '--check'], check=True)
            original = output.read_bytes()
            lock.write_bytes(lock.read_bytes() + b'\n')
            stale = subprocess.run([*command, '--check'], capture_output=True)
            self.assertNotEqual(stale.returncode, 0)
            self.assertIn(b'notice drift', stale.stderr)
            self.assertEqual(output.read_bytes(), original)

    def test_cross_build_version(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = Path(scratch)
            ci = root / 'scripts/ci'
            ci.mkdir(parents=True)
            for script in ('cross-image.sh', 'lib.sh', 'sha256.sh'):
                shutil.copy(ROOT / 'scripts/ci' / script, ci)
            notice = root / 'target/cli-notices/relift-cli-LICENSE.txt'
            notice.parent.mkdir(parents=True)
            notice.write_text('test notice')
            docker = root / 'docker'
            docker.write_text('#!/bin/sh\n[ "$1" = run ] || exit 0\nprintf "%s\\n" "$@"\n')
            docker.chmod(0o755)
            version = subprocess.check_output(
                ['bash', ROOT / 'scripts/ci/release-components.sh', 'cli-version', 'cli-v2.3.4-rc.5'],
                text=True).strip()
            self.assertEqual(version, '2.3.4-rc.5')
            env = dict(os.environ, PATH=f'{root}:{os.environ["PATH"]}', CI_WORK=scratch,
                       RELIFT_CLI_VERSION=version)
            args = subprocess.check_output(
                ['bash', ci / 'cross-image.sh', 'x86_64-unknown-linux-gnu', '--cli-notices'],
                cwd=root, env=env, text=True).splitlines()
            self.assertIn(('-e', 'RELIFT_CLI_VERSION'), list(zip(args, args[1:])))

    def test_invalid_cli_tags(self):
        for tag in ('runtime-gb-v1.2.3', 'cli-v', 'cli-v01.2.3', 'cli-v1.2.3\nOTHER=x'):
            with self.subTest(tag=tag):
                result = subprocess.run(['bash', 'scripts/ci/release-components.sh', 'cli-version', tag],
                                        cwd=ROOT, capture_output=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, b'')

    def require_toolchain_notices(self):
        configured = os.environ.get('RELIFT_RUST_TOOLCHAIN_NOTICE_DIR')
        index = Path(configured or ROOT / 'target/rust-toolchain-notices') / 'index.json'
        if not index.is_file():
            if configured:
                self.fail(f'missing pinned Rust toolchain notices: {index}')
            self.skipTest('requires the pinned Rust toolchain notices prepared by the Release CLI notices job')

    def assert_metadata_notices(self, data):
        expected = (ROOT / 'cpus/arm64/NOTICE-AARCHMRS').read_bytes()
        self.assertEqual(data.count(expected), 1, 'expected one byte-exact Arm AARCHMRS notice')
        windows = (ROOT / 'guests/windows/thunkgen/NOTICE-windows-rs').read_bytes()
        self.assertEqual(data.count(windows), 1, 'expected one byte-exact windows-rs notice')

    def test_wasi_aarchmrs_notice(self):
        self.require_toolchain_notices()
        with tempfile.TemporaryDirectory() as scratch:
            output = Path(scratch) / 'relift-cli-LICENSE.txt'
            subprocess.run(['python3', '-IB', 'scripts/ci/rust_notices.py', '--wasi', output],
                           cwd=ROOT, check=True)
            self.assert_metadata_notices(output.read_bytes())

    def test_release(self):
        self.require_toolchain_notices()
        version = '7.12.39'
        with tempfile.TemporaryDirectory() as scratch:
            dist = Path(scratch)
            for system in ('linux', 'windows', 'macos'):
                for arch in ('x64', 'arm64'):
                    suffix = '.exe' if system == 'windows' else ''
                    (dist / f'relift-{system}-{arch}{suffix}').write_bytes(b'test binary')
            subprocess.run(['bash', 'scripts/ci/release-components.sh', 'cli', f'cli-v{version}', dist],
                           cwd=ROOT, check=True)
            manifest = json.loads((dist / 'manifest.json').read_bytes())
            self.assertEqual(manifest['version'], version)
            self.assertEqual(len(manifest['assets']), 6)
            notice, = manifest['sidecars']
            data = (dist / notice['name']).read_bytes()
            self.assertEqual(hashlib.sha256(data).hexdigest(), notice['sha256'])
            self.assertIn((ROOT / 'LICENSE').read_bytes(), data)
            self.assertIn(b'Inventory: cargo', data)
            lock_digest = hashlib.sha256((ROOT / 'Cargo.lock').read_bytes()).hexdigest()
            self.assertIn(lock_digest.encode(), data)
            identities = self.cargo_frame(data)
            self.assertEqual(identities['lock_sha256'], lock_digest)
            self.assertEqual(len(identities['targets']), 6)
            self.assertIn(b'Rust standard library and runtime', data)
            self.assert_metadata_notices(data)
            rows = [line.split(' | ') for line in data.decode().splitlines() if line.startswith('| ')]
            for arch in ('aarch64', 'x86_64'):
                for system in ('unknown-linux-gnu', 'apple-darwin', 'pc-windows-gnullvm'):
                    target = f'{arch}-{system}'
                    tree = subprocess.check_output(['cargo', 'tree', '--locked', '--offline', '--target', target,
                                                    '-p', 'relift', '-e', 'normal,no-proc-macro', '--prefix',
                                                    'none', '--color', 'never'], cwd=ROOT, text=True)
                    expected = {m.groups() for line in tree.splitlines() if (str(ROOT) not in line or '/vendor/' in line
                                                                           or '/third_party/' in line)
                                and (m := re.match(r'^(\S+) v(\S+)', line))}
                    actual = {(r[0][2:], r[1]) for r in rows if len(r) >= 5 and target in r[3].split(', ')}
                    self.assertEqual(expected, actual, target)
                    self.assertEqual(sorted(map(list, expected)), identities['targets'][target], target)


if __name__ == '__main__':
    unittest.main()
