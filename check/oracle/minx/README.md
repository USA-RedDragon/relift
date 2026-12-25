# S1C88 oracle (minx-step)

`minx-step` writes one-instruction cases from MAME's minx core (the S1C88
of the Pokemon Mini), so `cpus/s1c88/tests/minx.rs` can compare the
templates of `relift-cpu-s1c88` with them. No SingleStepTests suite exists
for the S1C88. MAME's `src/devices/cpu/minx` is BSD-3-Clause
(copyright-holder Wilbert Pol, see `cpus/s1c88/NOTICE-mame`): it is never
vendored, and the binary is a separate program nothing in relift links.
`minx-step.cpp` and `shim/emu.h` are MIT: a minimal stand-in for MAME's
device framework (a logging 24-bit program space, a cycle counter, no-op
debugger and save-state hooks) over which `build.sh` compiles the
unmodified `minx.cpp` and its headers.

    check/oracle/minx/build.sh MAME_SRC OUT/minx-step
    OUT/minx-step N SEED [base|ce|cf] > VECTORS/PAGE.jsonl

`MAME_SRC` is a MAME checkout (revision 6065dea60b64 was used; only
`src/devices/cpu/minx` is read). Needs `zig c++` or another C++17 compiler
(`CXX` overrides it). Each line is one case: random registers, SC, CC, the
code banks and PC (in the common or the bank area), one instruction (N per
opcode of the page) over memory whose bytes are random until first touched,
then the final registers, every byte touched before and after, every bus
access in order (instruction bytes included) and the clocks.
