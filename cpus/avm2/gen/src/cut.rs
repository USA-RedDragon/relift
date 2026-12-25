//! The cut line of the AVM2 model: the Sail functions declared with `val`
//! and no body in `avm2.sail` and `es.sail`, which the generator replaces
//! with calls into the template's `St` (`cpus/avm2/src/lift/rt.rs`).
//!
//! - CODE: `Byte`, byte `i` of the instruction, in a lookupswitch case
//!   `CaseBase`, where the case table starts, `SP`, the first free slot of
//!   the register window, `ScopeBase` and `ScopeDepth`, the slot of local
//!   scope 0 and the local scope height, `NameParts`, the runtime parts of
//!   a multiname, and `PoolInt`, `PoolUint` and `PoolDouble`, the module's
//!   constant pools; all known at lift time.
//! - DECODE: `Name`, `Arg`, `Offset`, `Length` and `Cases`, what the
//!   decoder reports.
//! - FRAME: `SlotTag`, `SlotPayload`, `SlotSetTag` and `SlotSetPayload`,
//!   the two halves of a slot of the register window by number, and
//!   `DomainLength`, `DomainLoad` and `DomainStore`, the domain memory.
//! - CTRL: `BranchTo`, `Return`, `Raise` (the instruction always goes to
//!   its exception dispatch) and `NotYet` (an instruction without
//!   semantics in the model).
//! - FP: `F64` and `FConvert` (from `es.sail`), IEEE operations of the IR.
//! - PRIM: every `rl_avm2_*` function, a runtime primitive with lift-time
//!   arguments (slots and indexes): under a run-time condition the slow
//!   path of an instruction, else its call, whose status the lifter
//!   checks; and `rl_es_fmod`, a call giving a value.

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

/// The AVM2 layer of the evaluator.
#[derive(Default)]
pub struct Avm2;

/// Every cut function besides the runtime primitives, and its group.
const CUT: &[(&str, &str)] = &[
    ("Byte", "CODE"),
    ("CaseBase", "CODE"),
    ("SP", "CODE"),
    ("ScopeBase", "CODE"),
    ("ScopeDepth", "CODE"),
    ("NameParts", "CODE"),
    ("PoolInt", "CODE"),
    ("PoolUint", "CODE"),
    ("PoolDouble", "CODE"),
    ("Name", "DECODE"),
    ("Arg", "DECODE"),
    ("Offset", "DECODE"),
    ("Length", "DECODE"),
    ("Cases", "DECODE"),
    ("SlotTag", "FRAME"),
    ("SlotPayload", "FRAME"),
    ("SlotSetTag", "FRAME"),
    ("SlotSetPayload", "FRAME"),
    ("DomainLength", "FRAME"),
    ("DomainLoad", "FRAME"),
    ("DomainStore", "FRAME"),
    ("BranchTo", "CTRL"),
    ("Return", "CTRL"),
    ("Raise", "CTRL"),
    ("NotYet", "CTRL"),
    ("F64", "FP"),
    ("FConvert", "FP"),
];

/// The runtime primitives that give a value: name and result width.
const VALUED: &[(&str, u32)] = &[("rl_es_fmod", 64)];

impl Cpu for Avm2 {
    fn cut(g: &mut Gen<'_, Avm2>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }
}

impl Stage for Avm2 {
    const PURE_READS: &'static [&'static str] = &[
        "st.byte(",
        "st.case_base(",
        "st.sp(",
        "st.scope_base(",
        "st.scope_depth(",
        "st.name_parts(",
        "st.pool_int(",
        "st.pool_uint(",
        "st.pool_double(",
    ];
}

/// The member name of an enum argument.
fn member(g: &Gen<'_, Avm2>, v: &V, en: &str) -> R<String> {
    match v {
        V::Enum(_, i) => Ok(g.m.enums[en][*i].clone()),
        _ => fail(format!("a {en} known only at lift time")),
    }
}

fn cut(g: &mut Gen<'_, Avm2>, name: &str, a: &[V]) -> R<Option<V>> {
    if let Some(&(_, w)) = VALUED.iter().find(|(n, _)| *n == name) {
        g.used_cut.insert("PRIM");
        let x = g.dx(&a[0])?;
        let y = g.dx(&a[1])?;
        return Ok(Some(g.dy(
            K::Bits(w),
            format!("st.call(b, \"{name}\", &[{x}, {y}], {w})"),
        )));
    }
    if name.starts_with("rl_avm2_") {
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
    let Some(&(_, key)) = CUT.iter().find(|(c, _)| *c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "Byte" => {
            let i = g.sx(&a[0])?;
            g.st(K::Bits(8), format!("st.byte({i})"), 0)
        }
        "CaseBase" => g.st(K::Int, "st.case_base()", 0),
        "SP" => g.st(K::Int, "st.sp()", 0),
        "ScopeBase" => g.st(K::Int, "st.scope_base()", 0),
        "ScopeDepth" => g.st(K::Int, "st.scope_depth()", 0),
        "NameParts" => {
            let i = g.sx(&a[0])?;
            g.st(K::Int, format!("st.name_parts({i})"), 0)
        }
        "PoolInt" | "PoolUint" | "PoolDouble" => {
            let i = g.sx(&a[0])?;
            let (f, w) = match name {
                "PoolInt" => ("pool_int", 32),
                "PoolUint" => ("pool_uint", 32),
                _ => ("pool_double", 64),
            };
            g.st(K::Bits(w), format!("st.{f}({i})"), 0)
        }
        "Name" => {
            let V::Str(s) = &a[0] else {
                return fail("an instruction name that is not a literal");
            };
            g.effect(format!("st.name({s:?});"));
            V::Unit
        }
        "Arg" => {
            let k = member(g, &a[0], "ArgKind")?;
            let k = k.trim_start_matches("Arg_");
            let x = g.sx(&a[1])?;
            g.effect(format!("st.arg({k:?}, ({x}) as u128);"));
            V::Unit
        }
        "Offset" => {
            let x = g.sx(&a[0])?;
            g.effect(format!("st.offset(({x}) as u128);"));
            V::Unit
        }
        "Length" => {
            let n = g.sx(&a[0])?;
            g.effect(format!("st.length(({n}) as i128);"));
            V::Unit
        }
        "Cases" => {
            let c = g.sx(&a[0])?;
            let p = g.sx(&a[1])?;
            g.effect(format!("st.cases(({c}) as u128, ({p}) as i128);"));
            V::Unit
        }
        "SlotTag" | "SlotPayload" => {
            let n = g.sx(&a[0])?;
            let (f, w) = if name == "SlotTag" {
                ("slot_tag", 8)
            } else {
                ("slot_payload", 64)
            };
            g.dy(K::Bits(w), format!("st.{f}(b, ({n}) as i128)"))
        }
        "SlotSetTag" | "SlotSetPayload" => {
            let n = g.sx(&a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let f = if name == "SlotSetTag" {
                "set_tag"
            } else {
                "set_payload"
            };
            let gd = g.gd();
            g.effect(format!("st.{f}(b, ({n}) as i128, {x}, {gd});"));
            V::Unit
        }
        "DomainLength" => g.dy(K::Bits(32), "st.domain_len(b)"),
        "DomainLoad" => {
            let addr = g.dx(&a[0])?;
            let n = g.cint(&a[1])?;
            g.dy(K::Bits(n as u32), format!("st.domain_load(b, {addr}, {n})"))
        }
        "DomainStore" => {
            let addr = g.dx(&a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.domain_store(b, {addr}, {x}, {gd});"));
            V::Unit
        }
        "BranchTo" => {
            let off = g.sx(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.branch(b, ({off}) as u128, {gd});"));
            V::Unit
        }
        "Return" | "Raise" => {
            let f = if name == "Return" { "ret" } else { "raise" };
            let gd = g.gd();
            g.effect(format!("st.{f}(b, {gd});"));
            V::Unit
        }
        "NotYet" => {
            g.effect("st.not_yet = true;");
            V::Unit
        }
        "F64" => {
            let x = g.dx(&a[1])?;
            let y = g.dx(&a[2])?;
            let (op, args) = match member(g, &a[0], "FpKind")?.as_str() {
                "Fp_add" => ("FpOp::Add", format!("&[{x}, {y}]")),
                "Fp_sub" => ("FpOp::Sub", format!("&[{x}, {y}]")),
                "Fp_mul" => ("FpOp::Mul", format!("&[{x}, {y}]")),
                "Fp_div" => ("FpOp::Div", format!("&[{x}, {y}]")),
                _ => ("FpOp::RoundInt(FpRound::Zero)", format!("&[{x}]")),
            };
            g.dy(K::Bits(64), format!("st.fp(b, {op}, {args}, 64)"))
        }
        _ => {
            let op = match member(g, &a[0], "ConvKind")?.as_str() {
                "Conv_to_int" => "FpOp::ToSInt(FpRound::Zero)",
                "Conv_from_int" => "FpOp::FromSInt",
                "Conv_from_uint" => "FpOp::FromUInt",
                _ => "FpOp::Convert",
            };
            let x = g.dx(&a[1])?;
            let m = g.cint(&a[2])?;
            g.dy(K::Bits(m as u32), format!("st.fp(b, {op}, &[{x}], {m})"))
        }
    };
    Ok(Some(v))
}
