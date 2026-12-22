"""Attribute sampled hardware events to selected guest threads in monotonic windows.

Record with perf record --clockid mono, then pipe the output of
perf script --ns --no-inline -F tid,time,event,period,ip,sym,dso into this tool.
Use a whitespace-delimited windows file (start_ns end_ns [signaler]) and mappings
from timeline T/K records (host TID:decimal guest ID). Values are estimated
retired instructions or cycles, not counts of dynamically executed guest ops.
"""

import argparse
import csv
import re
import sys
from bisect import bisect_right
from collections import Counter


SAMPLE = re.compile(
    r"\s*(\d+)\s+(\d+)\.(\d{9}):\s+(\d+)\s+"
    r"(cycles|instructions)(?:[:/][^\s]*)?:\s+[a-fA-F0-9]+\s+(.+)\s+\((.+)\)$"
)


def collect(samples, threads, windows):
    """Sum sample periods by thread, counter, leaf symbol and DSO."""
    edges = []
    for start, end in windows:
        if end <= start or (edges and edges[-1] > start):
            raise ValueError("expected ordered non-overlapping windows")
        edges.extend((start, end))
    totals = Counter()
    for line in samples:
        if not line.strip() or line.startswith("#"):
            continue
        match = SAMPLE.fullmatch(line.rstrip())
        if not match:
            raise ValueError(f"unexpected perf sample: {line[:160]}")
        guest = threads.get(int(match[1]))
        if guest is not None and bisect_right(edges, int(match[2] + match[3])) % 2:
            totals[guest, match[5], match[6], match[7]] += int(match[4])
    return totals


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("windows")
    parser.add_argument("workers", nargs="+", metavar="TID:ID")
    args = parser.parse_args()
    threads = dict(tuple(map(int, item.split(":"))) for item in args.workers)
    with open(args.windows) as source:
        windows = [tuple(map(int, line.split()[:2])) for line in source]
    writer = csv.writer(sys.stdout)
    writer.writerow(("guest", "event", "symbol", "dso", "period_sum"))
    for key, total in collect(sys.stdin, threads, windows).most_common():
        writer.writerow((*key, total))


if __name__ == "__main__":
    main()
