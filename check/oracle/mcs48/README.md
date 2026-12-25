# MCS-48 oracle (mcs48-step)

`mcs48-step` writes one-instruction vectors from MAME's MCS-48 opcode
handlers, so `cpus/mcs48/tests/mame.rs` can compare the templates of
`relift-cpu-mcs48` with them. No SingleStepTests suite exists for the
8048. MAME's `src/devices/cpu/mcs48/mcs48.cpp` is BSD-3-Clause
(copyright-holders Dan Boris, Mirko Buffoni, Aaron Giles, Couriersud): it
is fetched at a pinned commit and sha256, never vendored, and the binary
is a separate program nothing in relift links. `mcs48-step.cpp` is MIT:
a minimal device shim around MAME's handlers, interrupt check and timer,
which `build.sh` extracts from the file unchanged.

    check/oracle/mcs48/build.sh [cache dir]
    <cache>/bin/mcs48-step N SEED [RAM] > vectors.jsonl

Needs curl, sha256sum, awk and clang++ (`CXX` overrides it). Each line is
one vector: random A, PSW, F1, A11 latch, interrupt and timer state,
ports, PC, internal RAM, external RAM, program memory and pin values,
one instruction (N per opcode byte) or one interrupt entry (N each), and
the final state, the machine cycles, the program bytes read and every bus
access in order.
