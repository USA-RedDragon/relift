//! The floating-point operations the Sail model leaves to its C externs
//! (`__f32_add` and the rest of `extern.sail`), as IR intrinsics the
//! runtime's `runtime/cpus/x86/fp.c` computes on Berkeley SoftFloat with
//! x86's rules: one implementation, checked against the native CPU by the
//! known answers of `tests/kat-fp` run as emitted C.
//!
//! Each intrinsic takes the operands, zero-extended to 128 bits, and last
//! the control register (MXCSR for the SSE ones, the x87 control word for
//! the x87 ones), and gives the result in the low bits and the exception
//! flags at bit [`FLAGS_AT`] (IE, DE, ZE, OE, UE, PE, MXCSR's order); an x87
//! one gives the C1 bit (the result was rounded up) at bit [`C1_AT`].

/// Where an intrinsic's result has its exception flags.
pub const FLAGS_AT: u32 = 96;

/// Where an x87 intrinsic's result has C1.
pub const C1_AT: u32 = 102;

/// Which control and status register an operation uses.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Unit {
    /// SSE: MXCSR.
    Sse,
    /// x87: the control and status words.
    X87,
}

/// One operation: the model's extern (without the leading `__`), its
/// intrinsic, the number of operands, the result width and its unit.
#[derive(Clone, Copy, Debug)]
pub struct FpFn {
    /// The model's extern, `f32_add` for `__f32_add`.
    pub ext: &'static str,
    /// The intrinsic, `x86.f32_add`.
    pub name: &'static str,
    /// The operands (the control register comes after them).
    pub args: usize,
    /// The result width in bits.
    pub width: u32,
    /// The unit.
    pub unit: Unit,
}

const fn sse(ext: &'static str, name: &'static str, args: usize, width: u32) -> FpFn {
    FpFn {
        ext,
        name,
        args,
        width,
        unit: Unit::Sse,
    }
}

const fn x87(ext: &'static str, name: &'static str, args: usize, width: u32) -> FpFn {
    FpFn {
        ext,
        name,
        args,
        width,
        unit: Unit::X87,
    }
}

/// The operations.
pub const FNS: &[FpFn] = &[
    sse("f32_add", "x86.f32_add", 2, 32),
    sse("f32_sub", "x86.f32_sub", 2, 32),
    sse("f32_mul", "x86.f32_mul", 2, 32),
    sse("f32_div", "x86.f32_div", 2, 32),
    sse("f32_sqrt", "x86.f32_sqrt", 1, 32),
    sse("f32_min", "x86.f32_min", 2, 32),
    sse("f32_max", "x86.f32_max", 2, 32),
    sse("f64_add", "x86.f64_add", 2, 64),
    sse("f64_sub", "x86.f64_sub", 2, 64),
    sse("f64_mul", "x86.f64_mul", 2, 64),
    sse("f64_div", "x86.f64_div", 2, 64),
    sse("f64_sqrt", "x86.f64_sqrt", 1, 64),
    sse("f64_min", "x86.f64_min", 2, 64),
    sse("f64_max", "x86.f64_max", 2, 64),
    sse("f32_compare", "x86.f32_compare", 2, 2),
    sse("f64_compare", "x86.f64_compare", 2, 2),
    sse("f32_compare_s", "x86.f32_compare_s", 2, 2),
    sse("f64_compare_s", "x86.f64_compare_s", 2, 2),
    sse("int32_to_f32", "x86.int32_to_f32", 1, 32),
    sse("int32_to_f64", "x86.int32_to_f64", 1, 64),
    sse("int64_to_f32", "x86.int64_to_f32", 1, 32),
    sse("int64_to_f64", "x86.int64_to_f64", 1, 64),
    sse("f32_to_int32", "x86.f32_to_int32", 1, 32),
    sse("f32_to_int64", "x86.f32_to_int64", 1, 64),
    sse("f64_to_int32", "x86.f64_to_int32", 1, 32),
    sse("f64_to_int64", "x86.f64_to_int64", 1, 64),
    sse("f32_to_int32_trunc", "x86.f32_to_int32_trunc", 1, 32),
    sse("f32_to_int64_trunc", "x86.f32_to_int64_trunc", 1, 64),
    sse("f64_to_int32_trunc", "x86.f64_to_int32_trunc", 1, 32),
    sse("f64_to_int64_trunc", "x86.f64_to_int64_trunc", 1, 64),
    sse("f32_to_f64", "x86.f32_to_f64", 1, 64),
    sse("f64_to_f32", "x86.f64_to_f32", 1, 32),
    sse("f32_round", "x86.f32_round", 2, 32),
    sse("f64_round", "x86.f64_round", 2, 64),
    sse("f32_fmadd", "x86.f32_fmadd", 3, 32),
    sse("f32_fmsub", "x86.f32_fmsub", 3, 32),
    sse("f32_fnmadd", "x86.f32_fnmadd", 3, 32),
    sse("f32_fnmsub", "x86.f32_fnmsub", 3, 32),
    sse("f64_fmadd", "x86.f64_fmadd", 3, 64),
    sse("f64_fmsub", "x86.f64_fmsub", 3, 64),
    sse("f64_fnmadd", "x86.f64_fnmadd", 3, 64),
    sse("f64_fnmsub", "x86.f64_fnmsub", 3, 64),
    x87("f80_add", "x86.f80_add", 2, 80),
    x87("f80_sub", "x86.f80_sub", 2, 80),
    x87("f80_mul", "x86.f80_mul", 2, 80),
    x87("f80_div", "x86.f80_div", 2, 80),
    x87("f80_sqrt", "x86.f80_sqrt", 1, 80),
    x87("f80_round", "x86.f80_round", 1, 80),
    x87("f80_compare", "x86.f80_compare", 2, 2),
    x87("f80_ucompare", "x86.f80_ucompare", 2, 2),
    x87("f80_from_f32", "x86.f80_from_f32", 1, 80),
    x87("f80_from_f64", "x86.f80_from_f64", 1, 80),
    x87("f80_from_f32_with", "x86.f80_from_f32_with", 2, 80),
    x87("f80_from_f64_with", "x86.f80_from_f64_with", 2, 80),
    x87("f80_from_int16", "x86.f80_from_int16", 1, 80),
    x87("f80_from_int32", "x86.f80_from_int32", 1, 80),
    x87("f80_from_int64", "x86.f80_from_int64", 1, 80),
    x87("f80_to_f32", "x86.f80_to_f32", 1, 32),
    x87("f80_to_f64", "x86.f80_to_f64", 1, 64),
    x87("f80_to_int16", "x86.f80_to_int16", 1, 16),
    x87("f80_to_int32", "x86.f80_to_int32", 1, 32),
    x87("f80_to_int64", "x86.f80_to_int64", 1, 64),
    x87("f80_to_int16_trunc", "x86.f80_to_int16_trunc", 1, 16),
    x87("f80_to_int32_trunc", "x86.f80_to_int32_trunc", 1, 32),
    x87("f80_to_int64_trunc", "x86.f80_to_int64_trunc", 1, 64),
    x87("f80_prem", "x86.f80_prem", 2, 84),
    x87("f80_prem1", "x86.f80_prem1", 2, 84),
    x87("f80_scale", "x86.f80_scale", 2, 80),
    x87("f80_from_bcd", "x86.f80_from_bcd", 1, 80),
    x87("f80_atan2", "x86.f80_atan2", 2, 80),
    x87("f80_yl2x", "x86.f80_yl2x", 2, 80),
    x87("f80_yl2xp1", "x86.f80_yl2xp1", 2, 80),
    x87("f80_2xm1", "x86.f80_2xm1", 1, 80),
    x87("f80_sin", "x86.f80_sin", 1, 80),
    x87("f80_cos", "x86.f80_cos", 1, 80),
    x87("f80_tan", "x86.f80_tan", 1, 80),
    x87("f80_sincos_sin", "x86.f80_sincos_sin", 1, 80),
    x87("f80_sincos_cos", "x86.f80_sincos_cos", 1, 80),
    x87("f80_to_bcd", "x86.f80_to_bcd", 1, 80),
    x87("f80_extract_exponent", "x86.f80_extract_exponent", 1, 80),
    x87(
        "f80_extract_significand",
        "x86.f80_extract_significand",
        1,
        80,
    ),
];

/// The operation of the model's extern `ext` (without `__`).
pub fn by_ext(ext: &str) -> Option<&'static FpFn> {
    FNS.iter().find(|f| f.ext == ext)
}

/// The operation of intrinsic `name`.
pub fn by_name(name: &str) -> Option<&'static FpFn> {
    FNS.iter().find(|f| f.name == name)
}
