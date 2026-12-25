import re
import sys

dex = open(sys.argv[1], "rb").read()
name = None
regs = ins = size = None
start = None
out = []
for line in open(sys.argv[2], encoding="utf-8", errors="replace"):
    m = re.match(r"^\s+name\s+: '(.*)'", line)
    if m:
        name = m.group(1)
        start = None
        continue
    m = re.match(r"^\s+registers\s+: (\d+)", line)
    if m:
        regs = int(m.group(1))
        continue
    m = re.match(r"^\s+ins\s+: (\d+)", line)
    if m:
        ins = int(m.group(1))
        continue
    m = re.match(r"^\s+insns size\s+: (\d+)", line)
    if m:
        size = int(m.group(1))
        continue
    m = re.match(r"^([0-9a-f]{6}): [0-9a-f ]*\|0000: ", line)
    if m and start is None and name is not None:
        start = int(m.group(1), 16)
        words = [dex[start + 2 * i] | dex[start + 2 * i + 1] << 8 for i in range(size)]
        out.append("%s\t%d\t%d\t%s" % (name, regs, ins, " ".join("%04x" % w for w in words)))
print("\n".join(sorted(out)))
