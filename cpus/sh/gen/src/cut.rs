//! The SuperH cut line: the Sail functions declared with `val` and no body
//! in `cpus/sh/sail/sh2.sail`, which the generator replaces with calls into
//! the template's `St` (`cpus/sh/src/lift/rt.rs`).
//!
//! - REG: `rGPR` and `wGPR`, R0 to R15 (`st.r`, `st.set_r`).
//! - STATE: the model registers below, through `st.get` and `st.set`. PC
//!   is the address of the instruction being lifted (`st.pc()`), known at
//!   lift time; in a delay slot it is the slot's.
//! - BUS: `MemRead8/16/32` and `MemWrite8/16/32`, values of a width; the
//!   `St` gives them the variant's byte order.
//! - TIME: `Cycles`, issue cycles added to the clock.
//! - CTRL: `BranchTo`, the block's exit.
//! - SLOT: `DelaySlot`, where the slot's template runs inline, with the
//!   address execution goes to after it, and `PCData`, the PC a
//!   PC-relative data operand reads, which depends on it.
//! - SLEEP: `SH_Sleep`, the per-CPU layer.
//! - ENTRY: `EntryReturn` and `EntryLevel`, the inputs of an entry block.
//! - BANK: `rBANK` and `wBANK`, the SH-4's other bank of R0 to R7
//!   (`st.bank`, `st.set_bank`).
//! - SYS: `SH4_Pref`, `SH4_Cache` and `SH4_Ldtlb`, the SH-4's cache and TLB
//!   operations, intrinsics the runtime implements.
//! - FPR: `rFR`, `wFR`, `rXF` and `wXF`, the SH-4's floating-point banks
//!   (`st.fr`, `st.set_fr`, `st.xf`, `st.set_xf`); `MemRead64` and
//!   `MemWrite64` move a pair.
//! - FPU: `FpMode`, the FPSCR mode bits the block is lifted for (a
//!   lift-time value), and `FpuCheck`, the guards every FPU instruction
//!   starts with (`st.fpu_check`).
//! - FP: the IEEE primitives (`F32`, `F64`, `Fma32`, `Fma64`, `Sqrt32`,
//!   `Sqrt64`, `F32to64`, `F64to32`, `I32toF32`, `I32toF64`, `F64toI32`),
//!   as IR `FpOp`s.

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

/// The SuperH layer of the evaluator.
#[derive(Default)]
pub struct Sh;

/// Model registers that are guest state: name, `regs` constant and width.
pub const SLOTS: &[(&str, &str, u32)] = &[
    ("T", "T", 1),
    ("S", "S", 1),
    ("Q", "Q", 1),
    ("M", "M", 1),
    ("IMASK", "IMASK", 4),
    ("GBR", "GBR", 32),
    ("VBR", "VBR", 32),
    ("MACH", "MACH", 32),
    ("MACL", "MACL", 32),
    ("PR", "PR", 32),
    ("MD", "MD", 1),
    ("RB", "RB", 1),
    ("BL", "BL", 1),
    ("FD", "FD", 1),
    ("SSR", "SSR", 32),
    ("SPC", "SPC", 32),
    ("SGR", "SGR", 32),
    ("DBR", "DBR", 32),
    ("TRA", "TRA", 32),
    ("EXPEVT", "EXPEVT", 32),
    ("INTEVT", "INTEVT", 32),
    ("FPSCR", "FPSCR", 32),
    ("FPUL", "FPUL", 32),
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
    ("Cycles", "TIME"),
    ("BranchTo", "CTRL"),
    ("DelaySlot", "SLOT"),
    ("PCData", "SLOT"),
    ("SH_Sleep", "SLEEP"),
    ("EntryReturn", "ENTRY"),
    ("EntryLevel", "ENTRY"),
    ("rBANK", "BANK"),
    ("wBANK", "BANK"),
    ("SH4_Pref", "SYS"),
    ("SH4_Cache", "SYS"),
    ("SH4_Ldtlb", "SYS"),
    ("rFR", "FPR"),
    ("wFR", "FPR"),
    ("rXF", "FPR"),
    ("wXF", "FPR"),
    ("MemRead64", "FPR"),
    ("MemWrite64", "FPR"),
    ("FpMode", "FPU"),
    ("FpuCheck", "FPU"),
    ("F32", "FP"),
    ("F64", "FP"),
    ("Fma32", "FP"),
    ("Fma64", "FP"),
    ("Sqrt32", "FP"),
    ("Sqrt64", "FP"),
    ("F32to64", "FP"),
    ("F64to32", "FP"),
    ("I32toF32", "FP"),
    ("I32toF64", "FP"),
    ("F64toI32", "FP"),
];

/// The conversions, in the order of `st.fcvt`'s kinds.
const CONVERSIONS: &[&str] = &["F32to64", "F64to32", "I32toF32", "I32toF64", "F64toI32"];

/// Checks that every St slot the cut emits is a register of the lifter's
/// file with the width the cut gives it.
pub fn check_slots() -> Result<(), String> {
    for (model, s, w) in SLOTS {
        let lower = s.to_ascii_lowercase();
        let decl = relift_cpu_sh::regs::SH4_DECLS
            .iter()
            .find(|d| d.name == lower)
            .ok_or_else(|| format!("{model}: no register {lower} in relift_cpu_sh::regs"))?;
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

impl Cpu for Sh {
    fn cut(g: &mut Gen<'_, Sh>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(_g: &mut Gen<'_, Sh>, name: &str) -> Option<R<V>> {
        match name {
            "PC" => Some(Ok(V::S(K::Bits(32), "st.pc()".into(), 0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, Sh>, name: &str) -> Option<R<V>> {
        let (_, s, w) = SLOTS.iter().find(|(n, _, _)| *n == name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(K::Bits(*w), format!("st.get(b, regs::{s})"))))
    }

    fn assign_reg(g: &mut Gen<'_, Sh>, name: &str, v: &V) -> Option<R<()>> {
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

impl Stage for Sh {
    const PURE_READS: &'static [&'static str] = &[
        "st.r(",
        "st.ret(",
        "st.level(",
        "st.pc(",
        "st.pc_data(",
        "st.bank(",
        "st.fr(",
        "st.xf(",
        "st.fp2(",
        "st.fma(",
        "st.sqrt(",
        "st.fcvt(",
    ];
}

fn size_of(name: &str) -> u32 {
    match name.trim_start_matches(|c: char| c.is_ascii_alphabetic()) {
        "8" => 1,
        "16" => 2,
        "64" => 8,
        _ => 4,
    }
}

fn operand(g: &mut Gen<'_, Sh>, v: &V) -> R<String> {
    let v = g.bitify(v)?;
    Ok(g.dx(&v)?.to_string())
}

fn cut(g: &mut Gen<'_, Sh>, name: &str, a: &[V]) -> R<Option<V>> {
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
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set_r(b, {n}, {x}, {gd});"));
            V::Unit
        }
        "MemRead8" | "MemRead16" | "MemRead32" | "MemRead64" => {
            let size = size_of(name);
            let addr = g.bitify(&a[0])?;
            let x = g.dx(&addr)?;
            let gd = g.gd();
            let call = format!("st.read(b, {x}, {size}, {gd})");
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
        "MemWrite8" | "MemWrite16" | "MemWrite32" | "MemWrite64" => {
            let size = size_of(name);
            let addr = g.bitify(&a[0])?;
            let x = g.dx(&addr)?;
            let data = g.bitify(&a[1])?;
            let y = g.dx(&data)?;
            let gd = g.gd();
            g.effect(format!("st.write(b, {x}, {size}, {y}, {gd});"));
            V::Unit
        }
        "Cycles" => {
            let n = g.cint(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.cycles(b, {n}, {gd});"));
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
        "DelaySlot" => {
            let next = g.bitify(&a[0])?;
            let x = g.dx(&next)?;
            let gd = g.gd();
            g.effect(format!("st.delay_slot(b, {x}, {gd})?;"));
            V::Unit
        }
        "PCData" => g.dy(K::Bits(32), "st.pc_data(b)".to_string()),
        "SH_Sleep" => {
            let gd = g.gd();
            g.effect(format!("st.sleep(b, {gd});"));
            V::Unit
        }
        "EntryReturn" => g.dy(K::Bits(32), "st.ret(b)".to_string()),
        "EntryLevel" => g.dy(K::Bits(4), "st.level(b)".to_string()),
        "rBANK" => {
            let n = reg_no(&a[0])?;
            g.dy(K::Bits(32), format!("st.bank(b, {n})"))
        }
        "wBANK" => {
            let n = reg_no(&a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set_bank(b, {n}, {x}, {gd});"));
            V::Unit
        }
        "SH4_Pref" => {
            let addr = g.bitify(&a[0])?;
            let x = g.dx(&addr)?;
            let sq = g.bitify(&a[1])?;
            let y = g.dx(&sq)?;
            let gd = g.gd();
            g.effect(format!("st.pref(b, {x}, {y}, {gd});"));
            V::Unit
        }
        "SH4_Cache" => {
            let op = g.cint(&a[0])?;
            let addr = g.bitify(&a[1])?;
            let x = g.dx(&addr)?;
            let gd = g.gd();
            g.effect(format!("st.cache(b, {op}, {x}, {gd});"));
            V::Unit
        }
        "SH4_Ldtlb" => {
            let gd = g.gd();
            g.effect(format!("st.ldtlb(b, {gd});"));
            V::Unit
        }
        "rFR" | "rXF" => {
            let n = reg_no(&a[0])?;
            let f = if name == "rFR" { "fr" } else { "xf" };
            g.dy(K::Bits(32), format!("st.{f}(b, {n})"))
        }
        "wFR" | "wXF" => {
            let n = reg_no(&a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            let f = if name == "wFR" { "fr" } else { "xf" };
            g.effect(format!("st.set_{f}(b, {n}, {x}, {gd});"));
            V::Unit
        }
        "FpMode" => V::S(K::Bits(32), "st.fp_mode()".into(), 0),
        "FpuCheck" => {
            let gd = g.gd();
            g.effect(format!("st.fpu_check(b, {gd});"));
            V::Unit
        }
        "F32" | "F64" => {
            let k = g.cint(&a[0])?;
            let x = operand(g, &a[1])?;
            let y = operand(g, &a[2])?;
            let w = if name == "F32" { 32 } else { 64 };
            g.dy(K::Bits(w), format!("st.fp2(b, {k}, {w}, {x}, {y})"))
        }
        "Fma32" | "Fma64" => {
            let x = operand(g, &a[0])?;
            let y = operand(g, &a[1])?;
            let z = operand(g, &a[2])?;
            let w = if name == "Fma32" { 32 } else { 64 };
            g.dy(K::Bits(w), format!("st.fma(b, {w}, {x}, {y}, {z})"))
        }
        "Sqrt32" | "Sqrt64" => {
            let x = operand(g, &a[0])?;
            let w = if name == "Sqrt32" { 32 } else { 64 };
            g.dy(K::Bits(w), format!("st.sqrt(b, {w}, {x})"))
        }
        _ if CONVERSIONS.contains(&name) => {
            let k = CONVERSIONS.iter().position(|c| *c == name).unwrap_or(0);
            let x = operand(g, &a[0])?;
            let w = if name.ends_with("64") { 64 } else { 32 };
            g.dy(K::Bits(w), format!("st.fcvt(b, {k}, {x})"))
        }
        _ => unreachable!(),
    };
    Ok(Some(v))
}
