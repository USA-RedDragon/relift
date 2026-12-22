#!/usr/bin/env python3
"""Verify exact runner capture bytes, using the manifest recorded at e7e785117."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import sys


FORMATS = {
    "gb": ("audio.wav", "empty.wav"),
    "gba": ("audio.wav", "empty.wav", "frame.png"),
    "n64": ("audio.wav", "empty.wav", "frame.png"),
    "nds": ("frame.png", "shown.png"),
    "sms": ("audio.wav", "empty.wav", "frame.png"),
}
GOLD = Path(__file__).with_name("media_capture.sha256")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("captures", type=Path, help="directory where the test saves produced files")
    parser.add_argument("--record", action="store_true", help="print a manifest instead of checking it")
    args = parser.parse_args()
    actual = []
    for guest, files in FORMATS.items():
        out = args.captures / guest
        out.mkdir(parents=True, exist_ok=True)
        for name in files:
            (out / name).unlink(missing_ok=True)
        subprocess.run([args.build / f"media_{guest}", out], check=True)
        for name in files:
            digest = hashlib.sha256((out / name).read_bytes()).hexdigest()
            actual.append(f"{digest}  {guest}/{name}")
    if args.record:
        print("\n".join(actual))
        return 0
    expected = GOLD.read_text().splitlines()
    if actual != expected:
        for line in expected:
            if line not in actual:
                print(f"expected {line}", file=sys.stderr)
        for line in actual:
            if line not in expected:
                print(f"actually {line}", file=sys.stderr)
        return 1
    print(f"{len(actual)} runner capture files match the original bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
