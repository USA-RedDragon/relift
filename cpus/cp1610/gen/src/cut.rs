//! The cut line of the CP1610 model: the Sail functions declared with
//! `val` and no body in `cp1610.sail`, which the generator replaces with
//! calls into the template's `St` (`cpus/cp1610/src/lift/rt.rs`).
//!
//! - STATE: the guest registers below, through `st.get` and `st.set`. PC is
//!   the instruction's address, known at lift time; in the interrupt entry
//!   it is the address the interrupt returns to, a run-time value
//!   (`st.ret`). `Double`, the SDBD latch, is fixed per template group.
//! - FETCH: `MemFetch`, the instruction's own words, known at lift time,
//!   with the cycle of their fetch recorded; `Extent`, a word of the
//!   instruction that is written, not fetched (MVOI).
//! - BUS: `MemRead` and `MemWrite`, at the cycle the model gives.
//! - CLOCK: `Cycles`, the instruction's total.
//! - CTRL: `BranchTo`; `Prefix`, SDBD's exit to the next instruction lifted
//!   with the latch set.
//! - FACTS: `NoInterrupt`, an instruction an interrupt may not follow.
//! - PINS: `Halt`, `Tci`, `Sin` and `External` (the BEXT condition line),
//!   intrinsics of the per-CPU layer.

use std::cell::Cell;

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

use relift_cpu_cp1610::Group;

thread_local! {
    /// The group of the template being generated.
    pub static GROUP: Cell<Group> = const { Cell::new(Group::Base) };
}

/// The CP1610 layer of the evaluator. `err` keeps a failure of `Begin`.
#[derive(Default)]
pub struct Cp1610 {
    err: Option<String>,
}

/// The guest registers and their widths, in the order of
/// `cpus/cp1610/src/regs.rs`, whose constants are these names.
const REGS: &[(&str, u32)] = &[
    ("R0", 16),
    ("R1", 16),
    ("R2", 16),
    ("R3", 16),
    ("R4", 16),
    ("R5", 16),
    ("R6", 16),
    ("FS", 1),
    ("FZ", 1),
    ("FO", 1),
    ("FC", 1),
    ("FI", 1),
];

/// Every cut function.
pub const CUT: &[&str] = &[
    "MemFetch",
    "MemRead",
    "MemWrite",
    "Cycles",
    "BranchTo",
    "Extent",
    "Prefix",
    "NoInterrupt",
    "Halt",
    "Tci",
    "Sin",
    "External",
];

impl Cpu for Cp1610 {
    fn cut(g: &mut Gen<'_, Cp1610>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(g: &mut Gen<'_, Cp1610>, name: &str) -> Option<R<V>> {
        let group = GROUP.with(Cell::get);
        match name {
            "PC" if group == Group::Accept => {
                g.used_cut.insert("STATE");
                Some(Ok(g.dy(K::Bits(16), "st.ret(b)")))
            }
            "PC" => Some(Ok(V::S(K::Bits(16), "st.pc()".into(), 0))),
            "Double" => Some(Ok(V::Bits(1, u128::from(group == Group::Double)))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, Cp1610>, name: &str) -> Option<R<V>> {
        let (reg, width) = REGS.iter().find(|(r, _)| *r == name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(*width), format!("st.get(b, regs::{reg})"))))
    }

    fn assign_reg(g: &mut Gen<'_, Cp1610>, name: &str, v: &V) -> Option<R<()>> {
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

impl Stage for Cp1610 {
    const PURE_READS: &'static [&'static str] = &["st.fetch("];

    fn setup(g: &mut Gen<'_, Self>) {
        if GROUP.with(Cell::get) != Group::Accept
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

fn cut(g: &mut Gen<'_, Cp1610>, name: &str, a: &[V]) -> R<Option<V>> {
    let Some(&key) = CUT.iter().find(|c| **c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "MemFetch" => {
            let at = g.sx(&a[0])?;
            let k = g.cint(&a[1])?;
            let gd = g.gd();
            g.effect(format!("st.fetched({at}, {k}, {gd});"));
            g.st(K::Bits(16), format!("st.fetch({at})"), 0)
        }
        "MemRead" => {
            let at = g.dx(&a[0])?;
            let k = g.cint(&a[1])?;
            let gd = g.gd();
            g.dy(K::Bits(16), format!("st.read(b, {at}, {k}, {gd})"))
        }
        "MemWrite" => {
            let at = g.dx(&a[0])?;
            let x = g.dx(&a[1])?;
            let k = g.cint(&a[2])?;
            let gd = g.gd();
            g.effect(format!("st.write(b, {at}, {x}, {k}, {gd});"));
            V::Unit
        }
        "Cycles" => {
            let n = g.cint(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.cycles(b, {n}, {gd});"));
            V::Unit
        }
        "Extent" => {
            let at = g.sx(&a[0])?;
            g.effect(format!("st.extent({at});"));
            V::Unit
        }
        "External" => {
            let c = g.sx(&a[0])?;
            g.dy(K::Bool, format!("st.external(b, {c})"))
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
                format!("Target::Const(({}) as u16)", g.sx(&a[0])?)
            };
            g.effect(format!("st.branch(b, {target}, Kind::{kind}, {gd});"));
            V::Unit
        }
        "Prefix" => {
            g.effect("st.prefix();".to_string());
            V::Unit
        }
        "NoInterrupt" => {
            g.effect("st.no_interrupt();".to_string());
            V::Unit
        }
        "Halt" => {
            let gd = g.gd();
            g.effect(format!("st.pin(b, rt::Pin::Halt, {gd});"));
            V::Unit
        }
        "Tci" => {
            let gd = g.gd();
            g.effect(format!("st.pin(b, rt::Pin::Tci, {gd});"));
            V::Unit
        }
        _ => {
            let gd = g.gd();
            g.effect(format!("st.pin(b, rt::Pin::Sin, {gd});"));
            V::Unit
        }
    };
    Ok(Some(v))
}
