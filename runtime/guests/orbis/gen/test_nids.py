import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


class Nids(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        script = self.root / 'gen' / 'nids.py'
        script.parent.mkdir()
        shutil.copyfile(Path(__file__).with_name('nids.py'), script)
        self.script = script
        (self.root / 'hle_names.txt').write_text('Any\nTestPS4\nTestPS5\nTestBoth\n')
        self.metadata = self.root / 'hle_libraries.tsv'

    def generate(self, metadata):
        self.metadata.write_text(metadata)
        return subprocess.run([sys.executable, str(self.script)], capture_output=True, text=True)

    def test_generator_carries_library_and_profile_to_each_row(self):
        result = self.generate('TestPS4\t*\tps4\nTestPS5\tlibSceA\tps5\nTestBoth\tlibSceB.native\tboth\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        table = (self.root / 'hle_table.c').read_text()
        self.assertIn('rl_orbis_hle_count = sizeof rl_orbis_hle_table / sizeof rl_orbis_hle_table[0];', table)
        self.assertIn('h_Any, NULL, RL_ORBIS_HLE_BOTH', table)
        self.assertIn('h_TestPS4, NULL, RL_ORBIS_HLE_PS4', table)
        self.assertIn('h_TestPS5, "libSceA", RL_ORBIS_HLE_PS5', table)
        self.assertIn('h_TestBoth, "libSceB.native", RL_ORBIS_HLE_BOTH', table)

    def test_unknown_duplicate_and_invalid_records_are_rejected(self):
        for metadata in ('Other\t*\tps4\n', 'Any\t*\tps6\n', 'Any\tlib\tps5\nAny\tlib2\tps4\n', 'Any\tbad name\tps4\n', 'Any\t*\n'):
            with self.subTest(metadata=metadata):
                result = self.generate(metadata)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn('hle_libraries.tsv', result.stderr)


if __name__ == '__main__':
    unittest.main()
