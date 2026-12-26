//! The cut line of the V30MZ model: the Sail functions declared with `val`
//! and no body in `x86-16.sail`, which the generator replaces with calls
//! into the template's `St` (`cpus/x86/v30mz/src/lift/rt.rs`).
//!
//! - STATE: the guest registers below, through `st.get` and `st.set`. PC is
//!   the IP of the opcode byte and CSB the code segment, both known at lift
//!   time; in an interrupt entry PC is the IP the interrupt returns to, a
//!   run-time value (`st.ret`).
//! - PREFIX: PreRep and PreReps, what the prefix bytes leave, and SegOf, the
//!   segment register number of the override prefix; known at lift time.
//! - FETCH: `MemFetch`, the instruction's own bytes, known at lift time.
//! - BUS: `MemRead` and `MemWrite` of a byte at a segment register number
//!   (known at lift time; 7 is no segment) and an offset, and
//!   `PortRead` and `PortWrite` of a byte at a port, at the clock the model
//!   gives; the second flag marks a word's second byte.
//! - CLOCK: `Cycles`, the instruction's total; `SpendIf`, clocks under a
//!   run-time condition.
//! - CTRL: `BranchAt` (at a clock count), `Decide` (a run-time condition
//!   whose taken path has bus accesses lifts as two blocks) and `Again`
//!   (a repeated string instruction runs once more).
//! - HALT: `V30_Halt`, the per-CPU layer.
//! - VARIANT: `variant()`, the CPU the templates are generated for,
//!   fixed at lift time (a constant of the model's `Variant` enum).
//! - REGFILE: `GetR8`, `SetR8`, `GetR16`, `SetR16`, `GetSeg`, `SetSeg`, the
//!   registers by a number known at lift time.

use std::cell::Cell;

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

use relift_cpu_x86_v30mz::Group;

thread_local! {
    /// The group of the template being generated.
    pub static GROUP: Cell<Group> = const { Cell::new(Group::Base) };
    /// The member of the model's `Variant` enum the templates are for.
    pub static VARIANT: Cell<&'static str> = const { Cell::new("V30MZ") };
}

/// The V30MZ layer of the evaluator. `err` keeps a failure of `Begin`.
#[derive(Default)]
pub struct V30 {
    err: Option<String>,
}

/// The guest registers and their widths, in the order of
/// `cpus/x86/v30mz/src/regs.rs`, whose constants are these names.
const REGS: &[(&str, u32)] = &[
    ("AX", 16),
    ("CX", 16),
    ("DX", 16),
    ("BX", 16),
    ("SP", 16),
    ("BP", 16),
    ("SI", 16),
    ("DI", 16),
    ("ES", 16),
    ("CS", 16),
    ("SS", 16),
    ("DS", 16),
    ("CY", 1),
    ("P", 1),
    ("AC", 1),
    ("Z", 1),
    ("S", 1),
    ("BRK", 1),
    ("IE", 1),
    ("DIR", 1),
    ("V", 1),
    ("MD", 1),
    ("REP", 1),
    ("BCDI", 8),
    ("BCDNZ", 1),
    ("BCDCY", 1),
    ("BITFIELD", 64),
];

/// Every cut function.
pub const CUT: &[&str] = &[
    "MemFetch",
    "MemRead",
    "MemWrite",
    "PortRead",
    "PortWrite",
    "SpendIf",
    "Cycles",
    "BranchAt",
    "Decide",
    "Again",
    "V30_Halt",
    "GetR8",
    "SetR8",
    "GetR16",
    "SetR16",
    "GetSeg",
    "SetSeg",
    "SegOf",
    "variant",
];

impl Cpu for V30 {
    fn cut(g: &mut Gen<'_, V30>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(g: &mut Gen<'_, V30>, name: &str) -> Option<R<V>> {
        let group = GROUP.with(Cell::get);
        match name {
            "PC" if group == Group::Accept => {
                g.used_cut.insert("STATE");
                Some(Ok(g.dy(K::Bits(16), "st.ret(b)")))
            }
            "PC" => Some(Ok(V::S(K::Bits(16), "st.pc()".into(), 0))),
            "CSB" => Some(Ok(V::S(K::Bits(16), "st.cs()".into(), 0))),
            "PreRep" => {
                g.used_cut.insert("PREFIX");
                let width = if VARIANT.with(|v| v.get() == "V30") {
                    3
                } else {
                    2
                };
                Some(Ok(V::S(K::Bits(width), "st.pre_rep()".into(), 0)))
            }
            "PreReps" => {
                g.used_cut.insert("PREFIX");
                Some(Ok(V::S(K::Int, "st.pre_reps()".into(), 0)))
            }
            "Clk" => Some(Ok(V::Int(0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, V30>, name: &str) -> Option<R<V>> {
        let (reg, width) = REGS.iter().find(|(r, _)| *r == name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(*width), format!("st.get(b, regs::{reg})"))))
    }

    fn assign_reg(g: &mut Gen<'_, V30>, name: &str, v: &V) -> Option<R<()>> {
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

impl Stage for V30 {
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

/// A clock count as `rt::at` takes it: the literal, or the lift-time value
/// that `rt::at` converts.
fn raw_count(g: &Gen<'_, V30>, v: &V) -> R<String> {
    Ok(match v {
        V::Int(i) => format!("{i}u32"),
        _ => g.sx(v)?,
    })
}

/// A clock count: a constant, or a lift-time integer through `rt::clk`
/// (a call, not a cast: a cast per access makes clippy's cast lints
/// quadratic on templates this long).
fn count(g: &Gen<'_, V30>, v: &V) -> R<String> {
    Ok(match v {
        V::Int(i) => format!("{i}u32"),
        _ => format!("rt::clk({})", g.sx(v)?),
    })
}

/// The static condition of the current path, for a cut call with an effect
/// that gives a value (the generator writes such a call unconditionally).
fn live(g: &Gen<'_, V30>) -> String {
    match &g.guard.s {
        Some((e, _)) if e.chars().all(|c| c.is_ascii_alphanumeric() || c == '_') => e.to_string(),
        Some((e, _)) => format!("({e})"),
        None => "true".into(),
    }
}

/// A register number as an index expression (through `rt::idx`, not a
/// cast, as for clock counts).
fn index(g: &Gen<'_, V30>, v: &V) -> R<String> {
    Ok(match v {
        V::Bits(_, k) => format!("{k}"),
        _ => format!("rt::idx({})", g.sx(v)?),
    })
}

/// The second-byte flag of an access, known at lift time.
fn second(g: &Gen<'_, V30>, v: &V) -> R<String> {
    Ok(match v {
        V::Bits(_, k) => format!("{k}u32"),
        _ => format!("(({}) as u32)", g.sx(v)?),
    })
}

fn cut(g: &mut Gen<'_, V30>, name: &str, a: &[V]) -> R<Option<V>> {
    let Some(&key) = CUT.iter().find(|c| **c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "MemFetch" => {
            let at = g.sx(&a[1])?;
            let t = count(g, &a[2])?;
            let gd = g.gd();
            g.effect(format!("st.fetched({at}, {t}, {gd});"));
            g.st(K::Bits(8), format!("st.fetch({at})"), 0)
        }
        "MemRead" => {
            let seg = index(g, &a[0])?;
            let off = g.dx(&a[1])?;
            let hi = second(g, &a[2])?;
            let t = raw_count(g, &a[3])?;
            let gd = g.gd();
            let l = live(g);
            g.dy(
                K::Bits(8),
                format!("st.read(b, {seg}, {off}, {hi}, rt::at({t}, {l}, {gd}))"),
            )
        }
        "MemWrite" => {
            let seg = index(g, &a[0])?;
            let off = g.dx(&a[1])?;
            let x = g.dx(&a[2])?;
            let hi = second(g, &a[3])?;
            let t = raw_count(g, &a[4])?;
            let gd = g.gd();
            g.effect(format!(
                "st.write(b, {seg}, {off}, {x}, {hi}, rt::at({t}, true, {gd}));"
            ));
            V::Unit
        }
        "PortRead" => {
            let port = g.dx(&a[0])?;
            let hi = second(g, &a[1])?;
            let t = raw_count(g, &a[2])?;
            let gd = g.gd();
            let l = live(g);
            g.dy(
                K::Bits(8),
                format!("st.port_in(b, {port}, {hi}, rt::at({t}, {l}, {gd}))"),
            )
        }
        "PortWrite" => {
            let port = g.dx(&a[0])?;
            let x = g.dx(&a[1])?;
            let hi = second(g, &a[2])?;
            let t = raw_count(g, &a[3])?;
            let gd = g.gd();
            g.effect(format!(
                "st.port_out(b, {port}, {x}, {hi}, rt::at({t}, true, {gd}));"
            ));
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
        "Cycles" => {
            let n = count(g, &a[0])?;
            let gd = g.gd();
            g.effect(format!("st.cycles(b, {n}, {gd});"));
            V::Unit
        }
        "Decide" => {
            let c = g.bitify(&a[0])?;
            let c = g.dx(&c)?;
            let l = live(g);
            g.dy(K::Bool, format!("st.decide(b, {c}, {l})"))
        }
        "Again" => {
            let c = g.bitify(&a[0])?;
            let c = g.dx(&c)?;
            let gd = g.gd();
            g.effect(format!("st.again(b, {c}, {gd});"));
            V::Unit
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
        "GetR8" => {
            let i = index(g, &a[0])?;
            g.dy(K::Bits(8), format!("st.get8(b, {i})"))
        }
        "SetR8" => {
            let i = index(g, &a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set8(b, {i}, {x}, {gd});"));
            V::Unit
        }
        "GetR16" => {
            let i = index(g, &a[0])?;
            g.dy(K::Bits(16), format!("st.get(b, regs::R16[{i}])"))
        }
        "SetR16" => {
            let i = index(g, &a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::R16[{i}], {x}, {gd});"));
            V::Unit
        }
        "GetSeg" => {
            let i = index(g, &a[0])?;
            g.dy(K::Bits(16), format!("st.get(b, regs::SEGS[{i}])"))
        }
        "SetSeg" => {
            let i = index(g, &a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::SEGS[{i}], {x}, {gd});"));
            V::Unit
        }
        "variant" => {
            let want = VARIANT.with(Cell::get);
            let Some(i) =
                g.m.enums
                    .get("Variant")
                    .and_then(|e| e.iter().position(|n| n == want))
            else {
                return fail(format!("the model has no variant {want}"));
            };
            V::Enum("Variant".into(), i)
        }
        "SegOf" => {
            let d = g.sx(&a[0])?;
            g.st(K::Bits(3), format!("st.seg_of({d})"), 0)
        }
        _ => {
            let gd = g.gd();
            g.effect(format!("st.halt(b, {gd});"));
            V::Unit
        }
    };
    Ok(Some(v))
}
