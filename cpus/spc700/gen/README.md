# SPC700 lifting templates from Sail

`src/lift/generated.rs` in `cpus/spc700` holds one Rust function per
opcode (256), generated from the Sail model in
`cpus/spc700/sail/spc700.sail` (our own work, MIT) by this crate on the
shared Sail frontend `core/sail`. A template that two opcodes share is
written once and the table points both at it. Neither the generator nor
Sail is needed to build.

The functions declared in `spc700.sail` with `val` and no body are the cut
line (`src/cut.rs`): the registers through `St`, the instruction's own
bytes (known at lift time), the dummy read of the byte after a one-byte
opcode, memory reads and writes, internal cycles, branches, and SLEEP and
STOP. Their lift-time side is `cpus/spc700/src/lift/rt.rs`.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/spc700/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`cf`) or why one fails:

    relift-cpu-spc700-gen try "$DIR/lib" cpus/spc700/sail/spc700.sail cf 9e
