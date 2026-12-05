//! The SPU cut line: the Sail functions and registers the generator
//! replaces with calls on the lifter's `St` (`cpus/spu/src/lift/rt.rs`).
//!
//! - GPR: `rGPR` and `wGPR`, the 128 registers.
//! - LS: `LSr` and `LSw`, quadword local store accesses at addresses the
//!   model has masked and aligned.
//! - STATIC: `CIA`, the instruction's local store address.

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

/// The SPU layer.
#[derive(Default)]
pub struct Spu;

/// Every cut function.
const CUT: &[&str] = &["rGPR", "wGPR", "LSr", "LSw"];

impl Cpu for Spu {
    fn cut(g: &mut Gen<'_, Spu>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(_g: &mut Gen<'_, Spu>, name: &str) -> Option<R<V>> {
        match name {
            "CIA" => Some(Ok(V::S(K::Bits(32), "st.pc()".into(), 0))),
            _ => None,
        }
    }

    fn read_reg(_g: &mut Gen<'_, Spu>, _name: &str) -> Option<R<V>> {
        None
    }

    fn assign_reg(_g: &mut Gen<'_, Spu>, _name: &str, _v: &V) -> Option<R<()>> {
        None
    }
}

impl Stage for Spu {
    const PURE_READS: &'static [&'static str] = &["st.gpr("];
}

/// A value argument as an IR value.
fn value(g: &mut Gen<'_, Spu>, v: &V) -> R<String> {
    let v = g.bitify(v)?;
    Ok(g.dx(&v)?.to_string())
}

/// A register number argument, known when the template runs.
fn number(g: &mut Gen<'_, Spu>, v: &V) -> R<String> {
    if v.is_dyn() {
        return fail("a register number computed at run time");
    }
    Ok(format!("({}) as u8", g.sx(v)?))
}

fn cut(g: &mut Gen<'_, Spu>, name: &str, a: &[V]) -> R<Option<V>> {
    let Some(&key) = CUT.iter().find(|c| **c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "rGPR" => {
            let r = number(g, &a[0])?;
            g.dy(K::Bits(128), format!("st.gpr(b, {r})"))
        }
        "wGPR" => {
            let r = number(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set_gpr(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "LSr" => {
            let x = value(g, &a[0])?;
            let gd = g.gd();
            g.dy(K::Bits(128), format!("st.ls_load(b, {x}, {gd})"))
        }
        "LSw" => {
            let x = value(g, &a[0])?;
            let d = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.ls_store(b, {x}, {d}, {gd});"));
            V::Unit
        }
        _ => return fail(format!("{name} is in the cut list but has no cut")),
    };
    Ok(Some(v))
}
