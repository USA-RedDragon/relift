"""Exercise the private Sega CD report output without firmware."""

import contextlib
import io
from pathlib import Path
import subprocess
import sys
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
            ([None, None, subprocess.TimeoutExpired("private-run", 1)], "run timed out"),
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
                for index, call in enumerate(child.call_args_list):
                    self.assertEqual(call.kwargs["timeout"], 600)
                    self.assertEqual(call.kwargs["stdout"], subprocess.DEVNULL)
                    expected = subprocess.PIPE if index == 1 else subprocess.DEVNULL
                    self.assertEqual(call.kwargs["stderr"], expected)
                self.assertTrue(all(line.endswith("\tunresolved") for line in output.getvalue().splitlines()))

    def test_build_reports_the_last_error_line(self):
        error = subprocess.CalledProcessError(1, "private-build", stderr=b"private preceding output\nerror: Sega CD system program exceeds PRG RAM\n\n")
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            diagnostic = io.StringIO()
            with (contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(diagnostic),
                  patch("abi_probe.subprocess.run", side_effect=[None, error])):
                self.assertEqual(run_local(root / "absent-bios.bin", root, "private-cli"), 2)
            self.assertEqual(diagnostic.getvalue(),
                             "cdbios: build failed: error: Sega CD system program exceeds PRG RAM\n")

    def run_fixture(self, report, status=70):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            fixture = root / "authored-relift"
            fixture.write_text(f"""#!{sys.executable}
import os
from pathlib import Path
import shutil
import sys

source = Path(sys.argv[0])
reports = Path(os.environ['RELIFT_REPORT_DIR'])
path = reports / f'relift-stop-20000101-000000-{{os.getpid()}}.txt'
if source.name == 'probe':
    report = {report!r}
    if report is not None:
        path.write_bytes(report)
    print('authored private stdout')
    print('kind: bad resume from private stderr', file=sys.stderr)
    sys.exit({status})
if sys.argv[-1] == 'build':
    path.write_bytes(b'relift stop report 1\\nkind: bad resume\\n')
    exe = Path(sys.argv[2]) / 'projects/probe/build/host/probe'
    exe.parent.mkdir(parents=True)
    shutil.copy(source, exe)
""")
            fixture.chmod(0o700)
            output = root / "output"
            printed, diagnostic = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(printed), contextlib.redirect_stderr(diagnostic):
                self.assertEqual(run_local(root / "absent-bios.bin", output, str(fixture)), 2)
            self.assertEqual(list(output.iterdir()), [output / "results.tsv"])
            self.assertEqual((output / "results.tsv").read_text(), printed.getvalue())
            rows = printed.getvalue().splitlines()
            self.assertEqual(len(rows), 188)
            self.assertTrue(all(line.endswith("\tunresolved") for line in rows))
            return diagnostic.getvalue()

    def test_run_failure_reports_only_status_and_known_stop_kind(self):
        report = (b"relift stop report 1\nkind: missed code\nsummary: authored private summary\n"
                  b"target: 0x123456\ntarget words: f00d\npath: /private/authored\nend of report\n")
        self.assertEqual(self.run_fixture(report),
                         "cdbios: run failed (exit status 70; stop kind: missed code)\n")

    def test_run_failure_reports_only_the_allowlisted_genesis_summary(self):
        report = (b"relift stop report 1\nkind: genesis\nsummary: unlifted Z80 upload at reset\n"
                  b"guest layer: segacd\npath: /private/authored\nend of report\n")
        self.assertEqual(self.run_fixture(report),
                         "cdbios: run failed (exit status 70; stop kind: genesis; "
                         "summary: unlifted Z80 upload at reset)\n")

    def test_run_failure_ignores_other_genesis_summaries(self):
        for body in (b"summary: authored private summary\nsummary: unlifted Z80 upload at reset\nend of report\n",
                     b"summary: unlifted Z80 upload at reset /private/authored\nend of report\n",
                     b"summary: unlifted Z80 upload at reset\n"):
            with self.subTest(body=body):
                report = b"relift stop report 1\nkind: genesis\n" + body
                self.assertEqual(self.run_fixture(report), "cdbios: run failed (exit status 70)\n")

    def test_run_failure_ignores_unrecognized_or_missing_stop_report(self):
        for report in (None,
                       b"relift stop report 1\nkind: missed code /private/authored\n",
                       b"relift stop report 1\nkind: unrecognized\nkind: missed code\n",
                       b"relift stop report 2\nkind: missed code\n"):
            with self.subTest(report=report):
                self.assertEqual(self.run_fixture(report), "cdbios: run failed (exit status 70)\n")

    def test_non_stop_exit_reports_status_only(self):
        self.assertEqual(self.run_fixture(b"relift stop report 1\nkind: missed code\n", status=9),
                         "cdbios: run failed (exit status 9)\n")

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
