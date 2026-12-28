import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from test_mode1_cd_calls import authored_firmware, drive_command


def seek_packet(second, frame):
    digits = (4, 0, 0, 0, 0, second, frame // 10, frame % 10, 0)
    packet = (*digits, (15 - sum(digits)) & 15)
    return tuple(word for i in range(0, 10, 2) for word in (0x31FC, packet[i] << 8 | packet[i + 1], 0x8042 + i))


def fixture(mutation):
    track = seek_packet(5, 32) if mutation == "track" else seek_packet(4, 15)
    time = seek_packet(4, 15) if mutation == "time" else seek_packet(5, 47)
    return authored_firmware({
        (0x10, 0x0400): (0x31FC, 0x10, 0x8032, 0x46FC, 0x2000, 0x31FC, 4, 0x8036, 0x4E75),
        (0x15, 0x0500): (0x0C50, 2, 0x6702, 0x4E75, *track, 0x4E75),
        (0x16, 0x0600): (0x0C90, 5, 0x4700, 0x6702, 0x4E75, *time, 0x4E75),
        (0x80, 0x0700): (*drive_command(2), 0x023C, 0xFE, 0x4E75),
    }, segments={28 * 4: (0, 0x0A00), 0x0A00: (0x4E73,)})


class SeekProbe(unittest.TestCase):
    def test_distinct_targets_and_held_clock(self):
        with tempfile.TemporaryDirectory() as work:
            image = Path(work) / "authored.bin"
            script = Path(__file__).with_name("mode1_seek.py")
            for mutation, track, time in ((None, "pass", "pass"), ("track", "fail", "pass"),
                                          ("time", "pass", "fail")):
                with self.subTest(mutation=mutation):
                    image.write_bytes(fixture(mutation))
                    result = subprocess.run([sys.executable, "-B", str(script), "--relift",
                                             os.environ["SEGACD_TEST_RELIFT"], str(image)],
                                            capture_output=True, check=False)
                    self.assertEqual(result.stdout.decode().splitlines(), [f"MSCSEEK\t{track}", f"MSCSEEKT\t{time}"])
                    self.assertEqual(result.returncode, int(mutation is not None))
                    self.assertEqual(result.stderr, b"")


if __name__ == "__main__":
    unittest.main()
