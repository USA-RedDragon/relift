"""Offline release boundary tests; never call a publishing tool."""
import hashlib
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import release


class ReleaseTests(unittest.TestCase):
    def test_launcher_namespace_and_manifest_version(self):
        tag = 'launcher-v' + release.version()
        self.assertEqual(release.validate(tag), release.version())
        for invalid in ['v0.0.0', 'runtime-v0.0.0', 'cli-v0.0.0', 'launcher-v0.0.00',
                        tag + '-rc1', tag + '+local', tag + '\n', 'launcher-v9999.0.0']:
            with self.assertRaises(ValueError, msg=invalid):
                release.validate(invalid)

    def test_dispatch_never_creates_a_release(self):
        workflow = (Path(__file__).resolve().parents[1] / '.github/workflows/launcher.yaml').read_text()
        self.assertIn('tags: ["launcher-v*"]', workflow)
        draft = workflow.split('  draft:\n', 1)[1]
        self.assertIn("if: github.event_name == 'push'", draft)
        self.assertIn('--draft --verify-tag --latest=false', draft)
        self.assertNotIn('cargo ', draft)
        self.assertEqual(workflow.count('contents: write'), 1)
        self.assertNotIn('git tag ', workflow)
        for name in release.ARTIFACTS:
            self.assertIn(name, workflow)

    def test_checksum_only_exact_launchers(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in release.ARTIFACTS:
                (root / name).write_bytes(name.encode())
            bad = root / 'relift-linux-x64'
            bad.write_bytes(b'CLI')
            with self.assertRaises(ValueError):
                release.seal(root)
            bad.unlink()
            release.seal(root)
            sums = (root / 'SHA256SUMS').read_text().splitlines()
            self.assertEqual(sums, [hashlib.sha256(n.encode()).hexdigest() + '  ' + n
                                    for n in sorted(release.ARTIFACTS)])
            (root / 'SHA256SUMS').unlink()
            (root / release.ARTIFACTS[0]).unlink()
            with self.assertRaises(ValueError):
                release.seal(root)


if __name__ == '__main__':
    unittest.main()