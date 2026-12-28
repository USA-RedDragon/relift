import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).with_name("mode1_probe.py")


def report(cpu, target, site, kind="missed code"):
    return (f"relift stop report 1\nkind: {kind}\nguest layer: segacd\ncpu: m68k\n"
            f"cpu id: {cpu}\ntarget: {target}\nsite: {site}\n"
            "target words: private-sentinel\nregisters:\nprivate-sentinel\nend of report\n").encode()


class StopTest(unittest.TestCase):
    def test_owner_local_report_is_reduced_to_fixed_labels(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "private-report"
            path.write_bytes(report(2, "0x6078", "0x81234"))
            proc = subprocess.run([sys.executable, SCRIPT, "--stop-report", path], capture_output=True)
        self.assertEqual((proc.returncode, proc.stdout, proc.stderr),
                         (0, b"stop\tmissed code\nstop_cpu\tSub 68000\ntarget_region\tPRG-RAM\n"
                             b"site_region\tword RAM\n", b""))

    def test_mode1_maps_the_main_cpu_and_rejects_unknown_fields(self):
        from mode1_probe import stop_lines
        self.assertEqual(stop_lines(report(0, "0x400100 annotation", "0xeffffc")),
                         ("stop\tmissed code", "stop_cpu\tMain 68000",
                          "target_region\tBIOS ROM", "site_region\twork RAM"))
        self.assertEqual(stop_lines(report(0, "0x100", "0x420000"))[-2:],
                         ("target_region\tcartridge", "site_region\tPRG-RAM"))
        self.assertEqual(stop_lines(report(2, "0x400100", "unknown"))[-2:],
                         ("target_region\tunmapped", "site_region\tunknown"))
        self.assertEqual(stop_lines(report(2, "0x6078", "unknown", "private-sentinel")),
                         ("stop\tother", "stop_cpu\tSub 68000", "target_region\tPRG-RAM", "site_region\tunknown"))
        self.assertEqual(stop_lines(report(2, "0x6078", "unknown").replace(b"end of report", b"")), ())
