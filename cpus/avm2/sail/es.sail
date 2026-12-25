/*!
The ECMAScript side of the Flash virtual machines, shared by AVM2 (and AVM1
later): the values the bytecodes compute on and the arithmetic ECMA-262 3rd
edition defines on them. It names no instruction, frame or format, so another
bytecode model loads the same file by path. Part of relift, MIT licensed; our
own work, written from ECMA-262 3rd edition (December 1999, sections 8.5, 9.2,
9.3, 9.5, 9.6, 11.5.3, 11.8.5 and 11.9.3) and the ActionScript Virtual Machine
2 Overview (Adobe, May 2007).

A value is two words, a tag and a payload. The tags are the discriminants of
Ruffle's `Value` (core/src/avm2/value.rs), in its declaration order, so the
runtime converts without a table:

    0x00 undefined  payload 0
    0x01 null       payload 0
    0x02 Boolean    payload 0 or 1
    0x03 Number     payload the bits of an IEEE double
    0x04 int        payload the 32-bit integer, sign-extended to 64 bits
    0x05 String     payload a handle of the runtime
    0x06 Object     payload a handle of the runtime

There is no uint tag: as in Ruffle, a uint below 2^31 is an int and any other
is a Number (EsUint). Number and int of the same value are the same
ECMAScript value; the operations below choose the tag Ruffle's interpreter
gives, so results compare equal to its own.

The arithmetic here is defined on the number-like tags only (int, Number,
Boolean): EsNumberLike says when it applies. Anything else (strings, objects,
undefined and null) goes to the runtime, since ToPrimitive may run AS3 code.

A model that loads this file declares nothing more: the cut line it needs is
declared here. F64 is an IEEE double operation in round-to-nearest-even
(Fp_trunc rounds its first operand toward zero to an integral value);
FConvert converts a double to a signed integer toward zero (saturating, NaN to
0), a signed or unsigned integer to a double, or between single and double;
rl_es_fmod is C fmod, the remainder of `%` (11.5.3: truncating, the sign of the
dividend).
*/

/** An ECMAScript value: its tag (above) and its payload. */
struct Value = {
    tag : bits(8),
    payload : bits(64)
}

enum FpKind = {Fp_add, Fp_sub, Fp_mul, Fp_div, Fp_trunc}

enum ConvKind = {Conv_to_int, Conv_from_int, Conv_from_uint, Conv_float}

/** An IEEE double operation; Fp_trunc ignores its second operand. */
val F64 : (FpKind, bits(64), bits(64)) -> bits(64)

/** A conversion of `x` to `m` bits: double to signed integer (toward zero, saturating, NaN to 0), signed or unsigned integer to double, or single to double and back. */
val FConvert : forall 'n 'm. (ConvKind, bits('n), int('m)) -> bits('m)

/** C fmod of two doubles. */
val rl_es_fmod : (bits(64), bits(64)) -> bits(64)

val EsUndefined : unit -> Value

function EsUndefined () = struct { tag = 0x00, payload = 0x0000000000000000 }

val EsNull : unit -> Value

function EsNull () = struct { tag = 0x01, payload = 0x0000000000000000 }

val EsBool : bool -> Value

function EsBool (b) = struct { tag = 0x02, payload = if b then 0x0000000000000001 else 0x0000000000000000 }

val EsNumber : bits(64) -> Value

function EsNumber (x) = struct { tag = 0x03, payload = x }

val EsInt : bits(32) -> Value

function EsInt (x) = struct { tag = 0x04, payload = sail_sign_extend(x, 64) }

/** A uint: an int below 2^31, else a Number. */
val EsUint : bits(32) -> Value

function EsUint (x) = if x[31] == bitzero then EsInt(x) else EsNumber(FConvert(Conv_from_uint, x, 64))

/** The quiet NaN Number. */
val EsNaN : unit -> Value

function EsNaN () = EsNumber(0x7FF8000000000000)

/** A Number result as Ruffle's try_promote_number gives it: an int when the double is exactly one (not -0), else the Number. */
val EsPromote : bits(64) -> Value

function EsPromote (x) = {
    let i : bits(32) = FConvert(Conv_to_int, x, 32);
    let back : bits(64) = FConvert(Conv_from_int, i, 64);
    if back == x then EsInt(i) else EsNumber(x)
}

val EsIsInt : Value -> bool

function EsIsInt (v) = v.tag == 0x04

val EsIsNumeric : Value -> bool

function EsIsNumeric (v) = v.tag == 0x03 | v.tag == 0x04

/** The tags the arithmetic here is defined on: int, Number and Boolean. */
val EsNumberLike : Value -> bool

function EsNumberLike (v) = v.tag == 0x02 | v.tag == 0x03 | v.tag == 0x04

/** The tags ToBoolean needs no runtime for: all but String. */
val EsBoolLike : Value -> bool

function EsBoolLike (v) = v.tag != 0x05

/** The tags equality needs no runtime for: undefined, null, Boolean, Number and int. */
val EsEqLike : Value -> bool

function EsEqLike (v) = unsigned(v.tag) <= 4

/** 1 when the double `x` is a NaN. */
val EsIsNaN : bits(64) -> bool

function EsIsNaN (x) = x[62 .. 52] == 0b11111111111 & x[51 .. 0] != 0x0000000000000

/** ToNumber (9.3) of a number-like value. */
val EsToNumber : Value -> bits(64)

function EsToNumber (v) = {
    if v.tag == 0x03 then v.payload
    else if v.tag == 0x04 then FConvert(Conv_from_int, v.payload[31 .. 0], 64)
    else if v.payload[0] == bitone then 0x3FF0000000000000
    else 0x0000000000000000
}

/** ToInt32 (9.5) of a double: NaN, the infinities and the zeros give 0; else the value truncated toward zero, modulo 2^32. The remainder by 2^32 is exact in doubles: x * 2^-32 and its truncation times 2^32 lose no bit. */
val EsDoubleToInt32 : bits(64) -> bits(32)

function EsDoubleToInt32 (x) = {
    let q = F64(Fp_trunc, F64(Fp_mul, x, 0x3DF0000000000000), x);
    let r = F64(Fp_sub, x, F64(Fp_mul, q, 0x41F0000000000000));
    let i : bits(64) = FConvert(Conv_to_int, r, 64);
    i[31 .. 0]
}

/** ToInt32 of a number-like value. */
val EsToInt32 : Value -> bits(32)

function EsToInt32 (v) = if v.tag == 0x03 then EsDoubleToInt32(v.payload) else v.payload[31 .. 0]

/** ToUint32 (9.6): the same 32 bits as ToInt32, read unsigned. */
val EsToUint32 : Value -> bits(32)

function EsToUint32 (v) = EsToInt32(v)

/** ToBoolean (9.2) of a value that is not a String. */
val EsToBoolean : Value -> bool

function EsToBoolean (v) = {
    if unsigned(v.tag) <= 1 then false
    else if v.tag == 0x02 then v.payload[0] == bitone
    else if v.tag == 0x03 then not_bool(EsIsNaN(v.payload)) & (v.payload & 0x7FFFFFFFFFFFFFFF) != 0x0000000000000000
    else if v.tag == 0x04 then v.payload[31 .. 0] != 0x00000000
    else true
}

/** An unsigned key that orders the non-NaN doubles. */
val EsKey : bits(64) -> bits(64)

function EsKey (x) = if x[63] == bitone then not_vec(x) else x | 0x8000000000000000

/** Whether either double is a NaN: the comparison is undefined (11.8.5). */
val EsUnordered : (bits(64), bits(64)) -> bool

function EsUnordered (x, y) = EsIsNaN(x) | EsIsNaN(y)

/** Whether `x < y` holds for doubles (11.8.5): false when unordered, and -0 is not less than +0. */
val EsLess : (bits(64), bits(64)) -> bool

function EsLess (x, y) = {
    let zeros = ((x | y) & 0x7FFFFFFFFFFFFFFF) == 0x0000000000000000;
    not_bool(EsUnordered(x, y)) & not_bool(zeros) & unsigned(EsKey(x)) < unsigned(EsKey(y))
}

/** Whether doubles are equal (11.9.3): NaN equals nothing, -0 equals +0. */
val EsNumEq : (bits(64), bits(64)) -> bool

function EsNumEq (x, y) = {
    let zeros = ((x | y) & 0x7FFFFFFFFFFFFFFF) == 0x0000000000000000;
    not_bool(EsUnordered(x, y)) & (x == y | zeros)
}

/** The relational operators on number-like values, by kind: 0 `a < b`, 1 `a <= b`, 2 `a > b`, 3 `a >= b`. An undefined comparison (a NaN) is false for each (11.8.1 to 11.8.4). */
val EsRelation : (int, Value, Value) -> bool

function EsRelation (k, a, b) = {
    let x = EsToNumber(a);
    let y = EsToNumber(b);
    let defined = not_bool(EsUnordered(x, y));
    match k {
        0 => EsLess(x, y),
        1 => defined & not_bool(EsLess(y, x)),
        2 => EsLess(y, x),
        _ => defined & not_bool(EsLess(x, y))
    }
}

/** `a == b` (11.9.3) on values EsEqLike holds for: undefined and null equal each other only; a Boolean compares as its number. */
val EsEquals : (Value, Value) -> bool

function EsEquals (a, b) = {
    let an = unsigned(a.tag) <= 1;
    let bn = unsigned(b.tag) <= 1;
    if an | bn then an & bn else EsNumEq(EsToNumber(a), EsToNumber(b))
}

/** `a === b` (11.9.6) on values EsEqLike holds for: int and Number compare as numbers; other tags must match. */
val EsStrictEquals : (Value, Value) -> bool

function EsStrictEquals (a, b) = {
    if EsIsNumeric(a) & EsIsNumeric(b) then EsNumEq(EsToNumber(a), EsToNumber(b))
    else a.tag == b.tag & (unsigned(a.tag) <= 1 | a.payload == b.payload)
}

/** The int result of an int operation done in 64 bits, or the Number `d` when it does not fit, as Ruffle's checked int paths give it. */
val EsIntOrNumber : (bits(64), bits(64)) -> Value

function EsIntOrNumber (wide, d) = if sail_sign_extend(wide[31 .. 0], 64) == wide then EsInt(wide[31 .. 0]) else EsNumber(d)

/** `+`, `-` and `*` of number-like values (11.6.3, 11.5.1), by kind 0, 1, 2: two ints give an int when the result fits, else a Number. */
val EsArith : (int, Value, Value) -> Value

function EsArith (k, a, b) = {
    let x = EsToNumber(a);
    let y = EsToNumber(b);
    let i = sail_sign_extend(a.payload[31 .. 0], 64);
    let j = sail_sign_extend(b.payload[31 .. 0], 64);
    let wide : bits(64) = match k {
        0 => i + j,
        1 => i - j,
        _ => mult_bits(i, j)
    };
    let d : bits(64) = match k {
        0 => F64(Fp_add, x, y),
        1 => F64(Fp_sub, x, y),
        _ => F64(Fp_mul, x, y)
    };
    if EsIsInt(a) & EsIsInt(b) then EsIntOrNumber(wide, d) else EsNumber(d)
}

/** The int operations on ToInt32 of their operands, by kind: 0 add, 1 sub, 2 mul, 3 and, 4 or, 5 xor, 6 `<<`, 7 `>>`; a shift takes its count from the low 5 bits of `y` (11.7). */
val EsIntOp : (int, bits(32), bits(32)) -> bits(32)

function EsIntOp (k, x, y) = match k {
    0 => x + y,
    1 => x - y,
    2 => mult_bits(x, y),
    3 => x & y,
    4 => x | y,
    5 => xor_vec(x, y),
    6 => sail_shiftleft(x, unsigned(y[4 .. 0])),
    _ => sail_arith_shiftright(x, unsigned(y[4 .. 0]))
}

/** `>>>` (11.7.3): ToUint32 of `x` shifted right by the low 5 bits of `y`, a uint. */
val EsUrshift : (bits(32), bits(32)) -> Value

function EsUrshift (x, y) = EsUint(sail_shiftright(x, unsigned(y[4 .. 0])))

/** Unary minus (11.4.7) of a double: a sign flip, so 0 gives -0. */
val EsNeg : bits(64) -> bits(64)

function EsNeg (x) = xor_vec(x, 0x8000000000000000)
