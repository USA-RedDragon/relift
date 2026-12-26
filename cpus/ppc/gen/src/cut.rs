//! The PowerPC cut line: the Sail functions and registers the generator
//! replaces with calls on the lifter's `St` (`cpus/ppc/src/lift/rt.rs`).
//!
//! - GPR: `rGPR` and `wGPR`, the 32 general registers.
//! - CR: `rCR` and `wCR`, one condition register bit by its ISA number.
//! - SYS: LR, CTR and the XER bits SO, OV, CA and the byte count.
//! - STATIC: `CIA` (the instruction's address) and `Mode64` (the profile's
//!   mode), known when the template runs.
//! - MEM: `MEMr` and `MEMw`, big-endian accesses.
//! - BRANCH: `BranchTo`, a write of NIA.
//! - SC: `SystemCall`.
//! - RESERVE: `MEMr_reserve` and `MEMw_conditional`, the reservation.
//! - FENCE: `H_Sync`, `LW_Sync`, `EIEIO_Sync` and `I_Sync`.
//! - TRAP: `Trap`, the program interrupt of a trap instruction.
//! - TB: `TimeBase`, the time base the runtime keeps.
//! - FPR: `rFPR` and `wFPR`, the floating-point registers, and `rPS1` and
//!   `wPS1`, their second halves on the 750; `rVR` and `wVR`, Xenon's
//!   vector registers.
//! - FPCORE: `FpCore`, IEEE arithmetic on finite operands
//!   (`cpus/ppc/src/fpcore.rs`), and `FpUnknown`, an exit for an operand
//!   whose result on the CPU no source gives.
//! - DIV: `PPC_Div`, a division whose divisor the model has checked.
//! - UNDEF: `UndefDiv` and `UndefHigh`, the profile's values where the ISA
//!   leaves a result undefined.
//! - SUP: the supervisor state of `system.sail`: `rSPR` and `wSPR`, plain
//!   SPR slot k (a constant); `rSR` and `wSR`, the segment registers;
//!   `SupOp`, the guest layer's operation on run-time state
//!   (`rl_ppc_sup`); `Illegal` and `Alignment`, the program interrupt of an
//!   illegal instruction and the alignment interrupt.

use relift_sail::eval::{Cpu, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

/// The PowerPC layer.
#[derive(Default)]
pub struct Ppc;

/// The model registers that are guest state, their widths and the slot
/// constants in `cpus/ppc/src/regs.rs`.
const SYS: &[(&str, u32, &str)] = &[
    ("LR", 64, "LR"),
    ("CTR", 64, "CTR"),
    ("SO", 1, "SO"),
    ("OV", 1, "OV"),
    ("CA", 1, "CA"),
    ("XERBC", 7, "XERBC"),
    ("FPSCR", 32, "FPSCR"),
    ("GQR0", 32, "gqr(0)"),
    ("GQR1", 32, "gqr(1)"),
    ("GQR2", 32, "gqr(2)"),
    ("GQR3", 32, "gqr(3)"),
    ("GQR4", 32, "gqr(4)"),
    ("GQR5", 32, "gqr(5)"),
    ("GQR6", 32, "gqr(6)"),
    ("GQR7", 32, "gqr(7)"),
    ("HID2", 32, "HID2"),
    ("VRSAVE", 32, "VRSAVE"),
    ("VSCR", 32, "VSCR"),
    ("MSR", 32, "MSR"),
];

/// Fails when a register of [`SYS`] has no slot of its name in the
/// lifter's register file.
pub fn check_slots() -> Result<(), String> {
    for (name, w, _) in SYS {
        let slot = name.to_ascii_lowercase();
        match relift_cpu_ppc::regs::DECLS.iter().find(|d| d.name == slot) {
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
    "rCR",
    "wCR",
    "MEMr",
    "MEMw",
    "BranchTo",
    "SystemCall",
    "PPC_Div",
    "UndefDiv",
    "UndefHigh",
    "MEMr_reserve",
    "MEMw_conditional",
    "H_Sync",
    "LW_Sync",
    "EIEIO_Sync",
    "I_Sync",
    "Trap",
    "TimeBase",
    "rFPR",
    "wFPR",
    "rPS1",
    "wPS1",
    "rVR",
    "wVR",
    "FpCore",
    "FpUnknown",
    "rSPR",
    "wSPR",
    "rSR",
    "wSR",
    "SupOp",
    "Illegal",
    "Alignment",
];

impl Cpu for Ppc {
    fn cut(g: &mut Gen<'_, Ppc>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(_g: &mut Gen<'_, Ppc>, name: &str) -> Option<R<V>> {
        match name {
            "CIA" => Some(Ok(V::S(K::Bits(64), "st.pc()".into(), 0))),
            "Impl64" => Some(Ok(V::S(K::Bits(1), "st.impl64()".into(), 0))),
            "HasVMX" => Some(Ok(V::S(K::Bits(1), "st.has_vmx()".into(), 0))),
            "DcbzAll" => Some(Ok(V::S(K::Bits(1), "st.dcbz128()".into(), 0))),
            "Mode64" => Some(Ok(V::S(K::Bits(1), "st.mode64()".into(), 0))),
            "Supervisor" => Some(Ok(V::S(K::Bits(1), "st.supervisor()".into(), 0))),
            "Paired" => Some(Ok(V::S(K::Bits(1), "st.paired()".into(), 0))),
            "Pvr" => Some(Ok(V::S(K::Bits(32), "st.pvr()".into(), 0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, Ppc>, name: &str) -> Option<R<V>> {
        let (_, w, slot) = SYS.iter().find(|(n, _, _)| *n == name)?;
        g.used_cut.insert("SYS");
        Some(Ok(g.dy(K::Bits(*w), format!("st.get(b, regs::{slot})"))))
    }

    fn assign_reg(g: &mut Gen<'_, Ppc>, name: &str, v: &V) -> Option<R<()>> {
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

impl Stage for Ppc {
    /// mtspr and mfspr decode their SPR number, 10 bits, at lift time.
    const MAX_SPLIT: u32 = 10;
    /// The SPR arms that are undefined, or read one plain slot, share their code.
    const MERGE_ARMS: bool = true;
    const PURE_READS: &'static [&'static str] = &[
        "st.gpr(",
        "st.cr(",
        "st.fpr(",
        "st.ps1(",
        "st.vr(",
        "st.fp_core(",
    ];
}

/// A value argument as an IR value.
fn value(g: &mut Gen<'_, Ppc>, v: &V) -> R<String> {
    let v = g.bitify(v)?;
    Ok(g.dx(&v)?.to_string())
}

/// A register or bit number argument, known when the template runs.
fn number(g: &mut Gen<'_, Ppc>, v: &V) -> R<String> {
    if v.is_dyn() {
        return fail("a register number computed at run time");
    }
    Ok(format!("({}) as u8", g.sx(v)?))
}

fn cut(g: &mut Gen<'_, Ppc>, name: &str, a: &[V]) -> R<Option<V>> {
    let Some(&key) = CUT.iter().find(|c| **c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "rGPR" => {
            let r = number(g, &a[0])?;
            g.dy(K::Bits(64), format!("st.gpr(b, {r})"))
        }
        "wGPR" => {
            let r = number(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set_gpr(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "rCR" => {
            let i = number(g, &a[0])?;
            g.dy(K::Bits(1), format!("st.cr(b, {i})"))
        }
        "wCR" => {
            let i = number(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set_cr(b, {i}, {x}, {gd});"));
            V::Unit
        }
        "MEMr" => {
            let n = g.cint(&a[1])?;
            let x = value(g, &a[0])?;
            let gd = g.gd();
            g.dy(K::Bits(8 * n as u32), format!("st.load(b, {x}, {n}, {gd})"))
        }
        "MEMw" => {
            let n = g.cint(&a[1])?;
            let x = value(g, &a[0])?;
            let d = value(g, &a[2])?;
            let gd = g.gd();
            g.effect(format!("st.store(b, {x}, {n}, {d}, {gd});"));
            V::Unit
        }
        "BranchTo" => {
            let t = if a[0].is_dyn() {
                format!("Target::Dynamic({})", g.dx(&a[0])?)
            } else {
                format!("Target::Const(({}) as u64)", g.sx(&a[0])?)
            };
            let gd = g.gd();
            g.effect(format!("st.branch(b, {t}, {gd});"));
            V::Unit
        }
        "SystemCall" => {
            let gd = g.gd();
            g.effect(format!("st.syscall(b, {gd});"));
            V::Unit
        }
        "PPC_Div" | "UndefDiv" => {
            let x = value(g, &a[0])?;
            let y = value(g, &a[1])?;
            let w = a[0]
                .width()
                .ok_or_else(|| relift_sail::eval::err("a division of unknown width"))?;
            let signed = match &a[2] {
                V::Bool(s) => *s,
                v => return fail(format!("symbolic signedness: {v:?}")),
            };
            let f = if name == "PPC_Div" {
                "div"
            } else {
                "undef_div"
            };
            g.dy(K::Bits(w), format!("st.{f}(b, {x}, {y}, {signed})"))
        }
        "MEMr_reserve" => {
            let n = g.cint(&a[1])?;
            let x = value(g, &a[0])?;
            let gd = g.gd();
            g.dy(
                K::Bits(8 * n as u32),
                format!("st.load_reserve(b, {x}, {n}, {gd})"),
            )
        }
        "MEMw_conditional" => {
            let n = g.cint(&a[1])?;
            let x = value(g, &a[0])?;
            let d = value(g, &a[2])?;
            let gd = g.gd();
            g.dy(
                K::Bits(1),
                format!("st.store_conditional(b, {x}, {n}, {d}, {gd})"),
            )
        }
        "H_Sync" | "LW_Sync" | "EIEIO_Sync" | "I_Sync" => {
            let order = match name {
                "H_Sync" => "SeqCst",
                "I_Sync" => "Acquire",
                _ => "AcqRel",
            };
            let gd = g.gd();
            g.effect(format!("st.fence(b, Order::{order}, {gd});"));
            V::Unit
        }
        "Trap" => {
            let gd = g.gd();
            g.effect(format!("st.trap(b, {gd});"));
            V::Unit
        }
        "TimeBase" => g.dy(K::Bits(64), "st.time_base(b)"),
        "rFPR" => {
            let r = number(g, &a[0])?;
            g.dy(K::Bits(64), format!("st.fpr(b, {r})"))
        }
        "wFPR" => {
            let r = number(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set_fpr(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "rVR" => {
            let r = number(g, &a[0])?;
            g.dy(K::Bits(128), format!("st.vr(b, {r})"))
        }
        "wVR" => {
            let r = number(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set_vr(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "rPS1" => {
            let r = number(g, &a[0])?;
            g.dy(K::Bits(64), format!("st.ps1(b, {r})"))
        }
        "wPS1" => {
            let r = number(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set_ps1(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "FpCore" => {
            let op = g.sx(&a[0])?;
            let x = value(g, &a[1])?;
            let y = value(g, &a[2])?;
            let z = value(g, &a[3])?;
            let ctl = value(g, &a[4])?;
            g.dy(
                K::Bits(69),
                format!("st.fp_core(b, ({op}) as u8, {x}, {y}, {z}, {ctl})"),
            )
        }
        "FpUnknown" => {
            let gd = g.gd();
            g.effect(format!("st.fp_unknown(b, {gd});"));
            V::Unit
        }
        "UndefHigh" => {
            let x = value(g, &a[0])?;
            let k = g.cint(&a[1])?;
            g.dy(K::Bits(32), format!("st.undef_high(b, {x}, {k})"))
        }
        "rSPR" => {
            let k = g.cint(&a[0])?;
            g.dy(K::Bits(32), format!("st.get(b, regs::spr({k}))"))
        }
        "wSPR" => {
            let k = g.cint(&a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::spr({k}), {x}, {gd});"));
            V::Unit
        }
        "rSR" => {
            let i = number(g, &a[0])?;
            g.dy(K::Bits(32), format!("st.get(b, regs::sr({i}))"))
        }
        "wSR" => {
            let i = number(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::sr({i}), {x}, {gd});"));
            V::Unit
        }
        "SupOp" => {
            let op = g.cint(&a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.dy(K::Bits(64), format!("st.sup(b, {op}, {x}, {gd})"))
        }
        "Illegal" | "Alignment" => {
            let gd = g.gd();
            let f = if name == "Illegal" {
                "illegal"
            } else {
                "alignment"
            };
            g.effect(format!("st.{f}(b, {gd});"));
            V::Unit
        }
        _ => return fail(format!("{name} is in the cut list but has no cut")),
    };
    Ok(Some(v))
}
