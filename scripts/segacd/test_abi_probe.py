"""Exercise the private Sega CD report output without firmware."""

import contextlib
import io
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from abi_probe import main, run_local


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

    def test_runner_reports_only_the_failed_stage(self):
        for steps, detail in [
            ([subprocess.CalledProcessError(9, "private-import")], "import failed"),
            ([None, subprocess.TimeoutExpired("private-build", 1)], "build timed out"),
            ([None, None, OSError("private-run")], "run failed"),
            ([None, None, None], "no report"),
        ]:
            with self.subTest(detail=detail), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                output, diagnostic = io.StringIO(), io.StringIO()
                with (contextlib.redirect_stdout(output), contextlib.redirect_stderr(diagnostic),
                      patch("abi_probe.subprocess.run", side_effect=steps) as child):
                    self.assertEqual(run_local(root / "absent-bios.bin", root, "private-cli"), 2)
                self.assertEqual(diagnostic.getvalue(), f"cdbios: {detail}\n")
                self.assertEqual(child.call_count, len(steps))
                for call in child.call_args_list:
                    self.assertEqual(call.kwargs["timeout"], 600)
                    self.assertEqual(call.kwargs["stdout"], subprocess.DEVNULL)
                    self.assertEqual(call.kwargs["stderr"], subprocess.DEVNULL)
                self.assertTrue(all(line.endswith("\tunresolved") for line in output.getvalue().splitlines()))

    def test_cli_sets_the_per_stage_timeout(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            argv = ["abi_probe.py", "run", str(root / "absent-bios.bin"), str(root),
                    "--relift", "private-cli", "--timeout-seconds", "37"]
            with (contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()),
                  patch("abi_probe.sys.argv", argv),
                  patch("abi_probe.subprocess.run", side_effect=OSError("private-cli")) as child):
                self.assertEqual(main(), 2)
            self.assertEqual(child.call_args.kwargs["timeout"], 37)


if __name__ == "__main__":
    unittest.main()
