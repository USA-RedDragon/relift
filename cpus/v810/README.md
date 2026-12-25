# relift-cpu-v810

The NEC V810 frontend: the decode table and lifting templates generated
from our own Sail model of the V810 (uPD70732), `sail/v810.sail` (MIT), by
`gen` (see `gen/README.md`). One table serves every `Variant`: the V810 of
the PC-FX, and the Virtual Boy's NVC, whose overlay `sail/nvc.sail` adds
CLI, SEI, XB, XH, REV and MPYHW. The semantics, flag rules,
floating-point exception order and clock counts are ported from MAME's
V810 core (BSD-3-Clause, `NOTICE-mame`).

Registers (`src/regs.rs`): r0 to r31, the PSW split into Z, S, OV, CY, the
six floating-point flags, ID, AE, EP, NP and the interrupt level, the
system registers EIPC, EIPSW, FEPC, FEPSW, ECR, PIR, TKCW, CHCW and ADTRE,
and the entry blocks' saved address (`ret`) and the fatal exception an
instruction took (`fatal`).

Lifting (`src/lift`): a block is one instruction, 2 or 4 bytes. An illegal
instruction lifts to the illegal instruction exception, a zero divisor and
the floating-point exceptions are taken inline, and a bit-string
instruction moves (or searches) one word each time it runs and branches
back to itself while bits are left, so interrupts are taken between words.
Entry blocks at `entry(kind, arg)` take a maskable interrupt, the NMI, a
fatal exception or the address trap for the runtime. Floating point is IEEE
single in the IR's `FpOp`, with the V810's flags and its overflow and
underflow rules built from integer operations in the model.

Tests: `tests/census.rs` (every first halfword of each variant classified,
`census.tsv`), `tests/lift.rs` (every first halfword lifts and verifies;
every kind of instruction's state, memory, cycles and exit on the IR
interpreter; MUL and DIV edge cases; the bit-string instructions against a
bit-by-bit model; floating point against the host's IEEE single with the
V810's flags) and `tests/mame.rs`, the differential against MAME's V810
core (`check/oracle/mame`).
