//! The cut line of the 6809 model: the Sail functions declared with `val`
//! and no body in `m6809.sail`, which the generator replaces with calls
//! into the template's `St` (`cpus/m6809/src/lift/rt.rs`).
//!
//! - STATE: the guest registers below, through `st.get` and `st.set`. PC is
//!   the instruction's address, known at lift time.
//! - FETCH: `MemFetch`, the instruction's own bytes, known at lift time,
//!   which take the next cycle.
//! - BUS: `MemRead` and `MemWrite`, which take the next cycle; `Idle`,
//!   cycles without a bus access. The cycle numbers come from the order of
//!   the calls.
//! - CTRL: `BranchTo` and `Decide` (the bus cycles after a decision lift
//!   as blocks of their own, which `St` handles from the condition).

use std::cell::Cell;

use relift_cpu_m6809::Group;
use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

thread_local! {
    /// The group of the template being generated.
    pub static GROUP: Cell<Group> = const { Cell::new(Group::Base) };
}

/// The 6809 layer of the evaluator.
#[derive(Default)]
pub struct M6809 {
    err: Option<String>,
}

/// The guest registers and their widths, in the order of
/// `cpus/m6809/src/regs.rs`, whose constants are these names.
const REGS: &[(&str, u32)] = &[
    ("A", 8),
    ("B", 8),
    ("DP", 8),
    ("FE", 1),
    ("FF", 1),
    ("FH", 1),
    ("FI", 1),
    ("FN", 1),
    ("FZ", 1),
    ("FV", 1),
    ("FC", 1),
    ("X", 16),
    ("Y", 16),
    ("U", 16),
    ("S", 16),
    ("VEC", 16),
];

/// Every cut function.
pub const CUT: &[&str] = &[
    "MemFetch", "MemRead", "MemWrite", "Idle", "Consume", "BranchTo", "Decide", "Skip", "WaitCwai",
    "WaitSync",
];

impl Cpu for M6809 {
    fn cut(g: &mut Gen<'_, M6809>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(g: &mut Gen<'_, M6809>, name: &str) -> Option<R<V>> {
        match name {
            "PC" if GROUP.with(Cell::get) == Group::Accept => {
                g.used_cut.insert("STATE");
                Some(Ok(g.dy(K::Bits(16), "st.ret(b)")))
            }
            "PC" => Some(Ok(V::S(K::Bits(16), "st.pc()".into(), 0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, M6809>, name: &str) -> Option<R<V>> {
        let (reg, width) = REGS.iter().find(|(r, _)| *r == name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(*width), format!("st.get(b, regs::{reg})"))))
    }

    fn assign_reg(g: &mut Gen<'_, M6809>, name: &str, v: &V) -> Option<R<()>> {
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

impl Stage for M6809 {
    const PURE_READS: &'static [&'static str] = &["st.fetch(", "st.pre("];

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

fn cut(g: &mut Gen<'_, M6809>, name: &str, a: &[V]) -> R<Option<V>> {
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
            let gd = g.gd();
            match g.guard.s.clone() {
                Some((s, _)) => g.dy(K::Bits(8), format!("st.read_if(b, {at}, {gd}, ({s}))")),
                None => g.dy(K::Bits(8), format!("st.read(b, {at}, {gd})")),
            }
        }
        "MemWrite" => {
            let at = g.dx(&a[0])?;
            let x = g.dx(&a[1])?;
            let gd = g.gd();
            g.effect(format!("st.write(b, {at}, {x}, {gd});"));
            V::Unit
        }
        "Idle" => {
            let n = g.cint(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.idle(b, {n}, {gd});"));
            V::Unit
        }
        "Consume" => {
            let at = g.sx(&a[0])?;
            g.effect(format!("st.consumed({at});"));
            V::Unit
        }
        "Skip" => {
            g.effect("st.skip(b);".to_string());
            g.st(K::Bits(16), "st.pre()".to_string(), 0)
        }
        "WaitCwai" => g.dy(K::Bits(16), "st.wait_cwai(b)".to_string()),
        "WaitSync" => {
            g.effect("st.wait_sync(b);".to_string());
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
        _ => return Ok(None),
    };
    Ok(Some(v))
}
