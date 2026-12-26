import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from compare import HEADER, HIRES, run_edge


class EdgeOutputTests(unittest.TestCase):
    def test_rejects_missing_truncated_and_trailing_output(self):
        scenario = bytes([0, HIRES]) + bytes(HEADER - 2 + 65536)
        items = [(0, "hires", "static", scenario)]
        for size in (0, 191, 192, 193):
            with self.subTest(size=size), tempfile.TemporaryDirectory() as tmp:
                def run(*args, **kwargs):
                    Path(tmp, "edge-out.bin").write_bytes(bytes(size))

                with patch("compare.subprocess.run", side_effect=run):
                    if size == 192:
                        self.assertEqual(run_edge(tmp, items, tmp)[("II", "hires right edge dot")], [1, 192, 0, 0])
                    else:
                        with self.assertRaisesRegex(ValueError, "edge output"):
                            run_edge(tmp, items, tmp)
