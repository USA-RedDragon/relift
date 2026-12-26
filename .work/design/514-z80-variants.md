# 514: Z80 variants in cpus/z80 (R800, eZ80)

Owner: lane v000-coleco514 (shared base and the variant mechanism). The TI
calculator lane (v000-ticalc568) adds eZ80 through it and sends its variant
hunk for review through the parent. Rule: "CPU is always a sail model", so a
variant is Sail, not hand-written Rust.

## Today
- One model, `sail/z80.sail` (1,677 lines): the cut line `val`s, the
  `execute_*` functions, and scattered decode functions `__DecodeZ80`,
  `__DecodeZ80_CB`, `__DecodeZ80_ED` (DD/FD/DDCB/FDCB derive from them with
  IX/IY substituted), `__Z80_Accept` (interrupt entries), `__Z80_Lone`.
- `gen` (relift-cpu-z80-gen) evaluates every clause on the shared Sail
  frontend `core/sail` and writes `src/lift/generated.rs` (one function per
  template, 1,786 templates) and the data tables (`gen/src/tables.rs`).
- `decode(bytes) -> (Group, u8)`; the lifter picks a template by
  `(Group, opcode)`. `Options` carries `map`, `sync`, `live_operands`,
  `m1_extra` (the MSX M1 wait, cost model only).
- Proofs: SingleStepTests z80 v1 1,604,000/1,604,000; ZEXDOC/ZEXALL 67/67;
  the template census (`census.tsv`, `tests/census.rs`).

## Mechanism
1. `enum Variant { Z80, R800, Ez80 }` in `src/decode.rs`, `Options::variant`
   (default `Z80`). The default path is byte-identical: the existing
   generated.rs, tables and census stay as they are, and every existing
   test pins it.
2. Sail: one base model plus one overlay file per variant,
   `sail/r800.sail` and `sail/ez80.sail`, loaded after `z80.sail`. An
   overlay may (a) add clauses for opcodes the base leaves as the
   undefined-ED no-op, (b) replace a clause (an overlay clause for the same
   pattern wins: the generator takes the last clause per pattern for that
   variant), and (c) define the variant's timing functions. The base model
   gets timing hooks where the variants differ: `val TStates : (Kind, int) ->
   int`-style cut-line functions, or variant-specific `execute_*` bodies for
   the few instructions whose bus order changes. No `if variant == ...` in
   the base.
3. Generator: `gen --variant r800` writes `src/lift/generated_r800.rs` and
   its table, holding only the templates that differ from the base (opcode
   list in `census_r800.tsv`). The lifter looks up `(variant, group,
   opcode)` in the variant table first, then the base. Decode stays shared
   unless a variant changes instruction length or prefixes: eZ80 does (the
   ADL-mode suffixes .SIS/.LIS/.SIL/.LIL as prefixes 0x40/0x49/0x52/0x5B,
   24-bit immediates in ADL mode), so `decode(bytes, variant, mode)` gets a
   mode argument, default Z80 behaviour unchanged.
4. Registers and width: the base `St` keeps 16-bit regs. eZ80 needs 24-bit
   HL/BC/DE/IX/IY/SP/PC and MB, and ADL as a lift-time mode (a code unit is
   lifted in one mode; a mode switch is a block edge, like ARM/Thumb in
   cpus/a32). That is the eZ80 lane's overlay to write, on the hooks this
   patch adds: register width as a `St` parameter, and mode as a field of
   the block key.
5. Cost model: per-variant T-state tables from the overlay. R800 charges
   per byte fetched with a page-break penalty (DRAM), not Z80 T-states; its
   I/O and VDP waits are machine settings like `m1_extra`.

## R800 (this lane)
- New: `MULUB A,r` (ED C1/C9/D1/D9/E1/E9/F1/F9 pattern, the documented r set) and
  `MULUW HL,rr` (ED C3/F3). Flags per the R800 documentation.
- Different: timings (above). Undocumented-flag behaviour: no public
  per-instruction test suite like SST for the R800, so the proof is our own
  vectors against openMSX's R800 core, run as an unmodified binary on a
  synthetic boot ROM, with the numbers baked into tests.

## eZ80 lane's requests (review of this doc, 2026-12-25) and decisions
All seven go in, as plain Sail functions in the base whose base bodies are the
identity / today's behaviour, so the generator's evaluator folds them and the
Z80 output stays byte-identical (a test diffs generated.rs, tables and census
against the committed files):
1. `MemAddr : bits(16) -> addr` on every memory access, operand fetch and PC
   fetch (base: zero-extend). eZ80 Z80 mode: {MB, a16}.
2. `PushW` / `PopW` for every push and pop (CALL, RST, RET*, PUSH, POP,
   interrupt entries); the overlay chooses SPS/SPL and mixed-mode extra bytes.
3. Decode mode: `decode(bytes, variant, mode)` returns the effective
   `(data_long, imm_long)` and the prefix length; templates keyed by
   `(variant, mode, group, opcode)`. Z80/R800 have one mode.
4. Overlay clauses directly on the DD/FD/DDCB/FDCB pages and for the lone
   prefix: an explicit overlay clause on a prefixed page wins over the clause
   derived from the base page.
5. Block key `(pc, mode)`: the lifter's block key and runtime/cpus/z80's code
   map look up by (pc, mode); mode is 0 on every existing guest (SMS, CV, MSX,
   Genesis/Neo Geo/NGP Z80s), so their keys and lookups are unchanged.
6. `WriteRP(rp, value, width)` for register-pair writes (base: 16-bit); I as a
   width-parameterised register.
7. Per-opcode overlay clauses replace the base ED undefined default (the base's
   catch-all loses to any specific overlay clause).

## eZ80 registers (decided 2026-12-25 with the eZ80 lane)
Option (a): separate upper-byte registers, declared by the overlay (ez80.sail),
not the base; gen loads overlay `register` declarations as St fields
(lower-case names) so the base St and Z80/R800 templates are untouched.
Names: BCU, DEU, HLU, IXU, IYU, PCU : bits(8); SPL : bits(24) (SPS = base SP);
MB : bits(8); ADL, MADL : bits(1). Extra base hooks with folding base bodies:
FetchAddr(pc) -> addr, NextPC(pc, n) -> pc, ImmW(width) (base ImmW(16) = Imm16),
alongside MemAddr, PushW(v, width), PopW(width), WriteRP(rp, v, width), I by width.

## Patch order
1. Variant mechanism only: `Variant`, `Options::variant`, the overlay
   loading and last-clause-wins in gen, the variant table lookup, the decode
   mode argument, an empty R800 overlay, and a test that the default variant
   yields byte-identical generated.rs, tables and census. SST and ZEXDOC stay
   green. No behaviour change, so the eZ80 lane can start on it.
2. R800 overlay (MULUB/MULUW + timing) with tests.
3. eZ80 overlay (ticalc lane), reviewed here.
