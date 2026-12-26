# cpus/arm32

The 32-bit Arm frontend, ARM and Thumb states, in four profiles: ARMv3 (the
ARM60 of the 3DO, 32-bit configuration, ARM state only), ARMv4T
(the ARM7TDMI of the Game Boy Advance and the NDS ARM7), ARMv5TE (the
ARM946E-S of the NDS ARM9) ARMv6K (the ARM11 MPCore of the Nintendo 3DS:
ARM, Thumb-1 and the VFP11's VFPv2) and XScale (the PXA27x, ARMv5TE with
iWMMXt): a decoder and a lifter to `relift-ir`
(`relift-cpu-arm32`). The decode tables and the lifting templates are
generated from the AArch32 part of sail-arm and one overlay per profile
that carries the CPU's rules where the Armv8 model differs, including rules
measured on a console (`gen/README.md`). The generated files are committed and never edited by
hand. A lifted instruction reads and writes the register file of `src/regs.rs`
(the current mode's registers, the banked registers and the PSRs; on ARMv6K
also D0 to D31 and FPSCR in a mode part and a status part, `regs_v6k`), so a
mode change is IR like any other write.

```sh
cargo test -p relift-cpu-arm32
cargo run -p relift-cpu-arm32 --example step    # one instruction per input line, for model checks (--v5te, --v6k)
python3 cpus/arm32/tests/qemu/v6k.py            # ARMv6K against qemu-arm -cpu arm11mpcore (devkitARM)
python3 cpus/arm32/tests/qemu/v6k_vfp.py        # its VFP classes, FPSCR modes and flags included
RELIFT_QEMU_PXA270=PATH python3 cpus/arm32/tests/qemu/xscale.py   # XScale against qemu-arm 8.2.10 -cpu pxa270
```

State: the Game Boy Advance guest links the ARMv4T profile and the NDS
guest both ARMv4T and ARMv5TE; the ARMv5TE profile is checked against
qemu-arm (`-cpu arm946`). The ARMv6K profile is checked against qemu-arm
(`-cpu arm11mpcore`) by `tests/qemu/v6k.py`, seeded per encoding, with a
negative control (`--negative`); no guest links it yet. The ARMv3 profile
is checked against the ARMv4T one (`tests/v3.rs`: the encodings it lacks
are undefined, every shared form lifts to the same IR but for the
multiply cycles and the CPSR restores) and on the IR interpreter; no guest
links it yet and no ARM60 oracle checks it. Its runtime hooks
are intrinsics: `arm.excl_load`, `arm.excl_store` and `arm.clrex` (the
exclusive monitor), `arm.yield`, `arm.wfe`, `arm.wfi` and `arm.sev` (with a
sync point), and `arm.cp_write64` and `arm.cp_read64` (MCRR and MRRC, with a
9-bit key: coprocessor bit, opc1, CRm).

LDC and STC (ARMv6K and ARMv7, A32 and Thumb-2; the VFP's VLDR, VSTR,
VLDM and VSTM on cp10 and cp11 keep their own templates) come from
sail-arm, which models only the CP14 DBGDTR forms (CRd 5, D 0), each one
word: the other CRd and D values stay UNDEFINED as the model makes them.
The address, the offset, pre-indexed and post-indexed modes, up and down,
the literal form and the writeback are the model's; the template does the
one-word memory access (the low two address bits ignored) and the
coprocessor side goes to two intrinsics with a 9-bit key (coprocessor,
CRd, D from bit 8 down): `arm.cp_load(key, addr, word, guard)` takes the
word an LDC loaded (with a sync point after it) and
`arm.cp_store(key, addr, guard)` gives the word an STC stores. `tests/ldc_stc.rs`
checks every addressing mode against hand-computed addresses and
writeback; qemu-arm user mode (`-cpu arm1176`, `arm11mpcore`,
`cortex-a8`) cannot check them, since it raises SIGILL on CP14 DTR LDC,
STC and MRC.

VFP (ARMv6K): the templates compute floating point exactly in integer IR
(`src/lift/vfp.rs`) for the FPSCR value at run time: every rounding mode,
flush-to-zero and default NaN, NaN propagation and the cumulative flags, as
sail-arm's `FPRoundBase` has them for AArch32. A short-vector operation
(FPSCR.LEN and STRIDE) is lifted for the vector mode the caller gives
(`lift::lift_vec`) and starts with a guard that leaves for
`lift::VFP_VECTOR` when FPSCR has another one. `tests/qemu/v6k_vfp.py`
checks every VFP class against qemu-arm with NaN, infinity, denormal and
signed-zero operands; it leaves out the two vector cases where qemu-arm
departs from the ARM ARM (single precision with STRIDE 11, two-operand
double-precision vectors with a vector source), which `tests/v6k_vfp.rs`
checks. The trap enables read as zero (no VFP exception traps), FPSID reads
as the ARM11 MPCore's, and FPEXC is the runtime's: `arm.fpexc_read` and
`arm.fpexc_write` (with a sync point).

XScale (`Profile::Xscale`, `gen/xscale.sail`): the PXA27x of Windows
Mobile devices, ARMv5TE with Intel Wireless MMX technology (iWMMXt) on
coprocessors 0 and 1 and the XScale DSP multiply-accumulate. Sources at
hand: the Intel PXA27x Processor Family Developer's Manual (280000-003)
for the core and its IDs, Arm's RealView Assembler Guide (ARM DUI 0204H:
4.5.11 for MIA, MIAPH and MIAxy, chapter 6 for the iWMMXt mnemonics) and
sail-arm's coprocessor encoding space. Intel's Wireless MMX Technology
Developer Guide (251793) was not available. The register file
(`regs::regs_xscale`) is the PXA27x one: the ARMv4T slots, wR0 to wR15,
wCon, wCSSF, wCASF and wCGR0 to wCGR3 (wCID is a constant), no VFP. On the
PXA27x acc0 is wR0: MIA, MIAPH, MIAxy, MAR and MRA are the TMIA, TMIAPH,
TMIAxy, TMCRR and TMRRC encodings with wR0. Every iWMMXt encoding has a
template (`census.tsv`); WLDR and WSTR come before the generic LDC and STC
clauses, and other coprocessor numbers keep the `arm.cp_write` and
`arm.cp_read` hooks.

`tests/qemu/xscale.py` checks every iWMMXt class and the DSP forms against
an unmodified QEMU 8.2.10 `qemu-arm -cpu pxa270` (`RELIFT_QEMU_PXA270=PATH`;
not run in CI), with seeded random wR, wCGR, wCSSF and wCASF values and
every WLDR and WSTR addressing mode. binutils' disassembler was used only
as a black box to cross-check encodings. Last run (seed `xscale`, 64 cases
for each of the 52 classes, 3328 cases):

| Bucket | Classes | Cases |
| --- | --- | --- |
| clean (equal to QEMU) | 43 classes, and every other case | 3083 |
| QEMU defect: a source fixes the rule, QEMU differs, the result equals the documented rule | WANDN, WPACK, WSAD, WADD, WSUB, TMIA, WLDRW, WSTRW, WSTRWC | 245 |
| unexplained | none | 0 |

The negative control (`--negative`, two operation bits flipped) shows diffs
in 52 of 52 classes. The QEMU-defect rules, each pinned by a
`qemu_differs_*` test in `tests/xscale.rs` with QEMU's value:

| Class | Rule | Source | QEMU 8.2.10 |
| --- | --- | --- | --- |
| WANDN | wRn AND NOT wRm | DUI0204 table 6-3 (WZERO is a WANDN form) | AND of the negation: 0xff, 1 gives 0xff |
| WADD, WSUB (US, SS) | saturate | DUI0204 chapter 6 suffixes, 4.6.1 | wrap: WSUBWSS 0x7fffffff, -1 gives 0x80000000 |
| WPACK (US, SS) | saturate | DUI0204 table 6-2 (WPACKHUS) | truncate |
| WSAD | sum of absolute differences | PXA27x manual 1.2.1.2 | signed differences: 0, 5 gives -5 |
| TMIA (MIA) | 32 by 32 bit multiply | DUI0204 4.5.11 | product cut to 32 bits: 0x10000 squared gives 0 |
| WLDR, WSTR with P, U and W clear | UNDEFINED | sail-arm LDC/STC decode | runs (a store writes 0) |

Gap: iWMMXt semantics follow QEMU 8.2.10 where no Intel document was at
hand; to be checked against Intel's guide or hardware. These rules are
marked [oracle] in `gen/xscale.sail`: the wCon update bits (MUP and CUP;
loads leave wCon unchanged), TMCR's control register write rules, wCID
(0x69051051), the shift counts (modulo 64, the arithmetic shift rule, the
invalid byte shifts), WALIGNI's offset (bits 1 to 0; offset 0 gives wRn OR
wRm), WMAC's 32-bit sum of products, WSAD's cleared high word, the invalid
WADD and WSUB saturation field 10, and the wCASF results. Where QEMU looks
odd, a later check should look first: wCASF of WAVG2 (Z only),
WMAX and WMIN (set without wCon.CUP), halfword WUNPCKIH and WUNPCKIL (N and
Z from the low byte of each halfword), TMOVMSKH (element 3 from bit 55),
and wCon bit 1 (MUP). The saturating forms' wCSSF bits are set per
saturated element but no source at hand fixes them (QEMU never saturates).
Gap: the PXA25x's acc0 is a separate 40-bit register (MRA sign-extends bit
39 into RdHi); this profile models the PXA27x, so code run on a PXA25x
differs only where an accumulation leaves the signed 40-bit range or MAR
writes RdHi bits above 7.
