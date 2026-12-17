#!/usr/bin/env python3
"""Exercise the actual macOS workflow notice-copy commands, without signing."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SOURCE = Path(os.environ.get("RELIFT_NOTICE_SOURCE", ROOT))


class MacNoticePackaging(unittest.TestCase):
    def package(self, remove=None):
        parent = Path(os.environ.get("CI_WORK", Path.home() / ".cache" / "relift-ci"))
        parent.mkdir(parents=True, exist_ok=True)
        temporary = tempfile.TemporaryDirectory(prefix="mac-notices-", dir=parent)
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        launcher = root / "launcher"
        launcher.mkdir()
        shutil.copytree(SOURCE / "launcher/licenses", launcher / "licenses")
        scripts = root / "scripts/ci"
        scripts.mkdir(parents=True)
        shutil.copyfile(SOURCE / "scripts/ci/test_launcher_notices.py", scripts / "test_launcher_notices.py")
        if remove:
            (launcher / "licenses" / remove).unlink()
        workflow = (ROOT / ".github/workflows/launcher.yaml").read_text()
        block = workflow.split("- if: runner.os == 'macOS'", 1)[1].split("- uses:", 1)[0]
        commands = [line.strip() for line in block.splitlines()
                    if "licenses" in line or "Contents/Resources" in line]
        self.assertTrue(commands, "macOS packaging never copies its notices")
        result = subprocess.run(["bash", "-eu", "-c", "\n".join(commands)],
                                cwd=launcher, capture_output=True, text=True, timeout=20)
        return result, launcher / "relift.app/Contents/Resources/licenses"

    def test_full_pinned_notice_collection_reaches_app_resources(self):
        result, destination = self.package()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        check = runpy.run_path(str(SOURCE / "scripts/ci/test_launcher_notices.py"))["check_collection"]
        check(destination)
        for source in (SOURCE / "launcher/licenses").rglob("*"):
            if source.is_file():
                self.assertEqual(source.read_bytes(),
                                 (destination / source.relative_to(SOURCE / "launcher/licenses")).read_bytes())


    def test_missing_full_text_refuses_the_bundle(self):
        result, _ = self.package(remove="verbatimfonttexts/OFL.txt")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("OFL.txt", result.stderr)
        self.assertIn("FileNotFoundError", result.stderr)

    def test_missing_attribution_refuses_the_bundle(self):
        result, _ = self.package(remove="FONT-NOTICES")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("FONT-NOTICES", result.stderr)
        self.assertIn("FileNotFoundError", result.stderr)


if __name__ == "__main__":
    unittest.main()
