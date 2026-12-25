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

/** Entry `i` of a lookupswitch's case table. */
val decode_case : bits(32) -> unit

function decode_case (i) = Offset(S24(CaseBase() + 3 * unsigned(i)))

/** The decode of one instruction, by its opcode byte. */
val __DecodeAvm2 : bits(8) -> unit

scattered function __DecodeAvm2

function clause __DecodeAvm2 (0x01) = decode_none("bkpt")

function clause __DecodeAvm2 (0x02) = decode_none("nop")

function clause __DecodeAvm2 (0x03) = decode_none("throw")

function clause __DecodeAvm2 (0x04) = decode_u30("getsuper", Arg_multiname)

function clause __DecodeAvm2 (0x05) = decode_u30("setsuper", Arg_multiname)

function clause __DecodeAvm2 (0x06) = decode_u30("dxns", Arg_string)

function clause __DecodeAvm2 (0x07) = decode_none("dxnslate")

function clause __DecodeAvm2 (0x08) = decode_u30("kill", Arg_local)

function clause __DecodeAvm2 (0x09) = decode_none("label")

function clause __DecodeAvm2 (0x0C) = decode_s24("ifnlt")

function clause __DecodeAvm2 (0x0D) = decode_s24("ifnle")

function clause __DecodeAvm2 (0x0E) = decode_s24("ifngt")

function clause __DecodeAvm2 (0x0F) = decode_s24("ifnge")

function clause __DecodeAvm2 (0x10) = decode_s24("jump")

function clause __DecodeAvm2 (0x11) = decode_s24("iftrue")

function clause __DecodeAvm2 (0x12) = decode_s24("iffalse")

function clause __DecodeAvm2 (0x13) = decode_s24("ifeq")

function clause __DecodeAvm2 (0x14) = decode_s24("ifne")

function clause __DecodeAvm2 (0x15) = decode_s24("iflt")

function clause __DecodeAvm2 (0x16) = decode_s24("ifle")

function clause __DecodeAvm2 (0x17) = decode_s24("ifgt")

function clause __DecodeAvm2 (0x18) = decode_s24("ifge")

function clause __DecodeAvm2 (0x19) = decode_s24("ifstricteq")

function clause __DecodeAvm2 (0x1A) = decode_s24("ifstrictne")

function clause __DecodeAvm2 (0x1B) = decode_lookupswitch()

function clause __DecodeAvm2 (0x1C) = decode_none("pushwith")

function clause __DecodeAvm2 (0x1D) = decode_none("popscope")

function clause __DecodeAvm2 (0x1E) = decode_none("nextname")

function clause __DecodeAvm2 (0x1F) = decode_none("hasnext")

function clause __DecodeAvm2 (0x20) = decode_none("pushnull")

function clause __DecodeAvm2 (0x21) = decode_none("pushundefined")

function clause __DecodeAvm2 (0x23) = decode_none("nextvalue")

function clause __DecodeAvm2 (0x24) = decode_u8("pushbyte", Arg_byte)

function clause __DecodeAvm2 (0x25) = decode_short("pushshort")

function clause __DecodeAvm2 (0x26) = decode_none("pushtrue")

function clause __DecodeAvm2 (0x27) = decode_none("pushfalse")

function clause __DecodeAvm2 (0x28) = decode_none("pushnan")

function clause __DecodeAvm2 (0x29) = decode_none("pop")

function clause __DecodeAvm2 (0x2A) = decode_none("dup")

function clause __DecodeAvm2 (0x2B) = decode_none("swap")

function clause __DecodeAvm2 (0x2C) = decode_u30("pushstring", Arg_string)

function clause __DecodeAvm2 (0x2D) = decode_u30("pushint", Arg_int)

function clause __DecodeAvm2 (0x2E) = decode_u30("pushuint", Arg_uint)

function clause __DecodeAvm2 (0x2F) = decode_u30("pushdouble", Arg_double)

function clause __DecodeAvm2 (0x30) = decode_none("pushscope")

function clause __DecodeAvm2 (0x31) = decode_u30("pushnamespace", Arg_namespace)

function clause __DecodeAvm2 (0x32) = decode_u30_u30("hasnext2", Arg_local, Arg_local)

function clause __DecodeAvm2 (0x35) = decode_none("li8")

function clause __DecodeAvm2 (0x36) = decode_none("li16")

function clause __DecodeAvm2 (0x37) = decode_none("li32")

function clause __DecodeAvm2 (0x38) = decode_none("lf32")

function clause __DecodeAvm2 (0x39) = decode_none("lf64")

function clause __DecodeAvm2 (0x3A) = decode_none("si8")

function clause __DecodeAvm2 (0x3B) = decode_none("si16")

function clause __DecodeAvm2 (0x3C) = decode_none("si32")

function clause __DecodeAvm2 (0x3D) = decode_none("sf32")

function clause __DecodeAvm2 (0x3E) = decode_none("sf64")

function clause __DecodeAvm2 (0x40) = decode_u30("newfunction", Arg_method)

function clause __DecodeAvm2 (0x41) = decode_u30("call", Arg_count)

function clause __DecodeAvm2 (0x42) = decode_u30("construct", Arg_count)

function clause __DecodeAvm2 (0x43) = decode_u30_u30("callmethod", Arg_disp, Arg_count)

function clause __DecodeAvm2 (0x44) = decode_u30_u30("callstatic", Arg_method, Arg_count)

function clause __DecodeAvm2 (0x45) = decode_u30_u30("callsuper", Arg_multiname, Arg_count)

function clause __DecodeAvm2 (0x46) = decode_u30_u30("callproperty", Arg_multiname, Arg_count)

function clause __DecodeAvm2 (0x47) = decode_none("returnvoid")

function clause __DecodeAvm2 (0x48) = decode_none("returnvalue")

function clause __DecodeAvm2 (0x49) = decode_u30("constructsuper", Arg_count)

function clause __DecodeAvm2 (0x4A) = decode_u30_u30("constructprop", Arg_multiname, Arg_count)

function clause __DecodeAvm2 (0x4C) = decode_u30_u30("callproplex", Arg_multiname, Arg_count)

function clause __DecodeAvm2 (0x4E) = decode_u30_u30("callsupervoid", Arg_multiname, Arg_count)

function clause __DecodeAvm2 (0x4F) = decode_u30_u30("callpropvoid", Arg_multiname, Arg_count)

function clause __DecodeAvm2 (0x50) = decode_none("sxi1")

function clause __DecodeAvm2 (0x51) = decode_none("sxi8")

function clause __DecodeAvm2 (0x52) = decode_none("sxi16")

function clause __DecodeAvm2 (0x53) = decode_u30("applytype", Arg_count)

function clause __DecodeAvm2 (0x55) = decode_u30("newobject", Arg_count)

function clause __DecodeAvm2 (0x56) = decode_u30("newarray", Arg_count)

function clause __DecodeAvm2 (0x57) = decode_none("newactivation")

function clause __DecodeAvm2 (0x58) = decode_u30("newclass", Arg_class)

function clause __DecodeAvm2 (0x59) = decode_u30("getdescendants", Arg_multiname)

function clause __DecodeAvm2 (0x5A) = decode_u30("newcatch", Arg_exception)

function clause __DecodeAvm2 (0x5D) = decode_u30("findpropstrict", Arg_multiname)

function clause __DecodeAvm2 (0x5E) = decode_u30("findproperty", Arg_multiname)

function clause __DecodeAvm2 (0x5F) = decode_u30("finddef", Arg_multiname)

function clause __DecodeAvm2 (0x60) = decode_u30("getlex", Arg_multiname)

function clause __DecodeAvm2 (0x61) = decode_u30("setproperty", Arg_multiname)

function clause __DecodeAvm2 (0x62) = decode_u30("getlocal", Arg_local)

function clause __DecodeAvm2 (0x63) = decode_u30("setlocal", Arg_local)

function clause __DecodeAvm2 (0x64) = decode_none("getglobalscope")

function clause __DecodeAvm2 (0x65) = decode_u8("getscopeobject", Arg_scope)

function clause __DecodeAvm2 (0x66) = decode_u30("getproperty", Arg_multiname)

function clause __DecodeAvm2 (0x67) = decode_u30("getouterscope", Arg_scope)

function clause __DecodeAvm2 (0x68) = decode_u30("initproperty", Arg_multiname)

function clause __DecodeAvm2 (0x6A) = decode_u30("deleteproperty", Arg_multiname)

function clause __DecodeAvm2 (0x6C) = decode_u30("getslot", Arg_slot)

function clause __DecodeAvm2 (0x6D) = decode_u30("setslot", Arg_slot)

function clause __DecodeAvm2 (0x6E) = decode_u30("getglobalslot", Arg_slot)

function clause __DecodeAvm2 (0x6F) = decode_u30("setglobalslot", Arg_slot)

function clause __DecodeAvm2 (0x70) = decode_none("convert_s")

function clause __DecodeAvm2 (0x71) = decode_none("esc_xelem")

function clause __DecodeAvm2 (0x72) = decode_none("esc_xattr")

function clause __DecodeAvm2 (0x73) = decode_none("convert_i")

function clause __DecodeAvm2 (0x74) = decode_none("convert_u")

function clause __DecodeAvm2 (0x75) = decode_none("convert_d")

function clause __DecodeAvm2 (0x76) = decode_none("convert_b")

function clause __DecodeAvm2 (0x77) = decode_none("convert_o")

function clause __DecodeAvm2 (0x78) = decode_none("checkfilter")

function clause __DecodeAvm2 (0x80) = decode_u30("coerce", Arg_multiname)

function clause __DecodeAvm2 (0x81) = decode_none("coerce_b")

function clause __DecodeAvm2 (0x82) = decode_none("coerce_a")

function clause __DecodeAvm2 (0x83) = decode_none("coerce_i")

function clause __DecodeAvm2 (0x84) = decode_none("coerce_d")

function clause __DecodeAvm2 (0x85) = decode_none("coerce_s")

function clause __DecodeAvm2 (0x86) = decode_u30("astype", Arg_multiname)

function clause __DecodeAvm2 (0x87) = decode_none("astypelate")

function clause __DecodeAvm2 (0x88) = decode_none("coerce_u")

function clause __DecodeAvm2 (0x89) = decode_none("coerce_o")

function clause __DecodeAvm2 (0x90) = decode_none("negate")

function clause __DecodeAvm2 (0x91) = decode_none("increment")

function clause __DecodeAvm2 (0x92) = decode_u30("inclocal", Arg_local)

function clause __DecodeAvm2 (0x93) = decode_none("decrement")

function clause __DecodeAvm2 (0x94) = decode_u30("declocal", Arg_local)

function clause __DecodeAvm2 (0x95) = decode_none("typeof")

function clause __DecodeAvm2 (0x96) = decode_none("not")

function clause __DecodeAvm2 (0x97) = decode_none("bitnot")

function clause __DecodeAvm2 (0xA0) = decode_none("add")

function clause __DecodeAvm2 (0xA1) = decode_none("subtract")

function clause __DecodeAvm2 (0xA2) = decode_none("multiply")

function clause __DecodeAvm2 (0xA3) = decode_none("divide")

function clause __DecodeAvm2 (0xA4) = decode_none("modulo")

function clause __DecodeAvm2 (0xA5) = decode_none("lshift")

function clause __DecodeAvm2 (0xA6) = decode_none("rshift")

function clause __DecodeAvm2 (0xA7) = decode_none("urshift")

function clause __DecodeAvm2 (0xA8) = decode_none("bitand")

function clause __DecodeAvm2 (0xA9) = decode_none("bitor")

function clause __DecodeAvm2 (0xAA) = decode_none("bitxor")

function clause __DecodeAvm2 (0xAB) = decode_none("equals")

function clause __DecodeAvm2 (0xAC) = decode_none("strictequals")

function clause __DecodeAvm2 (0xAD) = decode_none("lessthan")

function clause __DecodeAvm2 (0xAE) = decode_none("lessequals")

function clause __DecodeAvm2 (0xAF) = decode_none("greaterthan")

function clause __DecodeAvm2 (0xB0) = decode_none("greaterequals")

function clause __DecodeAvm2 (0xB1) = decode_none("instanceof")

function clause __DecodeAvm2 (0xB2) = decode_u30("istype", Arg_multiname)

function clause __DecodeAvm2 (0xB3) = decode_none("istypelate")

function clause __DecodeAvm2 (0xB4) = decode_none("in")

function clause __DecodeAvm2 (0xC0) = decode_none("increment_i")

function clause __DecodeAvm2 (0xC1) = decode_none("decrement_i")

function clause __DecodeAvm2 (0xC2) = decode_u30("inclocal_i", Arg_local)

function clause __DecodeAvm2 (0xC3) = decode_u30("declocal_i", Arg_local)

function clause __DecodeAvm2 (0xC4) = decode_none("negate_i")

function clause __DecodeAvm2 (0xC5) = decode_none("add_i")

function clause __DecodeAvm2 (0xC6) = decode_none("subtract_i")

function clause __DecodeAvm2 (0xC7) = decode_none("multiply_i")

function clause __DecodeAvm2 (0xD0) = decode_local("getlocal_0", 0x00)

function clause __DecodeAvm2 (0xD1) = decode_local("getlocal_1", 0x01)

function clause __DecodeAvm2 (0xD2) = decode_local("getlocal_2", 0x02)

function clause __DecodeAvm2 (0xD3) = decode_local("getlocal_3", 0x03)

function clause __DecodeAvm2 (0xD4) = decode_local("setlocal_0", 0x00)

function clause __DecodeAvm2 (0xD5) = decode_local("setlocal_1", 0x01)

function clause __DecodeAvm2 (0xD6) = decode_local("setlocal_2", 0x02)

function clause __DecodeAvm2 (0xD7) = decode_local("setlocal_3", 0x03)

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
