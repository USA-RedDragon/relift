"""Offline Windows package checks. Set RELIFT_LAUNCHER_DIST to a sealed release
folder to check both actual executables with llvm-readobj. Never run a downloaded binary.
"""
import hashlib
import json
import mmap
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest

import release


WINDOWS = {
    'relift-launcher-windows-x64.exe': ('x86_64-pc-windows-msvc', 0x8664),
    'relift-launcher-windows-arm64.exe': ('aarch64-pc-windows-msvc', 0xAA64),
}


def check_image(path, name):
    if path.is_symlink() or not path.is_file() or not path.stat().st_size:
        raise ValueError(f'Not a regular, nonempty file: {path}')
    headers = subprocess.check_output(['llvm-readobj', '--file-headers', path], text=True)
    machine = re.search(r'Machine: \S+ \((0x[0-9A-Fa-f]+)\)', headers)
    if not machine or int(machine[1], 16) != WINDOWS[name][1]:
        raise ValueError(f'Wrong machine for {name}')
    if ('Magic: 0x20B' not in headers or 'IMAGE_FILE_EXECUTABLE_IMAGE' not in headers
            or 'IMAGE_FILE_DLL' in headers):
        raise ValueError(f'Expected a PE32+ executable: {path}')


def check_launcher(path, name):
    check_image(path, name)
    # Both are embedded by --licenses. These markers catch an unrelated EXE;
    # they are not a substitute for checking --licenses on the native host.
    with path.open('rb') as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as image:
        for marker in (b'The relift Launcher is free software:', b'===== Launcher dependency notices ====='):
            if image.find(marker) < 0:
                raise ValueError(f'Missing embedded launcher notice {marker!r}: {path}')


class WindowsPackages(unittest.TestCase):
    def test_windows_checkout_keeps_pinned_font_bytes(self):
        # --licenses embeds these files directly from the runner's checkout.
        repo = Path(__file__).resolve().parents[1]
        licenses = Path('launcher/licenses')
        manifest = json.loads((repo / licenses / 'manifest.json').read_bytes())
        paths = {(licenses / row['path']).as_posix(): row['sha256'] for row in manifest['files']}
        with TemporaryDirectory() as tmp:
            subprocess.run(['git', '-c', 'core.autocrlf=true', 'checkout-index',
                            f'--prefix={Path(tmp).as_posix()}/', '--', *paths], cwd=repo, check=True)
            for path, expected in paths.items():
                with self.subTest(path=path):
                    self.assertEqual(hashlib.sha256((Path(tmp) / path).read_bytes()).hexdigest(),
                                     expected)

    def test_target_pairs(self):
        workflow = Path(__file__).resolve().parents[1] / '.github/workflows/launcher.yaml'
        text = workflow.read_text(encoding='utf-8')
        self.assertEqual({n for n in release.ARTIFACTS if n.endswith('.exe')}, set(WINDOWS))
        for name, (target, _) in WINDOWS.items():
            self.assertRegex(text, rf'rust: {target}\n +file: {re.escape(name)}\n')

    def test_checksums_gates_upload_on_sealed_windows_packages(self):
        workflow = Path(__file__).resolve().parents[1] / '.github/workflows/launcher.yaml'
        jobs = workflow.read_text(encoding='utf-8').split('\n  checksums:\n', 1)[1]
        checksums = jobs.split('\n  draft:', 1)[0]
        before_upload, upload = checksums.split('uses: actions/upload-artifact@', 1)
        self.assertIn('name: sealed-launcher', upload)
        after_seal = before_upload.split('--seal dist', 1)[1]
        self.assertIn('RELIFT_LAUNCHER_DIST=dist python3 -B launcher/test_windows_package.py -v',
                      [line.strip() for line in after_seal.splitlines()])

    @unittest.skipUnless(shutil.which('llvm-readobj'), 'PE controls require llvm-readobj')
    def test_reject_swapped_machines(self):
        # Existing pip launchers are only PE parser controls, not relift builds.
        try:
            from pip._vendor import distlib
        except ImportError:
            self.skipTest('pip distlib PE controls unavailable')
        root = Path(distlib.__file__).parent
        for arch, control in [('x64', 'w64.exe'), ('arm64', 'w64-arm.exe')]:
            with self.subTest(arch=arch):
                path = root / control
                if not path.is_file():
                    self.skipTest(f'{control} unavailable')
                name = f'relift-launcher-windows-{arch}.exe'
                check_image(path, name)
                other, = WINDOWS.keys() - {name}
                with self.assertRaisesRegex(ValueError, 'notice'):
                    check_launcher(path, name)
                with self.assertRaisesRegex(ValueError, 'machine'):
                    check_image(path, other)

    @unittest.skipUnless(os.getenv('RELIFT_LAUNCHER_DIST'), 'no sealed launcher packages supplied')
    def test_sealed_windows_packages(self):
        root = Path(os.environ['RELIFT_LAUNCHER_DIST'])
        lines = (root / 'SHA256SUMS').read_text(encoding='ascii').splitlines()
        for name in WINDOWS:
            with self.subTest(name=name):
                path = root / name
                check_launcher(path, name)
                with path.open('rb') as stream:
                    digest = hashlib.file_digest(stream, 'sha256').hexdigest()
                self.assertEqual([line for line in lines if line.endswith('  ' + name)],
                                 [f'{digest}  {name}'])


if __name__ == '__main__':
    unittest.main()