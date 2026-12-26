//! The cut line of the 6502 model: the Sail functions declared with `val`
//! and no body in `mos6502.sail`, which the generator replaces with calls
//! into the template's `St` (`cpus/mos6502/src/lift/rt.rs`).
//!
//! - STATE: the guest registers below, through `st.get` and `st.set`. PC is
//!   the instruction's address, known at lift time; in an interrupt entry
//!   it is the address the interrupt returns to, a run-time value
//!   (`st.ret`).
//! - FETCH: `MemFetch`, the instruction's own bytes, known at lift time,
//!   with the cycle of their fetch recorded; in a live template (`LIVE`) an
//!   operand byte is read from memory in its cycle when the instruction runs
//!   (`st.live`), the opcode stays as lifted; `MemOperand`, an instruction
//!   byte read from memory in its cycle when the instruction runs.
//! - BUS: `MemRead` and `MemWrite`, at the cycle the model gives. A read
//!   under a lift-time condition is `st.read_if` with that condition, as
//!   the read is a value the template binds whether or not it happens.
//! - CLOCK: `Cycles`, the instruction's total.
//! - CTRL: `BranchTo` and `Decide` (the bus cycles after a decision lift
//!   as a block of their own, which `St` handles from the condition).
//! - JAM: `Jam`, `Stop` and `Wait`, the per-CPU layer's stops (JAM, WDC
//!   STP and WAI).
//! - POLL: `PollWith`, the I flag the interrupt poll at the end of the
//!   instruction sees (CLI, SEI and PLP), a call into the per-CPU layer.
//! - PHYS: `PhysRead` and `PhysWrite`, the HuC6280's bus cycles at a 21-bit
//!   physical address (after its MMU), as `MemRead` and `MemWrite`.
//! - LOOP: `Loop`, a decision whose taken path is the block itself (the
//!   HuC6280 block transfers), and `Tick`, the cycle the clock has reached.
//! - VARIANT: the model's `Variant`, fixed per template set
//!   (`Variant::set`).

use std::cell::Cell;

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

use relift_cpu_mos6502::{Group, Variant};

thread_local! {
    /// The group of the template being generated.
    pub static GROUP: Cell<Group> = const { Cell::new(Group::Base) };
    /// The variant of the template being generated.
    pub static VARIANT: Cell<Variant> = const { Cell::new(Variant::Nmos) };
    /// Whether the template reads its operand bytes when it runs.
    pub static LIVE: Cell<bool> = const { Cell::new(false) };
}

/// The 6502 layer of the evaluator. `err` keeps a failure of `Begin`.
#[derive(Default)]
pub struct Mos6502 {
    err: Option<String>,
}

/// The guest registers and their widths, in the order of
/// `cpus/mos6502/src/regs.rs`, whose constants are these names.
const REGS: &[(&str, u32)] = &[
    ("A", 8),
    ("X", 8),
    ("Y", 8),
    ("S", 8),
    ("FN", 1),
    ("FV", 1),
    ("FD", 1),
    ("FI", 1),
    ("FZ", 1),
    ("FC", 1),
    ("EA", 16),
    ("DL", 8),
    ("FT", 1),
    ("SPD", 1),
    ("MPR0", 8),
    ("MPR1", 8),
    ("MPR2", 8),
    ("MPR3", 8),
    ("MPR4", 8),
    ("MPR5", 8),
    ("MPR6", 8),
    ("MPR7", 8),
];

/// Every cut function.
pub const CUT: &[&str] = &[
    "MemFetch",
    "MemOperand",
    "MemRead",
    "MemWrite",
    "Cycles",
    "BranchTo",
    "Decide",
    "Jam",
    "Stop",
    "Wait",
    "PollWith",
    "PhysRead",
    "PhysWrite",
    "Loop",
    "Tick",
];

impl Cpu for Mos6502 {
    fn cut(g: &mut Gen<'_, Mos6502>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(g: &mut Gen<'_, Mos6502>, name: &str) -> Option<R<V>> {
        match name {
            "PC" if GROUP.with(Cell::get) == Group::Accept => {
                g.used_cut.insert("STATE");
                Some(Ok(g.dy(K::Bits(16), "st.ret(b)")))
            }
            "PC" => Some(Ok(V::S(K::Bits(16), "st.pc()".into(), 0))),
            "Variant" => Some(Ok(V::Bits(8, u128::from(VARIANT.with(Cell::get).set())))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, Mos6502>, name: &str) -> Option<R<V>> {
        let (reg, width) = REGS.iter().find(|(r, _)| *r == name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(*width), format!("st.get(b, regs::{reg})"))))
    }

    fn assign_reg(g: &mut Gen<'_, Mos6502>, name: &str, v: &V) -> Option<R<()>> {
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

impl Stage for Mos6502 {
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

fn cut(g: &mut Gen<'_, Mos6502>, name: &str, a: &[V]) -> R<Option<V>> {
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
            if LIVE.with(Cell::get) {
                g.dy(K::Bits(8), format!("st.live(b, {at}, {k}, {gd})"))
            } else {
                g.st(K::Bits(8), format!("st.fetch({at})"), 0)
            }
        }
        "MemRead" | "PhysRead" => {
            let at = g.dx(&a[0])?;
            let k = g.cint(&a[1])?;
            let gd = g.gd();
            match g.guard.s.clone() {
                Some((s, _)) => g.dy(K::Bits(8), format!("st.read_if(b, {at}, {k}, {gd}, ({s}))")),
                None => g.dy(K::Bits(8), format!("st.read(b, {at}, {k}, {gd})")),
            }
        }
        "MemOperand" => {
            let at = g.sx(&a[0])?;
            let k = g.cint(&a[1])?;
            let gd = g.gd();
            let on = g.guard.s.clone().map_or("true".into(), |(s, _)| s);
            g.dy(
                K::Bits(8),
                format!("st.operand(b, {at}, {k}, {gd}, ({on}))"),
            )
        }
        "MemWrite" | "PhysWrite" => {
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
        "Decide" => {
            let c = g.bitify(&a[0])?;
            let c = g.dx(&c)?;
            g.dy(K::Bool, format!("st.decide(b, {c})"))
        }
        "Loop" => {
            let c = g.bitify(&a[0])?;
            let c = g.dx(&c)?;
            g.dy(K::Bool, format!("st.decide_loop(b, {c})"))
        }
        "Tick" => {
            let n = g.cint(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.tick_to(b, {n}, {gd});"));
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
                format!("Target::Const(({}) as u16)", g.sx(&a[0])?)
            };
            g.effect(format!("st.branch(b, {target}, Kind::{kind}, {gd});"));
            V::Unit
        }
        "Stop" => {
            let gd = g.gd();
            g.effect(format!("st.stop(b, {gd});"));
            V::Unit
        }
        "Wait" => {
            let gd = g.gd();
            g.effect(format!("st.wait(b, {gd});"));
            V::Unit
        }
        "PollWith" => {
            let i = g.dx(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.poll(b, {i}, {gd});"));
            V::Unit
        }
        _ => {
            let gd = g.gd();
            g.effect(format!("st.jam(b, {gd});"));
            V::Unit
        }
    };
    Ok(Some(v))
}
