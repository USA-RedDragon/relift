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
    video = defaultdict(lambda: defaultdict(float))
    sound = defaultdict(float)
    port = defaultdict(int)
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
        elif line.startswith("video "):
            what = line.split()[1]
            v = video[what]
            for k, val in kv.items():
                if k.startswith("max-error") or k == "clock-max-error":
                    v[k] = max(v[k], float(val))
                elif k == "clock-mean-error":
                    v["clock-sum"] += float(val) * int(kv["compared"])
                elif k == "mean-error":
                    v["sum"] += float(val) * int(kv["paired"])
                else:
                    v[k] += float(val)
        elif line.startswith("sound "):
            for k, val in kv.items():
                if k.endswith("max-error"):
                    sound[k] = max(sound[k], float(val))
                elif k != "pcm-rms-error":
                    sound[k] += float(val)
        elif line.startswith("port "):
            for k, val in kv.items():
                port[k] += int(val)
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
    if sound:
        sound["pcm-rms-error"] = (sound["pcm-sq-sum"] / sound["pcm-compared"]) ** 0.5 if sound["pcm-compared"] else 0.0
        print("sound\t" + "\t".join(f"{k}={int(x) if x == int(x) else round(x, 3)}" for k, x in sound.items()))
    if port:
        print("port\t" + "\t".join(f"{k}={v}" for k, v in port.items()))
    for what in sorted(video):
        v = dict(video[what])
        if "clock-sum" in v:
            v["clock-mean-error"] = v.pop("clock-sum") / v["compared"] if v["compared"] else 0.0
        if "sum" in v:
            v["mean-error"] = v.pop("sum") / v["paired"] if v["paired"] else 0.0
        print(f"video {what}\t" + "\t".join(f"{k}={int(x) if x == int(x) else round(x, 2)}" for k, x in v.items()))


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
