//! The cut line of the AVM2 model: the Sail functions declared with `val`
//! and no body in `avm2.sail`, which the generator replaces with calls into
//! the template's `St` (`cpus/avm2/src/lift/rt.rs`).
//!
//! - CODE: `Byte`, byte `i` of the instruction, and in a lookupswitch case
//!   `CaseBase`, where the case table starts; both known at lift time.
//! - DECODE: `Name`, `Arg`, `Offset`, `Length` and `Cases`, what the
//!   decoder reports.

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

/// The AVM2 layer of the evaluator.
#[derive(Default)]
pub struct Avm2;

/// Every cut function and its group.
const CUT: &[(&str, &str)] = &[
    ("Byte", "CODE"),
    ("CaseBase", "CODE"),
    ("Name", "DECODE"),
    ("Arg", "DECODE"),
    ("Offset", "DECODE"),
    ("Length", "DECODE"),
    ("Cases", "DECODE"),
];

impl Cpu for Avm2 {
    fn cut(g: &mut Gen<'_, Avm2>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }
}

impl Stage for Avm2 {
    const PURE_READS: &'static [&'static str] = &["st.byte(", "st.case_base("];
}

/// The member name of an enum argument.
fn member(g: &Gen<'_, Avm2>, v: &V, en: &str) -> R<String> {
    match v {
        V::Enum(_, i) => Ok(g.m.enums[en][*i].clone()),
        _ => fail(format!("a {en} known only at lift time")),
    }
}

fn cut(g: &mut Gen<'_, Avm2>, name: &str, a: &[V]) -> R<Option<V>> {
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
        _ => {
            let c = g.sx(&a[0])?;
            let p = g.sx(&a[1])?;
            g.effect(format!("st.cases(({c}) as u128, ({p}) as i128);"));
            V::Unit
        }
    };
    Ok(Some(v))
}
