# CP1610 lifting templates from Sail

`src/lift/generated.rs` in `cpus/cp1610` holds one Rust function per decle
(1023: every 10-bit word but 0x004), per external reference read after SDBD
(384: decles 0x280 to 0x3FF), per jump form (16, by the second word's bits
9, 8, 1 and 0) and per entry (2: the interrupt sequence and reset),
generated from the Sail model in `cpus/cp1610/sail/cp1610.sail` (our own
work, MIT) by this crate on the shared Sail frontend `core/sail`. Neither
the generator nor Sail is needed to build.

The functions declared in `cp1610.sail` with `val` and no body are the cut
line (`src/cut.rs`): the registers through `St`, the instruction's own
words (known at lift time), memory reads and writes at their cycle, the
total, branches, SDBD's prefix exit, the fact that an interrupt may not
follow, and the HALT, TCI, PCIT and BEXT pins. Their lift-time side is
`cpus/cp1610/src/lift/rt.rs`. In the interrupt entry PC is the return
address, read from the `pc` slot.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/cp1610/gen/regen.sh "$DIR/lib"

`try` prints the templates of named forms (`2c1`, `d2c1`, `j3`, `irq0`) or
why one fails:

    relift-cpu-cp1610-gen try "$DIR/lib" cpus/cp1610/sail/cp1610.sail 2c1 j3
