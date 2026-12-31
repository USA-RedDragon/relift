import hashlib
import io
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
CODECS = (
    ('libvpx', 'vp9/decoder/vp9_decodeframe.c', 'gz', 'RELIFT_LIBVPX_DIR'),
    ('dav1d', 'src/lib.c', 'xz', 'RELIFT_DAV1D_DIR'),
)


class VideoSources(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory(prefix='video sources ')
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        scripts = self.root / 'scripts/ci'
        scripts.mkdir(parents=True)
        self.script = scripts / 'video-sources.sh'
        self.script.symlink_to(HERE / self.script.name)
        for name in ('lib.sh', 'sha256.sh'):
            (scripts / name).symlink_to(HERE / name)
        pins = self.root / 'relift/src/video-pins'
        pins.mkdir(parents=True)
        self.archives = self.root / 'cache'
        self.archives.mkdir()
        self.extract = self.root / 'unpack'
        self.mirror = self.root / 'mirror'
        self.mirror.mkdir()
        self.upstream = self.root / 'upstream'
        self.upstream.mkdir()
        self.blobs = {}
        for name, path, compression, _ in CODECS:
            top = f'{name}-1.2.3'
            origin = self.upstream / f'{name}.tar.{compression}'
            with tarfile.open(origin, f'w:{compression}') as archive:
                data = name.encode()
                entry = tarfile.TarInfo(f'{top}/{path}')
                entry.size = len(data)
                archive.addfile(entry, io.BytesIO(data))
            body = origin.read_bytes()
            sha = hashlib.sha256(body).hexdigest()
            self.blobs[name] = (body, sha)
            (pins / f'{name}.pin').write_text(f'1.2.3 {sha} {origin.as_uri()} {top}\n')

    def prepare(self, mode, mirror=''):
        env = dict(os.environ, CI_WORK=str(self.root / 'work'), CI_MIRROR_BASE=mirror)
        return subprocess.run(['bash', self.script, mode, self.archives, self.extract],
                              env=env, text=True, capture_output=True, timeout=10)

    def seed(self):
        for name, (body, _) in self.blobs.items():
            (self.archives / f'{name}-1.2.3.tar').write_bytes(body)

    def assert_sources(self, result):
        self.assertEqual(result.returncode, 0, result.stderr)
        variables = dict(line.split('=', 1) for line in result.stdout.splitlines())
        self.assertEqual(variables.keys(), {c[3] for c in CODECS})
        for name, path, _, var in CODECS:
            source = Path(variables[var])
            self.assertTrue(source.is_relative_to(self.extract))
            self.assertEqual((source / path).read_bytes(), name.encode())

    def test_prepopulated_archives_work_offline(self):
        self.seed()
        shutil.rmtree(self.upstream)
        self.assert_sources(self.prepare('--offline'))

    def test_corrupt_archive_on_offline_cache_hit_is_not_repaired_or_used(self):
        self.seed()
        archive = self.archives / 'dav1d-1.2.3.tar'
        archive.write_bytes(b'incorrect bytes')
        result = self.prepare('--offline')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('dav1d-1.2.3.tar', result.stderr)
        self.assertIn('SHA-256', result.stderr)
        self.assertEqual(result.stdout, '')
        self.assertEqual(archive.read_bytes(), b'incorrect bytes')

    def test_cache_miss_uses_the_digest_addressed_mirror(self):
        for body, sha in self.blobs.values():
            (self.mirror / sha).write_bytes(body)
        shutil.rmtree(self.upstream)
        self.assert_sources(self.prepare('--fetch', self.mirror.as_uri()))
        self.assert_sources(self.prepare('--offline'))

    def test_bad_mirror_bytes_fall_back_to_pinned_upstream(self):
        for _, sha in self.blobs.values():
            (self.mirror / sha).write_bytes(b'wrong mirror bytes')
        self.assert_sources(self.prepare('--fetch', self.mirror.as_uri()))
        self.assert_sources(self.prepare('--offline'))


if __name__ == '__main__':
    unittest.main()
