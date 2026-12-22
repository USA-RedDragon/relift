"""Check the restart fixture's asset selection without starting a launcher."""
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory
import unittest

import release
from test_release import windows_image


SCRIPT = Path(__file__).parent / 'tests' / 'restart.ps1'
SHELL = shutil.which('pwsh') or shutil.which('powershell')


class WindowsRestart(unittest.TestCase):
    def test_windows_build_requires_preflight(self):
        workflow = Path(__file__).resolve().parents[1] / '.github/workflows/launcher.yaml'
        build = workflow.read_text(encoding='utf-8').split('\n  build:\n', 1)[1]
        before_upload = build.split('uses: actions/upload-artifact@', 1)[0]
        self.assertIn("if: runner.os == 'Windows'\n"
                      '        run: RELIFT_REQUIRE_POWERSHELL=1 python -B test_windows_restart.py -v '
                      'WindowsRestart.test_restart_preflight\n', before_upload)

    def test_restart_uses_release_assets(self):
        # Keep the machine/name contract checked even on hosts without PowerShell.
        script = SCRIPT.read_text(encoding='utf-8')
        pairs = re.findall(r"\$machine -eq (0x[\da-fA-F]+)\)\s*\{\s*return '([^']+)'", script)
        self.assertCountEqual([(name, int(machine, 16)) for machine, name in pairs],
                              release.WINDOWS_MACHINES.items())
        self.assertEqual(re.findall(r'(?m)^\s*\$asset\s*=\s*(.*)$', script),
                         ['Get-LauncherAsset $Before'])
        self.assertIn(r'"$root\staged\$asset"', script)
        self.assertIn('url=$asset', script)

    def test_restart_preflight(self):
        if not SHELL:
            if os.getenv('RELIFT_REQUIRE_POWERSHELL') == '1':
                self.fail('Windows restart preflight requires pwsh or powershell on PATH')
            self.skipTest('PowerShell needed for PE selection')
        with TemporaryDirectory() as tmp:
            before = Path(tmp) / 'old build.exe'
            after = Path(tmp) / 'new build.exe'

            def select(old, new):
                before.write_bytes(old)
                after.write_bytes(new)
                return subprocess.run([SHELL, '-NoProfile', '-NonInteractive', '-File',
                                       SCRIPT, before, after, '-AssetOnly'],
                                      capture_output=True, text=True, timeout=20)

            for name, machine in release.WINDOWS_MACHINES.items():
                with self.subTest(name=name):
                    image = windows_image(machine)
                    result = select(image, image)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout.strip(), name)
            x64, arm64 = windows_image(0x8664), windows_image(0xaa64)
            unsupported = windows_image(0x14c)
            cases = {'x64 to arm64': (x64, arm64), 'arm64 to x64': (arm64, x64),
                     'unsupported': (unsupported, unsupported), 'truncated': (arm64[:64], arm64),
                     'bad MZ': (x64, b'XX' + x64[2:]), 'bad PE': (arm64.replace(b'PE', b'XX'), arm64)}
            for case, (old, new) in cases.items():
                with self.subTest(case=case):
                    self.assertNotEqual(select(old, new).returncode, 0)


if __name__ == '__main__':
    unittest.main()
