#!/usr/bin/env python3
import argparse
from pathlib import Path
import re
import sys


ROW = re.compile(r"(\d+) (\d+) (\d+x\d+) (\d+\.\d{3}) ([0-9a-fA-F]{8})")


def read_frames(path):
    frames = {}
    previous_frame = previous_cycle = 0
    with path.open(encoding="ascii") as lines:
        for number, line in enumerate(lines, 1):
            row = ROW.fullmatch(line.rstrip("\n"))
            if row is None:
                raise ValueError(f"{path}:{number}: invalid frame row")
            frame, cycle = map(int, row.group(1, 2))
            if frame <= previous_frame:
                raise ValueError(f"{path}:{number}: non-increasing frame index")
            if cycle < previous_cycle:
                raise ValueError(f"{path}:{number}: decreasing guest cycle")
            frames[frame] = (cycle, row[3], row[4], row[5].lower())
            previous_frame, previous_cycle = frame, cycle
    if not frames:
        raise ValueError(f"{path}: empty frame log")
    return frames


def main():
    parser = argparse.ArgumentParser(description="Compare PS1 frame logs by index, CPU cycle and rendered RGB")
    parser.add_argument("oracle", type=Path)
    parser.add_argument("lifted", type=Path)
    args = parser.parse_args()
    try:
        oracle, lifted = read_frames(args.oracle), read_frames(args.lifted)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 2
    mismatches = 0
    for frame in sorted(oracle.keys() | lifted.keys()):
        a, b = oracle.get(frame), lifted.get(frame)
        if a == b:
            continue
        mismatches += 1
        if a is None:
            print(f"missing oracle frame {frame}")
        elif b is None:
            print(f"missing lifted frame {frame}")
        else:
            if a[0] != b[0]:
                print(f"frame {frame}: cycles: oracle {a[0]}, lifted {b[0]}")
            if a[1:] != b[1:]:
                print(f"frame {frame}: picture: oracle {' '.join(a[1:])}, lifted {' '.join(b[1:])}")
    if mismatches:
        print(f"{mismatches} frames differ")
        return 1
    print(f"{len(oracle)} frames match")
    return 0


if __name__ == "__main__":
    sys.exit(main())
