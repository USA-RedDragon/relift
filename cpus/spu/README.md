# cpus/spu

The Cell Broadband Engine SPU frontend (`relift-cpu-spu`): a decoder and a
lifter to `relift-ir` for the PlayStation 3's Synergistic Processor Units.
The decode table and the lifting templates are generated from Sail by
`cpus/spu/gen`: `sail/spu.sail` and `sail/prelude.sail` are relift's own
model (MIT), written from IBM's Synergistic Processor Unit Instruction Set
Architecture, Version 1.2 (2007), since no Sail model of the SPU exists.
The generated files are committed and never edited by hand.

State: every instruction of SPU ISA 1.2 chapters 3 to 11 that the PS3's
Cell has (194 encodings), floating point included, with what the ISA
leaves to the implementation measured on a PS3, plus the five optional
double-precision compares it lacks (199 encodings in all). No guest uses the crate
yet.

| Class | Instructions |
|---|---|
| `ldst` | `lqd`, `lqx`, `lqa`, `lqr`, `stqd`, `stqx`, `stqa`, `stqr`, `cbd` to `cdx` |
| `const` | `il`, `ilh`, `ilhu`, `ila`, `iohl`, `fsmbi` |
| `int` | add, subtract, carry and borrow (with the extended forms), the multiplies, `clz`, `cntb`, `fsm*`, `gb*`, `avgb`, `absdb`, `sumb`, sign extensions, the logical instructions and their immediate forms, `orx` |
| `shift` | word and halfword shifts, rotates and rotate-and-mask (logical and algebraic), the quadword shifts and rotates by bits and bytes, `selb`, `shufb` |
| `cmp` | `ceq*`, `cgt*`, `clgt*` on bytes, halfwords and words, with their immediate forms |
| `branch` | `br`, `bra`, `brsl`, `brasl`, `bi`, `bisl`, `bisled`, `iret`, `brz`, `brnz`, `brhz`, `brhnz`, `biz`, `binz`, `bihz`, `bihnz` |
| `halt` | `heq`, `hgt`, `hlgt` and their immediate forms |
| `hint` | `hbr`, `hbra`, `hbrr` (no architected state) |
| `control` | `stop`, `stopd`, `nop`, `lnop`, `sync`, `dsync`, `mfspr`, `mtspr` |
| `channel` | `rdch`, `wrch`, `rchcnt` |
| `fp` | `fa`, `fs`, `fm`, `fma`, `fms`, `fnms`, `fceq`, `fcgt`, `fcmeq`, `fcmgt`, `csflt`, `cuflt`, `cflts`, `cfltu`, `frest`, `frsqest`, `fi`, `dfa`, `dfs`, `dfm`, `dfma`, `dfms`, `dfnms`, `dfnma`, `frds`, `fesd`, `fscrrd`, `fscrwr` |

Floating point (`sail/fp.sail`, `src/fpcore.rs`). Single precision is the
ISA's extended-range arithmetic (section 9.1): a denormal operand is
zero, exponent 255 is an ordinary number, the exact result is truncated
once, a result above Smax saturates to Smax and one below Smin becomes
+0, with the OVF, UNF and DIFF flags of each slot in FPSCR. The pure
intrinsic `spu.pure_fext` computes one slot of it.

What the ISA leaves to the implementation is the PS3's, measured by the
probe in `tests/probe` on a console (Rebug 4.81.2 REX):

- `frest` and `frsqest` look up 32- and 64-entry tables on the top five
  fraction bits (and the exponent's parity for `frsqest`); the exponent is
  `253 - e` and `190 - ceil(e / 2)`, 255 with DBZ for a zero exponent.
- `fi` evaluates the ISA's formula (page 219) and truncates.
- Double precision (`spu.pure_fdbl`) is IEEE 754 in each slot's rounding
  mode, but a denormal operand is read as a zero of its sign and sets
  DENORM, and every NaN result is the default QNaN, an input NaN setting
  NAN (the choices page 198 allows). `dfnms` and `dfnma` negate any result
  that is not a NaN.

A second probe (`tests/probe2`, replayed by `tests/console.rs`) measured
what the first left open:

- `fi` with an estimate exponent of 0 or 1: a zero exponent makes the
  estimate zero (result +0); a result exponent that drops to 0
  underflows to +0 with UNF and DIFF.
- The conversions at the I8 values the ISA calls undefined compute the
  same formula with the scale `bias - I8` as a signed number; `cflts` and
  `cfltu` saturate once the exponent field plus the scale reaches 158
  (159), a zero operand included. One corner stays unmeasured and leaves
  through `FP_UNKNOWN`: an exponent field plus scale past 413 for
  `cflts`, 414 for a positive `cfltu` operand, where the console gives
  values the probe's three operands there do not determine.
- `dfceq`, `dfcmeq`, `dfcgt`, `dfcmgt` and `dftsv` (pages 226 to 230,
  optional in ISA 1.2) stop the PS3's SPU at the instruction: they decode
  and lift to the guard `INVALID`, the SPU stopping there.

Local store addresses are IR addresses from 0 to 256 KiB (`LS_SIZE`): the
model masks every address by LSLR and aligns it to 16 bytes, so a lifted
access never leaves the store, and the runtime runs SPU code with the
thread's local store as its memory.

What the runtime gives the lifted code (`lift/mod.rs`):

- exits: a branch's target (constant, computed, or under a condition);
  `brsl`, `brasl` and `bisl` are calls, `bi` through r0 (the ABI's link
  register) is a return;
- `stop` and `stopd` end the block with the trap `STOP | signal` after
  the instruction (`stopd`'s signal is `STOPD`); a halt whose condition
  holds is the guard `HALT` at the instruction; an instruction the Cell
  lacks is the guard `INVALID`, one whose result is unmeasured
  `FP_UNKNOWN`;
- channels through the intrinsics `spu.rdch`, `spu.wrch` and
  `spu.rchcnt`, which may wait; `bisled`'s external condition through
  `spu.ext_cond`; an indirect branch's E or D bit through
  `spu.set_interrupts`; `iret` returns to the slot `srr0`.

Where the ISA leaves a choice, the model says so in `control.sail`: an
indirect branch with E and D both set is reserved, so its encoding is
undefined; `mfspr` gives zero and `mtspr` does nothing, since the Cell
BE's SPU defines no special-purpose registers.

```sh
cargo test -p relift-cpu-spu
```

Tests, run on the IR interpreter:

- `tests/kat.rs`: the cases the ISA states outright (the generate-controls
  masks of Appendix B, `shufb`'s constant selectors, the constant-formation
  and form-select-mask results, the address masking of every load and
  store form; branch targets, links, LSLR wrap and exit kinds; halts,
  stops and their signals; the channel calls); and every register
  instruction (116 encodings) against a reference written in the test
  from the ISA's register transfer language, independently of the model,
  over 400 random and edge-case operand sets each.
- `tests/fp.rs`: the floating-point instructions against a reference in
  `f64` written from section 9.1 (exact products, two-sum additions, then
  the ISA's truncation, saturation and flush), 4,000 random and
  edge-case operand sets per instruction in each of its four slots; the
  cases the ISA states outright (truncation, Smax saturation, exponent
  255 as a number, denormals as zero, +0 results); per-slot sticky
  flags and the FPSCR moves; the compares in extended range; the
  conversions at every defined scale; `FP_UNKNOWN` for the estimates
  and undefined scales.
- `tests/console.rs`: every record the probe gave on the console (22,246
  records: 65,568 estimate slots, 16,384 interpolations, 1,536 double
  operations in four rounding modes with their flags, `frds`, `fesd`, and
  `cflts`/`cfltu` at 46 scales), replayed through the lifted instructions;
  every result word and flag must match. The records are kept exactly in
  `tests/console/fp_probe.bin.zst` (158 KiB, packed by
  `tests/console/pack.py`).
- `tests/program.rs`: the end-to-end check. `tests/prog/kat.c`, integer
  work (byte, halfword and word loads and stores, multiplies, shifts and
  rotates, 64-bit carries, compares and branches, recursion, a switch),
  is compiled for the SPU by `tests/prog/build.sh` with the PS3
  toolchain's `spu-gcc` (`PS3DEV`, GCC 16.1.0, `-O2`) into
  `tests/prog/kat.elf` (committed, 7 KiB), and lifted one instruction at a
  time from `_start` to its `stop`: about 78,000 instructions over 70
  distinct mnemonics. Its 21 result words must equal
  `tests/prog/expected.txt`, which `build.sh` writes from the same C
  compiled for the host. That is a valid oracle only because the program
  is integer, bit and shuffle work with no floating point (the SPU's
  single precision is not IEEE); floating-point known answers come from
  the ISA's rules instead.

No SPU hardware is available, so no result here is checked on a console.