"""The deployable site must include the registered offline worker, not just the page."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import stage


def launcher(pkg):
    wasm = pkg / 'relift-launcher_bg.wasm'
    wasm.write_bytes(b'\0asm\1\0\0\0')
    snippet = pkg / 'snippets/relift-launcher-abc/web/bridge.js'
    snippet.parent.mkdir(parents=True)
    snippet.write_bytes((stage.WEB / 'bridge.js').read_bytes())
    (pkg / 'relift-launcher.js').write_text(
        "import { relift_build } from './snippets/relift-launcher-abc/web/bridge.js';\n"
        'import * as import1 from "./snippets/relift-launcher-abc/web/bridge.js"\n')
    return wasm, snippet


class StageShell(unittest.TestCase):
    def assert_rejected_before_cli(self, pkg, wasm, reason):
        args = SimpleNamespace(site=pkg / 'site', pkg=pkg, cli=wasm,
                               runtime_gb=None, runtime_nds=None, toolchain=None)
        with patch.object(stage, 'stage_pack'), patch('subprocess.run') as run:
            with self.assertRaisesRegex(ValueError, reason):
                stage.stage(args)
            run.assert_not_called()
        self.assertFalse((args.site / 'packs').exists())
        self.assertEqual((args.site / 'input.js').read_bytes(),
                         (stage.WEB.parents[1] / 'runtime/host/wasm/input.js').read_bytes())

    def test_missing_import_rejected_before_cli(self):
        with tempfile.TemporaryDirectory() as root:
            pkg = Path(root)
            wasm, _ = launcher(pkg)
            (pkg / 'relift-launcher.js').write_text(
                "// import { relift_build } from './snippets/relift-launcher-abc/web/bridge.js';\n")
            self.assert_rejected_before_cli(pkg, wasm, r'missing bridge\.js import')

    def test_bad_imported_bridge_rejected_before_cli_even_with_fresh_decoy(self):
        for case in ('missing', 'stale'):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as root:
                pkg = Path(root)
                wasm, snippet = launcher(pkg)
                decoy = pkg / 'snippets/relift-launcher-def/web/bridge.js'
                decoy.parent.mkdir(parents=True)
                decoy.write_bytes(snippet.read_bytes())
                if case == 'missing':
                    snippet.unlink()
                else:
                    snippet.write_bytes(snippet.read_bytes() + b'// stale')
                self.assert_rejected_before_cli(pkg, wasm, rf'{case}.*bridge\.js')

    def test_each_distinct_bridge_import_is_checked(self):
        for index in (0, 1):
            with self.subTest(index=index), tempfile.TemporaryDirectory() as root:
                pkg = Path(root)
                wasm, _ = launcher(pkg)
                glue = pkg / 'relift-launcher.js'
                lines = glue.read_text().splitlines(keepends=True)
                lines[index] = lines[index].replace('launcher-abc', 'launcher-def')
                glue.write_text(''.join(lines))
                self.assert_rejected_before_cli(pkg, wasm, r'missing .*launcher-def/web/bridge\.js')

    def test_import_must_stay_in_snippets(self):
        with tempfile.TemporaryDirectory() as root:
            pkg = Path(root)
            wasm, _ = launcher(pkg)
            (pkg / 'relift-launcher.js').write_text("import { relift_build } from '../bridge.js';\n")
            self.assert_rejected_before_cli(pkg, wasm, r'unexpected bridge\.js import')

    def test_preflight_failure_stops_staging_before_packs(self):
        with tempfile.TemporaryDirectory() as root, patch.object(stage, 'stage_pack') as packs, \
                patch('subprocess.run') as run:
            pkg = Path(root)
            site = pkg / 'site'
            wasm, _ = launcher(pkg)
            args = SimpleNamespace(site=site, pkg=pkg, cli=wasm,
                                   runtime_gb=None, runtime_nds=None, toolchain=None)
            run.side_effect = subprocess.CalledProcessError(1, 'node')
            with self.assertRaises(subprocess.CalledProcessError):
                stage.stage(args)
            run.assert_called_once_with(['node', stage.WEB / 'tools/preflight.mjs',
                                         site / 'packs/relift.wasm', '--check'], check=True)
            packs.assert_not_called()

    def test_console_pack_routes(self):
        with tempfile.TemporaryDirectory() as root:
            pkg = Path(root)
            site = pkg / 'site'
            wasm, _ = launcher(pkg)
            args = SimpleNamespace(site=site, pkg=pkg, cli=wasm, toolchain=None,
                                   runtime_gb=None, runtime_nds=None, runtime_gba='gba-src', runtime_n64='n64-src')
            with patch.object(stage, 'stage_pack') as packs, patch('subprocess.run'):
                stage.stage(args)
            for guest in ('gba', 'n64'):
                packs.assert_any_call(f'{guest}-src', site / f'packs/runtime-{guest}', guest)

    def test_transfer_pak_stage_preserves_stock_and_advertises_only_the_optional_slot(self):
        with tempfile.TemporaryDirectory() as tmp:
            pkg = Path(tmp)
            wasm, _ = launcher(pkg)

            def fixture(name, version, cart):
                root = pkg / name
                files = {}
                for path in ('include/guests/n64/header.h', 'lib/librelift_runtime.a', 'licenses/runtime-NOTICES'):
                    files[path] = path.encode()
                devices = 'lib/librelift_gb_devices.a'
                if cart:
                    files[devices] = b'devices fixture'
                manifest = {'guest': 'n64', 'target': 'wasm32-wasip1', 'version': version,
                            'include': 'include', 'include_dirs': ['guests/n64'], 'runtime': 'lib/librelift_runtime.a',
                            'defines': ['-DRL_N64_GB_CART'] if cart else [], 'files': []}
                if cart:
                    manifest['devices'] = devices
                for path, data in files.items():
                    file = root / path
                    file.parent.mkdir(exist_ok=True, parents=True)
                    file.write_bytes(data)
                    manifest['files'].append({'path': path, 'size': len(data), 'sha256': hashlib.sha256(data).hexdigest()})
                (root / 'manifest.json').write_text(json.dumps(manifest))
                return root

            stock = fixture('stock', '1.0.0', False)
            variant = fixture('variant', '1.0.1', True)
            actual_stage_pack = stage.stage_pack

            def stage_n64(root, dest, guest=None, **options):
                if guest == 'n64':
                    return actual_stage_pack(root, dest, guest, **options)

            def publish(name, **options):
                args = SimpleNamespace(site=pkg / name, pkg=pkg, cli=wasm, toolchain=None, runtime_n64=stock,
                                       runtime_gb=None, runtime_nds=None, **options)
                with patch.object(stage, 'stage_pack', side_effect=stage_n64), patch('subprocess.run'):
                    stage.stage(args)
                return args.site

            default = publish('default')
            self.assertFalse((default / 'packs/runtime-n64-transfer-pak').exists())
            baseline = (stage.WEB / 'index.html').read_bytes().replace(
                b'__COMPILER_SHA256__', hashlib.sha256(wasm.read_bytes()).hexdigest().encode())
            self.assertEqual((default / 'index.html').read_bytes(), baseline)
            chosen = publish('chosen', runtime_n64_transfer_pak=variant)
            page = (chosen / 'index.html').read_text()
            self.assertIn('n64TransferPak: "./packs/runtime-n64-transfer-pak"', page)
            self.assertIn('n64: "./packs/runtime-n64"', page)
            self.assertNotEqual((chosen / 'sw.js').read_bytes(), (default / 'sw.js').read_bytes())
            for slot, source in (('runtime-n64', stock), ('runtime-n64-transfer-pak', variant)):
                self.assertEqual((chosen / 'packs' / slot / 'manifest.json').read_bytes(),
                                 (source / 'manifest.json').read_bytes())
            self.assertEqual((chosen / 'packs/runtime-n64-transfer-pak/lib/librelift_gb_devices.a').read_bytes(),
                             b'devices fixture')
            with self.assertRaisesRegex(ValueError, 'expected.*Transfer Pak'):
                publish('not-transfer-pak', runtime_n64_transfer_pak=stock)
            same = fixture('same-version', '1.0.0', True)
            with self.assertRaisesRegex(ValueError, 'distinct.*version'):
                publish('same-version-site', runtime_n64_transfer_pak=same)

    def test_offline_worker_ships_beside_index(self):
        with tempfile.TemporaryDirectory() as root:
            pkg = Path(root)
            site = pkg / 'site'
            wasm, _ = launcher(pkg)
            args = SimpleNamespace(site=site, pkg=pkg, cli=wasm,
                                   runtime_gb=None, runtime_nds=None, toolchain=None)
            with patch.object(stage, 'stage_pack'), patch('subprocess.run'):
                stage.stage(args)
            self.assertTrue((site / 'sw.js').is_file())
            for asset in ('preflight.js', 'git.js', 'git-pack.js', 'slice-worker.js'):
                self.assertTrue((site / asset).is_file(), asset)
                self.assertEqual((site / asset).read_bytes(), (stage.WEB / asset).read_bytes())
            for name in ('assets/fonts/NotoSans-Bold.ttf', 'assets/fonts/LICENSE-NotoSans.txt'):
                self.assertTrue((site / name).is_file(), name)
                self.assertEqual((site / name).read_bytes(), (stage.WEB.parents[1] / name).read_bytes())
            page = (site / 'index.html').read_text()
            self.assertIn('./sw.js', page)
            self.assertIn('<link rel="icon" href="data:image/svg+xml,', page)

    def test_js_only_snippet_upgrade_preserves_active_shell_until_activation(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            pkg = root / 'pkg'
            pkg.mkdir()
            wasm, snippet = launcher(pkg)
            fresh = root / 'fresh'
            args = SimpleNamespace(site=fresh, pkg=pkg, cli=wasm,
                                   runtime_gb=None, runtime_nds=None, toolchain=None)
            with patch.object(stage, 'stage_pack'), patch('subprocess.run'):
                stage.stage(args)

            # Recreate a deployment from before staging rejected stale snippets.
            old = root / 'old'
            shutil.copytree(fresh, old, ignore=shutil.ignore_patterns('sw.js'))
            relative = 'pkg' / snippet.relative_to(pkg)
            with (old / relative).open('ab') as output:
                output.write(b'\n// old bridge snippet\n')
            stage.stage_worker(old)
            subprocess.run(['node', Path(__file__).with_name('sw-upgrade.mjs'),
                            old, fresh, relative], check=True)

    def test_compiler_only_upgrade_advances_shell_revision(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            pkg = root / 'pkg'
            pkg.mkdir()
            wasm, _ = launcher(pkg)
            cli = root / 'cli.wasm'
            revisions = []
            digests = []
            for name, data in (('first', wasm.read_bytes()),
                               ('second', wasm.read_bytes() + b'\x00\x02\x01x')):
                cli.write_bytes(data)
                site = root / name
                args = SimpleNamespace(site=site, pkg=pkg, cli=cli,
                                       runtime_gb=None, runtime_nds=None, toolchain=None)
                with patch.object(stage, 'stage_pack'), patch('subprocess.run'):
                    stage.stage(args)
                revisions.append(next(line for line in (site / 'sw.js').read_text().splitlines()
                                      if line.startswith('const cacheName =')))
                staged_cli = (site / 'packs/relift.wasm').read_bytes()
                self.assertEqual(staged_cli, data)
                digests.append(hashlib.sha256(staged_cli).hexdigest())
            self.assertNotEqual(*revisions, 'compiler-only update must change the shell cache generation')
            for name, digest in zip(('first', 'second'), digests):
                with self.subTest(release=name):
                    page = (root / name / 'index.html').read_text()
                    self.assertRegex(page, rf'\bcompilerSha256\s*:\s*[\'\"]{digest}[\'\"]')

    def test_revision_tracks_shell_and_package(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root)
            pkg = root / 'pkg'
            pkg.mkdir()
            wasm, _ = launcher(pkg)
            cli = root / 'cli.wasm'
            cli.write_bytes(wasm.read_bytes())

            def revision(name):
                args = SimpleNamespace(site=root / name, pkg=pkg, cli=cli,
                                       runtime_gb=None, runtime_nds=None, toolchain=None)
                with patch.object(stage, 'stage_pack'), patch('subprocess.run'):
                    stage.stage(args)
                return next(line for line in (args.site / 'sw.js').read_text().splitlines()
                            if line.startswith('const cacheName ='))

            first = revision('first')
            wasm.write_bytes(wasm.read_bytes() + b'changed')
            second = revision('wasm')
            self.assertNotEqual(first, second)
            for template in ('index.html', 'sw.js'):
                shutil.copyfile(stage.WEB / template, root / 'first' / template)
            with patch.object(stage, 'WEB', root / 'first'):
                self.assertEqual(second, revision('unchanged'))
                for asset in ('preflight.js', 'slice-worker.js'):
                    path = stage.WEB / asset
                    original = path.read_bytes()
                    path.write_text('// changed')
                    self.assertNotEqual(second, revision(asset))
                    path.write_bytes(original)


if __name__ == '__main__':
    unittest.main()
