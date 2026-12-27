# cpus/mips

The MIPS frontends (`relift-cpu-mips`): a decoder and a lifter to
`relift-ir` for each MIPS CPU relift supports, one profile per CPU. The
decode tables and the lifting templates are generated from the MIPS part of
sail-cheri-mips plus one overlay per profile (`gen/README.md`). The
generated files are committed and never edited by hand.

| Profile | CPU | Overlay | State |
|---|---|---|---|
| `vr4300` | Nintendo 64 CPU: MIPS III, 64-bit registers, FPU, TLB | `gen/vr4300.sail` | complete |
| `r5900` | PlayStation 2 CPU (Emotion Engine core): MIPS III with 128-bit registers, two multiply pipelines, SA and the MMI | `gen/r5900.sail`, `gen/r5900-mmi.sail`, `gen/r5900-fpu.sail`, `gen/vu.sail` | lifts the integer, MMI, FPU and VU0 macro-mode instructions (checked against a console's results, `tests/r5900_fpu.rs`, `tests/r5900_vu0.rs`); loads, stores, branches, COP0 and VU micro mode next (`.work/design/ps2-ee.md`) |
| `allegrex` | PlayStation Portable CPU: MIPS32, 32-bit registers, no load delay, likely branches, LL/SC, CLZ/CLO, MIN/MAX, MADD family, ROTR, SEB/SEH/WSBH/WSBW/BITREV, EXT/INS, HALT, MFIC/MTIC; single-precision FPU (COP1), no double and no 64-bit moves; VFPU (COP2) | `gen/allegrex.sail`, `gen/allegrex-fpu.sail`, `gen/vfpu.sail`, `gen/vfpu-b.sail` | lifts the integer, load and store, branch, system and cop1 classes; SYSCALL, CACHE, COP0 and the interrupt controller leave through intrinsics (`tests/allegrex.rs`); the FPU is IEEE single precision with the console's rounding, flush-to-zero, NaN and FCR31 rules (`tests/allegrex_fpu.rs`); the VFPU's registers, prefixes, loads and stores, moves, VCMP and its branches and plain arithmetic lift (`tests/allegrex_vfpu.rs`), and so do the transcendentals, conversions and packing, sorts, matrix operations, VROT and VRND (`tests/allegrex_vfpu_b.rs`); VSBN and VWBN are reserved |
| `r3000a` | PlayStation CPU: MIPS I, 32-bit registers, load delay slots, no FPU, no TLB, GTE as COP2 | `gen/r3000a.sail`, `gen/gte.sail` | lifts every MIPS I instruction and the GTE; the 1150 ps1-tests GTE answers pass; no runtime layer yet |
| `mips32r2` | MIPS32r2 user mode, 32-bit GPRs and addresses | `gen/mips32r2.sail` | ADDIU, LUI, BNE, SYSCALL; SLL, SRL, SRA, SLLV, SRLV, SRAV, ROTR, ROTRV; MOVN, MOVZ; LB, LBU, LH, LHU, LW, SB, SH, SW; LWL, LWR, SWL, SWR |
| `mips64r2` | MIPS64r2 user mode, 64-bit GPRs with 32-bit or 64-bit addresses | `gen/mips64r2.sail` | ADDIU, DADDIU, LUI, SLL, DSLL, DSLL32, DSRL32, BNE, LW, LD, SYSCALL |

The `mips64r2` startup profile uses the same untimed branch/delay driver as
`mips32r2`. Instruction and data endianness are explicit. GPRs remain 64-bit
with either address width; LW and 32-bit arithmetic sign-extend their word
results. Misaligned LW and LD stop with `lift::ADDRESS_ERROR_LOAD` and add
`lift::IN_DELAY` in a slot. SYSCALL is IR trap zero; branch or SYSCALL in a
slot, and instruction words outside the startup slice, are lift errors.

The `mips32r2` profile takes an explicit byte order for instruction fetch
and data transfers. It uses plain 32-bit virtual addresses, emits no cycle
ticks, and shares the branch/delay-slot driver without a load delay.
`lift::SYSCALL` is a resumable IR trap. Unaligned halfword and word accesses
raise `lift::ADDRESS_ERROR_LOAD` or `lift::ADDRESS_ERROR_STORE`, with
`lift::IN_DELAY` set in a delay slot. A branch or SYSCALL in a delay slot
is a named lift stop. LWL and LWR merge only the selected register bytes;
SWL and SWR write only the selected memory bytes, without reading memory.

The profile also lifts `MULT`, `MULTU`, `DIV`, `DIVU`, `MFHI`, `MFLO`,
`MTHI`, and `MTLO`. HI and LO are 32-bit register slots 32 and 33; the GPR
slots are unchanged. For signed overflow Sail's truncated quotient is
`0x80000000` with zero remainder. A zero divisor has no defined result in
the pinned Sail clauses: this profile stops with `lift::DIVISION_BY_ZERO`
(with `lift::IN_DELAY` in a delay slot) without writing HI or LO.

The `RDHWR` specialization lifts only selector 29 (`CP0UserLocal`), the
user-enabled branch of the pinned Sail `RDHWR` clause. The userspace
profile has no kernel/CU0 state or cycle-counter model. Other selectors
stop by name. Linux o32 `set_thread_area` supplies the 32-bit value.

```sh
cargo test -p relift-cpu-mips
```

State: `relift-n64-analyze` runs the VR4300's lifted IR for code discovery;
no guest crate emits it yet. The VR4300 has a runtime CPU layer
(`runtime/cpus/mips`), the R3000A has none, and the lifted-versus-oracle
check covers the VR4300 only (`relift-check mips`).

## Layout

```
src/
  lib.rs              re-exports vr4300::{decode, lift, regs} at the crate root
  common/             shared by every profile, hand-written
    rt.rs             Core: pending register writes, delay-slot and branch
                      state, guards and the static exception, memory as I/O
    lift.rs           Profile trait and the block driver: one instruction,
                      or a branch with its delay slot, each with its tick,
                      then the exit
  vr4300/, r3000a/, allegrex/    one module per profile
    regs.rs           the register file (slot order, names the cut checks)
    decode/           generated.rs (the table) and mod.rs (Encoding, decode)
    lift/
      generated/      one file per template class, plus a hand-written mod.rs
      rt.rs           St: the profile's state over Core and the cut calls
      mod.rs          LiftError, Lifted, lift and the Profile impl
tests/
  lift.rs, ctx_layout.rs    VR4300
  allegrex.rs               the Allegrex integer known answers
  allegrex_fpu.rs           the Allegrex FPU known answers
  allegrex_vfpu.rs          the Allegrex VFPU (part A) known answers
  allegrex_vfpu_b.rs        the Allegrex VFPU (part B) known answers
  r3000a.rs                 the R3000A stub
  r5900.rs                  the R5900 integer and MMI known answers
  r5900_fpu.rs              the R5900 FPU against ps2autotests' console
                            results (data/ps2autotests)
  r5900_vu0.rs              VU0 macro mode against them, plus known answers
```

A profile owns everything that differs between CPUs: the register file and
its widths, the decode table, the templates, address translation, the
coprocessors and the effects the runtime owns. `common` owns what all MIPS
CPUs share: a branch or jump lifts together with its delay slot into one
block, exceptions and the slow paths leave the block through guards before
any effect, register writes stay pending until the instruction (and its
slot) cannot fault, and loads and stores are I/O accesses in the profile's
byte order. A new profile adds an overlay, an entry in `gen/src/profile.rs`
(mnemonic table, template classes, register file), its module here and its
line in `gen/regen.sh` and `scripts/ci/generated.sh`.

## Cycles

Each instruction ticks one issue cycle plus what the overlay's `mips_run`
gives the cut `MIPS_Cycles` for it (`cycles` and `fp_cycles` in
`gen/vr4300.sail`: the multiplier, the divider and the FPU, as ares counts
them). A template that ticks under a condition of its own does it at once
(`TickIf`); the rest is added to the instruction's tick, which is
conditional only in a likely branch's slot (an annulled slot takes no
cycle). The block driver puts a branch's tick after the block's last guard,
so the slot's accesses and calls see it and guards stay before effects.
The memory system's cycles are not in the templates: `St` calls the
intrinsic `mips_dcache` after every load and store, and the guest frontend
adds the instruction cache fetches and the bus waits (`docs/abi.md`, the
N64 section).

The VR4300 modules stay at the crate root (`relift_cpu_mips::lift`,
`decode`, `regs`), so code written before the split keeps working.

## Allegrex: checked against hardware, and open

Checked against the hardware results that pspautotests recorded (run
locally, never committed): the DIV and DIVU results for a zero divisor
(`cpu/cpu_alu/cpu_div`: HI keeps the dividend; DIV leaves 1 in LO for a
negative dividend and 0xFFFFFFFF otherwise, DIVU leaves 0xFFFF for a
dividend up to 0xFFFF and 0xFFFFFFFF above it), and LL/SC
(`cpu/lsu/llsc`: SC compares no address, SC leaves the link bit set,
only LL sets it and SYSCALL clears it). `tests/allegrex.rs` holds the
same answers.

Open:

- An interrupt between LL and SC clears the link bit on hardware; the
  runtime must clear `CP0LLBit` when it delivers one.
- COP0 beyond Status, Cause, EPC and BadVAddr goes to the runtime
  through `allegrex_sys_read` and `allegrex_sys_write` and is not modeled
  here.
- VSBN and VWBN decode as reserved, and so do VRNDI, VRNDF1 and VRNDF2
  with a nonzero vs field and VRNDS with a size.
- VCRSP writes every lane as if the D prefix had no write mask; the
  hardware's masked write is not modeled.
- Three `prefix_consume` lines still differ from the hardware: VDIV.Q
  with a D prefix pending (lane 1 comes out negative instead of 0),
  VCRSP.T with prefixes pending (lane z should be 0) and VFAD.Q under
  that test's S prefix (the hardware gives 0).

The VFPU's part A was checked against pspautotests' `cpu/vfpu` results
the same way (lane-local, by recomputing the expected lines through the
lifted IR): `overlap` 31 of 31 part-A lines, `minmax_tie` 55 of 55,
`minmax_zero` 12 of 12, `vfim` 14 of 14, `vbranch` 256 of 256 (every CC,
imm3 and form, likely annul), `prefix_ctrl` 30 of 30 and
`prefix_consume` 39 of 42 part-A lines and `prefix_lanes` 17 of 17. The
rules this pinned: every
operation reads all of its inputs before writing; VPFXS and VPFXT keep 20
bits and VPFXD 12, an arithmetic instruction resets them and loads,
stores, moves and MFVC leave them; a source swizzle that names a lane past
the size makes the result zero; VMIN and VMAX order by sign and magnitude
with a denormal as zero and give t on a tie; VDIV reads its sources
without prefixes, VCRS is a product under the swizzles y, z, x and z, x, y,
VSCL swizzles t by x, VABS and VNEG set the abs or negate bits of the S
prefix, VZERO, VONE and VIDT pass their constants through it, VSAT0 and
VSAT1 add their saturation to the D prefix's mask; a constant lane past a
dot product's size takes part; a NaN result is 0x7F800001
(negative for a product or quotient of unlike signs) and passes a
saturation; VFIM keeps a NaN or infinite half's mantissa; BVT and BVF
with imm3 6 or 7 read 0. Open, not reproduced: VDIV.Q under a D prefix
saturates lanes 0 and 2 only on hardware, VCRSP.T with prefixes pending
writes z = 0, and VFAD.Q under the S prefix of that test gives 0;
`overlap_vcrsp` (a destination overlapping VCRSP's sources, which the
assembler refuses) reads x after writing y and z on hardware and is not
modeled.

Part B (`gen/vfpu-b.sail`), checked the same way: `convert_scaled` 112
of 112, `convert` 90 of 91, `colors` 3 of 3, `vrot` 768 of 768,
`matrix` 8 of 8 (the vmmul cases), `specials` 334 of 334 (sorts,
butterflies, VSGN, VOCP, VSOCP, VF2H, VH2F, VROT), `exact` 4048 of 4048
(the transcendentals, 368 inputs each, every one bit-exact),
`overlap` 61 of 61 and `prefix_consume` 61
of 82. The rules this pinned: the transcendental unit reads its source
without the S prefix and writes without the D prefix and takes a
denormal as zero. VRCP, VRSQ, VSQRT, VEXP2, VLOG2, VSIN, VCOS and VASIN
are one function unit, a quadratic over 128 segments of a 23-bit
argument with per-segment coefficient tables. The tables (base, slope,
curvature and fraction width of each segment) are taken from RetroMul,
which records them as measured on a PSP-E1000 (MIT, `NOTICE-retromul`);
the evaluation in `gen/vfpu-b.sail` is relift's own: VRSQ and VSQRT take the
exponent's last bit and 22 mantissa bits, VEXP2 and VASIN the operand
in fixed point with 23 fraction bits (VEXP2's negative operand in ones'
complement), VSIN and VCOS the angle's magnitude in fixed point modulo
four turns (from 2^32 on the exponent modulo 32) through the cosine's
table, VLOG2 a low table below 1 and from 2 on coefficients cut by the
exponent's width; their NaN is negative for a negative operand
(positive for VCOS, the other sign for VNSIN and VNRCP); VF2Ix give
0x7FFFFFFF for a NaN and saturate; VF2H cuts toward zero and keeps a
NaN's low 10 mantissa bits; VSRTn on a tie keeps the pair's first value
ascending and its second descending; VMMUL takes vs's vectors as the
word names them (the assembler writes `M000` as `E000`), VTFMn and
VHTFMn the rows of vs; VROT writes its sines and zeros to every lane and
then reads the angle again for the cosine. Open: `prefix_consume` shows
that VQMUL, VTFMn, VHTFMn and the transcendental quads write their last
lane 0 under pending prefixes, VBFY1 and VBFY2 take a swizzled source
differently, VS2I and VUS2I saturate their wider results, and VDIV,
VCRSP and VFAD as in part A; in `convert` VF2H of -NaN gives 0x7FFF.

VRND (`vrnd`, 323 of 323 lane-local cases: every recorded state, draw,
float form, lane order and the vs and vd fields) keeps its state in the
20-bit words RCX0 to RCX7 (control registers 136 to 143, read as
0x3F800000 or the word). VRNDS seeds word i with the seed's nibble i over
its low (RCX0 to RCX3) or high (RCX4 to RCX7) half, read from vs. A draw
steps three generators on the words' low halves and gives their sum: the
LCG a = 69069 a + 1 on RCX4:RCX0, the xorshift 13, 17, 5 on RCX5:RCX1,
and e = 2 e + p + c on RCX7:RCX3 with p, the last e, on RCX6:RCX2 and the
carry c in the words' bits 19..16 (nibble i in word i), the next carry
being (e / 2 + p + c) / 2^32. A vector draw writes its first value to the
last lane, under the D prefix's lane 0 field, and the rest down to lane 0
without it; VRNDF1 and VRNDF2 put the draw's low 23 bits under the
exponent of 1 or 2. The VRND rules were derived from the recorded state
alone, and the carry rule is the simplest one that fits every recorded
step; `(e + 2p + 2c) / 2^33` fits them too.

## Load delay slots (R3000A)

The tests (`tests/r3000a_delay.rs`) check the MIPS I rules, not hardware: no console-recorded load-delay result is wired in yet (amidog psxtest_cpu has one, see `.work/design/ps-guests.md`).

On the R3000A the value of a load (LB, LBU, LH, LHU, LW, LWL, LWR, and
MFC0, MFC2 and CFC2) reaches its register one instruction late: the
instruction after the load still reads the old value. When that instruction
writes the same register itself, its write wins and the loaded value is
dropped. LWL and LWR after a load of the same register merge with the
pending value, not the old one, so the usual unaligned pair works. The
sail-cheri-mips model has no load delay, so relift models it in the
profile's `St`, not in Sail:

- The overlay routes the register write of every delayed load through a cut
  of its own (a `wGPR_load`), so `St` knows which write is delayed. The
  other templates are unchanged.
- Within a block the delay is lift-time state: `St` holds one pending
  (register, value) pair. The next instruction's reads of that register see
  the old slot; after its own writes the pending pair is committed unless
  that instruction wrote the register. When the next instruction does not
  read the register, which is most code, this is the same as an immediate
  write and costs nothing.
- A load can be the last instruction of a block: a load in a branch's delay
  slot, or a block that ends at the load. The pair then crosses the block
  boundary in two context slots of the register file (pending register,
  0 for none, and its value). The block writes them at its exit, and a
  block entered with a pending load applies it after its first
  instruction, under the same rule. For a constant target the lifter knows
  the first instruction and commits at the exit whenever that instruction
  neither reads nor writes the register, so only computed targets and
  interrupts at block boundaries pay for the slots.
- A guard that leaves inside the instruction after a load (an exception or
  a slow path) commits the pending pair first, since the load's write-back
  has happened by then; the oracle check against a console decides the
  corner cases, as for the VR4300.

Branch delay slots are shared with the VR4300 (`common/lift.rs`). The
R3000A has no likely branches, so its slot always runs.