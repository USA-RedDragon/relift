# S1C88 lifting templates from Sail

`src/lift/generated.rs` in `cpus/s1c88` holds one Rust function per
defined opcode of every page (base 252, 0xCE 222, 0xCF 134) and per
exception entry (128), generated from the Sail model in
`cpus/s1c88/sail/s1c88.sail` (our own work, MIT, with MAME's BSD-3-Clause
notice for the opcode map ported from its minx core) by this crate on the
shared Sail frontend `core/sail`. Neither the generator nor Sail is needed
to build. An opcode that no decode clause takes, or whose template never
finishes because the model calls it undefined, has no template.

The functions declared in `s1c88.sail` with `val` and no body are the cut
line (`src/cut.rs`): the registers through `St`, the instruction's own
bytes (known at lift time), byte reads and writes at their clock, the
instruction's total, branches to logical addresses, the condition of a
conditional call or of DIV's zero divide, and the per-CPU layer's HALT and
SLP. Their lift-time side is `cpus/s1c88/src/lift/rt.rs`. In an exception
entry PC is the return address, read from the `ret` slot.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/s1c88/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`40`, `ced9`, `cf6e`, `irq3`)
or why one fails:

    relift-cpu-s1c88-gen try "$DIR/lib" cpus/s1c88/sail/s1c88.sail ced9 irq3
