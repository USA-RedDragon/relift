import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).with_name("mode1_probe.py")


def authored_led_firmware(skip_hardware):
    image = bytearray(0x20000)
    struct.pack_into(">4H", image, 0, 0x00FF, 0xFF00, 0, 0x0200)
    boot = [0x13FC, 2, 0xA1, 0x2001, 0x33FC, 0, 0xA1, 0x2002]
    sub = {
        0: (0, 0x5E00, 0, 0x0200),
        0x0200: (0x41F8, 0x6000, 0x2248, 0xD3E8, 0x0018, 0xD2D1, 0x4E91, 0x60FE),
        0x0300: (0x0C40, 0x95, 0x6604, 0x4EF8, 0x0340, 0x0C40, 0x81, 0x6604, 0x4EF8, 0x0370, 0x4E75),
        0x0340: (0x31C1, 0x7D02, 0x0C41, 1, 0x6606, 0x11FC if not skip_hardware else 0x31FC,
                 2, 0x8000 if not skip_hardware else 0x7DF0, 0x0C41, 2, 0x6606,
                 0x11FC if not skip_hardware else 0x31FC, 3, 0x8000 if not skip_hardware else 0x7DF0, 0x4E75),
        0x0370: (0x41F8, 0x7D00, 0x4E75),
        0x5F22: (0x4EF9, 0, 0x0300),
    }
    for address, segment in sub.items():
        for index, word in enumerate(segment):
            boot.extend((0x33FC, word, 2, address + index * 2))
    boot.extend((0x13FC, 1, 0xA1, 0x2001, 0x60FE))
    struct.pack_into(f">{len(boot)}H", image, 0x0200, *boot)
    return image


class DiscIndependentReport(unittest.TestCase):
    def test_selected_call_with_no_firmware(self):
        out = subprocess.run([sys.executable, str(SCRIPT), "--cd-bios", "--case", "LEDSET"],
                             capture_output=True, check=False)
        self.assertEqual((out.returncode, out.stdout, out.stderr), (2, b"LEDSET\tnot run: no firmware\n", b""))

    def test_led_reads_hardware_not_only_software_mode(self):
        relift = os.environ["SEGACD_TEST_RELIFT"]
        with tempfile.TemporaryDirectory() as scratch:
            image = Path(scratch) / "authored-led.bin"
            for skip_hardware, outcome, exit_code in ((False, "pass", 0), (True, "fail", 1)):
                with self.subTest(skip_hardware=skip_hardware):
                    image.write_bytes(authored_led_firmware(skip_hardware))
                    out = subprocess.run(
                        [sys.executable, str(SCRIPT), "--cd-bios", "--case", "LEDSET", "--relift", relift, str(image)],
                        capture_output=True, check=False,
                    )
                    self.assertEqual(out.stderr, b"")
                    self.assertEqual(out.stdout, f"LEDSET\t{outcome}\n".encode())
                    self.assertEqual(out.returncode, exit_code)


if __name__ == "__main__":
    unittest.main()
