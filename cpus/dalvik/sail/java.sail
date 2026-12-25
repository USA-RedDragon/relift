/*!
The arithmetic of the Java language as the Java virtual machines define it,
shared by every bytecode that runs Java: the operands come in as bits and
the results go out as bits, with no register, frame or instruction format.
Part of relift, MIT licensed; our own work, written from The Java Language
Specification (Java SE 21, sections 4.2.3, 5.1.3, 15.17 and 15.19,
https://docs.oracle.com/javase/specs/jls/se21/html/) and the Dalvik bytecode
page of the Android Open Source Project
(https://source.android.com/docs/core/runtime/dalvik-bytecode), retrieved
2026-12-24.

A model that loads this file declares the cut line it uses: F32, F64 and
FConvert, IEEE 754 operations in round-to-nearest-even whose
float-to-integer conversion rounds toward zero, saturates and gives 0 for
NaN; rl_j_throw_arith, the ArithmeticException of an integer division or
remainder by zero; and rl_j_frem and rl_j_drem, the remainder of floats
(C fmodf and fmod: truncating, not IEEE remainder).
*/

enum FpKind = {Fp_add, Fp_sub, Fp_mul, Fp_div}

enum ConvKind = {Conv_to_int, Conv_from_int, Conv_float}

/** IEEE single-precision arithmetic. */
val F32 : (FpKind, bits(32), bits(32)) -> bits(32)

/** IEEE double-precision arithmetic. */
val F64 : (FpKind, bits(64), bits(64)) -> bits(64)

/** A conversion of `x` to `m` bits: float to signed integer (round toward zero, saturating, NaN to 0), signed integer to float, or float to float. */
val FConvert : forall 'n 'm. (ConvKind, bits('n), int('m)) -> bits('m)

/** Integer division or remainder by zero: the runtime throws ArithmeticException. */
val rl_j_throw_arith : unit -> unit

val rl_j_frem : (bits(32), bits(32)) -> bits(32)

val rl_j_drem : (bits(64), bits(64)) -> bits(64)

/** 1 when the single `x` is a NaN. */
val JavaNaN32 : bits(32) -> bool

function JavaNaN32 (x) = x[30 .. 23] == 0xFF & x[22 .. 0] != 0b00000000000000000000000

val JavaNaN64 : bits(64) -> bool

function JavaNaN64 (x) = x[62 .. 52] == 0b11111111111 & x[51 .. 0] != 0x0000000000000

/** An unsigned key that orders the non-NaN values of a float format. */
val JavaKey32 : bits(32) -> bits(32)

function JavaKey32 (x) = if x[31] == bitone then not_vec(x) else x | 0x80000000

val JavaKey64 : bits(64) -> bits(64)

function JavaKey64 (x) = if x[63] == bitone then not_vec(x) else x | 0x8000000000000000

/** The comparison of two floats: -1, 0 or 1, and `bias` when either is NaN (-1 for fcmpl and cmpl-float, 1 for fcmpg and cmpg-float). */
val JavaFCmp : (bits(32), bits(32), bits(32)) -> bits(32)

function JavaFCmp (x, y, bias) = {
    if JavaNaN32(x) | JavaNaN32(y) then bias
    else if x == y | (x | y)[30 .. 0] == 0b0000000000000000000000000000000 then 0x00000000
    else if unsigned(JavaKey32(x)) < unsigned(JavaKey32(y)) then 0xFFFFFFFF
    else 0x00000001
}

val JavaDCmp : (bits(64), bits(64), bits(32)) -> bits(32)

function JavaDCmp (x, y, bias) = {
    if JavaNaN64(x) | JavaNaN64(y) then bias
    else if x == y | (x | y)[62 .. 0] == 0b000000000000000000000000000000000000000000000000000000000000000 then 0x00000000
    else if unsigned(JavaKey64(x)) < unsigned(JavaKey64(y)) then 0xFFFFFFFF
    else 0x00000001
}

/** lcmp and cmp-long: -1, 0 or 1. */
val JavaLCmp : (bits(64), bits(64)) -> bits(32)

function JavaLCmp (x, y) = {
    if x == y then 0x00000000
    else if signed(x) < signed(y) then 0xFFFFFFFF
    else 0x00000001
}

/** Integer division (`rem` false) or remainder of 32-bit values: truncating, INT_MIN / -1 is INT_MIN, a zero divisor throws. */
val JavaIDivRem : (bool, bits(32), bits(32)) -> bits(32)

function JavaIDivRem (rem, x, y) = {
    if y == 0x00000000 then rl_j_throw_arith() else ();
    if rem then get_slice_int(32, tmod_int(signed(x), signed(y)), 0)
    else get_slice_int(32, tdiv_int(signed(x), signed(y)), 0)
}

val JavaLDivRem : (bool, bits(64), bits(64)) -> bits(64)

function JavaLDivRem (rem, x, y) = {
    if y == 0x0000000000000000 then rl_j_throw_arith() else ();
    if rem then get_slice_int(64, tmod_int(signed(x), signed(y)), 0)
    else get_slice_int(64, tdiv_int(signed(x), signed(y)), 0)
}

/** The 32-bit integer operation `k` (0 add, 1 sub, 2 mul, 3 div, 4 rem, 5 and, 6 or, 7 xor, 8 shl, 9 shr, 10 ushr, 11 reverse sub) of `x` and `y`; a shift takes its count from the low 5 bits of `y`. */
val JavaIntOp : (int, bits(32), bits(32)) -> bits(32)

function JavaIntOp (k, x, y) = match k {
    0 => x + y,
    1 => x - y,
    2 => mult_bits(x, y),
    3 => JavaIDivRem(false, x, y),
    4 => JavaIDivRem(true, x, y),
    5 => x & y,
    6 => x | y,
    7 => xor_vec(x, y),
    8 => sail_shiftleft(x, unsigned(y[4 .. 0])),
    9 => sail_arith_shiftright(x, unsigned(y[4 .. 0])),
    10 => sail_shiftright(x, unsigned(y[4 .. 0])),
    _ => y - x
}

/** The 64-bit integer operation `k` as in JavaIntOp; a shift takes its count from the low 6 bits of `y`. */
val JavaLongOp : (int, bits(64), bits(64)) -> bits(64)

function JavaLongOp (k, x, y) = match k {
    0 => x + y,
    1 => x - y,
    2 => mult_bits(x, y),
    3 => JavaLDivRem(false, x, y),
    4 => JavaLDivRem(true, x, y),
    5 => x & y,
    6 => x | y,
    7 => xor_vec(x, y),
    8 => sail_shiftleft(x, unsigned(y[5 .. 0])),
    9 => sail_arith_shiftright(x, unsigned(y[5 .. 0])),
    _ => sail_shiftright(x, unsigned(y[5 .. 0]))
}

/** The float operation `k` (0 add, 1 sub, 2 mul, 3 div, 4 rem). */
val JavaFloatOp : (int, bits(32), bits(32)) -> bits(32)

function JavaFloatOp (k, x, y) = match k {
    0 => F32(Fp_add, x, y),
    1 => F32(Fp_sub, x, y),
    2 => F32(Fp_mul, x, y),
    3 => F32(Fp_div, x, y),
    _ => rl_j_frem(x, y)
}

val JavaDoubleOp : (int, bits(64), bits(64)) -> bits(64)

function JavaDoubleOp (k, x, y) = match k {
    0 => F64(Fp_add, x, y),
    1 => F64(Fp_sub, x, y),
    2 => F64(Fp_mul, x, y),
    3 => F64(Fp_div, x, y),
    _ => rl_j_drem(x, y)
}

/** The narrowing and widening conversions: i2b, i2c, i2s, i2l, l2i. */
val JavaI2B : bits(32) -> bits(32)

function JavaI2B (x) = sail_sign_extend(x[7 .. 0], 32)

val JavaI2C : bits(32) -> bits(32)

function JavaI2C (x) = sail_zero_extend(x[15 .. 0], 32)

val JavaI2S : bits(32) -> bits(32)

function JavaI2S (x) = sail_sign_extend(x[15 .. 0], 32)

val JavaI2L : bits(32) -> bits(64)

function JavaI2L (x) = sail_sign_extend(x, 64)

val JavaL2I : bits(64) -> bits(32)

function JavaL2I (x) = x[31 .. 0]

/** Float to integer: toward zero, saturating, NaN to 0. */
val JavaF2I : bits(32) -> bits(32)

function JavaF2I (x) = FConvert(Conv_to_int, x, 32)

val JavaF2L : bits(32) -> bits(64)

function JavaF2L (x) = FConvert(Conv_to_int, x, 64)

val JavaD2I : bits(64) -> bits(32)

function JavaD2I (x) = FConvert(Conv_to_int, x, 32)

val JavaD2L : bits(64) -> bits(64)

function JavaD2L (x) = FConvert(Conv_to_int, x, 64)

/** Integer to float and float to float, to nearest even. */
val JavaI2F : bits(32) -> bits(32)

function JavaI2F (x) = FConvert(Conv_from_int, x, 32)

val JavaI2D : bits(32) -> bits(64)

function JavaI2D (x) = FConvert(Conv_from_int, x, 64)

val JavaL2F : bits(64) -> bits(32)

function JavaL2F (x) = FConvert(Conv_from_int, x, 32)

val JavaL2D : bits(64) -> bits(64)

function JavaL2D (x) = FConvert(Conv_from_int, x, 64)

val JavaF2D : bits(32) -> bits(64)

function JavaF2D (x) = FConvert(Conv_float, x, 64)

val JavaD2F : bits(64) -> bits(32)

function JavaD2F (x) = FConvert(Conv_float, x, 32)

/** Negation: two's complement for integers, a sign flip for floats. */
val JavaINeg : bits(32) -> bits(32)

function JavaINeg (x) = 0x00000000 - x

val JavaLNeg : bits(64) -> bits(64)

function JavaLNeg (x) = 0x0000000000000000 - x

val JavaFNeg : bits(32) -> bits(32)

function JavaFNeg (x) = xor_vec(x, 0x80000000)

val JavaDNeg : bits(64) -> bits(64)

function JavaDNeg (x) = xor_vec(x, 0x8000000000000000)

/** The integer test `k` (0 eq, 1 ne, 2 lt, 3 ge, 4 gt, 5 le) of `x` against `y`. */
val JavaTest : (int, bits(32), bits(32)) -> bool

function JavaTest (k, x, y) = match k {
    0 => x == y,
    1 => x != y,
    2 => signed(x) < signed(y),
    3 => signed(x) >= signed(y),
    4 => signed(x) > signed(y),
    _ => signed(x) <= signed(y)
}
