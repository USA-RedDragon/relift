import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from test_mode1_cd_calls import authored_firmware, drive_command


SCRIPT = Path(__file__).with_name("mode1_toc.py")


def fixture(mutation):
    idle = drive_command(0)
    close = drive_command(12) if mutation != "open" else (0x4E71,) * 15
    init = (0x0C50, 0x01FF, 0x6702, 0x4E75, *close, 0x4E75)
    query = []
    for number, high, low, kind in ((1, 2, 1, 0xFF), (2, 4, 0x1502, 0), (3, 5, 0x3203, 0)):
        if mutation == "time" and number == 3:
            low = 0x3303
        query.extend((0x0C41, number, 0x660A, 0x203C, high, low, 0x7200 | kind, 0x4E75))
    return authored_firmware({
        (0x0A, 0x0400): (0x31FC, 4, 0x8036, *drive_command(13), 0x4E75),
        (0x10, 0x0500): init,
        (0x80, 0x0600): (*idle, 0x023C, 0xFE, 0x4E75),
        (0x83, 0x0700): (*query, 0x7000, 0x4E75),
    })


class TocProbe(unittest.TestCase):
    def test_toc_requires_tray_close_and_all_track_times(self):
        with tempfile.TemporaryDirectory() as work:
            image = Path(work) / "authored.bin"
            for mutation, init, toc in ((None, "pass", "pass"), ("time", "fail", "fail"),
                                        ("open", "fail", "not run: setup mismatch in DRVINIT")):
                with self.subTest(mutation=mutation):
                    image.write_bytes(fixture(mutation))
                    result = subprocess.run([sys.executable, "-B", str(SCRIPT), "--relift",
                                             os.environ["SEGACD_TEST_RELIFT"], str(image)],
                                            capture_output=True, check=False)
                    self.assertEqual(result.stdout.decode().splitlines(), [f"DRVINIT\t{init}", f"CDBTOCREAD\t{toc}"])
                    self.assertEqual(result.returncode, int(mutation is not None))
                    self.assertEqual(result.stderr, b"")


if __name__ == "__main__":
    unittest.main()
