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
    def test_generated_guest_code_is_not_claimed_as_mit(self):
        source = (ROOT / 'relift/src/appimage.rs').read_text()
        self.assertNotIn('runtime and the code relift generated: MIT', source)
        self.assertIn('Recompilation does not grant rights to the guest code or data', source)

    def test_appimage_and_apk_include_the_verbatim_runtime_collection(self):
        appimage = (ROOT / 'relift/src/appimage.rs').read_text()
        android = (ROOT / 'relift/src/android.rs').read_text()
        self.assertIn('include_str!("../licenses/runtime-NOTICES")', appimage)
        self.assertIn('&dir.join("runtime-NOTICES"),', appimage)
        self.assertIn('LICENSE_RUNTIME_NOTICES.as_bytes(),', appimage)
        self.assertIn('include_bytes!("../licenses/runtime-NOTICES")', android)
        self.assertIn('"assets/licenses/runtime-NOTICES.txt"', android)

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
                        'components': [{'name': 'Fixture', 'notice': 'source.txt'}]}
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

    def test_runtime_notice_bundle_is_current(self):
        script = ROOT / 'scripts/ci/package_notices.py'
        self.assertTrue(script.is_file(), 'notice bundle generator is missing')
        result = subprocess.run([sys.executable, '-I', str(script), '--check'], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
