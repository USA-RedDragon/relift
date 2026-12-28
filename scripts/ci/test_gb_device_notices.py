"""Check the locked Rustyboi grant without Cargo or release artifacts."""
import re
import runpy
import tomllib
import unittest
from pathlib import Path

CI = Path(__file__).resolve().parent
LOCK = CI.parents[1] / 'guests/gb/devices/Cargo.lock'


class DeviceNoticePolicy(unittest.TestCase):
    def test_locked_rustyboi_revision_has_a_reviewed_grant(self):
        grants = runpy.run_path(str(CI / 'gb-device-notices.py'))['GIT_GRANTS']
        packages = tomllib.loads(LOCK.read_text(encoding='utf-8'))['package']
        rustyboi = [p for p in packages if p['name'].startswith('rustyboi-')]
        self.assertTrue(rustyboi, 'no Rustyboi packages in the GB device lockfile')
        for package in rustyboi:
            with self.subTest(package=package['name']):
                source = package.get('source', '')
                match = re.fullmatch(r'git\+(https://[^?]+)\?rev=([0-9a-f]{40})#\2', source)
                self.assertIsNotNone(match, f'expected an exact Rustyboi pin: {source}')
                self.assertIn(match.groups(), grants,
                              f'{source}: review the exact root grant in gb-device-notices.py')


if __name__ == '__main__':
    unittest.main()
