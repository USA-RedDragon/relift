/** ARMv7-A (Cortex-A9, user mode) overlay for the sail-arm v9.4-a AArch32
 * model, a delta on armv6k.sail: the generator reads the base overlay,
 * drops the lines named by `$relift strike`, and adds this file. The v7
 * changes are marked "v7:".
 */

$relift base armv6k.sail
$relift strike $relift profile v6k

$relift profile v7

/** ---- Profile: the ARMv7-A additions ---- */

/** v7: MOVW and MOVT, the bitfield instructions, RBIT, MLS, the barriers,
 * PLI, and the VFPv3 immediate VMOV. */
$relift allow MOV_i_A2 MOVT_A1 BFI_A1 BFC_A1 UBFX_A1 SBFX_A1 RBIT_A1 MLS_A1
$relift allow DMB_A1 DSB_A1 ISB_A1 PLI_i_A1 PLI_r_A1
$relift allow VMOV_i_A2

/** ---- VFPv3-D32 (the Cortex-A9's VFP) ----
 * v7: the VFPv2 forms of armv6k.sail over D0 to D31, plus the immediate
 * VMOV and VCVT between floating point and fixed point (16 or 32 bits,
 * any number of fraction bits); the fixed-point words of the VCVT_iv
 * clauses reach VCVT_xv by the model's `Error_See`. */
$relift allow VCVT_xv_A1 VCVT_xv_T1
$relift strike $relift patch decode_aarch32_instrs_VCVT_iv_A1enc_A_txt throw(Error_See("Related encodings")) ==> throw(Error_Undefined())

/** v7: VCVT from fixed point rounds by FPSCR.RMode (the ARMv7 rule; the
 * Armv8 model rounds to nearest). */
$relift patch execute_aarch32_instrs_VCVT_xv_Op_A_txt FPRounding_TIEEVEN ==> FPRoundingMode(FPSCR_read())

/** v7: in user mode VMRS and VMSR reach only FPSCR (with APSR_nzcv as the
 * destination, its flags to the CPSR); FPSID, MVFR0, MVFR1 and FPEXC need
 * PL1 and are UNDEFINED. */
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
    } else {
        throw(Error_Undefined())
    }
}

function execute_aarch32_instrs_VMSR_Op_AS_txt (reg, t) = {
    if reg == 0b0001 then {
        __v6_SetFPSCR(R_read(t))
    } else {
        throw(Error_Undefined())
    }
}

/** v7: the Cortex-A9's VFPv3 keeps the short vectors (MVFR0.ShortVecs
 * is 1), as armv6k.sail runs them. */

/** ---- Advanced SIMD (NEON v1, the Cortex-A9's MPE) ----
 * v7: the integer, polynomial and single-precision lane operations, the
 * element and structure loads and stores, the permutes, VTBL and VTBX,
 * VEXT, VDUP and the immediate forms, in A32 (condition 1111) and Thumb
 * state. Q registers are D register pairs; the input registers of an
 * instruction (`Din`, `Qin`) are the values before it (`st.d_in`). The
 * floating-point lane operations take the Standard FPSCR value (flush to
 * zero, default NaN, round to nearest), whose cumulative bits still go to
 * FPSCR; a saturation sets FPSCR.QC (`st.set_qc`). Fused multiply-add,
 * the half-precision conversions and the Armv8 additions are not on the
 * Cortex-A9. */
$relift allow VABA_A1 VABA_A2 VABD_f_A1 VABD_i_A1 VABD_i_A2 VABS_A1 VACGE_A1 VADDHN_A1 VADDL_A1 VADD_f_A1
$relift allow VADD_i_A1 VAND_r_A1 VBIC_i_A1 VBIC_i_A2 VBIC_r_A1 VBIF_A1 VCEQ_i_A1 VCEQ_r_A1 VCEQ_r_A2
$relift allow VCGE_i_A1 VCGE_r_A1 VCGE_r_A2 VCGT_i_A1 VCGT_r_A1 VCGT_r_A2 VCLE_i_A1 VCLS_A1 VCLT_i_A1
$relift allow VCLZ_A1 VCNT_A1 VCVT_is_A1 VCVT_xs_A1 VDUP_s_A1 VEOR_A1 VEXT_A1 VHADD_A1 VLD1_1_A1 VLD1_1_A2
$relift allow VLD1_1_A3 VLD1_a_A1 VLD1_m_A1 VLD1_m_A2 VLD1_m_A3 VLD1_m_A4 VLD2_1_A1 VLD2_1_A2 VLD2_1_A3
$relift allow VLD2_a_A1 VLD2_m_A1 VLD2_m_A2 VLD3_1_A1 VLD3_1_A2 VLD3_1_A3 VLD3_a_A1 VLD3_m_A1 VLD4_1_A1
$relift allow VLD4_1_A2 VLD4_1_A3 VLD4_a_A1 VLD4_m_A1 VMAX_f_A1 VMAX_i_A1 VMLA_f_A1 VMLA_i_A1 VMLA_i_A2
$relift allow VMLA_s_A1 VMLA_s_A2 VMOVL_A1 VMOVN_A1 VMOV_i_A1 VMOV_i_A3 VMOV_i_A4 VMOV_i_A5 VMUL_f_A1
$relift allow VMUL_i_A1 VMUL_i_A2 VMUL_s_A1 VMUL_s_A2 VMVN_i_A1 VMVN_i_A2 VMVN_i_A3 VMVN_r_A1 VNEG_A1
$relift allow VORN_r_A1 VORR_i_A1 VORR_i_A2 VORR_r_A1 VPADAL_A1 VPADDL_A1 VPADD_f_A1 VPADD_i_A1 VPMAX_f_A1
$relift allow VPMAX_i_A1 VQABS_A1 VQADD_A1 VQDMLAL_A1 VQDMLAL_A2 VQDMLSL_A1 VQDMLSL_A2 VQDMULH_A1 VQDMULH_A2
$relift allow VQDMULL_A1 VQDMULL_A2 VQMOVN_A1 VQNEG_A1 VQRDMULH_A1 VQRDMULH_A2 VQRSHL_A1 VQRSHRN_A1 VQSHL_i_A1
$relift allow VQSHL_r_A1 VQSHRN_A1 VQSUB_A1 VRADDHN_A1 VRECPE_A1 VRECPS_A1 VREV16_A1 VRHADD_A1 VRSHL_A1
$relift allow VRSHRN_A1 VRSHR_A1 VRSQRTE_A1 VRSQRTS_A1 VRSRA_A1 VRSUBHN_A1 VSHLL_A1 VSHLL_A2 VSHL_i_A1
$relift allow VSHL_r_A1 VSHRN_A1 VSHR_A1 VSLI_A1 VSRA_A1 VSRI_A1 VST1_1_A1 VST1_1_A2 VST1_1_A3 VST1_m_A1
$relift allow VST1_m_A2 VST1_m_A3 VST1_m_A4 VST2_1_A1 VST2_1_A2 VST2_1_A3 VST2_m_A1 VST2_m_A2 VST3_1_A1
$relift allow VST3_1_A2 VST3_1_A3 VST3_m_A1 VST4_1_A1 VST4_1_A2 VST4_1_A3 VST4_m_A1 VSUBHN_A1 VSUBL_A1
$relift allow VSUB_f_A1 VSUB_i_A1 VSWP_A1 VTBL_A1 VTRN_A1 VTST_A1 VUZP_A1 VZIP_A1 VDUP_r_A1
$relift allow VABA_T1 VABA_T2 VABD_f_T1 VABD_i_T1 VABD_i_T2 VACGE_T1 VADDHN_T1 VADDL_T1 VADD_i_T1 VAND_r_T1
$relift allow VBIC_i_T1 VBIC_i_T2 VBIC_r_T1 VBIF_T1 VCEQ_i_T1 VCEQ_r_T1 VCEQ_r_T2 VCGE_i_T1 VCGE_r_T1
$relift allow VCGE_r_T2 VCGT_i_T1 VCGT_r_T1 VCGT_r_T2 VCLE_i_T1 VCLS_T1 VCLT_i_T1 VCLZ_T1 VCNT_T1 VCVT_is_T1
$relift allow VCVT_xs_T1 VDUP_r_T1 VDUP_s_T1 VEOR_T1 VEXT_T1 VHADD_T1 VLD1_1_T1 VLD1_1_T2 VLD1_1_T3 VLD1_a_T1
$relift allow VLD1_m_T1 VLD1_m_T2 VLD1_m_T3 VLD1_m_T4 VLD2_1_T1 VLD2_1_T2 VLD2_1_T3 VLD2_a_T1 VLD2_m_T1
$relift allow VLD2_m_T2 VLD3_1_T1 VLD3_1_T2 VLD3_1_T3 VLD3_a_T1 VLD3_m_T1 VLD4_1_T1 VLD4_1_T2 VLD4_1_T3
$relift allow VLD4_a_T1 VLD4_m_T1 VMAX_f_T1 VMAX_i_T1 VMLA_i_T1 VMLA_i_T2 VMLA_s_T1 VMLA_s_T2 VMOVL_T1
$relift allow VMOVN_T1 VMOV_d_T1 VMOV_i_T1 VMOV_i_T3 VMOV_i_T4 VMOV_i_T5 VMOV_ss_T1 VMUL_i_T1 VMUL_i_T2
$relift allow VMUL_s_T1 VMUL_s_T2 VMVN_i_T1 VMVN_i_T2 VMVN_i_T3 VMVN_r_T1 VORN_r_T1 VORR_i_T1 VORR_i_T2
$relift allow VORR_r_T1 VPADAL_T1 VPADDL_T1 VPADD_f_T1 VPADD_i_T1 VPMAX_f_T1 VPMAX_i_T1 VQABS_T1 VQADD_T1
$relift allow VQDMLAL_T1 VQDMLAL_T2 VQDMLSL_T1 VQDMLSL_T2 VQDMULH_T1 VQDMULH_T2 VQDMULL_T1 VQDMULL_T2
$relift allow VQMOVN_T1 VQNEG_T1 VQRDMULH_T1 VQRDMULH_T2 VQRSHL_T1 VQRSHRN_T1 VQSHL_i_T1 VQSHL_r_T1 VQSHRN_T1
$relift allow VQSUB_T1 VRADDHN_T1 VRECPE_T1 VRECPS_T1 VREV16_T1 VRHADD_T1 VRSHL_T1 VRSHRN_T1 VRSHR_T1
$relift allow VRSQRTE_T1 VRSQRTS_T1 VRSRA_T1 VRSUBHN_T1 VSHLL_T1 VSHLL_T2 VSHL_i_T1 VSHL_r_T1 VSHRN_T1
$relift allow VSHR_T1 VSLI_T1 VSRA_T1 VSRI_T1 VST1_1_T1 VST1_1_T2 VST1_1_T3 VST1_m_T1 VST1_m_T2 VST1_m_T3
$relift allow VST1_m_T4 VST2_1_T1 VST2_1_T2 VST2_1_T3 VST2_m_T1 VST2_m_T2 VST3_1_T1 VST3_1_T2 VST3_1_T3
$relift allow VST3_m_T1 VST4_1_T1 VST4_1_T2 VST4_1_T3 VST4_m_T1 VSUBHN_T1 VSUBL_T1 VSUB_i_T1 VSWP_T1
$relift allow VTBL_T1 VTRN_T1 VTST_T1 VUZP_T1 VZIP_T1

/** v7: the Cortex-A9 has the half-precision extension (MVFR1 FPHP and
 * SIMDHP): VCVTB and VCVTT between half and single precision,
 * and the Advanced SIMD VCVT between half and single precision, each
 * with FPSCR.AHP's alternative format. Half to and from double precision
 * (VFPv4 and later) is UNDEFINED. */
$relift allow VCVTB_A1 VCVTB_T1 VCVT_hs_A1 VCVT_hs_T1
$relift patch decode_aarch32_instrs_VCVTB_*_txt let uses_double : bool = sz == 0b1; ==> if sz == 0b1 then {\n            throw(Error_Undefined())\n        };\n        let uses_double : bool = false;

/** The shift amounts and fraction counts stay run-time values of the
 * word's imm6 field, so a template splits only on the element size. A
 * VSHLL with shift 0 runs as itself, which is VMOVL's operation, rather
 * than splitting on every shift to find the VMOVL words. */
$relift patch decode_aarch32_instrs_V*_txt let 'shift_amount = shift_amount; ==> let shift_amount : int = shift_amount;
$relift patch decode_aarch32_instrs_V*_txt let 'frac_bits = 64 - UInt(imm6); ==> let frac_bits : int = 64 - UInt(imm6);
$relift patch execute_aarch32_instrs_V*_txt let 'op1 = op1; ==> ();
$relift patch decode_aarch32_instrs_V*_txt match L @ imm6 { ==> match (L @ imm6[5 .. 3]) @ 0b000 {
$relift patch decode_aarch32_instrs_V*_txt match imm6 { ==> match imm6[5 .. 3] @ 0b000 {
$relift patch decode_aarch32_instrs_VSHLL_*_txt if shift_amount == 0 then {\n            throw(Error_See("VMOVL"))\n        }; ==> ();
$relift patch execute_aarch32_instrs_VC*_txt FPZero(0b0, esize) ==> Zeros(esize)
$relift patch execute_aarch32_instrs_VEXT_Op_A_txt (D_read(m) @ D_read(n))[position + 63 .. position] ==> sail_shiftright(D_read(m) @ D_read(n), position)[63 .. 0]

function CheckAdvSIMDOrVFPEnabled (include_fpexc_check_name, advsimd) = ()

function CheckAdvSIMDEnabled () = ()

val __v7_DIn : int -> bits(64)
val __v7_SetQC : unit -> unit

function Din_read n = __v7_DIn(n)

function Qin_read n = __v7_DIn(2 * n + 1) @ __v7_DIn(2 * n)

function Q_read n = D_read(2 * n + 1) @ D_read(2 * n)

function Q_set (n, value_name) = {
    D_set(2 * n) = value_name[63 .. 0];
    D_set(2 * n + 1) = value_name[127 .. 64]
}

$relift patch execute_aarch32_instrs_V*_txt FPSCR_write() = [FPSCR_read__1() with QC = 0b1] ==> __v7_SetQC()

/** The element and structure accesses take any address (CP15 A clear, as
 * the Vita runs user code): the alignment checks are dropped. */
function AlignmentEnforced () = false

$relift patch execute_aarch32_instrs_V*_txt AArch32_Abort(address, AlignmentFault(accdesc)) ==> ()
$relift patch execute_aarch32_instrs_V*_txt let accdesc : AccessDescriptor = CreateAccDescASIMD(MemOp_LOAD, nontemporal, tagchecked); ==> ();
$relift patch execute_aarch32_instrs_V*_txt let accdesc : AccessDescriptor = CreateAccDescASIMD(MemOp_STORE, nontemporal, tagchecked); ==> ();

/** An element or structure access whose register list runs past D31 is
 * UNPREDICTABLE (refused, as VLDM's), so no template reaches a D register
 * that does not exist; the base profile drops every other UNPREDICTABLE
 * decode check, a base of R15 among them. In Thumb state the VLD3 clause
 * takes every type field, and a type of neither VLD3 nor VLD4 is
 * UNDEFINED after the retry at VLD4, as the model's fetch has a second
 * SEE. */
$relift patch decode_aarch32_instrs_V*_txt if n == 15 | d + regs > 32 then {\n            () ==> if d + regs > 32 then {\n            throw(Error_Unpredictable())
$relift patch decode_aarch32_instrs_V*_txt if n == 15 | d2 + pairs > 32 then {\n            () ==> if d2 + pairs > 32 then {\n            throw(Error_Unpredictable())
$relift patch decode_aarch32_instrs_V*_txt if n == 15 | d2 > 31 then {\n            () ==> if d2 > 31 then {\n            throw(Error_Unpredictable())
$relift patch decode_aarch32_instrs_V*_txt if n == 15 | d3 > 31 then {\n            () ==> if d3 > 31 then {\n            throw(Error_Unpredictable())
$relift patch decode_aarch32_instrs_V*_txt if n == 15 | d4 > 31 then {\n            () ==> if d4 > 31 then {\n            throw(Error_Unpredictable())
$relift patch decode_aarch32_instrs_VLD4_m_T1enc_A_txt throw(Error_See("Related encodings")) ==> throw(Error_Undefined())

/** VTBL and VTBX with a table past D31 are UNPREDICTABLE (refused) too,
 * and so are VSWP, VTRN, VUZP and VZIP with one register for both operands,
 * whose result the model leaves UNKNOWN. */
$relift patch decode_aarch32_instrs_VTBL_*_txt if n + length > 32 then {\n            () ==> if n + length > 32 then {\n            throw(Error_Unpredictable())
$relift patch execute_aarch32_instrs_V*_txt D_set(d + r) = __UNKNOWN_bits(64) ==> throw(Error_Unpredictable())
$relift patch execute_aarch32_instrs_V*_txt Q_set((d >> 1)) = __UNKNOWN_bits(128) ==> throw(Error_Unpredictable())
$relift patch execute_aarch32_instrs_V*_txt D_set(d) = __UNKNOWN_bits(64) ==> throw(Error_Unpredictable())

/** The model's Thumb VMOVL clause takes the L bit (bit 7) without
 * checking it; a word with L set is the 64-bit shift group, UNDEFINED for
 * VMOVL's operation code, as the A32 clause has it fixed. */
$relift patch decode_aarch32_instrs_VMOVL_T1enc_A_txt if imm3H == 0b000 then { ==> if L == 0b1 then {\n            throw(Error_Undefined())\n        };\n        if imm3H == 0b000 then {

/** The Advanced SIMD forms whose size field 11 belongs to other
 * encodings (the model sends those words on with an `Error_See`) are three
 * clauses each, size 00, 01 and 10, so the decode table gives size 11 to
 * the later clauses and a template does not split on the fields that tell
 * those clauses apart. */
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VABA_A2enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VABA_T2enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VABD_i_A2enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VABD_i_T2enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VADDHN_A1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VADDHN_T1enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VADDL_A1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VADDL_T1enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VMLA_i_A2enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VMLA_i_T2enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VMLA_s_A1enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VMLA_s_A2enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VMLA_s_T1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VMLA_s_T2enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VMUL_i_A2enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VMUL_i_T2enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VMUL_s_A1enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VMUL_s_A2enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VMUL_s_T1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VMUL_s_T2enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VQDMLAL_A1enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VQDMLAL_A2enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VQDMLAL_T1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VQDMLAL_T2enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VQDMLSL_A1enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VQDMLSL_A2enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VQDMLSL_T1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VQDMLSL_T2enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VQDMULH_A2enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VQDMULH_T2enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VQDMULL_A1enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VQDMULL_A2enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VQDMULL_T1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VQDMULL_T2enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VQRDMULH_A2enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VQRDMULH_T2enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VRADDHN_A1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VRADDHN_T1enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VRSUBHN_A1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VRSUBHN_T1enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VSUBHN_A1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VSUBHN_T1enc_A_txt(
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VSUBL_A1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VSUBL_T1enc_A_txt(

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABA_A2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABA_A2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABA_A2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABA_T2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABA_T2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABA_T2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABD_i_A2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABD_i_A2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABD_i_A2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABD_i_T2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABD_i_T2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VABD_i_T2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDL_A1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDL_A1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDL_A1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDL_T1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDL_T1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VADDL_T1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_i_A2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_i_A2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_i_A2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_i_T2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_i_T2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_i_T2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, _, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_A1enc_A_txt(Q, D, size, Vn, Vd, op, F, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, _, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_A1enc_A_txt(Q, D, size, Vn, Vd, op, F, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, _, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_A1enc_A_txt(Q, D, size, Vn, Vd, op, F, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, _, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_A2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, _, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_A2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, _, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_A2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, _, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_T1enc_A_txt(Q, D, size, Vn, Vd, op, F, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, _, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_T1enc_A_txt(Q, D, size, Vn, Vd, op, F, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, _, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_T1enc_A_txt(Q, D, size, Vn, Vd, op, F, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, _, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_T2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, _, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_T2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, _, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMLA_s_T2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_i_A2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitone, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_i_A2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_i_A2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_i_T2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitone, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_i_T2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, _, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_i_T2enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_A1enc_A_txt(Q, D, size, Vn, Vd, F, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_A1enc_A_txt(Q, D, size, Vn, Vd, F, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_A1enc_A_txt(Q, D, size, Vn, Vd, F, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_A2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_A2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_A2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_T1enc_A_txt(Q, D, size, Vn, Vd, F, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_T1enc_A_txt(Q, D, size, Vn, Vd, F, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, _, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let F = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_T1enc_A_txt(Q, D, size, Vn, Vd, F, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_T2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_T2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VMUL_s_T2enc_A_txt(U, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_A1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_A1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_A1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_A2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_A2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_A2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_T1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_T1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_T1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_T2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_T2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLAL_T2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_A1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_A1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_A1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_A2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_A2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_A2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_T1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_T1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 9, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_T1enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_T2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_T2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 10, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMLSL_T2enc_A_txt(D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULH_A2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULH_A2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULH_A2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULH_T2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULH_T2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitzero, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULH_T2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_A2enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_A2enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_A2enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_T2enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_T2enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, bitone, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQDMULL_T2enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQRDMULH_A2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQRDMULH_A2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQRDMULH_A2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQRDMULH_T2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQRDMULH_T2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitone, bitzero, bitone, _, bitone, _, bitzero, _, _, _, _] as __opcode))) = {
    let Q = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VQRDMULH_T2enc_A_txt(Q, D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRADDHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRADDHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRADDHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRADDHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRADDHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitzero, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRADDHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRSUBHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRSUBHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRSUBHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRSUBHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRSUBHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VRSUBHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBHN_A1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitone, bitone, bitzero, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBHN_T1enc_A_txt(D, size, Vn, Vd, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBL_A1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBL_A1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBL_A1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBL_T1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBL_T1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitone, _, _, bitzero, _, bitzero, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let size = Slice(__opcode, 20, 2);
    let Vn = Slice(__opcode, 16, 4);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 1);
    let N = Slice(__opcode, 7, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VSUBL_T1enc_A_txt(U, D, size, Vn, Vd, op, N, M, Vm)
}

/** VCVT between floating and fixed point is UNDEFINED unless imm6<5> is
 * 1 (imm6<5:3> 000 is other encodings): here its clauses fix imm6<5>, so
 * a template does not split on the fields of the later clauses. */
$relift drop_clause __DecodeA32_Unconditional decode_aarch32_instrs_VCVT_xs_A1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_VCVT_xs_T1enc_A_txt(

function clause __DecodeA32_Unconditional ((pc, ([bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, _, _, _, _, _, _, _, _, _, bitone, bitone, _, _, bitzero, _, _, bitone, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 24, 1);
    let D = Slice(__opcode, 22, 1);
    let imm6 = Slice(__opcode, 16, 6);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 2);
    let Q = Slice(__opcode, 6, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VCVT_xs_A1enc_A_txt(U, D, imm6, Vd, op, Q, M, Vm)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, _, bitone, bitone, bitone, bitone, bitone, _, bitone, _, _, _, _, _, _, _, _, _, bitone, bitone, _, _, bitzero, _, _, bitone, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 28, 1);
    let D = Slice(__opcode, 22, 1);
    let imm6 = Slice(__opcode, 16, 6);
    let Vd = Slice(__opcode, 12, 4);
    let op = Slice(__opcode, 8, 2);
    let Q = Slice(__opcode, 6, 1);
    let M = Slice(__opcode, 5, 1);
    let Vm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_VCVT_xs_T1enc_A_txt(U, D, imm6, Vd, op, Q, M, Vm)
}

/** v7: ALU writes of the PC in ARM state interwork like BX; in Thumb state
 * they are plain branches. */
function ALUWritePC address = {
    if PSTATE.T == 0b0 then {
        BXWritePC(address, BranchType_INDIR)
    } else {
        BranchWritePC(address, BranchType_INDIR)
    }
}

/** ---- Barriers ----
 * DMB, DSB and ISB are a full fence in the IR (`__v7_Barrier`); the option
 * field does not narrow it. */
val __v7_Barrier : unit -> unit

function DataMemoryBarrier (domain, types) = __v7_Barrier()

function DataSynchronizationBarrier (domain, types, nXS) = __v7_Barrier()

function InstructionSynchronizationBarrier () = __v7_Barrier()

/** ---- Bitfields ----
 * BFC, BFI, SBFX and UBFX with the field bounds as lift-time shift
 * amounts (the model's slices need concrete bounds). A field past bit 31
 * or with its top below its bottom is UNPREDICTABLE (refused). */
val __v7_FieldMask : (int, int) -> bits(32)
function __v7_FieldMask (lsbit, msbit) = {
    if msbit < lsbit | msbit > 31 then {
        throw(Error_Unpredictable())
    };
    sail_shiftleft(sail_shiftright(Ones(32), 31 - (msbit - lsbit)), lsbit)
}

function execute_aarch32_instrs_BFC_Op_A_txt (d, lsbit, msbit) = {
    let m : bits(32) = __v7_FieldMask(lsbit, msbit);
    R_set(d) = R_read(d) & not_vec(m)
}

function execute_aarch32_instrs_BFI_Op_A_txt (d, lsbit, msbit, n) = {
    let m : bits(32) = __v7_FieldMask(lsbit, msbit);
    R_set(d) = (R_read(d) & not_vec(m)) | (sail_shiftleft(R_read(n), lsbit) & m)
}

function execute_aarch32_instrs_UBFX_Op_A_txt (d, lsbit, msbit, n) = {
    let m : bits(32) = __v7_FieldMask(lsbit, msbit);
    R_set(d) = sail_shiftright(sail_shiftleft(R_read(n), 31 - msbit), 31 - msbit + lsbit)
}

function execute_aarch32_instrs_SBFX_Op_A_txt (d, lsbit, msbit, n) = {
    let m : bits(32) = __v7_FieldMask(lsbit, msbit);
    R_set(d) = sail_arith_shiftright(sail_shiftleft(R_read(n), 31 - msbit), 31 - msbit + lsbit)
}

/** ---- Thumb-2 ----
 * v7: the 32-bit Thumb encodings of the ARMv7-A integer, VFPv3 and
 * system instructions above (no Advanced SIMD; RFE, SRS and CPS are
 * privileged and UNDEFINED here), ORN, TBB and TBH, the unprivileged
 * halfword forms, the literal loads, and the 16-bit CBZ, CBNZ, IT and
 * hints. */
$relift allow ADC_i_T1 ADC_r_T2 ADD_i_T3 ADD_i_T4 ADD_r_T3 ADD_SP_i_T3 ADD_SP_i_T4 ADD_SP_r_T3 ADR_T2
$relift allow ADR_T3 AND_i_T1 AND_r_T2 BFC_T1 BFI_T1 BIC_i_T1 BIC_r_T2 BL_i_T1 BL_i_T2 B_T3 B_T4
$relift allow BXJ_T1 CLREX_T1 CLZ_T1 CMN_i_T1 CMN_r_T2 CMP_i_T2 CMP_r_T3 DMB_T1 DSB_T1 EOR_i_T1
$relift allow EOR_r_T2 ISB_T1 LDMDB_T1 LDM_T2 LDRB_i_T2 LDRB_i_T3 LDRB_r_T2 LDRBT_T1 LDRD_i_T1 LDREXB_T1
$relift allow LDREXD_T1 LDREXH_T1 LDREX_T1 LDRH_i_T2 LDRH_i_T3 LDRH_r_T2 LDR_i_T3 LDR_i_T4 LDR_l_T2
$relift allow LDR_r_T2 LDRSB_i_T1 LDRSB_i_T2 LDRSB_r_T2 LDRSH_i_T1 LDRSH_i_T2 LDRSH_r_T2 LDRT_T1
$relift allow LDC_i_T1 LDC_l_T1 STC_T1
$relift allow LSL_r_T2 MCRR_T1 MCR_T1 MLA_T1 MLS_T1 MOV_i_T2 MOV_i_T3 MOV_rr_T2 MOV_r_T3 MOVT_T1
$relift allow MRC_T1 MRRC_T1 MRS_T1 MSR_r_T1 MUL_T2 MVN_i_T1 MVN_r_T2 ORR_i_T1 ORR_r_T2 PKH_T1 PLD_i_T1
$relift allow PLD_i_T2 PLD_r_T1 PLI_i_T1 PLI_i_T2 PLI_i_T3 PLI_r_T1 QADD16_T1 QADD8_T1 QADD_T1 QASX_T1
$relift allow QDADD_T1 QDSUB_T1 QSAX_T1 QSUB16_T1 QSUB8_T1 QSUB_T1 RBIT_T1 REV16_T2 REVSH_T2 REV_T2
$relift allow RSB_i_T2 RSB_r_T1 SADD16_T1 SADD8_T1 SASX_T1 SBC_i_T1 SBC_r_T2 SBFX_T1 SEL_T1 SHADD16_T1
$relift allow SHADD8_T1 SHASX_T1 SHSAX_T1 SHSUB16_T1 SHSUB8_T1 SMLABB_T1 SMLAD_T1 SMLALBB_T1 SMLALD_T1
$relift allow SMLAL_T1 SMLAWB_T1 SMLSD_T1 SMLSLD_T1 SMMLA_T1 SMMLS_T1 SMMUL_T1 SMUAD_T1 SMULBB_T1
$relift allow SMULL_T1 SMULWB_T1 SMUSD_T1 SSAT16_T1 SSAT_T1 SSAX_T1 SSUB16_T1 SSUB8_T1 STMDB_T1
$relift allow STM_T2 STRB_i_T2 STRB_i_T3 STRB_r_T2 STRBT_T1 STRD_i_T1 STREXB_T1 STREXD_T1 STREXH_T1
$relift allow STREX_T1 STRH_i_T2 STRH_i_T3 STRH_r_T2 STR_i_T3 STR_i_T4 STR_r_T2 STRT_T1 SUB_i_T3
$relift allow SUB_i_T4 SUB_i_T5 SUB_r_T2 SUB_SP_i_T2 SUB_SP_i_T3 SUB_SP_r_T1 SXTAB16_T1 SXTAB_T1
$relift allow SXTAH_T1 SXTB16_T1 SXTB_T2 SXTH_T2 TEQ_i_T1 TEQ_r_T1 TST_i_T1 TST_r_T2 UADD16_T1 UADD8_T1
$relift allow UASX_T1 UBFX_T1 UHADD16_T1 UHADD8_T1 UHASX_T1 UHSAX_T1 UHSUB16_T1 UHSUB8_T1 UMAAL_T1
$relift allow UMLAL_T1 UMULL_T1 UQADD16_T1 UQADD8_T1 UQASX_T1 UQSAX_T1 UQSUB16_T1 UQSUB8_T1 USAD8_T1
$relift allow USADA8_T1 USAT16_T1 USAT_T1 USAX_T1 USUB16_T1 USUB8_T1 UXTAB16_T1 UXTAB_T1 UXTAH_T1
$relift allow UXTB16_T1 UXTB_T2 UXTH_T2 VABS_T1 VABS_T2 VADD_f_T1 VADD_f_T2 VCMP_T1 VCMP_T2 VCVT_ds_T1
$relift allow VCVT_iv_T1 VDIV_T1 VLDM_T1 VLDM_T2 VLDR_T1 VMLA_f_T1 VMLA_f_T2 VMOV_i_T2 VMOV_rs_T1
$relift allow VMOV_r_T2 VMOV_sr_T1 VMOV_s_T1 VMRS_T1 VMSR_T1 VMUL_f_T1 VMUL_f_T2 VNEG_T1 VNEG_T2
$relift allow VNMLA_T1 VNMLA_T2 VSQRT_T1 VSTM_T1 VSTM_T2 VSTR_T1 VSUB_f_T1 VSUB_f_T2 ORN_i_T1 ORN_r_T1
$relift allow TBB_T1 NOP_T2 YIELD_T2 WFE_T2 WFI_T2 SEV_T2 LDRB_l_T1 LDRH_l_T1 LDRSB_l_T1
$relift allow LDRSH_l_T1 PLD_l_T1 LDRHT_T1 LDRSBT_T1 LDRSHT_T1 STRHT_T1
$relift allow CBNZ_T1 IT_T1 NOP_T1 YIELD_T1 WFE_T1 WFI_T1 SEV_T1

/** The IT state is known at lift time (`st.in_it`, `st.last_in_it`): the
 * lifter driver tracks it from the IT instruction (`st.it_set`) through
 * the block, and the condition guard of an instruction in an IT block
 * tests the block's current condition (`st.it_guard`). */
val __v7_InIT : unit -> bool
val __v7_LastInIT : unit -> bool
val __v7_IT : bits(8) -> unit

function InITBlock () = __v7_InIT()

function LastInITBlock () = __v7_LastInIT()

function execute_aarch32_instrs_IT_Op_A_txt (firstcond, mask) = {
    __v7_IT(firstcond @ mask)
}

/** The hints: YIELD, WFE, WFI and SEV call the runtime, as on ARMv6K. */
function execute_aarch32_instrs_YIELD_Op_A_txt () = __v6_Hint(0)

function execute_aarch32_instrs_WFE_Op_A_txt () = __v6_Hint(1)

function execute_aarch32_instrs_WFI_Op_A_txt () = __v6_Hint(2)

function execute_aarch32_instrs_SEV_Op_A_txt () = __v6_Hint(3)

/** The conditional branch B_T3 takes the words of the branch and
 * miscellaneous control space whose condition is not 111x; the model
 * sends those to the later clauses with an `Error_See`. Here it is three
 * clauses with the condition's top bits fixed, so the decode table gives
 * the rest of the space to the later clauses. */
$relift drop_clause __DecodeT32 decode_aarch32_instrs_B_T3enc_A_txt(

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitzero, _, bitzero, _, _, _, _, _, _, _, _, _, bitone, bitzero, _, bitzero, _, _, _, _, _, _, _, _, _, _, _, _] as __opcode))) = {
    let S = Slice(__opcode, 26, 1);
    let cond = Slice(__opcode, 22, 4);
    let imm6 = Slice(__opcode, 16, 6);
    let J1 = Slice(__opcode, 13, 1);
    let J2 = Slice(__opcode, 11, 1);
    let imm11 = Slice(__opcode, 0, 11);
    decode_aarch32_instrs_B_T3enc_A_txt(S, cond, imm6, J1, J2, imm11)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitzero, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitone, bitzero, _, bitzero, _, _, _, _, _, _, _, _, _, _, _, _] as __opcode))) = {
    let S = Slice(__opcode, 26, 1);
    let cond = Slice(__opcode, 22, 4);
    let imm6 = Slice(__opcode, 16, 6);
    let J1 = Slice(__opcode, 13, 1);
    let J2 = Slice(__opcode, 11, 1);
    let imm11 = Slice(__opcode, 0, 11);
    decode_aarch32_instrs_B_T3enc_A_txt(S, cond, imm6, J1, J2, imm11)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitzero, _, bitone, bitone, bitzero, _, _, _, _, _, _, _, bitone, bitzero, _, bitzero, _, _, _, _, _, _, _, _, _, _, _, _] as __opcode))) = {
    let S = Slice(__opcode, 26, 1);
    let cond = Slice(__opcode, 22, 4);
    let imm6 = Slice(__opcode, 16, 6);
    let J1 = Slice(__opcode, 13, 1);
    let J2 = Slice(__opcode, 11, 1);
    let imm11 = Slice(__opcode, 0, 11);
    decode_aarch32_instrs_B_T3enc_A_txt(S, cond, imm6, J1, J2, imm11)
}

/** MCR, MRC, MCRR, MRRC and VMSR in Thumb state: as their A32 forms. */
function decode_aarch32_instrs_MCR_T1enc_A_txt (opc1, CRn, Rt, coproc, opc2, CRm) = {
    if ConditionPassed() then {
        __v5_CPWrite((((coproc @ opc1) @ CRn) @ CRm) @ opc2, R_read(UInt(Rt)))
    };
    ()
}

function decode_aarch32_instrs_MRC_T1enc_A_txt (opc1, CRn, Rt, coproc, opc2, CRm) = {
    if ConditionPassed() then {
        let v : bits(32) = __v5_CPRead((((coproc @ opc1) @ CRn) @ CRm) @ opc2);
        if Rt == 0b1111 then {
            PSTATE.N = [v[31]];
            PSTATE.Z = [v[30]];
            PSTATE.C = [v[29]];
            PSTATE.V = [v[28]]
        } else {
            R_set(UInt(Rt)) = v
        }
    };
    ()
}

function decode_aarch32_instrs_MCRR_T1enc_A_txt (Rt2, Rt, coproc, opc1, CRm) = {
    if ConditionPassed() then {
        __v6_CPWrite64((coproc[0 .. 0] @ opc1) @ CRm, R_read(UInt(Rt2)) @ R_read(UInt(Rt)))
    };
    ()
}

function decode_aarch32_instrs_MRRC_T1enc_A_txt (Rt2, Rt, coproc, opc1, CRm) = {
    if ConditionPassed() then {
        let v : bits(64) = __v6_CPRead64((coproc[0 .. 0] @ opc1) @ CRm);
        R_set(UInt(Rt)) = v[31 .. 0];
        R_set(UInt(Rt2)) = v[63 .. 32]
    };
    ()
}

function decode_aarch32_instrs_VMSR_T1enc_AS_txt (reg, Rt) = {
    if ConditionPassed() then {
        execute_aarch32_instrs_VMSR_Op_AS_txt(reg, UInt(Rt))
    };
    ()
}

/** LDRD and STRD (immediate) with P and W zero are the exclusives and the
 * table branches, which the model reaches by an `Error_See`: here the
 * clauses fix P = 1, or P = 0 and W = 1. */
$relift drop_clause __DecodeT32 decode_aarch32_instrs_LDRD_i_T1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_STRD_i_T1enc_A_txt(

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _] as __opcode))) = {
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rt = Slice(__opcode, 12, 4);
    let Rt2 = Slice(__opcode, 8, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_LDRD_i_T1enc_A_txt(P, U, W, Rn, Rt, Rt2, imm8)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitzero, bitzero, bitzero, _, bitone, bitone, bitone, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _] as __opcode))) = {
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rt = Slice(__opcode, 12, 4);
    let Rt2 = Slice(__opcode, 8, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_LDRD_i_T1enc_A_txt(P, U, W, Rn, Rt, Rt2, imm8)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitzero, bitzero, bitone, _, bitone, _, bitzero, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _] as __opcode))) = {
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rt = Slice(__opcode, 12, 4);
    let Rt2 = Slice(__opcode, 8, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_STRD_i_T1enc_A_txt(P, U, W, Rn, Rt, Rt2, imm8)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitzero, bitzero, bitzero, _, bitone, bitone, bitzero, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _] as __opcode))) = {
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rt = Slice(__opcode, 12, 4);
    let Rt2 = Slice(__opcode, 8, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_STRD_i_T1enc_A_txt(P, U, W, Rn, Rt, Rt2, imm8)
}

/** LDRD (literal) is P:W not 00 with Rn = 1111; the model's clause also
 * takes P = W = 0, where TBB, TBH and the exclusives live, and sends those
 * words on with an `Error_See`. Here it is two clauses, P = 1 and P = 0
 * with W = 1, so the decode table gives TBB and TBH their own clause. */
$relift drop_clause __DecodeT32 decode_aarch32_instrs_LDRD_l_T1enc_A_txt(
$relift allow LDRD_l_T1

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitzero, bitzero, bitone, _, bitone, _, bitone, bitone, bitone, bitone, bitone, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _] as __opcode))) = {
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rt = Slice(__opcode, 12, 4);
    let Rt2 = Slice(__opcode, 8, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_LDRD_l_T1enc_A_txt(P, U, W, Rt, Rt2, imm8)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitzero, bitzero, bitzero, _, bitone, bitone, bitone, bitone, bitone, bitone, bitone, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _, _] as __opcode))) = {
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rt = Slice(__opcode, 12, 4);
    let Rt2 = Slice(__opcode, 8, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_LDRD_l_T1enc_A_txt(P, U, W, Rt, Rt2, imm8)
}

/** PLD (literal) and PLI (immediate, literal) are the byte loads with
 * Rn = 1111 and Rt = 1111. The model reaches them through two `Error_See`s
 * (LDRB or LDRSB literal, then register), one more than its decoder's
 * single retry; here they are clauses of their own ahead of the loads. */
$relift drop_clause __DecodeT32 decode_aarch32_instrs_PLD_l_T1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_PLI_i_T3enc_A_txt(
function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitone, bitzero, bitzero, bitzero, _, bitzero, bitzero, bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, _, _, _, _, _, _, _, _, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 23, 1);
    let imm12 = Slice(__opcode, 0, 12);
    decode_aarch32_instrs_PLD_l_T1enc_A_txt(U, imm12)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitone, bitzero, bitzero, bitone, _, bitzero, bitzero, bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, bitone, _, _, _, _, _, _, _, _, _, _, _, _] as __opcode))) = {
    let U = Slice(__opcode, 23, 1);
    let imm12 = Slice(__opcode, 0, 12);
    decode_aarch32_instrs_PLI_i_T3enc_A_txt(U, imm12)
}

/** CMN with Rn = SP is ADD with Rd = 1111 and S = 1, reached through two
 * `Error_See`s (ADD, then ADD SP plus immediate or register); here the CMN
 * clauses go ahead of the adds. */
$relift drop_clause __DecodeT32 decode_aarch32_instrs_CMN_i_T1enc_A_txt(
$relift drop_clause __DecodeT32 decode_aarch32_instrs_CMN_r_T2enc_A_txt(

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitone, bitzero, _, bitzero, bitone, bitzero, bitzero, bitzero, bitone, _, _, _, _, bitzero, _, _, _, bitone, bitone, bitone, bitone, _, _, _, _, _, _, _, _] as __opcode))) = {
    let i = Slice(__opcode, 26, 1);
    let Rn = Slice(__opcode, 16, 4);
    let imm3 = Slice(__opcode, 12, 3);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_CMN_i_T1enc_A_txt(i, Rn, imm3, imm8)
}

function clause __DecodeT32 ((pc, ([bitone, bitone, bitone, bitzero, bitone, bitzero, bitone, bitone, bitzero, bitzero, bitzero, bitone, _, _, _, _, bitzero, _, _, _, bitone, bitone, bitone, bitone, _, _, _, _, _, _, _, _] as __opcode))) = {
    let Rn = Slice(__opcode, 16, 4);
    let imm3 = Slice(__opcode, 12, 3);
    let imm2 = Slice(__opcode, 6, 2);
    let stype = Slice(__opcode, 4, 2);
    let Rm = Slice(__opcode, 0, 4);
    if [__opcode[15]] != 0b0 then {
        throw(Error_ConstrainedUnpredictable())
    } else {
        decode_aarch32_instrs_CMN_r_T2enc_A_txt(Rn, imm3, imm2, stype, Rm)
    }
}
