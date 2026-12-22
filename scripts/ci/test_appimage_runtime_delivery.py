#!/usr/bin/env python3
"""Local release contract checks: no upstream binary downloads or publication."""
import hashlib
from pathlib import Path
import runpy
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
FILES = runpy.run_path(str(ROOT / 'scripts/ci/appimage_runtime_files.py'))
TAG = 'toolchain-appimage-runtime-v0.0.0'
LEGACY = 'toolchain-appimage-runtime-20251108-r2'


def sha(data):
    return hashlib.sha256(data).hexdigest()


class RuntimeDelivery(unittest.TestCase):
    def test_launcher_starts_at_the_new_github_release(self):
        with tempfile.TemporaryDirectory(dir=ROOT) as temporary:
            out = Path(temporary)
            calls = []

            def download(url, path):
                calls.append(url)
                path.write_bytes(b'release runtime' if url.startswith('https://mirror.example/') else b'corrupt')

            name = 'runtime-x86_64'
            FILES['fetch_runtime'](out / name, name, sha(b'release runtime'), 'https://mirror.example/', download)
            self.assertEqual((out / name).read_bytes(), b'release runtime')
            self.assertEqual(calls, [f'https://github.com/USA-RedDragon/relift/releases/download/{TAG}/{name}',
                                    f'https://mirror.example/{TAG}/{name}'])
            self.assertEqual(list(out.iterdir()), [out / name])

    def test_verified_legacy_source_is_the_last_resort(self):
        with tempfile.TemporaryDirectory(dir=ROOT) as temporary:
            dest = Path(temporary) / 'runtime-x86_64'
            calls = []

            def download(url, path):
                calls.append(url)
                path.write_bytes(b'release runtime' if LEGACY in url else b'damaged')

            FILES['fetch_runtime'](dest, dest.name, sha(b'release runtime'), '', download)
            self.assertEqual(dest.read_bytes(), b'release runtime')
            self.assertEqual(calls, [f'https://github.com/USA-RedDragon/relift/releases/download/{tag}/{dest.name}'
                                     for tag in (TAG, LEGACY)])

    def test_launcher_rejects_bad_public_bytes_and_leaves_no_partial(self):
        with tempfile.TemporaryDirectory(dir=ROOT) as temporary:
            out = Path(temporary)

            def download(_, path):
                path.write_bytes(b'wrong runtime')

            name = 'runtime-x86_64'
            with self.assertRaisesRegex(ValueError, 'pinned SHA-256'):
                FILES['fetch_runtime'](out / name, name, sha(b'release runtime'), '', download)
            self.assertFalse(list(out.iterdir()))

    def test_stage_refuses_checksum_that_disagrees_with_pins(self):
        pins = {'runtime-x86_64': sha(b'runtime'), 'runtime-aarch64': sha(b'arm')}
        sums = {**pins, **{name: sha(b'data') for name in (
            'type2-runtime-20251108.tar.gz', 'appimage-runtime-20251108-relink.tar.gz',
            'appimage-runtime-NOTICES.txt')}}
        with tempfile.TemporaryDirectory(dir=ROOT) as temporary:
            out = Path(temporary)
            (out / 'SHA256SUMS').write_text(''.join(f'{h}  {p}\n' for p, h in sums.items()))
            FILES['verify_asset_sums'](out, pins)
            with self.assertRaisesRegex(ValueError, 'checksum pin mismatch: runtime-x86_64'):
                FILES['verify_asset_sums'](out, {**pins, 'runtime-x86_64': sha(b'tampered')})

    def test_stage_rejects_relink_kit_missing_libfuse_objects(self):
        import tarfile
        with tempfile.TemporaryDirectory(dir=ROOT) as temporary:
            kit = Path(temporary) / 'incomplete.tar.gz'
            with tarfile.open(kit, 'w:gz') as archive:
                archive.add(ROOT / 'scripts/toolchain/appimage-runtime/RELINK.md', 'RELINK.md')
            with self.assertRaisesRegex(ValueError, 'missing link input: objects/x86_64/libfuse-objects/fuse.o'):
                FILES['verify_relink_kit'](kit)

    def test_publish_uses_proof_and_checks_public_source_before_mirroring(self):
        workflow = (ROOT / '.github/workflows/appimage-runtime.yaml').read_text()
        self.assertIn('bash scripts/toolchain/appimage-runtime/verify.sh "$RUNNER_TEMP/appimage-runtime"', workflow)
        self.assertIn('tags: ["toolchain-appimage-runtime-v*"]', workflow)
        self.assertEqual(FILES['TAG'], TAG)
        self.assertIn('release-extras.sh verify-tag', workflow)
        publish = workflow.index('gh release create')
        public_check = workflow.index('--check-offer')
        mirror = workflow.index('release-extras.sh stage-mirror')
        self.assertIn('dist/manifest.json.sig', workflow)
        self.assertIn('--appimage-upstream', workflow)
        self.assertEqual(FILES['MANIFEST']['upstream_revision'], LEGACY)
        self.assertLess(publish, public_check)
        self.assertLess(public_check, mirror)
        self.assertIn('needs: publish', workflow)


if __name__ == '__main__':
    unittest.main()
