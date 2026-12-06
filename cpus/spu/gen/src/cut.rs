//! The SPU cut line: the Sail functions and registers the generator
//! replaces with calls on the lifter's `St` (`cpus/spu/src/lift/rt.rs`).
//!
//! - GPR: `rGPR` and `wGPR`, the 128 registers.
//! - LS: `LSr` and `LSw`, quadword local store accesses at addresses the
//!   model has masked and aligned.
//! - STATIC: `CIA`, the instruction's local store address.
//! - BRANCH: `BranchTo`, a write of the next PC.
//! - HALT, STOP: `Halt` (stop at the instruction) and `Stop` (stop after
//!   it, with the signal).
//! - CHANNEL: `RdCh`, `WrCh`, `RchCnt` and `ExtCond`, the channel
//!   interface the runtime gives.
//! - INT: `SetInterrupts`, an indirect branch's E or D bit.
//! - SYNC: `Sync`.
//! - SYS: `SRR0`, the interrupt return address, and `FPSCR`.
//! - FP: `FpExt` and `FpDbl`, one slot of single or double precision
//!   (`cpus/spu/src/fpcore.rs`), and `FpUnknown`, an exit where no source
//!   gives the Cell's result.
//! - INVALID: `Invalid`, an instruction the PS3's Cell does not have.

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

/// The SPU layer.
#[derive(Default)]
pub struct Spu;

/// The model registers that are guest state, their widths and the slot
/// constants in `cpus/spu/src/regs.rs`.
const SYS: &[(&str, u32, &str)] = &[("SRR0", 32, "SRR0"), ("FPSCR", 128, "FPSCR")];

/// Fails when a register of [`SYS`] has no slot of its name in the
/// lifter's register file.
pub fn check_slots() -> Result<(), String> {
    for (name, w, _) in SYS {
        let slot = name.to_ascii_lowercase();
        match relift_cpu_spu::regs::DECLS.iter().find(|d| d.name == slot) {
            Some(d) if d.width.bits() == *w => {}
            Some(d) => {
                return Err(format!(
                    "{name}: the slot is {} bits, the model's {w}",
                    d.width.bits()
                ));
            }
            None => return Err(format!("{name}: the register file has no slot {slot}")),
        }
    }
    Ok(())
}

/// Every cut function.
const CUT: &[&str] = &[
    "rGPR",
    "wGPR",
    "LSr",
    "LSw",
    "BranchTo",
    "Halt",
    "Stop",
    "RdCh",
    "WrCh",
    "RchCnt",
    "ExtCond",
    "SetInterrupts",
    "Sync",
    "FpExt",
    "FpDbl",
    "FpUnknown",
    "Invalid",
];

impl Cpu for Spu {
    fn cut(g: &mut Gen<'_, Spu>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(_g: &mut Gen<'_, Spu>, name: &str) -> Option<R<V>> {
        match name {
            "CIA" => Some(Ok(V::S(K::Bits(32), "st.pc()".into(), 0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, Spu>, name: &str) -> Option<R<V>> {
        let (_, w, slot) = SYS.iter().find(|(n, _, _)| *n == name)?;
        g.used_cut.insert("SYS");
        Some(Ok(g.dy(K::Bits(*w), format!("st.get(b, regs::{slot})"))))
    }

    fn assign_reg(g: &mut Gen<'_, Spu>, name: &str, v: &V) -> Option<R<()>> {
        let (_, _, slot) = SYS.iter().find(|(n, _, _)| *n == name)?;
        g.used_cut.insert("SYS");
        Some((|| {
            let v = g.bitify(v)?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::{slot}, {x}, {gd});"));
            Ok(())
        })())
    }
}

impl Stage for Spu {
    const PURE_READS: &'static [&'static str] = &["st.gpr(", "st.fp_ext(", "st.fp_dbl("];
}

/// A value argument as an IR value.
fn value(g: &mut Gen<'_, Spu>, v: &V) -> R<String> {
    let v = g.bitify(v)?;
    Ok(g.dx(&v)?.to_string())
}

/// A register or channel number argument, known when the template runs.
fn number(g: &mut Gen<'_, Spu>, v: &V) -> R<String> {
    if v.is_dyn() {
        return fail("a register number computed at run time");
    }
    Ok(format!("({}) as u8", g.sx(v)?))
}

fn cut(g: &mut Gen<'_, Spu>, name: &str, a: &[V]) -> R<Option<V>> {
    let Some(&key) = CUT.iter().find(|c| **c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "rGPR" => {
            let r = number(g, &a[0])?;
            g.dy(K::Bits(128), format!("st.gpr(b, {r})"))
        }
        "wGPR" => {
            let r = number(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set_gpr(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "LSr" => {
            let x = value(g, &a[0])?;
            let gd = g.gd();
            g.dy(K::Bits(128), format!("st.ls_load(b, {x}, {gd})"))
        }
        "LSw" => {
            let x = value(g, &a[0])?;
            let d = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.ls_store(b, {x}, {d}, {gd});"));
            V::Unit
        }
        "BranchTo" => {
            let t = if a[0].is_dyn() {
                format!("Target::Dynamic({})", g.dx(&a[0])?)
            } else {
                format!("Target::Const(({}) as u32)", g.sx(&a[0])?)
            };
            let gd = g.gd();
            g.effect(format!("st.branch(b, {t}, {gd});"));
            V::Unit
        }
        "Halt" => {
            let gd = g.gd();
            g.effect(format!("st.halt(b, {gd});"));
            V::Unit
        }
        "Stop" => {
            if a[0].is_dyn() {
                return fail("a stop signal computed at run time");
            }
            let sig = g.sx(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.stop(b, ({sig}) as u32, {gd});"));
            V::Unit
        }
        "RdCh" => {
            let ca = number(g, &a[0])?;
            let gd = g.gd();
            g.dy(K::Bits(128), format!("st.rdch(b, {ca}, {gd})"))
        }
        "WrCh" => {
            let ca = number(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.wrch(b, {ca}, {x}, {gd});"));
            V::Unit
        }
        "RchCnt" => {
            let ca = number(g, &a[0])?;
            let gd = g.gd();
            g.dy(K::Bits(32), format!("st.rchcnt(b, {ca}, {gd})"))
        }
        "ExtCond" => {
            let gd = g.gd();
            g.dy(K::Bits(1), format!("st.ext_cond(b, {gd})"))
        }
        "SetInterrupts" => {
            if a[0].is_dyn() {
                return fail("an interrupt enable computed at run time");
            }
            let e = g.sx(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.set_interrupts(b, ({e}) != 0, {gd});"));
            V::Unit
        }
        "Sync" => {
            let gd = g.gd();
            g.effect(format!("st.sync(b, {gd});"));
            V::Unit
        }
        "FpExt" => {
            let op = g.sx(&a[0])?;
            let x = value(g, &a[1])?;
            let y = value(g, &a[2])?;
            let z = value(g, &a[3])?;
            let k = value(g, &a[4])?;
            g.dy(
                K::Bits(36),
                format!("st.fp_ext(b, ({op}) as u8, {x}, {y}, {z}, {k})"),
            )
        }
        "FpDbl" => {
            let op = g.sx(&a[0])?;
            let x = value(g, &a[1])?;
            let y = value(g, &a[2])?;
            let z = value(g, &a[3])?;
            let rn = value(g, &a[4])?;
            g.dy(
                K::Bits(70),
                format!("st.fp_dbl(b, ({op}) as u8, {x}, {y}, {z}, {rn})"),
            )
        }
        "FpUnknown" => {
            let gd = g.gd();
            g.effect(format!("st.fp_unknown(b, {gd});"));
            V::Unit
        }
        "Invalid" => {
            let gd = g.gd();
            g.effect(format!("st.invalid(b, {gd});"));
            V::Unit
        }
        _ => return fail(format!("{name} is in the cut list but has no cut")),
    };
    Ok(Some(v))
}
