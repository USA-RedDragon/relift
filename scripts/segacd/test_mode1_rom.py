import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from test_mode1_cd_calls import authored_firmware, drive_command, inert_calls
from test_mode1_seek import initial_seek, seek_packet


def read_fixture(mutation):
    def request(selector, count):
        param = (0x0C90, 0, 16, 0x6702, 0x4E75)
        first = 17 if mutation == selector == 0x17 else 16
        if selector == 0x17:
            setup = (0x303C, 19 if mutation == 'cap' else 22)
        else:
            expected = count if selector == 0x20 else 18
            setup = (0x3028, 6)
            if mutation == 'fixed':
                setup = (0x303C, expected)
            if selector == 0x20:
                setup += (0x0640, 15)
            if mutation == selector:
                setup += (0x5240,)
        return (*param, *setup, 0x31FC, first, 0x8024, 0x31C0, 0x8026, 0x4E75)

    segments = {28 * 4: (0, 0x0A00), 0x0A00: (0x4E73,)}
    if mutation in ('inert', 'matched'):
        segments.update(inert_calls((0x17, 0x20, 0x21), matched=mutation == 'matched'))
    if mutation in ('helpers', 'compared'):
        segments.update(inert_calls((0x89, 0x8D, 0x8A), matched=mutation == 'compared'))
    advance = (0x0C78, 0x6201, 0x8022, 0x6604, 0x5278, 0x8024) if mutation in ('helpers', 'compared') else ()
    status = (0x3038, 0x8024, 0xB078, 0x8026, 0x6206, 0x023C, 0xFE, 0x4E75, 0x003C, 1, 0x4E75)
    header = (0x203C, 2, 1, 0x3238, 0x8024, 0x0C41, 20, 0x6504, 0x0641, 6,
              0x0641, 6, 0xE149, 0x8041)
    transfer = (*header, 0x22C0, 0x3038, 0x8024, 0x1200, 0xE149, 0x8200,
                0x303C, 0x03FF, 0x30C1, 0x51C8, 0xFFFC, 0xD0FC, 0x0120, *advance, 0x023C, 0xFE, 0x4E75)
    return authored_firmware({
        (0x10, 0x0400): (0x31FC, 1, 0x8024, 0x4278, 0x8026, 0x31FC, 0x10, 0x8032, 0x46FC, 0x2000, 0x31FC, 4, 0x8036, 0x4E75),
        (0x16, 0x1000): (*initial_seek(), 0x4E75),
        (0x17, 0x0500): request(0x17, 4),
        (0x20, 0x0600): request(0x20, 2),
        (0x21, 0x0700): request(0x21, 3),
        (0x18, 0x0800): (0x0C90, 0, 16, 0x6702, 0x4E75, *seek_packet(2, 31 if mutation == 0x18 else 16), 0x4E75),
        (0x80, 0x0900): (*drive_command(2), 0x023C, 0xFE, 0x4E75),
        (0x8A, 0x0B00): status,
        (0x8B, 0x0C00): (*header, 0x023C, 0xFE, 0x4E75),
        (0x8C, 0x0D00): transfer,
        (0x8D, 0x0E00): (0x5278, 0x8024, 0x4E75),
        (0x89, 0x0F00): (0x4278, 0x8026, 0x4E75),
    }, segments=segments)


class RomProbe(unittest.TestCase):
    def test_omitted_reads(self):
        self.check_variants(('inert', 'matched'))

    def test_omitted_helpers(self):
        self.check_variants(('helpers', 'compared'))

    def test_fixed_bounds(self):
        self.check_variants(('cap', 'fixed'))

    def test_data_boundaries_and_seek(self):
        self.check_variants((None, 0x17, 0x20, 0x21, 0x18))

    def check_variants(self, variants):
        names = {0x17: "ROMREAD", 0x20: "ROMREADN", 0x21: "ROMREADE", 0x18: "ROMSEEK"}
        with tempfile.TemporaryDirectory() as work:
            image = Path(work) / "authored.bin"
            script = Path(__file__).with_name("mode1_rom.py")
            for mutation in variants:
                with self.subTest(mutation=mutation):
                    image.write_bytes(read_fixture(mutation))
                    result = subprocess.run([sys.executable, "-B", str(script), "--relift",
                                             os.environ["SEGACD_TEST_RELIFT"], str(image)],
                                            capture_output=True, check=False)
                    expected = [f"{name}\t{'fail' if mutation == call else 'pass'}" for call, name in names.items()]
                    timeout = 'not run: timeout waiting for data'
                    if mutation in ('inert', 'matched'):
                        expected[:3] = [f'{name}\t{timeout}' for name in list(names.values())[:3]]
                    if mutation in ('helpers', 'compared'):
                        status = 'fail' if mutation == 'compared' else timeout
                        expected[:3] = ['ROMREAD\tfail', 'ROMREADN\tfail', f'ROMREADE\t{status}']
                    if mutation == 'cap':
                        expected[0] = f'ROMREAD\t{timeout}'
                    if mutation == 'fixed':
                        expected[1:3] = ['ROMREADN\tfail', f'ROMREADE\t{timeout}']
                    self.assertEqual(result.stdout.decode().splitlines(), expected)
                    self.assertEqual(result.returncode, 2 if mutation in ('inert', 'matched', 'cap') else int(mutation is not None))
                    self.assertEqual(result.stderr, b"")


if __name__ == "__main__":
    unittest.main()
