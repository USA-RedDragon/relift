/** XScale (Intel PXA27x) overlay for the sail-arm v9.4-a AArch32 model, a
 * delta on armv5te.sail: the generator reads the base overlay, drops the
 * lines named by `$relift strike`, and adds this file. The XScale changes
 * are marked "xs:".
 *
 * The PXA27x is ARMv5TE (no Thumb-2, no VFP) with the XScale DSP
 * multiply-accumulate and Intel Wireless MMX technology (iWMMXt) on
 * coprocessors 0 and 1. Sources at hand: the Intel PXA27x Processor
 * Family Developer's Manual (order number 280000-003; section 1.2.1.2:
 * the iWMMXt coprocessor, ARMv5TE without floating point, SIMD sum of
 * absolute differences), Arm's RealView Assembler Guide (ARM DUI 0204H:
 * section 4.5.11, MIA, MIAPH and MIAxy; chapter 6, the iWMMXt mnemonics,
 * their US and SS saturation suffixes and WZERO as a form of WANDN) and
 * the AArch32 coprocessor encoding space of sail-arm. Intel's Wireless
 * MMX Technology Developer Guide (order number 251793) was not available.
 * On the PXA27x the DSP accumulator acc0 is wR0: MIA, MIAPH and MIAxy are
 * the encodings of TMIA, TMIAPH and TMIAxy with wR0, and MAR and MRA
 * those of TMCRR and TMRRC with wR0. The PXA25x's separate 40-bit acc0
 * is not modelled (see the README).
 *
 * Every rule those sources leave open (flag fields, shift counts past
 * the element size, wCon's update bits, the control register write rules)
 * is the one `qemu-arm -cpu pxa270` (QEMU 8.2.10, run as a black-box
 * oracle) shows, checked by `tests/qemu/xscale.py`; such rules are marked
 * [oracle] and are to be checked against Intel's guide or hardware. Where
 * a source above fixes a rule and QEMU 8.2.10 differs, the rule follows
 * the source, marked [qemu differs], and `tests/xscale.rs` pins it.
 *
 * Every other coprocessor number keeps the armv5te.sail MCR and MRC path
 * (`arm.cp_write`, `arm.cp_read`): the clauses below fix the coprocessor
 * field to 0 or 1 (TMIA's register field spans bit 8) and go before the
 * model's.
 */

$relift base armv5te.sail
$relift strike $relift profile v5te

$relift profile xscale

/** ---- Profile: the iWMMXt and DSP encodings ---- */

$relift allow TMCRR_A1 TMRRC_A1 WOR_A1 WXOR_A1 WAND_A1 WANDN_A1 WAVG2_A1 WALIGNI_A1 WALIGNR_A1
$relift allow WSRA_A1 WSLL_A1 WSRL_A1 WROR_A1 WCMPEQ_A1 WCMPGT_A1 WPACK_A1
$relift allow WUNPCKIH_A1 WUNPCKEH_A1 WUNPCKIL_A1 WUNPCKEL_A1 WMUL_A1 WMAC_A1 WMADD_A1 WSAD_A1
$relift allow WMAX_A1 WMIN_A1 WADD_A1 WSUB_A1 WACC_A1 WSHUFH_A1 TMIA_A1 TMIAPH_A1 TMIAxy_A1
$relift allow TMCR_A1 TMRC_A1 TBCST_A1 TINSR_A1 TEXTRC_A1 TANDC_A1 TORC_A1 TEXTRM_A1 TMOVMSK_A1
$relift allow WLDRB_A1 WLDRH_A1 WLDRW_A1 WLDRD_A1 WSTRB_A1 WSTRH_A1 WSTRW_A1 WSTRD_A1 WLDRWC_A1 WSTRWC_A1

/** xs: the generic LDC and STC (sail-arm's CP14 DBGDTR forms, see
 * `AArch32_SysRegWriteM` in armv5te.sail) come after the WLDR and WSTR
 * clauses above, which fix the coprocessor field to 0 or 1 and, as
 * overlay clauses, go before the model's. LDC (literal) reads the PC as
 * the other loads do. */
$relift allow LDC_i_A1 LDC_l_A1 STC_A1
$relift patch execute_aarch32_instrs_LDC_l_Op_A_txt Align(PC_read__1(), 4) ==> Align(R_read(15), 4)

/** ---- Cut functions (cpus/arm32/gen/src/cut.rs) ----
 * xs: the data registers wR0 to wR15 (`__xs_WR`, `__xs_WRSet`) and the
 * control registers by their architected number (`__xs_WC`, `__xs_WCSet`):
 * 0 wCID (a constant; writes ignored), 1 wCon, 2 wCSSF, 3 wCASF, 8 to 11
 * wCGR0 to wCGR3. */
val __xs_WR : int -> bits(64)
val __xs_WRSet : (int, bits(64)) -> unit
val __xs_WC : int -> bits(32)
val __xs_WCSet : (int, bits(32)) -> unit

/** The decode functions of the iWMMXt encodings. */
val decode_aarch32_instrs_TMCRR_A1enc_A_txt : (bits(4), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_TMRRC_A1enc_A_txt : (bits(4), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WOR_A1enc_A_txt : (bits(4), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WXOR_A1enc_A_txt : (bits(4), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WAND_A1enc_A_txt : (bits(4), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WANDN_A1enc_A_txt : (bits(4), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WAVG2_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WALIGNI_A1enc_A_txt : (bits(4), bits(3), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WALIGNR_A1enc_A_txt : (bits(4), bits(2), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WSRA_A1enc_A_txt : (bits(4), bits(2), bits(4), bits(4), bits(1), bits(4)) -> unit
val decode_aarch32_instrs_WSLL_A1enc_A_txt : (bits(4), bits(2), bits(4), bits(4), bits(1), bits(4)) -> unit
val decode_aarch32_instrs_WSRL_A1enc_A_txt : (bits(4), bits(2), bits(4), bits(4), bits(1), bits(4)) -> unit
val decode_aarch32_instrs_WROR_A1enc_A_txt : (bits(4), bits(2), bits(4), bits(4), bits(1), bits(4)) -> unit
val decode_aarch32_instrs_WCMPEQ_A1enc_A_txt : (bits(4), bits(2), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WCMPGT_A1enc_A_txt : (bits(4), bits(2), bits(1), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WPACK_A1enc_A_txt : (bits(4), bits(2), bits(1), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WUNPCKIH_A1enc_A_txt : (bits(4), bits(2), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WUNPCKEH_A1enc_A_txt : (bits(4), bits(2), bits(1), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WUNPCKIL_A1enc_A_txt : (bits(4), bits(2), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WUNPCKEL_A1enc_A_txt : (bits(4), bits(2), bits(1), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WMUL_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WMAC_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WMADD_A1enc_A_txt : (bits(4), bits(1), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WSAD_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WMAX_A1enc_A_txt : (bits(4), bits(2), bits(1), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WMIN_A1enc_A_txt : (bits(4), bits(2), bits(1), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WADD_A1enc_A_txt : (bits(4), bits(2), bits(2), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WSUB_A1enc_A_txt : (bits(4), bits(2), bits(2), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WACC_A1enc_A_txt : (bits(4), bits(2), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WSHUFH_A1enc_A_txt : (bits(4), bits(4), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_TMIA_A1enc_A_txt : (bits(4), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_TMIAPH_A1enc_A_txt : (bits(4), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_TMIAxy_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_TMCR_A1enc_A_txt : (bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_TMRC_A1enc_A_txt : (bits(4), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_TBCST_A1enc_A_txt : (bits(4), bits(4), bits(4), bits(2)) -> unit
val decode_aarch32_instrs_TINSR_A1enc_A_txt : (bits(4), bits(4), bits(4), bits(2), bits(3)) -> unit
val decode_aarch32_instrs_TEXTRC_A1enc_A_txt : (bits(4), bits(2), bits(3)) -> unit
val decode_aarch32_instrs_TANDC_A1enc_A_txt : (bits(4), bits(2)) -> unit
val decode_aarch32_instrs_TORC_A1enc_A_txt : (bits(4), bits(2)) -> unit
val decode_aarch32_instrs_TEXTRM_A1enc_A_txt : (bits(4), bits(2), bits(4), bits(4), bits(1), bits(3)) -> unit
val decode_aarch32_instrs_TMOVMSK_A1enc_A_txt : (bits(4), bits(2), bits(4), bits(4)) -> unit
val decode_aarch32_instrs_WLDRB_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(1), bits(4), bits(4), bits(8)) -> unit
val decode_aarch32_instrs_WLDRH_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(1), bits(4), bits(4), bits(8)) -> unit
val decode_aarch32_instrs_WLDRW_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(1), bits(4), bits(4), bits(8)) -> unit
val decode_aarch32_instrs_WLDRD_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(1), bits(4), bits(4), bits(8)) -> unit
val decode_aarch32_instrs_WSTRB_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(1), bits(4), bits(4), bits(8)) -> unit
val decode_aarch32_instrs_WSTRH_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(1), bits(4), bits(4), bits(8)) -> unit
val decode_aarch32_instrs_WSTRW_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(1), bits(4), bits(4), bits(8)) -> unit
val decode_aarch32_instrs_WSTRD_A1enc_A_txt : (bits(4), bits(1), bits(1), bits(1), bits(4), bits(4), bits(8)) -> unit
val decode_aarch32_instrs_WLDRWC_A1enc_A_txt : (bits(1), bits(1), bits(1), bits(4), bits(4), bits(8)) -> unit
val decode_aarch32_instrs_WSTRWC_A1enc_A_txt : (bits(1), bits(1), bits(1), bits(4), bits(4), bits(8)) -> unit

/** ---- Register helpers ---- */

/** xs: a write of a data register sets wCon.MUP (bit 1), a write of
 * wCSSF or wCASF by an instruction sets wCon.CUP (bit 0) [oracle]. */
val __xs_SetW : (int, bits(64)) -> unit
function __xs_SetW (d, v) = {
    __xs_WRSet(d, v);
    __xs_WCSet(1, __xs_WC(1) | 0x00000002)
}

val __xs_SetCASF : bits(32) -> unit
function __xs_SetCASF f = {
    __xs_WCSet(3, f);
    __xs_WCSet(1, __xs_WC(1) | 0x00000001)
}

/** wCSSF is sticky: a saturation sets its bit, nothing in an instruction
 * clears it. */
val __xs_Saturated : bits(8) -> unit
function __xs_Saturated s = {
    __xs_WCSet(2, __xs_WC(2) | ZeroExtend(s, 32));
    __xs_WCSet(1, __xs_WC(1) | 0x00000001)
}

/** The wCASF and wCSSF field of element `e` of `esize` bits: the field of
 * its most significant byte. */
val __xs_Field : (int, int) -> int
function __xs_Field (e, esize) = DIV((e + 1) * esize, 8) - 1

/** N and Z of an element as a wCASF field (C and V clear). */
val __xs_NZ : (bits(1), bool) -> bits(4)
function __xs_NZ (n, z) = (n @ (if z then 0b1 else 0b0)) @ 0b00

/** The wCASF value of a 64-bit result as `esize`-bit elements, N and Z of
 * each in its field. */
val __xs_NZFlags : (bits(64), int) -> bits(32)
function __xs_NZFlags (r, esize) = {
    flags : bits(32) = Zeros(32);
    foreach (e from 0 to 7 by 1 in inc) {
        if e * esize < 64 then {
            let x : bits(64) = ZeroExtend(Elem_read(r, e, esize), 64);
            let k : int = __xs_Field(e, esize);
            flags[4 * k + 3 .. 4 * k] = __xs_NZ([x[esize - 1]], IsZero(x))
        }
    };
    return(flags)
}

/** The element size of a size field (00 bytes, 01 halfwords, 10 words,
 * 11 doublewords). */
val __xs_ESize : bits(2) -> int
function __xs_ESize size = 8 * pow2(UInt(size))

/** ---- Logic, alignment, averages ---- */

val __xs_Logic : (int, bits(64)) -> unit
function __xs_Logic (d, r) = {
    __xs_SetW(d, r);
    __xs_SetCASF(__xs_NZFlags(r, 64))
}

function decode_aarch32_instrs_WOR_A1enc_A_txt (cond, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_Logic(UInt(Rd), __xs_WR(UInt(Rn)) | __xs_WR(UInt(Rm)))
    };
    ()
}

function decode_aarch32_instrs_WXOR_A1enc_A_txt (cond, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_Logic(UInt(Rd), EOR(__xs_WR(UInt(Rn)), __xs_WR(UInt(Rm))))
    };
    ()
}

function decode_aarch32_instrs_WAND_A1enc_A_txt (cond, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_Logic(UInt(Rd), __xs_WR(UInt(Rn)) & __xs_WR(UInt(Rm)))
    };
    ()
}

/** WANDN (and WZERO, WANDN of a register with itself): wRn AND NOT wRm
 * [qemu differs: DUI0204 table 6-3 makes WZERO a form of WANDN, so it must
 * give 0]. */
function decode_aarch32_instrs_WANDN_A1enc_A_txt (cond, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_Logic(UInt(Rd), __xs_WR(UInt(Rn)) & not_vec(__xs_WR(UInt(Rm))))
    };
    ()
}

/** WAVG2: the unsigned average of each pair of bytes or halfwords, with
 * the rounding bit R added before the halving. */
function decode_aarch32_instrs_WAVG2_A1enc_A_txt (cond, H, R, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        let esize : int = if H == 0b1 then 16 else 8;
        let a : bits(64) = __xs_WR(UInt(Rn));
        let b : bits(64) = __xs_WR(UInt(Rm));
        result : bits(64) = Zeros(64);
        foreach (e from 0 to 7 by 1 in inc) {
            if e * esize < 64 then {
                let s : int = UInt(Elem_read(a, e, esize)) + UInt(Elem_read(b, e, esize)) + UInt(R);
                result = Elem_set(result, e, esize, get_slice_int(esize, s, 1))
            }
        };
        __xs_SetW(UInt(Rd), result);
        __xs_SetCASF(__xs_ZFlags(result, esize))
    };
    ()
}

/** xs: WAVG2 sets only the Z bit of each element's wCASF field (N stays
 * clear) and sets wCon.CUP [oracle]. */
val __xs_ZFlags : (bits(64), int) -> bits(32)
function __xs_ZFlags (r, esize) = {
    flags : bits(32) = Zeros(32);
    foreach (e from 0 to 7 by 1 in inc) {
        if e * esize < 64 then {
            let k : int = __xs_Field(e, esize);
            flags[4 * k + 3 .. 4 * k] = __xs_NZ(0b0, IsZero(Elem_read(r, e, esize)))
        }
    };
    return(flags)
}

/** WALIGNI and WALIGNR: the eight bytes of wRm:wRn starting at byte
 * offset imm (WALIGNR: wCGR0 to wCGR3 bits 2 to 0). Offset 0 gives wRn OR
 * wRm, and WALIGNI takes only imm bits 1 to 0 as the offset [oracle]. */
val __xs_Align : (int, int, int, int) -> unit
function __xs_Align (d, n, m, off) = {
    let both : bits(128) = __xs_WR(m) @ __xs_WR(n);
    __xs_SetW(d, if off == 0 then __xs_WR(n) | __xs_WR(m) else LSR(both, 8 * off)[63 .. 0])
}

function decode_aarch32_instrs_WALIGNI_A1enc_A_txt (cond, imm, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_Align(UInt(Rd), UInt(Rn), UInt(Rm), UInt(imm[1 .. 0]))
    };
    ()
}

function decode_aarch32_instrs_WALIGNR_A1enc_A_txt (cond, R, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_Align(UInt(Rd), UInt(Rn), UInt(Rm), UInt(__xs_WC(8 + UInt(R))[2 .. 0]))
    };
    ()
}

/** ---- Shifts ----
 * The count is wRm (G clear) or wCGR0 to wCGR3 (G set, the wRm field
 * 8 to 11; other numbers are UNDEFINED), modulo 64 [oracle]: a logical
 * shift by the element size or more gives 0; an arithmetic shift of an
 * element shifts it, sign-extended to twice its size (a doubleword to 64
 * bits), right logically by the count modulo twice the size and keeps the
 * low bits; a rotate takes the count modulo the element size. A byte
 * shift is an invalid form (`__xs_Invalid`) with G set and UNDEFINED with
 * G clear [oracle]. */
val __xs_Count : (bits(1), bits(4)) -> int
function __xs_Count (G, Rm) = {
    if G == 0b1 then {
        if Rm[3 .. 2] != 0b10 then {
            throw(Error_Undefined())
        };
        UInt(__xs_WC(UInt(Rm))[5 .. 0])
    } else {
        UInt(__xs_WR(UInt(Rm))[5 .. 0])
    }
}

/** xs: a byte shift with G set changes nothing when wRd and wRm are both
 * 8 to 15 and is UNDEFINED otherwise [oracle]. */
/** xs: WADD or WSUB with the saturation field 10 changes nothing for byte
 * or doubleword sizes with wRn 0 to 7 and wRd and wRm 8 to 15, and is
 * UNDEFINED otherwise [oracle]. */
val __xs_InvalidAddSub : (bits(2), bits(4), bits(4), bits(4)) -> unit
function __xs_InvalidAddSub (size, Rn, Rd, Rm) = {
    if size[1] != size[0] | Rn[3] == 0b1 then {
        throw(Error_Undefined())
    };
    __xs_Invalid(Rd, Rm)
}

val __xs_Invalid : (bits(4), bits(4)) -> unit
function __xs_Invalid (Rd, Rm) = {
    if Rd[3] == 0b0 | Rm[3] == 0b0 then {
        throw(Error_Undefined())
    };
    ()
}

val __xs_Shift : (int, bits(2), int, int, int) -> unit
function __xs_Shift (op, size, n, d, count) = {
    let esize : int = __xs_ESize(size);
    let a : bits(64) = __xs_WR(n);
    result : bits(64) = Zeros(64);
    foreach (e from 0 to 3 by 1 in inc) {
        if e * esize < 64 then {
            let x : bits(64) = ZeroExtend(Elem_read(a, e, esize), 64);
            let c : int = if count > esize then esize else count;
            let r : bits(64) = if op == 0 then {
                let s : bits(128) = SignExtend(Elem_read(a, e, esize), 128);
                let k : int = if esize == 64 then count else MOD(count, 2 * esize);
                LSR(s & LSR(Ones(128), 128 - 2 * esize), k)[63 .. 0]
            } else if op == 1 then {
                LSL(x, c)
            } else if op == 2 then {
                LSR(x, c)
            } else {
                let k : int = MOD(count, esize);
                LSR(x, k) | LSL(x, esize - k)
            };
            result = Elem_set(result, e, esize, r[esize - 1 .. 0])
        }
    };
    __xs_SetW(d, result);
    __xs_SetCASF(__xs_NZFlags(result, esize))
}

function decode_aarch32_instrs_WSRA_A1enc_A_txt (cond, size, Rn, Rd, G, Rm) = {
    if ConditionPassed() then {
        if size == 0b00 then {
            if G == 0b0 then {
                throw(Error_Undefined())
            };
            __xs_Invalid(Rd, Rm)
        } else {
            __xs_Shift(0, size, UInt(Rn), UInt(Rd), __xs_Count(G, Rm))
        }
    };
    ()
}

function decode_aarch32_instrs_WSLL_A1enc_A_txt (cond, size, Rn, Rd, G, Rm) = {
    if ConditionPassed() then {
        if size == 0b00 then {
            if G == 0b0 then {
                throw(Error_Undefined())
            };
            __xs_Invalid(Rd, Rm)
        } else {
            __xs_Shift(1, size, UInt(Rn), UInt(Rd), __xs_Count(G, Rm))
        }
    };
    ()
}

function decode_aarch32_instrs_WSRL_A1enc_A_txt (cond, size, Rn, Rd, G, Rm) = {
    if ConditionPassed() then {
        if size == 0b00 then {
            if G == 0b0 then {
                throw(Error_Undefined())
            };
            __xs_Invalid(Rd, Rm)
        } else {
            __xs_Shift(2, size, UInt(Rn), UInt(Rd), __xs_Count(G, Rm))
        }
    };
    ()
}

function decode_aarch32_instrs_WROR_A1enc_A_txt (cond, size, Rn, Rd, G, Rm) = {
    if ConditionPassed() then {
        if size == 0b00 then {
            if G == 0b0 then {
                throw(Error_Undefined())
            };
            __xs_Invalid(Rd, Rm)
        } else {
            __xs_Shift(3, size, UInt(Rn), UInt(Rd), __xs_Count(G, Rm))
        }
    };
    ()
}

/** ---- Compares, maximum and minimum ---- */

val __xs_Compare : (bits(2), bool, bool, int, int, int) -> unit
function __xs_Compare (size, gt, signed, n, d, m) = {
    if size == 0b11 then {
        throw(Error_Undefined())
    };
    let esize : int = __xs_ESize(size);
    let a : bits(64) = __xs_WR(n);
    let b : bits(64) = __xs_WR(m);
    result : bits(64) = Zeros(64);
    foreach (e from 0 to 7 by 1 in inc) {
        if e * esize < 64 then {
            let x : int = asl_Int(Elem_read(a, e, esize), not_bool(signed));
            let y : int = asl_Int(Elem_read(b, e, esize), not_bool(signed));
            let t : bool = if gt then x > y else x == y;
            result = Elem_set(result, e, esize, if t then Ones(esize) else Zeros(esize))
        }
    };
    __xs_SetW(d, result);
    __xs_SetCASF(__xs_NZFlags(result, esize))
}

function decode_aarch32_instrs_WCMPEQ_A1enc_A_txt (cond, size, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_Compare(size, false, false, UInt(Rn), UInt(Rd), UInt(Rm))
    };
    ()
}

function decode_aarch32_instrs_WCMPGT_A1enc_A_txt (cond, size, U, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_Compare(size, true, U == 0b1, UInt(Rn), UInt(Rd), UInt(Rm))
    };
    ()
}

val __xs_MaxMin : (bits(2), bool, bool, int, int, int) -> unit
function __xs_MaxMin (size, min, signed, n, d, m) = {
    if size == 0b11 then {
        throw(Error_Undefined())
    };
    let esize : int = __xs_ESize(size);
    let a : bits(64) = __xs_WR(n);
    let b : bits(64) = __xs_WR(m);
    result : bits(64) = Zeros(64);
    foreach (e from 0 to 7 by 1 in inc) {
        if e * esize < 64 then {
            let x : int = asl_Int(Elem_read(a, e, esize), not_bool(signed));
            let y : int = asl_Int(Elem_read(b, e, esize), not_bool(signed));
            let r : int = if min then (if x < y then x else y) else (if x > y then x else y);
            result = Elem_set(result, e, esize, get_slice_int(esize, r, 0))
        }
    };
    __xs_SetW(d, result);
    __xs_WCSet(3, __xs_NZFlags(result, esize))
}

function decode_aarch32_instrs_WMAX_A1enc_A_txt (cond, size, U, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_MaxMin(size, false, U == 0b1, UInt(Rn), UInt(Rd), UInt(Rm))
    };
    ()
}

function decode_aarch32_instrs_WMIN_A1enc_A_txt (cond, size, U, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_MaxMin(size, true, U == 0b1, UInt(Rn), UInt(Rd), UInt(Rm))
    };
    ()
}

/** ---- Add and subtract ----
 * sat 00 wraps, 01 saturates unsigned (US), 11 signed (SS) [qemu
 * differs: the US and SS suffixes of DUI0204 chapter 6 and the saturation
 * of its section 4.6.1]; 10 is an invalid form (`__xs_InvalidAddSub`) and
 * doubleword elements are UNDEFINED. A
 * saturated element sets its wCSSF bit [oracle-open: no source at hand
 * says, and QEMU never saturates]. */
val __xs_AddSub : (bits(2), bits(2), bool, int, int, int) -> unit
function __xs_AddSub (size, sat, sub, n, d, m) = {
    if size == 0b11 | sat == 0b10 then {
        throw(Error_Undefined())
    };
    let esize : int = __xs_ESize(size);
    let a : bits(64) = __xs_WR(n);
    let b : bits(64) = __xs_WR(m);
    let unsigned : bool = sat != 0b11;
    result : bits(64) = Zeros(64);
    sats : bits(8) = Zeros(8);
    foreach (e from 0 to 7 by 1 in inc) {
        if e * esize < 64 then {
            let x : int = asl_Int(Elem_read(a, e, esize), unsigned);
            let y : int = asl_Int(Elem_read(b, e, esize), unsigned);
            let s : int = if sub then x - y else x + y;
            if sat == 0b00 then {
                result = Elem_set(result, e, esize, get_slice_int(esize, s, 0))
            } else {
                let (r, q) : (bits('esize), bool) = SatQ(s, esize, unsigned);
                result = Elem_set(result, e, esize, r);
                if q then {
                    sats[__xs_Field(e, esize)] = Bit(0b1)
                }
            }
        }
    };
    __xs_SetW(d, result);
    __xs_SetCASF(__xs_NZFlags(result, esize));
    if sat != 0b00 then {
        __xs_Saturated(sats)
    }
}

function decode_aarch32_instrs_WADD_A1enc_A_txt (cond, size, sat, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        if sat == 0b10 then {
            __xs_InvalidAddSub(size, Rn, Rd, Rm)
        } else {
            __xs_AddSub(size, sat, false, UInt(Rn), UInt(Rd), UInt(Rm))
        }
    };
    ()
}

function decode_aarch32_instrs_WSUB_A1enc_A_txt (cond, size, sat, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        if sat == 0b10 then {
            __xs_InvalidAddSub(size, Rn, Rd, Rm)
        } else {
            __xs_AddSub(size, sat, true, UInt(Rn), UInt(Rd), UInt(Rm))
        }
    };
    ()
}

/** ---- Pack and unpack ---- */

/** WPACK: the elements of wRn (low half of the result) and wRm (high
 * half), each narrowed to half its size with unsigned (US, U clear) or
 * signed (SS) saturation of the signed source [qemu differs: the
 * WPACKHUS form of DUI0204 table 6-2]; a saturated element sets its wCSSF
 * bit [oracle-open]. Byte sources are UNDEFINED. */
function decode_aarch32_instrs_WPACK_A1enc_A_txt (cond, size, U, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        if size == 0b00 then {
            throw(Error_Undefined())
        };
        let esize : int = __xs_ESize(size);
        let half : int = DIV(esize, 2);
        let a : bits(64) = __xs_WR(UInt(Rn));
        let b : bits(64) = __xs_WR(UInt(Rm));
        let count : int = DIV(64, esize);
        result : bits(64) = Zeros(64);
        sats : bits(8) = Zeros(8);
        foreach (e from 0 to 7 by 1 in inc) {
            if e < 2 * count then {
                let src : bits(64) = if e < count then a else b;
                let i : int = if e < count then e else e - count;
                let (r, q) : (bits('half), bool) = SatQ(SInt(Elem_read(src, i, esize)), half, U == 0b0);
                result = Elem_set(result, e, half, r);
                if q then {
                    sats[__xs_Field(e, half)] = Bit(0b1)
                }
            }
        };
        __xs_SetW(UInt(Rd), result);
        __xs_SetCASF(__xs_NZFlags(result, half));
        __xs_Saturated(sats)
    };
    ()
}

/** WUNPCKEH and WUNPCKEL: the high (low) half of wRn's elements, each
 * zero- or (U set) sign-extended to twice its size. */
val __xs_UnpackE : (bits(2), bool, bool, int, int) -> unit
function __xs_UnpackE (size, high, signed, n, d) = {
    if size == 0b11 then {
        throw(Error_Undefined())
    };
    let esize : int = __xs_ESize(size);
    let count : int = DIV(32, esize);
    let a : bits(64) = __xs_WR(n);
    result : bits(64) = Zeros(64);
    foreach (e from 0 to 3 by 1 in inc) {
        if e < count then {
            let x : bits(64) = if signed then SignExtend(Elem_read(a, e + (if high then count else 0), esize), 64) else ZeroExtend(Elem_read(a, e + (if high then count else 0), esize), 64);
            result = Elem_set(result, e, 2 * esize, x[2 * esize - 1 .. 0])
        }
    };
    __xs_SetW(d, result);
    __xs_SetCASF(__xs_NZFlags(result, 2 * esize))
}

function decode_aarch32_instrs_WUNPCKEH_A1enc_A_txt (cond, size, U, Rn, Rd) = {
    if ConditionPassed() then {
        __xs_UnpackE(size, true, U == 0b1, UInt(Rn), UInt(Rd))
    };
    ()
}

function decode_aarch32_instrs_WUNPCKEL_A1enc_A_txt (cond, size, U, Rn, Rd) = {
    if ConditionPassed() then {
        __xs_UnpackE(size, false, U == 0b1, UInt(Rn), UInt(Rd))
    };
    ()
}

/** WUNPCKIH and WUNPCKIL: the high (low) half's elements of wRn and wRm
 * interleaved, wRn's first. */
val __xs_UnpackI : (bits(2), bool, int, int, int) -> unit
function __xs_UnpackI (size, high, n, d, m) = {
    if size == 0b11 then {
        throw(Error_Undefined())
    };
    let esize : int = __xs_ESize(size);
    let count : int = DIV(32, esize);
    let a : bits(64) = __xs_WR(n);
    let b : bits(64) = __xs_WR(m);
    result : bits(64) = Zeros(64);
    foreach (e from 0 to 3 by 1 in inc) {
        if e < count then {
            let i : int = e + (if high then count else 0);
            result = Elem_set(result, 2 * e, esize, Elem_read(a, i, esize));
            result = Elem_set(result, 2 * e + 1, esize, Elem_read(b, i, esize))
        }
    };
    __xs_SetW(d, result);
    __xs_SetCASF(if esize == 16 then __xs_ByteNZ(result) else __xs_NZFlags(result, esize))
}

/** xs: the wCASF of a halfword WUNPCKIH or WUNPCKIL [oracle]: field e (0
 * to 3) holds N as bit 7 and Z as the low byte being zero, of halfword e. */
val __xs_ByteNZ : bits(64) -> bits(32)
function __xs_ByteNZ r = {
    flags : bits(32) = Zeros(32);
    foreach (e from 0 to 3 by 1 in inc) {
        let x : bits(16) = Elem_read(r, e, 16);
        flags[4 * e + 3 .. 4 * e] = __xs_NZ([x[7]], IsZero(x[7 .. 0]))
    };
    return(flags)
}

function decode_aarch32_instrs_WUNPCKIH_A1enc_A_txt (cond, size, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_UnpackI(size, true, UInt(Rn), UInt(Rd), UInt(Rm))
    };
    ()
}

function decode_aarch32_instrs_WUNPCKIL_A1enc_A_txt (cond, size, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        __xs_UnpackI(size, false, UInt(Rn), UInt(Rd), UInt(Rm))
    };
    ()
}

/** WSHUFH: halfword i of the result is halfword imm8[2i+1:2i] of wRn. */
function decode_aarch32_instrs_WSHUFH_A1enc_A_txt (cond, imm, Rn, Rd, imm2) = {
    if ConditionPassed() then {
        let sel : bits(8) = imm @ imm2;
        let a : bits(64) = __xs_WR(UInt(Rn));
        result : bits(64) = Zeros(64);
        foreach (e from 0 to 3 by 1 in inc) {
            result = Elem_set(result, e, 16, Elem_read(a, UInt(sel[2 * e + 1 .. 2 * e]), 16))
        };
        __xs_SetW(UInt(Rd), result);
        __xs_SetCASF(__xs_NZFlags(result, 16))
    };
    ()
}

/** ---- Multiplies and sums ---- */

/** WMUL: the products of the four halfword pairs, unsigned or (U set)
 * signed; L the low 16 bits of each, M (H set) the high 16 bits. */
function decode_aarch32_instrs_WMUL_A1enc_A_txt (cond, U, H, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        let a : bits(64) = __xs_WR(UInt(Rn));
        let b : bits(64) = __xs_WR(UInt(Rm));
        result : bits(64) = Zeros(64);
        foreach (e from 0 to 3 by 1 in inc) {
            let p : int = asl_Int(Elem_read(a, e, 16), U == 0b0) * asl_Int(Elem_read(b, e, 16), U == 0b0);
            result = Elem_set(result, e, 16, get_slice_int(16, p, if H == 0b1 then 16 else 0))
        };
        __xs_SetW(UInt(Rd), result)
    };
    ()
}

/** WMAC: wRd (zero with Z set) plus the sum of the four halfword
 * products, unsigned or (U set) signed, taken modulo 2^32 and
 * zero-extended before it is added, modulo 2^64 [oracle]. */
function decode_aarch32_instrs_WMAC_A1enc_A_txt (cond, U, Z, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        let a : bits(64) = __xs_WR(UInt(Rn));
        let b : bits(64) = __xs_WR(UInt(Rm));
        products : int = 0;
        foreach (e from 0 to 3 by 1 in inc) {
            products = products + asl_Int(Elem_read(a, e, 16), U == 0b0) * asl_Int(Elem_read(b, e, 16), U == 0b0)
        };
        let acc : int = if Z == 0b1 then 0 else UInt(__xs_WR(UInt(Rd)));
        __xs_SetW(UInt(Rd), get_slice_int(64, acc + UInt(get_slice_int(32, products, 0)), 0))
    };
    ()
}

/** WMADD: each word of the result is the sum of the products of its two
 * halfword pairs, unsigned or (U set) signed, modulo 2^32. */
function decode_aarch32_instrs_WMADD_A1enc_A_txt (cond, U, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        let a : bits(64) = __xs_WR(UInt(Rn));
        let b : bits(64) = __xs_WR(UInt(Rm));
        result : bits(64) = Zeros(64);
        foreach (e from 0 to 1 by 1 in inc) {
            let p0 : int = asl_Int(Elem_read(a, 2 * e, 16), U == 0b0) * asl_Int(Elem_read(b, 2 * e, 16), U == 0b0);
            let p1 : int = asl_Int(Elem_read(a, 2 * e + 1, 16), U == 0b0) * asl_Int(Elem_read(b, 2 * e + 1, 16), U == 0b0);
            result = Elem_set(result, e, 32, get_slice_int(32, p0 + p1, 0))
        };
        __xs_SetW(UInt(Rd), result)
    };
    ()
}

/** WSAD: wRd's low word (zero with Z set) plus the sum of the absolute
 * differences of the unsigned bytes (halfwords with H set) [qemu differs:
 * PXA27x manual 1.2.1.2, sum of absolute differences], in the low word;
 * the high word is cleared [oracle]. */
function decode_aarch32_instrs_WSAD_A1enc_A_txt (cond, H, Z, Rn, Rd, Rm) = {
    if ConditionPassed() then {
        let esize : int = if H == 0b1 then 16 else 8;
        let a : bits(64) = __xs_WR(UInt(Rn));
        let b : bits(64) = __xs_WR(UInt(Rm));
        sum : int = if Z == 0b1 then 0 else UInt(__xs_WR(UInt(Rd))[31 .. 0]);
        foreach (e from 0 to 7 by 1 in inc) {
            if e * esize < 64 then {
                let x : int = UInt(Elem_read(a, e, esize));
                let y : int = UInt(Elem_read(b, e, esize));
                sum = sum + (if x > y then x - y else y - x)
            }
        };
        __xs_SetW(UInt(Rd), ZeroExtend(get_slice_int(32, sum, 0), 64))
    };
    ()
}

/** WACC: the sum of wRn's unsigned elements. */
function decode_aarch32_instrs_WACC_A1enc_A_txt (cond, size, Rn, Rd) = {
    if ConditionPassed() then {
        if size == 0b11 then {
            throw(Error_Undefined())
        };
        let esize : int = __xs_ESize(size);
        let a : bits(64) = __xs_WR(UInt(Rn));
        sum : int = 0;
        foreach (e from 0 to 7 by 1 in inc) {
            if e * esize < 64 then {
                sum = sum + UInt(Elem_read(a, e, esize))
            }
        };
        __xs_SetW(UInt(Rd), get_slice_int(64, sum, 0))
    };
    ()
}

/** TMIA, TMIAPH and TMIAxy (on the PXA27x also MIA, MIAPH and MIAxy,
 * with wR0 as acc0): wRd plus the signed product of Rm and Rs (TMIAPH:
 * plus both signed products of their halfword pairs; TMIAxy: of the
 * bottom (x, y clear) or top halfwords of Rm and Rs), modulo 2^64 [qemu
 * differs for TMIA: DUI0204 4.5.11, MIA multiplies 32 by 32 bits]. */
function decode_aarch32_instrs_TMIA_A1enc_A_txt (cond, Rs, Rd, Rm) = {
    if ConditionPassed() then {
        let p : int = SInt(R_read(UInt(Rm))) * SInt(R_read(UInt(Rs)));
        __xs_SetW(UInt(Rd), get_slice_int(64, SInt(__xs_WR(UInt(Rd))) + p, 0))
    };
    ()
}

function decode_aarch32_instrs_TMIAPH_A1enc_A_txt (cond, Rs, Rd, Rm) = {
    if ConditionPassed() then {
        let x : bits(32) = R_read(UInt(Rm));
        let y : bits(32) = R_read(UInt(Rs));
        let p : int = SInt(x[15 .. 0]) * SInt(y[15 .. 0]) + SInt(x[31 .. 16]) * SInt(y[31 .. 16]);
        __xs_SetW(UInt(Rd), get_slice_int(64, SInt(__xs_WR(UInt(Rd))) + p, 0))
    };
    ()
}

function decode_aarch32_instrs_TMIAxy_A1enc_A_txt (cond, x, y, Rs, Rd, Rm) = {
    if ConditionPassed() then {
        let a : bits(32) = R_read(UInt(Rm));
        let b : bits(32) = R_read(UInt(Rs));
        let p : int = SInt(if x == 0b1 then a[31 .. 16] else a[15 .. 0]) * SInt(if y == 0b1 then b[31 .. 16] else b[15 .. 0]);
        __xs_SetW(UInt(Rd), get_slice_int(64, SInt(__xs_WR(UInt(Rd))) + p, 0))
    };
    ()
}

/** ---- Transfers ---- */

/** A control register number that names no register is UNDEFINED. */
val __xs_CheckWC : bits(4) -> unit
function __xs_CheckWC n = {
    if not_bool(UInt(n) <= 3 | n[3 .. 2] == 0b10) then {
        throw(Error_Undefined())
    };
    ()
}

/** TMCR [oracle]: wCID and wCASF ignore the write; wCon sets CUP and then
 * clears the bits written as 1; wCSSF clears the bits written as 1; a
 * wCGR takes the value and sets wCon.CUP. */
function decode_aarch32_instrs_TMCR_A1enc_A_txt (cond, Rn, Rt) = {
    if ConditionPassed() then {
        __xs_CheckWC(Rn);
        let n : int = UInt(Rn);
        let v : bits(32) = R_read(UInt(Rt));
        if n == 1 then {
            __xs_WCSet(1, (__xs_WC(1) | 0x00000001) & not_vec(v))
        } else if n == 2 then {
            __xs_WCSet(2, __xs_WC(2) & not_vec(v))
        } else if n >= 8 then {
            __xs_WCSet(n, v);
            __xs_WCSet(1, __xs_WC(1) | 0x00000001)
        } else {
            ()
        }
    };
    ()
}

/** WLDRW of a control register writes it as it is, changing no other
 * register; wCID ignores it [oracle; wCID is read-only]. */
val __xs_WriteWC : (int, bits(32)) -> unit
function __xs_WriteWC (n, v) = {
    if n != 0 then {
        __xs_WCSet(n, v)
    };
    ()
}

/** TMRC: R15 as Rt is UNDEFINED [oracle; DUI0204 6.3.1: do not use
 * r15]. */
function decode_aarch32_instrs_TMRC_A1enc_A_txt (cond, Rn, Rt) = {
    if ConditionPassed() then {
        __xs_CheckWC(Rn);
        if Rt == 0b1111 then {
            throw(Error_Undefined())
        };
        __xs_ToR(UInt(Rt), __xs_WC(UInt(Rn)))
    };
    ()
}

val __xs_ToR : (int, bits(32)) -> unit
function __xs_ToR (t, v) = {
    if t == 15 then {
        PSTATE.N = [v[31]];
        PSTATE.Z = [v[30]];
        PSTATE.C = [v[29]];
        PSTATE.V = [v[28]]
    } else {
        R_set(t) = v
    }
}

/** TMCRR (MAR with wR0): wRm := RdHi:RdLo. */
function decode_aarch32_instrs_TMCRR_A1enc_A_txt (cond, RdHi, RdLo, Rm) = {
    if ConditionPassed() then {
        __xs_SetW(UInt(Rm), R_read(UInt(RdHi)) @ R_read(UInt(RdLo)))
    };
    ()
}

/** TMRRC (MRA with wR0): RdLo := wRm[31:0], RdHi := wRm[63:32]. */
function decode_aarch32_instrs_TMRRC_A1enc_A_txt (cond, RdHi, RdLo, Rm) = {
    if ConditionPassed() then {
        let v : bits(64) = __xs_WR(UInt(Rm));
        R_set(UInt(RdLo)) = v[31 .. 0];
        R_set(UInt(RdHi)) = v[63 .. 32]
    };
    ()
}

/** TBCST: Rt's low byte, halfword or word in every element of wRd. */
function decode_aarch32_instrs_TBCST_A1enc_A_txt (cond, Rd, Rt, size) = {
    if ConditionPassed() then {
        if size == 0b11 then {
            throw(Error_Undefined())
        };
        let esize : int = __xs_ESize(size);
        let v : bits(32) = R_read(UInt(Rt));
        result : bits(64) = Zeros(64);
        foreach (e from 0 to 7 by 1 in inc) {
            if e * esize < 64 then {
                result = Elem_set(result, e, esize, v[esize - 1 .. 0])
            }
        };
        __xs_SetW(UInt(Rd), result)
    };
    ()
}

/** TINSR: Rt's low element into element imm of wRd (imm taken modulo the
 * element count). */
function decode_aarch32_instrs_TINSR_A1enc_A_txt (cond, Rd, Rt, size, imm) = {
    if ConditionPassed() then {
        if size == 0b11 then {
            throw(Error_Undefined())
        };
        let esize : int = __xs_ESize(size);
        let i : int = MOD(UInt(imm), DIV(64, esize));
        let v : bits(32) = R_read(UInt(Rt));
        __xs_SetW(UInt(Rd), Elem_set(__xs_WR(UInt(Rd)), i, esize, v[esize - 1 .. 0]))
    };
    ()
}

/** TEXTRM: element imm of wRn, zero- or (U set) sign-extended, to Rt. */
function decode_aarch32_instrs_TEXTRM_A1enc_A_txt (cond, size, Rn, Rt, U, imm) = {
    if ConditionPassed() then {
        if size == 0b11 then {
            throw(Error_Undefined())
        };
        let esize : int = __xs_ESize(size);
        let i : int = MOD(UInt(imm), DIV(64, esize));
        let x : bits(64) = ZeroExtend(Elem_read(__xs_WR(UInt(Rn)), i, esize), 64);
        let r : bits(32) = if U == 0b1 then SignExtend(x[esize - 1 .. 0], 32) else ZeroExtend(x[esize - 1 .. 0], 32);
        R_set(UInt(Rt)) = r
    };
    ()
}

/** TEXTRC: the wCASF field of element imm to N, Z, C and V. */
function decode_aarch32_instrs_TEXTRC_A1enc_A_txt (cond, size, imm) = {
    if ConditionPassed() then {
        if size == 0b11 then {
            throw(Error_Undefined())
        };
        let esize : int = __xs_ESize(size);
        let k : int = __xs_Field(MOD(UInt(imm), DIV(64, esize)), esize);
        let f : bits(32) = __xs_WC(3);
        __xs_ToR(15, f[4 * k + 3 .. 4 * k] @ Zeros(28))
    };
    ()
}

/** TANDC and TORC: the AND (OR) of the wCASF fields of every element to
 * N, Z, C and V. */
val __xs_Reduce : (bits(2), bool) -> unit
function __xs_Reduce (size, or) = {
    if size == 0b11 then {
        throw(Error_Undefined())
    };
    let esize : int = __xs_ESize(size);
    let f : bits(32) = __xs_WC(3);
    acc : bits(4) = if or then 0b0000 else 0b1111;
    foreach (e from 0 to 7 by 1 in inc) {
        if e * esize < 64 then {
            let k : int = __xs_Field(e, esize);
            acc = if or then acc | f[4 * k + 3 .. 4 * k] else acc & f[4 * k + 3 .. 4 * k]
        }
    };
    __xs_ToR(15, acc @ Zeros(28))
}

function decode_aarch32_instrs_TANDC_A1enc_A_txt (cond, size) = {
    if ConditionPassed() then {
        __xs_Reduce(size, false)
    };
    ()
}

function decode_aarch32_instrs_TORC_A1enc_A_txt (cond, size) = {
    if ConditionPassed() then {
        __xs_Reduce(size, true)
    };
    ()
}

/** TMOVMSK: the top bit of each element of wRn, element 0 in bit 0; for
 * halfwords, element 3's bit is wRn bit 55 [oracle]. */
function decode_aarch32_instrs_TMOVMSK_A1enc_A_txt (cond, size, Rn, Rt) = {
    if ConditionPassed() then {
        if size == 0b11 then {
            throw(Error_Undefined())
        };
        let esize : int = __xs_ESize(size);
        let a : bits(64) = __xs_WR(UInt(Rn));
        mask : bits(32) = Zeros(32);
        foreach (e from 0 to 7 by 1 in inc) {
            if e * esize < 64 then {
                mask[e] = if esize == 16 & e == 3 then a[55] else a[(e + 1) * esize - 1]
            }
        };
        R_set(UInt(Rt)) = mask
    };
    ()
}

/** ---- Loads and stores ----
 * WLDR and WSTR: byte and halfword offsets are imm8, word and doubleword
 * offsets imm8 times 4; P, U and W as LDC and STC, with P and W both
 * clear UNDEFINED (as for every LDC and STC in sail-arm's decode). The
 * access takes the address as it is (the PXA27x faults on a misaligned
 * one; the fault is the runtime's). A loaded element is zero-extended to
 * 64 bits; a load leaves wCon unchanged [oracle]. */
val __xs_Address : (bits(1), bits(1), bits(1), bits(4), int) -> bits(32)
function __xs_Address (P, U, W, Rn, off) = {
    if P == 0b0 & W == 0b0 then {
        throw(Error_Undefined())
    };
    let base : bits(32) = R_read(UInt(Rn));
    let offset_addr : bits(32) = if U == 0b1 then base + off else base - off;
    return(if P == 0b1 then offset_addr else base)
}

val __xs_Writeback : (bits(1), bits(1), bits(4), int) -> unit
function __xs_Writeback (U, W, Rn, off) = {
    if W == 0b1 then {
        R_set(UInt(Rn)) = if U == 0b1 then R_read(UInt(Rn)) + off else R_read(UInt(Rn)) - off
    };
    ()
}

function decode_aarch32_instrs_WLDRB_A1enc_A_txt (cond, P, U, W, Rn, Rd, imm8) = {
    if ConditionPassed() then {
        let address : bits(32) = __xs_Address(P, U, W, Rn, UInt(imm8));
        let v : bits(8) = __v4t_read(address, 1);
        __xs_Writeback(U, W, Rn, UInt(imm8));
        __xs_WRSet(UInt(Rd), ZeroExtend(v, 64))
    };
    ()
}

function decode_aarch32_instrs_WLDRH_A1enc_A_txt (cond, P, U, W, Rn, Rd, imm8) = {
    if ConditionPassed() then {
        let address : bits(32) = __xs_Address(P, U, W, Rn, UInt(imm8));
        let v : bits(16) = __v4t_read(address, 2);
        __xs_Writeback(U, W, Rn, UInt(imm8));
        __xs_WRSet(UInt(Rd), ZeroExtend(v, 64))
    };
    ()
}

function decode_aarch32_instrs_WLDRW_A1enc_A_txt (cond, P, U, W, Rn, Rd, imm8) = {
    if ConditionPassed() then {
        let address : bits(32) = __xs_Address(P, U, W, Rn, 4 * UInt(imm8));
        let v : bits(32) = __v4t_read(address, 4);
        __xs_Writeback(U, W, Rn, 4 * UInt(imm8));
        __xs_WRSet(UInt(Rd), ZeroExtend(v, 64))
    };
    ()
}

function decode_aarch32_instrs_WLDRD_A1enc_A_txt (cond, P, U, W, Rn, Rd, imm8) = {
    if ConditionPassed() then {
        let address : bits(32) = __xs_Address(P, U, W, Rn, 4 * UInt(imm8));
        let lo : bits(32) = __v4t_read(address, 4);
        let hi : bits(32) = __v4t_read(address + 4, 4);
        __xs_Writeback(U, W, Rn, 4 * UInt(imm8));
        __xs_WRSet(UInt(Rd), hi @ lo)
    };
    ()
}

function decode_aarch32_instrs_WSTRB_A1enc_A_txt (cond, P, U, W, Rn, Rd, imm8) = {
    if ConditionPassed() then {
        let address : bits(32) = __xs_Address(P, U, W, Rn, UInt(imm8));
        __v4t_write(address, 1, __xs_WR(UInt(Rd))[7 .. 0]);
        __xs_Writeback(U, W, Rn, UInt(imm8))
    };
    ()
}

function decode_aarch32_instrs_WSTRH_A1enc_A_txt (cond, P, U, W, Rn, Rd, imm8) = {
    if ConditionPassed() then {
        let address : bits(32) = __xs_Address(P, U, W, Rn, UInt(imm8));
        __v4t_write(address, 2, __xs_WR(UInt(Rd))[15 .. 0]);
        __xs_Writeback(U, W, Rn, UInt(imm8))
    };
    ()
}

function decode_aarch32_instrs_WSTRW_A1enc_A_txt (cond, P, U, W, Rn, Rd, imm8) = {
    if ConditionPassed() then {
        let address : bits(32) = __xs_Address(P, U, W, Rn, 4 * UInt(imm8));
        __v4t_write(address, 4, __xs_WR(UInt(Rd))[31 .. 0]);
        __xs_Writeback(U, W, Rn, 4 * UInt(imm8))
    };
    ()
}

function decode_aarch32_instrs_WSTRD_A1enc_A_txt (cond, P, U, W, Rn, Rd, imm8) = {
    if ConditionPassed() then {
        let address : bits(32) = __xs_Address(P, U, W, Rn, 4 * UInt(imm8));
        let v : bits(64) = __xs_WR(UInt(Rd));
        __v4t_write(address, 4, v[31 .. 0]);
        __v4t_write(address + 4, 4, v[63 .. 32]);
        __xs_Writeback(U, W, Rn, 4 * UInt(imm8))
    };
    ()
}

/** WLDRW and WSTRW of a control register (condition field 1111). */
function decode_aarch32_instrs_WLDRWC_A1enc_A_txt (P, U, W, Rn, Rd, imm8) = {
    __xs_CheckWC(Rd);
    let address : bits(32) = __xs_Address(P, U, W, Rn, 4 * UInt(imm8));
    let v : bits(32) = __v4t_read(address, 4);
    __xs_Writeback(U, W, Rn, 4 * UInt(imm8));
    __xs_WriteWC(UInt(Rd), v)
}

function decode_aarch32_instrs_WSTRWC_A1enc_A_txt (P, U, W, Rn, Rd, imm8) = {
    __xs_CheckWC(Rd);
    let address : bits(32) = __xs_Address(P, U, W, Rn, 4 * UInt(imm8));
    __v4t_write(address, 4, __xs_WC(UInt(Rd)));
    __xs_Writeback(U, W, Rn, 4 * UInt(imm8))
}

/** ---- Decode clauses ---- */

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let RdHi = Slice(__opcode, 16, 4);
    let RdLo = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_TMCRR_A1enc_A_txt(cond, RdHi, RdLo, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, bitzero, bitzero, bitone, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let RdHi = Slice(__opcode, 16, 4);
    let RdLo = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_TMRRC_A1enc_A_txt(cond, RdHi, RdLo, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WOR_A1enc_A_txt(cond, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WXOR_A1enc_A_txt(cond, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WAND_A1enc_A_txt(cond, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitone, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WANDN_A1enc_A_txt(cond, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitone, _, bitzero, _, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let H = Slice(__opcode, 22, 1);
    let R = Slice(__opcode, 20, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WAVG2_A1enc_A_txt(cond, H, R, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, _, _, _, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitone, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let imm = Slice(__opcode, 20, 3);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WALIGNI_A1enc_A_txt(cond, imm, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitone, bitzero, _, _, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitone, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let R = Slice(__opcode, 20, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WALIGNR_A1enc_A_txt(cond, R, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, _, bitzero, bitone, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let G = Slice(__opcode, 8, 1);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WSRA_A1enc_A_txt(cond, size, Rn, Rd, G, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, _, bitzero, bitone, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let G = Slice(__opcode, 8, 1);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WSLL_A1enc_A_txt(cond, size, Rn, Rd, G, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, _, bitzero, bitone, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let G = Slice(__opcode, 8, 1);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WSRL_A1enc_A_txt(cond, size, Rn, Rd, G, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitone, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, _, bitzero, bitone, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let G = Slice(__opcode, 8, 1);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WROR_A1enc_A_txt(cond, size, Rn, Rd, G, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitone, bitone, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WCMPEQ_A1enc_A_txt(cond, size, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, _, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitone, bitone, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let U = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WCMPGT_A1enc_A_txt(cond, size, U, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, _, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let U = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WPACK_A1enc_A_txt(cond, size, U, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitone, bitone, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WUNPCKIH_A1enc_A_txt(cond, size, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, _, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitone, bitone, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let U = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    decode_aarch32_instrs_WUNPCKEH_A1enc_A_txt(cond, size, U, Rn, Rd)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitone, bitone, bitone, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WUNPCKIL_A1enc_A_txt(cond, size, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, _, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitzero, bitzero] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let U = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    decode_aarch32_instrs_WUNPCKEL_A1enc_A_txt(cond, size, U, Rn, Rd)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitzero, _, _, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let U = Slice(__opcode, 21, 1);
    let H = Slice(__opcode, 20, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WMUL_A1enc_A_txt(cond, U, H, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitone, _, _, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let U = Slice(__opcode, 21, 1);
    let Z = Slice(__opcode, 20, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WMAC_A1enc_A_txt(cond, U, Z, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitone, bitzero, _, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let U = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WMADD_A1enc_A_txt(cond, U, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, _, bitzero, _, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, bitone, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let H = Slice(__opcode, 22, 1);
    let Z = Slice(__opcode, 20, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WSAD_A1enc_A_txt(cond, H, Z, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, _, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitzero, bitone, bitone, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let U = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WMAX_A1enc_A_txt(cond, size, U, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, _, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitzero, bitone, bitone, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let U = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WMIN_A1enc_A_txt(cond, size, U, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, _, _, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitone, bitzero, bitzero, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let sat = Slice(__opcode, 20, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WADD_A1enc_A_txt(cond, size, sat, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, _, _, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitone, bitzero, bitone, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let sat = Slice(__opcode, 20, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WSUB_A1enc_A_txt(cond, size, sat, Rn, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    decode_aarch32_instrs_WACC_A1enc_A_txt(cond, size, Rn, Rd)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, _, _, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitone, bitone, bitone, bitzero, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let imm = Slice(__opcode, 20, 4);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let imm2 = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_WSHUFH_A1enc_A_txt(cond, imm, Rn, Rd, imm2)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, bitzero, bitzero, bitzero, _, _, _, _, bitzero, bitzero, bitzero, _, _, _, _, bitone, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let Rs = Slice(__opcode, 12, 4);
    let Rd = Slice(__opcode, 5, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_TMIA_A1enc_A_txt(cond, Rs, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitone, bitzero, bitone, bitzero, bitzero, bitzero, _, _, _, _, bitzero, bitzero, bitzero, _, _, _, _, bitone, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let Rs = Slice(__opcode, 12, 4);
    let Rd = Slice(__opcode, 5, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_TMIAPH_A1enc_A_txt(cond, Rs, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitone, bitzero, bitone, bitone, _, _, _, _, _, _, bitzero, bitzero, bitzero, _, _, _, _, bitone, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let x = Slice(__opcode, 17, 1);
    let y = Slice(__opcode, 16, 1);
    let Rs = Slice(__opcode, 12, 4);
    let Rd = Slice(__opcode, 5, 4);
    let Rm = Slice(__opcode, 0, 4);
    decode_aarch32_instrs_TMIAxy_A1enc_A_txt(cond, x, y, Rs, Rd, Rm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, bitzero, bitzero] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let Rn = Slice(__opcode, 16, 4);
    let Rt = Slice(__opcode, 12, 4);
    decode_aarch32_instrs_TMCR_A1enc_A_txt(cond, Rn, Rt)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, bitzero, bitzero] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let Rn = Slice(__opcode, 16, 4);
    let Rt = Slice(__opcode, 12, 4);
    decode_aarch32_instrs_TMRC_A1enc_A_txt(cond, Rn, Rt)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitone, bitzero, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, _, _, bitzero, bitone, bitzero, bitzero, bitzero, bitzero] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let Rd = Slice(__opcode, 16, 4);
    let Rt = Slice(__opcode, 12, 4);
    let size = Slice(__opcode, 6, 2);
    decode_aarch32_instrs_TBCST_A1enc_A_txt(cond, Rd, Rt, size)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, bitzero, bitone, bitone, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, _, _, bitzero, bitone, bitzero, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let Rd = Slice(__opcode, 16, 4);
    let Rt = Slice(__opcode, 12, 4);
    let size = Slice(__opcode, 6, 2);
    let imm = Slice(__opcode, 0, 3);
    decode_aarch32_instrs_TINSR_A1enc_A_txt(cond, Rd, Rt, size, imm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitzero, bitone, bitzero, bitzero, bitone, bitone, bitone, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitone, bitzero, bitone, bitone, bitone, bitzero, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let imm = Slice(__opcode, 0, 3);
    decode_aarch32_instrs_TEXTRC_A1enc_A_txt(cond, size, imm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitzero, bitone, bitzero, bitzero, bitone, bitone, bitone, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitone, bitzero, bitzero, bitone, bitone, bitzero, bitzero, bitzero, bitzero] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    decode_aarch32_instrs_TANDC_A1enc_A_txt(cond, size)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitzero, bitone, bitzero, bitzero, bitone, bitone, bitone, bitone, bitone, bitone, bitzero, bitzero, bitzero, bitone, bitzero, bitone, bitzero, bitone, bitzero, bitzero, bitzero, bitzero] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    decode_aarch32_instrs_TORC_A1enc_A_txt(cond, size)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitone, bitone, bitone, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rt = Slice(__opcode, 12, 4);
    let U = Slice(__opcode, 3, 1);
    let imm = Slice(__opcode, 0, 3);
    decode_aarch32_instrs_TEXTRM_A1enc_A_txt(cond, size, Rn, Rt, U, imm)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitone, bitzero, _, _, bitzero, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, bitzero, bitzero, bitone, bitone, bitzero, bitzero, bitzero, bitzero] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let size = Slice(__opcode, 22, 2);
    let Rn = Slice(__opcode, 16, 4);
    let Rt = Slice(__opcode, 12, 4);
    decode_aarch32_instrs_TMOVMSK_A1enc_A_txt(cond, size, Rn, Rt)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, _, _, bitzero, _, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, _, _, _, _, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_WLDRB_A1enc_A_txt(cond, P, U, W, Rn, Rd, imm8)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, _, _, bitone, _, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, _, _, _, _, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_WLDRH_A1enc_A_txt(cond, P, U, W, Rn, Rd, imm8)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, _, _, bitzero, _, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, _, _, _, _, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_WLDRW_A1enc_A_txt(cond, P, U, W, Rn, Rd, imm8)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, _, _, bitone, _, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, _, _, _, _, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_WLDRD_A1enc_A_txt(cond, P, U, W, Rn, Rd, imm8)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, _, _, bitzero, _, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, _, _, _, _, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_WSTRB_A1enc_A_txt(cond, P, U, W, Rn, Rd, imm8)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, _, _, bitone, _, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitzero, _, _, _, _, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_WSTRH_A1enc_A_txt(cond, P, U, W, Rn, Rd, imm8)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, _, _, bitzero, _, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, _, _, _, _, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_WSTRW_A1enc_A_txt(cond, P, U, W, Rn, Rd, imm8)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([_, _, _, _, bitone, bitone, bitzero, _, _, bitone, _, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, _, _, _, _, _, _, _, _] as __opcode)) if Slice(__opcode, 28, 4) != 0b1111) = {
    let cond = Slice(__opcode, 28, 4);
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_WSTRD_A1enc_A_txt(cond, P, U, W, Rn, Rd, imm8)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([bitone, bitone, bitone, bitone, bitone, bitone, bitzero, _, _, bitzero, _, bitone, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, _, _, _, _, _, _, _, _] as __opcode))) = {
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_WLDRWC_A1enc_A_txt(P, U, W, Rn, Rd, imm8)
}

function clause __DecodeA32_SysASIMDFP ((pc, ([bitone, bitone, bitone, bitone, bitone, bitone, bitzero, _, _, bitzero, _, bitzero, _, _, _, _, _, _, _, _, bitzero, bitzero, bitzero, bitone, _, _, _, _, _, _, _, _] as __opcode))) = {
    let P = Slice(__opcode, 24, 1);
    let U = Slice(__opcode, 23, 1);
    let W = Slice(__opcode, 21, 1);
    let Rn = Slice(__opcode, 16, 4);
    let Rd = Slice(__opcode, 12, 4);
    let imm8 = Slice(__opcode, 0, 8);
    decode_aarch32_instrs_WSTRWC_A1enc_A_txt(P, U, W, Rn, Rd, imm8)
}
