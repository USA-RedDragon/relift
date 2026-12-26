"""Turn a Hatari --trace fdc log into the log format of
check/oracle/mame/wd/relift-replay.c.

Times: Hatari prints VBL and the CPU cycle in the frame (video_cyc) for
register accesses and command completion, and the CPU cycle of every index
pulse (ip_time). The ST runs at 8,021,247 Hz; in --tos none mode the shifter
stays at 60 Hz, 133,604 cycles a frame. Prints the first index pulse in ns
on stderr (REPLAY_INDEX_NS for the replay).

usage: to_replay.py TRACE > LOG
"""

import re
import sys

CPU_HZ = 8021247
FRAME = 133604


def ns(cyc):
    return cyc * 1000000000 // CPU_HZ


def main():
    pos = re.compile(r"VBL=(\d+) video_cyc=(\d+)")
    out = []
    first_index = None
    in_cmd = False
    mode = 0
    for line in open(sys.argv[1], errors="replace"):
        if first_index is None:
            m = re.search(r"update index .* ip_time=(\d+)", line)
            if m:
                first_index = ns(int(m.group(1)))
        m = pos.search(line)
        if not m:
            continue
        t = ns(int(m.group(1)) * FRAME + int(m.group(2)))
        if not out:
            out.append("M %d" % t)
        if line.startswith("fdc write 8604 command="):
            v = int(line.split("command=")[1].split()[0], 16)
            out.append("B %d 125" % t)
            out.append("W %d 0 %02X" % (t, v))
            out.append("E %d 0 0 00" % t)
            in_cmd = True
        elif re.match(r"fdc write 8604 (track|sector)=", line):
            kind, val = re.match(r"fdc write 8604 (track|sector)=0x([0-9a-f]+)", line).groups()
            out.append("W %d %d %02X" % (t, {"track": 1, "sector": 2}[kind], int(val, 16)))
        elif line.startswith("fdc write 8604 data="):
            if mode == 0x86:
                val = int(line.split("data=")[1].split()[0], 16)
                w = "W %d 3 %02X" % (t, val)
                if not out or out[-1] != w:
                    out.append(w)
        elif line.startswith("fdc write 8606 ctrl="):
            mode = int(line.split("ctrl=")[1].split()[0], 16) & 0x96
        elif line.startswith("fdc read 8604 ctrl status="):
            v = int(line.split("status=")[1].split()[0], 16)
            out.append("R %d 0 %02X" % (t, v))
        elif line.startswith("fdc complete command") and in_cmd:
            out.append("E %d 0 1 00" % t)
            out.append("F %d" % t)
            in_cmd = False
    mode = 0
    print("\n".join(out))
    print(first_index, file=sys.stderr)


main()
