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


class ImportEncoding(unittest.TestCase):
    def test_dotted_import_pairs(self):
        with tempfile.TemporaryDirectory() as tmp:
            wat = Path(tmp) / 'imports.wat'
            wasm = Path(tmp) / 'imports.wasm'
            wat.write_text('(module (import "env" "memory" (memory 1 2)) '
                           '(import "env" "a.b" (func)) (import "env.a" "b" (func)) '
                           '(import "a_" "b" (func)) (import "a" "_b" (func)) '
                           '(import "env" "é" (func)) (func (export "run")))', encoding='utf-8')
            subprocess.run(['wat2wasm', str(wat), '-o', str(wasm)], check=True)
            wrappers, imports, _ = prepare.metadata(wasm)
            self.assertEqual([(i[3], i[0]) for i in imports],
                             [('env', 'a.b'), ('env.a', 'b'), ('a_', 'b'), ('a', '_b'), ('env', 'é')])
            self.assertEqual([w.split('(')[1].split(')')[0] for w in wrappers],
                             ['rlw0_656e76_612e62', 'rlw0_656e762e61_62', 'rlw0_615f_62',
                              'rlw_a___b', 'rlw0_656e76_c3a9'])

    def test_bounded_import_integers(self):
        prefix = b'\0asm\x01\0\0\0'
        cases = [
            (b'\x02\x09\x01\x00\x00\x00\x80\x80\x80\x80\x10', 'overflow'),
            (b'\x02\x0a\x01\x00\x00\x00\x80\x80\x80\x80\x80\x00', 'overflow'),
            (b'\x02\x05\x01\x00\x00\x00\x80\x00\x00', 'truncated'),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            wasm = Path(tmp) / 'imports.wasm'
            for sections, diagnostic in cases:
                with self.subTest(sections=sections):
                    wasm.write_bytes(prefix + sections)
                    with self.assertRaisesRegex(ValueError, diagnostic):
                        prepare.metadata(wasm)
            wasm.write_bytes(prefix + b'\x02\x09\x01\x00\x00\x00\x80\x80\x80\x80\x00')
            self.assertEqual(prepare.function_imports(wasm), [('', '')])


if __name__ == '__main__':
    unittest.main()
