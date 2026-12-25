/** ARMv6K (ARM11 MPCore, the Nintendo 3DS) overlay for the sail-arm v9.4-a
 * AArch32 model, a delta on armv5te.sail: the generator reads the base
 * overlay, drops the lines named by `$relift strike`, and adds this file.
 * The v6 changes are marked "v6:".
 */

$relift base armv5te.sail
$relift strike $relift profile v5te

$relift profile v6k

/** ---- Profile: the ARMv6K additions ---- */

/** v6: exclusives, byte reversal, extends, packing, saturation, the SIMD
 * add and subtract family with the GE flags, SEL, sum of absolute
 * differences, dual and most-significant-word multiplies, UMAAL, CPS, SRS,
 * RFE, SETEND, the v6K hints, MCRR and MRRC, BXJ (no Jazelle: BX). */
$relift allow LDREX_A1 STREX_A1 LDREXB_A1 STREXB_A1 LDREXH_A1 STREXH_A1 LDREXD_A1 STREXD_A1 CLREX_A1
$relift allow REV_A1 REV16_A1 REVSH_A1 SEL_A1 PKH_A1 SSAT_A1 USAT_A1 SSAT16_A1 USAT16_A1
$relift allow SXTB_A1 SXTH_A1 SXTB16_A1 SXTAB_A1 SXTAH_A1 SXTAB16_A1 UXTB_A1 UXTH_A1 UXTB16_A1 UXTAB_A1 UXTAH_A1 UXTAB16_A1
$relift allow SADD16_A1 SSUB16_A1 SASX_A1 SSAX_A1 SADD8_A1 SSUB8_A1 QADD16_A1 QSUB16_A1 QASX_A1 QSAX_A1 QADD8_A1 QSUB8_A1
$relift allow SHADD16_A1 SHSUB16_A1 SHASX_A1 SHSAX_A1 SHADD8_A1 SHSUB8_A1 UADD16_A1 USUB16_A1 UASX_A1 USAX_A1 UADD8_A1 USUB8_A1
$relift allow UQADD16_A1 UQSUB16_A1 UQASX_A1 UQSAX_A1 UQADD8_A1 UQSUB8_A1 UHADD16_A1 UHSUB16_A1 UHASX_A1 UHSAX_A1 UHADD8_A1 UHSUB8_A1
$relift allow USAD8_A1 USADA8_A1 SMLAD_A1 SMLSD_A1 SMLALD_A1 SMLSLD_A1 SMUAD_A1 SMUSD_A1 SMMUL_A1 SMMLA_A1 SMMLS_A1 UMAAL_A1
$relift allow CPS_A1 SRS_A1 RFE_A1 SETEND_A1 MCRR_A1 MRRC_A1 BXJ_A1
$relift allow CPS_T1 SETEND_T1 REV_T1 REV16_T1 REVSH_T1 SXTB_T1 SXTH_T1 UXTB_T1 UXTH_T1

/** v6: LDC and STC, sail-arm's CP14 DBGDTR forms (see `AArch32_SysRegWriteM`
 * in armv5te.sail), after the VFP's cp10 and cp11 forms. LDC (literal)
 * reads the PC as the other loads do. */
$relift allow LDC_i_A1 LDC_l_A1 STC_A1
$relift patch execute_aarch32_instrs_LDC_l_Op_A_txt Align(PC_read__1(), 4) ==> Align(R_read(15), 4)

/** v6K: MSR with an empty field mask is the hint space (NOP, YIELD, WFE,
 * WFI, SEV; other values are NOPs). It stays one encoding, MSR_i_A1, whose
 * template tests the field at lift time: separate hint clauses ahead of it
 * would make the MSR template split on 17 bits. */
$relift strike $relift patch decode_aarch32_instrs_MSR_i_A1enc_AS_txt throw(Error_See("Related encodings")) ==> ()
$relift patch decode_aarch32_instrs_MSR_i_A1enc_AS_txt throw(Error_See("Related encodings")) ==> __v6_HintSpace(imm12[7 .. 0])

/** ---- VFPv2 (the ARM11 MPCore's VFP11) ----
 * v6: single and double precision from the model's AArch32 VFP clauses:
 * VLDM, VSTM, VLDR, VSTR, the core and VFP register transfers, VMRS and
 * VMSR, VCVT between integers and floats and between single and double,
 * VCMP and VCMPE, VABS, VNEG, VSQRT, VMOV, VADD, VSUB, VMUL, VNMUL, VDIV,
 * VMLA, VMLS, VNMLA and VNMLS. These are the cp10 and cp11 CDP, LDC, STC,
 * MCR, MRC, MCRR and MRRC forms. The half-precision, fixed-point and
 * immediate forms (VFPv3) and Advanced SIMD are not on the VFP11. */
$relift allow VLDM_A1 VLDM_A2 VSTM_A1 VSTM_A2 VLDR_A1 VSTR_A1 VMRS_A1 VMSR_A1
$relift allow VMOV_s_A1 VMOV_rs_A1 VMOV_sr_A1 VMOV_r_A2
$relift allow VCVT_iv_A1 VCVT_ds_A1 VCMP_A1 VCMP_A2 VABS_A2 VNEG_A2 VSQRT_A1
$relift allow VADD_f_A2 VSUB_f_A2 VMUL_f_A2 VNMLA_A1 VNMLA_A2 VMLA_f_A2 VDIV_A1

/** The register file: D0 to D31 as `d0` to `d31` (the VFP11 has D0 to
 * D15), S(2k) and S(2k+1) the low and high halves of Dk. FPSCR is kept
 * as a mode part and a status part (`fpscr_ctrl`, `fpscr_stat`). */
val __v6_SRead : int -> bits(32)
val __v6_SSet : (int, bits(32)) -> unit
val __v6_DRead : int -> bits(64)
val __v6_DSet : (int, bits(64)) -> unit
val __v6_FPSCR : unit -> bits(32)
val __v6_SetFPSCR : bits(32) -> unit
val __v6_FPEXC : unit -> bits(32)
val __v6_SetFPEXC : bits(32) -> unit

function S_read n = __v6_SRead(n)

function S_set (n, value_name) = __v6_SSet(n, value_name)

function D_read n = __v6_DRead(n)

function D_set (n, value_name) = __v6_DSet(n, value_name)

function FPSCR_read__1 () = Mk_FPSCR_Type(__v6_FPSCR())

function FPSCR_read () = Mk_FPCRType(Zeros(32) @ __v6_FPSCR())

function FPSCR_write value_name = __v6_SetFPSCR(value_name.bits)

/** The runtime enables the VFP (CPACR cp10 and cp11 full access, FPEXC.EN
 * set); an Advanced SIMD form is UNDEFINED on the VFP11. */
function CheckVFPEnabled include_fpexc_check_name = ()

function CheckAdvSIMDOrVFPEnabled (include_fpexc_check_name, advsimd) = {
    if advsimd then {
        throw(Error_Undefined())
    };
    ()
}

/** The VFP11 has no half-precision instructions. */
function HaveFP16Ext () = false

/** Data accesses are little-endian (E is not modelled for them). */
function BigEndian acctype = false

/** VLDR, VSTR, VLDM and VSTM: word accesses with the low address bits
 * ignored (they fault on a console when not aligned; the fault is the
 * runtime's). */
function MemA_read (address, size) = {
    let data : bits(8 * 'size) = __v4t_read(address[31 .. 2] @ 0b00, size);
    return(data)
}

function MemA_set (address, size, value_name) = {
    __v4t_write(address[31 .. 2] @ 0b00, size, value_name)
}

/** VLDM and VSTM: the register list is a lift-time count, so the loop
 * runs over every register a list can hold with the ones past the count
 * skipped. A list past D31 or S31 is UNPREDICTABLE (refused). */
function execute_aarch32_instrs_VLDM_Op_A_txt (add, d, imm32, n, regs, single_regs, wback) = {
    if d + regs > 32 then {
        throw(Error_Unpredictable())
    };
    address : bits(32) = if add then R_read(n) else R_read(n) - imm32;
    foreach (r from 0 to 31 by 1 in inc) {
        if r < regs then {
            if single_regs then {
                S_set(d + r) = MemA_read(address, 4);
                address = address + 4
            } else {
                let word1 : bits(32) = MemA_read(address, 4);
                let word2 : bits(32) = MemA_read(address + 4, 4);
                address = address + 8;
                D_set(d + r) = word2 @ word1
            }
        }
    };
    if wback then {
        R_set(n) = if add then R_read(n) + imm32 else R_read(n) - imm32
    };
    ()
}

function execute_aarch32_instrs_VSTM_Op_A_txt (add, d, imm32, n, regs, single_regs, wback) = {
    if d + regs > 32 then {
        throw(Error_Unpredictable())
    };
    address : bits(32) = if add then R_read(n) else R_read(n) - imm32;
    foreach (r from 0 to 31 by 1 in inc) {
        if r < regs then {
            if single_regs then {
                MemA_set(address, 4) = S_read(d + r);
                address = address + 4
            } else {
                MemA_set(address, 4) = D_read(d + r)[31 .. 0];
                MemA_set(address + 4, 4) = D_read(d + r)[63 .. 32];
                address = address + 8
            }
        }
    };
    if wback then {
        R_set(n) = if add then R_read(n) + imm32 else R_read(n) - imm32
    };
    ()
}

/** VMRS and VMSR: FPSCR (with APSR_nzcv as the destination, its flags to
 * the CPSR), FPSID (the ARM11 MPCore's, 0x410120B4; writes ignored),
 * MVFR0 and MVFR1 (the VFP11's) and FPEXC (the runtime's: `arm.fpexc_read`
 * and `arm.fpexc_write`). Other registers are UNDEFINED. */
function execute_aarch32_instrs_VMRS_Op_AS_txt (reg, t) = {
    if reg == 0b0001 then {
        let f : bits(32) = __v6_FPSCR();
        if t == 15 then {
            PSTATE.N = f[31 .. 31];
            PSTATE.Z = f[30 .. 30];
            PSTATE.C = f[29 .. 29];
            PSTATE.V = f[28 .. 28]
        } else {
            R_set(t) = f
        }
    } else if reg == 0b0000 then {
        R_set(t) = 0x410120B4
    } else if reg == 0b0111 then {
        R_set(t) = 0x11111111
    } else if reg == 0b0110 then {
        R_set(t) = 0x00000000
    } else if reg == 0b1000 then {
        R_set(t) = __v6_FPEXC()
    } else {
        throw(Error_Undefined())
    }
}

function decode_aarch32_instrs_VMSR_A1enc_AS_txt (cond, reg, Rt) = {
    if ConditionPassed() then {
        execute_aarch32_instrs_VMSR_Op_AS_txt(reg, UInt(Rt))
    };
    ()
}

function execute_aarch32_instrs_VMSR_Op_AS_txt (reg, t) = {
    if reg == 0b0001 then {
        __v6_SetFPSCR(R_read(t))
    } else if reg == 0b1000 then {
        __v6_SetFPEXC(R_read(t))
    } else if reg == 0b0000 then {
        ()
    } else {
        throw(Error_Undefined())
    }
}

/** VLDR with the PC as the base reads it as the other loads do (the
 * address of the instruction plus 8, word-aligned). */
$relift patch execute_aarch32_instrs_VLDR_Op_A_txt Align(PC_read__1(), 4) ==> Align(R_read(15), 4)

/** VCVT between integers and floats: the opc2 values the VFP11 lacks
 * (fixed point and half precision) are UNDEFINED. */
$relift patch decode_aarch32_instrs_VCVT_iv_A1enc_A_txt throw(Error_See("Related encodings")) ==> throw(Error_Undefined())

/** VLDR and VSTR decode ahead of VLDM and VSTM (whose clauses also take
 * their words), so a VLDM template splits only on P and W. The 64-bit
 * transfers VMOV (two core registers and a double or two singles) share
 * VLDM's and VSTM's words with P, U and W zero: the VLDM and VSTM
 * templates run them (D set and the transfer's fixed low bits), the other
 * words are UNDEFINED. The register count is a lift-time value. */
$relift drop_clause __DecodeA32_SysASIMDFP decode_aarch32_instrs_VLDR_A1enc_A_txt(
$relift drop_clause __DecodeA32_SysASIMDFP decode_aarch32_instrs_VSTR_A1enc_A_txt(
$relift drop_clause __DecodeA32_SysASIMDFP decode_aarch32_instrs_VMOV_d_A1enc_A_txt(
$relift drop_clause __DecodeA32_SysASIMDFP decode_aarch32_instrs_VMOV_ss_A1enc_A_txt(
$relift patch decode_aarch32_instrs_VLDM_A1enc_A_txt throw(Error_See("Related encodings")) ==> if D == 0b1 & imm8[7 .. 6] == 0b00 & [imm8[4]] == 0b1 then decode_aarch32_instrs_VMOV_d_A1enc_A_txt(cond, 0b1, Rn, Vd, [imm8[5]], imm8[3 .. 0]) else throw(Error_Undefined())
$relift patch decode_aarch32_instrs_VLDM_A2enc_A_txt throw(Error_See("Related encodings")) ==> if D == 0b1 & imm8[7 .. 6] == 0b00 & [imm8[4]] == 0b1 then decode_aarch32_instrs_VMOV_ss_A1enc_A_txt(cond, 0b1, Rn, Vd, [imm8[5]], imm8[3 .. 0]) else throw(Error_Undefined())
$relift patch decode_aarch32_instrs_VSTM_A1enc_A_txt throw(Error_See("Related encodings")) ==> if D == 0b1 & imm8[7 .. 6] == 0b00 & [imm8[4]] == 0b1 then decode_aarch32_instrs_VMOV_d_A1enc_A_txt(cond, 0b0, Rn, Vd, [imm8[5]], imm8[3 .. 0]) else throw(Error_Undefined())
$relift patch decode_aarch32_instrs_VSTM_A2enc_A_txt throw(Error_See("Related encodings")) ==> if D == 0b1 & imm8[7 .. 6] == 0b00 & [imm8[4]] == 0b1 then decode_aarch32_instrs_VMOV_ss_A1enc_A_txt(cond, 0b0, Rn, Vd, [imm8[5]], imm8[3 .. 0]) else throw(Error_Undefined())
$relift patch decode_aarch32_instrs_VLDM_A1enc_A_txt execute_aarch32_instrs_VLDM_Op_A_txt(add, d, imm32, n, regs, single_regs, wback) ==> if not_bool((P == 0b0 & U == 0b0) & W == 0b0) then execute_aarch32_instrs_VLDM_Op_A_txt(add, d, imm32, n, regs, single_regs, wback)
$relift patch decode_aarch32_instrs_VLDM_A2enc_A_txt execute_aarch32_instrs_VLDM_Op_A_txt(add, d, imm32, n, regs, single_regs, wback) ==> if not_bool((P == 0b0 & U == 0b0) & W == 0b0) then execute_aarch32_instrs_VLDM_Op_A_txt(add, d, imm32, n, regs, single_regs, wback)
$relift patch decode_aarch32_instrs_VSTM_A1enc_A_txt execute_aarch32_instrs_VSTM_Op_A_txt(add, d, imm32, n, regs, single_regs, wback) ==> if not_bool((P == 0b0 & U == 0b0) & W == 0b0) then execute_aarch32_instrs_VSTM_Op_A_txt(add, d, imm32, n, regs, single_regs, wback)
$relift patch decode_aarch32_instrs_VSTM_A2enc_A_txt execute_aarch32_instrs_VSTM_Op_A_txt(add, d, imm32, n, regs, single_regs, wback) ==> if not_bool((P == 0b0 & U == 0b0) & W == 0b0) then execute_aarch32_instrs_VSTM_Op_A_txt(add, d, imm32, n, regs, single_regs, wback)
$relift patch decode_aarch32_instrs_V*M_A1enc_A_txt let 'regs = DIV(UInt(imm8), 2); ==> let regs : int = DIV(UInt(imm8), 2);
$relift patch decode_aarch32_instrs_V*M_A2enc_A_txt let 'regs = UInt(imm8); ==> let regs : int = UInt(imm8);

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, bitone, _, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, _, _, _, _, _, _, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111 & SEE < 3502) = {
    SEE = 3502;
    let cond = Slice(__opcode, 28, 4);
    let U = Slice(__opcode, 23, 1);
    let D = Slice(__opcode, 22, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let size = Slice(__opcode, 8, 2);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_VLDR_A1enc_A_txt(cond, U, D, Rn, Vd, size, imm8)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, bitone, _, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, _, _, _, _, _, _, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111 & SEE < 3736) = {
    SEE = 3736;
    let cond = Slice(__opcode, 28, 4);
    let U = Slice(__opcode, 23, 1);
    let D = Slice(__opcode, 22, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let size = Slice(__opcode, 8, 2);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_VSTR_A1enc_A_txt(cond, U, D, Rn, Vd, size, imm8)
}

/** FPSCR.RMode at run time: the FP cut takes FPRounding_TIEAWAY, which no
 * VFP11 instruction selects, as "the FPSCR's rounding mode". */
function FPRoundingMode fpcr = FPRounding_TIEAWAY

/** ---- Short vectors ----
 * v6: with FPSCR.LEN and STRIDE not zero, an arithmetic instruction whose
 * destination is not in bank 0 (S0 to S7, D0 to D3) runs once per element:
 * the destination and first operand step by the stride within their bank,
 * the second operand too unless it is in bank 0 (a scalar). The vector
 * mode is the lift-time one of the cut (`st.vec_len`, `st.vec_reg`): a
 * block lifted for it leaves through a guard when FPSCR has another one.
 * The model's decoders make any vector mode UNDEFINED (Armv8); the patch
 * below removes that check. */
$relift patch decode_aarch32_instrs_V*_txt if FPSCR_read__1()[length] != 0b000 | FPSCR_read__1()[Stride] != 0b00 then {\n            throw(Error_Undefined())\n        }; ==> ();

val __v6_VecLen : (int, int) -> int
val __v6_VecReg : (int, int, int) -> int
val __v6_VecRegM : (int, int, int) -> int

$relift patch decode_aarch32_instrs_VADD_f_A2enc_A_txt execute_aarch32_instrs_VADD_f_Op_A_txt( ==> __v6_VecVADD(
val __v6_VecVADD : (bool, int, int, int, int, int, int) -> unit
function __v6_VecVADD (advsimd, d, elements, esize, m, n, regs) = {
    let len : int = __v6_VecLen(d, esize);
    execute_aarch32_instrs_VADD_f_Op_A_txt(advsimd, d, elements, esize, m, n, regs);
    foreach (i from 1 to 7 by 1 in inc) {
        if i < len then {
            execute_aarch32_instrs_VADD_f_Op_A_txt(advsimd, __v6_VecReg(d, i, esize), elements, esize, __v6_VecRegM(m, i, esize), __v6_VecReg(n, i, esize), regs)
        }
    };
    ()
}

$relift patch decode_aarch32_instrs_VSUB_f_A2enc_A_txt execute_aarch32_instrs_VSUB_f_Op_A_txt( ==> __v6_VecVSUB(
val __v6_VecVSUB : (bool, int, int, int, int, int, int) -> unit
function __v6_VecVSUB (advsimd, d, elements, esize, m, n, regs) = {
    let len : int = __v6_VecLen(d, esize);
    execute_aarch32_instrs_VSUB_f_Op_A_txt(advsimd, d, elements, esize, m, n, regs);
    foreach (i from 1 to 7 by 1 in inc) {
        if i < len then {
            execute_aarch32_instrs_VSUB_f_Op_A_txt(advsimd, __v6_VecReg(d, i, esize), elements, esize, __v6_VecRegM(m, i, esize), __v6_VecReg(n, i, esize), regs)
        }
    };
    ()
}

$relift patch decode_aarch32_instrs_VMUL_f_A2enc_A_txt execute_aarch32_instrs_VMUL_f_Op_A_txt( ==> __v6_VecVMUL(
val __v6_VecVMUL : (bool, int, int, int, int, int, int) -> unit
function __v6_VecVMUL (advsimd, d, elements, esize, m, n, regs) = {
    let len : int = __v6_VecLen(d, esize);
    execute_aarch32_instrs_VMUL_f_Op_A_txt(advsimd, d, elements, esize, m, n, regs);
    foreach (i from 1 to 7 by 1 in inc) {
        if i < len then {
            execute_aarch32_instrs_VMUL_f_Op_A_txt(advsimd, __v6_VecReg(d, i, esize), elements, esize, __v6_VecRegM(m, i, esize), __v6_VecReg(n, i, esize), regs)
        }
    };
    ()
}

$relift patch decode_aarch32_instrs_VMLA_f_A2enc_A_txt execute_aarch32_instrs_VMLA_f_Op_A_txt( ==> __v6_VecVMLA(
val __v6_VecVMLA : (bool, bool, int, int, int, int, int, int) -> unit
function __v6_VecVMLA (add, advsimd, d, elements, esize, m, n, regs) = {
    let len : int = __v6_VecLen(d, esize);
    execute_aarch32_instrs_VMLA_f_Op_A_txt(add, advsimd, d, elements, esize, m, n, regs);
    foreach (i from 1 to 7 by 1 in inc) {
        if i < len then {
            execute_aarch32_instrs_VMLA_f_Op_A_txt(add, advsimd, __v6_VecReg(d, i, esize), elements, esize, __v6_VecRegM(m, i, esize), __v6_VecReg(n, i, esize), regs)
        }
    };
    ()
}

$relift patch decode_aarch32_instrs_VDIV_A1enc_A_txt execute_aarch32_instrs_VDIV_Op_A_txt( ==> __v6_VecVDIV(
val __v6_VecVDIV : (int, int, int, int) -> unit
function __v6_VecVDIV (d, esize, m, n) = {
    let len : int = __v6_VecLen(d, esize);
    execute_aarch32_instrs_VDIV_Op_A_txt(d, esize, m, n);
    foreach (i from 1 to 7 by 1 in inc) {
        if i < len then {
            execute_aarch32_instrs_VDIV_Op_A_txt(__v6_VecReg(d, i, esize), esize, __v6_VecRegM(m, i, esize), __v6_VecReg(n, i, esize))
        }
    };
    ()
}

$relift patch decode_aarch32_instrs_VNMLA_A1enc_A_txt execute_aarch32_instrs_VNMLA_Op_A_txt( ==> __v6_VecVNMLA(
val __v6_VecVNMLA : (int, int, int, int, VFPNegMul) -> unit
function __v6_VecVNMLA (d, esize, m, n, vtype) = {
    let len : int = __v6_VecLen(d, esize);
    execute_aarch32_instrs_VNMLA_Op_A_txt(d, esize, m, n, vtype);
    foreach (i from 1 to 7 by 1 in inc) {
        if i < len then {
            execute_aarch32_instrs_VNMLA_Op_A_txt(__v6_VecReg(d, i, esize), esize, __v6_VecRegM(m, i, esize), __v6_VecReg(n, i, esize), vtype)
        }
    };
    ()
}

$relift patch decode_aarch32_instrs_VNMLA_A2enc_A_txt execute_aarch32_instrs_VNMLA_Op_A_txt( ==> __v6_VecVNMUL(
val __v6_VecVNMUL : (int, int, int, int, VFPNegMul) -> unit
function __v6_VecVNMUL (d, esize, m, n, vtype) = {
    let len : int = __v6_VecLen(d, esize);
    execute_aarch32_instrs_VNMLA_Op_A_txt(d, esize, m, n, vtype);
    foreach (i from 1 to 7 by 1 in inc) {
        if i < len then {
            execute_aarch32_instrs_VNMLA_Op_A_txt(__v6_VecReg(d, i, esize), esize, __v6_VecRegM(m, i, esize), __v6_VecReg(n, i, esize), vtype)
        }
    };
    ()
}

$relift patch decode_aarch32_instrs_VABS_A2enc_A_txt execute_aarch32_instrs_VABS_Op_A_txt( ==> __v6_VecVABS(
val __v6_VecVABS : (bool, int, int, int, bool, int, int) -> unit
function __v6_VecVABS (advsimd, d, elements, esize, floating_point, m, regs) = {
    let len : int = __v6_VecLen(d, esize);
    execute_aarch32_instrs_VABS_Op_A_txt(advsimd, d, elements, esize, floating_point, m, regs);
    foreach (i from 1 to 7 by 1 in inc) {
        if i < len then {
            execute_aarch32_instrs_VABS_Op_A_txt(advsimd, __v6_VecReg(d, i, esize), elements, esize, floating_point, __v6_VecRegM(m, i, esize), regs)
        }
    };
    ()
}

$relift patch decode_aarch32_instrs_VNEG_A2enc_A_txt execute_aarch32_instrs_VNEG_Op_A_txt( ==> __v6_VecVNEG(
val __v6_VecVNEG : (bool, int, int, int, bool, int, int) -> unit
function __v6_VecVNEG (advsimd, d, elements, esize, floating_point, m, regs) = {
    let len : int = __v6_VecLen(d, esize);
    execute_aarch32_instrs_VNEG_Op_A_txt(advsimd, d, elements, esize, floating_point, m, regs);
    foreach (i from 1 to 7 by 1 in inc) {
        if i < len then {
            execute_aarch32_instrs_VNEG_Op_A_txt(advsimd, __v6_VecReg(d, i, esize), elements, esize, floating_point, __v6_VecRegM(m, i, esize), regs)
        }
    };
    ()
}

$relift patch decode_aarch32_instrs_VSQRT_A1enc_A_txt execute_aarch32_instrs_VSQRT_Op_A_txt( ==> __v6_VecVSQRT(
val __v6_VecVSQRT : (int, int, int) -> unit
function __v6_VecVSQRT (d, esize, m) = {
    let len : int = __v6_VecLen(d, esize);
    execute_aarch32_instrs_VSQRT_Op_A_txt(d, esize, m);
    foreach (i from 1 to 7 by 1 in inc) {
        if i < len then {
            execute_aarch32_instrs_VSQRT_Op_A_txt(__v6_VecReg(d, i, esize), esize, __v6_VecRegM(m, i, esize))
        }
    };
    ()
}

$relift patch decode_aarch32_instrs_VMOV_r_A2enc_A_txt execute_aarch32_instrs_VMOV_r_Op_A_txt( ==> __v6_VecVMOV(
val __v6_VecVMOV : (bool, int, int, int, bool) -> unit
function __v6_VecVMOV (advsimd, d, m, regs, single_register) = {
    let esize : int = if single_register then 32 else 64;
    let len : int = __v6_VecLen(d, esize);
    execute_aarch32_instrs_VMOV_r_Op_A_txt(advsimd, d, m, regs, single_register);
    foreach (i from 1 to 7 by 1 in inc) {
        if i < len then {
            execute_aarch32_instrs_VMOV_r_Op_A_txt(advsimd, __v6_VecReg(d, i, esize), __v6_VecRegM(m, i, esize), regs, single_register)
        }
    };
    ()
}

/** ---- Cut functions (cpus/arm32/gen/src/cut.rs) ---- */

val __v6_ExclLoad : forall 'size, 'size in {1, 2, 4, 8}. (bits(32), int('size)) -> bits(64)
val __v6_ExclStore : forall 'size, 'size in {1, 2, 4, 8}. (bits(32), int('size), bits(64)) -> bits(32)
val __v6_Clrex : unit -> unit
val __v6_Hint : int -> unit
val __v6_CPWrite64 : (bits(9), bits(64)) -> unit
val __v6_CPRead64 : bits(9) -> bits(64)
val __v6_CPS : (bits(3), bits(3), bits(6)) -> unit
val __v6_ReturnFrom : (bits(32), bits(32)) -> unit

/** ---- Memory ----
 * v6: the ARM11 MPCore runs with CP15 control bit U set (the 3DS kernel
 * and Linux both set it): single word and halfword loads and stores take
 * any address, unrotated. LDM, STM, LDRD, STRD and SWP keep the low
 * address bits ignored (they fault on a console; the fault is the
 * runtime's). */

function MemU_read (address, size) = {
    let data : bits(8 * 'size) = __v4t_read(address, size);
    __v4t_internal(1);
    return(data)
}

function MemU_set (address, size, value_name) = {
    __v4t_write(address, size, value_name)
}

function __v4t_LoadH address = {
    let data : bits(16) = __v4t_read(address, 2);
    __v4t_internal(1);
    return(ZeroExtend(data, 32))
}

function __v4t_LoadSH address = {
    let data : bits(16) = __v4t_read(address, 2);
    __v4t_internal(1);
    return(SignExtend(data, 32))
}

/** ---- Exclusives ----
 * The monitor is the runtime's: `arm.excl_load` loads and marks the
 * address, `arm.excl_store` stores only if the mark holds and gives the
 * status (0 stored, 1 not), `arm.clrex` drops the mark. The data is
 * little-endian (E is not modelled for data accesses). */

function execute_aarch32_instrs_LDREX_Op_A_txt (imm32, n, t) = {
    R_set(t) = __v6_ExclLoad(R_read(n) + imm32, 4)[31 .. 0]
}

function execute_aarch32_instrs_LDREXB_Op_A_txt (n, t) = {
    R_set(t) = ZeroExtend(__v6_ExclLoad(R_read(n), 1)[7 .. 0], 32)
}

function execute_aarch32_instrs_LDREXH_Op_A_txt (n, t) = {
    R_set(t) = ZeroExtend(__v6_ExclLoad(R_read(n), 2)[15 .. 0], 32)
}

function execute_aarch32_instrs_LDREXD_Op_A_txt (n, t, t2) = {
    let v : bits(64) = __v6_ExclLoad(R_read(n), 8);
    R_set(t) = v[31 .. 0];
    R_set(t2) = v[63 .. 32]
}

function execute_aarch32_instrs_STREX_Op_A_txt (d, imm32, n, t) = {
    R_set(d) = __v6_ExclStore(R_read(n) + imm32, 4, ZeroExtend(R_read(t), 64))
}

function execute_aarch32_instrs_STREXB_Op_A_txt (d, n, t) = {
    R_set(d) = __v6_ExclStore(R_read(n), 1, ZeroExtend(R_read(t)[7 .. 0], 64))
}

function execute_aarch32_instrs_STREXH_Op_A_txt (d, n, t) = {
    R_set(d) = __v6_ExclStore(R_read(n), 2, ZeroExtend(R_read(t)[15 .. 0], 64))
}

function execute_aarch32_instrs_STREXD_Op_A_txt (d, n, t, t2) = {
    R_set(d) = __v6_ExclStore(R_read(n), 8, R_read(t2) @ R_read(t))
}

function execute_aarch32_instrs_CLREX_Op_A_txt () = {
    __v6_Clrex()
}

/** ---- Hints ----
 * YIELD, WFE, WFI and SEV call the runtime (`arm.yield`, `arm.wfe`,
 * `arm.wfi`, `arm.sev`) and end the block at a sync point (see the MSR
 * patch above). */

val __v6_HintSpace : bits(8) -> unit
function __v6_HintSpace op = {
    if op == 0x01 then __v6_Hint(0)
    else if op == 0x02 then __v6_Hint(1)
    else if op == 0x03 then __v6_Hint(2)
    else if op == 0x04 then __v6_Hint(3)
    else ()
}

/** SETEND: no SCTLR check on ARMv6. */
function execute_aarch32_instrs_SETEND_Op_A_txt set_bigend = {
    PSTATE.E = if set_bigend then 0b1 else 0b0
}

/** ---- Coprocessor 64-bit transfers ----
 * MCRR and MRRC go to the runtime's hook with the register key
 * coproc[0] @ opc1 @ CRm; Rt is the low word, Rt2 the high one. */

function decode_aarch32_instrs_MCRR_A1enc_A_txt (cond, Rt2, Rt, coproc, opc1, CRm) = {
    if ConditionPassed() then {
        __v6_CPWrite64((coproc[0 .. 0] @ opc1) @ CRm, R_read(UInt(Rt2)) @ R_read(UInt(Rt)))
    };
    ()
}

function decode_aarch32_instrs_MRRC_A1enc_A_txt (cond, Rt2, Rt, coproc, opc1, CRm) = {
    if ConditionPassed() then {
        let v : bits(64) = __v6_CPRead64((coproc[0 .. 0] @ opc1) @ CRm);
        R_set(UInt(Rt)) = v[31 .. 0];
        R_set(UInt(Rt2)) = v[63 .. 32]
    };
    ()
}

/** ---- Modes ---- */

/** CPS: the A, I and F bits set or cleared and the mode changed, outside
 * user mode (in user mode nothing happens). */
function execute_aarch32_instrs_CPS_OpT_AS_txt (affectA, affectF, affectI, changemode, disable, enable, mode) = {
    let aif : bits(3) = ((if affectA then 0b1 else 0b0) @ (if affectI then 0b1 else 0b0)) @ (if affectF then 0b1 else 0b0);
    let set : bits(3) = if disable then aif else 0b000;
    let clear : bits(3) = if enable then aif else 0b000;
    let m : bits(6) = if changemode then 0b1 @ mode else 0b000000;
    __v6_CPS(set, clear, m)
}

/** SRS: LR and SPSR of the current mode stored to the stack of the mode
 * in the encoding, whose R13 is banked (`Rmode_read` with a static mode).
 * In user and system mode (UNPREDICTABLE) the CPSR is stored for the
 * SPSR. */
function execute_aarch32_instrs_SRS_OpA_AS_txt (increment_name, mode, wback, wordhigher) = {
    let base : bits(32) = Rmode_read(13, mode);
    address : bits(32) = if increment_name then base else base - 8;
    if wordhigher then {
        address = address + 4
    };
    __v4t_write(address[31 .. 2] @ 0b00, 4, R_read(14));
    __v4t_write((address + 4)[31 .. 2] @ 0b00, 4, __v4t_SPSR());
    if wback then {
        Rmode_set(13, mode) = if increment_name then base + 8 else base - 8
    };
    ()
}

/** RFE: PC and CPSR loaded from two words; the restored CPSR selects the
 * state for the branch. */
function execute_aarch32_instrs_RFE_Op_AS_txt (increment_name, n, wback, wordhigher) = {
    address : bits(32) = if increment_name then R_read(n) else R_read(n) - 8;
    if wordhigher then {
        address = address + 4
    };
    let new_pc_value : bits(32) = __v4t_read(address[31 .. 2] @ 0b00, 4);
    let spsr : bits(32) = __v4t_read((address + 4)[31 .. 2] @ 0b00, 4);
    __v4t_internal(1);
    if wback then {
        R_set(n) = if increment_name then R_read(n) + 8 else R_read(n) - 8
    };
    __v6_ReturnFrom(new_pc_value, spsr)
}