//! The cut line of the 65C816 model: the Sail functions declared with `val`
//! and no body in `w65c816.sail`, which the generator replaces with calls
//! into the template's `St` (`cpus/w65c816/src/lift/rt.rs`).
//!
//! - STATE: the guest registers below, through `st.get` and `st.set`. PC is
//!   the instruction's 24-bit address, known at lift time; in an interrupt
//!   entry it is the address the interrupt returns to, a run-time value
//!   (`st.ret`).
//! - MODE: the model's `ModeE`, `ModeM` and `ModeX`, fixed per template set.
//! - FETCH: `MemFetch`, the instruction's own bytes, known at lift time,
//!   with their cycle recorded; `MemSkip`, the internal cycle over WDM's
//!   second byte.
//! - BUS: `MemRead`, `MemWrite` and `Idle`, in the order the model gives,
//!   with the kind of the cycle.
//! - CTRL: `BranchTo`.
//! - HALT: `Wai` and `Stp`, the per-CPU layer's WAI and STP.

use std::cell::Cell;

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

use relift_cpu_w65c816::{Group, Mode};

thread_local! {
    /// The group and template set of the template being generated.
    pub static GROUP: Cell<(Group, Mode)> = const { Cell::new((Group::Base, Mode::EMULATION)) };
}

/// The 65C816 layer of the evaluator. `err` keeps a failure of `Begin`.
#[derive(Default)]
pub struct W65c816 {
    err: Option<String>,
}

/// The guest registers and their widths, in the order of
/// `cpus/w65c816/src/regs.rs`, whose constants are these names.
const REGS: &[(&str, u32)] = &[
    ("A", 16),
    ("X", 16),
    ("Y", 16),
    ("S", 16),
    ("D", 16),
    ("DB", 8),
    ("FN", 1),
    ("FV", 1),
    ("FD", 1),
    ("FI", 1),
    ("FZ", 1),
    ("FC", 1),
    ("FM", 1),
    ("FX", 1),
    ("FE", 1),
];

/// Every cut function.
pub const CUT: &[&str] = &[
    "MemFetch", "MemRead", "MemWrite", "Idle", "MemSkip", "BranchTo", "Wai", "Stp",
];

impl Cpu for W65c816 {
    fn cut(g: &mut Gen<'_, W65c816>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(g: &mut Gen<'_, W65c816>, name: &str) -> Option<R<V>> {
        let (group, mode) = GROUP.with(Cell::get);
        match name {
            "PC" if group == Group::Accept => {
                g.used_cut.insert("STATE");
                Some(Ok(g.dy(K::Bits(24), "st.ret(b)")))
            }
            "PC" => Some(Ok(V::S(K::Bits(24), "st.pc()".into(), 0))),
            "ModeE" => Some(Ok(V::Bits(1, u128::from(mode.e)))),
            "ModeM" => Some(Ok(V::Bits(1, u128::from(mode.m)))),
            "ModeX" => Some(Ok(V::Bits(1, u128::from(mode.x)))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, W65c816>, name: &str) -> Option<R<V>> {
        let (reg, width) = REGS.iter().find(|(r, _)| *r == name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(*width), format!("st.get(b, regs::{reg})"))))
    }

    fn assign_reg(g: &mut Gen<'_, W65c816>, name: &str, v: &V) -> Option<R<()>> {
        let (reg, _) = REGS.iter().find(|(r, _)| *r == name)?;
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

impl Stage for W65c816 {
    const PURE_READS: &'static [&'static str] = &["st.fetch("];

    fn setup(g: &mut Gen<'_, Self>) {
        if GROUP.with(Cell::get).0 != Group::Accept
            && let Err(e) = g.call("Begin", vec![], None)
        {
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

fn cut(g: &mut Gen<'_, W65c816>, name: &str, a: &[V]) -> R<Option<V>> {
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
        "MemRead" => {
            let at = g.dx(&a[0])?;
            let k = g.cint(&a[1])?;
            let gd = g.gd();
            g.dy(K::Bits(8), format!("st.read(b, {at}, {k}, {gd})"))
        }
        "MemWrite" => {
            let at = g.dx(&a[0])?;
            let x = g.dx(&a[1])?;
            let k = g.cint(&a[2])?;
            let gd = g.gd();
            g.effect(format!("st.write(b, {at}, {x}, {k}, {gd});"));
            V::Unit
        }
        "Idle" => {
            let at = g.dx(&a[0])?;
            let k = g.cint(&a[1])?;
            let gd = g.gd();
            g.effect(format!("st.idle(b, {at}, {k}, {gd});"));
            V::Unit
        }
        "MemSkip" => {
            let at = g.sx(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.skip(b, {at}, {gd});"));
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
        "Wai" => {
            let gd = g.gd();
            g.effect(format!("st.wai(b, {gd});"));
            V::Unit
        }
        _ => {
            let gd = g.gd();
            g.effect(format!("st.stp(b, {gd});"));
            V::Unit
        }
    };
    Ok(Some(v))
}
