"""Sums the per-program lines of pokemini-compare (read from stdin) into one table.

    sh check/oracle/pokemini/run.sh BUILD WORK | python3 -I check/oracle/pokemini/summary.py
"""

import re
import sys
from collections import defaultdict

FIELD = re.compile(r"(\S+)=(\S+)")


def report(lines, programs):
    reads = defaultdict(lambda: defaultdict(int))
    flags = defaultdict(lambda: defaultdict(float))
    entries = defaultdict(int)
    for line in lines:
        kv = dict(FIELD.findall(line))
        if line.startswith("reads class="):
            for k in ("compared", "equal", "off-by-one-count", "other"):
                reads[kv["class"]][k] += int(kv[k])
        elif line.startswith("flags source="):
            f = flags[kv["source"]]
            for k in ("oracle", "ours", "paired", "exact", "only-oracle", "only-ours"):
                f[k] += int(kv[k])
            f["max"] = max(f["max"], int(kv["max-error"]))
            f["sum"] += float(kv["mean-error"]) * int(kv["paired"])
        elif line.startswith("entries "):
            for k in ("compared", "equal", "group-order", "latched-early", "other"):
                entries[k] += int(kv[k])
    print(f"programs {programs}")
    print("class\tcompared\tequal\toff-by-one-count\tother")
    for name in sorted(reads):
        r = reads[name]
        print(f"{name}\t{r['compared']}\t{r['equal']}\t{r['off-by-one-count']}\t{r['other']}")
    print("source\toracle\tours\tpaired\texact\tmax-error\tmean-error\tonly-oracle\tonly-ours")
    for name in sorted(flags):
        f = flags[name]
        mean = f["sum"] / f["paired"] if f["paired"] else 0.0
        print(f"{name}\t{int(f['oracle'])}\t{int(f['ours'])}\t{int(f['paired'])}\t{int(f['exact'])}\t"
              f"{int(f['max'])}\t{mean:.2f}\t{int(f['only-oracle'])}\t{int(f['only-ours'])}")
    print("entries\t" + "\t".join(f"{k}={v}" for k, v in entries.items()))


def main():
    modes = defaultdict(list)
    mode = None
    programs = 0
    for line in sys.stdin:
        if line.startswith("== "):
            programs += 1
        elif line.startswith("-- "):
            mode = line[3:].strip()
        elif mode:
            modes[mode].append(line)
    for name, lines in modes.items():
        print(f"## rates {name}")
        report(lines, programs)


if __name__ == "__main__":
    main()
