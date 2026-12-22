"""HTTP boundary checks without a Wasm build or a browser."""
import functools
import os
from http.server import ThreadingHTTPServer
from pathlib import Path
import sys
import tempfile
import threading
import unittest
from urllib.error import HTTPError
from urllib.request import Request, urlopen

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from serve import LauncherSite


@unittest.skipUnless(os.name == 'posix', 'requires POSIX directory handles and symlinks')
class StaticPackTest(unittest.TestCase):
    def setUp(self):
        self.scratch = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.root = self.scratch / 'site'
        self.pack = self.root / 'packs/toolchain'
        (self.pack / 'sysroot').mkdir(parents=True)
        (self.pack / 'sysroot/LICENSE').write_bytes(b'ordinary notice\n')
        outside = self.scratch / 'outside'
        outside.mkdir()
        (outside / 'LICENSE').write_bytes(b'fixture outside the site\n')
        (self.pack / 'linked-dir').symlink_to(outside, target_is_directory=True)
        (self.pack / 'linked-leaf').symlink_to('sysroot/LICENSE')
        (self.root / 'index.html').write_text('<title>Launcher</title>')
        (self.root / 'packs/relift.wasm').write_bytes(b'\0asm')
        self.mount_alias = self.scratch / 'mount-alias'
        self.mount_alias.symlink_to(outside, target_is_directory=True)

    def start_site(self, **kwargs):
        handler = functools.partial(LauncherSite, directory=self.root, **kwargs)
        server = self.enterContext(ThreadingHTTPServer(('127.0.0.1', 0), handler))
        thread = threading.Thread(target=server.serve_forever, kwargs={'poll_interval': 0.01})
        thread.start()
        self.addCleanup(thread.join)
        self.addCleanup(server.shutdown)
        return f'http://127.0.0.1:{server.server_port}'

    def check_not_found(self, url, method='GET'):
        with self.assertRaises(HTTPError) as failure:
            urlopen(Request(url, method=method), timeout=5).close()
        with failure.exception as response:
            self.assertEqual(response.code, 404)

    def test_symlink_directory_not_served(self):
        toolchain = self.start_site() + '/packs/toolchain'
        with urlopen(f'{toolchain}/sysroot/LICENSE', timeout=5) as response:
            self.assertEqual(response.read(), b'ordinary notice\n')
        self.check_not_found(f'{toolchain}/linked-dir/LICENSE')

    def test_symlink_leaf_not_served_even_if_target_is_in_the_pack(self):
        url = self.start_site() + '/packs/toolchain/linked-leaf'
        for method in ('GET', 'HEAD'):
            with self.subTest(method=method):
                self.check_not_found(url, method)

    def test_explicit_pack_mount_is_confined(self):
        url = self.start_site(mounts={'packs/toolchain': self.pack, 'packs/runtime': self.mount_alias})
        with urlopen(f'{url}/packs/toolchain/sysroot/LICENSE', timeout=5) as response:
            self.assertEqual(response.read(), b'ordinary notice\n')
        self.check_not_found(f'{url}/packs/toolchain/linked-dir/LICENSE')
        self.check_not_found(f'{url}/packs/runtime/LICENSE')

    def test_only_regular_files_are_served(self):
        pipe = self.pack / 'pipe'
        os.mkfifo(pipe)
        url = self.start_site() + '/packs/toolchain'
        for name in ('sysroot', 'pipe'):
            with self.subTest(name=name):
                self.check_not_found(f'{url}/{name}')

    def test_launcher_index_and_wasm_keep_browser_headers(self):
        url = self.start_site()
        with urlopen(f'{url}/?runtest', timeout=5) as response:
            self.assertEqual(response.read(), b'<title>Launcher</title>')
            self.assertEqual(response.headers['Cross-Origin-Opener-Policy'], 'same-origin')
            self.assertEqual(response.headers['Cross-Origin-Embedder-Policy'], 'require-corp')
        with urlopen(Request(f'{url}/packs/relift.wasm', method='HEAD'), timeout=5) as response:
            self.assertEqual(response.headers['Content-Type'], 'application/wasm')
            self.assertEqual(response.headers['Content-Length'], '4')
            self.assertEqual(response.read(), b'')


if __name__ == '__main__':
    unittest.main()
