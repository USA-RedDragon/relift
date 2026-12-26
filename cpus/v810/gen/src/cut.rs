//! The V810 cut line: the Sail functions declared with `val` and no body in
//! `cpus/v810/sail/v810.sail`, which the generator replaces with calls into
//! the template's `St` (`cpus/v810/src/lift/rt.rs`).
//!
//! - REG: `rGPR` and `wGPR`, r0 to r31 (`st.r`, `st.set_r`).
//! - STATE: the model registers below, through `st.get` and `st.set`. PC
//!   is the address of the instruction being lifted (`st.pc()`), known at
//!   lift time.
//! - BUS: `MemRead8/16/32` and `MemWrite8/16/32`, little-endian.
//! - IO: `IoRead8/16/32` and `IoWrite8/16/32`, the I/O space.
//! - TIME: `Cycles`, cycles added to the clock where the model charges
//!   them.
//! - BUS: also `WideBus`, whether the machine's bus takes a word in one
//!   access (`st.wide_bus`).
//! - CACHE: `Fetch`, the instruction's fetch charged by the per-CPU
//!   layer's model of the instruction cache (`st.fetch`), and
//!   `CacheControl`, a CHCW write's clear, dump or restore
//!   (`st.cache_control`).
//! - CTRL: `BranchTo`, the block's exit.
//! - STOP: `V810_Halt` and `V810_Fatal`, the per-CPU layer, and `Fatal`, a
//!   fatal exception the runtime finishes.
//! - ENTRY: `EntryReturn`, the address an entry block saves.
//! - FP: the IEEE single and double primitives (`F32`, `F64`, `F32to64`,
//!   `F64to32`, `I32toF32`, `I32toF64`, `F32toI32`), as IR `FpOp`s.

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

/// The V810 layer of the evaluator.
#[derive(Default)]
pub struct V810;

/// Model registers that are guest state: name, `regs` constant and width.
pub const SLOTS: &[(&str, &str, u32)] = &[
    ("Z", "Z", 1),
    ("S", "S", 1),
    ("OV", "OV", 1),
    ("CY", "CY", 1),
    ("FPF", "FPF", 6),
    ("ID", "ID", 1),
    ("AE", "AE", 1),
    ("EP", "EP", 1),
    ("NP", "NP", 1),
    ("IL", "IL", 4),
    ("EIPC", "EIPC", 32),
    ("EIPSW", "EIPSW", 32),
    ("FEPC", "FEPC", 32),
    ("FEPSW", "FEPSW", 32),
    ("ECR", "ECR", 32),
    ("PIR", "PIR", 32),
    ("TKCW", "TKCW", 32),
    ("CHCW", "CHCW", 32),
    ("ADTRE", "ADTRE", 32),
    ("LastOp", "LASTOP", 3),
];

/// Every cut function with its key in the template's doc line.
const CUT: &[(&str, &str)] = &[
    ("rGPR", "REG"),
    ("wGPR", "REG"),
    ("MemRead8", "BUS"),
    ("MemRead16", "BUS"),
    ("MemRead32", "BUS"),
    ("MemWrite8", "BUS"),
    ("MemWrite16", "BUS"),
    ("MemWrite32", "BUS"),
    ("IoRead8", "IO"),
    ("IoRead16", "IO"),
    ("IoRead32", "IO"),
    ("IoWrite8", "IO"),
    ("IoWrite16", "IO"),
    ("IoWrite32", "IO"),
    ("Cycles", "TIME"),
    ("WideBus", "BUS"),
    ("Fetch", "CACHE"),
    ("CacheControl", "CACHE"),
    ("BranchTo", "CTRL"),
    ("V810_Halt", "STOP"),
    ("V810_Fatal", "STOP"),
    ("Fatal", "STOP"),
    ("EntryReturn", "ENTRY"),
    ("F32", "FP"),
    ("F64", "FP"),
    ("F32to64", "FP"),
    ("F64to32", "FP"),
    ("I32toF32", "FP"),
    ("I32toF64", "FP"),
    ("F32toI32", "FP"),
];

/// Checks that every St slot the cut emits is a register of the lifter's
/// file with the width the cut gives it.
pub fn check_slots() -> Result<(), String> {
    for (model, s, w) in SLOTS {
        let lower = s.to_ascii_lowercase();
        let decl = relift_cpu_v810::regs::DECLS
            .iter()
            .find(|d| d.name == lower)
            .ok_or_else(|| format!("{model}: no register {lower} in relift_cpu_v810::regs"))?;
        if decl.width.bits() != *w {
            return Err(format!(
                "{model}: regs::{s} is {} bits, the cut writes {w}",
                decl.width.bits()
            ));
        }
    }
    Ok(())
}

fn reg_no(v: &V) -> R<String> {
    match v {
        V::Bits(_, x) => Ok(format!("{x}u32")),
        V::Int(i) => Ok(format!("{i}u32")),
        V::S(_, e, _) => Ok(format!("(({e}) as u32)")),
        _ => fail(format!("register number {v:?}")),
    }
}

impl Cpu for V810 {
    fn cut(g: &mut Gen<'_, V810>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(_g: &mut Gen<'_, V810>, name: &str) -> Option<R<V>> {
        match name {
            "PC" => Some(Ok(V::S(K::Bits(32), "st.pc()".into(), 0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, V810>, name: &str) -> Option<R<V>> {
        let (_, s, w) = SLOTS.iter().find(|(n, _, _)| *n == name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(*w), format!("st.get(b, regs::{s})"))))
    }

    fn assign_reg(g: &mut Gen<'_, V810>, name: &str, v: &V) -> Option<R<()>> {
        let (_, s, _) = SLOTS.iter().find(|(n, _, _)| *n == name)?;
        g.used_cut.insert("STATE");
        Some((|| {
            let v = g.bitify(v)?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::{s}, {x}, {gd});"));
            Ok(())
        })())
    }
}

impl Stage for V810 {
    const PURE_READS: &'static [&'static str] = &["st.r(", "st.ret(", "st.pc(", "st.f"];
}

fn size_of(name: &str) -> u32 {
    match name.trim_start_matches(|c: char| c.is_ascii_alphabetic()) {
        "8" => 1,
        "16" => 2,
        _ => 4,
    }
}

/// A dynamic operand of a primitive.
fn operand(g: &mut Gen<'_, V810>, v: &V) -> R<String> {
    let v = g.bitify(v)?;
    Ok(g.dx(&v)?.to_string())
}

fn cut(g: &mut Gen<'_, V810>, name: &str, a: &[V]) -> R<Option<V>> {
    let Some(&(_, key)) = CUT.iter().find(|(c, _)| *c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "rGPR" => {
            let n = reg_no(&a[0])?;
            g.dy(K::Bits(32), format!("st.r(b, {n})"))
        }
        "wGPR" => {
            let n = reg_no(&a[0])?;
            let x = operand(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set_r(b, {n}, {x}, {gd});"));
            V::Unit
        }
        "MemRead8" | "MemRead16" | "MemRead32" | "IoRead8" | "IoRead16" | "IoRead32" => {
            let size = size_of(name);
            let f = if name.starts_with("Io") {
                "io_read"
            } else {
                "read"
            };
            let x = operand(g, &a[0])?;
            let gd = g.gd();
            let call = format!("st.{f}(b, {x}, {size}, {gd})");
            match g.guard.s.clone() {
                None => g.dy(K::Bits(size * 8), call),
                Some((s, _)) => g.dy(
                    K::Bits(size * 8),
                    format!(
                        "if {s} {{ {call} }} else {{ b.konst(Width::new({}), 0) }}",
                        size * 8
                    ),
                ),
            }
        }
        "MemWrite8" | "MemWrite16" | "MemWrite32" | "IoWrite8" | "IoWrite16" | "IoWrite32" => {
            let size = size_of(name);
            let f = if name.starts_with("Io") {
                "io_write"
            } else {
                "write"
            };
            let x = operand(g, &a[0])?;
            let y = operand(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.{f}(b, {x}, {size}, {y}, {gd});"));
            V::Unit
        }
        "Cycles" => {
            let n = g.cint(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.cycles(b, {n}, {gd});"));
            V::Unit
        }
        "Fetch" => {
            let gd = g.gd();
            g.effect(format!("st.fetch(b, {gd});"));
            V::Unit
        }
        "CacheControl" => {
            let x = operand(g, &a[0])?;
            let gd = g.gd();
            g.effect(format!("st.cache_control(b, {x}, {gd});"));
            V::Unit
        }
        "WideBus" => {
            let x = operand(g, &a[0])?;
            g.dy(K::Bits(1), format!("st.wide_bus(b, {x})"))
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
        "V810_Halt" => {
            let gd = g.gd();
            g.effect(format!("st.halt(b, {gd});"));
            V::Unit
        }
        "V810_Fatal" => {
            let gd = g.gd();
            g.effect(format!("st.stop(b, {gd});"));
            V::Unit
        }
        "Fatal" => {
            let c = operand(g, &a[0])?;
            let r = operand(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.fatal(b, {c}, {r}, {gd});"));
            V::Unit
        }
        "EntryReturn" => g.dy(K::Bits(32), "st.ret(b)".to_string()),
        "F32" | "F64" => {
            let k = g.cint(&a[0])?;
            let x = operand(g, &a[1])?;
            let y = operand(g, &a[2])?;
            let f = name.to_ascii_lowercase();
            let w = if name == "F32" { 32 } else { 64 };
            g.dy(K::Bits(w), format!("st.{f}(b, {k}, {x}, {y})"))
        }
        "F32to64" | "F64to32" | "I32toF32" | "I32toF64" => {
            let x = operand(g, &a[0])?;
            let f = name.to_ascii_lowercase();
            let w = if name.ends_with("64") { 64 } else { 32 };
            g.dy(K::Bits(w), format!("st.{f}(b, {x})"))
        }
        "F32toI32" => {
            let x = operand(g, &a[0])?;
            let t = g.cint(&a[1])?;
            g.dy(K::Bits(32), format!("st.f32toi32(b, {x}, {t})"))
        }
        _ => unreachable!(),
    };
    Ok(Some(v))
}
