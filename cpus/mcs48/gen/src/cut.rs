//! The cut line of the 8048 model: the Sail functions declared with `val`
//! and no body in `mcs48.sail`, which the generator replaces with calls
//! into the template's `St` (`cpus/mcs48/src/lift/rt.rs`).
//!
//! - STATE: the guest registers below, through `st.get` and `st.set`. PC is
//!   the instruction's address, known at lift time; in an interrupt entry
//!   it is the address the interrupt returns to, a run-time value
//!   (`st.ret`).
//! - FETCH: `MemFetch`, the instruction's own bytes, known at lift time,
//!   with the machine cycle of their fetch recorded.
//! - BUS: `MemRead` and `MemWrite`, at the machine cycle the model gives:
//!   internal RAM, external data memory, program memory reads, the ports
//!   and the test pins, all at their bus address.
//! - RAM: `RamMask`, the internal RAM size less one, known at lift time.
//! - CLOCK: `Cycles`, the instruction's total in machine cycles.
//! - CTRL: `BranchTo`.

use std::cell::Cell;

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

use relift_cpu_mcs48::Group;

thread_local! {
    /// The group of the template being generated.
    pub static GROUP: Cell<Group> = const { Cell::new(Group::Base) };
}

/// The 8048 layer of the evaluator. `err` keeps a failure of `Begin`.
#[derive(Default)]
pub struct Mcs48 {
    err: Option<String>,
}

/// The guest registers and their widths, in the order of
/// `cpus/mcs48/src/regs.rs`, whose constants are these names.
const REGS: &[(&str, u32)] = &[
    ("A", 8),
    ("CY", 1),
    ("AC", 1),
    ("F0", 1),
    ("BS", 1),
    ("SP", 3),
    ("F1", 1),
    ("MB", 1),
    ("IIP", 1),
    ("XIE", 1),
    ("TIE", 1),
    ("TF", 1),
    ("TOVF", 1),
    ("TEN", 1),
    ("CEN", 1),
    ("PRE", 5),
    ("T", 8),
    ("T1H", 8),
    ("P1", 8),
    ("P2", 8),
];

/// Every cut function.
pub const CUT: &[&str] = &[
    "MemFetch", "MemRead", "MemWrite", "RamMask", "Cycles", "BranchTo",
];

impl Cpu for Mcs48 {
    fn cut(g: &mut Gen<'_, Mcs48>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(g: &mut Gen<'_, Mcs48>, name: &str) -> Option<R<V>> {
        match name {
            "PC" if GROUP.with(Cell::get) == Group::Accept => {
                g.used_cut.insert("STATE");
                Some(Ok(g.dy(K::Bits(12), "st.ret(b)")))
            }
            "PC" => Some(Ok(V::S(K::Bits(12), "st.pc()".into(), 0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, Mcs48>, name: &str) -> Option<R<V>> {
        let (reg, width) = REGS.iter().find(|(r, _)| *r == name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(*width), format!("st.get(b, regs::{reg})"))))
    }

    fn assign_reg(g: &mut Gen<'_, Mcs48>, name: &str, v: &V) -> Option<R<()>> {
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

impl Stage for Mcs48 {
    const PURE_READS: &'static [&'static str] = &["st.fetch(", "st.ram_mask("];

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

fn cut(g: &mut Gen<'_, Mcs48>, name: &str, a: &[V]) -> R<Option<V>> {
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
        "RamMask" => g.st(K::Bits(8), "st.ram_mask()", 0),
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
