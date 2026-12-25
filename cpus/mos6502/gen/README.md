# 6502 lifting templates from Sail

`src/lift/generated.rs` in `cpus/mos6502` holds one Rust function per opcode
(256) and per interrupt entry (3: IRQ, NMI, RESET; on the HuC6280 5, with
TIMER and IRQ2) of each template set (NMOS, 65SC02 and Synertek, Rockwell,
WDC, HuC6280; a template that sets share written once),
generated from the Sail
model in `cpus/mos6502/sail/mos6502.sail` (our own work, MIT) by this crate
on the shared Sail frontend `core/sail`. Neither the generator nor Sail is
needed to build.

The functions declared in `mos6502.sail` with `val` and no body are the cut
line (`src/cut.rs`): the registers through `St`, the instruction's own
bytes (known at lift time), the byte of JSR that its pushes may overwrite
(read when it runs), memory reads and writes at their cycle (the HuC6280's
at a physical address), the total, branches, the decision a template's bus
cycles depend on, a loop (the HuC6280 block transfers), and JAM. Their
lift-time side is `cpus/mos6502/src/lift/rt.rs`. In an interrupt entry PC
is the return address, read from the `pc` slot.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/mos6502/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`7d`, `irq0`) of a set (`nmos`,
`sc02`, `rockwell`, `wdc`, `huc`) or why one
fails:

    relift-cpu-mos6502-gen try "$DIR/lib" cpus/mos6502/sail/mos6502.sail wdc 7d irq2
