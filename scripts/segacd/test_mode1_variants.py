import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from test_mode1_cd_calls import authored_firmware, drive_command
from test_mode1_seek import initial_seek, seek_packet


def play_at(second, frame):
    packet = list(seek_packet(second, frame))
    packet[1] = 0x0300
    packet[-2] = (packet[-2] + 1) & 15
    return tuple(packet)


def transport(handlers):
    return authored_firmware({
        (0x10, 0x0400): (0x31FC, 0x10, 0x8032, 0x46FC, 0x2000, 0x31FC, 4, 0x8036, 0x4E75),
        (0x16, 0x0500): (*initial_seek(), 0x4E75),
        **handlers,
    }, segments={28 * 4: (0, 0x0600), 0x0600: (0x4E73,)})


def variant(mode):
    def begin(command):
        if mode == 'inert':
            return (0x4E75,)
        return (0x0C50, 2, 0x6702, 0x4E75, 0x31FC, 4, 0x7D40, *command, 0x4E75)

    restart = play_at(4, 15)
    end = seek_packet(5, 32)
    change = (0x0C78, 0x6201, 0x8022, 0x6620, *restart, 0x601E, *end)
    if mode == 'continuous':
        change = ()
    refresh = drive_command(2)
    if mode == 'stale':
        refresh = (0x0C78, 0x6D11, 0x8020, 0x671E, *refresh)
    check = (0x4A78, 0x7D40, 0x6700, 10 + 2 * len(change), 0x5378, 0x7D40,
             0x6600, 2 + 2 * len(change), *change, *refresh, 0x023C, 0xFE, 0x4E75)
    timed = restart if mode == 'continuous' else play_at(5, 47)
    return transport({
        (0x80, 0x0700): check,
        (0x12, 0x0800): begin(restart),
        (0x13, 0x0900): begin(restart),
        (0x14, 0x0A00): (0x4E75,) if mode == 'inert' else (0x0C90, 5, 0x4700, 0x6702, 0x4E75, *timed, 0x4E75),
        (0x19, 0x0B00): begin(seek_packet(4, 15)),
        (4, 0x0C00): (0x31FC, 4, 0x7D40, *drive_command(7), 0x4E75),
    })


def exercise(test, group, fixture, names, modes):
    with tempfile.TemporaryDirectory() as work:
        image = Path(work) / 'authored.bin'
        for mode in modes:
            with test.subTest(mode=mode):
                image.write_bytes(fixture(mode))
                script = Path(__file__).with_name(f'mode1_{group}.py')
                result = subprocess.run([sys.executable, '-B', str(script), '--relift',
                                         os.environ['SEGACD_TEST_RELIFT'], str(image)], capture_output=True)
                expected = 'pass' if mode == 'ok' else 'fail'
                test.assertEqual(result.stdout.decode().splitlines(), [f'{name}\t{expected}' for name in names])
                test.assertEqual(result.returncode, int(mode != 'ok'))
                test.assertEqual(result.stderr, b'')


class TrackProbe(unittest.TestCase):
    def test_track_boundaries(self):
        exercise(self, 'variants', variant, ('MSCPLAY1', 'MSCPLAYR', 'MSCPLAYT', 'MSCSEEK1'),
                 ('ok', 'inert', 'continuous', 'stale'))
