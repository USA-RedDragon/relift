//! The cut line of the Dalvik model: the Sail functions declared with `val`
//! and no body in `dalvik.sail`, which the generator replaces with calls
//! into the template's `St` (`cpus/dalvik/src/lift/rt.rs`).
//!
//! - CODE: `Word`, `CodeAt` and, in a switch case, `CaseWord` and
//!   `CaseReg`: the method's code units, known at lift time.
//! - FRAME: `VRead` and `VWrite`, the frame registers by number, and the
//!   result register `RES` through `st.res` and `st.set_res`.
//! - DECODE: `Name`, `OpReg`, `OpLit`, `OpTarget`, `OpIndex`, `OpRange`,
//!   `Units` and `NotCode`, what the decoder reports.
//! - CTRL: `BranchTo`, `Cases`, `Return`, `Unwind` and `rl_j_throw_arith`
//!   (division by zero, from `java.sail`).
//! - FP: `F32`, `F64` and `FConvert` (from `java.sail`), IEEE operations of
//!   the IR.
//! - PRIM: every `rl_dvk_*` function, a call of that runtime primitive with
//!   the decoded operands.

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

/// The Dalvik layer of the evaluator.
#[derive(Default)]
pub struct Dalvik;

/// Every cut function besides the runtime primitives.
pub const CUT: &[&str] = &[
    "Word",
    "CodeAt",
    "CaseWord",
    "CaseReg",
    "VRead",
    "VWrite",
    "Name",
    "OpReg",
    "OpLit",
    "OpTarget",
    "OpIndex",
    "OpRange",
    "Units",
    "NotCode",
    "BranchTo",
    "Cases",
    "Return",
    "Unwind",
    "rl_j_throw_arith",
    "F32",
    "F64",
    "FConvert",
];

/// The runtime primitives that give a value: name and result width.
const VALUED: &[(&str, u32)] = &[("rl_j_frem", 32), ("rl_j_drem", 64)];

impl Cpu for Dalvik {
    fn cut(g: &mut Gen<'_, Dalvik>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn read_reg(g: &mut Gen<'_, Dalvik>, name: &str) -> Option<R<V>> {
        (name == "RES").then(|| {
            g.used_cut.insert("FRAME");
            Ok(g.dy(K::Bits(64), "st.res(b)"))
        })
    }

    fn assign_reg(g: &mut Gen<'_, Dalvik>, name: &str, v: &V) -> Option<R<()>> {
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

impl Stage for Dalvik {
    const PURE_READS: &'static [&'static str] =
        &["st.word(", "st.code_at(", "st.case_word(", "st.case_reg("];
}

/// The member name of an enum argument.
fn member(g: &Gen<'_, Dalvik>, v: &V, en: &str) -> R<String> {
    match v {
        V::Enum(_, i) => Ok(g.m.enums[en][*i].clone()),
        _ => fail(format!("a {en} known only at lift time")),
    }
}

fn cut(g: &mut Gen<'_, Dalvik>, name: &str, a: &[V]) -> R<Option<V>> {
    if let Some(&(_, w)) = VALUED.iter().find(|(n, _)| *n == name) {
        g.used_cut.insert("PRIM");
        let x = g.dx(&a[0])?;
        let y = g.dx(&a[1])?;
        return Ok(Some(g.dy(
            K::Bits(w),
            format!("st.call(b, \"{name}\", &[{x}, {y}], {w})"),
        )));
    }
    if (name.starts_with("rl_dvk_") || name.starts_with("rl_j_")) && !CUT.contains(&name) {
        g.used_cut.insert("PRIM");
        let mut args = Vec::new();
        for v in a {
            args.push(format!("({}) as u128", g.sx(v)?));
        }
        let gd = g.gd();
        g.effect(format!(
            "st.prim(b, \"{name}\", &[{}], {gd});",
            args.join(", ")
        ));
        return Ok(Some(V::Unit));
    }
    let Some(&key) = CUT.iter().find(|c| **c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "Word" => {
            let i = g.cint(&a[0])?;
            g.st(K::Bits(16), format!("st.word({i})"), 0)
        }
        "CodeAt" => {
            let off = g.sx(&a[0])?;
            let i = g.cint(&a[1])?;
            g.st(K::Bits(16), format!("st.code_at({off}, {i})"), 0)
        }
        "CaseWord" => {
            let i = g.sx(&a[0])?;
            g.st(K::Bits(16), format!("st.case_word({i})"), 0)
        }
        "CaseReg" => g.st(K::Bits(16), "st.case_reg()", 0),
        "VRead" => {
            let r = g.sx(&a[0])?;
            g.dy(K::Bits(32), format!("st.vget(b, {r})"))
        }
        "VWrite" => {
            let r = g.sx(&a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.vset(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "Name" => {
            let V::Str(s) = &a[0] else {
                return fail("an instruction name that is not a literal");
            };
            g.effect(format!("st.name({s:?});"));
            V::Unit
        }
        "OpReg" | "OpLit" | "OpTarget" | "Units" => {
            let x = g.sx(&a[0])?;
            let f = match name {
                "OpReg" => "op_reg",
                "OpLit" => "op_lit",
                "OpTarget" => "op_target",
                _ => "units",
            };
            g.effect(format!("st.{f}(({x}) as u128);"));
            V::Unit
        }
        "OpIndex" => {
            let k = member(g, &a[0], "IndexKind")?;
            let k = k.trim_start_matches("Index_");
            let x = g.sx(&a[1])?;
            g.effect(format!("st.op_index({k:?}, {x});"));
            V::Unit
        }
        "OpRange" => {
            let first = g.sx(&a[0])?;
            let n = g.sx(&a[1])?;
            g.effect(format!("st.op_range({first}, {n});"));
            V::Unit
        }
        "NotCode" => {
            g.effect("st.not_code();");
            V::Unit
        }
        "BranchTo" => {
            member(g, &a[1], "BranchType")?;
            let off = g.sx(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.branch(b, {off}, Kind::Jump, {gd});"));
            V::Unit
        }
        "Cases" => {
            let sparse = member(g, &a[0], "SwitchKind")? == "Switch_sparse";
            let off = g.sx(&a[1])?;
            let n = g.sx(&a[2])?;
            let r = g.sx(&a[3])?;
            let gd = g.gd();
            g.effect(format!("st.cases({sparse}, {off}, {n}, {r}, {gd});"));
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
