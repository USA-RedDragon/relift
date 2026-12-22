import os
from pathlib import Path
import re
import selectors
import subprocess
import sys
import time


TIMEOUT = 30


def read_handshake(stream, deadline):
    with selectors.DefaultSelector() as ready:
        ready.register(stream, selectors.EVENT_READ)
        line = bytearray()
        while len(line) < 64:
            if not ready.select(max(0, deadline - time.monotonic())):
                raise RuntimeError('scan handshake timed out')
            byte = os.read(stream.fileno(), 1)
            if not byte or byte == b'\n':
                break
            line.extend(byte)
    match = re.fullmatch(rb'scan (?:0x)?([0-9a-fA-F]{1,16})(?: (r[w-][x-]))?\r?', line)
    if byte != b'\n' or match is None:
        raise RuntimeError(f'invalid scan handshake: {line!r}')
    return int(match[1], 16), (match[2] or b'rw-').decode('ascii')


def check_maps(pid, address, access):
    observed = None
    for line in Path(f'/proc/{pid}/maps').read_text().splitlines():
        region, perms, *_ = line.split()
        lo, hi = (int(value, 16) for value in region.split('-'))
        if 'w' in perms and 'x' in perms:
            raise RuntimeError(f'writable executable host mapping: {line}')
        if lo <= address < hi:
            observed = perms[:3]
    if observed != access:
        raise RuntimeError(f'guest page {address:#x} not host {access}: {observed!r}')


def main():
    deadline = time.monotonic() + TIMEOUT
    with subprocess.Popen(sys.argv[1:], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          env={**os.environ, 'RELIFT_SCAN_WX': '1'}) as proc:
        try:
            address, access = read_handshake(proc.stdout, deadline)
            check_maps(proc.pid, address, access)
            output, _ = proc.communicate(b'y\n', timeout=max(0, deadline - time.monotonic()))
        except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
            if proc.poll() is None:
                proc.kill()
            print(f'scan-wx: {error}', file=sys.stderr)
            return 1
        sys.stdout.buffer.write(output)
        return proc.returncode if proc.returncode >= 0 else 128 - proc.returncode


if __name__ == '__main__':
    sys.exit(main())
