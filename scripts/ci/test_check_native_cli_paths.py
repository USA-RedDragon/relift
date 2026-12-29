from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


CHECK = Path(__file__).with_name('check_native_cli_paths.py')


class CheckNativeCliPaths(unittest.TestCase):
    def scan(self, data, *args):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'relift'
            binary.write_bytes(data)
            return subprocess.run([sys.executable, '-IB', CHECK, binary, *args],
                                  capture_output=True, text=True, check=False)

    def test_rejects_home_and_explicit_build_root_without_printing_paths(self):
        result = self.scan(b'\x7fELF\0/home/alice/main.rs\0C:\\Users\\alice\\foo.c\0/project/object.o',
                           '--host-root', '/project')
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, 'Native CLI host-path matches: 3\n')

    def test_allows_virtual_and_relative_locations(self):
        result = self.scan(b'\x7fELF\0/src/main.rs\0/cargo/registry/library.rs\0target/object.o',
                           '--host-root', '/project')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, 'Native CLI host-path matches: 0\n')

    def test_allows_web_url_paths(self):
        result = self.scan(
            b'\x7fELF\0https://example.org/project/source.zip\0'
            b'Source: HTTP://example.org:8080/home/reference.html\n',
            '--host-root', '/project')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, 'Native CLI host-path matches: 0\n')

    def test_rejects_local_paths_alongside_web_urls(self):
        result = self.scan(
            b'\x7fELF\0https://example.org/project/source.zip /project/main.rs\0'
            b'file:///project/data.bin\0https:\\\\example.org\\project\\local.rs\0',
            '--host-root', '/project')
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, 'Native CLI host-path matches: 3\n')

    def test_rejects_relative_host_roots(self):
        result = self.scan(b'\x7fELF', '--host-root', 'relative')
        self.assertEqual(result.returncode, 2)


if __name__ == '__main__':
    unittest.main()
