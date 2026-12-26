# Z80 lifting templates from Sail

`src/lift/generated.rs` in `cpus/z80` holds one Rust function per opcode of
every page (base 252, CB 256, ED 256, DD 252, FD 252, DDCB 256, FDCB 256),
per interrupt entry (4) and for a lone DD/FD prefix (2), generated from the
Sail model in `cpus/z80/sail/z80.sail` (our own work, MIT, with ares' ISC
notice for the parts ported from its Z80 core) by this crate on the shared
Sail frontend `core/sail`. Neither the generator nor Sail is needed to build.

The functions declared in `z80.sail` with `val` and no body are the cut line
(`src/cut.rs`): the registers through `St`, the instruction's own bytes
(known at lift time), memory and port reads and writes at the T-state of
their machine cycle, the instruction's total, branches, the condition of a
conditional `CALL` or `RET`, and the per-CPU layer's wait. Their lift-time
side is `cpus/z80/src/lift/rt.rs`. In an interrupt entry PC is the return
address, read from the `ret` slot.

Every template that reads an operand byte is generated a second time as
its live form (the name with an `L` suffix, listed by `template_live`):
there each `MemFetch` the template reads becomes `st.operand`, a memory
read in the fetch's machine cycle when the instruction runs.

Regenerate from the repository root, with the Sail library that
`cpus/arm64/gen/fetch-sail.sh` downloads:

    cpus/arm64/gen/fetch-sail.sh "$DIR"
    cpus/z80/gen/regen.sh "$DIR/lib"

## Variants

A Z80 variant (`Variant` in `src/decode.rs`: Z80, R800, eZ80) is the base
model plus an overlay, `cpus/z80/sail/NAME.sail`, loaded after it. The base
model calls hooks whose bodies are the Z80's and fold away, so the base
templates do not change; an overlay redefines them:

    type addr = bits(16)
    type word = bits(16)
    val MemAddr : bits(16) -> addr
    val FetchAddr : word -> addr
    val NextPC : (word, int) -> word
    val ImmW : (int, int) -> word
    val PushW : (word, int, int) -> unit
    val PopW : (int, int) -> word
    val PushRet : (int, int) -> unit
    val PushRetVec : (bits(8), int, int) -> word
    val WriteRP : (bits(2), word, int) -> unit
    val ReadI : int -> bits(8)
    val WriteI : (bits(8), int) -> unit

`addr` is the bus address type of `MemAddr`, `FetchAddr` and the cut
line's `MemFetch`, `MemRead` and `MemWrite`; an overlay with wider addresses
(the eZ80's 24 bits) redefines `type addr` and those `val`s. `word` is the
type of register pairs, immediates, pushed and popped values, effective
addresses and branch targets (`RP_read`, `RP2_read`, `RP2_write`,
`HLX_read`, `HLX_write`, `EA`, `Step16`, `BranchTo` and the hooks); an
overlay with 24-bit pairs redefines it and the functions that slice it. `MemAddr` gives
the bus address of every data access (stack and interrupt
vector included), `FetchAddr` that of every opcode and operand byte,
`NextPC(pc, n)` the address `n` bytes after `pc`, `ImmW(width, t)` an
immediate (every 16-bit immediate is `ImmW(16, t)`), `PushW(v, width, t)`
and `PopW(width, t)` every push and pop (instructions and interrupt
entries, `t` the T-state of the first access; an interrupt entry pushes
its return address with `PushRet(width, t)`, which reads PC after the stack
addresses as the Z80 does, and an IM 2 entry with `PushRetVec(bus, width,
t)`, which also gives the vector address), `WriteRP(rp, v, width)` every
register-pair write, `ReadI(width)` and `WriteI(v, width)` the I register.

An overlay clause wins over the base clause for the same opcodes, the ED
page's undefined catch-all included; clauses of `__DecodeZ80_DD`,
`__DecodeZ80_FD`, `__DecodeZ80_DDCB` and `__DecodeZ80_FDCB` win over the
clause those pages take from the base or CB page; a redefined function
replaces the base one; a `register` adds a guest register, a slot after the
base slots named after it in lower case (`regs_of(variant)`).

`regen.sh` also writes `src/lift/generated_NAME.rs` for each variant: only
the templates that differ from the base, which the lifter looks up first
(`Options::variant`); `census_NAME.tsv` lists them.

`try` prints the templates of named opcodes (`3c`, `cb7e`, `edb0`, `dd34`,
`ddcb06`, `irq2`, `lonedd`) or why one fails:

    relift-cpu-z80-gen try "$DIR/lib" cpus/z80/sail/z80.sail edb0 irq2
    relift-cpu-z80-gen try "$DIR/lib" cpus/z80/sail/z80.sail --variant r800 edc1

The tests of the generator need the library: `RELIFT_SAIL_LIB="$DIR/lib"
cargo test -p relift-cpu-z80-gen` (they skip without it).
