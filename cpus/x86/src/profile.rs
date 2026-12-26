//! The one CPU every IA-32 template is generated for: an AMD Zen 4 (Ryzen
//! 9 7950X, the oracle machine whose native runs check the lifted code)
//! running 32-bit protected-mode user code under Linux, with the VEX
//! extensions (AVX, AVX2, FMA, F16C) and not the EVEX ones (AVX-512): XCR0
//! enables x87, SSE and AVX state. The generator's cut reads the model's feature
//! registers from [`FEATURES`] and its control registers from the
//! constants here, and the runtime's CPUID answer is built from the same
//! table, so the instructions a program finds in CPUID are the ones the
//! templates lift.
//!
//! The reference CPU is that machine's AMD Zen 4. Undefined flags differ
//! between Intel and AMD (and between generations), so [`UNDEFINED`] is
//! this CPU's, and every known-answer file names the CPU its vectors came
//! from in its first line.
//!
//! RDRAND, RDSEED and RDPID are not offered yet: they need run-time
//! intrinsics.

/// A feature register of the model (`has_*` in `regs.sail`) and whether
/// the profile has it. A feature not listed is absent.
pub const FEATURES: &[(&str, bool)] = &[
    ("has_sse3", true),
    ("has_ssse3", true),
    ("has_sse4_1", true),
    ("has_sse4_2", true),
    ("has_sse4a", true),
    ("has_misalignsse", true),
    ("has_cx16", true),
    ("has_popcnt", true),
    ("has_lzcnt", true),
    ("has_bmi1", true),
    ("has_bmi2", true),
    ("has_aesni", true),
    ("has_pclmulqdq", true),
    ("has_gfni", true),
    ("has_movbe", true),
    ("has_adx", true),
    ("has_sha", true),
    ("has_crc32", true),
    ("has_xsave", true),
    ("has_xsaveopt", true),
    ("has_xsavec", true),
    ("has_xgetbv1", true),
    ("has_prefetchw", true),
    ("has_fma", true),
    ("has_f16c", true),
    ("has_fdp_excptn_only", false),
    ("has_fcs_fds_deprecation", false),
    ("has_rstr_fp_err_ptrs", true),
];

/// Whether the profile has feature register `name`; `None` when `name` is
/// not a feature register.
pub fn feature(name: &str) -> Option<bool> {
    if let Some((_, on)) = FEATURES.iter().find(|(n, _)| *n == name) {
        return Some(*on);
    }
    name.starts_with("has_").then_some(false)
}

/// The values the profile's CPU gives where the model leaves a result
/// undefined: the site and a Sail expression over the model function's
/// locals and registers at that point, which the generator puts in its
/// place. The site is `function:REG` for `REG = undefined`, else
/// `function#n` for the `n`th `undefined` (from 0) one invocation of the
/// function evaluates; `Op0fAF/` and the like in front restrict a rule to
/// one template, and win over a rule without; `@rep` or `@norep` after
/// it restrict it to the template's form with or without an F3 prefix. A site not listed refuses to lift
/// (`LiftError::Unmeasured`), so no undefined value is ever assumed.
/// Every rule is checked by the native vectors of `tests/kat`.
///
/// `x87_save_env#0` to `#3` are the reserved upper words of FCW, FSW, FTW
/// and FDS in the 28-byte environment FNSTENV and FNSAVE store: FFFFH
/// whatever memory held, in 32-bit and 64-bit mode, measured on Zen 4
/// (Ryzen 9 7950X) and Zen 5 (Ryzen 7 9800X3D) alike
/// (`tests/kat64-avx/x87-env.txt`). Zen 2 (the PS5) is inferred from those
/// two later generations, not measured.
pub const UNDEFINED: &[(&str, &str)] = &[
    // XSAVEC with RFBM[1] and MXCSR other than 1F80H may save the SSE
    // component either way (save[1] or 1). With XINUSE = XCR0 (relift.sail)
    // save[1] is RFBM[1] = 1 there already, so both arms are 1.
    ("Op0fC7/exec_xsavec#0", "true"),
    // AF after AND, OR, XOR and TEST is 0.
    ("update_flags_logic:AF", "bitzero"),
    // Shifts by a count other than 0: AF is 1; OF follows the one-bit
    // formula of the last step (for SHR that is 0 past a count of 1); CF
    // past the operand size is the last bit shifted out of the operand
    // zero-extended, which is the model's own CF before the blend.
    ("exec_shl:AF", "bitone"),
    ("exec_shl#0", "OF"),
    ("exec_shl#1", "CF"),
    ("exec_shr:AF", "bitone"),
    ("exec_shr#0", "bitzero"),
    ("exec_shr#1", "CF"),
    ("exec_sar:AF", "bitone"),
    ("exec_sar#0", "bitzero"),
    // Rotates by more than one: OF follows the one-bit formula of ROL,
    // ROR and RCL (the result's top bit XOR CF, or its top two bits),
    // and for RCR the result's top two bits, as for ROR, not the
    // one-bit RCR formula on the operand.
    ("exec_rol#0", "OF"),
    ("exec_ror#0", "OF"),
    ("exec_rcl#0", "OF"),
    (
        "exec_rcr#0",
        "rotr(a @ CF, masked % (length(a) + 1))[length(a)] ^ rotr(a @ CF, masked % (length(a) + 1))[length(a) - 1]",
    ),
    // MUL and IMUL keep SF, ZF, AF and PF.
    ("exec_mul:SF", "SF"),
    ("exec_mul:ZF", "ZF"),
    ("exec_mul:AF", "AF"),
    ("exec_mul:PF", "PF"),
    ("exec_imul_1:SF", "SF"),
    ("exec_imul_1:ZF", "ZF"),
    ("exec_imul_1:AF", "AF"),
    ("exec_imul_1:PF", "PF"),
    ("Op69/decode_execute:SF", "SF"),
    ("Op69/decode_execute:ZF", "ZF"),
    ("Op69/decode_execute:AF", "AF"),
    ("Op69/decode_execute:PF", "PF"),
    ("Op6B/decode_execute:SF", "SF"),
    ("Op6B/decode_execute:ZF", "ZF"),
    ("Op6B/decode_execute:AF", "AF"),
    ("Op6B/decode_execute:PF", "PF"),
    ("Op0fAF/dispatch_2byte_gpr:SF", "SF"),
    ("Op0fAF/dispatch_2byte_gpr:ZF", "ZF"),
    ("Op0fAF/dispatch_2byte_gpr:AF", "AF"),
    ("Op0fAF/dispatch_2byte_gpr:PF", "PF"),
    // DIV and IDIV keep CF and OF and set SF 0, ZF 0, AF 1 and PF 0.
    ("exec_div:CF", "CF"),
    ("exec_div:OF", "OF"),
    ("exec_div:SF", "bitzero"),
    ("exec_div:ZF", "bitzero"),
    ("exec_div:AF", "bitone"),
    ("exec_div:PF", "bitzero"),
    ("exec_idiv:CF", "CF"),
    ("exec_idiv:OF", "OF"),
    ("exec_idiv:SF", "bitzero"),
    ("exec_idiv:ZF", "bitzero"),
    ("exec_idiv:AF", "bitone"),
    ("exec_idiv:PF", "bitzero"),
    // BT, BTS, BTR and BTC keep OF, SF, AF and PF.
    ("Op0fA3/dispatch_2byte_gpr:OF", "OF"),
    ("Op0fA3/dispatch_2byte_gpr:SF", "SF"),
    ("Op0fA3/dispatch_2byte_gpr:AF", "AF"),
    ("Op0fA3/dispatch_2byte_gpr:PF", "PF"),
    ("Op0fAB/dispatch_2byte_gpr:OF", "OF"),
    ("Op0fAB/dispatch_2byte_gpr:SF", "SF"),
    ("Op0fAB/dispatch_2byte_gpr:AF", "AF"),
    ("Op0fAB/dispatch_2byte_gpr:PF", "PF"),
    ("Op0fB3/dispatch_2byte_gpr:OF", "OF"),
    ("Op0fB3/dispatch_2byte_gpr:SF", "SF"),
    ("Op0fB3/dispatch_2byte_gpr:AF", "AF"),
    ("Op0fB3/dispatch_2byte_gpr:PF", "PF"),
    ("Op0fBB/dispatch_2byte_gpr:OF", "OF"),
    ("Op0fBB/dispatch_2byte_gpr:SF", "SF"),
    ("Op0fBB/dispatch_2byte_gpr:AF", "AF"),
    ("Op0fBB/dispatch_2byte_gpr:PF", "PF"),
    ("Op0fBA/dispatch_2byte_gpr:OF", "OF"),
    ("Op0fBA/dispatch_2byte_gpr:SF", "SF"),
    ("Op0fBA/dispatch_2byte_gpr:AF", "AF"),
    ("Op0fBA/dispatch_2byte_gpr:PF", "PF"),
    // BSF and BSR clear CF, OF, SF and AF and set PF from the index
    // they write, or to 1 for a zero source; TZCNT and LZCNT keep OF and
    // clear SF, AF and PF. The high half of a 64-bit register after a
    // 32-bit BSF or BSR is outside 32-bit code.
    ("Op0fBC/dispatch_2byte_gpr:CF", "bitzero"),
    (
        "Op0fBC/dispatch_2byte_gpr:OF",
        "if pfx.has_rep then OF else bitzero",
    ),
    ("Op0fBC/dispatch_2byte_gpr:SF", "bitzero"),
    ("Op0fBC/dispatch_2byte_gpr:AF", "bitzero"),
    (
        "Op0fBC/dispatch_2byte_gpr:PF@norep",
        "if zf == bitone then bitone else compute_PF(result[7..0])",
    ),
    ("Op0fBC/dispatch_2byte_gpr:PF@rep", "bitzero"),
    ("Op0fBC/dispatch_2byte_gpr#0", "0x00000000"),
    ("Op0fBD/dispatch_2byte_gpr:CF", "bitzero"),
    (
        "Op0fBD/dispatch_2byte_gpr:OF",
        "if pfx.has_rep then OF else bitzero",
    ),
    ("Op0fBD/dispatch_2byte_gpr:SF", "bitzero"),
    ("Op0fBD/dispatch_2byte_gpr:AF", "bitzero"),
    (
        "Op0fBD/dispatch_2byte_gpr:PF@norep",
        "if zf == bitone then bitone else compute_PF(result[7..0])",
    ),
    ("Op0fBD/dispatch_2byte_gpr:PF@rep", "bitzero"),
    ("Op0fBD/dispatch_2byte_gpr#0", "0x00000000"),
    // ANDN, BLSR, BLSMSK, BLSI and BZHI clear AF and set PF from the
    // result's low byte; BEXTR sets AF, clears SF and sets PF so.
    ("OpV0f38F2/dispatch_vex_0f38_arith:AF", "bitzero"),
    (
        "OpV0f38F2/dispatch_vex_0f38_arith:PF",
        "compute_PF(result[7..0])",
    ),
    ("OpV0f38F3/dispatch_vex_0f38_arith:AF", "bitzero"),
    (
        "OpV0f38F3/dispatch_vex_0f38_arith:PF",
        "compute_PF(result[7..0])",
    ),
    ("OpV0f38F5/dispatch_vex_0f38_arith:AF", "bitzero"),
    (
        "OpV0f38F5/dispatch_vex_0f38_arith:PF",
        "compute_PF(result[7..0])",
    ),
    ("OpV0f38F7/dispatch_vex_0f38_arith:SF", "bitzero"),
    ("OpV0f38F7/dispatch_vex_0f38_arith:AF", "bitone"),
    (
        "OpV0f38F7/dispatch_vex_0f38_arith:PF",
        "compute_PF(result[7..0])",
    ),
    // SHLD and SHRD by a count other than 0 set AF.
    // and OF by a count past 1 follows the one-bit formula of the last step
    // (the top bit before it against the top bit after it, measured on this
    // CPU), not the formula on the first operand the model keeps.
    (
        "exec_shld#0",
        "if os == 16 & count >= 16 then bitzero else wide[os * 2 - 1 - clamped] ^ wide[os * 2 - clamped]",
    ),
    (
        "exec_shrd#0",
        "wide[os - 1 + clamped] ^ wide[os - 2 + clamped]",
    ),
    // A count past the operand size is reachable only with a 66 prefix
    // (16 bits). The Zen 4 shifts the destination, the source and the
    // source again (SHLD) or the source, the source and the destination
    // (SHRD) as one word; CF is 0, AF is 1, SF, ZF and PF follow the
    // result, OF is 0 for SHLD and the last-step formula for SHRD.
    ("exec_shld#1", "bitzero"),
    ("exec_shld#2", "bitzero"),
    (
        "exec_shld#3",
        "if os == 16 then ((d @ s @ s) << count)[(os * 3 - 1)..(os * 2)][os - 1] else bitzero",
    ),
    (
        "exec_shld#4",
        "if os == 16 then ((0b0 @ ((d @ s @ s) << count)[(os * 3 - 1)..(os * 2)]) - 1)[os] else bitzero",
    ),
    (
        "exec_shld#5",
        "if os == 16 then compute_PF(((d @ s @ s) << count)[(os * 3 - 1)..(os * 2)][7..0]) else bitzero",
    ),
    ("exec_shld#6", "bitone"),
    (
        "exec_shld#7",
        "if os == 16 then ((d @ s @ s) << count)[(os * 3 - 1)..(os * 2)] else zeros(os)",
    ),
    ("exec_shrd#1", "bitzero"),
    (
        "exec_shrd#2",
        "if os == 16 then (s @ s @ d)[count + os - 1] ^ (s @ s @ d)[count + os - 2] else bitzero",
    ),
    (
        "exec_shrd#3",
        "if os == 16 then ((s @ s @ d) >> count)[(os - 1)..0][os - 1] else bitzero",
    ),
    (
        "exec_shrd#4",
        "if os == 16 then ((0b0 @ ((s @ s @ d) >> count)[(os - 1)..0]) - 1)[os] else bitzero",
    ),
    (
        "exec_shrd#5",
        "if os == 16 then compute_PF(((s @ s @ d) >> count)[(os - 1)..0][7..0]) else bitzero",
    ),
    ("exec_shrd#6", "bitone"),
    (
        "exec_shrd#7",
        "if os == 16 then ((s @ s @ d) >> count)[(os - 1)..0] else zeros(os)",
    ),
    ("exec_shld:AF", "bitone"),
    ("exec_shrd:AF", "bitone"),
    ("x87_save_env#0", "0xFFFF"),
    ("x87_save_env#1", "0xFFFF"),
    ("x87_save_env#2", "0xFFFF"),
    ("x87_save_env#3", "0xFFFF"),
];

/// CR0 as Linux sets it for user code: PE, MP, ET, NE, WP, AM and PG; EM
/// and TS clear (the kernel's lazy FPU switching is invisible to the
/// program).
pub const CR0: u64 = 0x8005_0033;
/// CR4: PSE, PAE, PGE, OSFXSR, OSXMMEXCPT, UMIP and OSXSAVE.
pub const CR4: u64 = 0x0004_0EB0;
/// The XSAVE state components as `(size, standard offset, 64-byte aligned
/// in the compacted form)` by component number, CPUID leaf 0DH subleaf `i`
/// of the profile's CPU (Zen 4) for the components XCR0 enables: the AVX
/// upper halves (2) are 256 bytes at 576. x87 (0) and SSE (1) live in the
/// legacy region and report none; every other component is disabled.
pub const XSAVE_COMPONENTS: [(u32, u32, bool); 19] = {
    let mut c = [(0, 0, false); 19];
    c[2] = (256, 576, false);
    c
};

/// XCR0: x87, SSE and AVX state.
pub const XCR0: u64 = 0x7;

/// MXCSR_MASK as FXSAVE stores it (measured on the Zen 4): bit 17, MM,
/// the misaligned-SSE mask of `has_misalignsse`, is writable.
pub const MXCSR_MASK: u32 = 0x0002_FFFF;
/// EFER: SCE, LME, LMA and NXE of the 64-bit kernel; the program runs in
/// compatibility mode, which the model's 32-bit rules match for user code.
pub const EFER: u64 = 0xD01;
