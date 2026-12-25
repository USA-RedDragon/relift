#!/usr/bin/env python3
"""The conflict marker check fails on tracked files that hold an unresolved merge."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CHECK = ROOT / "scripts" / "ci" / "conflict_markers.py"


def repo(files):
    work = tempfile.TemporaryDirectory()
    path = Path(work.name)
    subprocess.run(["git", "init", "-q", str(path)], check=True)
    for name, text in files.items():
        f = path / name
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_text(text)
    subprocess.run(["git", "-C", str(path), "add", "-A"], check=True)
    return work, path


def run(path):
    return subprocess.run(
        [sys.executable, "-I", str(CHECK), str(path)],
        capture_output=True, text=True, timeout=60,
    )


class ConflictMarkers(unittest.TestCase):
    def test_a_clean_tree_passes(self):
        work, path = repo({"a.sh": "#!/bin/sh\necho ok\n", "b.md": "Text\n\n=====\n"})
        with work:
            result = run(path)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_a_merged_file_fails_and_is_named(self):
        text = "x\n<<<<<<< HEAD\na\n=======\nb\n>>>>>>> abc1234 (topic)\n"
        work, path = repo({"dir/build.sh": text})
        with work:
            result = run(path)
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertIn("dir/build.sh:2", result.stdout)
            self.assertIn("dir/build.sh:6", result.stdout)

    def test_a_diff3_base_marker_fails(self):
        work, path = repo({"c.rs": "fn a() {}\n||||||| base\n"})
        with work:
            self.assertEqual(run(path).returncode, 1)

    def test_vendor_is_exempt(self):
        text = "<<<<<<< HEAD\na\n=======\nb\n>>>>>>> other\n"
        work, path = repo({"vendor/lib/x.c": text})
        with work:
            result = run(path)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_binary_files_are_skipped(self):
        work, path = repo({"blob.bin": ""})
        with work:
            (path / "blob.bin").write_bytes(b"\x00<<<<<<< HEAD\n")
            subprocess.run(["git", "-C", str(path), "add", "-A"], check=True)
            self.assertEqual(run(path).returncode, 0)

    def test_markers_inside_a_line_are_not_conflicts(self):
        work, path = repo({"d.py": "s = '<<<<<<< HEAD'\n"})
        with work:
            self.assertEqual(run(path).returncode, 0)

    def test_this_repository_is_clean(self):
        result = run(ROOT)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
