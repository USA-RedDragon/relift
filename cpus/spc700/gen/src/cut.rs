//! The cut line of the SPC700 model: the Sail functions declared with `val`
//! and no body in `spc700.sail`, which the generator replaces with calls
//! into the template's `St` (`cpus/spc700/src/lift/rt.rs`).
//!
//! - STATE: the guest registers below, through `st.get` and `st.set`. PC is
//!   the instruction's address, known at lift time.
//! - FETCH: `MemFetch`, the instruction's own bytes, known at lift time,
//!   with their cycle recorded; `MemDummy`, the read of the byte after a
//!   one-byte opcode, whose value is never used.
//! - BUS: `MemRead`, `MemWrite` and `Idle`, in the order the model gives.
//! - CTRL: `BranchTo`.
//! - HALT: `Sleep` and `Stop`, the per-CPU layer's SLEEP and STOP.

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

use relift_cpu_spc700::regs;

/// The SPC700 layer of the evaluator. `err` keeps a failure of `Begin`.
#[derive(Default)]
pub struct Spc700 {
    err: Option<String>,
}

/// The guest register `name` of the model: its constant in
/// `cpus/spc700/src/regs.rs` (the slot's name in capitals) and its width.
fn reg(name: &str) -> Option<(String, u32)> {
    regs::DECLS
        .iter()
        .find(|d| d.name.eq_ignore_ascii_case(name))
        .map(|d| (d.name.to_ascii_uppercase(), d.width.bits()))
}

/// Every cut function.
pub const CUT: &[&str] = &[
    "MemFetch", "MemDummy", "MemRead", "MemWrite", "Idle", "BranchTo", "Sleep", "Stop",
];

impl Cpu for Spc700 {
    fn cut(g: &mut Gen<'_, Spc700>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(_g: &mut Gen<'_, Spc700>, name: &str) -> Option<R<V>> {
        match name {
            "PC" => Some(Ok(V::S(K::Bits(16), "st.pc()".into(), 0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, Spc700>, name: &str) -> Option<R<V>> {
        let (reg, width) = reg(name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(width), format!("st.get(b, regs::{reg})"))))
    }

    fn assign_reg(g: &mut Gen<'_, Spc700>, name: &str, v: &V) -> Option<R<()>> {
        let (reg, _) = reg(name)?;
        g.used_cut.insert("STATE");
        Some((|| {
            let v = g.bitify(v)?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::{reg}, {x}, {gd});"));
            Ok(())
        })())
    }
}

impl Stage for Spc700 {
    const PURE_READS: &'static [&'static str] = &["st.fetch("];

    fn setup(g: &mut Gen<'_, Self>) {
        if let Err(e) = g.call("Begin", vec![], None) {
            g.cpu.err = Some(format!("Begin: {e:?}"));
        }
    }

    fn finish_run(g: &Gen<'_, Self>) -> Result<(), String> {
        match &g.cpu.err {
            Some(e) => Err(e.clone()),
            None => Ok(()),
        }
    }
}

fn cut(g: &mut Gen<'_, Spc700>, name: &str, a: &[V]) -> R<Option<V>> {
    let Some(&key) = CUT.iter().find(|c| **c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "MemFetch" => {
            let at = g.sx(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.fetched(b, {at}, {gd});"));
            g.st(K::Bits(8), format!("st.fetch({at})"), 0)
        }
        "MemDummy" => {
            let at = g.sx(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.dummy(b, {at}, {gd});"));
            V::Unit
        }
        "MemRead" => {
            let at = g.dx(&a[0])?;
            let gd = g.gd();
            g.dy(K::Bits(8), format!("st.read(b, {at}, {gd})"))
        }
        "MemWrite" => {
            let at = g.dx(&a[0])?;
            let x = g.dx(&a[1])?;
            let gd = g.gd();
            g.effect(format!("st.write(b, {at}, {x}, {gd});"));
            V::Unit
        }
        "Idle" => {
            let gd = g.gd();
            g.effect(format!("st.idle(b, {gd});"));
            V::Unit
        }
        "BranchTo" => {
            let kind = match &a[1] {
                V::Enum(_, i) => match g.m.enums["BranchType"][*i].as_str() {
                    "BranchType_CALL" => "Call",
                    "BranchType_RET" => "Return",
                    _ => "Jump",
                },
                _ => return fail("symbolic branch type"),
            };
            let gd = g.gd();
            let target = if a[0].is_dyn() {
                format!("Target::Dynamic({})", g.dx(&a[0])?)
            } else {
                format!("Target::Const(({}) as u32)", g.sx(&a[0])?)
            };
            g.effect(format!("st.branch(b, {target}, Kind::{kind}, {gd});"));
            V::Unit
        }
        "Sleep" => {
            let gd = g.gd();
            g.effect(format!("st.sleep(b, {gd});"));
            V::Unit
        }
        _ => {
            let gd = g.gd();
            g.effect(format!("st.stop(b, {gd});"));
            V::Unit
        }
    };
    Ok(Some(v))
}
