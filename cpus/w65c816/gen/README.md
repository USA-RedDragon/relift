# 65C816 lifting templates from Sail

`src/lift/generated.rs` in `cpus/w65c816` holds one Rust function per opcode
(256) and per interrupt entry (4: IRQ, NMI, ABORT, RESET) in each of the
five template sets (emulation mode, and native mode with each width of M
and X), generated from the Sail model in `cpus/w65c816/sail/w65c816.sail`
(our own work, MIT) by this crate on the shared Sail frontend `core/sail`.
A template that comes out the same in two sets is written once and the
table points both at it. Neither the generator nor Sail is needed to
build.

The model's `ModeE`, `ModeM` and `ModeX` are lift-time values fixed per
template set, as `Page` is in the Z80 model. The functions declared in
`w65c816.sail` with `val` and no body are the cut line (`src/cut.rs`): the
registers through `St`, the instruction's own bytes (known at lift time),
memory reads and writes with the kind of their cycle, the internal
cycles with the address on the bus, branches, and WAI and STP. Their
lift-time side is `cpus/w65c816/src/lift/rt.rs`. In an interrupt entry
PC is the return address, read from the `pc` slot.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/w65c816/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`N10:7d`, `E:irq3`) or why
one fails:

    relift-cpu-w65c816-gen try "$DIR/lib" cpus/w65c816/sail/w65c816.sail N10:7d E:irq3
