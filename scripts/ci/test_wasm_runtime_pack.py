"""wasm-runtime-pack.py writes the release version it is given into the pack manifest.

The compiler is a stub that writes empty objects and archives, so the test needs no zig;
it checks the manifest, not the build.
"""
import json
import os
import stat
import hashlib
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

PACK = Path(__file__).resolve().parent / 'wasm-runtime-pack.py'

STUB = """#!/bin/sh
# zig cc ... -c SRC -o OBJ   |   zig ar rcs ARCHIVE OBJ...
if [ "$1" = cc ]; then
  while [ $# -gt 0 ]; do [ "$1" = -o ] && : > "$2"; shift; done
elif [ "$1" = ar ]; then
  : > "$3"
fi
"""


class PackVersion(unittest.TestCase):
    def pack(self, version):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            zig = tmp / 'zig'
            zig.write_text(STUB)
            zig.chmod(zig.stat().st_mode | stat.S_IXUSR)
            runtime = tmp / 'runtime'
            (runtime / 'core/include').mkdir(parents=True)
            (runtime / 'core/include/a.h').write_text('/* header */\n')
            devices = tmp / 'libdevices.a'
            devices.write_bytes(b'!<arch>\n')
            out = tmp / 'out'
            out.mkdir()
            subprocess.run([sys.executable, '-I', str(PACK), 'gb', str(runtime), str(devices), str(out), version, str(zig)],
                           check=True, stdout=subprocess.DEVNULL, env={**os.environ})
            manifest = json.loads((out / 'relift-runtime-gb-wasm32/manifest.json').read_text())
            self.assertTrue((out / 'relift-runtime-gb-wasm32.tar.zst').is_file())
            return manifest

    def test_the_manifest_carries_the_version_it_is_given(self):
        for version in ('0.0.0', '1.2.3-rc.1'):
            m = self.pack(version)
            self.assertEqual(m['version'], version)
            self.assertEqual(m['guest'], 'gb')
            self.assertEqual(m['target'], 'wasm32-wasip1')

    def test_browser_runtime_pack_manifest_covers_common_notices(self):
        manifest = self.pack('0.0.0')
        paths = {f['path']: f for f in manifest['files']}
        source = PACK.parents[2] / 'relift/licenses/runtime-NOTICES'
        notice = paths.get('licenses/runtime-NOTICES')
        self.assertIsNotNone(notice, 'browser runtime pack is missing runtime-NOTICES')
        self.assertEqual(notice['sha256'], hashlib.sha256(source.read_bytes()).hexdigest())
        self.assertIn('licenses/FONT-NOTICES', paths)
        self.assertIn('licenses/NotoCJK-LICENSE', paths)


if __name__ == '__main__':
    unittest.main()
