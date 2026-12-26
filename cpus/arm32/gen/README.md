# ARMv3, ARMv4T, ARMv5TE, ARMv6K, ARMv7 and XScale lifting templates from Sail

`src/decode/generated.rs` (the decode tables of every profile, one
`Encoding` for all) and `src/lift/generated/a32.rs` and `t16.rs` (ARMv4T),
`a32_v5te.rs` and `t16_v5te.rs` (ARMv5TE), `a32_v6k.rs` and `t16_v6k.rs`
(ARMv6K), `a32_v3.rs` (ARMv3, which has no Thumb state) and `a32_v7.rs`,
`t16_v7.rs` and `t32_v7.rs` (ARMv7), `a32_xscale.rs` and `t16_xscale.rs`
(XScale), one Rust
function per
encoding, are generated from the AArch32 part of the Sail model of the Arm
architecture (sail-arm, BSD-3-Clause-Clear, see `NOTICE-sail-arm`) plus the
profile's overlay, `armv4t.sail`, `armv5te.sail`, `armv6k.sail` or
`armv3.sail` and `armv7.sail`, by the
`relift-cpu-arm32-gen` crate in this folder. Neither the generator nor the
Sail sources are needed to build; `generated/mod.rs` and `decode/mod.rs` are
hand-written.

The generator is the 32-bit Arm layer over `relift-sail` (`core/sail`): `Arm32`
in `src/cut.rs` implements `relift_sail::eval::Cpu` and
`relift_sail::stage::Stage`, and `src/main.rs` implements
`relift_sail::stage::Form` for every decode clause of the A32 and T16 groups
that the overlay allows.

`armv7.sail` (Cortex-A9, user mode) is a delta on `armv6k.sail` with the v7
changes marked "v7:": MOVW, MOVT, BFI, BFC, UBFX, SBFX (the field bounds as
lift-time shift amounts), RBIT, MLS, DMB, DSB and ISB (a full fence), PLI,
the VFPv3 immediate VMOV, ALU writes of the PC that interwork in ARM state,
and Thumb-2: the model's `__DecodeT32` group (`src/t32.rs`; its words are
the two halfwords, the first in bits 31 to 16) plus CBZ, CBNZ, IT and the
16-bit hints. The IT state is a lift-time input of `lift::t32::lift_thumb`:
`InITBlock` and `LastInITBlock` are cut to it, the IT instruction sets the
next state, and the condition guard of an instruction in an IT block tests
the block's condition. Three B_T3 clauses with the condition's top bits
fixed, and LDRD and STRD clauses with P and W not both zero, give the rest
of their space to the later clauses the model reaches by `Error_See`. The VFP
is VFPv3-D32: D0 to D31, the fixed-point VCVT (rounding from fixed point
by FPSCR.RMode, the ARMv7 rule), user-mode VMRS and VMSR of FPSCR only
(FPSID, MVFR0, MVFR1 and FPEXC are UNDEFINED at PL0), FPSCR.QC and AHP
kept, and the short vectors as on ARMv6K (the Cortex-A9's MVFR0.ShortVecs
is 1). Advanced SIMD (NEON v1) comes from the model's A32 condition-1111 and T32 clauses:
Q registers are D register pairs, an instruction's inputs (`Din`, `Qin`)
are the values before it (`st.d_in`), a saturation sets FPSCR.QC
(`st.set_qc`), the floating-point lane operations take the Standard
FPSCR value the model passes (flush to zero, default NaN, round to
nearest), and the estimates and steps (`FPRecipEstimate`,
`FPRSqrtEstimate`, `FPRecipStep`, `FPRSqrtStep`, `UnsignedRecipEstimate`,
`UnsignedRSqrtEstimate`), `FPMax`, `FPMin` and the comparisons are cut
functions computed by `lift::vfp` as the model defines them. Element and
structure accesses take any address; a register list or table past D31,
and VSWP, VTRN, VUZP or VZIP with one register for both operands, are
UNPREDICTABLE (refused). The shift counts and fraction bits are run-time
values of the word, and the V7 templates merge split arms with the same
code, so a template splits only where the operation differs. Not generated yet: LDRD (literal) in
Thumb, the privileged RFE, SRS and CPS forms and the half-precision
conversions; fused multiply-add is not on the Cortex-A9.

## The overlays

An overlay is loaded after the model with `Model::load_overlay`: its
functions replace the model's, its `function clause` items of a decode group
go before the model's clauses, and its `$relift patch`, `$relift relax` and
`$relift drop_clause` lines edit model text (the generator prints how many
texts each `patch` and `relax` line changed, so one that stops matching after
a model update shows as 0). `$relift allow` names the encodings that exist on
the profile; every other clause of the groups decodes as undefined.
`$relift profile v5te` marks the ARMv5TE overlay: the generator then reads
the unconditional group (condition 1111), gives a word with condition 1111
only to clauses that fix it (BLX immediate), and cuts the Q flag.

Where sail-arm (an Armv8 model) and the ARM7TDMI differ, the overlay carries
the ARM7TDMI rule: R15 reads, PC writes without interworking, unaligned
loads, the LDM and STM edge cases, SWP, the Thumb BL halves, multiply cycles,
the modes and PSRs. The rules measured on a Game Boy Advance (AGB-001) with
relift's hardware probe are marked in the overlay: MSR to the SPSR forces
mode bit 4 to 1, and TST, TEQ, CMP and CMN with Rd = 15 and S = 1 (and Thumb
CMP with Rd = 15) copy the SPSR to the CPSR in a mode with an SPSR and leave
the CPSR unchanged in user and system mode.

`armv5te.sail` is `armv4t.sail` with the ARM946E-S changes, marked "v5:" in
it: the v5TE encodings (CLZ, BLX, BKPT, the saturating and 16-bit multiplies,
LDRD and STRD, PLD, MCR and MRC), loads of the PC interworking, the v5 LDM
and STM rules, forced alignment of odd halfword loads, and no ARM7 multiply
cycles. Rules from GBATEK's ARM9 notes are marked [GBATEK] and are not yet
measured on a console. MCR and MRC become `arm.cp_write` and `arm.cp_read`
intrinsics with the register key (coprocessor bit, opc1, CRn, CRm, opc2)
known at lift time; an MCR ends its block at a sync point.

`armv6k.sail` is a delta overlay: `$relift base armv5te.sail` makes the
generator read the ARMv5TE overlay first, each `$relift strike LINE` drops
that line of the base (a stale strike is an error), and the rest of the file
follows. `$relift profile v6k` turns on the v6 cuts: GE (CPSR bits 19 to 16)
and E (bit 9) are kept in `psr_rsvd` like Q, MSR writes them through the x
and s fields, and `Rmode_read` and `Rmode_set` take any mode (SRS). The v6
encodings are the v5TE ones plus the exclusives, REV, the extends, PKH, the
saturations, the parallel add and subtract family with GE, SEL, USAD8, the
dual and most-significant-word multiplies, UMAAL, CPS, SRS, RFE, SETEND,
MCRR and MRRC, LDC and STC (sail-arm's CP14 DBGDTR forms, CRd 5 and D 0,
one word each: `AArch32_SysRegWriteM` and `AArch32_SysRegRead` in
`armv5te.sail` do the memory access and call the `__v5_CPLoad` and
`__v5_CPStore` hooks, with the key coprocessor, CRd, D), BXJ (as BX), the Thumb CPS, SETEND, REV and extends, and the
VFP11's VFPv2 (the cp10 and cp11 forms: VLDM, VSTM, VLDR, VSTR, the core and
VFP register transfers, VMRS, VMSR, VCVT, VCMP, VCMPE, VABS, VNEG, VSQRT,
VMOV, VADD, VSUB, VMUL, VNMUL, VDIV, VMLA, VMLS, VNMLA and VNMLS). The VFP
registers, FPSCR and FPEXC are cut functions, and so are the model's
floating-point functions (`FPAdd` and the rest, computed by `lift::vfp` for
the FPSCR value at run time); the overlay drops the Armv8 rule that makes a
short vector UNDEFINED and runs the model's operation once per element, with
the vector registers of the lift-time vector mode (`st.vec_len`,
`st.vec_reg`).
Single word and halfword accesses take any address unrotated (CP15 U set,
as the 3DS runs); LDM, STM, LDRD, STRD and SWP keep the low address bits
ignored. The hints (NOP, YIELD, WFE, WFI, SEV) stay in the MSR immediate
encoding, which tests the hint field at lift time: separate hint clauses
ahead of it would make its template split on too many bits.

`armv3.sail` is a delta overlay on `armv4t.sail` for the ARM60 in its
32-bit configuration (the 26-bit modes are out of scope), its changes
marked "v3:". `$relift profile v3` makes the generator read only the A32
groups: there is no T16 table and no unconditional group (condition 1111
is never, as on ARMv4T). The encodings are ARMv4T's without BX, the
halfword and signed byte transfers and the long multiplies; the
coprocessor encodings stay undefined. MUL and MLA take the ARM6 Booth
cycles, 1S + mI with m from the multiplier (1 for 0 and 1, m for
2^(2m-3) to 2^(2m-1)-1, 16 from 2^29), from the ARM6-family datasheets.
There is no Thumb bit: a CPSR restore leaves the CPU in ARM state. There is
no system mode; the datasheets call every unlisted mode value (11111 among
them) an unrecoverable state, which lifted code does not model: it keeps
the ARMv4T run-time mode rules. The other rules (R15 reads, the LDM and STM
edge cases, unaligned loads, SWP) are the ARM7TDMI's of `armv4t.sail` and
are not measured on an ARM60.

`xscale.sail` is a delta overlay on `armv5te.sail` for the Intel PXA27x,
its changes marked "xs:". `$relift profile xscale` keeps the ARMv5TE rules
and adds Intel Wireless MMX technology (iWMMXt) on coprocessors 0 and 1:
the data processing, transfer and load/store encodings as decode clauses
ahead of the model's coprocessor clauses (they fix the coprocessor field,
so other coprocessors keep the MCR and MRC hooks), with the wR0 to wR15
and control registers as cut functions (`__xs_WR`, `__xs_WRSet`,
`__xs_WC`, `__xs_WCSet`). The XScale DSP accumulator acc0 is wR0, as on
the PXA27x: MIA, MIAPH, MIAxy, MAR and MRA are TMIA, TMIAPH, TMIAxy, TMCRR
and TMRRC with wR0. Intel's Wireless MMX Developer Guide was not at hand:
rules that the PXA27x manual, Arm's DUI 0204H and sail-arm leave open are
the ones an unmodified QEMU 8.2.10 `qemu-arm -cpu pxa270` shows, marked
[oracle]; where one of those sources fixes a rule and QEMU differs, the
overlay follows the source, marked [qemu differs]. WLDR and WSTR come
before the generic LDC and STC clauses of `armv5te.sail`.

The functions in `src/cut.rs` are written by hand: register access in the
current mode and the user bank, the PSRs (the mode is a run-time value; a
mode change swaps the banked registers in the IR, see `rt.rs`), the PC and
branches, the condition guard, the software interrupt, and the bus accesses
and internal cycles that make the cycle cost. A read of `PSTATE.M` is refused,
so a model function that tests the mode must be replaced in the overlay, and
so is a write of a `PSTATE` field with no cut (it would vanish from the
template); the model's `PSTATE.T` writes are dropped because the Thumb bit's
changes go through the overlay's `__v4t_SetT`.

## Regenerate

From the repository root:

    cpus/arm32/gen/fetch-sail.sh "$DIR"
    cpus/arm32/gen/regen.sh "$DIR/lib" "$DIR/model"

`fetch-sail.sh` downloads the files the generator reads (listed with their
SHA-256 in `sources.txt`) from sail-arm at
`5416ef6b43e9527c38dc71fb752259c1d01a47e1` and rems-project/sail at
`c44944f11b71e5c9bd4b30cdbf79ea32f6dcf456`. CI runs both and fails when the
committed files differ. `try SAIL_LIB MODEL_SRC OVERLAY NAME...` prints the
template of named encodings or why it fails.
