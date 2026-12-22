from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).with_name("frame-compare.py")
FIRST = "1 564481 1x1 0.000 4ab0f7b7\n"
THIRD = "3 1693443 1x1 0.000 4ab0f7b7\n"


class FrameCompare(unittest.TestCase):
    def compare(self, lifted, status, message):
        with tempfile.TemporaryDirectory() as tmp:
            oracle = Path(tmp) / "oracle.txt"
            candidate = Path(tmp) / "lifted.txt"
            oracle.write_text(FIRST + THIRD, encoding="ascii")
            candidate.write_text(lifted, encoding="ascii")
            result = subprocess.run([sys.executable, "-I", SCRIPT, oracle, candidate],
                                    encoding="utf-8", capture_output=True, check=False)
        self.assertEqual(result.returncode, status, result.stdout + result.stderr)
        self.assertIn(message, result.stdout + result.stderr)

    def test_matches_sparse_frame_indexes(self):
        self.compare(FIRST + THIRD, 0, "2 frames match")

    def test_reports_changed_cycle(self):
        self.compare(FIRST + THIRD.replace("1693443", "1693444"), 1, "frame 3: cycles")

    def test_reports_changed_picture(self):
        self.compare(FIRST + "3 1693443 1x1 1.000 feac02e5\n", 1, "frame 3: picture")

    def test_reports_missing_frame(self):
        self.compare(FIRST, 1, "missing lifted frame 3")

    def test_rejects_duplicate_frame(self):
        self.compare(FIRST + FIRST, 2, "non-increasing frame index")

    def test_rejects_decreasing_cycle(self):
        self.compare(FIRST + THIRD.replace("1693443", "564480"), 2, "decreasing guest cycle")


if __name__ == "__main__":
    unittest.main()
