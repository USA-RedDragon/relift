# relift-cpu-sh

The Hitachi SuperH frontend: the decode table and lifting templates
generated from our own Sail model of the SH-2 (SH7604), `sail/sh2.sail`
(MIT), by `gen` (see `gen/README.md`). One table serves every `Variant`;
the SH-4 adds its encodings with an overlay model.

Registers (`src/regs.rs`): R0 to R15, the SR fields T, S, Q, M and IMASK
as slots of their own, GBR, VBR, MACH, MACL, PR, and the entry blocks'
return address (`ret`) and interrupt level (`level`). A later variant
appends its slots after the SH-2's.

Lifting (`src/lift`): a block is one instruction, or a delayed branch and
its delay slot (4 bytes, the slot's template run inline). An illegal word
lifts to the illegal instruction exception (vector 4), an illegal or
branching slot to the slot illegal one (vector 6). Entry blocks at
`entry(kind, vector)` run exception processing for the runtime. Data and
instruction words are in the variant's byte order (`Variant::endian`, or
`Options::endian`); the model itself has none.

Tests: `tests/census.rs` (all 65536 words: 53752 legal, the manual's 142
codes exactly) and `tests/lift.rs` (every word lifts and verifies alone and
in a delay slot; every encoding's state, memory, cycles and exit on the IR
interpreter; DIV1, MAC.W and MAC.L against reference models).
