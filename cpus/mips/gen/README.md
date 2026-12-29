# MIPS lifting templates from Sail

For each profile `P`, `src/P/decode/generated.rs` (the decode table) and
`src/P/lift/generated/*.rs` (one Rust function per encoding, one file per
class) are generated from the MIPS part of the Sail CHERI-MIPS model
(sail-cheri-mips, BSD-2-Clause, see `NOTICE-sail-cheri-mips`) plus the
profile's overlay `P.sail` by the `relift-cpu-mips-gen` crate in this
folder. Neither the generator nor the Sail sources are needed to build;
`generated/mod.rs` and `decode/mod.rs` are hand-written.

| Profile | Overlay | Classes |
|---|---|---|
| `vr4300` | `vr4300.sail` | `int`, `ldst`, `branch`, `system`, `cop1` |
| `allegrex` | `allegrex.sail`, `allegrex-fpu.sail` | `int`, `ldst`, `branch`, `system`, `cop1` |
| `r3000a` | `r3000a.sail`, `gte.sail` | `int`, `ldst`, `branch`, `system`, `cop2` |
| `r5900` | `r5900.sail`, `r5900-mmi.sail`, `r5900-fpu.sail`, `vu.sail`, `r5900-cop0.sail` | `int`, `mmi`, `cop1`, `cop2`, `ldst`, `branch`, `system` |
| `mips32r2` | `mips32r2.sail` | `base` |
| `mips64r2` | `mips64r2.sail` | `base` |

The MIPS64r2 profile generates only the startup forms used by the wide ABI
probes: ADDIU, DADDIU, LUI, SLL (including NOP), DSLL, DSLL32, DSRL32, BNE,
LW, LD and SYSCALL. It retains the pinned model's full-width arithmetic,
32-bit signed results and load alignment checks, without console timing or
translation. Both profiles use the same Sail-to-IR cut for plain addresses.

The MIPS32r2 profile selects a user-mode subset of the non-CHERI decode
and execute clauses at the same pinned revision: startup instructions,
BNE from BEQ, MOVN/MOVZ, word shifts and rotates, the naturally aligned byte,
halfword and word forms of Load and Store, and LWL/LWR/SWL/SWR. The partial-word
clauses keep the pinned model's register merge and slice rules. The Linux-profile
range cut selects the byte span for the ELF byte order; each size arm emits
an exact guarded access. The overlay chooses natural alignment and elides issue
timing. The cut leaves data addresses untranslated and maps the Sail
system-call exception to a resumable IR trap rather than modeling a kernel.

The pinned model has no EXT, INS, WSBH, SEB, or SEH clauses. The MIPS32r2
overlay adapts the matching SPECIAL3 clauses from this repository's
`allegrex.sail`, with the encoding and field bounds from the MIPS32
Architecture for Programmers, Volume II-A instruction descriptions. The
decoder refuses EXT when position plus size exceeds 32, and INS when its
encoded high bit is below the low bit, rather than using the Allegrex
fallbacks. WSBH swaps bytes within each halfword; WSBW is not selected.
The fixture assembles the standard mnemonics and checks them with QEMU in
both ELF byte orders.

The MIPS32r2 multiply and HI/LO moves reuse the original Sail clauses.
The divide overlay keeps round-toward-zero quotient and remainder, truncates
both to 32 bits as the pinned clauses do, and replaces only the undefined
zero-divisor path with a profile stop rather than inventing register values.

The conditional register and immediate traps use the pinned `TRAPREG` and
`TRAPIMM` clauses, including sign extension before unsigned comparisons.
A taken trap enters the shared exception guard; Linux signal delivery is
not yet implemented for MIPS32r2. BREAK is not selected.

The branch-likely forms reuse `BEQ` and `BCMPZ` and the shared delay-slot
annul path. The Linux byte-access guards suppress a load or store in an
annulled slot. Likely link forms write register 31 even when the slot is
annulled, according to the pinned clause.

An overlay names its profile with a `$relift profile NAME` line (`vr4300`
without one). `src/profile.rs` gives each profile its mnemonic table, its
template classes, the register file the cut checks register names against
and the Rust paths of its generated files.

The generator is the MIPS layer over `relift-sail` (`core/sail`): `Mips`
in `src/cut.rs` implements `relift_sail::eval::Cpu` and
`relift_sail::stage::Stage`, and `src/main.rs` builds one decode group from
the model's `decode` clauses and implements `relift_sail::stage::Form` for
each. Every clause gets its mnemonic from the profile's table in
`profile.rs`; the generator fails when the clauses the overlay keeps and
the table differ, or when two clauses share a word.

## The overlays

`vr4300.sail` is loaded after the model with `Model::load_overlay`. It drops
the clauses that are not VR4300 (MIPS32/64 R2, BERI and CHERI additions),
patches LL and SC to the VR4300 link rule, and replaces the model where the
VR4300 differs: 32-bit operations on unextended registers, natural
alignment, SRA and SRAV, MULT, the divide-by-zero results of the DIV family,
LWR, CACHE and the TLB instructions as cuts, and the CP0 register file. It
adds all of COP1: the moves, BC1, the loads and stores, and the arithmetic,
conversions and compares, with the FR=0 and FR=1 register views.

The `MIPS_Div` cut uses a shared quotient helper for the rule in
[Accu64 test 1616](https://github.com/rcombs/Accu64/blob/8494c4b19ebe995d5829306d9a86ee1c996bd817/docs/instruction-semantics.md).
Bit 31 decides whether to negate the full 64-bit divisor before extending
it to 67 bits. When bits 31 and 63 disagree, an ordinary signed division
can give the wrong quotient and remainder. Only that case runs the 32
carry steps. Equal sign bits make the magnitude nonnegative regardless
of bits 32–62, so the helper can divide by that full magnitude directly
(with a separate zero result). The lifted cartridge in
`vr4300_signed_hilo_exercises_non_sign_extended_operands` checks both
mismatch directions, both dividend signs and nonalternating quotients.
The [console results](https://github.com/rcombs/Accu64/blob/8494c4b19ebe995d5829306d9a86ee1c996bd817/docs/qualification/cpu.md)
include NTSC and PAL hardware with PRId `0x00000B22`; the cartridge uses
our own inputs and expectations calculated from that published rule.

`mips_run` charges each instruction's cycles beyond its issue cycle through
the cut `MIPS_Cycles` (`cycles` and `fp_cycles`: the multiplier, the
divider and the FPU, as ares counts them); the templates call `st.cycles`.

`allegrex.sail` is loaded the same way. It keeps the MIPS I and II integer
clauses, likely branches, LL, SC, MOVN and MOVZ, drops the 64-bit
operations, traps, EI, DI and the 3-operand MUL, and adds the Allegrex
encodings (CLZ, CLO, MIN, MAX, MADD, MADDU, MSUB, MSUBU, ROTR, ROTRV, SEB,
SEH, WSBH, WSBW, BITREV, EXT, INS, HALT, MFIC, MTIC) as binutils' table
gives them. SYSCALL, SYSREAD and SYSWRITE are cuts (`MIPS_Syscall`,
`MIPS_SysRead`, `MIPS_SysWrite`).

`allegrex-fpu.sail` is the Allegrex's COP1, an overlay of our own: single
precision only (MFC1, CFC1, MTC1, CTC1 with FCR0 and FCR31, LWC1, SWC1,
BC1F, BC1T and the likely forms, ADD, SUB, MUL, DIV, SQRT, ABS, MOV, NEG,
ROUND, TRUNC, CEIL, FLOOR, CVT.W.S, CVT.S.W and the sixteen compares), the
encodings pspdev's assembler accepts for `-march=allegrex`. The operations
are the IR's IEEE ones through the `MIPS_Fp` cut (the VR4300's cut, nearest
even); the overlay widens to double precision where it needs the exact
rounding residual and builds the other three rounding modes of FCR31 from
it, flushes tiny results under FCR31.FS, and gives the NaN rules, the
saturating conversions and the cause and flag bits in integer Sail. The
rules are pinned by `tests/allegrex_fpu.rs` (known answers).

`vfpu.sail` is the Allegrex's COP2, the VFPU, part A, an overlay of our own
(no Sail VFPU model exists): the 128 single registers through the cut
`rVR`/`wVR` (slot matrix * 16 + column * 4 + row), register fields
addressed by size (S, P, T, Q), row or column and start in Sail
(`vr_lane`), the prefix registers and CC as model registers with slots,
the prefixes (swizzle, abs, constants, negate; saturation and write mask)
applied lane by lane, LV.S, SV.S, LV.Q, SV.Q (and its write-back form),
LVL.Q, LVR.Q, SVL.Q, SVR.Q, MFV, MTV, MFVC, MTVC, VMFVC, VMTVC, VPFXS,
VPFXT, VPFXD, VIIM, VFIM, the VSYNC group, BVF, BVT, BVFL, BVTL, and VADD,
VSUB, VMUL, VDIV, VDOT, VSCL, VHDP, VCRS, VCRSP, VDET, VCMP, VMIN, VMAX,
VSCMP, VSGE, VSLT, VMOV, VABS, VNEG, VIDT, VSAT0, VSAT1, VZERO, VONE,
VSGN, VFAD, VAVG, VCST and VCMOVT/VCMOVF. The lane arithmetic is
`allegrex-fpu.sail`'s `fq` (the `MIPS_Fp` cut at nearest even) with
denormals as zero and the VFPU's NaN; the rest is integer Sail. The rules
are pinned by `tests/allegrex_vfpu.rs` (known answers).

`vfpu-b.sail` is part B, loaded after `vfpu.sail` and using its lanes,
addressing and prefixes: the transcendental unit (computed in double
precision through the cut's double operations and cut to the console's
22 mantissa bits), the conversions and packing, the sorts and
butterflies, the matrix operations and VROT. Known answers:
`tests/allegrex_vfpu_b.rs`.

`r3000a.sail` is loaded the same way. It keeps the MIPS I clauses (no
MIPS II or III, no likely branches, no LL and SC, no TLB instructions) and
gives the `int` class the R3000A rules: 32-bit registers and the
divide-by-zero results of DIV and DIVU. RFE, the R3000A COP0 and the GTE
come with the rest of the profile.

The functions in `src/cut.rs` are written by hand: register access, the
delay-slot and branch state, address translation, the bus, exceptions, the
coprocessor usable checks, the FPU operations and the CP0 effects the
runtime owns. Their run-time side is each profile's `St` in
`src/P/lift/rt.rs`; a profile's `St` has the methods of the cuts its
templates use.

`r5900.sail` keeps the MIPS III clauses the R5900 has plus MOVN and MOVZ,
drops the 64-bit multiply and divide, LL and SC, and replaces MULT and
MULTU with the three-operand R5900 forms. `r5900-mmi.sail` is a model of
our own (sail-cheri-mips has none of it): the multimedia instructions, the
second multiply/divide pipeline (HI1, LO1) and SA. The general registers
are 128 bits: its cuts `rGPRq` and `wGPRq` read and write all of one,
while `rGPR` and `wGPR` keep their 64-bit meaning on the low half.
`r5900-fpu.sail` is the R5900 FPU, also our own: single precision without
infinities, NaNs or denormals. It clamps out-of-range results to +-Fmax or
+-0. The flag pairs are O/U for multiplication and I/D for division and
roots. Multiplication scans packed column counts to recover the low-bit
residue that determines rounding; the operand order matters. Division and
square root share a signed-digit prefix calculation. The exact residual
and a carry annotation determine each digit. These operations use only
integer Sail, so the templates need no host FP operations. The model keeps
the FPU registers in the low half of `rFPR` and `wFPR`. Its `branch` (BC1x)
and `ldst` (LWC1, SWC1) clauses wait for those classes.
`vu.sail` is the vector units' instruction set, our own as well, here as
VU0 macro mode (COP2 in EE code): QMFC2, CFC2, QMTC2, CTC2 with the
control registers' writable bits, the VI integer operations, VCALLMS, and
the upper and lower operations of the special-1 and special-2 tables (the
FMAC lane by lane over the FPU model's circuits with the dest mask and
the MAC and status flags, ACC, the conversions, the clip test, the FDIV
unit, VU0 memory, R). It cuts at the VF and VI registers (`rVF`, `wVF`,
`rVI`, `wVI`), VU0 memory (`VU_LoadQ`, `VU_StoreQ`) and the control
registers and VCALLMS the runtime owns. The model is cycle-free; micro
mode's pipelines come with the micro-mode profile.
`r5900-cop0.sail` is the EE's COP0, also our own: MFC0 and MTC0 with the
EE's register selectors (Status, Cause, EPC, BadVAddr and ErrorEPC are
slots, every other register the runtime's through `EE_Cop0Read` and
`EE_Cop0Write`), EI and DI, ERET without a delay slot, BC0x on CPCOND0,
and the TLB and CACHE operations as cuts. LQ and SQ are in
`r5900-mmi.sail`. The R5900's `St::translate` is the kernel's fixed map
(kseg0, kseg1, the uncached RAM mirrors, the scratchpad after RAM).

`mips32r2.sail` uses the pinned word shifts. The pinned model has no
rotate-right clauses, so the profile uses equivalent Sail rotations based
on the existing Allegrex overlay's `ROTR` and `ROTRV` bitvector formulas.

## Shared helpers

The staged evaluator writes every Sail function inline, so the FPU's
circuits were written again for each FPU operation and for each VU lane
of each VU operation (`cop2.rs` was 6.3 MB). The R5900 profile names the
`r5900-fpu.sail` circuits (`OUTLINED` in `src/cut.rs`; the adder, the
multiplier, multiply-add, quotient and root operations, their shared
prefix engine, the conversions, max and min) as shared helpers
(`relift_sail::outline`): each is one `oh_*` function at the end of the
class file, called from every template that uses it, and inside a helper
a `foreach` whose iterations make the same builder calls stays a Rust
loop (for example, the shared prefix engine). The builder calls and their
order are those of the inline code, so the lifted IR is the same;
`tests/r5900_sweep.rs` checks every template's results on random words
and states against digests recorded with the inline templates. No other
profile or generator names a function, so their output is unchanged.
At the time of the outlining change, `cop2.rs` shrank to 0.93 MB and
`cop1.rs` to 0.10 MB; a clean dev build went from 30 s to 8 s.

The R3000A GTE's `Cop2` template still expands to one large sequence. After
flattening its bindings into slot arrays, the generator emits that sequence
in modules of up to 512 statements with non-inlined entry points. The wrapper
calls them in order with the same arrays, builder and lift state. This bounds
LLVM's per-function work without changing the generated IR or splitting the
guest instruction.

## Regenerate

From the repository root:

    cpus/mips/gen/fetch-sail.sh "$DIR"
    cpus/mips/gen/regen.sh "$DIR/lib" "$DIR/model"

`fetch-sail.sh` downloads the files the generator reads (listed with their
SHA-256 in `sources.txt`) from sail-cheri-mips at
`13a9c3fb0c3f8d320d4f4650a63d23d3a8b12724` and rems-project/sail at
`c44944f11b71e5c9bd4b30cdbf79ea32f6dcf456`. CI runs both and fails when the
committed files differ. `try SAIL_LIB MODEL_SRC OVERLAY NAME...` prints the
template of named encodings (by Rust name or mnemonic) or why it fails.