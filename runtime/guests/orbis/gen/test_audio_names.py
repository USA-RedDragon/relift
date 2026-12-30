import base64
import re
import hashlib
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def nid(name):
    suffix = bytes.fromhex('518D64A635DED8C1E6B039B1C3E55230')
    return int.from_bytes(hashlib.sha1(name.encode() + suffix).digest()[:8], 'little')


class AudioNames(unittest.TestCase):
    def test_audio_export_names(self):
        roster = ROOT.parents[2] / 'docs/coverage/ps5/audio.tsv'
        exports = {row.split('\t')[0] for row in roster.read_text().splitlines() if not row.startswith(('#', 'id\t'))}
        rows = re.findall(r'^`(.{11})` \| `(\w+)`', (ROOT / 'AUDIO.md').read_text(), re.M)
        self.assertEqual(len(rows), 77)
        self.assertEqual(set(dict(rows)), exports)
        table = (ROOT / 'service_import_stops.h').read_text()
        stops = re.findall(r'UINT64_C\(0x([0-9a-f]+)\), "libSceAudioOut", "(\w+)"', table)
        self.assertEqual(len(stops), 53)
        handlers = set((ROOT / 'hle_names.txt').read_text().split())
        self.assertEqual(set(stops), {(f'{nid(name):016x}', name) for _, name in rows
                                      if name != 'unknown' and name not in handlers})
        for key, name in rows:
            if name != 'unknown':
                encoded = base64.b64encode(nid(name).to_bytes(8, 'big'), b'+-').decode().rstrip('=')
                self.assertEqual(encoded, key, name)


if __name__ == '__main__':
    unittest.main()
