"""Writes sysctl_table.c from a capture made on a Mac with sysctlcap.c.

    python3 -I sysctl_table.py CAPTURE.txt "SOURCE" > ../../guests/macos/sysctl_table.c
    python3 -I sysctl_table.py CAPTURE.txt "SOURCE" x86_64 > ../../guests/macos/sysctl_table_x86.c

The second form is the x86_64 process's table (sysctlcap.c built for x86_64), compiled only with RL_MAC_X64; its
hw.optional rows keep the Mac's values, the x86 features an x86_64 process is told about there (relift's x86-64
lifting covers them). Each capture line is name|mib|kind|hex value (kind as the kernel's oid
format: 2 int, 3 string, 4 quad, 5 opaque). Every value is the Mac's own,
except the hw.optional rows: they describe the CPU, which is relift's
profile (cpu_profile.c answers them), so only their names and MIBs are kept.
"""

import sys

cap, source = sys.argv[1], sys.argv[2]
x86 = len(sys.argv) > 3 and sys.argv[3] == "x86_64"
rows = []
for line in open(cap):
    parts = line.rstrip("\n").split("|")
    if len(parts) != 4:
        continue
    name, mib, kind, val = parts
    if name.startswith("hw.optional.") and not x86:
        val = ""
    rows.append((name, [int(x) for x in mib.split(",")], int(kind), bytes.fromhex(val)))
out = [
    "/**",
    " * @file " + ("sysctl_table_x86.c" if x86 else "sysctl_table.c"),
    " * @brief The sysctl values the macOS layer answers, by name and numeric MIB, every one read on a real Mac:",
    " * " + source + ".",
    (" * An x86_64 process's answers (RL_MAC_X64), the hw.optional rows with the Mac's values."
     if x86 else " * The hw.optional rows keep only their names and MIBs: their values are the CPU profile's (cpu_profile.c)."),
    " * Written by runtime/tools/macos/sysctl_table.py from a capture with runtime/tools/macos/sysctlcap.c; do not edit by hand.",
    " */",
    "#if " + ("" if x86 else "!") + "defined(RL_MAC_X64)",
    '#include "mac_priv.h"',
    "",
]
for i, (name, mib, kind, val) in enumerate(rows):
    out.append("static const uint8_t v%d[] = { %s };" % (i, ", ".join("0x%02x" % b for b in val) or "0"))
out.append("")
out.append("const mac_sysctl mac_sysctls[] = {")
for i, (name, mib, kind, val) in enumerate(rows):
    m = ", ".join(str(x) for x in mib)
    out.append('    { "%s", { %s }, %du, %du, v%d, %du },' % (name, m, len(mib), kind, i, len(val)))
out.append("};")
out.append("")
out.append("const uint32_t mac_sysctl_count = %du;" % len(rows))
out.append("#endif")
out.append("")
print("\n".join(out))
