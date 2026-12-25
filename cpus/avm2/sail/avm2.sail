/*!
The AVM2 bytecode of ActionScript 3 (the code of an ABC file's method
bodies): the decode of every instruction. Part of relift, MIT licensed; our
own work, written from the ActionScript Virtual Machine 2 Overview (Adobe,
May 2007, section 4 and appendix "AVM2 instructions") and checked against the
opcode table and reader of Ruffle's `swf` crate 0.5.0 (MIT or Apache-2.0),
which this model must agree with on every instruction of a corpus.

A template's word is the opcode byte. Byte(i) is byte i of the instruction
(byte 0 is the opcode), known at lift time; a byte past the end of the code
reads as zero, and the length the decode reports (Length) tells whether the
instruction fits.

The immediates: a u30 is the ABC variable-length integer (up to five bytes,
seven bits each, least significant first, the high bit of a byte saying
whether another follows; the fifth byte ends it whatever its high bit, and
bits past 32 are lost), an s24 is three bytes little-endian, signed, and a u8
is one byte. lookupswitch has an s24 default, a u30 case count, then count + 1
s24 case offsets; the main template reports where the case table starts
(Cases) and the case template (__Avm2Case, one run per entry, its word the
entry's index) reports each offset.

The decode names each instruction (Name, the name of the AVM2 Overview) and
lists its operands in order (Arg for a u30 or u8 with what it indexes or
counts, Offset for a branch offset in bytes from the end of the instruction,
sign-extended). getlocal_<n> and setlocal_<n> report the local they name as
an operand.

The ECMAScript values and arithmetic are es.sail, which AVM1 will load too;
this file holds what is AVM2's own.
*/

default Order dec

$include <prelude.sail>

$include "es.sail"

/** What a u30 or u8 operand is: a constant-pool index (multiname, string, int, uint, double, namespace), a method, class or exception index, a dispatch id, an argument or element count, a local register, a slot index, a scope depth, a source line, the debug op's fields, or the literal of pushbyte or pushshort. */
enum ArgKind = {Arg_multiname, Arg_string, Arg_int, Arg_uint, Arg_double, Arg_namespace, Arg_method, Arg_class, Arg_exception, Arg_disp, Arg_count, Arg_local, Arg_slot, Arg_scope, Arg_line, Arg_flag, Arg_register, Arg_extra, Arg_byte, Arg_short}

/** Byte `i` of the instruction; zero past the end of the code. */
val Byte : int -> bits(8)

/** The instruction's name, as the AVM2 Overview spells it. */
val Name : string -> unit

/** An operand: its kind and value. */
val Arg : (ArgKind, bits(32)) -> unit

/** A branch offset in bytes from the end of the instruction. */
val Offset : bits(32) -> unit

/** The instruction's length in bytes. */
val Length : int -> unit

/** A lookupswitch: its case count (the table has one more entry) and the position of its case table in the instruction. */
val Cases : (bits(32), int) -> unit

/** In a lookupswitch case: the position of the case table in the instruction. */
val CaseBase : unit -> int

/** The u30 at byte `p` of the instruction: its value and its length in bytes. */
val U30 : int -> (bits(32), int)

function U30 (p) = {
    let b0 = Byte(p);
    let b1 = Byte(p + 1);
    let b2 = Byte(p + 2);
    let b3 = Byte(p + 3);
    let b4 = Byte(p + 4);
    let c1 : bits(1) = b0[7 .. 7];
    let c2 : bits(1) = and_vec(c1, b1[7 .. 7]);
    let c3 : bits(1) = and_vec(c2, b2[7 .. 7]);
    let c4 : bits(1) = and_vec(c3, b3[7 .. 7]);
    let v0 : bits(32) = sail_zero_extend(b0[6 .. 0], 32);
    let v1 : bits(32) = and_vec(sail_shiftleft(sail_zero_extend(b1[6 .. 0], 32), 7), sail_sign_extend(c1, 32));
    let v2 : bits(32) = and_vec(sail_shiftleft(sail_zero_extend(b2[6 .. 0], 32), 14), sail_sign_extend(c2, 32));
    let v3 : bits(32) = and_vec(sail_shiftleft(sail_zero_extend(b3[6 .. 0], 32), 21), sail_sign_extend(c3, 32));
    let v4 : bits(32) = and_vec(sail_shiftleft(sail_zero_extend(b4[6 .. 0], 32), 28), sail_sign_extend(c4, 32));
    let v : bits(32) = or_vec(or_vec(or_vec(v0, v1), or_vec(v2, v3)), v4);
    (v, 1 + unsigned(c1) + unsigned(c2) + unsigned(c3) + unsigned(c4))
}

/** The s24 at byte `p` of the instruction, sign-extended. */
val S24 : int -> bits(32)

function S24 (p) = sail_sign_extend(Byte(p + 2) @ Byte(p + 1) @ Byte(p), 32)

/** An instruction without operands. */
val decode_none : string -> unit

function decode_none (name) = {
    Name(name);
    Length(1)
}

/** One u30 operand of kind `k`. */
val decode_u30 : (string, ArgKind) -> unit

function decode_u30 (name, k) = {
    Name(name);
    let (x, n) = U30(1);
    Arg(k, x);
    Length(1 + n)
}

/** Two u30 operands of kinds `k1` and `k2`. */
val decode_u30_u30 : (string, ArgKind, ArgKind) -> unit

function decode_u30_u30 (name, k1, k2) = {
    Name(name);
    let (x, n) = U30(1);
    Arg(k1, x);
    let (y, m) = U30(1 + n);
    Arg(k2, y);
    Length(1 + n + m)
}

/** One u8 operand of kind `k`. */
val decode_u8 : (string, ArgKind) -> unit

function decode_u8 (name, k) = {
    Name(name);
    Arg(k, sail_zero_extend(Byte(1), 32));
    Length(2)
}

/** A branch: one s24 offset. */
val decode_s24 : string -> unit

function decode_s24 (name) = {
    Name(name);
    Offset(S24(1));
    Length(4)
}

/** pushshort: a u30 whose low 16 bits are the value, sign-extended. */
val decode_short : string -> unit

function decode_short (name) = {
    Name(name);
    let (x, n) = U30(1);
    Arg(Arg_short, sail_sign_extend(x[15 .. 0], 32));
    Length(1 + n)
}

/** getlocal_<n> and setlocal_<n>: the local `r`, named by the opcode. */
val decode_local : (string, bits(8)) -> unit

function decode_local (name, r) = {
    Name(name);
    Arg(Arg_local, sail_zero_extend(r, 32));
    Length(1)
}

/** debug: a u8 debug type, a u30 string index (the register's name), a u8 register and a u30 extra. */
val decode_debug : unit -> unit

function decode_debug () = {
    Name("debug");
    Arg(Arg_flag, sail_zero_extend(Byte(1), 32));
    let (s, n) = U30(2);
    Arg(Arg_string, s);
    Arg(Arg_register, sail_zero_extend(Byte(2 + n), 32));
    let (e, m) = U30(3 + n);
    Arg(Arg_extra, e);
    Length(3 + n + m)
}

/** lookupswitch: the s24 default, the u30 case count, then count + 1 s24 offsets. */
val decode_lookupswitch : unit -> unit

function decode_lookupswitch () = {
    Name("lookupswitch");
    Offset(S24(1));
    let (c, n) = U30(4);
    Arg(Arg_count, c);
    Cases(c, 4 + n);
    Length(4 + n + 3 * (unsigned(c) + 1))
}

/** The first free slot of the register window before the instruction: num_locals plus the operand-stack height the verifier fixed there; known at lift time. */
val SP : unit -> int

/** The tag of slot `n` of the register window. */
val SlotTag : int -> bits(8)

/** The payload of slot `n`. */
val SlotPayload : int -> bits(64)

/** Writes the tag of slot `n`. */
val SlotSetTag : (int, bits(8)) -> unit

/** Writes the payload of slot `n`. */
val SlotSetPayload : (int, bits(64)) -> unit

/** Entry `i` of the module's int constant pool (index 0 gives 0); known at lift time. */
val PoolInt : bits(32) -> bits(32)

/** Entry `i` of the uint constant pool. */
val PoolUint : bits(32) -> bits(32)

/** Entry `i` of the double constant pool, its bits (index 0 gives NaN). */
val PoolDouble : bits(32) -> bits(64)

/** A branch to the byte offset `off` from the start of the instruction. */
val BranchTo : bits(32) -> unit

/** The method returns the value in slot 0. */
val Return : unit -> unit

/** The instruction always raises: control goes to the exception dispatch of its offset. */
val Raise : unit -> unit

/** The slot of local scope 0: num_locals plus max_stack; known at lift time. Local scope depth `s` is slot ScopeBase() + s. */
val ScopeBase : unit -> int

/** The local scope-stack height the verifier fixed before the instruction; known at lift time. */
val ScopeDepth : unit -> int

/** How many operand-stack entries multiname `i` of the constant pool takes at run time: 0, 1 (the namespace of an RTQName or the name of a MultinameL) or 2 (both, an RTQNameL); known at lift time. */
val NameParts : bits(32) -> int

/** The length in bytes of the current domain memory. */
val DomainLength : unit -> bits(32)

/** The `n`-bit little-endian load at byte `addr` of the domain memory. */
val DomainLoad : forall 'n. (bits(32), int('n)) -> bits('n)

/** The little-endian store of `v` at byte `addr` of the domain memory. */
val DomainStore : forall 'n. (bits(32), bits('n)) -> unit

/** The instruction's semantics are not in the model: the lifter refuses it. Every opcode has semantics now; a model change that leaves one without is counted as decode-only. */
val NotYet : unit -> unit

/**
The slow paths: an operation whose operands are not of the tags the model
computes on (or a domain-memory access out of bounds) runs in the runtime,
Ruffle's own implementation of that opcode on the frame's slots, which may
call AS3 code (ToPrimitive, valueOf, toString) or throw. The arguments are the
slots of the operands, from deepest to top (a local's slot for inclocal and
declocal; the destination slot and the string index for pushstring); the
result goes to the deepest operand's slot; a branch's primitive says by its
status whether the branch is taken (a lookupswitch's, which case). The fast
path leaves through a guard to the instruction's slow block, which calls the
primitive: it completes the instruction or raises (cpus/avm2/README.md, the
primitive ABI).
*/
val rl_avm2_pushstring : (int, int) -> unit

val rl_avm2_inclocal : int -> unit

val rl_avm2_declocal : int -> unit

val rl_avm2_inclocal_i : int -> unit

val rl_avm2_declocal_i : int -> unit

val rl_avm2_add : (int, int) -> unit

val rl_avm2_subtract : (int, int) -> unit

val rl_avm2_multiply : (int, int) -> unit

val rl_avm2_divide : (int, int) -> unit

val rl_avm2_modulo : (int, int) -> unit

val rl_avm2_add_i : (int, int) -> unit

val rl_avm2_subtract_i : (int, int) -> unit

val rl_avm2_multiply_i : (int, int) -> unit

val rl_avm2_bitand : (int, int) -> unit

val rl_avm2_bitor : (int, int) -> unit

val rl_avm2_bitxor : (int, int) -> unit

val rl_avm2_lshift : (int, int) -> unit

val rl_avm2_rshift : (int, int) -> unit

val rl_avm2_urshift : (int, int) -> unit

val rl_avm2_negate : int -> unit

val rl_avm2_increment : int -> unit

val rl_avm2_decrement : int -> unit

val rl_avm2_negate_i : int -> unit

val rl_avm2_increment_i : int -> unit

val rl_avm2_decrement_i : int -> unit

val rl_avm2_bitnot : int -> unit

val rl_avm2_convert_i : int -> unit

val rl_avm2_coerce_i : int -> unit

val rl_avm2_convert_u : int -> unit

val rl_avm2_coerce_u : int -> unit

val rl_avm2_convert_d : int -> unit

val rl_avm2_coerce_d : int -> unit

val rl_avm2_sxi1 : int -> unit

val rl_avm2_sxi8 : int -> unit

val rl_avm2_sxi16 : int -> unit

val rl_avm2_convert_b : int -> unit

val rl_avm2_coerce_b : int -> unit

val rl_avm2_not : int -> unit

val rl_avm2_equals : (int, int) -> unit

val rl_avm2_strictequals : (int, int) -> unit

val rl_avm2_lessthan : (int, int) -> unit

val rl_avm2_lessequals : (int, int) -> unit

val rl_avm2_greaterthan : (int, int) -> unit

val rl_avm2_greaterequals : (int, int) -> unit

val rl_avm2_iflt : (int, int) -> unit

val rl_avm2_ifle : (int, int) -> unit

val rl_avm2_ifgt : (int, int) -> unit

val rl_avm2_ifge : (int, int) -> unit

val rl_avm2_ifnlt : (int, int) -> unit

val rl_avm2_ifnle : (int, int) -> unit

val rl_avm2_ifngt : (int, int) -> unit

val rl_avm2_ifnge : (int, int) -> unit

val rl_avm2_ifeq : (int, int) -> unit

val rl_avm2_ifne : (int, int) -> unit

val rl_avm2_ifstricteq : (int, int) -> unit

val rl_avm2_ifstrictne : (int, int) -> unit

val rl_avm2_iftrue : int -> unit

val rl_avm2_iffalse : int -> unit

val rl_avm2_lookupswitch : int -> unit

val rl_avm2_li8 : int -> unit

val rl_avm2_li16 : int -> unit

val rl_avm2_li32 : int -> unit

val rl_avm2_lf32 : int -> unit

val rl_avm2_lf64 : int -> unit

val rl_avm2_si8 : (int, int) -> unit

val rl_avm2_si16 : (int, int) -> unit

val rl_avm2_si32 : (int, int) -> unit

val rl_avm2_sf32 : (int, int) -> unit

val rl_avm2_sf64 : (int, int) -> unit

/** Slot `n` of the register window: local `i` is slot `i`, stack depth `d` is slot num_locals + d. */
val Slot : int -> Value

function Slot (n) = struct { tag = SlotTag(n), payload = SlotPayload(n) }

val SlotSet : (int, Value) -> unit

function SlotSet (n, v) = {
    SlotSetTag(n, v.tag);
    SlotSetPayload(n, v.payload)
}

/** The slot of the operand `k` entries below the top of the stack before the instruction (0 the top). */
val Top : int -> int

function Top (k) = SP() - 1 - k

/** Pushes `v`. */
val Push : Value -> unit

function Push (v) = SlotSet(SP(), v)

/** The target of a branch: its s24 offset counts from the end of the four-byte instruction. */
val BranchTarget : unit -> bits(32)

function BranchTarget () = S24(1) + 0x00000004

val execute_push : Value -> unit

function execute_push (v) = Push(v)

/** pushshort: the low 16 bits of its u30, sign-extended. */
val execute_pushshort : unit -> unit

function execute_pushshort () = {
    let (x, _) = U30(1);
    Push(EsInt(sail_sign_extend(x[15 .. 0], 32)))
}

/** pushint, pushuint, pushdouble (`k` 0, 1, 2): a constant-pool entry. */
val execute_pushpool : int -> unit

function execute_pushpool (k) = {
    let (x, _) = U30(1);
    match k {
        0 => Push(EsInt(PoolInt(x))),
        1 => Push(EsUint(PoolUint(x))),
        _ => Push(EsNumber(PoolDouble(x)))
    }
}

/** pushstring: the string object is the runtime's. */
val execute_pushstring : unit -> unit

function execute_pushstring () = {
    let (x, _) = U30(1);
    rl_avm2_pushstring(SP(), unsigned(x))
}

val execute_dup : unit -> unit

function execute_dup () = Push(Slot(Top(0)))

val execute_swap : unit -> unit

function execute_swap () = {
    let a = Slot(Top(1));
    let b = Slot(Top(0));
    SlotSet(Top(1), b);
    SlotSet(Top(0), a)
}

/** The local a getlocal, setlocal, kill, inclocal or declocal names in its u30. */
val LocalArg : unit -> int

function LocalArg () = {
    let (x, _) = U30(1);
    unsigned(x)
}

val execute_getlocal : int -> unit

function execute_getlocal (r) = Push(Slot(r))

val execute_setlocal : int -> unit

function execute_setlocal (r) = SlotSet(r, Slot(Top(0)))

val execute_kill : int -> unit

function execute_kill (r) = SlotSet(r, EsUndefined())

/** inclocal, declocal, inclocal_i, declocal_i (`k` 0 to 3): local `r` plus or minus one, as a Number (Ruffle does not promote it) or as an int. */
val execute_inclocal : (int, int) -> unit

function execute_inclocal (k, r) = {
    let v = Slot(r);
    if not_bool(EsNumberLike(v)) then match k {
        0 => rl_avm2_inclocal(r),
        1 => rl_avm2_declocal(r),
        2 => rl_avm2_inclocal_i(r),
        _ => rl_avm2_declocal_i(r)
    } else ();
    match k {
        0 => SlotSet(r, EsNumber(F64(Fp_add, EsToNumber(v), 0x3FF0000000000000))),
        1 => SlotSet(r, EsNumber(F64(Fp_sub, EsToNumber(v), 0x3FF0000000000000))),
        2 => SlotSet(r, EsInt(EsToInt32(v) + 0x00000001)),
        _ => SlotSet(r, EsInt(EsToInt32(v) - 0x00000001))
    }
}

/** add, subtract, multiply, divide, modulo (`k` 0 to 4) of the two top values. */
val execute_arith : int -> unit

function execute_arith (k) = {
    let a = Slot(Top(1));
    let b = Slot(Top(0));
    if not_bool(EsNumberLike(a) & EsNumberLike(b)) then match k {
        0 => rl_avm2_add(Top(1), Top(0)),
        1 => rl_avm2_subtract(Top(1), Top(0)),
        2 => rl_avm2_multiply(Top(1), Top(0)),
        3 => rl_avm2_divide(Top(1), Top(0)),
        _ => rl_avm2_modulo(Top(1), Top(0))
    } else ();
    let x = EsToNumber(a);
    let y = EsToNumber(b);
    match k {
        3 => SlotSet(Top(1), EsPromote(F64(Fp_div, x, y))),
        4 => SlotSet(Top(1), EsNumber(rl_es_fmod(x, y))),
        _ => SlotSet(Top(1), EsArith(k, a, b))
    }
}

/** add_i, subtract_i, multiply_i, bitand, bitor, bitxor, lshift, rshift (`k` 0 to 7, as EsIntOp) of the two top values, and urshift (`k` 8). */
val execute_intop : int -> unit

function execute_intop (k) = {
    let a = Slot(Top(1));
    let b = Slot(Top(0));
    if not_bool(EsNumberLike(a) & EsNumberLike(b)) then match k {
        0 => rl_avm2_add_i(Top(1), Top(0)),
        1 => rl_avm2_subtract_i(Top(1), Top(0)),
        2 => rl_avm2_multiply_i(Top(1), Top(0)),
        3 => rl_avm2_bitand(Top(1), Top(0)),
        4 => rl_avm2_bitor(Top(1), Top(0)),
        5 => rl_avm2_bitxor(Top(1), Top(0)),
        6 => rl_avm2_lshift(Top(1), Top(0)),
        7 => rl_avm2_rshift(Top(1), Top(0)),
        _ => rl_avm2_urshift(Top(1), Top(0))
    } else ();
    if k == 8 then SlotSet(Top(1), EsUrshift(EsToUint32(a), EsToUint32(b)))
    else SlotSet(Top(1), EsInt(EsIntOp(k, EsToInt32(a), EsToInt32(b))))
}

/** The one-operand numeric instructions on the top value, by `k`: 0 negate, 1 increment, 2 decrement, 3 negate_i, 4 increment_i, 5 decrement_i, 6 bitnot, 7 convert_i, 8 coerce_i, 9 convert_u, 10 coerce_u, 11 convert_d, 12 coerce_d, 13 sxi1, 14 sxi8, 15 sxi16. */
val execute_unary : int -> unit

function execute_unary (k) = {
    let a = Slot(Top(0));
    if not_bool(EsNumberLike(a)) then match k {
        0 => rl_avm2_negate(Top(0)),
        1 => rl_avm2_increment(Top(0)),
        2 => rl_avm2_decrement(Top(0)),
        3 => rl_avm2_negate_i(Top(0)),
        4 => rl_avm2_increment_i(Top(0)),
        5 => rl_avm2_decrement_i(Top(0)),
        6 => rl_avm2_bitnot(Top(0)),
        7 => rl_avm2_convert_i(Top(0)),
        8 => rl_avm2_coerce_i(Top(0)),
        9 => rl_avm2_convert_u(Top(0)),
        10 => rl_avm2_coerce_u(Top(0)),
        11 => rl_avm2_convert_d(Top(0)),
        12 => rl_avm2_coerce_d(Top(0)),
        13 => rl_avm2_sxi1(Top(0)),
        14 => rl_avm2_sxi8(Top(0)),
        _ => rl_avm2_sxi16(Top(0))
    } else ();
    let x = EsToNumber(a);
    let i = EsToInt32(a);
    let r : Value = match k {
        0 => EsNumber(EsNeg(x)),
        1 => EsPromote(F64(Fp_add, x, 0x3FF0000000000000)),
        2 => EsPromote(F64(Fp_sub, x, 0x3FF0000000000000)),
        3 => EsInt(0x00000000 - i),
        4 => EsInt(i + 0x00000001),
        5 => EsInt(i - 0x00000001),
        6 => EsInt(not_vec(i)),
        7 => EsInt(i),
        8 => EsInt(i),
        9 => EsUint(i),
        10 => EsUint(i),
        11 => EsNumber(x),
        12 => EsNumber(x),
        13 => EsInt(sail_sign_extend(i[0 .. 0], 32)),
        14 => EsInt(sail_sign_extend(i[7 .. 0], 32)),
        _ => EsInt(sail_sign_extend(i[15 .. 0], 32))
    };
    SlotSet(Top(0), r)
}

/** convert_b, coerce_b, not (`k` 0, 1, 2): ToBoolean of the top value, negated for not. */
val execute_boolean : int -> unit

function execute_boolean (k) = {
    let a = Slot(Top(0));
    if not_bool(EsBoolLike(a)) then match k {
        0 => rl_avm2_convert_b(Top(0)),
        1 => rl_avm2_coerce_b(Top(0)),
        _ => rl_avm2_not(Top(0))
    } else ();
    let b = EsToBoolean(a);
    SlotSet(Top(0), EsBool(if k == 2 then not_bool(b) else b))
}

/** The comparison `k` of the two top values: 0 `<`, 1 `<=`, 2 `>`, 3 `>=` (EsRelation), 4 `==`, 5 `===`. */
val Compare : (int, Value, Value) -> bool

function Compare (k, a, b) = match k {
    4 => EsEquals(a, b),
    5 => EsStrictEquals(a, b),
    _ => EsRelation(k, a, b)
}

/** Whether comparison `k` of `a` and `b` needs no runtime. */
val CompareLike : (int, Value, Value) -> bool

function CompareLike (k, a, b) = if k >= 4 then EsEqLike(a) & EsEqLike(b) else EsNumberLike(a) & EsNumberLike(b)

/** lessthan, lessequals, greaterthan, greaterequals, equals, strictequals (`k` as Compare). */
val execute_compare : int -> unit

function execute_compare (k) = {
    let a = Slot(Top(1));
    let b = Slot(Top(0));
    if not_bool(CompareLike(k, a, b)) then match k {
        0 => rl_avm2_lessthan(Top(1), Top(0)),
        1 => rl_avm2_lessequals(Top(1), Top(0)),
        2 => rl_avm2_greaterthan(Top(1), Top(0)),
        3 => rl_avm2_greaterequals(Top(1), Top(0)),
        4 => rl_avm2_equals(Top(1), Top(0)),
        _ => rl_avm2_strictequals(Top(1), Top(0))
    } else ();
    SlotSet(Top(1), EsBool(Compare(k, a, b)))
}

val execute_jump : unit -> unit

function execute_jump () = BranchTo(BranchTarget())

/** The two-operand branches: comparison `k` (as Compare) of the two top values, taken when it holds, or when it does not for `neg` (ifnlt, ifnle, ifngt, ifnge, ifne, ifstrictne): so ifnlt is taken on a NaN and iflt is not. */
val execute_if : (int, bool) -> unit

function execute_if (k, neg) = {
    let a = Slot(Top(1));
    let b = Slot(Top(0));
    let j = if neg then k + 6 else k;
    if not_bool(CompareLike(k, a, b)) then match j {
        0 => rl_avm2_iflt(Top(1), Top(0)),
        1 => rl_avm2_ifle(Top(1), Top(0)),
        2 => rl_avm2_ifgt(Top(1), Top(0)),
        3 => rl_avm2_ifge(Top(1), Top(0)),
        4 => rl_avm2_ifeq(Top(1), Top(0)),
        5 => rl_avm2_ifstricteq(Top(1), Top(0)),
        6 => rl_avm2_ifnlt(Top(1), Top(0)),
        7 => rl_avm2_ifnle(Top(1), Top(0)),
        8 => rl_avm2_ifngt(Top(1), Top(0)),
        9 => rl_avm2_ifnge(Top(1), Top(0)),
        10 => rl_avm2_ifne(Top(1), Top(0)),
        _ => rl_avm2_ifstrictne(Top(1), Top(0))
    } else ();
    let c = Compare(k, a, b);
    if (if neg then not_bool(c) else c) then BranchTo(BranchTarget()) else ()
}

/** iftrue and iffalse (`want` true and false): ToBoolean of the top value. */
val execute_iftrue : bool -> unit

function execute_iftrue (want) = {
    let a = Slot(Top(0));
    if not_bool(EsBoolLike(a)) then {
        if want then rl_avm2_iftrue(Top(0)) else rl_avm2_iffalse(Top(0))
    } else ();
    if EsToBoolean(a) == want then BranchTo(BranchTarget()) else ()
}

/** The index a lookupswitch tests: ToInt32 of the top value. */
val SwitchIndex : unit -> bits(32)

function SwitchIndex () = EsToInt32(Slot(Top(0)))

/** lookupswitch: the default when the index is not one of 0 to count (its offsets count from the start of the instruction); the case templates take the others. */
val execute_lookupswitch : unit -> unit

function execute_lookupswitch () = {
    let a = Slot(Top(0));
    if not_bool(EsNumberLike(a)) then rl_avm2_lookupswitch(Top(0)) else ();
    let (c, _) = U30(4);
    if unsigned(SwitchIndex()) > unsigned(c) then BranchTo(S24(1)) else ()
}

/** Entry `i` of a lookupswitch's case table: taken when the index is `i`. */
val execute_case : bits(32) -> unit

function execute_case (i) = if SwitchIndex() == i then BranchTo(S24(CaseBase() + 3 * unsigned(i))) else ()

/** returnvoid and returnvalue (`value` false and true): the result goes to slot 0. */
val execute_return : bool -> unit

function execute_return (value) = {
    if value then SlotSet(0, Slot(Top(0))) else SlotSet(0, EsUndefined());
    Return()
}

/** Whether an access of `n` bytes at `addr` leaves the domain memory; a negative address is one past 2^31, out of bounds as in Ruffle. */
val OutOfDomain : (bits(32), bits(64)) -> bool

function OutOfDomain (addr, n) = unsigned(sail_zero_extend(addr, 64) + n) > unsigned(sail_zero_extend(DomainLength(), 64))

/** li8, li16, li32, lf32, lf64 (`k` 0 to 4) of `n` bytes at the address on top; an address of another tag or out of bounds takes the slow path, whose primitive throws RangeError 1506 for the latter. */
val execute_load : (int, bits(64)) -> unit

function execute_load (k, n) = {
    let a = Slot(Top(0));
    let addr = EsToInt32(a);
    if not_bool(EsNumberLike(a)) | OutOfDomain(addr, n) then match k {
        0 => rl_avm2_li8(Top(0)),
        1 => rl_avm2_li16(Top(0)),
        2 => rl_avm2_li32(Top(0)),
        3 => rl_avm2_lf32(Top(0)),
        _ => rl_avm2_lf64(Top(0))
    } else ();
    let r : Value = match k {
        0 => EsInt(sail_zero_extend(DomainLoad(addr, 8), 32)),
        1 => EsInt(sail_zero_extend(DomainLoad(addr, 16), 32)),
        2 => EsInt(DomainLoad(addr, 32)),
        3 => EsNumber(FConvert(Conv_float, DomainLoad(addr, 32), 64)),
        _ => EsNumber(DomainLoad(addr, 64))
    };
    SlotSet(Top(0), r)
}

/** si8, si16, si32, sf32, sf64 (`k` 0 to 4): the value below the top, `n` bytes at the address on top; slow paths as execute_load. */
val execute_store : (int, bits(64)) -> unit

function execute_store (k, n) = {
    let v = Slot(Top(1));
    let a = Slot(Top(0));
    let addr = EsToInt32(a);
    if not_bool(EsNumberLike(v) & EsNumberLike(a)) | OutOfDomain(addr, n) then match k {
        0 => rl_avm2_si8(Top(1), Top(0)),
        1 => rl_avm2_si16(Top(1), Top(0)),
        2 => rl_avm2_si32(Top(1), Top(0)),
        3 => rl_avm2_sf32(Top(1), Top(0)),
        _ => rl_avm2_sf64(Top(1), Top(0))
    } else ();
    let i = EsToInt32(v);
    match k {
        0 => DomainStore(addr, i[7 .. 0]),
        1 => DomainStore(addr, i[15 .. 0]),
        2 => DomainStore(addr, i),
        3 => DomainStore(addr, FConvert(Conv_float, EsToNumber(v), 32)),
        _ => DomainStore(addr, EsToNumber(v))
    }
}

/**
The object model: every instruction that reads or changes objects, names,
classes, scopes or types calls one runtime primitive, `rl_avm2_<op>`,
Ruffle's implementation of that opcode on the frame's slots. The arguments
are lift-time numbers: the slot the result goes to (first, when the
instruction pushes one), the slots of its operands, and the constant-pool,
method, class, exception, slot or register indexes it names. A runtime
multiname's parts (the namespace of an RTQName, the name of a MultinameL,
both for an RTQNameL, namespace first) sit on the stack above the object:
the primitive gets their first slot and their count (NameParts). Operations
that search or capture the scope chain get the slot of local scope 0 and the
local scope height. Every primitive can raise: it returns a status, and when
it is not zero the lifted code goes to the exception dispatch of the
instruction (README: the primitive ABI).
*/
val rl_avm2_getproperty : (int, int, int, int, int) -> unit

val rl_avm2_getsuper : (int, int, int, int, int) -> unit

val rl_avm2_deleteproperty : (int, int, int, int, int) -> unit

val rl_avm2_getdescendants : (int, int, int, int, int) -> unit

val rl_avm2_setproperty : (int, int, int, int, int) -> unit

val rl_avm2_initproperty : (int, int, int, int, int) -> unit

val rl_avm2_setsuper : (int, int, int, int, int) -> unit

val rl_avm2_callproperty : (int, int, int, int, int, int, int) -> unit

val rl_avm2_callproplex : (int, int, int, int, int, int, int) -> unit

val rl_avm2_callsuper : (int, int, int, int, int, int, int) -> unit

val rl_avm2_constructprop : (int, int, int, int, int, int, int) -> unit

val rl_avm2_callpropvoid : (int, int, int, int, int, int) -> unit

val rl_avm2_callsupervoid : (int, int, int, int, int, int) -> unit

val rl_avm2_findpropstrict : (int, int, int, int, int, int) -> unit

val rl_avm2_findproperty : (int, int, int, int, int, int) -> unit

val rl_avm2_finddef : (int, int) -> unit

val rl_avm2_getlex : (int, int, int, int) -> unit

val rl_avm2_call : (int, int, int, int, int) -> unit

val rl_avm2_construct : (int, int, int, int) -> unit

val rl_avm2_constructsuper : (int, int, int) -> unit

val rl_avm2_applytype : (int, int, int, int) -> unit

val rl_avm2_newobject : (int, int, int) -> unit

val rl_avm2_newarray : (int, int, int) -> unit

val rl_avm2_callmethod : (int, int, int, int, int) -> unit

val rl_avm2_callstatic : (int, int, int, int, int, int, int) -> unit

val rl_avm2_newfunction : (int, int, int, int) -> unit

val rl_avm2_newclass : (int, int, int, int, int) -> unit

val rl_avm2_newcatch : (int, int) -> unit

val rl_avm2_newactivation : int -> unit

val rl_avm2_pushnamespace : (int, int) -> unit

val rl_avm2_getouterscope : (int, int) -> unit

val rl_avm2_getglobalscope : (int, int, int) -> unit

val rl_avm2_dxns : int -> unit

val rl_avm2_dxnslate : int -> unit

val rl_avm2_getslot : (int, int, int) -> unit

val rl_avm2_setslot : (int, int, int) -> unit

val rl_avm2_getglobalslot : (int, int, int, int) -> unit

val rl_avm2_setglobalslot : (int, int, int, int) -> unit

val rl_avm2_hasnext2 : (int, int, int) -> unit

val rl_avm2_hasnext : (int, int, int) -> unit

val rl_avm2_nextname : (int, int, int) -> unit

val rl_avm2_nextvalue : (int, int, int) -> unit

val rl_avm2_in : (int, int, int) -> unit

val rl_avm2_instanceof : (int, int, int) -> unit

val rl_avm2_istypelate : (int, int, int) -> unit

val rl_avm2_astypelate : (int, int, int) -> unit

val rl_avm2_coerce : (int, int, int) -> unit

val rl_avm2_astype : (int, int, int) -> unit

val rl_avm2_istype : (int, int, int) -> unit

val rl_avm2_typeof : (int, int) -> unit

val rl_avm2_esc_xelem : (int, int) -> unit

val rl_avm2_esc_xattr : (int, int) -> unit

val rl_avm2_checkfilter : (int, int) -> unit

val rl_avm2_convert_s : (int, int) -> unit

val rl_avm2_coerce_s : (int, int) -> unit

val rl_avm2_convert_o : (int, int) -> unit

val rl_avm2_pushscope : (int, int) -> unit

val rl_avm2_pushwith : (int, int) -> unit

val rl_avm2_throw : int -> unit

/** The u30 operand at byte 1, as a number. */
val U30Arg : unit -> int

function U30Arg () = {
    let (x, _) = U30(1);
    unsigned(x)
}

/** undefined or null. */
val Nullish : Value -> bool

function Nullish (v) = v.tag == 0x00 | v.tag == 0x01

/** The slot of local scope depth `s`. */
val ScopeSlot : int -> int

function ScopeSlot (s) = ScopeBase() + s

/** getproperty, getsuper, deleteproperty, getdescendants (`k` 0 to 3): the object below the multiname's runtime parts; the result replaces the object. */
val execute_getprop : int -> unit

function execute_getprop (k) = {
    let (x, _) = U30(1);
    let rt = NameParts(x);
    let obj = SP() - 1 - rt;
    let mn = unsigned(x);
    match k {
        0 => rl_avm2_getproperty(obj, obj, mn, obj + 1, rt),
        1 => rl_avm2_getsuper(obj, obj, mn, obj + 1, rt),
        2 => rl_avm2_deleteproperty(obj, obj, mn, obj + 1, rt),
        _ => rl_avm2_getdescendants(obj, obj, mn, obj + 1, rt)
    }
}

/** setproperty, initproperty, setsuper (`k` 0 to 2): the object, the multiname's runtime parts, the value on top. */
val execute_setprop : int -> unit

function execute_setprop (k) = {
    let (x, _) = U30(1);
    let rt = NameParts(x);
    let obj = SP() - 2 - rt;
    let mn = unsigned(x);
    match k {
        0 => rl_avm2_setproperty(obj, mn, obj + 1, rt, Top(0)),
        1 => rl_avm2_initproperty(obj, mn, obj + 1, rt, Top(0)),
        _ => rl_avm2_setsuper(obj, mn, obj + 1, rt, Top(0))
    }
}

/** callproperty, callproplex, callsuper, constructprop, callpropvoid, callsupervoid (`k` 0 to 5): the receiver, the multiname's runtime parts, then the arguments; the result (not for the void ones) replaces the receiver. */
val execute_callprop : int -> unit

function execute_callprop (k) = {
    let (x, n) = U30(1);
    let (c, _) = U30(1 + n);
    let rt = NameParts(x);
    let argc = unsigned(c);
    let obj = SP() - 1 - rt - argc;
    let mn = unsigned(x);
    let args = obj + 1 + rt;
    match k {
        0 => rl_avm2_callproperty(obj, obj, mn, obj + 1, rt, args, argc),
        1 => rl_avm2_callproplex(obj, obj, mn, obj + 1, rt, args, argc),
        2 => rl_avm2_callsuper(obj, obj, mn, obj + 1, rt, args, argc),
        3 => rl_avm2_constructprop(obj, obj, mn, obj + 1, rt, args, argc),
        4 => rl_avm2_callpropvoid(obj, mn, obj + 1, rt, args, argc),
        _ => rl_avm2_callsupervoid(obj, mn, obj + 1, rt, args, argc)
    }
}

/** findpropstrict, findproperty (`k` 0, 1; they pop the multiname's runtime parts and push the object found on the scope chain), finddef, getlex (`k` 2, 3; static names only). */
val execute_find : int -> unit

function execute_find (k) = {
    let (x, _) = U30(1);
    let mn = unsigned(x);
    let rt = NameParts(x);
    let dst = SP() - rt;
    match k {
        0 => rl_avm2_findpropstrict(dst, mn, dst, rt, ScopeBase(), ScopeDepth()),
        1 => rl_avm2_findproperty(dst, mn, dst, rt, ScopeBase(), ScopeDepth()),
        2 => rl_avm2_finddef(SP(), mn),
        _ => rl_avm2_getlex(SP(), mn, ScopeBase(), ScopeDepth())
    }
}

/** The instructions with an argument or element count `c` (their u30): call (function, receiver, `c` arguments), construct (constructor, arguments), constructsuper (receiver, arguments; no result), applytype (base type, `c` type arguments), newobject (`c` name and value pairs), newarray (`c` elements), `k` 0 to 5. The result replaces the deepest operand. */
val execute_count : int -> unit

function execute_count (k) = {
    let c = U30Arg();
    match k {
        0 => {
            let b = SP() - 2 - c;
            rl_avm2_call(b, b, b + 1, b + 2, c)
        },
        1 => {
            let b = SP() - 1 - c;
            rl_avm2_construct(b, b, b + 1, c)
        },
        2 => {
            let b = SP() - 1 - c;
            rl_avm2_constructsuper(b, b + 1, c)
        },
        3 => {
            let b = SP() - 1 - c;
            rl_avm2_applytype(b, b, b + 1, c)
        },
        4 => {
            let b = SP() - 2 * c;
            rl_avm2_newobject(b, b, c)
        },
        _ => {
            let b = SP() - c;
            rl_avm2_newarray(b, b, c)
        }
    }
}

/** callmethod (a dispatch id) and callstatic (`isstatic`, a method index, which captures the scope chain): the receiver, then the arguments. */
val execute_callmethod : bool -> unit

function execute_callmethod (isstatic) = {
    let (x, n) = U30(1);
    let (y, _) = U30(1 + n);
    let c = unsigned(y);
    let b = SP() - 1 - c;
    if isstatic then rl_avm2_callstatic(b, b, unsigned(x), b + 1, c, ScopeBase(), ScopeDepth())
    else rl_avm2_callmethod(b, b, unsigned(x), b + 1, c)
}

/** The instructions with one index operand `i`: newfunction (a method, capturing the scope chain), newclass (a class, its base class on top replaced by the class object), newcatch (an exception-table entry), pushnamespace (a namespace), getouterscope (an outer scope), dxns (a string; no result), `k` 0 to 5. */
val execute_index : int -> unit

function execute_index (k) = {
    let i = U30Arg();
    match k {
        0 => rl_avm2_newfunction(SP(), i, ScopeBase(), ScopeDepth()),
        1 => rl_avm2_newclass(Top(0), Top(0), i, ScopeBase(), ScopeDepth()),
        2 => rl_avm2_newcatch(SP(), i),
        3 => rl_avm2_pushnamespace(SP(), i),
        4 => rl_avm2_getouterscope(SP(), i),
        _ => rl_avm2_dxns(i)
    }
}

val execute_newactivation : unit -> unit

function execute_newactivation () = rl_avm2_newactivation(SP())

/** getslot, setslot, getglobalslot, setglobalslot (`k` 0 to 3) of slot `i` (1-based, as encoded): of the object below the top (setslot, the value on top) or of the global object (which the runtime finds from the scope chain). */
val execute_slot : int -> unit

function execute_slot (k) = {
    let i = U30Arg();
    match k {
        0 => rl_avm2_getslot(Top(0), Top(0), i),
        1 => rl_avm2_setslot(Top(1), i, Top(0)),
        2 => rl_avm2_getglobalslot(SP(), i, ScopeBase(), ScopeDepth()),
        _ => rl_avm2_setglobalslot(i, Top(0), ScopeBase(), ScopeDepth())
    }
}

/** getglobalscope: outer scope 0, or local scope 0 when the method has no outer scope, which only the runtime knows. */
val execute_getglobalscope : unit -> unit

function execute_getglobalscope () = rl_avm2_getglobalscope(SP(), ScopeBase(), ScopeDepth())

/** hasnext2: the object and index locals the u30s name; pushes whether there is a next property and updates both locals. */
val execute_hasnext2 : unit -> unit

function execute_hasnext2 () = {
    let (o, n) = U30(1);
    let (i, _) = U30(1 + n);
    rl_avm2_hasnext2(SP(), unsigned(o), unsigned(i))
}

/** The two-operand object instructions, the result replacing the deeper operand: hasnext, nextname, nextvalue (object, index), in (name, object), instanceof (value, type), istypelate, astypelate (value, class), `k` 0 to 6. */
val execute_binop : int -> unit

function execute_binop (k) = match k {
    0 => rl_avm2_hasnext(Top(1), Top(1), Top(0)),
    1 => rl_avm2_nextname(Top(1), Top(1), Top(0)),
    2 => rl_avm2_nextvalue(Top(1), Top(1), Top(0)),
    3 => rl_avm2_in(Top(1), Top(1), Top(0)),
    4 => rl_avm2_instanceof(Top(1), Top(1), Top(0)),
    5 => rl_avm2_istypelate(Top(1), Top(1), Top(0)),
    _ => rl_avm2_astypelate(Top(1), Top(1), Top(0))
}

/** coerce, astype, istype (`k` 0 to 2) of the top value to the type multiname the u30 names, in place. */
val execute_typed : int -> unit

function execute_typed (k) = {
    let mn = U30Arg();
    match k {
        0 => rl_avm2_coerce(Top(0), Top(0), mn),
        1 => rl_avm2_astype(Top(0), Top(0), mn),
        _ => rl_avm2_istype(Top(0), Top(0), mn)
    }
}

/** The one-operand object instructions on the top value: typeof, esc_xelem, esc_xattr, checkfilter (in place) and dxnslate (pops it), `k` 0 to 4. */
val execute_unop : int -> unit

function execute_unop (k) = match k {
    0 => rl_avm2_typeof(Top(0), Top(0)),
    1 => rl_avm2_esc_xelem(Top(0), Top(0)),
    2 => rl_avm2_esc_xattr(Top(0), Top(0)),
    3 => rl_avm2_checkfilter(Top(0), Top(0)),
    _ => rl_avm2_dxnslate(Top(0))
}

/** convert_s (`k` 0: a String stays) and coerce_s (`k` 1: a String stays, undefined and null become null); other tags take the slow path, ToString in the runtime. */
val execute_tostring : int -> unit

function execute_tostring (k) = {
    let v = Slot(Top(0));
    let fast = (v.tag == 0x05) | ((k == 1) & Nullish(v));
    if not_bool(fast) then {
        if k == 0 then rl_avm2_convert_s(Top(0), Top(0)) else rl_avm2_coerce_s(Top(0), Top(0))
    } else ();
    SlotSet(Top(0), if Nullish(v) then EsNull() else v)
}

/** convert_o (`k` 0: undefined and null take the slow path, whose primitive throws TypeError 1009; anything else stays) and coerce_o (`k` 1: undefined becomes null). */
val execute_toobject : int -> unit

function execute_toobject (k) = {
    let v = Slot(Top(0));
    if k == 0 then {
        if Nullish(v) then rl_avm2_convert_o(Top(0), Top(0)) else ()
    } else SlotSet(Top(0), if v.tag == 0x00 then EsNull() else v)
}

/** pushscope and pushwith (`w`): the object on top goes to the next local scope slot; a with scope has bit 7 of its slot's tag set, so the runtime's scope-chain search treats it as one. undefined and null take the slow path, whose primitive throws TypeError 1009. */
val execute_pushscope : bool -> unit

function execute_pushscope (w) = {
    let v = Slot(Top(0));
    let s = ScopeSlot(ScopeDepth());
    if Nullish(v) then {
        if w then rl_avm2_pushwith(s, Top(0)) else rl_avm2_pushscope(s, Top(0))
    } else ();
    SlotSet(s, struct { tag = if w then or_vec(v.tag, 0x80) else v.tag, payload = v.payload })
}

/** getscopeobject: pushes local scope `i` (its u8), the with flag cleared. */
val execute_getscopeobject : unit -> unit

function execute_getscopeobject () = {
    let v = Slot(ScopeSlot(unsigned(Byte(1))));
    Push(struct { tag = and_vec(v.tag, 0x7F), payload = v.payload })
}

/** throw: the runtime makes the top value the pending exception; control goes to the exception dispatch. */
val execute_throw : unit -> unit

function execute_throw () = {
    rl_avm2_throw(Top(0));
    Raise()
}

/** Entry `i` of a lookupswitch's case table. */
val decode_case : bits(32) -> unit

function decode_case (i) = {
    Offset(S24(CaseBase() + 3 * unsigned(i)));
    execute_case(i)
}

/** The decode of one instruction, by its opcode byte. */
val __DecodeAvm2 : bits(8) -> unit

scattered function __DecodeAvm2

function clause __DecodeAvm2 (0x01) = decode_none("bkpt")

function clause __DecodeAvm2 (0x02) = decode_none("nop")

function clause __DecodeAvm2 (0x03) = {
    decode_none("throw");
    execute_throw()
}

function clause __DecodeAvm2 (0x04) = {
    decode_u30("getsuper", Arg_multiname);
    execute_getprop(1)
}

function clause __DecodeAvm2 (0x05) = {
    decode_u30("setsuper", Arg_multiname);
    execute_setprop(2)
}

function clause __DecodeAvm2 (0x06) = {
    decode_u30("dxns", Arg_string);
    execute_index(5)
}

function clause __DecodeAvm2 (0x07) = {
    decode_none("dxnslate");
    execute_unop(4)
}

function clause __DecodeAvm2 (0x08) = {
    decode_u30("kill", Arg_local);
    execute_kill(LocalArg())
}

function clause __DecodeAvm2 (0x09) = decode_none("label")

function clause __DecodeAvm2 (0x0C) = {
    decode_s24("ifnlt");
    execute_if(0, true)
}

function clause __DecodeAvm2 (0x0D) = {
    decode_s24("ifnle");
    execute_if(1, true)
}

function clause __DecodeAvm2 (0x0E) = {
    decode_s24("ifngt");
    execute_if(2, true)
}

function clause __DecodeAvm2 (0x0F) = {
    decode_s24("ifnge");
    execute_if(3, true)
}

function clause __DecodeAvm2 (0x10) = {
    decode_s24("jump");
    execute_jump()
}

function clause __DecodeAvm2 (0x11) = {
    decode_s24("iftrue");
    execute_iftrue(true)
}

function clause __DecodeAvm2 (0x12) = {
    decode_s24("iffalse");
    execute_iftrue(false)
}

function clause __DecodeAvm2 (0x13) = {
    decode_s24("ifeq");
    execute_if(4, false)
}

function clause __DecodeAvm2 (0x14) = {
    decode_s24("ifne");
    execute_if(4, true)
}

function clause __DecodeAvm2 (0x15) = {
    decode_s24("iflt");
    execute_if(0, false)
}

function clause __DecodeAvm2 (0x16) = {
    decode_s24("ifle");
    execute_if(1, false)
}

function clause __DecodeAvm2 (0x17) = {
    decode_s24("ifgt");
    execute_if(2, false)
}

function clause __DecodeAvm2 (0x18) = {
    decode_s24("ifge");
    execute_if(3, false)
}

function clause __DecodeAvm2 (0x19) = {
    decode_s24("ifstricteq");
    execute_if(5, false)
}

function clause __DecodeAvm2 (0x1A) = {
    decode_s24("ifstrictne");
    execute_if(5, true)
}

function clause __DecodeAvm2 (0x1B) = {
    decode_lookupswitch();
    execute_lookupswitch()
}

function clause __DecodeAvm2 (0x1C) = {
    decode_none("pushwith");
    execute_pushscope(true)
}

function clause __DecodeAvm2 (0x1D) = decode_none("popscope")

function clause __DecodeAvm2 (0x1E) = {
    decode_none("nextname");
    execute_binop(1)
}

function clause __DecodeAvm2 (0x1F) = {
    decode_none("hasnext");
    execute_binop(0)
}

function clause __DecodeAvm2 (0x20) = {
    decode_none("pushnull");
    execute_push(EsNull())
}

function clause __DecodeAvm2 (0x21) = {
    decode_none("pushundefined");
    execute_push(EsUndefined())
}

function clause __DecodeAvm2 (0x23) = {
    decode_none("nextvalue");
    execute_binop(2)
}

function clause __DecodeAvm2 (0x24) = {
    decode_u8("pushbyte", Arg_byte);
    execute_push(EsInt(sail_sign_extend(Byte(1), 32)))
}

function clause __DecodeAvm2 (0x25) = {
    decode_short("pushshort");
    execute_pushshort()
}

function clause __DecodeAvm2 (0x26) = {
    decode_none("pushtrue");
    execute_push(EsBool(true))
}

function clause __DecodeAvm2 (0x27) = {
    decode_none("pushfalse");
    execute_push(EsBool(false))
}

function clause __DecodeAvm2 (0x28) = {
    decode_none("pushnan");
    execute_push(EsNaN())
}

function clause __DecodeAvm2 (0x29) = decode_none("pop")

function clause __DecodeAvm2 (0x2A) = {
    decode_none("dup");
    execute_dup()
}

function clause __DecodeAvm2 (0x2B) = {
    decode_none("swap");
    execute_swap()
}

function clause __DecodeAvm2 (0x2C) = {
    decode_u30("pushstring", Arg_string);
    execute_pushstring()
}

function clause __DecodeAvm2 (0x2D) = {
    decode_u30("pushint", Arg_int);
    execute_pushpool(0)
}

function clause __DecodeAvm2 (0x2E) = {
    decode_u30("pushuint", Arg_uint);
    execute_pushpool(1)
}

function clause __DecodeAvm2 (0x2F) = {
    decode_u30("pushdouble", Arg_double);
    execute_pushpool(2)
}

function clause __DecodeAvm2 (0x30) = {
    decode_none("pushscope");
    execute_pushscope(false)
}

function clause __DecodeAvm2 (0x31) = {
    decode_u30("pushnamespace", Arg_namespace);
    execute_index(3)
}

function clause __DecodeAvm2 (0x32) = {
    decode_u30_u30("hasnext2", Arg_local, Arg_local);
    execute_hasnext2()
}

function clause __DecodeAvm2 (0x35) = {
    decode_none("li8");
    execute_load(0, 0x0000000000000001)
}

function clause __DecodeAvm2 (0x36) = {
    decode_none("li16");
    execute_load(1, 0x0000000000000002)
}

function clause __DecodeAvm2 (0x37) = {
    decode_none("li32");
    execute_load(2, 0x0000000000000004)
}

function clause __DecodeAvm2 (0x38) = {
    decode_none("lf32");
    execute_load(3, 0x0000000000000004)
}

function clause __DecodeAvm2 (0x39) = {
    decode_none("lf64");
    execute_load(4, 0x0000000000000008)
}

function clause __DecodeAvm2 (0x3A) = {
    decode_none("si8");
    execute_store(0, 0x0000000000000001)
}

function clause __DecodeAvm2 (0x3B) = {
    decode_none("si16");
    execute_store(1, 0x0000000000000002)
}

function clause __DecodeAvm2 (0x3C) = {
    decode_none("si32");
    execute_store(2, 0x0000000000000004)
}

function clause __DecodeAvm2 (0x3D) = {
    decode_none("sf32");
    execute_store(3, 0x0000000000000004)
}

function clause __DecodeAvm2 (0x3E) = {
    decode_none("sf64");
    execute_store(4, 0x0000000000000008)
}

function clause __DecodeAvm2 (0x40) = {
    decode_u30("newfunction", Arg_method);
    execute_index(0)
}

function clause __DecodeAvm2 (0x41) = {
    decode_u30("call", Arg_count);
    execute_count(0)
}

function clause __DecodeAvm2 (0x42) = {
    decode_u30("construct", Arg_count);
    execute_count(1)
}

function clause __DecodeAvm2 (0x43) = {
    decode_u30_u30("callmethod", Arg_disp, Arg_count);
    execute_callmethod(false)
}

function clause __DecodeAvm2 (0x44) = {
    decode_u30_u30("callstatic", Arg_method, Arg_count);
    execute_callmethod(true)
}

function clause __DecodeAvm2 (0x45) = {
    decode_u30_u30("callsuper", Arg_multiname, Arg_count);
    execute_callprop(2)
}

function clause __DecodeAvm2 (0x46) = {
    decode_u30_u30("callproperty", Arg_multiname, Arg_count);
    execute_callprop(0)
}

function clause __DecodeAvm2 (0x47) = {
    decode_none("returnvoid");
    execute_return(false)
}

function clause __DecodeAvm2 (0x48) = {
    decode_none("returnvalue");
    execute_return(true)
}

function clause __DecodeAvm2 (0x49) = {
    decode_u30("constructsuper", Arg_count);
    execute_count(2)
}

function clause __DecodeAvm2 (0x4A) = {
    decode_u30_u30("constructprop", Arg_multiname, Arg_count);
    execute_callprop(3)
}

function clause __DecodeAvm2 (0x4C) = {
    decode_u30_u30("callproplex", Arg_multiname, Arg_count);
    execute_callprop(1)
}

function clause __DecodeAvm2 (0x4E) = {
    decode_u30_u30("callsupervoid", Arg_multiname, Arg_count);
    execute_callprop(5)
}

function clause __DecodeAvm2 (0x4F) = {
    decode_u30_u30("callpropvoid", Arg_multiname, Arg_count);
    execute_callprop(4)
}

function clause __DecodeAvm2 (0x50) = {
    decode_none("sxi1");
    execute_unary(13)
}

function clause __DecodeAvm2 (0x51) = {
    decode_none("sxi8");
    execute_unary(14)
}

function clause __DecodeAvm2 (0x52) = {
    decode_none("sxi16");
    execute_unary(15)
}

function clause __DecodeAvm2 (0x53) = {
    decode_u30("applytype", Arg_count);
    execute_count(3)
}

function clause __DecodeAvm2 (0x55) = {
    decode_u30("newobject", Arg_count);
    execute_count(4)
}

function clause __DecodeAvm2 (0x56) = {
    decode_u30("newarray", Arg_count);
    execute_count(5)
}

function clause __DecodeAvm2 (0x57) = {
    decode_none("newactivation");
    execute_newactivation()
}

function clause __DecodeAvm2 (0x58) = {
    decode_u30("newclass", Arg_class);
    execute_index(1)
}

function clause __DecodeAvm2 (0x59) = {
    decode_u30("getdescendants", Arg_multiname);
    execute_getprop(3)
}

function clause __DecodeAvm2 (0x5A) = {
    decode_u30("newcatch", Arg_exception);
    execute_index(2)
}

function clause __DecodeAvm2 (0x5D) = {
    decode_u30("findpropstrict", Arg_multiname);
    execute_find(0)
}

function clause __DecodeAvm2 (0x5E) = {
    decode_u30("findproperty", Arg_multiname);
    execute_find(1)
}

function clause __DecodeAvm2 (0x5F) = {
    decode_u30("finddef", Arg_multiname);
    execute_find(2)
}

function clause __DecodeAvm2 (0x60) = {
    decode_u30("getlex", Arg_multiname);
    execute_find(3)
}

function clause __DecodeAvm2 (0x61) = {
    decode_u30("setproperty", Arg_multiname);
    execute_setprop(0)
}

function clause __DecodeAvm2 (0x62) = {
    decode_u30("getlocal", Arg_local);
    execute_getlocal(LocalArg())
}

function clause __DecodeAvm2 (0x63) = {
    decode_u30("setlocal", Arg_local);
    execute_setlocal(LocalArg())
}

function clause __DecodeAvm2 (0x64) = {
    decode_none("getglobalscope");
    execute_getglobalscope()
}

function clause __DecodeAvm2 (0x65) = {
    decode_u8("getscopeobject", Arg_scope);
    execute_getscopeobject()
}

function clause __DecodeAvm2 (0x66) = {
    decode_u30("getproperty", Arg_multiname);
    execute_getprop(0)
}

function clause __DecodeAvm2 (0x67) = {
    decode_u30("getouterscope", Arg_scope);
    execute_index(4)
}

function clause __DecodeAvm2 (0x68) = {
    decode_u30("initproperty", Arg_multiname);
    execute_setprop(1)
}

function clause __DecodeAvm2 (0x6A) = {
    decode_u30("deleteproperty", Arg_multiname);
    execute_getprop(2)
}

function clause __DecodeAvm2 (0x6C) = {
    decode_u30("getslot", Arg_slot);
    execute_slot(0)
}

function clause __DecodeAvm2 (0x6D) = {
    decode_u30("setslot", Arg_slot);
    execute_slot(1)
}

function clause __DecodeAvm2 (0x6E) = {
    decode_u30("getglobalslot", Arg_slot);
    execute_slot(2)
}

function clause __DecodeAvm2 (0x6F) = {
    decode_u30("setglobalslot", Arg_slot);
    execute_slot(3)
}

function clause __DecodeAvm2 (0x70) = {
    decode_none("convert_s");
    execute_tostring(0)
}

function clause __DecodeAvm2 (0x71) = {
    decode_none("esc_xelem");
    execute_unop(1)
}

function clause __DecodeAvm2 (0x72) = {
    decode_none("esc_xattr");
    execute_unop(2)
}

function clause __DecodeAvm2 (0x73) = {
    decode_none("convert_i");
    execute_unary(7)
}

function clause __DecodeAvm2 (0x74) = {
    decode_none("convert_u");
    execute_unary(9)
}

function clause __DecodeAvm2 (0x75) = {
    decode_none("convert_d");
    execute_unary(11)
}

function clause __DecodeAvm2 (0x76) = {
    decode_none("convert_b");
    execute_boolean(0)
}

function clause __DecodeAvm2 (0x77) = {
    decode_none("convert_o");
    execute_toobject(0)
}

function clause __DecodeAvm2 (0x78) = {
    decode_none("checkfilter");
    execute_unop(3)
}

function clause __DecodeAvm2 (0x80) = {
    decode_u30("coerce", Arg_multiname);
    execute_typed(0)
}

function clause __DecodeAvm2 (0x81) = {
    decode_none("coerce_b");
    execute_boolean(1)
}

function clause __DecodeAvm2 (0x82) = decode_none("coerce_a")

function clause __DecodeAvm2 (0x83) = {
    decode_none("coerce_i");
    execute_unary(8)
}

function clause __DecodeAvm2 (0x84) = {
    decode_none("coerce_d");
    execute_unary(12)
}

function clause __DecodeAvm2 (0x85) = {
    decode_none("coerce_s");
    execute_tostring(1)
}

function clause __DecodeAvm2 (0x86) = {
    decode_u30("astype", Arg_multiname);
    execute_typed(1)
}

function clause __DecodeAvm2 (0x87) = {
    decode_none("astypelate");
    execute_binop(6)
}

function clause __DecodeAvm2 (0x88) = {
    decode_none("coerce_u");
    execute_unary(10)
}

function clause __DecodeAvm2 (0x89) = {
    decode_none("coerce_o");
    execute_toobject(1)
}

function clause __DecodeAvm2 (0x90) = {
    decode_none("negate");
    execute_unary(0)
}

function clause __DecodeAvm2 (0x91) = {
    decode_none("increment");
    execute_unary(1)
}

function clause __DecodeAvm2 (0x92) = {
    decode_u30("inclocal", Arg_local);
    execute_inclocal(0, LocalArg())
}

function clause __DecodeAvm2 (0x93) = {
    decode_none("decrement");
    execute_unary(2)
}

function clause __DecodeAvm2 (0x94) = {
    decode_u30("declocal", Arg_local);
    execute_inclocal(1, LocalArg())
}

function clause __DecodeAvm2 (0x95) = {
    decode_none("typeof");
    execute_unop(0)
}

function clause __DecodeAvm2 (0x96) = {
    decode_none("not");
    execute_boolean(2)
}

function clause __DecodeAvm2 (0x97) = {
    decode_none("bitnot");
    execute_unary(6)
}

function clause __DecodeAvm2 (0xA0) = {
    decode_none("add");
    execute_arith(0)
}

function clause __DecodeAvm2 (0xA1) = {
    decode_none("subtract");
    execute_arith(1)
}

function clause __DecodeAvm2 (0xA2) = {
    decode_none("multiply");
    execute_arith(2)
}

function clause __DecodeAvm2 (0xA3) = {
    decode_none("divide");
    execute_arith(3)
}

function clause __DecodeAvm2 (0xA4) = {
    decode_none("modulo");
    execute_arith(4)
}

function clause __DecodeAvm2 (0xA5) = {
    decode_none("lshift");
    execute_intop(6)
}

function clause __DecodeAvm2 (0xA6) = {
    decode_none("rshift");
    execute_intop(7)
}

function clause __DecodeAvm2 (0xA7) = {
    decode_none("urshift");
    execute_intop(8)
}

function clause __DecodeAvm2 (0xA8) = {
    decode_none("bitand");
    execute_intop(3)
}

function clause __DecodeAvm2 (0xA9) = {
    decode_none("bitor");
    execute_intop(4)
}

function clause __DecodeAvm2 (0xAA) = {
    decode_none("bitxor");
    execute_intop(5)
}

function clause __DecodeAvm2 (0xAB) = {
    decode_none("equals");
    execute_compare(4)
}

function clause __DecodeAvm2 (0xAC) = {
    decode_none("strictequals");
    execute_compare(5)
}

function clause __DecodeAvm2 (0xAD) = {
    decode_none("lessthan");
    execute_compare(0)
}

function clause __DecodeAvm2 (0xAE) = {
    decode_none("lessequals");
    execute_compare(1)
}

function clause __DecodeAvm2 (0xAF) = {
    decode_none("greaterthan");
    execute_compare(2)
}

function clause __DecodeAvm2 (0xB0) = {
    decode_none("greaterequals");
    execute_compare(3)
}

function clause __DecodeAvm2 (0xB1) = {
    decode_none("instanceof");
    execute_binop(4)
}

function clause __DecodeAvm2 (0xB2) = {
    decode_u30("istype", Arg_multiname);
    execute_typed(2)
}

function clause __DecodeAvm2 (0xB3) = {
    decode_none("istypelate");
    execute_binop(5)
}

function clause __DecodeAvm2 (0xB4) = {
    decode_none("in");
    execute_binop(3)
}

function clause __DecodeAvm2 (0xC0) = {
    decode_none("increment_i");
    execute_unary(4)
}

function clause __DecodeAvm2 (0xC1) = {
    decode_none("decrement_i");
    execute_unary(5)
}

function clause __DecodeAvm2 (0xC2) = {
    decode_u30("inclocal_i", Arg_local);
    execute_inclocal(2, LocalArg())
}

function clause __DecodeAvm2 (0xC3) = {
    decode_u30("declocal_i", Arg_local);
    execute_inclocal(3, LocalArg())
}

function clause __DecodeAvm2 (0xC4) = {
    decode_none("negate_i");
    execute_unary(3)
}

function clause __DecodeAvm2 (0xC5) = {
    decode_none("add_i");
    execute_intop(0)
}

function clause __DecodeAvm2 (0xC6) = {
    decode_none("subtract_i");
    execute_intop(1)
}

function clause __DecodeAvm2 (0xC7) = {
    decode_none("multiply_i");
    execute_intop(2)
}

function clause __DecodeAvm2 (0xD0) = {
    decode_local("getlocal_0", 0x00);
    execute_getlocal(0)
}

function clause __DecodeAvm2 (0xD1) = {
    decode_local("getlocal_1", 0x01);
    execute_getlocal(1)
}

function clause __DecodeAvm2 (0xD2) = {
    decode_local("getlocal_2", 0x02);
    execute_getlocal(2)
}

function clause __DecodeAvm2 (0xD3) = {
    decode_local("getlocal_3", 0x03);
    execute_getlocal(3)
}

function clause __DecodeAvm2 (0xD4) = {
    decode_local("setlocal_0", 0x00);
    execute_setlocal(0)
}

function clause __DecodeAvm2 (0xD5) = {
    decode_local("setlocal_1", 0x01);
    execute_setlocal(1)
}

function clause __DecodeAvm2 (0xD6) = {
    decode_local("setlocal_2", 0x02);
    execute_setlocal(2)
}

function clause __DecodeAvm2 (0xD7) = {
    decode_local("setlocal_3", 0x03);
    execute_setlocal(3)
}

function clause __DecodeAvm2 (0xEF) = decode_debug()

function clause __DecodeAvm2 (0xF0) = decode_u30("debugline", Arg_line)

function clause __DecodeAvm2 (0xF1) = decode_u30("debugfile", Arg_string)

function clause __DecodeAvm2 (0xF2) = decode_u30("bkptline", Arg_line)

function clause __DecodeAvm2 (0xF3) = decode_none("timestamp")


/** The decode of entry `i` of a lookupswitch's case table. */
val __Avm2Case : bits(32) -> unit

scattered function __Avm2Case

function clause __Avm2Case (0b0 @ i : bits(31)) = decode_case(0b0 @ i)

function clause __Avm2Case (0b1 @ i : bits(31)) = decode_case(0b1 @ i)
