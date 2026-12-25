# F8 lifting templates from Sail

`src/lift/generated.rs` in `cpus/f8` holds one Rust function per defined
opcode and one for the interrupt entry, generated from the Sail model in
`cpus/f8/sail/f8.sail` (our own work, MIT, with MAME's BSD-3-Clause
notice for the parts ported from its F8 core) by this crate on the shared
Sail frontend `core/sail`. Neither the generator nor Sail is needed to
build. An opcode that no decode clause takes has no template.

The functions declared in `f8.sail` with `val` and no body are the cut
line (`src/cut.rs`): the registers through `St`, the instruction's own
bytes (known at lift time), bus reads and writes at their clock, the
instruction's total and branches. Their lift-time side is
`cpus/f8/src/lift/rt.rs`. In the interrupt entry PC is the return
address, read from the `pc` slot.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/f8/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`28`, `irq0`) or why one
fails:

    relift-cpu-f8-gen try "$DIR/lib" cpus/f8/sail/f8.sail 28 irq0
