import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).with_name("mode1_probe.py")
NAMES = ("BRMINIT", "BRMSTAT", "BRMSERCH", "BRMREAD", "BRMWRITE", "BRMDEL", "BRMFORMAT", "BRMDIR", "BRMVERIFY")


def firmware(mutation=None):
    rom = bytearray(0x20000)
    struct.pack_into(">4H", rom, 0, 0x00FF, 0xFF00, 0, 0x0200)
    install = [0x13FC, 2, 0xA1, 0x2001, 0x33FC, 0, 0xA1, 0x2002]
    handlers = {
        0: (0x7002, 0x7201, 0x003C, 1, 0x4E75),
        1: (0x4A78, 0x5900, 0x6706, 0x4EF9, 7, 0xFFF0, 0x707D, 0x7200, 0x4E75),
        2: (0x003C, 1, 0x4E75),
        3: (0x7001, 0x7200, 0x4E75),
        4: (0x0C78, 9, 0x8012, 0x6606, 0x4EF9, 7, 0xFFF0, 0x0C78, 10, 0x8012, 0x6606,
            0x003C, 1, 0x4E75, 0x31FC, 1, 0x5900, 0x023C, 0xFE, 0x4E75),
        5: (0x4A78, 0x5900, 0x670C, 0x31FC, 0, 0x5900, 0x023C, 0xFE, 0x4E75, 0x003C, 1, 0x4E75),
        6: (0x31FC, 0, 0x5900, 0x023C, 0xFE, 0x4E75),
        7: (0x023C, 0xFE, 0x4E75),
        8: (0x003C, 1, 0x4E75),
    }
    allocated = (0x4A78, 0x5900, 0x6706, 0x707C, 0x7201, 0x4E75, 0x707D, 0x7200, 0x4E75)
    if mutation is None:
        handlers[1] = (0x0C78, 1, 0x8012, 0x6700 | len(allocated) * 2, *allocated, *handlers[1])
    else:
        handlers[1] = allocated
    handlers[2] = (0x4A78, 0x5900, 0x670C, 0x7001, 0x7200, 0x41F9, 0x00FE, 0, 0x4E75, *handlers[2])
    if mutation == 'empty':
        handlers[4] = (0x023C, 0xFE, 0x4E75)
        handlers[5] = (0x5278, 0x5902, 0x0C78, 1, 0x5902, 0x6706, 0x003C, 1, 0x4E75, 0x023C, 0xFE, 0x4E75)
    if mutation == 'missing':
        handlers[2] = (0x003C, 1, 0x4E75)
    dispatch = []
    segments = {
        0: (0, 0x5E00, 0, 0x0200),
        0x0200: (0x41F8, 0x6000, 0x2248, 0xD3E8, 0x0018, 0xD2D1, 0x4E91, 0x60FE),
        0x5F16: (0x4EF9, 0, 0x0300),
    }
    if mutation in ('inert', 'matched'):
        from test_mode1_cd_calls import inert_calls
        route = inert_calls((5, 6), matched=mutation == 'matched')
        route[0x5F16] = route.pop(0x5F22)
        segments.update(route)
    for selector, handler in handlers.items():
        address = 0x400 + 0x40 * selector
        dispatch.extend((0x0C40, selector, 0x6604, 0x4EF8, address))
        segments[address] = handler
    segments[0x0300] = (*dispatch, 0x4E75)
    for at, segment in segments.items():
        for index, word in enumerate(segment):
            install.extend((0x33FC, word, 2, at + index * 2))
    install.extend((0x13FC, 1, 0xA1, 0x2001, 0x60FE))
    struct.pack_into(f">{len(install)}H", rom, 0x0200, *install)
    return rom


class BackupRamReport(unittest.TestCase):
    def probe(self, *args):
        return subprocess.run([sys.executable, str(SCRIPT), "--backup-ram", *args], capture_output=True, check=False)

    def test_missing_firmware_preserves_every_call_name(self):
        result = self.probe()
        self.assertEqual(result.stderr, b"")
        self.assertEqual(result.stdout.decode().splitlines(), [f"{name}\tnot run: no firmware" for name in NAMES])
        self.assertEqual(result.returncode, 2)

    def test_reports_build_failure_without_firmware_identity(self):
        with tempfile.TemporaryDirectory() as scratch:
            image = Path(scratch) / "private-identifier.bin"
            image.touch()
            attempts = Path(scratch) / "attempts"
            cli = Path(scratch) / "refuse-build"
            cli.write_text(f"#!{sys.executable}\nfrom pathlib import Path\nwith Path({str(attempts)!r}).open('a') as stream:\n    stream.write('build\\n')\nraise SystemExit(1)\n")
            cli.chmod(0o700)
            result = self.probe("--relift", str(cli), str(image))
            count = attempts.read_text().splitlines()
        self.assertEqual((result.returncode, result.stderr), (2, b""))
        self.assertEqual(result.stdout.decode().splitlines(), [f"{name}\tnot run: build failed" for name in NAMES])
        self.assertEqual(count, ["build"])

    def test_distinguishes_bootstrap_from_an_unreadable_report(self):
        from mode1_calls import report_call

        early = bytes(0x1004)
        term = ("frame limit", "still running")
        self.assertEqual(report_call(early, 0, (), 1, term, False, 0),
                         "not run: module never entered; run end frame limit; Sub end still running; Sub release released")
        for extra in ((), (None, None), (None, None, "reads; flag reads", "reads; no flag access")):
            self.assertEqual(report_call(early, 0, (), 1, term, False, 0, ("CDD", "CDC", *extra)),
                             "not run: module never entered; run end frame limit; Sub end still running; Sub release released; Main wait CDD; Sub wait CDC")
        self.assertEqual(report_call(early, 70, ("stop\tmissed code", "table_stop\tunresolved"), 1, None, False, 0),
                         "not run: module never entered; stop missed code; table unresolved; run end unavailable; Sub end unavailable; Sub release released")
        self.assertEqual(report_call(early, 70, (), None, None, True, 0), "not run: report missing")
        self.assertEqual(report_call(b"", 70, (), None, None, False, 0), "not run: report missing")

    def test_live_file_before_removal(self):
        from mode1_calls import BRMDEL, BRMFORMAT, backup_program, image_results, mux_module
        cases = [(NAMES[index], backup_program(index)) for index in (BRMDEL, BRMFORMAT)]
        with tempfile.TemporaryDirectory() as scratch:
            image = Path(scratch) / 'authored.bin'
            for mutation, outcome in (('positive', 'pass'), ('empty', 'not run: setup mismatch in BRMSTAT'),
                                      ('missing', 'not run: setup mismatch in BRMSERCH'),
                                      ('inert', 'fail'), ('matched', 'fail')):
                with self.subTest(mutation=mutation):
                    image.write_bytes(firmware(mutation))
                    results = image_results(cases, image, os.environ['SEGACD_TEST_RELIFT'], 160, mux_module(cases))
                    self.assertEqual(list(results), [outcome] * len(cases))

    def test_native_stand_in_reports_calls_after_a_stop(self):
        relift = os.getenv("SEGACD_TEST_RELIFT")
        if not relift:
            self.fail("SEGACD_TEST_RELIFT required for the native stand-in test")
        with tempfile.TemporaryDirectory() as scratch:
            image = Path(scratch) / "authored.bin"
            image.write_bytes(firmware())
            result = self.probe("--relift", relift, str(image))
        lines = result.stdout.decode().splitlines()
        self.assertEqual(result.stderr, b"")
        outcomes = (
            "pass", "stop: missed code", "fail", "fail", "fail", "pass", "pass",
            "not run: setup stopped at missed code in BRMWRITE", "not run: setup mismatch in BRMWRITE",
        )
        self.assertEqual(lines, [f"{name}\t{outcome}" for name, outcome in zip(NAMES, outcomes, strict=True)])
        self.assertEqual(result.returncode, 1)


if __name__ == "__main__":
    unittest.main()
