"""Round-trip plain Wii files; no disc or console is needed."""
import tempfile
import unittest
from pathlib import Path

from wii_save import transfer


class WiiSave(unittest.TestCase):
    def test_round_trip(self):
        with tempfile.TemporaryDirectory(dir='.') as work:
            nand = Path(work) / 'wii'
            source = Path(work) / 'original'
            (source / 'sub').mkdir(parents=True)
            (source / 'sub' / 'progress').write_bytes(b'hello')
            transfer('import', 'ABCE', source, nand)
            title = nand / 'title' / '00010000' / '41424345' / 'data'
            self.assertEqual((title / 'sub' / 'progress').read_bytes(), b'hello')
            (title / '.rl-sub').write_bytes(bytes(4))
            out = Path(work) / 'copy'
            transfer('export', 'ABCE', out, nand)
            self.assertEqual((out / 'sub' / 'progress').read_bytes(), b'hello')
            self.assertFalse((out / '.rl-sub').exists())
            with self.assertRaises(FileExistsError):
                transfer('import', 'ABCE', source, nand)
            with self.assertRaises(ValueError):
                transfer('import', 'ABCP', source / 'sub' / 'progress', nand)
            (source / 'link').symlink_to('sub')
            with self.assertRaises(ValueError):
                transfer('import', 'ABCP', source, nand)
            self.assertFalse((nand / 'title/00010000/41424350/data').exists())


if __name__ == '__main__':
    unittest.main()
