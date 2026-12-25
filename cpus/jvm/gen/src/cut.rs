//! The cut line of the JVM model: the Sail functions declared with `val`
//! and no body in `jvm.sail` (and in the shared `java.sail`), which the
//! generator replaces with calls into the template's `St`
//! (`cpus/jvm/src/lift/rt.rs`).
//!
//! - CODE: `Byte` and `Pc`, the method's code bytes and the instruction's
//!   offset, known at lift time.
//! - FRAME: `LRead` and `LWrite`, the locals by number; `Pop32` and
//!   `Push32`, the operand stack at its lift-time depth; and the result
//!   register `RES`, which the returns write through `st.set_res`.
//! - DECODE: `Name`, `OpLocal`, `OpInt`, `OpIndex`, `OpTarget`, `OpCount`,
//!   `OpType`, `OpCase` and `Len`, what the decoder reports.
//! - CTRL: `BranchTo`, `Cases`, `CaseKey`, `Return`, `Unwind`, `Refuse` and
//!   `rl_j_throw_arith` (division by zero, from `java.sail`).
//! - FP: `F32`, `F64` and `FConvert` (from `java.sail`), IEEE operations of
//!   the IR, and `rl_j_frem` and `rl_j_drem`.
//! - OBJ: the `Obj*` functions, `Field`, `Invoke` and `Ldc`, which carry
//!   the raw operands to `St`; `St` resolves them through the guest's
//!   resolver and emits the resolved form. Only this module and `rt.rs`
//!   know how operands are passed.

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

/// The JVM layer of the evaluator.
#[derive(Default)]
pub struct Jvm;

/// Every cut function besides the object operations.
pub const CUT: &[&str] = &[
    "Byte",
    "Pc",
    "LRead",
    "LWrite",
    "Pop32",
    "Push32",
    "Name",
    "OpLocal",
    "OpInt",
    "OpIndex",
    "OpTarget",
    "OpCount",
    "OpType",
    "OpCase",
    "Len",
    "BranchTo",
    "Cases",
    "CaseKey",
    "Return",
    "Unwind",
    "Refuse",
    "rl_j_throw_arith",
    "F32",
    "F64",
    "FConvert",
];

/// The object operations.
pub const OBJ: &[&str] = &[
    "ObjNew",
    "ObjCheckCast",
    "ObjInstanceOf",
    "ObjNewArray",
    "ObjANewArray",
    "ObjMultiNewArray",
    "ObjArrayLength",
    "ObjALoad",
    "ObjALoadW",
    "ObjAStore",
    "ObjAStoreW",
    "ObjThrow",
    "ObjMonitorEnter",
    "ObjMonitorExit",
    "Field",
    "Invoke",
    "Ldc",
];

/// The runtime calls that give a value: name and result width.
const VALUED: &[(&str, u32)] = &[("rl_j_frem", 32), ("rl_j_drem", 64)];

impl Cpu for Jvm {
    fn cut(g: &mut Gen<'_, Jvm>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        if let Some(&key) = OBJ.iter().find(|c| **c == name) {
            g.used_cut.insert("OBJ");
            return obj(g, key, a).map(Some);
        }
        cut(g, name, a)
    }

    fn assign_reg(g: &mut Gen<'_, Jvm>, name: &str, v: &V) -> Option<R<()>> {
        if name != "RES" {
            return None;
        }
        g.used_cut.insert("FRAME");
        Some((|| {
            let v = g.bitify(v)?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set_res(b, {x}, {gd});"));
            Ok(())
        })())
    }
}

impl Stage for Jvm {
    const PURE_READS: &'static [&'static str] = &["st.byte(", "st.code_pc("];
}

/// The member name of an enum argument.
fn member(g: &Gen<'_, Jvm>, v: &V, en: &str) -> R<String> {
    match v {
        V::Enum(_, i) => Ok(g.m.enums[en][*i].clone()),
        _ => fail(format!("a {en} known only at lift time")),
    }
}

/// The Rust path of an enum member of the model: `Arr_int` is
/// `Arr::Int`.
fn rust_member(g: &Gen<'_, Jvm>, v: &V, en: &str, ty: &str) -> R<String> {
    let m = member(g, v, en)?;
    let tail = m.split_once('_').map_or(m.as_str(), |(_, t)| t);
    let mut c = tail.chars();
    let first = c.next().map(|x| x.to_ascii_uppercase()).unwrap_or('_');
    Ok(format!("{ty}::{first}{}", c.as_str()))
}

/// A static operand as a `u128`.
fn sv(g: &Gen<'_, Jvm>, v: &V) -> R<String> {
    Ok(format!("(({}) as u128)", g.sx(v)?))
}

fn obj(g: &mut Gen<'_, Jvm>, name: &str, a: &[V]) -> R<V> {
    let gd = g.gd();
    let v = match name {
        "ObjNew" => {
            let i = sv(g, &a[0])?;
            g.dy(K::Bits(32), format!("st.obj_new(b, {i})"))
        }
        "ObjCheckCast" => {
            let o = g.dx(&a[0])?;
            let i = sv(g, &a[1])?;
            g.effect(format!("st.obj_checkcast(b, {o}, {i}, {gd});"));
            V::Unit
        }
        "ObjInstanceOf" => {
            let o = g.dx(&a[0])?;
            let i = sv(g, &a[1])?;
            g.dy(K::Bits(32), format!("st.obj_instanceof(b, {o}, {i})"))
        }
        "ObjNewArray" | "ObjANewArray" => {
            let t = sv(g, &a[0])?;
            let n = g.dx(&a[1])?;
            let f = if name == "ObjNewArray" {
                "obj_newarray"
            } else {
                "obj_anewarray"
            };
            g.dy(K::Bits(32), format!("st.{f}(b, {t}, {n})"))
        }
        "ObjMultiNewArray" => {
            let i = sv(g, &a[0])?;
            let d = sv(g, &a[1])?;
            g.effect(format!("st.obj_multianewarray(b, {i}, {d}, {gd});"));
            V::Unit
        }
        "ObjArrayLength" => {
            let o = g.dx(&a[0])?;
            g.dy(K::Bits(32), format!("st.obj_arraylength(b, {o})"))
        }
        "ObjALoad" | "ObjALoadW" => {
            let k = rust_member(g, &a[0], "ArrayKind", "Arr")?;
            let x = g.dx(&a[1])?;
            let i = g.dx(&a[2])?;
            let w = if name == "ObjALoad" { 32 } else { 64 };
            g.dy(K::Bits(w), format!("st.obj_aload(b, {k}, {x}, {i}, {w})"))
        }
        "ObjAStore" | "ObjAStoreW" => {
            let k = rust_member(g, &a[0], "ArrayKind", "Arr")?;
            let x = g.dx(&a[1])?;
            let i = g.dx(&a[2])?;
            let v = g.bitify(&a[3])?;
            let v = g.dx(&v)?;
            g.effect(format!("st.obj_astore(b, {k}, {x}, {i}, {v}, {gd});"));
            V::Unit
        }
        "ObjThrow" => {
            let o = g.dx(&a[0])?;
            g.effect(format!("st.obj_throw(b, {o}, {gd});"));
            V::Unit
        }
        "ObjMonitorEnter" | "ObjMonitorExit" => {
            let o = g.dx(&a[0])?;
            let enter = name == "ObjMonitorEnter";
            g.effect(format!("st.obj_monitor(b, {enter}, {o}, {gd});"));
            V::Unit
        }
        "Field" => {
            let s = g.sx(&a[0])?;
            let p = g.sx(&a[1])?;
            let i = sv(g, &a[2])?;
            g.effect(format!("st.field(b, {s}, {p}, {i}, {gd});"));
            V::Unit
        }
        "Invoke" => {
            let k = rust_member(g, &a[0], "InvokeKind", "Invoke")?;
            let i = sv(g, &a[1])?;
            g.effect(format!("st.invoke(b, {k}, {i}, {gd});"));
            V::Unit
        }
        _ => {
            let w = g.sx(&a[0])?;
            let i = sv(g, &a[1])?;
            g.effect(format!("st.ldc(b, {w}, {i}, {gd});"));
            V::Unit
        }
    };
    Ok(v)
}

fn cut(g: &mut Gen<'_, Jvm>, name: &str, a: &[V]) -> R<Option<V>> {
    if let Some(&(_, w)) = VALUED.iter().find(|(n, _)| *n == name) {
        g.used_cut.insert("FP");
        let x = g.dx(&a[0])?;
        let y = g.dx(&a[1])?;
        return Ok(Some(g.dy(
            K::Bits(w),
            format!("st.call(b, \"{name}\", &[{x}, {y}], {w})"),
        )));
    }
    let Some(&key) = CUT.iter().find(|c| **c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "Byte" => {
            let i = g.sx(&a[0])?;
            g.st(K::Bits(8), format!("st.byte({i})"), 0)
        }
        "Pc" => g.st(K::Bits(32), "st.code_pc()", 0),
        "LRead" => {
            let r = sv(g, &a[0])?;
            g.dy(K::Bits(32), format!("st.lget(b, {r})"))
        }
        "LWrite" => {
            let r = sv(g, &a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.lset(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "Pop32" => g.dy(K::Bits(32), "st.pop32(b)"),
        "Push32" => {
            let v = g.bitify(&a[0])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.push32(b, {x}, {gd});"));
            V::Unit
        }
        "Name" => {
            let V::Str(s) = &a[0] else {
                return fail("an instruction name that is not a literal");
            };
            g.effect(format!("st.name({s:?});"));
            V::Unit
        }
        "OpLocal" | "OpInt" | "OpIndex" | "OpTarget" | "OpCount" | "OpType" => {
            let x = sv(g, &a[0])?;
            let f = match name {
                "OpLocal" => "op_local",
                "OpInt" => "op_int",
                "OpIndex" => "op_index",
                "OpTarget" => "op_target",
                "OpCount" => "op_count",
                _ => "op_type",
            };
            g.effect(format!("st.{f}({x});"));
            V::Unit
        }
        "OpCase" => {
            let k = sv(g, &a[0])?;
            let o = sv(g, &a[1])?;
            g.effect(format!("st.op_case({k}, {o});"));
            V::Unit
        }
        "Len" => {
            let n = g.sx(&a[0])?;
            g.effect(format!("st.len_is({n});"));
            V::Unit
        }
        "BranchTo" => {
            member(g, &a[1], "BranchType")?;
            let off = sv(g, &a[0])?;
            let gd = g.gd();
            g.effect(format!("st.branch(b, {off}, Kind::Jump, {gd});"));
            V::Unit
        }
        "Cases" => {
            let lookup = member(g, &a[0], "SwitchKind")? == "Switch_lookup";
            let n = g.sx(&a[1])?;
            let key = g.dx(&a[2])?;
            let def = sv(g, &a[3])?;
            let gd = g.gd();
            g.effect(format!("st.cases({lookup}, {n}, {key}, {def}, {gd});"));
            V::Unit
        }
        "CaseKey" => g.dy(K::Bits(32), "st.case_key(b)"),
        "Refuse" => {
            g.effect("st.refuse();");
            V::Unit
        }
        "Return" | "Unwind" | "rl_j_throw_arith" => {
            let f = match name {
                "Return" => "ret",
                "Unwind" => "unwind",
                _ => "div_zero",
            };
            let gd = g.gd();
            g.effect(format!("st.{f}(b, {gd});"));
            V::Unit
        }
        "F32" | "F64" => {
            let w = if name == "F32" { 32 } else { 64 };
            let op = match member(g, &a[0], "FpKind")?.as_str() {
                "Fp_add" => "Add",
                "Fp_sub" => "Sub",
                "Fp_mul" => "Mul",
                _ => "Div",
            };
            let x = g.dx(&a[1])?;
            let y = g.dx(&a[2])?;
            g.dy(
                K::Bits(w),
                format!("st.fp(b, FpOp::{op}, &[{x}, {y}], {w})"),
            )
        }
        _ => {
            let k = match member(g, &a[0], "ConvKind")?.as_str() {
                "Conv_to_int" => "ToInt",
                "Conv_from_int" => "FromInt",
                _ => "Float",
            };
            let x = g.dx(&a[1])?;
            let m = g.cint(&a[2])?;
            g.dy(
                K::Bits(m as u32),
                format!("st.convert(b, rt::Conv::{k}, {x}, {m})"),
            )
        }
    };
    Ok(Some(v))
}
