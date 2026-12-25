# V30MZ lifting templates from Sail

`src/lift/generated/v30mz.rs` in `cpus/x86/v30mz` holds one Rust function per
opcode byte (the seven prefix bytes have none: the decoder takes them and
gives what they leave to the opcode's template) and per interrupt entry
(256), generated from the Sail model in `cpus/x86/v30mz/sail`: the 16-bit
x86 base `x86-16.sail` with the V30MZ overlay `v30mz.sail` loaded on it
(our own work, MIT, with ares' ISC notice for the parts ported from its
V30MZ core) by this crate on the shared Sail frontend `core/sail`. Neither
the generator nor Sail is needed to build.

The functions declared in `x86-16.sail` with `val` and no body are the
cut line (`src/cut.rs`): the registers through `St` (also by number), the
segment the override prefix names, the instruction's own bytes (known at
lift time), memory and port reads and writes of a byte at their clock, the
instruction's total, branches, the decisions whose taken path makes bus
accesses, a repeat's branch back, and the per-CPU layer's wait. Their
lift-time side is `cpus/x86/v30mz/src/lift/rt.rs`. In an interrupt entry
PC is the return IP, read from the `ret` slot.

## Variants

One base serves every 16-bit x86 CPU (8086, 80186, V30, V30MZ, 286,
386-16), so a CPU is a variant: the base `sail/x86-16.sail`, a list of
overlay files loaded over it in order, and a member of the base's
`Variant` enum.

- `x86-16.sail` declares `enum Variant` (new members go at the end) and
  the cut function `variant()`, which the generator fixes to the variant it
  runs for: a base clause tests it at lift time (`Has186()` gates the
  80186 forms), so no run-time code depends on it.
- The base keeps the 8086/80186 behaviour; every place a CPU departs from
  it is a profile function of the base (`RegAddr`, `IntFlags`,
  `PSW_read`/`PSW_write`, `ShiftSix`, `Grp3One`, `Grp4Byte`, `Grp4Seven`,
  `MulFlags`, `DaaV`, `AaaFlags`) or a decode clause, and the cycle table
  is the base's `Cost_*` lets (0 there).
- An overlay (`Model::load_overlay`) replaces those functions and lets by
  name, adds registers and functions, and puts its `function clause
  __DecodeBase` clauses before the base's, so they win: `v30mz.sail`
  turns the 80186 invalid-opcode traps into no-ops, the ESC opcodes into
  two-byte no-ops and FE into FF's forms, and gives ares' cycle table. A V30
  overlay (`v30.sail`) adds the NEC forms the same way; a crate for 286 and
  386-16 code (`cpus/x86/x16`) loads the base with its own overlays and
  its own cut line.
- `gen --variant NAME SAIL_LIB BASE OVERLAY...` writes one file per variant
  (`src/lift/generated/v30mz.rs`), and `census.tsv` counts the templates of
  that variant.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/x86/v30mz/gen/regen.sh "$DIR/lib"

`try` prints the templates of named opcodes (`a4`, `f7`, `irq08`) or why
one fails:

    relift-cpu-x86-v30mz-gen try --variant v30mz "$DIR/lib" \
        cpus/x86/v30mz/sail/x86-16.sail cpus/x86/v30mz/sail/v30mz.sail f7 irq08
