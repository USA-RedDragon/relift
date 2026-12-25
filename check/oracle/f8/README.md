# F8 oracle (f8-step)

`f8-step` writes one-instruction vectors from MAME's F8 core, so
`cpus/f8/tests/mame.rs` can compare the templates of `relift-cpu-f8` with
them. No SingleStepTests suite exists for the F8. MAME's
`src/devices/cpu/f8/f8.cpp` is BSD-3-Clause (copyright-holder Juergen
Buchmueller): it is fetched at a pinned commit and sha256, never vendored,
and the binary is a separate program nothing in relift links.
`f8-step.cpp` is MIT: a minimal device shim around MAME's helpers, ROMC
cycles, opcode handlers and `execute_run`, which `build.sh` extracts from
the file unchanged.

    check/oracle/f8/build.sh [cache dir]
    <cache>/bin/f8-step N SEED > vectors.jsonl

Needs curl, sha256sum, awk and clang++ (`CXX` overrides it). Each line is
one vector: random A, W, IS, PC0, PC1, DC0, DC1, scratchpad, memory,
ports and interrupt vector, one instruction (N per opcode byte) or one
interrupt entry (N, taken after a NOP), and the final state, the clocks,
the program bytes fetched and every memory and port access in order.
