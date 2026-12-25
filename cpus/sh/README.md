# relift-cpu-sh

The Hitachi SuperH frontend: the decode table and lifting templates
generated from our own Sail model of the SH-2 (SH7604), `sail/sh2.sail`
(MIT), by `gen` (see `gen/README.md`). One table serves every `Variant`;
the SH-4 adds its encodings with an overlay model.

Registers (`src/regs.rs`): R0 to R15, the SR fields T, S, Q, M and IMASK
as slots of their own, GBR, VBR, MACH, MACL, PR, and the entry blocks'
return address (`ret`) and interrupt level (`level`). The SH-4
(`regs::file(Variant::Sh4)`) appends its own after them: the SR bits MD,
RB, BL and FD, SSR, SPC, SGR, DBR, TRA, EXPEVT, INTEVT and the other bank's
R0 to R7 (`r0_bank` to `r7_bank`; the banks are physical, so R0 to R7 are
always the bank in use), FPSCR, FPUL, FR0 to FR15 and XF0 to XF15 (physical
too: FR is the bank FPSCR.FR selects).

The SH-4 overlay (`sail/sh4.sail`) has the integer and system part: SR
whole with the register banks, the SH-4 control registers and their LDC and
STC forms, CLRS, SETS, SHAD, SHLD, its TRAPA, RTE and exception entry
(SSR, SPC, SGR; VBR plus 0x100, 0x400 or 0x600), and PREF, OCBI, OCBP,
OCBWB, MOVCA.L and LDTLB as intrinsics (`PREF`, `CACHE`, `LDTLB`) for the
runtime. It also has the FPU: every FMOV form (SZ = 1 pairs and XD
included), the single and double (PR = 1) arithmetic, FCMP, FLOAT, FTRC,
FCNVSD, FCNVDS, FIPR, FTRV, FSCA, FSRRA, FRCHG, FSCHG and the FPSCR and FPUL
moves. FPSCR's SZ, PR, DN and RM are lift-time values (`Options::fpscr`);
each FPU instruction starts with guards that leave the block when SR.FD is
set (`FPU_DISABLED`, `SLOT_FPU_DISABLED`) or when FPSCR's mode bits differ
(`FPSCR_MODE`). Round to zero and DN = 1 are built on the IR's
round-to-nearest primitives with exact error terms and explicit flushes.

Lifting (`src/lift`): a block is one instruction, or a delayed branch and
its delay slot (4 bytes, the slot's template run inline). An illegal word
lifts to the illegal instruction exception (vector 4), an illegal or
branching slot to the slot illegal one (vector 6). Entry blocks at
`entry(kind, vector)` run exception processing for the runtime. Data and
instruction words are in the variant's byte order (`Variant::endian`, or
`Options::endian`); the model itself has none.

Tests: `tests/census.rs` (all 65536 words: 53752 legal, the manual's 142
codes exactly; the SH-4 adds 67 codes) and `tests/lift.rs` (every word lifts and verifies alone and
in a delay slot; every encoding's state, memory, cycles and exit on the IR
interpreter; DIV1, MAC.W and MAC.L against reference models), and
SingleStepTests sh4 (`tests/sst.rs` for the SH-2's encodings,
`tests/sst_sh4.rs` for every SH-4 file, with `RELIFT_SH_SST` or
`RELIFT_SH4_SST` set to the suite's directory), and `tests/fpu_modes.rs`,
known answers for round to zero, DN = 1 and the FPU guards.

Exactness of the approximating instructions. The console's FSCA table and
its FSRRA, FIPR and FTRV datapaths are not public, so none of the four is
hardware-exact here, and SingleStepTests sh4 (generated from Reicast)
checks them only within its float tolerance:

| Instruction | Model | Hardware-exact | Matches Reicast |
|---|---|---|---|
| FSCA | degree-18 Taylor series in double, rounded to single; ignores RM | no | within tolerance (bit-exact or 4 ulp; 30 cases need a wider absolute bound) |
| FSRRA | 1/sqrt(x) in double, rounded to single; ignores RM | no | within tolerance (bit-exact or 4 ulp) |
| FIPR | products exact in double, summed in order, rounded once | no | within tolerance (7 cases need a wider absolute bound) |
| FTRV | as FIPR, per row | no | within tolerance (12 cases need a wider absolute bound) |

Every other FPU instruction follows the manual's rules exactly in every
FPSCR mode. Reicast rounds to nearest and keeps denormals whatever RM and
DN say, so round to zero and DN = 1 are proved by `tests/fpu_modes.rs`, not
by the suite.
