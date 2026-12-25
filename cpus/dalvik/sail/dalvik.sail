/*!
The Dalvik bytecode of Android's DEX files: the decode of every instruction
format and of the three payload pseudo-instructions, and the semantics of the
register machine. Part of relift, MIT licensed; our own work, written from
the format and bytecode pages of the Android Open Source Project
(https://source.android.com/docs/core/runtime/instruction-formats and
https://source.android.com/docs/core/runtime/dalvik-bytecode, retrieved
2026-12-24).

A template's word is the first code unit of the instruction: the opcode in
bits 7 to 0 and the A/B or AA fields above it. Word(i) is code unit i of the
instruction and CodeAt(off, i) code unit i after the signed offset off (in
code units) from the instruction; both are known at lift time.

The registers of the method's frame are 32-bit; a wide value is the pair
(vN, vN+1) with the low half in vN. VRead and VWrite reach them by number,
which is always a lift-time value. RES is the result register that
move-result reads and that invokes and returns write.

The decode of each instruction names it (Name) and lists its operands in the
order dexdump prints them (OpReg, OpLit, OpTarget, OpIndex, OpRange), then
runs its semantics. Everything that touches the object model is a call of a
runtime primitive named after the runtime function (rl_j_* or rl_dvk_*)
with the decoded operands; the runtime of the Android guest implements them.

The Java arithmetic (integer and float operations, comparisons, conversions,
and their cut line) is java.sail, which the JVM model loads too; this file
holds what is Dalvik's own: the register frame, the formats, the payloads
and the switches. Runtime primitives that any Java bytecode needs are named
rl_j_*; those of Dalvik's own glue are rl_dvk_*.
*/

default Order dec

$include <prelude.sail>

$include "java.sail"

register RES : bits(64)

enum BranchType = {BranchType_JMP}

enum IndexKind = {Index_string, Index_type, Index_field, Index_method, Index_proto, Index_site, Index_handle, Index_vtable, Index_offset, Index_inline}

enum SwitchKind = {Switch_packed, Switch_sparse}

/** Code unit `i` of the instruction. */
val Word : int -> bits(16)

/** Code unit `i` after the signed offset `off` from the instruction. */
val CodeAt : (bits(32), int) -> bits(16)

/** Frame register `r`. */
val VRead : bits(16) -> bits(32)

/** Writes frame register `r`. */
val VWrite : (bits(16), bits(32)) -> unit

/** The instruction's name as dexdump prints it. */
val Name : string -> unit

/** A register operand. */
val OpReg : bits(16) -> unit

/** A literal operand, sign-extended to 64 bits. */
val OpLit : bits(64) -> unit

/** A branch or payload offset in code units. */
val OpTarget : bits(32) -> unit

/** A constant-pool index operand. */
val OpIndex : (IndexKind, bits(32)) -> unit

/** A register range operand: the first register and the count. */
val OpRange : (bits(16), bits(16)) -> unit

/** The length in code units of a payload. */
val Units : int -> unit

/** The instruction is payload data, never executed. */
val NotCode : unit -> unit

/** A branch to the signed offset `off` in code units. */
val BranchTo : (bits(32), BranchType) -> unit

/** A switch: its kind, the payload offset, its entry count and the register tested. */
val Cases : (SwitchKind, bits(32), bits(16), bits(16)) -> unit

/** In a switch case: the register the switch tests. */
val CaseReg : unit -> bits(16)

/** In a switch case: code unit `i` of the payload. */
val CaseWord : int -> bits(16)

/** The method returns. */
val Return : unit -> unit

/** The instruction throws the exception the runtime holds. */
val Unwind : unit -> unit

val rl_dvk_const_string : (bits(16), bits(32)) -> unit

val rl_dvk_const_class : (bits(16), bits(32)) -> unit

val rl_dvk_const_method_handle : (bits(16), bits(32)) -> unit

val rl_dvk_const_method_type : (bits(16), bits(32)) -> unit

val rl_dvk_move_exception : bits(16) -> unit

val rl_j_monitor_enter : bits(16) -> unit

val rl_j_monitor_exit : bits(16) -> unit

val rl_j_checkcast : (bits(16), bits(32)) -> unit

val rl_j_instanceof : (bits(16), bits(16), bits(32)) -> unit

val rl_dvk_array_length : (bits(16), bits(16)) -> unit

val rl_j_new : (bits(16), bits(32)) -> unit

val rl_j_array_new : (bits(16), bits(16), bits(32)) -> unit

val rl_dvk_filled_new_array : (bits(32), bits(16), bits(16), bits(16), bits(16), bits(16), bits(16)) -> unit

val rl_dvk_filled_new_array_range : (bits(32), bits(16), bits(16)) -> unit

val rl_dvk_fill_array_data : (bits(16), bits(32)) -> unit

val rl_j_throw : bits(16) -> unit

val rl_dvk_aget : (bits(8), bits(16), bits(16), bits(16)) -> unit

val rl_dvk_aput : (bits(8), bits(16), bits(16), bits(16)) -> unit

val rl_dvk_iget : (bits(8), bits(16), bits(16), bits(32)) -> unit

val rl_dvk_iput : (bits(8), bits(16), bits(16), bits(32)) -> unit

val rl_dvk_sget : (bits(8), bits(16), bits(32)) -> unit

val rl_dvk_sput : (bits(8), bits(16), bits(32)) -> unit

val rl_dvk_invoke : (bits(8), bits(32), bits(16), bits(16), bits(16), bits(16), bits(16), bits(16)) -> unit

val rl_dvk_invoke_range : (bits(8), bits(32), bits(16), bits(16)) -> unit

val rl_dvk_invoke_polymorphic : (bits(32), bits(32), bits(16), bits(16), bits(16), bits(16), bits(16), bits(16)) -> unit

val rl_dvk_invoke_polymorphic_range : (bits(32), bits(32), bits(16), bits(16)) -> unit

val rl_dvk_invoke_custom : (bits(32), bits(16), bits(16), bits(16), bits(16), bits(16), bits(16)) -> unit

val rl_dvk_invoke_custom_range : (bits(32), bits(16), bits(16)) -> unit

val Z4 : bits(4) -> bits(16)

function Z4 (x) = sail_zero_extend(x, 16)

val Z8 : bits(8) -> bits(16)

function Z8 (x) = sail_zero_extend(x, 16)

val Word32 : int -> bits(32)

function Word32 (i) = Word(i + 1) @ Word(i)

/** The wide register pair at `r`. */
val VReadW : bits(16) -> bits(64)

function VReadW (r) = VRead(r + 0x0001) @ VRead(r)

val VWriteW : (bits(16), bits(64)) -> unit

function VWriteW (r, v) = {
    VWrite(r, v[31 .. 0]);
    VWrite(r + 0x0001, v[63 .. 32])
}

val Reg2 : (bits(16), bits(16)) -> unit

function Reg2 (a, b) = {
    OpReg(a);
    OpReg(b)
}

val Reg3 : (bits(16), bits(16), bits(16)) -> unit

function Reg3 (a, b, c) = {
    OpReg(a);
    OpReg(b);
    OpReg(c)
}

/** Format 35c (and 35ms, 35mi, 45cc): the argument registers. */
val ArgRegs : (bits(4), bits(4)) -> (bits(16), bits(16), bits(16), bits(16), bits(16))

function ArgRegs (n, g) = {
    let w = Word(2);
    let c = Z4(w[3 .. 0]);
    let d = Z4(w[7 .. 4]);
    let e = Z4(w[11 .. 8]);
    let f = Z4(w[15 .. 12]);
    let gg = Z4(g);
    let k = unsigned(n);
    if k > 0 then OpReg(c) else ();
    if k > 1 then OpReg(d) else ();
    if k > 2 then OpReg(e) else ();
    if k > 3 then OpReg(f) else ();
    if k > 4 then OpReg(gg) else ();
    (c, d, e, f, gg)
}

/** Format 3rc (and 3rms, 3rmi, 4rcc): the register range. */
val ArgRange : bits(8) -> bits(16)

function ArgRange (n) = {
    let first = Word(2);
    OpRange(first, Z8(n));
    first
}

/** Binary operation `k` of kind `t` (0 int, 1 long, 2 float, 3 double) on registers: `vA = vB op vC`. */
val BinRegs : (int, int, bits(16), bits(16), bits(16)) -> unit

function BinRegs (t, k, a, b, c) = match t {
    0 => VWrite(a, JavaIntOp(k, VRead(b), VRead(c))),
    1 => {
        let x = VReadW(b);
        let y : bits(64) = if k >= 8 then sail_zero_extend(VRead(c), 64) else VReadW(c);
        VWriteW(a, JavaLongOp(k, x, y))
    },
    2 => VWrite(a, JavaFloatOp(k, VRead(b), VRead(c))),
    _ => VWriteW(a, JavaDoubleOp(k, VReadW(b), VReadW(c)))
}

/** Format 23x: `op vAA, vBB, vCC`. */
val execute_binop : (string, int, int, bits(8)) -> unit

function execute_binop (name, t, k, aa) = {
    let w = Word(1);
    let a = Z8(aa);
    let b = Z8(w[7 .. 0]);
    let c = Z8(w[15 .. 8]);
    Name(name);
    Reg3(a, b, c);
    BinRegs(t, k, a, b, c)
}

/** Format 12x: `op/2addr vA, vB`. */
val execute_binop2 : (string, int, int, bits(4), bits(4)) -> unit

function execute_binop2 (name, t, k, b, a) = {
    let a = Z4(a);
    let b = Z4(b);
    Name(name);
    Reg2(a, b);
    BinRegs(t, k, a, a, b)
}

/** Format 22s: `op/lit16 vA, vB, #+CCCC`. */
val execute_lit16 : (string, int, bits(4), bits(4)) -> unit

function execute_lit16 (name, k, b, a) = {
    let a = Z4(a);
    let b = Z4(b);
    let lit : bits(32) = sail_sign_extend(Word(1), 32);
    Name(name);
    Reg2(a, b);
    OpLit(sail_sign_extend(lit, 64));
    VWrite(a, JavaIntOp(k, VRead(b), lit))
}

/** Format 22b: `op/lit8 vAA, vBB, #+CC`. */
val execute_lit8 : (string, int, bits(8)) -> unit

function execute_lit8 (name, k, aa) = {
    let w = Word(1);
    let a = Z8(aa);
    let b = Z8(w[7 .. 0]);
    let lit : bits(32) = sail_sign_extend(w[15 .. 8], 32);
    Name(name);
    Reg2(a, b);
    OpLit(sail_sign_extend(lit, 64));
    VWrite(a, JavaIntOp(k, VRead(b), lit))
}

/** Format 12x unary operations: `k` names the operation in opcode order from neg-int (0x7b). */
val execute_unop : (string, int, bits(4), bits(4)) -> unit

function execute_unop (name, k, b, a) = {
    let a = Z4(a);
    let b = Z4(b);
    Name(name);
    Reg2(a, b);
    match k {
        0 => VWrite(a, JavaINeg(VRead(b))),
        1 => VWrite(a, not_vec(VRead(b))),
        2 => VWriteW(a, JavaLNeg(VReadW(b))),
        3 => VWriteW(a, not_vec(VReadW(b))),
        4 => VWrite(a, JavaFNeg(VRead(b))),
        5 => VWriteW(a, JavaDNeg(VReadW(b))),
        6 => VWriteW(a, JavaI2L(VRead(b))),
        7 => VWrite(a, JavaI2F(VRead(b))),
        8 => VWriteW(a, JavaI2D(VRead(b))),
        9 => VWrite(a, JavaL2I(VReadW(b))),
        10 => VWrite(a, JavaL2F(VReadW(b))),
        11 => VWriteW(a, JavaL2D(VReadW(b))),
        12 => VWrite(a, JavaF2I(VRead(b))),
        13 => VWriteW(a, JavaF2L(VRead(b))),
        14 => VWriteW(a, JavaF2D(VRead(b))),
        15 => VWrite(a, JavaD2I(VReadW(b))),
        16 => VWriteW(a, JavaD2L(VReadW(b))),
        17 => VWrite(a, JavaD2F(VReadW(b))),
        18 => VWrite(a, JavaI2B(VRead(b))),
        19 => VWrite(a, JavaI2C(VRead(b))),
        _ => VWrite(a, JavaI2S(VRead(b)))
    }
}

/** `k`: 0 cmpl-float, 1 cmpg-float, 2 cmpl-double, 3 cmpg-double, 4 cmp-long. */
val execute_cmp : (string, int, bits(8)) -> unit

function execute_cmp (name, k, aa) = {
    let w = Word(1);
    let a = Z8(aa);
    let b = Z8(w[7 .. 0]);
    let c = Z8(w[15 .. 8]);
    Name(name);
    Reg3(a, b, c);
    match k {
        0 => VWrite(a, JavaFCmp(VRead(b), VRead(c), 0xFFFFFFFF)),
        1 => VWrite(a, JavaFCmp(VRead(b), VRead(c), 0x00000001)),
        2 => VWrite(a, JavaDCmp(VReadW(b), VReadW(c), 0xFFFFFFFF)),
        3 => VWrite(a, JavaDCmp(VReadW(b), VReadW(c), 0x00000001)),
        _ => VWrite(a, JavaLCmp(VReadW(b), VReadW(c)))
    }
}

/** Format 22t: `if-test vA, vB, +CCCC`. */
val execute_if : (string, int, bits(4), bits(4)) -> unit

function execute_if (name, k, b, a) = {
    let a = Z4(a);
    let b = Z4(b);
    let off : bits(32) = sail_sign_extend(Word(1), 32);
    Name(name);
    Reg2(a, b);
    OpTarget(off);
    if JavaTest(k, VRead(a), VRead(b)) then BranchTo(off, BranchType_JMP) else ()
}

/** Format 21t: `if-testz vAA, +BBBB`. */
val execute_ifz : (string, int, bits(8)) -> unit

function execute_ifz (name, k, aa) = {
    let a = Z8(aa);
    let off : bits(32) = sail_sign_extend(Word(1), 32);
    Name(name);
    OpReg(a);
    OpTarget(off);
    if JavaTest(k, VRead(a), 0x00000000) then BranchTo(off, BranchType_JMP) else ()
}

/** `k`: 0 move, 1 move-wide, 2 move-object; `f`: 0 format 12x, 1 format 22x, 2 format 32x. */
val execute_move : (string, int, int, bits(8)) -> unit

function execute_move (name, k, f, aa) = {
    let (a, b) : (bits(16), bits(16)) = match f {
        0 => (Z4(aa[3 .. 0]), Z4(aa[7 .. 4])),
        1 => (Z8(aa), Word(1)),
        _ => (Word(1), Word(2))
    };
    Name(name);
    Reg2(a, b);
    if k == 1 then VWriteW(a, VReadW(b)) else VWrite(a, VRead(b))
}

/** Format 11x: move-result (`k` 0), move-result-wide (1) and move-result-object (2). */
val execute_move_result : (string, int, bits(8)) -> unit

function execute_move_result (name, k, aa) = {
    let a = Z8(aa);
    Name(name);
    OpReg(a);
    if k == 1 then VWriteW(a, RES) else VWrite(a, RES[31 .. 0])
}

val execute_return_void : unit -> unit

function execute_return_void () = {
    Name("return-void");
    Return()
}

/** Format 11x: return (`k` 0), return-wide (1) and return-object (2). */
val execute_return : (string, int, bits(8)) -> unit

function execute_return (name, k, aa) = {
    let a = Z8(aa);
    Name(name);
    OpReg(a);
    if k == 1 then RES = VReadW(a) else RES = sail_zero_extend(VRead(a), 64);
    Return()
}

/** The const family: `f` is the format and the placement of the literal. */
val execute_const : (string, int, bits(8)) -> unit

function execute_const (name, f, aa) = {
    let a = Z8(aa);
    Name(name);
    match f {
        0 => {
            let a = Z4(aa[3 .. 0]);
            let v : bits(32) = sail_sign_extend(aa[7 .. 4], 32);
            OpReg(a);
            OpLit(sail_sign_extend(v, 64));
            VWrite(a, v)
        },
        1 => {
            let v : bits(32) = sail_sign_extend(Word(1), 32);
            OpReg(a);
            OpLit(sail_sign_extend(v, 64));
            VWrite(a, v)
        },
        2 => {
            let v = Word32(1);
            OpReg(a);
            OpLit(sail_sign_extend(v, 64));
            VWrite(a, v)
        },
        3 => {
            let v : bits(32) = Word(1) @ 0x0000;
            OpReg(a);
            OpLit(sail_sign_extend(v, 64));
            VWrite(a, v)
        },
        4 => {
            let v : bits(64) = sail_sign_extend(Word(1), 64);
            OpReg(a);
            OpLit(v);
            VWriteW(a, v)
        },
        5 => {
            let v : bits(64) = sail_sign_extend(Word32(1), 64);
            OpReg(a);
            OpLit(v);
            VWriteW(a, v)
        },
        6 => {
            let v : bits(64) = Word(4) @ Word(3) @ Word(2) @ Word(1);
            OpReg(a);
            OpLit(v);
            VWriteW(a, v)
        },
        _ => {
            let v : bits(64) = Word(1) @ 0x000000000000;
            OpReg(a);
            OpLit(v);
            VWriteW(a, v)
        }
    }
}

/** goto (`f` 0, format 10t), goto/16 (1, 20t) and goto/32 (2, 30t). */
val execute_goto : (string, int, bits(8)) -> unit

function execute_goto (name, f, aa) = {
    let off : bits(32) = match f {
        0 => sail_sign_extend(aa, 32),
        1 => sail_sign_extend(Word(1), 32),
        _ => Word32(1)
    };
    Name(name);
    OpTarget(off);
    BranchTo(off, BranchType_JMP)
}

/** Format 31t: packed-switch and sparse-switch. */
val execute_switch : (string, SwitchKind, bits(8)) -> unit

function execute_switch (name, k, aa) = {
    let a = Z8(aa);
    let off = Word32(1);
    Name(name);
    OpReg(a);
    OpTarget(off);
    Cases(k, off, CodeAt(off, 1), a)
}

/** Entry `i` of a packed-switch payload: key first_key + i. */
val PackedCase : bits(16) -> unit

function PackedCase (i) = {
    let n = unsigned(i);
    let first : bits(32) = CaseWord(3) @ CaseWord(2);
    let target : bits(32) = CaseWord(5 + 2 * n) @ CaseWord(4 + 2 * n);
    if VRead(CaseReg()) == first + sail_zero_extend(i, 32) then BranchTo(target, BranchType_JMP) else ()
}

/** Entry `i` of a sparse-switch payload of `size` entries: keys, then targets. */
val SparseCase : bits(16) -> unit

function SparseCase (i) = {
    let n = unsigned(i);
    let size = unsigned(CaseWord(1));
    let key : bits(32) = CaseWord(3 + 2 * n) @ CaseWord(2 + 2 * n);
    let target : bits(32) = CaseWord(3 + 2 * size + 2 * n) @ CaseWord(2 + 2 * size + 2 * n);
    if VRead(CaseReg()) == key then BranchTo(target, BranchType_JMP) else ()
}

val execute_nop : unit -> unit

function execute_nop () = Name("nop")

/** The payloads: `k` 1 packed-switch, 2 sparse-switch, 3 fill-array-data. */
val execute_payload : int -> unit

function execute_payload (k) = {
    match k {
        1 => {
            Name("packed-switch-data");
            Units(4 + 2 * unsigned(Word(1)))
        },
        2 => {
            Name("sparse-switch-data");
            Units(2 + 4 * unsigned(Word(1)))
        },
        _ => {
            Name("array-data");
            Units(4 + tdiv_int(unsigned(Word32(2)) * unsigned(Word(1)) + 1, 2))
        }
    };
    NotCode()
}

/** Format 21c with a register and an index of kind `ik`; `k` picks the primitive. */
val execute_21c : (string, int, IndexKind, bits(8)) -> unit

function execute_21c (name, k, ik, aa) = {
    let a = Z8(aa);
    let idx = sail_zero_extend(Word(1), 32);
    Name(name);
    OpReg(a);
    OpIndex(ik, idx);
    match k {
        0 => rl_dvk_const_string(a, idx),
        1 => rl_dvk_const_class(a, idx),
        2 => rl_j_checkcast(a, idx),
        3 => rl_j_new(a, idx),
        4 => rl_dvk_const_method_handle(a, idx),
        _ => rl_dvk_const_method_type(a, idx)
    }
}

/** Format 31c: const-string/jumbo. */
val execute_const_string_jumbo : bits(8) -> unit

function execute_const_string_jumbo (aa) = {
    let a = Z8(aa);
    let idx = Word32(1);
    Name("const-string/jumbo");
    OpReg(a);
    OpIndex(Index_string, idx);
    rl_dvk_const_string(a, idx)
}

/** Format 11x object operations: 0 move-exception, 1 monitor-enter, 2 monitor-exit, 3 throw. */
val execute_11x : (string, int, bits(8)) -> unit

function execute_11x (name, k, aa) = {
    let a = Z8(aa);
    Name(name);
    OpReg(a);
    match k {
        0 => rl_dvk_move_exception(a),
        1 => rl_j_monitor_enter(a),
        2 => rl_j_monitor_exit(a),
        _ => {
            rl_j_throw(a);
            Unwind()
        }
    }
}

val execute_array_length : (bits(4), bits(4)) -> unit

function execute_array_length (b, a) = {
    let a = Z4(a);
    let b = Z4(b);
    Name("array-length");
    Reg2(a, b);
    rl_dvk_array_length(a, b)
}

/** Format 22c: 0 instance-of, 1 new-array, 2 iget*, 3 iput*; `v` is the variant of iget and iput. */
val execute_22c : (string, int, bits(8), bits(4), bits(4)) -> unit

function execute_22c (name, k, v, b, a) = {
    let a = Z4(a);
    let b = Z4(b);
    let idx = sail_zero_extend(Word(1), 32);
    Name(name);
    Reg2(a, b);
    match k {
        0 => {
            OpIndex(Index_type, idx);
            rl_j_instanceof(a, b, idx)
        },
        1 => {
            OpIndex(Index_type, idx);
            rl_j_array_new(a, b, idx)
        },
        2 => {
            OpIndex(Index_field, idx);
            rl_dvk_iget(v, a, b, idx)
        },
        _ => {
            OpIndex(Index_field, idx);
            rl_dvk_iput(v, a, b, idx)
        }
    }
}

/** Format 21c static field access: sget* (`put` false) and sput*. */
val execute_sfield : (string, bool, bits(8), bits(8)) -> unit

function execute_sfield (name, put, v, aa) = {
    let a = Z8(aa);
    let idx = sail_zero_extend(Word(1), 32);
    Name(name);
    OpReg(a);
    OpIndex(Index_field, idx);
    if put then rl_dvk_sput(v, a, idx) else rl_dvk_sget(v, a, idx)
}

/** Format 23x array access: aget* (`put` false) and aput*. */
val execute_array : (string, bool, bits(8), bits(8)) -> unit

function execute_array (name, put, v, aa) = {
    let w = Word(1);
    let a = Z8(aa);
    let b = Z8(w[7 .. 0]);
    let c = Z8(w[15 .. 8]);
    Name(name);
    Reg3(a, b, c);
    if put then rl_dvk_aput(v, a, b, c) else rl_dvk_aget(v, a, b, c)
}

/** Format 35c invokes; `k` 0 virtual, 1 super, 2 direct, 3 static, 4 interface. */
val execute_invoke : (string, bits(8), bits(4), bits(4)) -> unit

function execute_invoke (name, k, n, g) = {
    let idx = sail_zero_extend(Word(1), 32);
    Name(name);
    let (c, d, e, f, gg) = ArgRegs(n, g);
    OpIndex(Index_method, idx);
    rl_dvk_invoke(k, idx, Z4(n), c, d, e, f, gg)
}

/** Format 3rc invokes. */
val execute_invoke_range : (string, bits(8), bits(8)) -> unit

function execute_invoke_range (name, k, n) = {
    let idx = sail_zero_extend(Word(1), 32);
    Name(name);
    let first = ArgRange(n);
    OpIndex(Index_method, idx);
    rl_dvk_invoke_range(k, idx, Z8(n), first)
}

val execute_filled_new_array : (bits(4), bits(4)) -> unit

function execute_filled_new_array (n, g) = {
    let idx = sail_zero_extend(Word(1), 32);
    Name("filled-new-array");
    let (c, d, e, f, gg) = ArgRegs(n, g);
    OpIndex(Index_type, idx);
    rl_dvk_filled_new_array(idx, Z4(n), c, d, e, f, gg)
}

val execute_filled_new_array_range : bits(8) -> unit

function execute_filled_new_array_range (n) = {
    let idx = sail_zero_extend(Word(1), 32);
    Name("filled-new-array/range");
    let first = ArgRange(n);
    OpIndex(Index_type, idx);
    rl_dvk_filled_new_array_range(idx, Z8(n), first)
}

val execute_fill_array_data : bits(8) -> unit

function execute_fill_array_data (aa) = {
    let a = Z8(aa);
    let off = Word32(1);
    Name("fill-array-data");
    OpReg(a);
    OpTarget(off);
    rl_dvk_fill_array_data(a, off)
}

/** Format 45cc: invoke-polymorphic. */
val execute_invoke_polymorphic : (bits(4), bits(4)) -> unit

function execute_invoke_polymorphic (n, g) = {
    let idx = sail_zero_extend(Word(1), 32);
    let proto = sail_zero_extend(Word(3), 32);
    Name("invoke-polymorphic");
    let (c, d, e, f, gg) = ArgRegs(n, g);
    OpIndex(Index_method, idx);
    OpIndex(Index_proto, proto);
    rl_dvk_invoke_polymorphic(idx, proto, Z4(n), c, d, e, f, gg)
}

/** Format 4rcc: invoke-polymorphic/range. */
val execute_invoke_polymorphic_range : bits(8) -> unit

function execute_invoke_polymorphic_range (n) = {
    let idx = sail_zero_extend(Word(1), 32);
    let proto = sail_zero_extend(Word(3), 32);
    Name("invoke-polymorphic/range");
    let first = ArgRange(n);
    OpIndex(Index_method, idx);
    OpIndex(Index_proto, proto);
    rl_dvk_invoke_polymorphic_range(idx, proto, Z8(n), first)
}

val execute_invoke_custom : (bits(4), bits(4)) -> unit

function execute_invoke_custom (n, g) = {
    let idx = sail_zero_extend(Word(1), 32);
    Name("invoke-custom");
    let (c, d, e, f, gg) = ArgRegs(n, g);
    OpIndex(Index_site, idx);
    rl_dvk_invoke_custom(idx, Z4(n), c, d, e, f, gg)
}

val execute_invoke_custom_range : bits(8) -> unit

function execute_invoke_custom_range (n) = {
    let idx = sail_zero_extend(Word(1), 32);
    Name("invoke-custom/range");
    let first = ArgRange(n);
    OpIndex(Index_site, idx);
    rl_dvk_invoke_custom_range(idx, Z8(n), first)
}

/** The decode of the formats no current opcode uses, kept for the optimized forms of older runtimes: 20bc, 22cs, 35ms, 35mi, 3rms and 3rmi. */
val Format20bc : bits(8) -> unit

function Format20bc (aa) = {
    OpLit(sail_zero_extend(aa, 64));
    OpIndex(Index_type, sail_zero_extend(Word(1), 32))
}

val Format22cs : (bits(4), bits(4)) -> unit

function Format22cs (b, a) = {
    Reg2(Z4(a), Z4(b));
    OpIndex(Index_offset, sail_zero_extend(Word(1), 32))
}

val Format35ms : (bits(4), bits(4)) -> unit

function Format35ms (n, g) = {
    let _ = ArgRegs(n, g);
    OpIndex(Index_vtable, sail_zero_extend(Word(1), 32))
}

val Format35mi : (bits(4), bits(4)) -> unit

function Format35mi (n, g) = {
    let _ = ArgRegs(n, g);
    OpIndex(Index_inline, sail_zero_extend(Word(1), 32))
}

val Format3rms : bits(8) -> unit

function Format3rms (n) = {
    let _ = ArgRange(n);
    OpIndex(Index_vtable, sail_zero_extend(Word(1), 32))
}

val Format3rmi : bits(8) -> unit

function Format3rmi (n) = {
    let _ = ArgRange(n);
    OpIndex(Index_inline, sail_zero_extend(Word(1), 32))
}

/** The decode of one instruction from its first code unit. */
val __DecodeDalvik : bits(16) -> unit

scattered function __DecodeDalvik

function clause __DecodeDalvik (0x00 @ 0x00) = execute_nop()

function clause __DecodeDalvik (0x01 @ 0x00) = execute_payload(1)

function clause __DecodeDalvik (0x02 @ 0x00) = execute_payload(2)

function clause __DecodeDalvik (0x03 @ 0x00) = execute_payload(3)

function clause __DecodeDalvik (aa : bits(8) @ 0x01) = execute_move("move", 0, 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x02) = execute_move("move/from16", 0, 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x03) = execute_move("move/16", 0, 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x04) = execute_move("move-wide", 1, 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x05) = execute_move("move-wide/from16", 1, 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x06) = execute_move("move-wide/16", 1, 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x07) = execute_move("move-object", 2, 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x08) = execute_move("move-object/from16", 2, 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x09) = execute_move("move-object/16", 2, 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x0A) = execute_move_result("move-result", 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x0B) = execute_move_result("move-result-wide", 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x0C) = execute_move_result("move-result-object", 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x0D) = execute_11x("move-exception", 0, aa)

function clause __DecodeDalvik (0x00 @ 0x0E) = execute_return_void()

function clause __DecodeDalvik (aa : bits(8) @ 0x0F) = execute_return("return", 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x10) = execute_return("return-wide", 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x11) = execute_return("return-object", 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x12) = execute_const("const/4", 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x13) = execute_const("const/16", 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x14) = execute_const("const", 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x15) = execute_const("const/high16", 3, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x16) = execute_const("const-wide/16", 4, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x17) = execute_const("const-wide/32", 5, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x18) = execute_const("const-wide", 6, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x19) = execute_const("const-wide/high16", 7, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x1A) = execute_21c("const-string", 0, Index_string, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x1B) = execute_const_string_jumbo(aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x1C) = execute_21c("const-class", 1, Index_type, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x1D) = execute_11x("monitor-enter", 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x1E) = execute_11x("monitor-exit", 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x1F) = execute_21c("check-cast", 2, Index_type, aa)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x20) = execute_22c("instance-of", 0, 0x00, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x21) = execute_array_length(b, a)

function clause __DecodeDalvik (aa : bits(8) @ 0x22) = execute_21c("new-instance", 3, Index_type, aa)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x23) = execute_22c("new-array", 1, 0x00, b, a)

function clause __DecodeDalvik (n : bits(4) @ g : bits(4) @ 0x24) = execute_filled_new_array(n, g)

function clause __DecodeDalvik (aa : bits(8) @ 0x25) = execute_filled_new_array_range(aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x26) = execute_fill_array_data(aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x27) = execute_11x("throw", 3, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x28) = execute_goto("goto", 0, aa)

function clause __DecodeDalvik (0x00 @ 0x29) = execute_goto("goto/16", 1, 0x00)

function clause __DecodeDalvik (0x00 @ 0x2A) = execute_goto("goto/32", 2, 0x00)

function clause __DecodeDalvik (aa : bits(8) @ 0x2B) = execute_switch("packed-switch", Switch_packed, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x2C) = execute_switch("sparse-switch", Switch_sparse, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x2D) = execute_cmp("cmpl-float", 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x2E) = execute_cmp("cmpg-float", 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x2F) = execute_cmp("cmpl-double", 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x30) = execute_cmp("cmpg-double", 3, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x31) = execute_cmp("cmp-long", 4, aa)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x32) = execute_if("if-eq", 0, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x33) = execute_if("if-ne", 1, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x34) = execute_if("if-lt", 2, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x35) = execute_if("if-ge", 3, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x36) = execute_if("if-gt", 4, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x37) = execute_if("if-le", 5, b, a)

function clause __DecodeDalvik (aa : bits(8) @ 0x38) = execute_ifz("if-eqz", 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x39) = execute_ifz("if-nez", 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x3A) = execute_ifz("if-ltz", 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x3B) = execute_ifz("if-gez", 3, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x3C) = execute_ifz("if-gtz", 4, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x3D) = execute_ifz("if-lez", 5, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x44) = execute_array("aget", false, 0x00, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x45) = execute_array("aget-wide", false, 0x01, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x46) = execute_array("aget-object", false, 0x02, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x47) = execute_array("aget-boolean", false, 0x03, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x48) = execute_array("aget-byte", false, 0x04, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x49) = execute_array("aget-char", false, 0x05, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x4A) = execute_array("aget-short", false, 0x06, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x4B) = execute_array("aput", true, 0x00, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x4C) = execute_array("aput-wide", true, 0x01, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x4D) = execute_array("aput-object", true, 0x02, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x4E) = execute_array("aput-boolean", true, 0x03, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x4F) = execute_array("aput-byte", true, 0x04, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x50) = execute_array("aput-char", true, 0x05, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x51) = execute_array("aput-short", true, 0x06, aa)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x52) = execute_22c("iget", 2, 0x00, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x53) = execute_22c("iget-wide", 2, 0x01, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x54) = execute_22c("iget-object", 2, 0x02, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x55) = execute_22c("iget-boolean", 2, 0x03, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x56) = execute_22c("iget-byte", 2, 0x04, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x57) = execute_22c("iget-char", 2, 0x05, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x58) = execute_22c("iget-short", 2, 0x06, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x59) = execute_22c("iput", 3, 0x00, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x5A) = execute_22c("iput-wide", 3, 0x01, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x5B) = execute_22c("iput-object", 3, 0x02, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x5C) = execute_22c("iput-boolean", 3, 0x03, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x5D) = execute_22c("iput-byte", 3, 0x04, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x5E) = execute_22c("iput-char", 3, 0x05, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x5F) = execute_22c("iput-short", 3, 0x06, b, a)

function clause __DecodeDalvik (aa : bits(8) @ 0x60) = execute_sfield("sget", false, 0x00, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x61) = execute_sfield("sget-wide", false, 0x01, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x62) = execute_sfield("sget-object", false, 0x02, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x63) = execute_sfield("sget-boolean", false, 0x03, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x64) = execute_sfield("sget-byte", false, 0x04, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x65) = execute_sfield("sget-char", false, 0x05, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x66) = execute_sfield("sget-short", false, 0x06, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x67) = execute_sfield("sput", true, 0x00, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x68) = execute_sfield("sput-wide", true, 0x01, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x69) = execute_sfield("sput-object", true, 0x02, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x6A) = execute_sfield("sput-boolean", true, 0x03, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x6B) = execute_sfield("sput-byte", true, 0x04, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x6C) = execute_sfield("sput-char", true, 0x05, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x6D) = execute_sfield("sput-short", true, 0x06, aa)

function clause __DecodeDalvik (n : bits(4) @ g : bits(4) @ 0x6E) = execute_invoke("invoke-virtual", 0x00, n, g)

function clause __DecodeDalvik (n : bits(4) @ g : bits(4) @ 0x6F) = execute_invoke("invoke-super", 0x01, n, g)

function clause __DecodeDalvik (n : bits(4) @ g : bits(4) @ 0x70) = execute_invoke("invoke-direct", 0x02, n, g)

function clause __DecodeDalvik (n : bits(4) @ g : bits(4) @ 0x71) = execute_invoke("invoke-static", 0x03, n, g)

function clause __DecodeDalvik (n : bits(4) @ g : bits(4) @ 0x72) = execute_invoke("invoke-interface", 0x04, n, g)

function clause __DecodeDalvik (aa : bits(8) @ 0x74) = execute_invoke_range("invoke-virtual/range", 0x00, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x75) = execute_invoke_range("invoke-super/range", 0x01, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x76) = execute_invoke_range("invoke-direct/range", 0x02, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x77) = execute_invoke_range("invoke-static/range", 0x03, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x78) = execute_invoke_range("invoke-interface/range", 0x04, aa)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x7B) = execute_unop("neg-int", 0, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x7C) = execute_unop("not-int", 1, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x7D) = execute_unop("neg-long", 2, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x7E) = execute_unop("not-long", 3, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x7F) = execute_unop("neg-float", 4, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x80) = execute_unop("neg-double", 5, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x81) = execute_unop("int-to-long", 6, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x82) = execute_unop("int-to-float", 7, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x83) = execute_unop("int-to-double", 8, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x84) = execute_unop("long-to-int", 9, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x85) = execute_unop("long-to-float", 10, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x86) = execute_unop("long-to-double", 11, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x87) = execute_unop("float-to-int", 12, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x88) = execute_unop("float-to-long", 13, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x89) = execute_unop("float-to-double", 14, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x8A) = execute_unop("double-to-int", 15, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x8B) = execute_unop("double-to-long", 16, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x8C) = execute_unop("double-to-float", 17, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x8D) = execute_unop("int-to-byte", 18, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x8E) = execute_unop("int-to-char", 19, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0x8F) = execute_unop("int-to-short", 20, b, a)

function clause __DecodeDalvik (aa : bits(8) @ 0x90) = execute_binop("add-int", 0, 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x91) = execute_binop("sub-int", 0, 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x92) = execute_binop("mul-int", 0, 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x93) = execute_binop("div-int", 0, 3, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x94) = execute_binop("rem-int", 0, 4, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x95) = execute_binop("and-int", 0, 5, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x96) = execute_binop("or-int", 0, 6, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x97) = execute_binop("xor-int", 0, 7, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x98) = execute_binop("shl-int", 0, 8, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x99) = execute_binop("shr-int", 0, 9, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x9A) = execute_binop("ushr-int", 0, 10, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x9B) = execute_binop("add-long", 1, 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x9C) = execute_binop("sub-long", 1, 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x9D) = execute_binop("mul-long", 1, 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x9E) = execute_binop("div-long", 1, 3, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0x9F) = execute_binop("rem-long", 1, 4, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xA0) = execute_binop("and-long", 1, 5, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xA1) = execute_binop("or-long", 1, 6, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xA2) = execute_binop("xor-long", 1, 7, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xA3) = execute_binop("shl-long", 1, 8, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xA4) = execute_binop("shr-long", 1, 9, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xA5) = execute_binop("ushr-long", 1, 10, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xA6) = execute_binop("add-float", 2, 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xA7) = execute_binop("sub-float", 2, 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xA8) = execute_binop("mul-float", 2, 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xA9) = execute_binop("div-float", 2, 3, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xAA) = execute_binop("rem-float", 2, 4, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xAB) = execute_binop("add-double", 3, 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xAC) = execute_binop("sub-double", 3, 1, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xAD) = execute_binop("mul-double", 3, 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xAE) = execute_binop("div-double", 3, 3, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xAF) = execute_binop("rem-double", 3, 4, aa)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xB0) = execute_binop2("add-int/2addr", 0, 0, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xB1) = execute_binop2("sub-int/2addr", 0, 1, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xB2) = execute_binop2("mul-int/2addr", 0, 2, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xB3) = execute_binop2("div-int/2addr", 0, 3, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xB4) = execute_binop2("rem-int/2addr", 0, 4, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xB5) = execute_binop2("and-int/2addr", 0, 5, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xB6) = execute_binop2("or-int/2addr", 0, 6, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xB7) = execute_binop2("xor-int/2addr", 0, 7, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xB8) = execute_binop2("shl-int/2addr", 0, 8, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xB9) = execute_binop2("shr-int/2addr", 0, 9, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xBA) = execute_binop2("ushr-int/2addr", 0, 10, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xBB) = execute_binop2("add-long/2addr", 1, 0, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xBC) = execute_binop2("sub-long/2addr", 1, 1, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xBD) = execute_binop2("mul-long/2addr", 1, 2, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xBE) = execute_binop2("div-long/2addr", 1, 3, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xBF) = execute_binop2("rem-long/2addr", 1, 4, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xC0) = execute_binop2("and-long/2addr", 1, 5, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xC1) = execute_binop2("or-long/2addr", 1, 6, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xC2) = execute_binop2("xor-long/2addr", 1, 7, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xC3) = execute_binop2("shl-long/2addr", 1, 8, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xC4) = execute_binop2("shr-long/2addr", 1, 9, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xC5) = execute_binop2("ushr-long/2addr", 1, 10, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xC6) = execute_binop2("add-float/2addr", 2, 0, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xC7) = execute_binop2("sub-float/2addr", 2, 1, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xC8) = execute_binop2("mul-float/2addr", 2, 2, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xC9) = execute_binop2("div-float/2addr", 2, 3, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xCA) = execute_binop2("rem-float/2addr", 2, 4, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xCB) = execute_binop2("add-double/2addr", 3, 0, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xCC) = execute_binop2("sub-double/2addr", 3, 1, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xCD) = execute_binop2("mul-double/2addr", 3, 2, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xCE) = execute_binop2("div-double/2addr", 3, 3, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xCF) = execute_binop2("rem-double/2addr", 3, 4, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xD0) = execute_lit16("add-int/lit16", 0, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xD1) = execute_lit16("rsub-int", 11, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xD2) = execute_lit16("mul-int/lit16", 2, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xD3) = execute_lit16("div-int/lit16", 3, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xD4) = execute_lit16("rem-int/lit16", 4, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xD5) = execute_lit16("and-int/lit16", 5, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xD6) = execute_lit16("or-int/lit16", 6, b, a)

function clause __DecodeDalvik (b : bits(4) @ a : bits(4) @ 0xD7) = execute_lit16("xor-int/lit16", 7, b, a)

function clause __DecodeDalvik (aa : bits(8) @ 0xD8) = execute_lit8("add-int/lit8", 0, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xD9) = execute_lit8("rsub-int/lit8", 11, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xDA) = execute_lit8("mul-int/lit8", 2, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xDB) = execute_lit8("div-int/lit8", 3, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xDC) = execute_lit8("rem-int/lit8", 4, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xDD) = execute_lit8("and-int/lit8", 5, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xDE) = execute_lit8("or-int/lit8", 6, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xDF) = execute_lit8("xor-int/lit8", 7, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xE0) = execute_lit8("shl-int/lit8", 8, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xE1) = execute_lit8("shr-int/lit8", 9, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xE2) = execute_lit8("ushr-int/lit8", 10, aa)

function clause __DecodeDalvik (n : bits(4) @ g : bits(4) @ 0xFA) = execute_invoke_polymorphic(n, g)

function clause __DecodeDalvik (aa : bits(8) @ 0xFB) = execute_invoke_polymorphic_range(aa)

function clause __DecodeDalvik (n : bits(4) @ g : bits(4) @ 0xFC) = execute_invoke_custom(n, g)

function clause __DecodeDalvik (aa : bits(8) @ 0xFD) = execute_invoke_custom_range(aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xFE) = execute_21c("const-method-handle", 4, Index_handle, aa)

function clause __DecodeDalvik (aa : bits(8) @ 0xFF) = execute_21c("const-method-type", 5, Index_proto, aa)

/** The decode of entry `i` of a packed-switch payload. */
val __DalvikPackedCase : bits(16) -> unit

scattered function __DalvikPackedCase

function clause __DalvikPackedCase (0b0 @ i : bits(15)) = PackedCase(0b0 @ i)

function clause __DalvikPackedCase (0b1 @ i : bits(15)) = PackedCase(0b1 @ i)

/** The decode of entry `i` of a sparse-switch payload. */
val __DalvikSparseCase : bits(16) -> unit

scattered function __DalvikSparseCase

function clause __DalvikSparseCase (0b0 @ i : bits(15)) = SparseCase(0b0 @ i)

function clause __DalvikSparseCase (0b1 @ i : bits(15)) = SparseCase(0b1 @ i)
