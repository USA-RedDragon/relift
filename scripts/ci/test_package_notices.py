#!/usr/bin/env python3
"""Small source/notice checks; no Rust build or package tool is invoked."""
import hashlib
import importlib.util
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


def generator():
    spec = importlib.util.spec_from_file_location('package_notices', ROOT / 'scripts/ci/package_notices.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class PackageNotices(unittest.TestCase):
    def test_runtime_collection_preserves_distributed_components(self):
        required = json.loads((ROOT / 'scripts/ci/fixtures/runtime-notice-sha256.json').read_bytes())
        for path, pin in required['pins'].items():
            self.assertIn(pin, (ROOT / path).read_text(), path)
        manifest = json.loads((ROOT / generator().MANIFEST).read_bytes())
        components = {c['name']: [c['notice'], *c.get('also', [])] for c in manifest['components']}
        self.assertEqual(len(components), len(manifest['components']))
        self.assertEqual(set(components), set(required['components']))
        bundle = (ROOT / manifest['output']).read_bytes()
        for name, sources in required['components'].items():
            with self.subTest(name=name):
                self.assertEqual(components[name], list(sources))
                body = bundle.split(f'===== {name} =====\n'.encode(), 1)[1].split(b'\n===== ', 1)[0]
                for source, expected in sources.items():
                    data = (ROOT / source).read_bytes()
                    self.assertEqual(hashlib.sha256(data).hexdigest(), expected, source)
                    self.assertTrue(data in body, source)
        self.assertEqual((ROOT / 'runtime/third_party/ffxfi/LICENSE').read_bytes(),
                         (ROOT / 'runtime/third_party/fsr3/LICENSE').read_bytes())

    def test_generated_guest_code_is_not_claimed_as_mit(self):
        source = (ROOT / 'relift/src/appimage.rs').read_text()
        self.assertNotIn('runtime and the code relift generated: MIT', source)
        self.assertIn('Recompilation does not grant rights to the guest code or data', source)
        self.assertFalse("The game's own code and data belong" in source,
                         'package notice still assumes a game')
        self.assertIn('statically linked dependencies retain their own licenses', source)

    def test_package_layouts_use_the_complete_notice_stager(self):
        # Check the actual output paths/routes without requiring signing keys,
        # SDKs or a game ROM. The byte-level staging test exercises the writer.
        layouts = {
            'macOS': ('relift/src/macapp.rs', '"Resources"', 'crate::runtime_notices::stage_dir_from_program(&resources.join("licenses"), false, req.exe)?;'),
            # iOS has a slug-named executable at the bundle root: use a
            # directory name no slug can equal (e.g. for a game named licenses).
            'iOS': ('relift/src/ios.rs', '"{name}.app"', 'crate::runtime_notices::stage_dir_from_program(&app.join("Relift.Licenses"), false, c.exe)?;'),
            'Windows PE': ('relift/src/windows.rs', 'out.join("bin")', 'stage_dir(&bin.join("licenses"))'),
            'Windows native': ('relift/src/build.rs', 'cfg!(windows)', 'runtime_notices::beside('),
            'Windows launcher publication': ('launcher/src/backend.rs', 'source.join("licenses")', 'publish_notices::copy('),
            'PS4': ('runtime/hosts/ps4/build.sh', '"$BUILD/licenses"', 'scripts/stage-runtime-notices.sh'),
            'browser/WASM': ('relift/src/build.rs', 'targets == ["wasm32-wasip1"]', 'stage_dir(Path::new("licenses"))'),
            'WASM toolchain link': ('scripts/toolchain/llvm-wasm/prove.sh', '$(dirname -- "$out")/licenses', 'stage-runtime-notices.sh'),
        }
        for target, (source, destination, stage) in layouts.items():
            with self.subTest(target=target):
                text = (ROOT / source).read_text()
                self.assertTrue(destination in text and stage in text,
                                f'{target} is missing the complete notices in its release layout')

    def test_runtime_collection_carries_screen_shader_terms_and_source(self):
        notice = (ROOT / 'relift/licenses/runtime-NOTICES').read_bytes()
        self.assertIn(b'Mozilla Public License Version 2.0', notice)
        self.assertIn(b'corresponding source archive', notice)
        self.assertIn(b'github.com/USA-RedDragon/relift/releases', notice)
        self.assertIn(b'https://crates.io/api/v1/crates/librashader-runtime-vk/', notice)

    def test_runtime_collection_carries_exact_miniengine_notice(self):
        bundle = (ROOT / 'relift/licenses/runtime-NOTICES').read_bytes()
        cmaa = bundle.split(b'===== Intel CMAA2 =====\n', 1)[1].split(b'\n===== ', 1)[0]
        path = 'runtime/third_party/cmaa2/Microsoft-PixelPacking-NOTICE'
        self.assertTrue(path.encode() in cmaa, 'CMAA2 omits the MiniEngine MIT notice')
        original = (ROOT / path).read_bytes()
        self.assertEqual(hashlib.sha256(original).hexdigest(),
                         'ef3586ae9898aa0fa3adaa1696ca773f1261a8207eea160799b968abfed014c2')
        self.assertTrue(original in cmaa, 'MiniEngine notice bytes differ in the runtime bundle')

    def test_runtime_notice_requires_license(self):
        module = generator()
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            manifest_path = root / module.MANIFEST
            manifest_path.parent.mkdir(parents=True)
            (root / 'source.txt').write_bytes(b'Permission and disclaimer.\n')
            manifest = {'version': 1, 'description': 'Test fixture', 'output': 'bundle.txt',
                        'components': [{'name': 'Fixture', 'notice': 'source.txt'}]}
            manifest_path.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, 'Fixture.*license'):
                module.render(root)

    def test_missing_stale_or_modified_bundle_is_rejected(self):
        module = generator()
        self.assertTrue(hasattr(module, 'check'), 'read-only checker is missing')
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            manifest_path = root / module.MANIFEST
            manifest_path.parent.mkdir(parents=True)
            source = root / 'source.txt'
            source.write_bytes(b'Original copyright\r\nPermission and disclaimer.\r\n')
            manifest = {'version': 1, 'description': 'Test fixture', 'output': 'bundle.txt',
                        'components': [{'name': 'Fixture', 'notice': 'source.txt', 'license': 'MIT'}]}
            manifest_path.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, 'missing or stale'):
                module.check(root)
            path, expected = module.render(root)
            path.write_bytes(expected)
            self.assertIn(source.read_bytes(), expected)
            module.check(root)
            path.write_bytes(expected.replace(b'Original copyright', b'Changed copyright'))
            with self.assertRaisesRegex(ValueError, 'missing or stale'):
                module.check(root)
            self.assertIn(b'Changed copyright', path.read_bytes())  # check never repairs it
            path.write_bytes(expected)
            source.write_bytes(b'Updated upstream notice\n')
            with self.assertRaisesRegex(ValueError, 'missing or stale'):
                module.check(root)

    def test_xenia_fixture_notice_preserves_exact_upstream_terms(self):
        # Exact LICENSE fetched from the revision identified by the fixture headers.
        notice = (ROOT / 'cpus/ppc/NOTICE-xenia').read_bytes()
        license_text = notice.split(b'--- upstream LICENSE ---\n\n', 1)[1]
        self.assertEqual(hashlib.sha256(license_text).hexdigest(),
                         '369ea6b0f7ba57544067e9d470ca82a927da787fb0a749b11cb55f1fd0ba47ae')
        self.assertIn(b'95a5c3ee250f80c3b9d139658649d9ffb6db3eec', notice)

    def test_ares_cpu_notices_preserve_existing_license_texts(self):
        expected = [
            ('cpus/rsp/NOTICE-ares', b'removed:\n\n', '5ee57af761e25f55d4d7a48803b20ec96f28962ea4b6c32983c629b1b472e692'),
            ('cpus/z80/NOTICE-ares', b'follows:\n\n', '2fc64483c82a44677957929824bccc69d489125687109f0af6f2478b19670458'),
            ('cpus/tlcs900h/NOTICE-ares', b'follows:\n\n', '2fc64483c82a44677957929824bccc69d489125687109f0af6f2478b19670458'),
        ]
        for relative, marker, digest in expected:
            with self.subTest(relative=relative):
                notice = (ROOT / relative).read_bytes()
                self.assertEqual(hashlib.sha256(notice.split(marker, 1)[1]).hexdigest(), digest)
                self.assertIn(b'remains unresolved', notice)
                self.assertNotIn(b'0b928930', notice)  # runtime pin is not evidence for CPU provenance

    def test_ui_metadata_and_multiple_sources_preserve_all_notice_bytes(self):
        module = generator()
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            manifest_path = root / module.MANIFEST
            manifest_path.parent.mkdir(parents=True)
            a = b'Copyright from upstream\r\n'
            b = b'Permission and disclaimer.\n'
            (root / 'provenance').write_bytes(a)
            (root / 'terms').write_bytes(b)
            manifest_path.write_text(json.dumps({
                'version': 1, 'description': 'Test fixture', 'output': 'bundle.txt',
                'components': [{'name': 'New font', 'notice': 'provenance', 'also': ['terms'],
                                'group': 'Game fonts', 'license': 'OFL',
                                'links': [['Source', 'https://example.org/source']]}],
            }))
            _, rendered = module.render(root)
            self.assertIn(b'===== New font =====\nGroup: Game fonts\nLicense: OFL\n'
                          b'Link: Source | https://example.org/source\n', rendered)
            self.assertIn(a, rendered)
            self.assertIn(b, rendered)
            self.assertEqual(rendered.count(b'===== New font ====='), 1)

    def test_runtime_notice_bundle_is_current(self):
        script = ROOT / 'scripts/ci/package_notices.py'
        self.assertTrue(script.is_file(), 'notice bundle generator is missing')
        result = subprocess.run([sys.executable, '-I', str(script), '--check'], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
