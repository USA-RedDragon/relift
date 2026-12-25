//! The cut line of the F8 model: the Sail functions declared with `val`
//! and no body in `f8.sail`, which the generator replaces with calls
//! into the template's `St` (`cpus/f8/src/lift/rt.rs`).
//!
//! - STATE: the guest registers below, through `st.get` and `st.set`. PC is
//!   the instruction's address, known at lift time; in an interrupt entry
//!   it is the address the interrupt returns to, a run-time value
//!   (`st.ret`).
//! - FETCH: `MemFetch`, the instruction's own bytes, known at lift time,
//!   with the clock of their fetch recorded.
//! - BUS: `MemRead` and `MemWrite`, at the clock the model gives: memory
//!   through DC0, the scratchpad, the I/O ports and the interrupt vector,
//!   all at their bus address.
//! - CLOCK: `Cycles`, the instruction's total in clocks.
//! - CTRL: `BranchTo`.

use std::cell::Cell;

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

use relift_cpu_f8::Group;

thread_local! {
    /// The group of the template being generated.
    pub static GROUP: Cell<Group> = const { Cell::new(Group::Base) };
}

/// The F8 layer of the evaluator. `err` keeps a failure of `Begin`.
#[derive(Default)]
pub struct F8 {
    err: Option<String>,
}

/// The guest registers and their widths, in the order of
/// `cpus/f8/src/regs.rs`, whose constants are these names.
const REGS: &[(&str, u32)] = &[
    ("A", 8),
    ("WS", 1),
    ("WC", 1),
    ("WZ", 1),
    ("WO", 1),
    ("ICB", 1),
    ("IS", 6),
    ("PC1", 16),
    ("DC0", 16),
    ("DC1", 16),
];

/// Every cut function.
pub const CUT: &[&str] = &["MemFetch", "MemRead", "MemWrite", "Cycles", "BranchTo"];

impl Cpu for F8 {
    fn cut(g: &mut Gen<'_, F8>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(g: &mut Gen<'_, F8>, name: &str) -> Option<R<V>> {
        match name {
            "PC" if GROUP.with(Cell::get) == Group::Accept => {
                g.used_cut.insert("STATE");
                Some(Ok(g.dy(K::Bits(16), "st.ret(b)")))
            }
            "PC" => Some(Ok(V::S(K::Bits(16), "st.pc()".into(), 0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, F8>, name: &str) -> Option<R<V>> {
        let (reg, width) = REGS.iter().find(|(r, _)| *r == name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(*width), format!("st.get(b, regs::{reg})"))))
    }

    fn assign_reg(g: &mut Gen<'_, F8>, name: &str, v: &V) -> Option<R<()>> {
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

impl Stage for F8 {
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

fn cut(g: &mut Gen<'_, F8>, name: &str, a: &[V]) -> R<Option<V>> {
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
        "Cycles" => {
            let n = g.cint(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.cycles(b, {n}, {gd});"));
            V::Unit
        }
        _ => {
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
    };
    Ok(Some(v))
}
