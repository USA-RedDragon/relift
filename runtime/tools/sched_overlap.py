"""Measure run-token ownership and Linux CPU residency in monotonic windows.

Use RELIFT_FRAME_TRACE='costs|RGL' and perf record --clockid mono --switch-events
-e dummy:u, then perf script --ns --show-switch-events > switches. Use complete,
lossless traces from process start. Each window line: start_ns end_ns signaler_id.
Pass each selected host TID and decimal guest ID as TID:ID. Example:
python3 sched_overlap.py costs switches windows 100:1 101:2

run_ns counts wall time with any selected worker on CPU holding its token.
worker_ns, queued_ns and off_cpu_ns sum individual workers' CPU time with a
token, runnable time awaiting a token, and time off CPU holding a token.
The last three columns are restricted to the window's signaler. Token time
includes runtime code and does not identify individual guest instructions.
"""

import argparse
import csv
import re
import sys

SWITCH = re.compile(r"\s(\d+)\s+\[\d+\]\s+(\d+)\.(\d{9}): PERF_RECORD_SWITCH (IN|OUT)")


def events(trace, switches, threads, start, end):
    """Keep the last state transition before the first window for each bit."""
    initial = {}
    changes = []

    def add(t, g, kind, value):
        if t < start:
            prior = initial.get((g, kind))
            if not prior or t >= prior[0]:
                initial[g, kind] = (t, g, kind, value)
        elif t < end:
            changes.append((t, g, kind, value))

    workers = set(threads.values())
    for line in trace:
        if not line.startswith(("R ", "G ", "L ")):
            continue
        kind, time, _, a, b, _ = line.split()
        g = int(a if kind == "R" else b, 16)
        if g not in workers:
            continue
        if kind != "L":
            add(int(time), g, "ready", kind == "R")
        if kind != "R":
            add(int(time), g, "token", kind == "G")
    seen = set()
    for line in switches:
        m = SWITCH.search(line)
        if not m or int(m[1]) not in threads:
            continue
        g = threads[int(m[1])]
        seen.add(g)
        add(int(m[2] + m[3]), g, "cpu", m[4] == "IN")
    if seen != workers:
        raise ValueError("missing perf switch events for selected workers")
    changes.extend(initial.values())
    changes.sort(key=lambda x: x[0])
    return iter(changes)


def measure(trace, switches, threads, windows):
    """Integrate intervals once, counting concurrent work separately from wall time."""
    previous = 0
    for left, right, sender in windows:
        if left < previous or right <= left or sender not in threads.values():
            raise ValueError("expected disjoint ordered windows with known signalers")
        previous = right
    if not windows:
        return
    stream = events(trace, switches, threads, windows[0][0], windows[-1][1])
    state = {"token": set(), "cpu": set(), "ready": set()}
    event = next(stream, None)
    for left, right, sender in windows:
        t = left
        totals = [0] * 7
        while t < right:
            while event and event[0] <= t:
                _, g, kind, value = event
                if value:
                    state[kind].add(g)
                else:
                    state[kind].discard(g)
                event = next(stream, None)
            stop = min(right, event[0]) if event else right
            running = state["token"] & state["cpu"]
            queued = state["ready"]
            off = state["token"] - state["cpu"]
            for i, n in enumerate(
                (
                    bool(running),
                    len(running),
                    len(queued),
                    len(off),
                    sender in running,
                    sender in queued,
                    sender in off,
                )
            ):
                totals[i] += (stop - t) * n
            t = stop
        yield (left, right, sender, *totals)


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    for path in ("trace", "switches", "windows"):
        parser.add_argument(path)
    parser.add_argument("workers", nargs="+", metavar="TID:ID")
    args = parser.parse_args()
    threads = dict(tuple(map(int, item.split(":"))) for item in args.workers)
    with open(args.windows) as source:
        windows = [tuple(map(int, line.split())) for line in source]
    writer = csv.writer(sys.stdout)
    writer.writerow(
        "start_ns end_ns signaler run_ns worker_ns queued_ns off_cpu_ns signaler_run_ns signaler_queued_ns signaler_off_cpu_ns".split()
    )
    with open(args.trace) as trace, open(args.switches, errors="replace") as switches:
        writer.writerows(measure(trace, switches, threads, windows))


if __name__ == "__main__":
    main()
