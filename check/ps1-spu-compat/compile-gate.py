"""Compile only the authorized compatibility fixture, never a cached object."""

import hashlib
import subprocess
import sys

EXPECTED = "c21c8f2c68b11d55b104e51a41f0f8b51b8205b939b5071b2c9e5386efd6d07a"
SIZE = 25996

path = sys.argv[1]
try:
    with sys.stdin.buffer if path == "-" else open(path, "rb") as stream:
        source = stream.read(SIZE + 1)
except OSError as error:
    print(f"cannot read gate source: {error}", file=sys.stderr)
    sys.exit(2)
if len(source) != SIZE or hashlib.sha256(source).hexdigest() != EXPECTED:
    print("gate source SHA-256 mismatch", file=sys.stderr)
    sys.exit(2)
if subprocess.run(sys.argv[2:], input=source, stderr=subprocess.DEVNULL).returncode:
    sys.exit("failed to compile verified gate source")
