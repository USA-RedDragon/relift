#!/usr/bin/env python3
"""Offline checks for the notices on both AppImage packaging paths."""
import hashlib
import json
from pathlib import Path
import runpy
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
LICENSES = ROOT / 'relift/licenses/appimage-runtime'
NOTICE = 'appimage-runtime-NOTICES.txt'
SOURCE = 'appimage-runtime-20251108-relink.tar.gz'
FILES = runpy.run_path(str(ROOT / 'scripts/ci/appimage_runtime_files.py'))


class AppImageNotices(unittest.TestCase):
    def test_verbatim_component_licenses(self):
        self.assertTrue((LICENSES / 'manifest.json').is_file(), 'missing AppImage runtime license manifest')
        manifest = json.loads((LICENSES / 'manifest.json').read_bytes())
        self.assertEqual({entry['component'] for entry in manifest['licenses']},
                         {'type2-runtime', 'libfuse', 'squashfuse', 'musl', 'zstd', 'zlib',
                          'mimalloc', 'Zig compiler runtime (AArch64)'})
        bundled = (LICENSES / NOTICE).read_bytes()
        self.assertEqual(bundled, FILES['rendered_notice']())
        for entry in manifest['licenses']:
            with self.subTest(entry=entry):
                data = (LICENSES / entry['file']).read_bytes()
                self.assertTrue(data.strip())
                self.assertEqual(hashlib.sha256(data).hexdigest(), entry['sha256'])
                self.assertIn(data, bundled)

    def test_source_and_relink_offer(self):
        self.assertTrue((LICENSES / NOTICE).is_file(), 'missing AppImage runtime source/relink pointer')
        notice = (LICENSES / NOTICE).read_text()
        self.assertIn('built by relift', notice)
        self.assertIn('dd6cebedcbddde9c82f89b011e8e1d40b6e43868', notice)
        self.assertIn(SOURCE, notice)
        self.assertIn('three years', notice)
        self.assertIn('LGPL', notice)

    def test_runtime_and_source_pins_match_packagers(self):
        manifest = json.loads((LICENSES / 'manifest.json').read_bytes())
        rust = (ROOT / 'relift/src/appimage_runtime.rs').read_text()
        launcher = (ROOT / 'launcher/appimage.sh').read_text()
        offer = (LICENSES / NOTICE).read_text()
        workflow = (ROOT / '.github/workflows/appimage-runtime.yaml').read_text()
        self.assertIn(f'pub const TAG: &str = "{manifest["release_tag"]}";', rust)
        self.assertIn('--release-tag', workflow)
        result = subprocess.run(['python3', '-IB', ROOT / 'scripts/ci/appimage_runtime_files.py',
                                 '--release-tag'], capture_output=True, text=True, check=True)
        self.assertEqual(result.stdout.strip(), manifest['release_tag'])
        self.assertIn(manifest['release_tag'], offer)
        self.assertIn('include_str!("../../scripts/toolchain/appimage-runtime/SHA256SUMS")', rust)
        self.assertIn('--runtime-digest "$ARCH"', launcher)

    def test_game_packager_stages_notice(self):
        source = (ROOT / 'relift/src/appimage.rs').read_text()
        self.assertIn(f'include_bytes!("../licenses/appimage-runtime/{NOTICE}")', source)
        self.assertIn(f'&dir.join("{NOTICE}")', source)

    def test_launcher_stages_notice_with_application_and_in_license_dir(self):
        script = (ROOT / 'launcher/appimage.sh').read_text()
        begin = '# BEGIN AppImage runtime notices'
        self.assertIn(begin, script, 'launcher does not stage AppImage runtime notices')
        block = script.split(begin, 1)[1].split('# END AppImage runtime notices', 1)[0]
        with tempfile.TemporaryDirectory(dir=Path.cwd()) as temporary:
            work = Path(temporary)
            (work / 'AppDir').mkdir()
            result = subprocess.run(['bash', '-eu', '-c', block], capture_output=True, text=True,
                                    env={'here': str(ROOT / 'launcher'), 'work': str(work), 'PATH': '/usr/bin:/bin'})
            self.assertEqual(result.returncode, 0, result.stderr)
            for target in ('', 'usr/share/licenses/relift-launcher'):
                self.assertEqual((work / 'AppDir' / target / NOTICE).read_bytes(), (LICENSES / NOTICE).read_bytes())


if __name__ == '__main__':
    unittest.main()
