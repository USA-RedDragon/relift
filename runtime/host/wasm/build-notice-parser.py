#!/usr/bin/env python3
"""Build the C parser for the self-contained (including file://) standalone viewer."""
import argparse
import base64
import hashlib
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

host = Path(__file__).resolve().parent
core = host.parents[1] / 'core'
# Track the parser, its ABI/header dependencies and its build recipe. The no-toolchain
# Node tests can reject a stale checked-in payload without relying on compiler version.
sources = [host / 'build-notice-parser.py', host / 'notice-parser.c', core / 'menu_notices.c',
           core / 'menu_notice_sha256.h', core / 'menu_int.h']


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--cc', default='zig cc -target wasm32-wasi', help='WASI-capable compiler command (include linker flags as needed)')
    cli.add_argument('--check', action='store_true', help='verify the embedded payload source fingerprint without building')
    args = cli.parse_args()
    html = host / 'index.html'
    content = html.read_text(encoding='utf-8')
    pattern = r'(<script id="notice-wasm" type="application/octet-stream" data-source=")[^"]*(">)\n[\s\S]*?(</script>)'
    digest = hashlib.sha256(b'\0'.join(p.read_bytes() for p in sources)).hexdigest()
    match = re.search(pattern, content)
    if not match:
        cli.error('index.html is missing the notice-wasm payload placeholder')
    if args.check:
        if f'data-source="{digest}"' not in match[0]:
            cli.error('notice parser payload is stale; run build-notice-parser.py')
        return
    with tempfile.TemporaryDirectory(prefix='relift-notice-wasm-') as tmp:
        output = Path(tmp) / 'notice.wasm'
        env = {**os.environ, 'ZIG_LOCAL_CACHE_DIR': tmp}
        subprocess.run([*shlex.split(args.cc), '-std=c11', '-Os', '-g0', f'-I{core}', f'-I{core / "include"}',
                        '-mexec-model=reactor', '-Wl,--export-memory',
                        '-Wl,--strip-all', str(core / 'menu_notices.c'),
                        str(host / 'notice-parser.c'), '-o', str(output)], check=True, env=env)
        payload = base64.b64encode(output.read_bytes()).decode('ascii')
    # Wrap lines for review and avoid requiring a separate .wasm fetch from a file: URL.
    lines = '\n'.join(payload[i:i + 100] for i in range(0, len(payload), 100))
    content = content[:match.start()] + match[1] + digest + match[2] + '\n' + lines + '\n' + match[3] + content[match.end():]
    html.write_text(content, encoding='utf-8')


if __name__ == '__main__':
    main()
