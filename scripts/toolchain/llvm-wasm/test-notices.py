"""Regression test: python3 test-notices.py UNPACKED_TOOLCHAIN WASI_LIBC_TAR_GZ"""
import hashlib
import io
import json
from pathlib import Path
import re
import sys
import tarfile
import unittest


class PackedNotices(unittest.TestCase):
    def test_pinned_documents(self):
        pins = dict(line.split('=', 1) for line in Path(__file__).with_name('pins.env')
                    .read_text().splitlines() if line and not line.startswith('#'))
        raw = archive.read_bytes()
        self.assertEqual(hashlib.sha256(raw).hexdigest(), pins['WASI_LIBC_SHA256'])
        manifest = json.loads((pack / 'manifest.json').read_bytes())
        self.assertEqual(manifest['wasi_libc'], pins['WASI_LIBC_COMMIT'])
        files = {item['path']: item for item in manifest['files']}

        def checked(name):
            self.assertTrue(name in files, f'missing manifest entry: {name}')
            data = (pack / name).read_bytes()
            self.assertEqual(len(data), files[name]['size'])
            self.assertEqual(hashlib.sha256(data).hexdigest(), files[name]['sha256'])
            return data

        self.assertTrue(checked('LICENSE-LLVM.TXT'))
        base = 'sysroot/licenses/wasi-libc/'
        credits = {}
        with tarfile.open(fileobj=io.BytesIO(raw), mode='r:gz') as source:
            for member in source:
                if not member.isfile():
                    continue
                name = member.name.split('/', 1)[1]
                if name.startswith('test/'):
                    continue
                if Path(name).name.startswith(('LICENSE', 'NOTICE', 'COPYING', 'COPYRIGHT')):
                    target = name.replace('NOTICE.wasi-libc.md', 'NOTICE-wasi-libc.md')
                    self.assertEqual(checked(base + target), source.extractfile(member).read())
                if name.startswith('libc-top-half/musl/src/math/') and name.endswith('.c'):
                    for block in re.findall(rb'/\*.*?\*/', source.extractfile(member).read(), re.S):
                        if (b'copyright' not in block.lower() and any(author in block for author in
                                (b'Ian Lance Taylor', b'Bruce D. Evans', b'David Schultz'))):
                            credits.setdefault(block, []).append(name.encode())

        # These credits are separate comments, not part of the Sun grant.
        # Remove only exact source bytes with their full path lists, then
        # verify the original reviewed grants (dlmalloc, emmalloc, TRE, math).
        self.assertEqual(len(credits), 7)
        self.assertEqual(sum(map(len, credits.values())), 24)
        grants = checked(base + 'NOTICE-source.txt')
        for block, paths in credits.items():
            record = b'\n' + b'\n'.join(paths) + b'\n' + block + b'\n'
            self.assertEqual(grants.count(record), 1, paths)
            grants = grants.replace(record, b'', 1)
        # A pin update requires reviewing the extracted comments again.
        self.assertEqual(hashlib.sha256(grants).hexdigest(),
                         'b4bc723404ab1df65e491de885330eeeebf1036316d720717cb818da933eafaf')


if __name__ == '__main__':
    pack, archive = map(Path, sys.argv[1:])
    unittest.main(argv=sys.argv[:1])
