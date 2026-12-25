/** ARMv3 (ARM60, the 3DO's CPU, in its 32-bit configuration) overlay for
 * the sail-arm v9.4-a AArch32 model, a delta on armv4t.sail: the generator
 * reads the base overlay, drops the lines named by `$relift strike`, and
 * adds this file. The v3 changes are marked "v3:".
 *
 * v3: the 26-bit configuration and modes (PROG32 and DATA32 low) are out
 * of scope; relift lifts the 32-bit configuration only.
 */

$relift base armv4t.sail

$relift profile v3

/** ---- Profile: the ARMv4T encodings ARMv3 has ---- */

/** v3: no BX (ARMv4T), no halfword and signed byte transfers (ARMv4), no
 * long multiplies (ARMv3M), no Thumb state at all. MUL, MLA, SWP, SWPB,
 * MRS, MSR, LDM and STM stay; the coprocessor encodings stay undefined (the
 * ARM60 has no coprocessor). */
$relift strike $relift allow B_A1 BL_i_A1 BX_A1 SVC_A1
$relift allow B_A1 BL_i_A1 SVC_A1
$relift strike $relift allow LDRH_i_A1 LDRH_r_A1 STRH_i_A1 STRH_r_A1
$relift strike $relift allow LDRSB_i_A1 LDRSB_r_A1 LDRSH_i_A1 LDRSH_r_A1
$relift strike $relift allow MUL_A1 MLA_A1 UMULL_A1 UMLAL_A1 SMULL_A1 SMLAL_A1 SWP_A1
$relift allow MUL_A1 MLA_A1 SWP_A1
$relift strike $relift allow ADC_r_T1 ADD_i_T1 ADD_i_T2 ADD_r_T1 ADD_r_T2 ADD_SP_i_T1 ADD_SP_i_T2 ADD_SP_r_T1 ADD_SP_r_T2 ADR_T1
$relift strike $relift allow AND_r_T1 ASR_i_T1 ASR_r_T1 BIC_r_T1 CMN_r_T1 CMP_i_T1 CMP_r_T1 CMP_r_T2 EOR_r_T1
$relift strike $relift allow LSL_i_T1 LSL_r_T1 LSR_i_T1 LSR_r_T1 MOV_i_T1 MOV_r_T1 MOV_r_T2 MOV_rr_T1 MUL_T1 MVN_r_T1 ORR_r_T1
$relift strike $relift allow ROR_r_T1 RSB_i_T1 SBC_r_T1 SUB_i_T1 SUB_i_T2 SUB_r_T1 SUB_SP_i_T1 TST_r_T1
$relift strike $relift allow B_T1 B_T2 BX_T1 BXV4_T1 BLPRE_T1 BLSUF_T1 SVC_T1
$relift strike $relift allow LDM_T1 STM_T1 POP_T1 PUSH_T1
$relift strike $relift allow LDR_i_T1 LDR_i_T2 LDR_l_T1 LDR_r_T1 LDRB_i_T1 LDRB_r_T1 LDRH_i_T1 LDRH_r_T1 LDRSB_r_T1 LDRSH_r_T1
$relift strike $relift allow STR_i_T1 STR_i_T2 STR_r_T1 STRB_i_T1 STRB_r_T1 STRH_i_T1 STRH_r_T1

/** ---- Multiply cycles ----
 * v3: the ARM6 2-bit Booth multiplier (ARM6-family datasheets, MUL and
 * MLA alike): 1S + mI, where a multiplier Rs (unsigned) of 0 or 1 takes
 * m = 1, one between 2^(2m-3) and 2^(2m-1)-1 takes m, and one of 2^29 or
 * more takes m = 16. */
$relift strike $relift patch execute_aarch32_instrs_MUL_Op_A_txt (d, m, n, setflags) = { ==> (d, m, n, setflags) = {\n    __v4t_MulCycles(R_read(m), true, 0);
$relift strike $relift patch execute_aarch32_instrs_MLA_Op_A_txt (a, d, m, n, setflags) = { ==> (a, d, m, n, setflags) = {\n    __v4t_MulCycles(R_read(m), true, 1);
$relift patch execute_aarch32_instrs_MUL_Op_A_txt (d, m, n, setflags) = { ==> (d, m, n, setflags) = {\n    __v3_MulCycles(R_read(m));
$relift patch execute_aarch32_instrs_MLA_Op_A_txt (a, d, m, n, setflags) = { ==> (a, d, m, n, setflags) = {\n    __v3_MulCycles(R_read(m));

val __v3_MulCycles : bits(32) -> unit
function __v3_MulCycles rs = {
    __v4t_internal(1);
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 1])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 3])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 5])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 7])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 9])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 11])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 13])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 15])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 17])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 19])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 21])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 23])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 25])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 27])));
    __v4t_internal_if(not_bool(IsZero(rs[31 .. 29])))
}

/** ---- Modes and the PSRs ----
 * v3: there is no Thumb bit: PSR bit 5 is reserved, a CPSR restore leaves
 * the CPU in ARM state (`St` of the V3 profile keeps T at 0) and the CPSR
 * reads bit 5 as 0. There is no system mode: M = 11111, like every mode
 * value the ARM6 family does not list, puts the CPU in an unrecoverable
 * state (ARM6-family datasheets, "The Mode Bits"). Lifted code does not
 * model that state; such a mode keeps the base overlay's run-time mode
 * rules (the user bank, no SPSR). The PC writes (data processing, LDR and
 * LDM) never interwork, as on ARMv4T. */
