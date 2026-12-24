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

/** v6K: MSR with an empty field mask is the hint space (NOP, YIELD, WFE,
 * WFI, SEV; other values are NOPs). It stays one encoding, MSR_i_A1, whose
 * template tests the field at lift time: separate hint clauses ahead of it
 * would make the MSR template split on 17 bits. */
$relift strike $relift patch decode_aarch32_instrs_MSR_i_A1enc_AS_txt throw(Error_See("Related encodings")) ==> ()
$relift patch decode_aarch32_instrs_MSR_i_A1enc_AS_txt throw(Error_See("Related encodings")) ==> __v6_HintSpace(imm12[7 .. 0])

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