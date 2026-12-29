import os
import struct
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from test_mode1_cd_calls import authored_firmware, drive_command, inert_calls


NAMES = ('CDCSTART', 'CDCSTOP', 'CDCSTAT', 'CDCREAD', 'CDCTRN', 'CDCACK')


def decoder(broken):
    def fault(index, body):
        if broken != 'fault':
            return ()
        mask = (0, 1, 2, 4, 5, 6)[index]
        return (0x0C78, 0x6200 | mask, 0x8022, 0x6600 | len(body) * 2, *body)

    ok = (0x023C, 0xFE, 0x4E75)
    empty = (0x003C, 1, 0x4E75)
    ready = (0x4A78, 0x8024, 0x6606, *empty)
    header = (0x203C, 2, 1, 0x3238, 0x8024, 0xE149, 0x8041)
    segments = {}
    if broken in ('inert', 'matched'):
        segments = inert_calls((0x87, 0x89, 0x8A, 0x8B, 0x8C, 0x8D), matched=broken == 'matched')
    busy_once = (0x4A78, 0x8026, 0x670A, 0x4278, 0x8026, *empty)
    delayed = (0x5278, 0x8024, 0x31FC, 1, 0x8026)
    transfer = (*header, 0x22C0, 0x3038, 0x8024, 0x5D40, 0x1200, 0xE149, 0x8200,
                0x303C, 1023, 0x30C1, 0x51C8, 0xFFFC, 0x20FC, 0xB00A, 0x1CCB,
                *fault(4, (0xD0FC, 284, *ok)), 0x4298, 0x4298,
                0x303C, 137, 0x30FC, 0x5AA5, 0x51C8, 0xFFFA,
                *fault(5, delayed), *ok)
    return authored_firmware({
        (0x10, 0x0400): (0x4278, 0x8024, 0x31FC, 4, 0x8036, 0x4E75),
        (0x80, 0x0500): (*drive_command(2), *ok),
        (0x17, 0x0600): (0x0C90, 0, 16, 0x6702, 0x4E75, 0x31FC, 0x16, 0x8024, 0x4E75),
        (0x87, 0x0700): (*fault(0, (0x4E75,)), 0x31FC, 0x17, 0x8024, 0x4E75),
        (0x89, 0x0800): (*fault(1, (0x4E75,)), 0x4278, 0x8024, 0x4E75),
        (0x8A, 0x0900): (*fault(2, ok), *ready, *ok),
        (0x8B, 0x0A00): (*fault(3, ok), *busy_once, *ready, *header, *ok),
        (0x8C, 0x0B00): transfer,
        (0x8D, 0x0C00): (*fault(5, (0x4E75,)), 0x5278, 0x8024, 0x4E75),
    }, segments=segments)


class DecoderProbe(unittest.TestCase):
    def test_transfer_source(self):
        from mode1_cdc import stage_decoder
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            stage_decoder(root)
            record = (root / 'data.bin').read_bytes()[16 * 2352:17 * 2352]
            self.assertEqual(record[:16], b'\x00' + b'\xff' * 10 + bytes.fromhex('0000021601'))
            self.assertEqual(record[16:2064], bytes([16]) * 2048)
            self.assertEqual(record[2064:2076], bytes.fromhex('b00a1ccb') + bytes(8))
            self.assertEqual(record[2076:], struct.pack('>138H', *([0x5AA5] * 138)))

    def test_inert_calls(self):
        self.run_cases(('inert', 'matched'))

    def test_one_fault_per_call(self):
        self.run_cases((None, 'fault'))

    def run_cases(self, variants):
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / 'authored.bin'
            for broken in variants:
                with self.subTest(broken=broken):
                    image.write_bytes(decoder(broken))
                    script = Path(__file__).with_name('mode1_cdc.py')
                    result = subprocess.run([sys.executable, '-B', str(script), '--relift',
                                             os.environ['SEGACD_TEST_RELIFT'], str(image)], capture_output=True)
                    expected = 'fail' if broken else 'pass'
                    labels = [f'{name}\t{expected}' for name in NAMES]
                    if broken:
                        labels[0] = 'CDCSTART\tnot run: timeout waiting for data'
                    self.assertEqual(result.stdout.decode().splitlines(), labels, result.stderr.decode()[-250:])
                    self.assertEqual(result.returncode, int(bool(broken)))
                    self.assertEqual(result.stderr, b'')


if __name__ == '__main__':
    unittest.main()
