"""Exercise the pack's staging/manifest boundary without a WASI toolchain."""
import hashlib
import json
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


class RuntimeNoticesTest(unittest.TestCase):
    def run_pack(self, emit_notice):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            script = root / 'scripts/ci/wasm-runtime-pack.py'
            script.parent.mkdir(parents=True)
            script.write_bytes(Path(__file__).with_name(script.name).read_bytes())
            host = root / 'runtime/host/wasm'
            host.mkdir(parents=True)
            real_host = Path(__file__).resolve().parents[2] / 'runtime/host/wasm'
            for name in ('console-sources.txt', 'console-gb-sources.txt'):
                (host / name).write_bytes((real_host / name).read_bytes())
            stager = root / 'scripts/stage-runtime-notices.sh'
            stager.touch()
            devices = root / 'devices.a'
            devices.write_bytes(b'devices')
            out = root / 'out'
            pack = out / 'relift-runtime-gb-wasm32'
            notice = b'The bundled notice.\n'

            def tools(argv, **_kwargs):
                if argv[0] == 'bash':
                    self.assertEqual(Path(argv[1]), stager)
                    dest = Path(argv[2])
                    dest.mkdir(parents=True, exist_ok=True)
                    if emit_notice:
                        (dest / 'runtime-NOTICES').write_bytes(notice)
                elif argv[:2] == ['zig', 'ar']:
                    Path(argv[3]).write_bytes(b'runtime')
                elif isinstance(argv, str):
                    (out / 'relift-runtime-gb-wasm32.tar.zst').touch()
                return subprocess.CompletedProcess(argv, 0)

            with patch.object(sys, 'argv', [str(script), 'gb', str(root / 'runtime'), str(devices), str(out), 'test']), \
                 patch.object(subprocess, 'run', tools):
                if not emit_notice:
                    with self.assertRaisesRegex(SystemExit, 'missing.*runtime-NOTICES'):
                        runpy.run_path(str(script))
                    self.assertFalse((pack / 'manifest.json').exists())
                    return
                runpy.run_path(str(script))
            files = json.loads((pack / 'manifest.json').read_text())['files']
            self.assertIn({'path': 'licenses/runtime-NOTICES', 'size': len(notice),
                           'sha256': hashlib.sha256(notice).hexdigest()}, files)

    def test_pack_without_staged_notices_fails_before_manifest(self):
        self.run_pack(False)

    def test_staged_notices_are_in_the_manifest(self):
        self.run_pack(True)


if __name__ == '__main__':
    unittest.main()
