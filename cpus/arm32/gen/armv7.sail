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
