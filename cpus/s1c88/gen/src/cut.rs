//! The cut line of the S1C88 model: the Sail functions declared with `val`
//! and no body in `s1c88.sail`, which the generator replaces with calls into
//! the template's `St` (`cpus/s1c88/src/lift/rt.rs`).
//!
//! - STATE: the guest registers below, through `st.get` and `st.set`. PC is
//!   the instruction's logical address, known at lift time; in an exception
//!   entry it is the address the entry returns to, a run-time value
//!   (`st.ret`).
//! - PAGE: the model's `Page`, fixed per template.
//! - FETCH: `MemFetch`, the instruction's own bytes, known at lift time.
//! - BUS: `MemRead` and `MemWrite` of a byte at the clock the model gives.
//! - CLOCK: `Cycles`, the instruction's total.
//! - CTRL: `BranchTo` (a logical address) and `Decide` (a conditional call
//!   or DIV lifts as two blocks, which `St` handles from the condition).
//! - WAIT: `S1C88_Halt` and `S1C88_Sleep`, the per-CPU layer.

use std::cell::Cell;

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

use relift_cpu_s1c88::Group;

thread_local! {
    /// The group of the template being generated.
    pub static GROUP: Cell<Group> = const { Cell::new(Group::Base) };
}

/// The S1C88 layer of the evaluator. `err` keeps a failure of `Begin`.
#[derive(Default)]
pub struct S1c88 {
    err: Option<String>,
}

/// The guest registers and their widths, in the order of
/// `cpus/s1c88/src/regs.rs`, whose constants are these names.
const REGS: &[(&str, u32)] = &[
    ("BA", 16),
    ("HL", 16),
    ("IX", 16),
    ("IY", 16),
    ("SP", 16),
    ("BR", 8),
    ("EP", 8),
    ("XP", 8),
    ("YP", 8),
    ("NB", 8),
    ("CB", 8),
    ("FZ", 1),
    ("FC", 1),
    ("FV", 1),
    ("FN", 1),
    ("FD", 1),
    ("FU", 1),
    ("FI0", 1),
    ("FI1", 1),
    ("CC", 4),
    ("LVL", 2),
];

/// Every cut function.
pub const CUT: &[&str] = &[
    "MemFetch",
    "MemRead",
    "MemWrite",
    "Cycles",
    "BranchTo",
    "Decide",
    "S1C88_Halt",
    "S1C88_Sleep",
];

impl Cpu for S1c88 {
    fn cut(g: &mut Gen<'_, S1c88>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(g: &mut Gen<'_, S1c88>, name: &str) -> Option<R<V>> {
        let group = GROUP.with(Cell::get);
        match name {
            "PC" if group == Group::Accept => {
                g.used_cut.insert("STATE");
                Some(Ok(g.dy(K::Bits(16), "st.ret(b)")))
            }
            "PC" => Some(Ok(V::S(K::Bits(16), "st.pc()".into(), 0))),
            "Page" => Some(Ok(V::Bits(2, group as u128))),
            "Clk" => Some(Ok(V::Bits(16, 0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, S1c88>, name: &str) -> Option<R<V>> {
        let (reg, width) = REGS.iter().find(|(r, _)| *r == name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(*width), format!("st.get(b, regs::{reg})"))))
    }

    fn assign_reg(g: &mut Gen<'_, S1c88>, name: &str, v: &V) -> Option<R<()>> {
        let reg = REGS.iter().find(|(r, _)| *r == name)?.0;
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

impl Stage for S1c88 {
    const PURE_READS: &'static [&'static str] = &["st.fetch("];

    fn setup(g: &mut Gen<'_, Self>) {
        if GROUP.with(Cell::get) != Group::Accept {
            g.used_cut.insert("PAGE");
            if let Err(e) = g.call("Begin", vec![], None) {
                g.cpu.err = Some(format!("Begin: {e:?}"));
            }
        }
    }

    fn finish_run(g: &Gen<'_, Self>) -> Result<(), String> {
        match &g.cpu.err {
            Some(e) => Err(e.clone()),
            None => Ok(()),
        }
    }
}

/// A clock count: a constant, or a lift-time value.
fn count(g: &Gen<'_, S1c88>, v: &V) -> R<String> {
    Ok(match v {
        V::Int(i) => format!("{i}u32"),
        _ => format!("(({}) as u32)", g.sx(v)?),
    })
}

fn cut(g: &mut Gen<'_, S1c88>, name: &str, a: &[V]) -> R<Option<V>> {
    let Some(&key) = CUT.iter().find(|c| **c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "MemFetch" => {
            let at = g.sx(&a[0])?;
            let t = count(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.fetched({at}, {t}, {gd});"));
            g.st(K::Bits(8), format!("st.fetch({at})"), 0)
        }
        "MemRead" => {
            let at = g.dx(&a[0])?;
            let t = count(g, &a[1])?;
            let gd = g.gd();
            g.dy(K::Bits(8), format!("st.read(b, {at}, {t}, {gd})"))
        }
        "MemWrite" => {
            let at = g.dx(&a[0])?;
            let x = g.dx(&a[1])?;
            let t = count(g, &a[2])?;
            let gd = g.gd();
            g.effect(format!("st.write(b, {at}, {x}, {t}, {gd});"));
            V::Unit
        }
        "Cycles" => {
            let n = count(g, &a[0])?;
            let gd = g.gd();
            g.effect(format!("st.cycles(b, {n}, {gd});"));
            V::Unit
        }
        "Decide" => {
            let c = g.bitify(&a[0])?;
            let c = g.dx(&c)?;
            g.dy(K::Bool, format!("st.decide(b, {c})"))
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
        "S1C88_Halt" => {
            let gd = g.gd();
            g.effect(format!("st.halt(b, {gd});"));
            V::Unit
        }
        _ => {
            let gd = g.gd();
            g.effect(format!("st.sleep(b, {gd});"));
            V::Unit
        }
    };
    Ok(Some(v))
}
