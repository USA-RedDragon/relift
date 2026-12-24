//! The cut line of the TLCS-900/H model: the Sail functions declared with
//! `val` and no body in `tlcs900h.sail`, which the generator replaces with
//! calls into the template's `St` (`cpus/tlcs900h/src/lift/rt.rs`).
//!
//! - STATE: the guest registers below, through `st.get` and `st.set`. PC is
//!   the instruction's address, known at lift time; in an interrupt entry
//!   it is the address the interrupt returns to, a run-time value
//!   (`st.ret`).
//! - PAGE: the model's `Page`, fixed per template.
//! - FETCH: `MemFetch`, the instruction's own bytes, known at lift time.
//! - BUS: `MemRead` and `MemWrite` of 1, 2 or 4 bytes at the clock the
//!   model gives, which may depend on the addressing mode the bytes name,
//!   and the stack's `StackRead` and `StackWrite`.
//! - CLOCK: `Cycles`, the instruction's total; `SpendIf`, clocks under a
//!   run-time condition; `Resume`, the condition that the instruction goes
//!   on with a repeat.
//! - CTRL: `BranchAt` (at a clock count) and `Decide` (a conditional `CALL`
//!   or `RET` lifts as two blocks, which `St` handles from the condition).
//! - HALT: `TLCS_Halt`, the per-CPU layer.
//! - REGFILE: `GetR32`, `SetR32` (the live registers by 3-bit number) and
//!   `GetBank`, `SetBank` (the stored banks), whose numbers are known at
//!   lift time; through `st.get` and `st.set` like STATE.
//! - MODE: `ModeSet` ends a mode template (its address, clocks, next byte
//!   and LDAR form); `ModeEA`, `ModeClk`, `ModeNext` and `ModeLdar` read
//!   them in the opcode's template.

use std::cell::Cell;

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

use relift_cpu_tlcs900h::Group;

thread_local! {
    /// The group of the template being generated.
    pub static GROUP: Cell<Group> = const { Cell::new(Group::Base) };
}

/// The TLCS-900/H layer of the evaluator. `err` keeps a failure of `Begin`.
#[derive(Default)]
pub struct Tlcs {
    err: Option<String>,
}

/// The guest registers and their widths, in the order of
/// `cpus/tlcs900h/src/regs.rs`, whose constants are these names in upper
/// case.
const REGS: &[(&str, u32)] = &[
    ("XWA", 32),
    ("XBC", 32),
    ("XDE", 32),
    ("XHL", 32),
    ("XIX", 32),
    ("XIY", 32),
    ("XIZ", 32),
    ("XSP", 32),
    ("B0XWA", 32),
    ("B0XBC", 32),
    ("B0XDE", 32),
    ("B0XHL", 32),
    ("B1XWA", 32),
    ("B1XBC", 32),
    ("B1XDE", 32),
    ("B1XHL", 32),
    ("B2XWA", 32),
    ("B2XBC", 32),
    ("B2XDE", 32),
    ("B2XHL", 32),
    ("B3XWA", 32),
    ("B3XBC", 32),
    ("B3XDE", 32),
    ("B3XHL", 32),
    ("RFP", 2),
    ("IFF", 3),
    ("SF", 1),
    ("ZF", 1),
    ("HF", 1),
    ("VF", 1),
    ("NF", 1),
    ("CF", 1),
    ("SA", 1),
    ("ZA", 1),
    ("HA", 1),
    ("VA", 1),
    ("NA", 1),
    ("CA", 1),
    ("DMAS0", 32),
    ("DMAS1", 32),
    ("DMAS2", 32),
    ("DMAS3", 32),
    ("DMAD0", 32),
    ("DMAD1", 32),
    ("DMAD2", 32),
    ("DMAD3", 32),
    ("DMAM0", 32),
    ("DMAM1", 32),
    ("DMAM2", 32),
    ("DMAM3", 32),
    ("INTNEST", 16),
    ("REP", 1),
];

/// Every cut function.
pub const CUT: &[&str] = &[
    "MemFetch",
    "MemRead",
    "MemWrite",
    "StackRead",
    "StackWrite",
    "SpendIf",
    "Resume",
    "Cycles",
    "BranchAt",
    "Decide",
    "TLCS_Halt",
    "GetR32",
    "SetR32",
    "GetBank",
    "SetBank",
    "ModeSet",
    "ModeEA",
    "ModeClk",
    "ModeNext",
    "ModeLdar",
];

impl Cpu for Tlcs {
    fn cut(g: &mut Gen<'_, Tlcs>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(g: &mut Gen<'_, Tlcs>, name: &str) -> Option<R<V>> {
        let group = GROUP.with(Cell::get);
        match name {
            "PC" if group == Group::Accept => {
                g.used_cut.insert("STATE");
                Some(Ok(g.dy(K::Bits(24), "st.ret(b)")))
            }
            "PC" => Some(Ok(V::S(K::Bits(24), "st.pc()".into(), 0))),
            "Page" => Some(Ok(V::Bits(4, group as u128))),
            "Clk" => Some(Ok(V::Bits(16, 0))),
            "Ldar" => Some(Ok(V::Bits(1, 0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, Tlcs>, name: &str) -> Option<R<V>> {
        let (reg, width) = REGS.iter().find(|(r, _)| *r == name)?;
        let reg = reg.to_ascii_uppercase();
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(*width), format!("st.get(b, regs::{reg})"))))
    }

    fn assign_reg(g: &mut Gen<'_, Tlcs>, name: &str, v: &V) -> Option<R<()>> {
        let reg = REGS
            .iter()
            .find(|(r, _)| *r == name)?
            .0
            .to_ascii_uppercase();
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

impl Stage for Tlcs {
    const PURE_READS: &'static [&'static str] = &[
        "st.fetch(",
        "st.mode_clk(",
        "st.mode_next(",
        "st.mode_ldar(",
    ];

    fn setup(g: &mut Gen<'_, Self>) {
        if !matches!(GROUP.with(Cell::get), Group::Accept | Group::Mode) {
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

/// A clock count or size: a constant, or a lift-time value.
fn count(g: &Gen<'_, Tlcs>, v: &V) -> R<String> {
    Ok(match v {
        V::Int(i) => format!("{i}u32"),
        _ => format!("(({}) as u32)", g.sx(v)?),
    })
}

/// A register number as an index expression.
fn index(g: &Gen<'_, Tlcs>, v: &V) -> R<String> {
    Ok(match v {
        V::Bits(_, k) => format!("{k}"),
        _ => format!("(({}) as usize)", g.sx(v)?),
    })
}

fn cut(g: &mut Gen<'_, Tlcs>, name: &str, a: &[V]) -> R<Option<V>> {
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
        "MemRead" | "StackRead" => {
            let at = g.dx(&a[0])?;
            let size = count(g, &a[1])?;
            let t = count(g, &a[2])?;
            let gd = g.gd();
            let f = if name == "StackRead" {
                "read_stack"
            } else {
                "read"
            };
            g.dy(K::Bits(32), format!("st.{f}(b, {at}, {size}, {t}, {gd})"))
        }
        "MemWrite" | "StackWrite" => {
            let at = g.dx(&a[0])?;
            let x = g.dx(&a[1])?;
            let size = count(g, &a[2])?;
            let t = count(g, &a[3])?;
            let gd = g.gd();
            let f = if name == "StackWrite" {
                "write_stack"
            } else {
                "write"
            };
            g.effect(format!("st.{f}(b, {at}, {x}, {size}, {t}, {gd});"));
            V::Unit
        }
        "SpendIf" => {
            let c = g.bitify(&a[0])?;
            let c = g.dx(&c)?;
            let n = count(g, &a[1])?;
            let t = count(g, &a[2])?;
            let gd = g.gd();
            g.effect(format!("st.spend_if(b, {c}, {n}, {t}, {gd});"));
            V::Unit
        }
        "Resume" => {
            let c = g.bitify(&a[0])?;
            let c = g.dx(&c)?;
            g.effect(format!("st.resume({c});"));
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
        "BranchAt" => {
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
            let clk = count(g, &a[2])?;
            g.effect(format!(
                "st.branch(b, {target}, Kind::{kind}, {clk}, {gd});"
            ));

            V::Unit
        }
        "GetR32" => {
            let i = index(g, &a[0])?;
            g.dy(K::Bits(32), format!("st.get(b, regs::R32[{i}])"))
        }
        "SetR32" => {
            let i = index(g, &a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::R32[{i}], {x}, {gd});"));
            V::Unit
        }
        "GetBank" => {
            let n = index(g, &a[0])?;
            let i = index(g, &a[1])?;
            g.dy(
                K::Bits(32),
                format!("st.get(b, regs::BANKS[4 * {n} + {i}])"),
            )
        }
        "SetBank" => {
            let n = index(g, &a[0])?;
            let i = index(g, &a[1])?;
            let v = g.bitify(&a[2])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::BANKS[4 * {n} + {i}], {x}, {gd});"));
            V::Unit
        }
        "ModeSet" => {
            let ea = g.dx(&a[0])?;
            let clk = count(g, &a[1])?;
            let next = count(g, &a[2])?;
            let ldar = g.sx(&a[3])?;
            g.effect(format!("st.mode_set({ea}, {clk}, {next}, ({ldar}) != 0);"));
            V::Unit
        }
        "ModeEA" => g.dy(K::Bits(32), "st.ea(b)"),
        "ModeClk" => g.st(K::Bits(16), "st.mode_clk()", 0),
        "ModeNext" => g.st(K::Bits(24), "st.mode_next()", 0),
        "ModeLdar" => g.st(K::Bits(1), "st.mode_ldar()", 0),
        _ => {
            let gd = g.gd();
            g.effect(format!("st.halt(b, {gd});"));
            V::Unit
        }
    };
    Ok(Some(v))
}
