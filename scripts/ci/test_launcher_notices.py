#!/usr/bin/env python3
"""Offline stdlib checks for the scoped launcher font notice collection."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
LICENSES = ROOT / 'launcher/licenses'
EXPECTED = {
    'UFL.txt': '2f0015108d68627bd788d313f529c21ff4da2c2c42a5e1f3883acc83480f9002',
    'OFL.txt': '6a73f9541c2de74158c0e7cf6b0a58ef774f5a780bf191f2d7ec9cc53efe2bf2',
    'Hack-Regular.txt': '47c0cccbeec7e8614548cc485588b28149e7874188df5f41b36efebcee285c87',
    'emoji-icon-font-mit-license.txt': 'b9d2c1d909aa149996fd4c91dcb92b2362a04431640c1d200959da94caf8cde1',
}


def check_collection(directory):
    manifest = json.loads((directory / 'manifest.json').read_text())
    if manifest['version'] != 1 or manifest['crate']['version'] != '0.38.1':
        raise ValueError('unexpected manifest or font crate version')
    if manifest['crate']['sha256'] != 'ce0a6abdf4287d0cf22a9f1e0e7397e1a8cf7ac7210c5161e82db904e7fdafe4':
        raise ValueError('unexpected pinned crate checksum')
    files = manifest['files']
    if len(files) != len(EXPECTED):
        raise ValueError('incomplete font text collection')
    seen = set()
    for entry in files:
        path = Path(entry['path'])
        if path.as_posix() != 'verbatimfonttexts/' + path.name or path.name not in EXPECTED or path.name in seen:
            raise ValueError('unexpected or duplicate license path')
        seen.add(path.name)
        data = (directory / path).read_bytes()
        if entry['sha256'] != EXPECTED[path.name] or hashlib.sha256(data).hexdigest() != EXPECTED[path.name]:
            raise ValueError('font text differs from pinned original')
        expected_url = ('https://raw.githubusercontent.com/emilk/egui/'
                        '4c9460b644b27168d16fdadf646f4390aab2250f/'
                        'crates/epaint_default_fonts/fonts/' + path.name)
        if entry['source_url'] != expected_url:
            raise ValueError('unpinned font text source')
    notices = (directory / 'FONT-NOTICES').read_text()
    for attribution in ('Copyright 2011 Canonical Ltd.', 'Copyright 2013 Google Inc.',
                        'Copyright (c) 2018 Source Foundry Authors',
                        'Copyright (c) 2003 by Bitstream, Inc.', 'Copyright (c) 2014 John Slegers'):
        if attribution not in notices:
            raise ValueError('missing font copyright: ' + attribution)
    if {font['file'] for font in manifest['fonts']} != {
            'Ubuntu-Light.ttf', 'NotoEmoji-Regular.ttf', 'Hack-Regular.ttf', 'emoji-icon-font.ttf',
            'egui-icons.ttf'}:
        raise ValueError('incomplete font inventory')


class FontNoticeTests(unittest.TestCase):
    def test_complete_pinned_collection(self):
        self.assertTrue((LICENSES / 'manifest.json').is_file(), 'font manifest must be bundled')
        check_collection(LICENSES)

    def mutated(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        target = Path(temporary.name) / 'licenses'
        shutil.copytree(LICENSES, target)
        return target

    def test_rejects_missing_full_text(self):
        target = self.mutated()
        (target / 'verbatimfonttexts/OFL.txt').unlink()
        with self.assertRaises(OSError):
            check_collection(target)

    def test_rejects_abbreviated_text(self):
        target = self.mutated()
        (target / 'verbatimfonttexts/Hack-Regular.txt').write_text('Hack: MIT license\n')
        with self.assertRaisesRegex(ValueError, 'pinned original'):
            check_collection(target)

    def test_rejects_forged_manifest_hash(self):
        target = self.mutated()
        path = target / 'manifest.json'
        manifest = json.loads(path.read_text())
        manifest['files'][0]['sha256'] = '0' * 64
        path.write_text(json.dumps(manifest))
        with self.assertRaisesRegex(ValueError, 'pinned original'):
            check_collection(target)

    def test_rejects_missing_font_attribution(self):
        target = self.mutated()
        path = target / 'FONT-NOTICES'
        path.write_text(path.read_text().replace('Copyright 2013 Google Inc.', 'Google'))
        with self.assertRaisesRegex(ValueError, 'missing font copyright'):
            check_collection(target)


class PackagingCopyTests(unittest.TestCase):
    def copy_block(self, script, variables):
        text = (ROOT / script).read_text()
        begin, end = '# BEGIN launcher font notices', '# END launcher font notices'
        self.assertIn(begin, text, 'packager must copy the font notice collection')
        block = text.split(begin, 1)[1].split(end, 1)[0]
        result = subprocess.run(['bash', '-eu', '-c', block], env=variables,
                                text=True, capture_output=True)
        return result

    def test_appimage_copies_actual_full_texts(self):
        with tempfile.TemporaryDirectory() as temporary:
            work = Path(temporary)
            (work / 'AppDir').mkdir()
            result = self.copy_block('launcher/appimage.sh',
                                     {'here': str(ROOT / 'launcher'), 'work': str(work), 'PATH': '/usr/bin:/bin'})
            self.assertEqual(result.returncode, 0, result.stderr)
            check_collection(work / 'AppDir/licenses')

    def test_android_copies_actual_full_texts(self):
        with tempfile.TemporaryDirectory() as temporary:
            stage = Path(temporary)
            result = self.copy_block('launcher/android/package.sh',
                                     {'here': str(ROOT / 'launcher'), 'stage': str(stage), 'PATH': '/usr/bin:/bin'})
            self.assertEqual(result.returncode, 0, result.stderr)
            check_collection(stage / 'assets/licenses')

    def test_copy_fails_when_source_is_missing(self):
        for script in ('launcher/appimage.sh', 'launcher/android/package.sh'):
            with self.subTest(script=script), tempfile.TemporaryDirectory() as temporary:
                work = Path(temporary)
                (work / 'AppDir').mkdir()
                result = self.copy_block(script, {'here': str(work / 'missing'), 'work': str(work),
                                                 'stage': str(work), 'PATH': '/usr/bin:/bin'})
                self.assertNotEqual(result.returncode, 0)

    def test_android_adds_notices_before_signing(self):
        text = (ROOT / 'launcher/android/package.sh').read_text()
        self.assertIn('-A "$stage/assets"', text)
        self.assertLess(text.index('# BEGIN launcher font notices'), text.index('"$tools/aapt2" link'))


class ServoNoticeTests(unittest.TestCase):
    def test_corresponding_modified_source_instructions(self):
        path = ROOT / 'runtime/host/wasm-servo/THIRD-PARTY.md'
        self.assertTrue(path.is_file(), 'Servo executable recipients need source instructions')
        text = path.read_text()
        self.assertIn('d3c09dcb1e33f1106af961a2bb2e9db953b1edf8', text)
        self.assertIn('MPL-2.0 AND BSD-3-Clause', text)
        self.assertIn('modifications', text)
        for name in ('servo-constellation', 'servo-constellation-traits', 'servo-net',
                     'servo-net-traits', 'servo-script', 'servo-script-bindings'):
            self.assertIn('vendor/' + name, text)
            self.assertIn('https://static.crates.io/crates/' + name + '/' + name + '-0.9.0.crate', text)


if __name__ == '__main__':
    unittest.main()
