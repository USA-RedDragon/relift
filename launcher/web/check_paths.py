#!/usr/bin/env python3
"""Check a staged browser tree for embedded home paths without printing matches.

Scan raw bytes for /home/ and /Users/ (ASCII case-insensitive, either slash),
including Wasm and uncompressed archive members. No archive extraction or
site completeness check. POSIX; exit 0 for clean, 1 for findings, 2 on error.
"""
import argparse
import os
from pathlib import Path

from serve import open_regular


PREFIXES = (b'/home/', b'/users/')
FOLD = bytes(range(256)).lower().replace(b'\\', b'/')


def first_home(stream):
    """Return the first byte offset, keeping enough overlap for split prefixes."""
    overlap = max(map(len, PREFIXES)) - 1
    tail = b''
    total = 0
    while chunk := stream.read(1024 * 1024):
        data = tail + chunk.translate(FOLD)
        hits = [pos for prefix in PREFIXES if (pos := data.find(prefix)) >= 0]
        if hits:
            return total - len(tail) + min(hits)
        tail = data[-overlap:]
        total += len(chunk)
    return None


def files(root):
    if root.is_symlink():
        raise OSError('symbolic link')
    for path in sorted(root.iterdir()):
        if path.is_dir():
            yield from files(path)
        else:
            yield path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('site', type=Path)
    site = parser.parse_args().site.absolute()
    scanned = affected = 0
    try:
        for path in files(site):
            stream, _ = open_regular(path)
            with stream:
                offset = first_home(stream)
            scanned += 1
            if offset is not None:
                affected += 1
                label = str(path.relative_to(site))
                folded = b'/' + os.fsencode(label).translate(FOLD)
                if not label.isprintable() or any(prefix in folded for prefix in PREFIXES):
                    label = '[redacted]'
                print(f'home path: {label} at byte {offset}')
    except OSError:
        parser.error('cannot scan site; expected readable regular files and no symlinks')
    if not scanned:
        parser.error('empty site')
    print(f'scanned {scanned} files; {affected} affected')
    return int(affected != 0)


if __name__ == '__main__':
    raise SystemExit(main())
