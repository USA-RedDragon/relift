//! The one CPU every IA-32 template is generated for: an AMD Zen 4 (Ryzen
//! 9 7950X, the oracle machine whose native runs check the lifted code)
//! running 32-bit protected-mode user code under Linux, with the VEX and
//! EVEX extensions (AVX, AVX2, AVX-512, FMA, F16C) not offered: XCR0 enables
//! only x87 and SSE state. The generator's cut reads the model's feature
//! registers from [`FEATURES`] and its control registers from the
//! constants here, and the runtime's CPUID answer is built from the same
//! table, so the instructions a program finds in CPUID are the ones the
//! templates lift.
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
/// undefined: the site, `function#n` for the `n`th `undefined` (from 0)
/// one invocation of the model function evaluates, and a Sail expression
/// over that function's locals and registers at that point, which the
/// generator puts in its place. A site not listed refuses to lift
/// (`LiftError::Unmeasured`), so no undefined value is ever assumed.
/// Every rule is checked by the native vectors of `tests/kat`.
pub const UNDEFINED: &[(&str, &str)] = &[
    // AF after AND, OR, XOR and TEST is 0.
    ("update_flags_logic#0", "bitzero"),
    // Shifts by a count other than 0: AF is 1; OF follows the one-bit
    // formula of the last step (for SHR that is 0 past a count of 1); CF
    // past the operand size is the last bit shifted out of the operand
    // zero-extended, which is the model's own CF before the blend.
    ("exec_shl#0", "bitone"),
    ("exec_shl#1", "OF"),
    ("exec_shl#2", "CF"),
    ("exec_shr#0", "bitone"),
    ("exec_shr#1", "bitzero"),
    ("exec_shr#2", "CF"),
    ("exec_sar#0", "bitone"),
    ("exec_sar#1", "bitzero"),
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
];

/// CR0 as Linux sets it for user code: PE, MP, ET, NE, WP, AM and PG; EM
/// and TS clear (the kernel's lazy FPU switching is invisible to the
/// program).
pub const CR0: u64 = 0x8005_0033;
/// CR4: PSE, PAE, PGE, OSFXSR, OSXMMEXCPT, UMIP and OSXSAVE.
pub const CR4: u64 = 0x0004_0EB0;
/// XCR0: x87 and SSE state only.
pub const XCR0: u64 = 0x3;
/// EFER: SCE, LME, LMA and NXE of the 64-bit kernel; the program runs in
/// compatibility mode, which the model's 32-bit rules match for user code.
pub const EFER: u64 = 0xD01;
