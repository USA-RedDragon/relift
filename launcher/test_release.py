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

    def test_android_icon_uses_the_launcher_mark(self):
        import xml.etree.ElementTree as xml

        root = Path(__file__).resolve().parent
        android = '{http://schemas.android.com/apk/res/android}'
        app = xml.parse(root / 'android/AndroidManifest.xml').find('application')
        icon = app.get(android + 'icon')
        self.assertEqual(icon, '@mipmap/launcher')
        self.assertEqual(app.get(android + 'roundIcon'), icon)
        res = root / 'android/res'
        adaptive = xml.parse(res / 'mipmap-anydpi/launcher.xml').getroot()
        self.assertEqual(adaptive.tag, 'adaptive-icon')
        self.assertEqual(adaptive.find('foreground').get(android + 'drawable'), '@drawable/mark')
        mark = xml.parse(res / 'drawable/mark.xml')
        source = xml.parse(root / 'assets/dev.relift.Launcher.svg')
        self.assertEqual([(p.get(android + 'fillColor'), p.get(android + 'pathData'))
                          for p in mark.iter('path')],
                         [(p.get('fill'), p.get('d')) for p in source.findall('{*}path')])

    def test_android_uses_platform_https_and_explicit_installer(self):
        root = Path(__file__).resolve().parent
        activity = (root / 'android/Launcher.java').read_text()
        self.assertIn('HttpsURLConnection', activity)
        self.assertIn('FLAG_GRANT_READ_URI_PERMISSION', activity)
        self.assertIn('Intent.ACTION_INSTALL_PACKAGE', activity)
        self.assertIn('MATCH_SYSTEM_ONLY', activity)
        self.assertIn('HTTP_PARTIAL', activity)
        self.assertIn('getPackageArchiveInfo', activity)
        self.assertIn('getLongVersionCode()', activity)
        self.assertIn('getApkContentsSigners()', activity)
        self.assertIn('getPackageName().equals', activity)
        self.assertIn('android::open', (root / 'src/downloads.rs').read_text())
        self.assertIn('android::open', (root / 'src/releases.rs').read_text())
        self.assertIn('android::install()', (root / 'src/upgrade/replace.rs').read_text())
        self.assertIn('KEYCODE_BUTTON_A', activity)
        self.assertIn('AXIS_HAT_X', activity)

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

    def test_android_update_codes_increase(self):
        self.assertTrue(hasattr(release, 'version_code'))
        codes = [release.version_code(v) for v in ('0.0.0', '0.0.1', '0.0.999', '0.1.0', '1.0.0')]
        self.assertGreater(codes[0], 0)
        self.assertEqual(codes, sorted(set(codes)))
        for version in ('0.0.1000', '0.1000.0', '2100.0.0'):
            with self.assertRaises(ValueError):
                release.version_code(version)

    def test_desktop_pairs_android_and_ios_link_job(self):
        workflow = (Path(__file__).resolve().parents[1] / '.github/workflows/launcher.yaml').read_text()
        for host, suffix in [('linux', 'AppImage'), ('windows', 'exe'), ('macos', 'app.zip')]:
            for arch in ('x64', 'arm64'):
                self.assertIn(f'relift-launcher-{host}-{arch}.{suffix}', release.ARTIFACTS)
        self.assertIn('relift-launcher-android-arm64.apk', release.ARTIFACTS)
        self.assertIn('aarch64-apple-ios', workflow)
        self.assertIn('rust-cross@sha256:', workflow)
        self.assertIn('aarch64-linux-android', workflow)
        self.assertEqual(workflow.count('runs-on:'), workflow.count('timeout-minutes: 15'))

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