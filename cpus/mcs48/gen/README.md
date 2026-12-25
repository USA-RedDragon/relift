# MCS-48 lifting templates from Sail

`src/lift/generated.rs` in `cpus/mcs48` holds one Rust function per
defined opcode and per interrupt entry (external, timer), generated from
the Sail model in `cpus/mcs48/sail/mcs48.sail` (our own work, MIT, with
MAME's BSD-3-Clause notice for the parts ported from its MCS-48 core) by
this crate on the shared Sail frontend `core/sail`. Neither the generator
nor Sail is needed to build. An opcode that no decode clause takes has no
template.

The functions declared in `mcs48.sail` with `val` and no body are the cut
line (`src/cut.rs`): the registers through `St`, the instruction's own
bytes (known at lift time), bus reads and writes at their machine cycle,
the internal RAM size (`RamMask`), the instruction's total and branches.
Their lift-time side is `cpus/mcs48/src/lift/rt.rs`. In an interrupt
entry PC is the return address, read from the `pc` slot.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/mcs48/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`68`, `irq1`) or why one
fails:

    relift-cpu-mcs48-gen try "$DIR/lib" cpus/mcs48/sail/mcs48.sail 68 irq1
