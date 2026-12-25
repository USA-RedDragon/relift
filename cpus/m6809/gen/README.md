# 6809 lifting templates from Sail

`src/lift/generated.rs` in `cpus/m6809` holds one Rust function per opcode
of page 0 (all but the prefixes 0x10 and 0x11), page 2 and page 3, and
one per interrupt entry (325 in all), generated from the Sail model in
`cpus/m6809/sail/m6809.sail` (our own work, MIT) by this crate on the shared
Sail frontend `core/sail`. Neither the generator nor Sail is needed to build.

The functions declared in `m6809.sail` with `val` and no body are the cut
line (`src/cut.rs`): the registers through `St`, the instruction's own
bytes (known at lift time), memory reads and writes, idle cycles, branches
and the decision a template's bus cycles depend on. Their lift-time side is
`cpus/m6809/src/lift/rt.rs`.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/m6809/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`a6`) or why one fails:

    relift-cpu-m6809-gen try "$DIR/lib" cpus/m6809/sail/m6809.sail a6 3b
