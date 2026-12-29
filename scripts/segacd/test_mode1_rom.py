import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from test_mode1_cd_calls import authored_firmware, drive_command
from test_mode1_seek import initial_seek, seek_packet


def read_fixture(mutation):
    def request(selector, count):
        last = 0x19 if selector == 0x17 else 0x16 + count - 1
        param = (0x0C90, 0, 16, 0x6702, 0x4E75)
        if selector != 0x17:
            param += (0x0CA8, 0, count if selector == 0x20 else 18, 4, 0x6702, 0x4E75)
        start = 0x17 if mutation == selector == 0x17 else 0x16
        last += int(mutation == selector and selector != 0x17)
        return (*param, 0x31FC, start, 0x7D40, 0x31FC, last, 0x7D42, 0x4E75)

    status = (0x3038, 0x7D40, 0xB078, 0x7D42, 0x6206, 0x023C, 0xFE, 0x4E75, 0x003C, 1, 0x4E75)
    header = (0x203C, 2, 1, 0x3238, 0x7D40, 0xE149, 0x8041)
    transfer = (*header, 0x22C0, 0x3038, 0x7D40, 0x5D40, 0x1200, 0xE149, 0x8200,
                0x303C, 0x03FF, 0x30C1, 0x51C8, 0xFFFC, 0xD0FC, 0x0120, 0x023C, 0xFE, 0x4E75)
    return authored_firmware({
        (0x10, 0x0400): (0x31FC, 0x10, 0x8032, 0x46FC, 0x2000, 0x31FC, 4, 0x8036, 0x4E75),
        (0x16, 0x1000): (*initial_seek(), 0x4E75),
        (0x17, 0x0500): request(0x17, 4),
        (0x20, 0x0600): request(0x20, 2),
        (0x21, 0x0700): request(0x21, 3),
        (0x18, 0x0800): (0x0C90, 0, 16, 0x6702, 0x4E75, *seek_packet(2, 31 if mutation == 0x18 else 16), 0x4E75),
        (0x80, 0x0900): (*drive_command(2), 0x023C, 0xFE, 0x4E75),
        (0x8A, 0x0B00): status,
        (0x8B, 0x0C00): (*header, 0x023C, 0xFE, 0x4E75),
        (0x8C, 0x0D00): transfer,
        (0x8D, 0x0E00): (0x5278, 0x7D40, 0x4E75),
        (0x89, 0x0F00): (0x4278, 0x7D42, 0x4E75),
    }, segments={28 * 4: (0, 0x0A00), 0x0A00: (0x4E73,)})


class RomProbe(unittest.TestCase):
    def test_data_boundaries_and_seek(self):
        names = {0x17: "ROMREAD", 0x20: "ROMREADN", 0x21: "ROMREADE", 0x18: "ROMSEEK"}
        with tempfile.TemporaryDirectory() as work:
            image = Path(work) / "authored.bin"
            script = Path(__file__).with_name("mode1_rom.py")
            for mutation in (None, *names):
                with self.subTest(mutation=mutation):
                    image.write_bytes(read_fixture(mutation))
                    result = subprocess.run([sys.executable, "-B", str(script), "--relift",
                                             os.environ["SEGACD_TEST_RELIFT"], str(image)],
                                            capture_output=True, check=False)
                    expected = [f"{name}\t{'fail' if mutation == call else 'pass'}" for call, name in names.items()]
                    self.assertEqual(result.stdout.decode().splitlines(), expected)
                    self.assertEqual(result.returncode, int(mutation is not None))
                    self.assertEqual(result.stderr, b"")


if __name__ == "__main__":
    unittest.main()
