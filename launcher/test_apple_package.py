"""Offline checks for the desktop Apple packages. Never invoke signing tools."""
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[1]
WORKFLOW = (ROOT / '.github/workflows/launcher.yaml').read_text()
PACKAGES = {
    'aarch64-apple-darwin': 'relift-launcher-macos-arm64.app.zip',
    'x86_64-apple-darwin': 'relift-launcher-macos-x64.app.zip',
}


class ApplePackageTests(unittest.TestCase):
    def test_targets_reach_the_matching_signing_jobs(self):
        build = WORKFLOW.split('  build:\n', 1)[1].split('    defaults:', 1)[0]
        rows = re.findall(r'- runner: macos-\S+\s+rust: (\S+)\s+file: (\S+)', build)
        self.assertCountEqual(rows, PACKAGES.items())
        sign = WORKFLOW.split('  sign:\n', 1)[1].split('  checksums:\n', 1)[0]
        files = re.search(r'file: \[([^\]]+)\]', sign).group(1)
        self.assertCountEqual([name.strip() for name in files.split(',')], PACKAGES.values())

    def test_release_repackages_the_verified_bundle_with_its_parent(self):
        # The updater unpacks relift.app, not a loose Contents directory. The
        # push job recreates this archive independently of the rehearsal ZIP.
        sign = WORKFLOW.split('  sign:\n', 1)[1].split('  checksums:\n', 1)[0]
        self.assertIn("if: github.event_name == 'push'", sign.split('    steps:', 1)[0])
        remaining = sign
        for step in ('name: unsigned-${{ matrix.file }}', 'ditto -x -k "$FILE" .',
                     'codesign --force --options runtime --timestamp', 'TeamIdentifier=$TEAM_ID',
                     'xcrun notarytool submit submission.zip', 'xcrun stapler staple relift.app',
                     'codesign --verify --deep --strict relift.app',
                     'spctl --assess --type execute relift.app',
                     'ditto -c -k --keepParent relift.app "$FILE"', 'name: package-${{ matrix.file }}'):
            _, found, remaining = remaining.partition(step)
            self.assertTrue(found, f'missing or out-of-order signing step: {step}')

    def test_staged_bundle_matches_the_updater(self):
        block = WORKFLOW.split("- if: runner.os == 'macOS'", 1)[1].split('\n      - ', 1)[0]
        commands = block.split('run: |\n', 1)[1]
        # Execute the actual staging and notice checks. Record the Apple tool
        # arguments, not a substitute plist or an imitation of ditto's ZIP.
        record = r'''
            plutil() { printf '%s\n' "$@" >> plist.args; }
            ditto() { printf '%s\n' "$@" >> archive.args; }
        '''
        for target, name in PACKAGES.items():
            with self.subTest(target=target), TemporaryDirectory() as tmp:
                root = Path(tmp)
                launcher = root / 'launcher'
                shutil.copytree(ROOT / 'launcher/licenses', launcher / 'licenses')
                scripts = root / 'scripts/ci'
                scripts.mkdir(parents=True)
                shutil.copyfile(ROOT / 'scripts/ci/test_launcher_notices.py',
                                scripts / 'test_launcher_notices.py')
                binary = launcher / 'target' / target / 'release/relift-launcher'
                binary.parent.mkdir(parents=True)
                binary.write_text(target)
                binary.chmod(0o755)
                (launcher / 'dist').mkdir()
                result = subprocess.run(['bash', '-eu', '-c', record + commands], cwd=launcher,
                                        env={'TARGET': target, 'FILE': name, 'TMPDIR': tmp,
                                             'RELIFT_LAUNCHER_VERSION': '1.2.3', 'PATH': '/usr/bin:/bin'},
                                        capture_output=True, text=True, timeout=20)
                self.assertEqual(result.returncode, 0, result.stderr)
                contents = launcher / 'relift.app/Contents'
                installed = contents / 'MacOS/relift-launcher'
                self.assertEqual(installed.read_bytes(), binary.read_bytes())
                self.assertTrue(installed.stat().st_mode & 0o100)
                self.assertTrue((contents / 'Resources/licenses/manifest.json').is_file())
                plist = 'relift.app/Contents/Info.plist'
                args = (launcher / 'plist.args').read_text().splitlines()
                self.assertEqual(args[:3], ['-create', 'xml1', plist])
                fields = {'CFBundleIdentifier': 'dev.relift.Launcher', 'CFBundleName': 'relift',
                          'CFBundleExecutable': installed.name, 'CFBundlePackageType': 'APPL',
                          'CFBundleVersion': '1.2.3', 'CFBundleShortVersionString': '1.2.3'}
                self.assertCountEqual([args[i:i+5] for i in range(3, len(args), 5)],
                                      [['-insert', k, '-string', v, plist] for k, v in fields.items()])
                self.assertEqual((launcher / 'archive.args').read_text().splitlines(),
                                 ['-c', '-k', '--keepParent', 'relift.app', 'dist/' + name])


if __name__ == '__main__':
    unittest.main()
