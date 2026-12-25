/*!
The bytecode of the Java virtual machine as Java ME runs it (class files 45
to 49, CLDC): the decode of all 202 opcodes 0x00 to 0xc9, the wide forms and
the switch tables, and the semantics of the operand stack machine. Part of
relift, MIT licensed; our own work, written from The Java Virtual Machine
Specification, Java SE 25 Edition, chapters 2, 4.7.4, 6 and 7
(https://docs.oracle.com/javase/specs/jvms/se25/html/), retrieved
2026-12-25.

A template's word is the instruction's opcode byte (for a wide instruction,
the opcode it modifies). Byte(i) is byte i of the instruction and Pc() its
offset from the start of the method's code; both are known at lift time, so
the padding of tableswitch and lookupswitch is computed here.

The frame of a method is max_locals local slots, then max_stack operand
slots, all 32-bit; a long or double takes two slots with the low half first.
LRead and LWrite reach a local by number. The operand stack depth at every
instruction is known at lift time (the frontend's stack pass), so Pop32 and
Push32 resolve to fixed slots; Pop64 and Push64 below are the pair rule over
them, and the dup, swap and pop instructions are their word forms, which
are exact for every category combination the JVMS defines.

The decode of each instruction names it (Name) as javap prints it and lists
its operands (OpLocal, OpInt, OpIndex, OpTarget, OpCount, OpType, OpCase),
then runs its semantics. Everything that touches objects is a cut function
named Obj*, Field, Invoke or Ldc, carrying the instruction's raw operands
(constant-pool index, array type, dimension count) and its stack values; the
lifter resolves the reference at build time and emits the resolved form.
jsr, ret, jsr_w and invokedynamic decode and Refuse: a preverified CLDC class
cannot hold them.

The Java arithmetic (integer and float operations, comparisons and
conversions, and their cut line) is the shared java.sail of the Dalvik model,
loaded first.
*/

default Order dec

$include <prelude.sail>

$include "../../dalvik/sail/java.sail"

register RES : bits(64)

enum BranchType = {BranchType_JMP}

enum SwitchKind = {Switch_table, Switch_lookup}

enum ArrayKind = {Arr_int, Arr_long, Arr_float, Arr_double, Arr_ref, Arr_byte, Arr_char, Arr_short}

enum InvokeKind = {Invoke_virtual, Invoke_special, Invoke_static, Invoke_interface}

/** Byte `i` of the instruction. */
val Byte : int -> bits(8)

/** The instruction's offset from the start of the method's code. */
val Pc : unit -> bits(32)

/** Local slot `n`. */
val LRead : bits(16) -> bits(32)

/** Writes local slot `n`. */
val LWrite : (bits(16), bits(32)) -> unit

/** Pops one operand slot. */
val Pop32 : unit -> bits(32)

/** Pushes one operand slot. */
val Push32 : bits(32) -> unit

/** The instruction's name as javap prints it. */
val Name : string -> unit

/** A local slot operand. */
val OpLocal : bits(16) -> unit

/** A signed constant operand. */
val OpInt : bits(32) -> unit

/** A constant-pool index operand. */
val OpIndex : bits(16) -> unit

/** A branch offset from the instruction, in bytes. */
val OpTarget : bits(32) -> unit

/** A count operand: the argument slots of invokeinterface, the dimensions of multianewarray. */
val OpCount : bits(8) -> unit

/** The array type operand of newarray. */
val OpType : bits(8) -> unit

/** One entry of a switch: its key and its branch offset. */
val OpCase : (bits(32), bits(32)) -> unit

/** The instruction's length in bytes, when its last bytes are not operands. */
val Len : int -> unit

/** A branch to the signed byte offset `off` from the instruction. */
val BranchTo : (bits(32), BranchType) -> unit

/** A switch: its kind, its entry count, the key and the default offset. */
val Cases : (SwitchKind, int, bits(32), bits(32)) -> unit

/** In a switch case: the key the switch tests. */
val CaseKey : unit -> bits(32)

/** The method returns. */
val Return : unit -> unit

/** The instruction throws the exception the runtime holds. */
val Unwind : unit -> unit

/** The instruction decodes but is not lifted. */
val Refuse : unit -> unit

/** new: a new instance of the class at the index. */
val ObjNew : bits(16) -> bits(32)

/** checkcast of the reference against the class at the index. */
val ObjCheckCast : (bits(32), bits(16)) -> unit

/** instanceof: 1 when the reference is an instance of the class at the index. */
val ObjInstanceOf : (bits(32), bits(16)) -> bits(32)

/** newarray: an array of the primitive type `atype` and the length. */
val ObjNewArray : (bits(8), bits(32)) -> bits(32)

/** anewarray: an array of the class at the index and the length. */
val ObjANewArray : (bits(16), bits(32)) -> bits(32)

/** multianewarray: the array class at the index, of the dimension count; pops the lengths and pushes the array. */
val ObjMultiNewArray : (bits(16), bits(8)) -> unit

val ObjArrayLength : bits(32) -> bits(32)

/** An element load of one slot: the array and the index. */
val ObjALoad : (ArrayKind, bits(32), bits(32)) -> bits(32)

/** An element load of two slots. */
val ObjALoadW : (ArrayKind, bits(32), bits(32)) -> bits(64)

/** An element store of one slot: the array, the index and the value. */
val ObjAStore : (ArrayKind, bits(32), bits(32), bits(32)) -> unit

val ObjAStoreW : (ArrayKind, bits(32), bits(32), bits(64)) -> unit

val ObjThrow : bits(32) -> unit

val ObjMonitorEnter : bits(32) -> unit

val ObjMonitorExit : bits(32) -> unit

/** A field access by its constant-pool index: static or instance, get or put; pops and pushes what the field's type says. */
val Field : (bool, bool, bits(16)) -> unit

/** An invoke by its constant-pool index; pops the arguments its descriptor says and pushes its result. */
val Invoke : (InvokeKind, bits(16)) -> unit

/** ldc, ldc_w (`wide` false) and ldc2_w (true) of the constant at the index. */
val Ldc : (bool, bits(16)) -> unit

val Z8 : bits(8) -> bits(16)

function Z8 (x) = sail_zero_extend(x, 16)

val U16 : int -> bits(16)

function U16 (i) = Byte(i) @ Byte(i + 1)

val S32 : int -> bits(32)

function S32 (i) = Byte(i) @ Byte(i + 1) @ Byte(i + 2) @ Byte(i + 3)

/** Pops a two-slot value: the high half is on top. */
val Pop64 : unit -> bits(64)

function Pop64 () = {
    let hi = Pop32();
    let lo = Pop32();
    hi @ lo
}

/** Pushes a two-slot value, the low half first. */
val Push64 : bits(64) -> unit

function Push64 (v) = {
    Push32(v[31 .. 0]);
    Push32(v[63 .. 32])
}

val LReadW : bits(16) -> bits(64)

function LReadW (n) = LRead(n + 0x0001) @ LRead(n)

val LWriteW : (bits(16), bits(64)) -> unit

function LWriteW (n, v) = {
    LWrite(n, v[31 .. 0]);
    LWrite(n + 0x0001, v[63 .. 32])
}

/** The padding after a switch opcode: up to the next multiple of 4 from the start of the method's code. */
val SwitchPad : unit -> int

function SwitchPad () = {
    let p = Pc();
    3 - unsigned(p[1 .. 0])
}

val execute_nop : unit -> unit

function execute_nop () = Name("nop")

val execute_const : (string, bits(32)) -> unit

function execute_const (name, v) = {
    Name(name);
    Push32(v)
}

val execute_const2 : (string, bits(64)) -> unit

function execute_const2 (name, v) = {
    Name(name);
    Push64(v)
}

/** bipush (`k` 0) and sipush (1). */
val execute_push : (string, int) -> unit

function execute_push (name, k) = {
    let v : bits(32) = if k == 0 then sail_sign_extend(Byte(1), 32) else sail_sign_extend(U16(1), 32);
    Name(name);
    OpInt(v);
    Push32(v)
}

/** ldc (`k` 0), ldc_w (1) and ldc2_w (2). */
val execute_ldc : (string, int) -> unit

function execute_ldc (name, k) = {
    let i : bits(16) = if k == 0 then Z8(Byte(1)) else U16(1);
    Name(name);
    OpIndex(i);
    Ldc(k == 2, i)
}

/** The local operand of a load, store or iinc: the byte operand when `n` is negative, else local `n`. */
val LocalOf : int -> bits(16)

function LocalOf (n) = {
    if n < 0 then {
        let r = Z8(Byte(1));
        OpLocal(r);
        r
    } else get_slice_int(16, n, 0)
}

/** A load of a one-slot (`wide` false) or two-slot local. */
val execute_load : (string, bool, int) -> unit

function execute_load (name, wide, n) = {
    Name(name);
    let r = LocalOf(n);
    if wide then Push64(LReadW(r)) else Push32(LRead(r))
}

val execute_store : (string, bool, int) -> unit

function execute_store (name, wide, n) = {
    Name(name);
    let r = LocalOf(n);
    if wide then LWriteW(r, Pop64()) else LWrite(r, Pop32())
}

/** The wide forms of the loads and stores: a 16-bit local after the modified opcode. */
val execute_wide_load : (string, bool) -> unit

function execute_wide_load (name, wide) = {
    let r = U16(2);
    Name(name);
    OpLocal(r);
    if wide then Push64(LReadW(r)) else Push32(LRead(r))
}

val execute_wide_store : (string, bool) -> unit

function execute_wide_store (name, wide) = {
    let r = U16(2);
    Name(name);
    OpLocal(r);
    if wide then LWriteW(r, Pop64()) else LWrite(r, Pop32())
}

val execute_iinc : unit -> unit

function execute_iinc () = {
    let r = Z8(Byte(1));
    let c : bits(32) = sail_sign_extend(Byte(2), 32);
    Name("iinc");
    OpLocal(r);
    OpInt(c);
    LWrite(r, LRead(r) + c)
}

val execute_wide_iinc : unit -> unit

function execute_wide_iinc () = {
    let r = U16(2);
    let c : bits(32) = sail_sign_extend(U16(4), 32);
    Name("iinc_w");
    OpLocal(r);
    OpInt(c);
    LWrite(r, LRead(r) + c)
}

val execute_aload : (string, ArrayKind, bool) -> unit

function execute_aload (name, k, wide) = {
    Name(name);
    let i = Pop32();
    let a = Pop32();
    if wide then Push64(ObjALoadW(k, a, i)) else Push32(ObjALoad(k, a, i))
}

val execute_astore : (string, ArrayKind, bool) -> unit

function execute_astore (name, k, wide) = {
    Name(name);
    if wide then {
        let v = Pop64();
        let i = Pop32();
        let a = Pop32();
        ObjAStoreW(k, a, i, v)
    } else {
        let v = Pop32();
        let i = Pop32();
        let a = Pop32();
        ObjAStore(k, a, i, v)
    }
}

/** The stack instructions on 32-bit slots: `k` 0 pop, 1 pop2, 2 dup, 3 dup_x1, 4 dup_x2, 5 dup2, 6 dup2_x1, 7 dup2_x2, 8 swap. */
val execute_stack : (string, int) -> unit

function execute_stack (name, k) = {
    Name(name);
    match k {
        0 => {
            let _ = Pop32();
            ()
        },
        1 => {
            let _ = Pop32();
            let _ = Pop32();
            ()
        },
        2 => {
            let v1 = Pop32();
            Push32(v1);
            Push32(v1)
        },
        3 => {
            let v1 = Pop32();
            let v2 = Pop32();
            Push32(v1);
            Push32(v2);
            Push32(v1)
        },
        4 => {
            let v1 = Pop32();
            let v2 = Pop32();
            let v3 = Pop32();
            Push32(v1);
            Push32(v3);
            Push32(v2);
            Push32(v1)
        },
        5 => {
            let v1 = Pop32();
            let v2 = Pop32();
            Push32(v2);
            Push32(v1);
            Push32(v2);
            Push32(v1)
        },
        6 => {
            let v1 = Pop32();
            let v2 = Pop32();
            let v3 = Pop32();
            Push32(v2);
            Push32(v1);
            Push32(v3);
            Push32(v2);
            Push32(v1)
        },
        7 => {
            let v1 = Pop32();
            let v2 = Pop32();
            let v3 = Pop32();
            let v4 = Pop32();
            Push32(v2);
            Push32(v1);
            Push32(v4);
            Push32(v3);
            Push32(v2);
            Push32(v1)
        },
        _ => {
            let v1 = Pop32();
            let v2 = Pop32();
            Push32(v1);
            Push32(v2)
        }
    }
}

/** A binary operation `k` (as JavaIntOp numbers them) of kind `t`: 0 int, 1 long, 2 float, 3 double. A long shift takes an int count. */
val execute_binop : (string, int, int) -> unit

function execute_binop (name, t, k) = {
    Name(name);
    match t {
        0 => {
            let y = Pop32();
            let x = Pop32();
            Push32(JavaIntOp(k, x, y))
        },
        1 => {
            if k >= 8 then {
                let y : bits(64) = sail_zero_extend(Pop32(), 64);
                let x = Pop64();
                Push64(JavaLongOp(k, x, y))
            } else {
                let y = Pop64();
                let x = Pop64();
                Push64(JavaLongOp(k, x, y))
            }
        },
        2 => {
            let y = Pop32();
            let x = Pop32();
            Push32(JavaFloatOp(k, x, y))
        },
        _ => {
            let y = Pop64();
            let x = Pop64();
            Push64(JavaDoubleOp(k, x, y))
        }
    }
}

/** Negations and conversions: `k` 0 ineg, 1 lneg, 2 fneg, 3 dneg, 4 i2l, 5 i2f, 6 i2d, 7 l2i, 8 l2f, 9 l2d, 10 f2i, 11 f2l, 12 f2d, 13 d2i, 14 d2l, 15 d2f, 16 i2b, 17 i2c, 18 i2s. */
val execute_unop : (string, int) -> unit

function execute_unop (name, k) = {
    Name(name);
    match k {
        0 => Push32(JavaINeg(Pop32())),
        1 => Push64(JavaLNeg(Pop64())),
        2 => Push32(JavaFNeg(Pop32())),
        3 => Push64(JavaDNeg(Pop64())),
        4 => Push64(JavaI2L(Pop32())),
        5 => Push32(JavaI2F(Pop32())),
        6 => Push64(JavaI2D(Pop32())),
        7 => Push32(JavaL2I(Pop64())),
        8 => Push32(JavaL2F(Pop64())),
        9 => Push64(JavaL2D(Pop64())),
        10 => Push32(JavaF2I(Pop32())),
        11 => Push64(JavaF2L(Pop32())),
        12 => Push64(JavaF2D(Pop32())),
        13 => Push32(JavaD2I(Pop64())),
        14 => Push64(JavaD2L(Pop64())),
        15 => Push32(JavaD2F(Pop64())),
        16 => Push32(JavaI2B(Pop32())),
        17 => Push32(JavaI2C(Pop32())),
        _ => Push32(JavaI2S(Pop32()))
    }
}

/** `k`: 0 lcmp, 1 fcmpl, 2 fcmpg, 3 dcmpl, 4 dcmpg. */
val execute_cmp : (string, int) -> unit

function execute_cmp (name, k) = {
    Name(name);
    match k {
        0 => {
            let y = Pop64();
            let x = Pop64();
            Push32(JavaLCmp(x, y))
        },
        1 => {
            let y = Pop32();
            let x = Pop32();
            Push32(JavaFCmp(x, y, 0xFFFFFFFF))
        },
        2 => {
            let y = Pop32();
            let x = Pop32();
            Push32(JavaFCmp(x, y, 0x00000001))
        },
        3 => {
            let y = Pop64();
            let x = Pop64();
            Push32(JavaDCmp(x, y, 0xFFFFFFFF))
        },
        _ => {
            let y = Pop64();
            let x = Pop64();
            Push32(JavaDCmp(x, y, 0x00000001))
        }
    }
}

val BranchOperand : unit -> bits(32)

function BranchOperand () = {
    let off : bits(32) = sail_sign_extend(U16(1), 32);
    OpTarget(off);
    off
}

/** if<cond>, ifnull and ifnonnull: the test `k` (as JavaTest numbers them) of the popped value against 0. */
val execute_ifz : (string, int) -> unit

function execute_ifz (name, k) = {
    Name(name);
    let off = BranchOperand();
    let v = Pop32();
    if JavaTest(k, v, 0x00000000) then BranchTo(off, BranchType_JMP) else ()
}

/** if_icmp<cond> and if_acmp<cond>: the test `k` of value1 against value2. */
val execute_if : (string, int) -> unit

function execute_if (name, k) = {
    Name(name);
    let off = BranchOperand();
    let y = Pop32();
    let x = Pop32();
    if JavaTest(k, x, y) then BranchTo(off, BranchType_JMP) else ()
}

/** goto (`k` 0) and goto_w (1). */
val execute_goto : (string, int) -> unit

function execute_goto (name, k) = {
    let off : bits(32) = if k == 0 then sail_sign_extend(U16(1), 32) else S32(1);
    Name(name);
    OpTarget(off);
    BranchTo(off, BranchType_JMP)
}

/** jsr (`k` 0), jsr_w (1): subroutines, which CLDC classes cannot hold. */
val execute_jsr : (string, int) -> unit

function execute_jsr (name, k) = {
    let off : bits(32) = if k == 0 then sail_sign_extend(U16(1), 32) else S32(1);
    Name(name);
    OpTarget(off);
    Refuse()
}

val execute_ret : unit -> unit

function execute_ret () = {
    Name("ret");
    OpLocal(Z8(Byte(1)));
    Refuse()
}

val execute_wide_ret : unit -> unit

function execute_wide_ret () = {
    Name("ret_w");
    OpLocal(U16(2));
    Refuse()
}

val execute_tableswitch : unit -> unit

function execute_tableswitch () = {
    let pad = SwitchPad();
    let def = S32(1 + pad);
    let low = S32(5 + pad);
    let high = S32(9 + pad);
    let n = signed(high) - signed(low) + 1;
    Name("tableswitch");
    Len(13 + pad + 4 * n);
    OpTarget(def);
    let key = Pop32();
    Cases(Switch_table, n, key, def)
}

val execute_lookupswitch : unit -> unit

function execute_lookupswitch () = {
    let pad = SwitchPad();
    let def = S32(1 + pad);
    let n = signed(S32(5 + pad));
    Name("lookupswitch");
    Len(9 + pad + 8 * n);
    OpTarget(def);
    let key = Pop32();
    Cases(Switch_lookup, n, key, def)
}

/** Entry `i` of a tableswitch: key low + i. */
val TableCase : bits(16) -> unit

function TableCase (i) = {
    let pad = SwitchPad();
    let key = S32(5 + pad) + sail_zero_extend(i, 32);
    let off = S32(13 + pad + 4 * unsigned(i));
    OpCase(key, off);
    if CaseKey() == key then BranchTo(off, BranchType_JMP) else ()
}

/** Entry `i` of a lookupswitch: a key and offset pair. */
val LookupCase : bits(16) -> unit

function LookupCase (i) = {
    let pad = SwitchPad();
    let key = S32(9 + pad + 8 * unsigned(i));
    let off = S32(13 + pad + 8 * unsigned(i));
    OpCase(key, off);
    if CaseKey() == key then BranchTo(off, BranchType_JMP) else ()
}

/** The returns: `k` 0 void, 1 one slot, 2 two slots. */
val execute_return : (string, int) -> unit

function execute_return (name, k) = {
    Name(name);
    if k == 1 then RES = sail_zero_extend(Pop32(), 64) else if k == 2 then RES = Pop64() else ();
    Return()
}

/** getstatic, putstatic, getfield and putfield. */
val execute_field : (string, bool, bool) -> unit

function execute_field (name, isstatic, put) = {
    let i = U16(1);
    Name(name);
    OpIndex(i);
    Field(isstatic, put, i)
}

/** invokevirtual, invokespecial and invokestatic. */
val execute_invoke : (string, InvokeKind) -> unit

function execute_invoke (name, k) = {
    let i = U16(1);
    Name(name);
    OpIndex(i);
    Invoke(k, i)
}

val execute_invokeinterface : unit -> unit

function execute_invokeinterface () = {
    let i = U16(1);
    Name("invokeinterface");
    OpIndex(i);
    OpCount(Byte(3));
    Len(5);
    Invoke(Invoke_interface, i)
}

val execute_invokedynamic : unit -> unit

function execute_invokedynamic () = {
    Name("invokedynamic");
    OpIndex(U16(1));
    Len(5);
    Refuse()
}

/** new (`k` 0), anewarray (1), checkcast (2) and instanceof (3): an operation on the class at the index. */
val execute_class_op : (string, int) -> unit

function execute_class_op (name, k) = {
    let i = U16(1);
    Name(name);
    OpIndex(i);
    match k {
        0 => Push32(ObjNew(i)),
        1 => Push32(ObjANewArray(i, Pop32())),
        2 => {
            let o = Pop32();
            ObjCheckCast(o, i);
            Push32(o)
        },
        _ => Push32(ObjInstanceOf(Pop32(), i))
    }
}

val execute_newarray : unit -> unit

function execute_newarray () = {
    let t = Byte(1);
    Name("newarray");
    OpType(t);
    Push32(ObjNewArray(t, Pop32()))
}

val execute_multianewarray : unit -> unit

function execute_multianewarray () = {
    let i = U16(1);
    let d = Byte(3);
    Name("multianewarray");
    OpIndex(i);
    OpCount(d);
    ObjMultiNewArray(i, d)
}

/** Object operations on the popped reference: `k` 0 arraylength, 1 athrow, 2 monitorenter, 3 monitorexit. */
val execute_ref_op : (string, int) -> unit

function execute_ref_op (name, k) = {
    Name(name);
    let o = Pop32();
    match k {
        0 => Push32(ObjArrayLength(o)),
        1 => {
            ObjThrow(o);
            Unwind()
        },
        2 => ObjMonitorEnter(o),
        _ => ObjMonitorExit(o)
    }
}

/** The decode of one instruction from its opcode. The opcode wide (0xc4) is not here: its template is the one of the opcode it modifies, in __DecodeJvmWide. */
val __DecodeJvm : bits(8) -> unit

scattered function __DecodeJvm

function clause __DecodeJvm (0x00) = execute_nop()
function clause __DecodeJvm (0x01) = execute_const("aconst_null", 0x00000000)
function clause __DecodeJvm (0x02) = execute_const("iconst_m1", 0xFFFFFFFF)
function clause __DecodeJvm (0x03) = execute_const("iconst_0", 0x00000000)
function clause __DecodeJvm (0x04) = execute_const("iconst_1", 0x00000001)
function clause __DecodeJvm (0x05) = execute_const("iconst_2", 0x00000002)
function clause __DecodeJvm (0x06) = execute_const("iconst_3", 0x00000003)
function clause __DecodeJvm (0x07) = execute_const("iconst_4", 0x00000004)
function clause __DecodeJvm (0x08) = execute_const("iconst_5", 0x00000005)
function clause __DecodeJvm (0x09) = execute_const2("lconst_0", 0x0000000000000000)
function clause __DecodeJvm (0x0A) = execute_const2("lconst_1", 0x0000000000000001)
function clause __DecodeJvm (0x0B) = execute_const("fconst_0", 0x00000000)
function clause __DecodeJvm (0x0C) = execute_const("fconst_1", 0x3F800000)
function clause __DecodeJvm (0x0D) = execute_const("fconst_2", 0x40000000)
function clause __DecodeJvm (0x0E) = execute_const2("dconst_0", 0x0000000000000000)
function clause __DecodeJvm (0x0F) = execute_const2("dconst_1", 0x3FF0000000000000)
function clause __DecodeJvm (0x10) = execute_push("bipush", 0)
function clause __DecodeJvm (0x11) = execute_push("sipush", 1)
function clause __DecodeJvm (0x12) = execute_ldc("ldc", 0)
function clause __DecodeJvm (0x13) = execute_ldc("ldc_w", 1)
function clause __DecodeJvm (0x14) = execute_ldc("ldc2_w", 2)
function clause __DecodeJvm (0x15) = execute_load("iload", false, -1)
function clause __DecodeJvm (0x16) = execute_load("lload", true, -1)
function clause __DecodeJvm (0x17) = execute_load("fload", false, -1)
function clause __DecodeJvm (0x18) = execute_load("dload", true, -1)
function clause __DecodeJvm (0x19) = execute_load("aload", false, -1)
function clause __DecodeJvm (0x1A) = execute_load("iload_0", false, 0)
function clause __DecodeJvm (0x1B) = execute_load("iload_1", false, 1)
function clause __DecodeJvm (0x1C) = execute_load("iload_2", false, 2)
function clause __DecodeJvm (0x1D) = execute_load("iload_3", false, 3)
function clause __DecodeJvm (0x1E) = execute_load("lload_0", true, 0)
function clause __DecodeJvm (0x1F) = execute_load("lload_1", true, 1)
function clause __DecodeJvm (0x20) = execute_load("lload_2", true, 2)
function clause __DecodeJvm (0x21) = execute_load("lload_3", true, 3)
function clause __DecodeJvm (0x22) = execute_load("fload_0", false, 0)
function clause __DecodeJvm (0x23) = execute_load("fload_1", false, 1)
function clause __DecodeJvm (0x24) = execute_load("fload_2", false, 2)
function clause __DecodeJvm (0x25) = execute_load("fload_3", false, 3)
function clause __DecodeJvm (0x26) = execute_load("dload_0", true, 0)
function clause __DecodeJvm (0x27) = execute_load("dload_1", true, 1)
function clause __DecodeJvm (0x28) = execute_load("dload_2", true, 2)
function clause __DecodeJvm (0x29) = execute_load("dload_3", true, 3)
function clause __DecodeJvm (0x2A) = execute_load("aload_0", false, 0)
function clause __DecodeJvm (0x2B) = execute_load("aload_1", false, 1)
function clause __DecodeJvm (0x2C) = execute_load("aload_2", false, 2)
function clause __DecodeJvm (0x2D) = execute_load("aload_3", false, 3)
function clause __DecodeJvm (0x2E) = execute_aload("iaload", Arr_int, false)
function clause __DecodeJvm (0x2F) = execute_aload("laload", Arr_long, true)
function clause __DecodeJvm (0x30) = execute_aload("faload", Arr_float, false)
function clause __DecodeJvm (0x31) = execute_aload("daload", Arr_double, true)
function clause __DecodeJvm (0x32) = execute_aload("aaload", Arr_ref, false)
function clause __DecodeJvm (0x33) = execute_aload("baload", Arr_byte, false)
function clause __DecodeJvm (0x34) = execute_aload("caload", Arr_char, false)
function clause __DecodeJvm (0x35) = execute_aload("saload", Arr_short, false)
function clause __DecodeJvm (0x36) = execute_store("istore", false, -1)
function clause __DecodeJvm (0x37) = execute_store("lstore", true, -1)
function clause __DecodeJvm (0x38) = execute_store("fstore", false, -1)
function clause __DecodeJvm (0x39) = execute_store("dstore", true, -1)
function clause __DecodeJvm (0x3A) = execute_store("astore", false, -1)
function clause __DecodeJvm (0x3B) = execute_store("istore_0", false, 0)
function clause __DecodeJvm (0x3C) = execute_store("istore_1", false, 1)
function clause __DecodeJvm (0x3D) = execute_store("istore_2", false, 2)
function clause __DecodeJvm (0x3E) = execute_store("istore_3", false, 3)
function clause __DecodeJvm (0x3F) = execute_store("lstore_0", true, 0)
function clause __DecodeJvm (0x40) = execute_store("lstore_1", true, 1)
function clause __DecodeJvm (0x41) = execute_store("lstore_2", true, 2)
function clause __DecodeJvm (0x42) = execute_store("lstore_3", true, 3)
function clause __DecodeJvm (0x43) = execute_store("fstore_0", false, 0)
function clause __DecodeJvm (0x44) = execute_store("fstore_1", false, 1)
function clause __DecodeJvm (0x45) = execute_store("fstore_2", false, 2)
function clause __DecodeJvm (0x46) = execute_store("fstore_3", false, 3)
function clause __DecodeJvm (0x47) = execute_store("dstore_0", true, 0)
function clause __DecodeJvm (0x48) = execute_store("dstore_1", true, 1)
function clause __DecodeJvm (0x49) = execute_store("dstore_2", true, 2)
function clause __DecodeJvm (0x4A) = execute_store("dstore_3", true, 3)
function clause __DecodeJvm (0x4B) = execute_store("astore_0", false, 0)
function clause __DecodeJvm (0x4C) = execute_store("astore_1", false, 1)
function clause __DecodeJvm (0x4D) = execute_store("astore_2", false, 2)
function clause __DecodeJvm (0x4E) = execute_store("astore_3", false, 3)
function clause __DecodeJvm (0x4F) = execute_astore("iastore", Arr_int, false)
function clause __DecodeJvm (0x50) = execute_astore("lastore", Arr_long, true)
function clause __DecodeJvm (0x51) = execute_astore("fastore", Arr_float, false)
function clause __DecodeJvm (0x52) = execute_astore("dastore", Arr_double, true)
function clause __DecodeJvm (0x53) = execute_astore("aastore", Arr_ref, false)
function clause __DecodeJvm (0x54) = execute_astore("bastore", Arr_byte, false)
function clause __DecodeJvm (0x55) = execute_astore("castore", Arr_char, false)
function clause __DecodeJvm (0x56) = execute_astore("sastore", Arr_short, false)
function clause __DecodeJvm (0x57) = execute_stack("pop", 0)
function clause __DecodeJvm (0x58) = execute_stack("pop2", 1)
function clause __DecodeJvm (0x59) = execute_stack("dup", 2)
function clause __DecodeJvm (0x5A) = execute_stack("dup_x1", 3)
function clause __DecodeJvm (0x5B) = execute_stack("dup_x2", 4)
function clause __DecodeJvm (0x5C) = execute_stack("dup2", 5)
function clause __DecodeJvm (0x5D) = execute_stack("dup2_x1", 6)
function clause __DecodeJvm (0x5E) = execute_stack("dup2_x2", 7)
function clause __DecodeJvm (0x5F) = execute_stack("swap", 8)
function clause __DecodeJvm (0x60) = execute_binop("iadd", 0, 0)
function clause __DecodeJvm (0x61) = execute_binop("ladd", 1, 0)
function clause __DecodeJvm (0x62) = execute_binop("fadd", 2, 0)
function clause __DecodeJvm (0x63) = execute_binop("dadd", 3, 0)
function clause __DecodeJvm (0x64) = execute_binop("isub", 0, 1)
function clause __DecodeJvm (0x65) = execute_binop("lsub", 1, 1)
function clause __DecodeJvm (0x66) = execute_binop("fsub", 2, 1)
function clause __DecodeJvm (0x67) = execute_binop("dsub", 3, 1)
function clause __DecodeJvm (0x68) = execute_binop("imul", 0, 2)
function clause __DecodeJvm (0x69) = execute_binop("lmul", 1, 2)
function clause __DecodeJvm (0x6A) = execute_binop("fmul", 2, 2)
function clause __DecodeJvm (0x6B) = execute_binop("dmul", 3, 2)
function clause __DecodeJvm (0x6C) = execute_binop("idiv", 0, 3)
function clause __DecodeJvm (0x6D) = execute_binop("ldiv", 1, 3)
function clause __DecodeJvm (0x6E) = execute_binop("fdiv", 2, 3)
function clause __DecodeJvm (0x6F) = execute_binop("ddiv", 3, 3)
function clause __DecodeJvm (0x70) = execute_binop("irem", 0, 4)
function clause __DecodeJvm (0x71) = execute_binop("lrem", 1, 4)
function clause __DecodeJvm (0x72) = execute_binop("frem", 2, 4)
function clause __DecodeJvm (0x73) = execute_binop("drem", 3, 4)
function clause __DecodeJvm (0x74) = execute_unop("ineg", 0)
function clause __DecodeJvm (0x75) = execute_unop("lneg", 1)
function clause __DecodeJvm (0x76) = execute_unop("fneg", 2)
function clause __DecodeJvm (0x77) = execute_unop("dneg", 3)
function clause __DecodeJvm (0x78) = execute_binop("ishl", 0, 8)
function clause __DecodeJvm (0x79) = execute_binop("lshl", 1, 8)
function clause __DecodeJvm (0x7A) = execute_binop("ishr", 0, 9)
function clause __DecodeJvm (0x7B) = execute_binop("lshr", 1, 9)
function clause __DecodeJvm (0x7C) = execute_binop("iushr", 0, 10)
function clause __DecodeJvm (0x7D) = execute_binop("lushr", 1, 10)
function clause __DecodeJvm (0x7E) = execute_binop("iand", 0, 5)
function clause __DecodeJvm (0x7F) = execute_binop("land", 1, 5)
function clause __DecodeJvm (0x80) = execute_binop("ior", 0, 6)
function clause __DecodeJvm (0x81) = execute_binop("lor", 1, 6)
function clause __DecodeJvm (0x82) = execute_binop("ixor", 0, 7)
function clause __DecodeJvm (0x83) = execute_binop("lxor", 1, 7)
function clause __DecodeJvm (0x84) = execute_iinc()
function clause __DecodeJvm (0x85) = execute_unop("i2l", 4)
function clause __DecodeJvm (0x86) = execute_unop("i2f", 5)
function clause __DecodeJvm (0x87) = execute_unop("i2d", 6)
function clause __DecodeJvm (0x88) = execute_unop("l2i", 7)
function clause __DecodeJvm (0x89) = execute_unop("l2f", 8)
function clause __DecodeJvm (0x8A) = execute_unop("l2d", 9)
function clause __DecodeJvm (0x8B) = execute_unop("f2i", 10)
function clause __DecodeJvm (0x8C) = execute_unop("f2l", 11)
function clause __DecodeJvm (0x8D) = execute_unop("f2d", 12)
function clause __DecodeJvm (0x8E) = execute_unop("d2i", 13)
function clause __DecodeJvm (0x8F) = execute_unop("d2l", 14)
function clause __DecodeJvm (0x90) = execute_unop("d2f", 15)
function clause __DecodeJvm (0x91) = execute_unop("i2b", 16)
function clause __DecodeJvm (0x92) = execute_unop("i2c", 17)
function clause __DecodeJvm (0x93) = execute_unop("i2s", 18)
function clause __DecodeJvm (0x94) = execute_cmp("lcmp", 0)
function clause __DecodeJvm (0x95) = execute_cmp("fcmpl", 1)
function clause __DecodeJvm (0x96) = execute_cmp("fcmpg", 2)
function clause __DecodeJvm (0x97) = execute_cmp("dcmpl", 3)
function clause __DecodeJvm (0x98) = execute_cmp("dcmpg", 4)
function clause __DecodeJvm (0x99) = execute_ifz("ifeq", 0)
function clause __DecodeJvm (0x9A) = execute_ifz("ifne", 1)
function clause __DecodeJvm (0x9B) = execute_ifz("iflt", 2)
function clause __DecodeJvm (0x9C) = execute_ifz("ifge", 3)
function clause __DecodeJvm (0x9D) = execute_ifz("ifgt", 4)
function clause __DecodeJvm (0x9E) = execute_ifz("ifle", 5)
function clause __DecodeJvm (0x9F) = execute_if("if_icmpeq", 0)
function clause __DecodeJvm (0xA0) = execute_if("if_icmpne", 1)
function clause __DecodeJvm (0xA1) = execute_if("if_icmplt", 2)
function clause __DecodeJvm (0xA2) = execute_if("if_icmpge", 3)
function clause __DecodeJvm (0xA3) = execute_if("if_icmpgt", 4)
function clause __DecodeJvm (0xA4) = execute_if("if_icmple", 5)
function clause __DecodeJvm (0xA5) = execute_if("if_acmpeq", 0)
function clause __DecodeJvm (0xA6) = execute_if("if_acmpne", 1)
function clause __DecodeJvm (0xA7) = execute_goto("goto", 0)
function clause __DecodeJvm (0xA8) = execute_jsr("jsr", 0)
function clause __DecodeJvm (0xA9) = execute_ret()
function clause __DecodeJvm (0xAA) = execute_tableswitch()
function clause __DecodeJvm (0xAB) = execute_lookupswitch()
function clause __DecodeJvm (0xAC) = execute_return("ireturn", 1)
function clause __DecodeJvm (0xAD) = execute_return("lreturn", 2)
function clause __DecodeJvm (0xAE) = execute_return("freturn", 1)
function clause __DecodeJvm (0xAF) = execute_return("dreturn", 2)
function clause __DecodeJvm (0xB0) = execute_return("areturn", 1)
function clause __DecodeJvm (0xB1) = execute_return("return", 0)
function clause __DecodeJvm (0xB2) = execute_field("getstatic", true, false)
function clause __DecodeJvm (0xB3) = execute_field("putstatic", true, true)
function clause __DecodeJvm (0xB4) = execute_field("getfield", false, false)
function clause __DecodeJvm (0xB5) = execute_field("putfield", false, true)
function clause __DecodeJvm (0xB6) = execute_invoke("invokevirtual", Invoke_virtual)
function clause __DecodeJvm (0xB7) = execute_invoke("invokespecial", Invoke_special)
function clause __DecodeJvm (0xB8) = execute_invoke("invokestatic", Invoke_static)
function clause __DecodeJvm (0xB9) = execute_invokeinterface()
function clause __DecodeJvm (0xBA) = execute_invokedynamic()
function clause __DecodeJvm (0xBB) = execute_class_op("new", 0)
function clause __DecodeJvm (0xBC) = execute_newarray()
function clause __DecodeJvm (0xBD) = execute_class_op("anewarray", 1)
function clause __DecodeJvm (0xBE) = execute_ref_op("arraylength", 0)
function clause __DecodeJvm (0xBF) = execute_ref_op("athrow", 1)
function clause __DecodeJvm (0xC0) = execute_class_op("checkcast", 2)
function clause __DecodeJvm (0xC1) = execute_class_op("instanceof", 3)
function clause __DecodeJvm (0xC2) = execute_ref_op("monitorenter", 2)
function clause __DecodeJvm (0xC3) = execute_ref_op("monitorexit", 3)
function clause __DecodeJvm (0xC5) = execute_multianewarray()
function clause __DecodeJvm (0xC6) = execute_ifz("ifnull", 0)
function clause __DecodeJvm (0xC7) = execute_ifz("ifnonnull", 1)
function clause __DecodeJvm (0xC8) = execute_goto("goto_w", 1)
function clause __DecodeJvm (0xC9) = execute_jsr("jsr_w", 1)

/** The decode of a wide instruction (byte 0 is 0xc4) from the opcode it modifies (byte 1). */
val __DecodeJvmWide : bits(8) -> unit

scattered function __DecodeJvmWide

function clause __DecodeJvmWide (0x15) = execute_wide_load("iload_w", false)
function clause __DecodeJvmWide (0x16) = execute_wide_load("lload_w", true)
function clause __DecodeJvmWide (0x17) = execute_wide_load("fload_w", false)
function clause __DecodeJvmWide (0x18) = execute_wide_load("dload_w", true)
function clause __DecodeJvmWide (0x19) = execute_wide_load("aload_w", false)
function clause __DecodeJvmWide (0x36) = execute_wide_store("istore_w", false)
function clause __DecodeJvmWide (0x37) = execute_wide_store("lstore_w", true)
function clause __DecodeJvmWide (0x38) = execute_wide_store("fstore_w", false)
function clause __DecodeJvmWide (0x39) = execute_wide_store("dstore_w", true)
function clause __DecodeJvmWide (0x3A) = execute_wide_store("astore_w", false)
function clause __DecodeJvmWide (0x84) = execute_wide_iinc()
function clause __DecodeJvmWide (0xA9) = execute_wide_ret()

/** The decode of entry `i` of a tableswitch. */
val __JvmTableCase : bits(16) -> unit

scattered function __JvmTableCase

function clause __JvmTableCase (0b0 @ i : bits(15)) = TableCase(0b0 @ i)
function clause __JvmTableCase (0b1 @ i : bits(15)) = TableCase(0b1 @ i)

/** The decode of entry `i` of a lookupswitch. */
val __JvmLookupCase : bits(16) -> unit

scattered function __JvmLookupCase

function clause __JvmLookupCase (0b0 @ i : bits(15)) = LookupCase(0b0 @ i)
function clause __JvmLookupCase (0b1 @ i : bits(15)) = LookupCase(0b1 @ i)
