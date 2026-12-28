import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).with_name("mode1_probe.py")
NAMES = ("BRMINIT", "BRMSTAT", "BRMSERCH", "BRMREAD", "BRMWRITE", "BRMDEL", "BRMFORMAT", "BRMDIR", "BRMVERIFY")


def firmware():
    rom = bytearray(0x20000)
    struct.pack_into(">4H", rom, 0, 0x00FF, 0xFF00, 0, 0x0200)
    install = [0x13FC, 2, 0xA1, 0x2001, 0x33FC, 0, 0xA1, 0x2002]
    handlers = {
        0: (0x7002, 0x7201, 0x003C, 1, 0x4E75),
        1: (0x4A78, 0x7C00, 0x6706, 0x4EF9, 7, 0xFFF0, 0x707D, 0x7200, 0x4E75),
        2: (0x003C, 1, 0x4E75),
        3: (0x7001, 0x7200, 0x4E75),
        4: (0x31FC, 1, 0x7C00, 0x023C, 0xFE, 0x4E75),
        5: (0x4A78, 0x7C00, 0x670C, 0x31FC, 0, 0x7C00, 0x023C, 0xFE, 0x4E75, 0x003C, 1, 0x4E75),
        6: (0x31FC, 0, 0x7C00, 0x023C, 0xFE, 0x4E75),
        7: (0x023C, 0xFE, 0x4E75),
        8: (0x003C, 1, 0x4E75),
    }
    dispatch = []
    segments = {
        0: (0, 0x5E00, 0, 0x0200),
        0x0200: (0x41F8, 0x6000, 0x2248, 0xD3E8, 0x0018, 0xD2D1, 0x4E91, 0x60FE),
        0x5F16: (0x4EF9, 0, 0x0300),
    }
    for selector, handler in handlers.items():
        address = 0x400 + 0x20 * selector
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
        self.assertEqual(result.stdout.decode().splitlines(), [f"{name}\tnot run" for name in NAMES])
        self.assertEqual(result.returncode, 2)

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
        self.assertEqual([line.split("\t")[0] for line in lines], list(NAMES))
        self.assertEqual(lines[0], "BRMINIT\tpass")
        self.assertEqual(lines[1], "BRMSTAT\tstop: missed code")
        self.assertEqual(lines[2:], [f"{name}\t{outcome}" for name, outcome in zip(
            NAMES[2:], ("fail", "fail", "fail", "pass", "pass", "fail", "fail"), strict=True
        )])
        self.assertEqual(result.returncode, 1)


if __name__ == "__main__":
    unittest.main()
