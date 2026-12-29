import os
from pathlib import Path
import tempfile
import unittest

from mode1_calls import image_results, mux_module
from mode1_probe import words
from mode1_traps import install, trap_cases
from test_mode1_cd_calls import authored_firmware


def routed(first):
    slots = {}
    for n in range(first, first + 8):
        slot = 0x5FA0 + n * 6
        slots[4 * (32 + n)] = (0, slot)
        slots[slot] = (0x4EF9, 0, 0x9000 + n * 32)
    return authored_firmware({}, segments=slots)


class TrapProbe(unittest.TestCase):
    def exercise(self, first, mutation):
        def prepare(project):
            install(project)
            path = project / 'probe-sub.bin'
            module = bytearray(path.read_bytes())
            for n in range(first, first + 8):
                at = 0x3000 + n * 32
                if mutation == 'inert':
                    module[at:at + 2] = words(0x4E73)
                if mutation == 'stale':
                    module[at:at + 4] = words(0x4A45, 0x6606)
            path.write_bytes(module)

        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / 'authored.bin'
            image.write_bytes(routed(first))
            cases = trap_cases(first)
            self.assertEqual([name for name, _ in cases], [f'EXVEC_TRAP{n:X}' for n in range(first, first + 8)])
            results = image_results(cases, image, os.environ['SEGACD_TEST_RELIFT'], 580, mux_module(cases), prepare)
            self.assertEqual(list(results), ['pass' if mutation == 'ok' else 'fail'] * 8)

    def test_low(self):
        self.exercise(0, 'ok')

    def test_high(self):
        self.exercise(8, 'ok')

    def test_low_inert(self):
        self.exercise(0, 'inert')

    def test_high_inert(self):
        self.exercise(8, 'inert')

    def test_low_stale(self):
        self.exercise(0, 'stale')

    def test_high_stale(self):
        self.exercise(8, 'stale')
