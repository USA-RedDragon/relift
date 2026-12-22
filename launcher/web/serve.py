#!/usr/bin/env python3
"""Serve a staged Launcher web tree on loopback without following symlinks (POSIX)."""
import argparse
import functools
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import mimetypes
import os
from pathlib import Path
import shutil
import stat
from urllib.parse import unquote


def open_regular(path):
    """Open from directory handles; checking a pathname before open would race renames."""
    dirs = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
    fd = os.open(path.anchor, dirs)
    try:
        for part in path.parts[1:-1]:
            child = os.open(part, dirs, dir_fd=fd)
            os.close(fd)
            fd = child
        # Do not block opening special files; only regular files may be served.
        leaf = os.open(path.name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=fd)
    finally:
        os.close(fd)
    try:
        info = os.fstat(leaf)
        if not stat.S_ISREG(info.st_mode):
            raise FileNotFoundError(path)
        return os.fdopen(leaf, 'rb'), info.st_size
    except BaseException:
        os.close(leaf)
        raise


class LauncherSite(BaseHTTPRequestHandler):
    def __init__(self, *args, directory, mounts=None, **kwargs):
        self.root = Path(os.path.abspath(directory))
        # Explicit mappings for development/build harnesses that serve separate trees.
        self.mounts = [(tuple(route.split('/')), Path(os.path.abspath(path)))
                       for route, path in (mounts or {}).items()]
        self.mounts.sort(key=lambda mount: len(mount[0]), reverse=True)
        super().__init__(*args, **kwargs)

    def end_headers(self):
        self.send_header('Cross-Origin-Opener-Policy', 'same-origin')
        self.send_header('Cross-Origin-Embedder-Policy', 'require-corp')
        self.send_header('X-Content-Type-Options', 'nosniff')
        super().end_headers()

    def local_path(self):
        # Decode exactly once. Reject noncanonical paths rather than normalizing
        # away a component; in particular, never traverse '..'.
        path = unquote(self.path.partition('?')[0], errors='strict')
        if path == '/':
            return self.root / 'index.html'
        parts = tuple(path[1:].split('/'))
        if not path.startswith('/') or '\\' in path or '\0' in path or any(p in ('', '.', '..') for p in parts):
            raise FileNotFoundError(path)
        for prefix, root in self.mounts:
            if parts[:len(prefix)] == prefix:
                return root.joinpath(*parts[len(prefix):])
        return self.root.joinpath(*parts)

    def send_file(self, body):
        try:
            path = self.local_path()
            file, size = open_regular(path)
        except (OSError, UnicodeError):
            self.send_error(404, 'File not found')
            return
        with file:
            content_type = {'.js': 'text/javascript', '.mjs': 'text/javascript', '.wasm': 'application/wasm'}.get(path.suffix)
            self.send_response(200)
            self.send_header('Content-Type', content_type or mimetypes.guess_type(path.name)[0] or 'application/octet-stream')
            self.send_header('Content-Length', str(size))
            self.end_headers()
            if body:
                shutil.copyfileobj(file, self.wfile)

    def do_GET(self):
        self.send_file(body=True)

    def do_HEAD(self):
        self.send_file(body=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=Path)
    parser.add_argument('--port', type=int, default=8000)
    args = parser.parse_args()
    if not args.root.is_dir():
        parser.error('root must be an existing site directory')
    handler = functools.partial(LauncherSite, directory=args.root)
    with ThreadingHTTPServer(('127.0.0.1', args.port), handler) as server:
        print(f'http://127.0.0.1:{server.server_port}', flush=True)
        server.serve_forever()


if __name__ == '__main__':
    main()
