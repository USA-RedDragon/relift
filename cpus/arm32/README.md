# cpus/arm32

The 32-bit Arm frontend, ARM and Thumb states, in four profiles: ARMv3 (the
ARM60 of the 3DO, 32-bit configuration, ARM state only), ARMv4T
(the ARM7TDMI of the Game Boy Advance and the NDS ARM7), ARMv5TE (the
ARM946E-S of the NDS ARM9) and ARMv6K (the ARM11 MPCore of the Nintendo 3DS:
ARM, Thumb-1 and the VFP11's VFPv2): a decoder and a lifter to `relift-ir`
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
