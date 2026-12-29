import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from mode1_calls import mux_module, run_selected
from mode1_play import MSCPAUSEON, play_case, stage_playback
from mode1_probe import build_probe, isolated_options, stage_inputs
from test_mode1_seek import initial_seek
from test_mode1_cd_calls import authored_firmware, drive_command


SCRIPT = Path(__file__).with_name("mode1_play.py")


def fixture(mutation):
    def command(number):
        return (0x4E71,) * 15 if number == mutation else drive_command(number)

    track = 3 if mutation == "track" else 2
    cue = tuple(word for i, value in enumerate((0x0B00, track, 0, 0, 4 - track))
                for word in (0x31FC, value, 0x8042 + 2 * i))
    enable = 0 if mutation == "irq" else 0x10
    refresh = drive_command(2)
    if mutation == "stale":
        refresh = (0x0C78, 0x6202, 0x8022, 0x650C, 0x5278, 0x7D40, 0x0C78, 5, 0x7D40, 0x671E, *refresh)
    return authored_firmware({
        (0x10, 0x0400): (0x31FC, enable, 0x8032, 0x46FC, 0x2000, 0x31FC, 4, 0x8036, 0x4E75),
        (0x16, 0x0B00): (*initial_seek(), 0x4E75),
        (0x11, 0x0500): (0x0C50, 2, 0x6702, 0x4E75, *cue, 0x4E75),
        (0x80, 0x0600): (*refresh, 0x023C, 0xFE, 0x4E75),
        (2, 0x0700): (*command(1), 0x4E75),
        (3, 0x0800): (*command(6), 0x4E75),
        (4, 0x0900): (*command(7), 0x4E75),
    }, segments={28 * 4: (0, 0x0A00), 0x0A00: (0x4E73,)})


class PlaybackProbe(unittest.TestCase):
    def test_observation_does_not_change_ram(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            image = root / "authored.bin"
            image.write_bytes(fixture(None))
            module = mux_module([("MSCPAUSEON", play_case(MSCPAUSEON))])
            project = stage_inputs(root, image, module, multiplex=True)
            stage_playback(project)
            opts, _ = isolated_options(root, project, 160)
            exe = build_probe(os.environ["SEGACD_TEST_RELIFT"], root, opts)
            self.assertIsNotNone(exe)
            for trace in (False, True):
                case = root / str(trace)
                self.assertEqual(run_selected(exe, case, 0, 160, trace=trace), "pass")
                reports = list((case / "reports").glob("segacd-cdd-samples-*"))
                self.assertEqual(len(reports), int(trace))
                if trace:
                    self.assertEqual(reports[0].read_bytes(), bytes((1, 1, 1, 1, 0, 1, 1, 1, 0, 1)) + bytes(5))
            self.assertTrue((root / "True/ram.bin").read_bytes() == (root / "False/ram.bin").read_bytes())

    def test_transitions_require_actual_track_and_movement(self):
        names = ("MSCPLAY", "MSCSTOP", "MSCPAUSEON", "MSCPAUSEOFF")
        setup = "not run: setup mismatch in MSCPLAY"
        controls = ((None, ("pass",) * 4), ("track", ("fail", setup, setup, setup)),
                    (1, ("pass", "fail", "pass", "pass")),
                    (6, ("pass", "pass", "fail", "not run: setup mismatch in MSCPAUSEON")),
                    (7, ("pass", "pass", "pass", "fail")),
                    ("irq", ("not run: missing CDD interrupt",) * 4),
                    ("stale", ("pass", "pass", "not run: stale CDD packet", "not run: stale CDD packet")))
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
                    self.assertEqual(result.returncode, 2 if mutation in ("irq", "stale") else int(mutation is not None))
                    self.assertEqual(result.stderr, b"")


if __name__ == "__main__":
    unittest.main()
