import binascii
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from test_mode1_cd_calls import authored_firmware, drive_command, inert_calls


NAMES = ('SCDINIT', 'SCDSTART', 'SCDSTOP', 'SCDSTAT', 'SCDREAD', 'SCDPQ', 'SCDPQL', 'SCDSTAT-Q', 'SCDSTAT-RW')


def fixture(broken, advance=0):
    def fault(index, body):
        if not broken and not (advance == 3 and index in (2, 3)):
            return ()
        tag = 0x6200 | (0, 1, 2, 4, 5, 6, 8, 9, 10)[index]
        return (0x0C78, tag, 0x8022, 0x6600 | len(body) * 2, *body)

    def cue(track):
        return tuple(word for i, data in enumerate((0x0B00, track, 0, 0, (4 - track) & 15))
                     for word in (0x31FC, data, 0x8042 + i * 2))

    def reply(data):
        move = (0xD0FC, len(data) * 2) if advance == 1 else ()
        if advance == 3:
            move = tuple(word for mask in (5, 6) for word in (0x0C78, 0x6200 | mask, 0x8022, 0x6602, 0x5488))
            if data[0] == 0x0103:
                move += (0xD0FC, 12)
        return (0x2248,) + tuple(word for value in data for word in (0x32FC, value)) + (*move, 0x023C, 0xFE, 0x4E75)

    empty = (0x003C, 1, 0x4E75)
    ring = (0x3438, 0x8068, 0x43F8, 0x8100)
    q2 = reply((0x0102, 0x0100, 0, 0, 0x0415, 0))
    q3 = reply((0x0103, 0x0100, 0, 0, 0x0532, 0))

    def fetch(index, flag, data, wrong):
        return (0x3038, 0x8024, 0x0240, flag, 0x6606, *empty, *ring,
                *fault(index, wrong), *data)

    def play(track):
        body = (*cue(track), 0x31D0, 0x8028, 0x4E75)
        return (0x0C50, track, 0x6600 | len(body) * 2, *body)

    both = (0x203C, 0x0101, 0, 0x7200, 0x4E75)
    stop = (0x31FC, 1, 0x8024, 0x4E75) if advance == 3 else (0x4E75,)
    overflow = (0x7000, 0x7201 if advance == 3 else 0x7200, 0x4E75)
    status = (0x4A78, 0x8024, 0x6606, 0x7000, 0x7200, 0x4E75,
              *fault(3, overflow), *fault(7, both), *fault(8, both), 0x7000, 0x7200,
              0x0C78, 4, 0x8028, 0x6608, 0x203C, 0x0100, 0, 0x4E75,
              0x0C78, 5, 0x8028, 0x6608, 0x203C, 0x0001, 0, 0x4E75,
              0x3038, 0x8068, 0xB078, 0x802A, 0x6702, 0x7201, 0x4E75)
    segments = {28 * 4: (0, 0x0A00), 0x0A00: (0x4E73,)}
    if advance in (4, 5):
        segments.update(inert_calls((0x8E, 0x8F, 0x90, 0x91, 0x92, 0x93, 0x94, 0x91, 0x91), matched=advance == 5))
    return authored_firmware({
        (0x10, 0x0400): (0x31FC, 0x10, 0x8032, 0x46FC, 0x2000, 0x31FC, 4, 0x8036, 0x4E75),
        (0x11, 0x0500): (*play(2), *play(3), *play(4), *play(5), 0x4E75),
        (0x80, 0x0600): (*drive_command(2), 0x023C, 0xFE, 0x4E75),
        (0x8E, 0x0700): (*fault(0, (0x0C78, 0x1357, 0x8020, 0x6602, 0x4E75)), 0x4250, 0x4278, 0x8024, 0x4E75),
        (0x8F, 0x0800): (*fault(1, (0x4A41, 0x6602, 0x4E75)), 0x31C1, 0x8024, 0x31F8, 0x8068, 0x802A, 0x4E75),
        (0x90, 0x0900): (*fault(2, stop), 0x4278, 0x8024, 0x4E75),
        (0x91, 0x0B00): status,
        (0x92, 0x0C00): fetch(4, 1, reply((0,) * 9 + (1, 0x0F36, 0x3B03)),
                              reply((0,) * 9 + (1, 0x0F36, 0x3B02))),
        (0x93, 0x0D00): fetch(5, 2, q2, reply((0x0102, 0x0100, 0, 0, 0x0415, 1))),
        (0x94, 0x0E00): fetch(6, 2, (0x0831, 6, 0x200F, 0x6600 | (2 * len(q2)), *q2, *q3), q2),
    }, segments=segments)


class SubcodeProbe(unittest.TestCase):
    def test_planes_and_packets(self):
        from mode1_subcode import stage_subcode
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            stage_subcode(root)
            data = (root / 'tracks.sub').read_bytes()
            self.assertEqual(len(data), 527 * 96)
            for lba, packet in ((165, '01020100000000000415'), (257, '01030100000000000532'),
                                (347, '01040100000000000647'), (437, '01050100000000000762')):
                planes = data[lba * 96:(lba + 1) * 96]
                self.assertEqual(planes[:12], bytes(12))
                self.assertEqual(planes[12:22], bytes.fromhex(packet))
                self.assertEqual(int.from_bytes(planes[22:24], 'big'), binascii.crc_hqx(planes[12:22], 0) ^ 0xFFFF ^ int(lba == 347))
                channels = [int.from_bytes(planes[n:n + 12], 'big') for n in range(24, 96, 12)]
                symbols = bytes(sum(((channel >> bit) & 1) << i for i, channel in enumerate(reversed(channels)))
                                for bit in range(95, -1, -1))
                prefix = bytes((21, 42, 48)) if lba == 437 else bytes(3)
                self.assertEqual(symbols, (prefix + bytes(16) + bytes.fromhex('010f363b03')) * 4)

    def test_one_fault_per_selected_call(self):
        self.check_runs(((False, 0), (True, 0)))

    def test_inert_calls(self):
        self.check_runs(((False, 4), (False, 5)))

    def test_reader_pointers(self):
        self.check_runs(((False, 1), (False, 3)))

    def check_runs(self, variants):
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / 'authored.bin'
            for broken, advance in variants:
                with self.subTest(broken=broken, advance=advance):
                    image.write_bytes(fixture(broken, advance))
                    script = Path(__file__).with_name('mode1_subcode.py')
                    result = subprocess.run([sys.executable, '-B', str(script), '--relift',
                                             os.environ['SEGACD_TEST_RELIFT'], str(image)], capture_output=True)
                    expected = []
                    for name in NAMES:
                        verdict = 'fail' if broken else 'pass'
                        if advance in (4, 5):
                            verdict = 'fail'
                        elif not broken and name in ('SCDREAD', 'SCDPQ', 'SCDPQL'):
                            verdict = {0: 'pass; A0 unchanged', 1: 'pass; A0 advanced', 3: 'fail'}[advance]
                        if advance == 3 and name in ('SCDSTOP', 'SCDSTAT'):
                            verdict = 'fail'
                        if advance == 3 and name == 'SCDPQL':
                            verdict = 'fail; A0 unchanged then advanced'
                        expected.append(f'{name}\t{verdict}')
                    self.assertEqual(result.stdout.decode().splitlines(), expected)
                    self.assertEqual(result.returncode, int(broken or advance in (3, 4, 5)))
                    self.assertEqual(result.stderr, b'')


if __name__ == '__main__':
    unittest.main()
