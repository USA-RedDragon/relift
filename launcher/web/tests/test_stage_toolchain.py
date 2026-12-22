"""Toolchain packs must carry notices even when every listed digest matches."""
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import stage


WASI = 'sysroot/licenses/wasi-libc/'
NOTICES = ['LICENSE-LLVM.TXT'] + [WASI + path for path in (
    'LICENSE', 'LICENSE-APACHE', 'LICENSE-APACHE-LLVM', 'LICENSE-MIT',
    'libc-bottom-half/cloudlibc/LICENSE', 'libc-top-half/musl/COPYRIGHT',
    'fts/musl-fts/COPYING', 'fts/musl-fts/NOTICE-wasi-libc.md',
    'tools/wasi-headers/LICENSE', 'NOTICE-source.txt',
)]


class StageToolchain(unittest.TestCase):
    def test_required_notices_are_manifest_entries(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        pack = root / 'pack'
        manifest = dict(version='22.1.8-r1', target='wasm32-wasip1', clang='bin/clang.wasm',
                        wasm_ld='bin/wasm-ld.wasm', sysroot='sysroot', resource_dir='resource')
        files = []
        for path in [manifest['clang'], manifest['wasm_ld'], 'sysroot/lib/wasm32-wasip1/crt1-command.o',
                     'resource/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a', *NOTICES]:
            data = b'\0asm\1\0\0\0' if path.endswith('.wasm') else b'fixture'
            (pack / path).parent.mkdir(parents=True, exist_ok=True)
            (pack / path).write_bytes(data)
            files.append(dict(path=path, size=len(data), sha256=hashlib.sha256(data).hexdigest()))

        def publish(entries, dest):
            (pack / 'manifest.json').write_text(json.dumps(dict(manifest, files=entries)))
            stage.stage_pack(pack, root / dest)

        publish(files, 'complete')
        for index, name in enumerate(NOTICES):
            # A file left on disk but absent from the manifest won't ship.
            with self.subTest(name=name):
                with self.assertRaisesRegex(ValueError, 'missing or empty required file') as error:
                    publish([entry for entry in files if entry['path'] != name], str(index))
                self.assertIn(name, str(error.exception))
