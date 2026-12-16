"""Exercise the real binary metadata parser, including namespace collisions."""
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest

spec = importlib.util.spec_from_file_location('prepare', Path(__file__).parents[1] / 'prepare.py')
prepare = importlib.util.module_from_spec(spec)
spec.loader.exec_module(prepare)


class Metadata(unittest.TestCase):
    def test_separate_namespaces(self):
        with tempfile.TemporaryDirectory() as tmp:
            wat = Path(tmp) / 'imports.wat'
            wasm = Path(tmp) / 'imports.wasm'
            wat.write_text('(module (import "env" "memory" (memory 1 2 shared)) '
                           '(import "left" "value" (func (result i32))) '
                           '(import "right" "value" (func (result i32))) '
                           '(func (export "run") (result i32) call 0))')
            subprocess.run(['wat2wasm', '--enable-threads', str(wat), '-o', str(wasm)], check=True)
            wrappers, imports, exports = prepare.metadata(wasm)
            self.assertEqual(imports, [['value', [], ['i32'], 'left'], ['value', [], ['i32'], 'right']])
            self.assertIn('rlw_left__value', wrappers[0])
            self.assertIn('rlw_right__value', wrappers[1])
            self.assertEqual(exports, {'run': [2, [], ['i32']]})


if __name__ == '__main__':
    unittest.main()
