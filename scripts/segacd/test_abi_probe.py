"""Exercise the private Sega CD report output without firmware."""

import contextlib
import io
from pathlib import Path
import tempfile
import unittest

from abi_probe import run_local


class PrivateReportTests(unittest.TestCase):
    """The owner runner never writes through a preexisting output path."""

    def test_existing_output_is_not_overwritten(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            decoy = root / "untouched"
            decoy.write_bytes(b"synthetic preexisting file")
            (root / "results.tsv").symlink_to(decoy)
            printed = io.StringIO()
            with contextlib.redirect_stdout(printed):
                self.assertEqual(run_local(root / "absent-bios.bin", root, "/bin/false"), 2)
            self.assertEqual(decoy.read_bytes(), b"synthetic preexisting file")
            self.assertTrue((root / "results.tsv").is_symlink())
            rows = printed.getvalue().splitlines()
            self.assertEqual(len(rows), 188)
            self.assertTrue(all(line.endswith("\tunresolved") for line in rows))


if __name__ == "__main__":
    unittest.main()
