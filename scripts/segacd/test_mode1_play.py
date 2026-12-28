import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from test_mode1_cd_calls import authored_firmware, drive_command


SCRIPT = Path(__file__).with_name("mode1_play.py")


def fixture(mutation):
    def command(number):
        return (0x4E71,) * 15 if number == mutation else drive_command(number)

    track = 3 if mutation == "track" else 2
    cue = tuple(word for i, value in enumerate((0x0B00, track, 0, 0, 4 - track))
                for word in (0x31FC, value, 0x8042 + 2 * i))
    return authored_firmware({
        (0x10, 0x0400): (0x31FC, 4, 0x8036, 0x4E75),
        (0x11, 0x0500): (0x0C50, 2, 0x6702, 0x4E75, *cue, 0x4E75),
        (0x80, 0x0600): (*drive_command(2), 0x023C, 0xFE, 0x4E75),
        (2, 0x0700): (*command(1), 0x4E75),
        (3, 0x0800): (*command(6), 0x4E75),
        (4, 0x0900): (*command(7), 0x4E75),
    })


class PlaybackProbe(unittest.TestCase):
    def test_transitions_require_actual_track_and_movement(self):
        names = ("MSCPLAY", "MSCSTOP", "MSCPAUSEON", "MSCPAUSEOFF")
        setup = "not run: setup mismatch in MSCPLAY"
        controls = ((None, ("pass",) * 4), ("track", ("fail", setup, setup, setup)),
                    (1, ("pass", "fail", "pass", "pass")),
                    (6, ("pass", "pass", "fail", "not run: setup mismatch in MSCPAUSEON")),
                    (7, ("pass", "pass", "pass", "fail")))
        with tempfile.TemporaryDirectory() as work:
            image = Path(work) / "authored.bin"
            for mutation, outcomes in controls:
                with self.subTest(mutation=mutation):
                    image.write_bytes(fixture(mutation))
                    result = subprocess.run([sys.executable, "-B", str(SCRIPT), "--relift",
                                             os.environ["SEGACD_TEST_RELIFT"], str(image)],
                                            capture_output=True, check=False)
                    expected = [f"{name}\t{result}" for name, result in zip(names, outcomes, strict=True)]
                    self.assertEqual(result.stdout.decode().splitlines(), expected)
                    self.assertEqual(result.returncode, int(mutation is not None))
                    self.assertEqual(result.stderr, b"")


if __name__ == "__main__":
    unittest.main()
