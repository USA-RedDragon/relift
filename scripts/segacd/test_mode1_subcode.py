import binascii
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from test_mode1_cd_calls import authored_firmware, drive_command


NAMES = ('SCDINIT', 'SCDSTART', 'SCDSTOP', 'SCDSTAT', 'SCDREAD', 'SCDPQ', 'SCDPQL')


def fixture(broken):
    def fault(index, body):
        if not broken:
            return ()
        tag = 0x6200 | (0, 1, 2, 4, 5, 6, 8)[index]
        return (0x0C78, tag, 0x8022, 0x6600 | len(body) * 2, *body)

    def cue(track):
        return tuple(word for i, data in enumerate((0x0B00, track, 0, 0, 4 - track))
                     for word in (0x31FC, data, 0x8042 + i * 2))

    def reply(data):
        return (0x2248,) + tuple(word for value in data for word in (0x32FC, value)) + (0x023C, 0xFE, 0x4E75)

    empty = (0x003C, 1, 0x4E75)
    ring = (0x3438, 0x8068, 0x43F8, 0x8100)
    q2 = reply((0x0102, 0x0100, 0, 0, 0x0415, 0))
    q3 = reply((0x0103, 0x0100, 0, 0, 0x0532, 0))

    def fetch(index, flag, data, wrong):
        return (0x3038, 0x8024, 0x0240, flag, 0x6606, *empty, *ring,
                *fault(index, wrong), *data)

    return authored_firmware({
        (0x10, 0x0400): (0x31FC, 0x10, 0x8032, 0x46FC, 0x2000, 0x31FC, 4, 0x8036, 0x4E75),
        (0x11, 0x0500): (0x0C50, 2, 0x6620, *cue(2), 0x4E75, *cue(3), 0x4E75),
        (0x80, 0x0600): (*drive_command(2), 0x023C, 0xFE, 0x4E75),
        (0x8E, 0x0700): (*fault(0, (0x4E75,)), 0x4250, 0x4278, 0x8024, 0x4E75),
        (0x8F, 0x0800): (*fault(1, (0x7200,)), 0x31C1, 0x8024, 0x4E75),
        (0x90, 0x0900): (*fault(2, (0x4E75,)), 0x4278, 0x8024, 0x4E75),
        (0x91, 0x0B00): (0x7000, 0x7200, *fault(3, (0x4E75,)), 0x4A78, 0x8024, 0x6702, 0x7201, 0x4E75),
        (0x92, 0x0C00): fetch(4, 1, reply((0,) * 9 + (1, 0x0F36, 0x3B03)),
                              reply((0,) * 9 + (1, 0x0F36, 0x3B02))),
        (0x93, 0x0D00): fetch(5, 2, q2, reply((0x0102, 0x0100, 0, 0, 0x0415, 1))),
        (0x94, 0x0E00): fetch(6, 2, (0x0831, 6, 0x200F, 0x6600 | (2 * len(q2)), *q2, *q3), q2),
    }, segments={28 * 4: (0, 0x0A00), 0x0A00: (0x4E73,)})


class SubcodeProbe(unittest.TestCase):
    def test_planes_and_packets(self):
        from mode1_subcode import stage_subcode
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            stage_subcode(root)
            data = (root / 'tracks.sub').read_bytes()
            self.assertEqual(len(data), 347 * 96)
            for lba, packet in ((165, '01020100000000000415'), (257, '01030100000000000532')):
                planes = data[lba * 96:(lba + 1) * 96]
                self.assertEqual(planes[:12], bytes(12))
                self.assertEqual(planes[12:22], bytes.fromhex(packet))
                self.assertEqual(int.from_bytes(planes[22:24], 'big'), binascii.crc_hqx(planes[12:22], 0) ^ 0xFFFF)
                channels = [int.from_bytes(planes[n:n + 12], 'big') for n in range(24, 96, 12)]
                symbols = bytes(sum(((channel >> bit) & 1) << i for i, channel in enumerate(reversed(channels)))
                                for bit in range(95, -1, -1))
                self.assertEqual(symbols, (bytes(19) + bytes.fromhex('010f363b03')) * 4)

    def test_one_fault_per_selected_call(self):
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / 'authored.bin'
            for broken in (False, True):
                with self.subTest(broken=broken):
                    image.write_bytes(fixture(broken))
                    script = Path(__file__).with_name('mode1_subcode.py')
                    result = subprocess.run([sys.executable, '-B', str(script), '--relift',
                                             os.environ['SEGACD_TEST_RELIFT'], str(image)], capture_output=True)
                    verdict = 'fail' if broken else 'pass'
                    self.assertEqual(result.stdout.decode().splitlines(), [f'{name}\t{verdict}' for name in NAMES])
                    self.assertEqual(result.returncode, int(broken))
                    self.assertEqual(result.stderr, b'')


if __name__ == '__main__':
    unittest.main()
