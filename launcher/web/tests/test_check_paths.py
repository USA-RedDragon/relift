"""Exercise the staged-site path check through its public command."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


CHECK = Path(__file__).resolve().parents[1] / 'check_paths.py'


class CheckPaths(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix='private-build-')
        self.addCleanup(directory.cleanup)
        self.site = Path(directory.name)

    def scan(self, status):
        result = subprocess.run([sys.executable, '-B', CHECK, self.site],
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, status, result.stderr)
        output = result.stdout + result.stderr
        self.assertNotIn('private-build-', output)
        self.assertNotIn('private-user', output)
        return output

    def test_does_not_echo_home_paths_in_asset_names(self):
        folder = self.site / 'home/private-user'
        folder.mkdir(parents=True)
        (folder / 'asset').write_bytes(b'/home/private-user')
        self.assertIn('home path: [redacted] at byte 0', self.scan(1))

    def test_empty_or_missing_site_is_not_clean(self):
        self.assertIn('empty site', self.scan(2))
        self.site = self.site / 'private-user'
        self.assertIn('cannot scan', self.scan(2))

    def test_rejects_directory_links_even_if_empty(self):
        (self.site / 'index.html').write_bytes(b'clean')
        (self.site / 'empty').mkdir()
        (self.site / 'private-user').symlink_to('empty', target_is_directory=True)
        self.assertIn('cannot scan', self.scan(2))

    def test_rejects_file_links_without_disclosing_target(self):
        (self.site / 'private-user').symlink_to('unavailable')
        self.assertIn('cannot scan', self.scan(2))

    def test_windows_and_split_prefixes(self):
        padding = b'\xff' * (1024 * 1024 - 3)
        for prefix in (b'/home/', b'/Users/', b'C:\\Users\\', br'C:\\users\\', b'D:/USERS/'):
            with self.subTest(prefix=prefix):
                (self.site / 'asset').write_bytes(padding + prefix + b'private-user')
                output = self.scan(1)
                self.assertIn('home path: asset at byte ', output)

    def test_clean_assets_and_near_misses(self):
        (self.site / 'worker.js').write_bytes(b'/build/home.js /work/users.js /homepage/ /UsersGuide/')
        (self.site / 'runtime.a').write_bytes(b'!<arch>\n\xff\0/src/lib.rs\0/rustc/library/')
        self.assertEqual(self.scan(0), 'scanned 2 files; 0 affected\n')

    def test_reports_each_affected_file_without_contents(self):
        (self.site / 'packs').mkdir()
        (self.site / 'packs/lib.a').write_bytes(b'!<arch>\n\xff/home/private-user/src\0/home/private-user')
        (self.site / 'app.wasm').write_bytes(b'\0asm\0/Users/private-user/.cargo')
        (self.site / 'index.html').write_bytes(b'clean')
        self.assertEqual(self.scan(1).splitlines(), [
            'home path: app.wasm at byte 5',
            'home path: packs/lib.a at byte 9',
            'scanned 3 files; 2 affected',
        ])


if __name__ == '__main__':
    unittest.main()
