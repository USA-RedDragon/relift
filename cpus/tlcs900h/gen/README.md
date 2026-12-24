# TLCS-900/H lifting templates from Sail

`src/lift/generated.rs` in `cpus/tlcs900h` holds one Rust function per
defined opcode of every page (base, source memory of 1, 2 and 4 bytes,
register of 1, 2 and 4 bytes, destination memory), per addressing mode of a
memory page's first byte and per interrupt entry (64), generated from the
Sail model in `cpus/tlcs900h/sail/tlcs900h.sail` (our own work, MIT, with
ares' ISC notice for the parts ported from its TLCS-900/H core) by this
crate on the shared Sail frontend `core/sail`. Neither the generator nor
Sail is needed to build. An opcode that no decode clause takes, or whose
template never finishes because the model calls it undefined for the page's
operand size, has no template.

The functions declared in `tlcs900h.sail` with `val` and no body are the cut
line (`src/cut.rs`): the registers through `St` (also by number, for the
register codes and banks), the instruction's own bytes (known at lift
time), memory reads and writes of 1, 2 or 4 bytes at their clock, the
instruction's total, branches, the condition of a conditional `CALL` or
`RET`, the per-CPU layer's wait, and the hand-over from an addressing
mode's template to the opcode's (`ModeSet` and the `Mode*` reads). Their
lift-time side is `cpus/tlcs900h/src/lift/rt.rs`. In an interrupt entry PC
is the return address, read from the `ret` slot.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/tlcs900h/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`1a`, `srcb20`, `regwc8`,
`dstd8`, `irq10`, `modec3`) or why one fails:

    relift-cpu-tlcs900h-gen try "$DIR/lib" cpus/tlcs900h/sail/tlcs900h.sail srcb11 modec3
