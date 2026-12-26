//! The ARMv4T cut line: the Sail functions the generator replaces with
//! hand-written code. Everything ARMv4T-specific that can be said in Sail
//! is in the overlay (`armv4t.sail`); what is here is guest state access,
//! the PC, branches, the condition guard and the bus.
//!
//! - STATE: `__v4t_R` and `__v4t_RSet` (the current mode's `r0` to `r14`),
//!   `Rmode_read` and `Rmode_set` with `M32_User` (the user bank, for
//!   LDM and STM with the S bit), `__v4t_SetT` (the Thumb bit), the PSR
//!   functions `__v4t_CPSR`, `__v4t_SPSR`, `__v4t_WriteCPSR`,
//!   `__v4t_WriteSPSR`, `__v4t_RestoreCPSR`, and `PSTATE.N`, `.Z`, `.C`,
//!   `.V`. A read of `PSTATE.M` is refused: the mode is only known at run
//!   time, so every model function that tests it is replaced.
//! - CTRL: `_PC` (the instruction address), `BranchTo`,
//!   `__v4t_BranchAligned` (a branch aligned by the Thumb bit as it is
//!   after a CPSR restore), `__v4t_SVC` (the software interrupt) and
//!   `ConditionPassed` (a guard on the condition field that leaves before
//!   any effect, see `rt::COND_FAIL`).
//! - BUS: `__v4t_read`, `__v4t_write` (one aligned access of 1, 2 or 4
//!   bytes, recorded as an N or S data cycle), `__v4t_internal`,
//!   `__v4t_internal_if`, `__v4t_force_n`.
//! - FORM: `__v4t_RegShiftForm`, true in the templates of the A32
//!   register-shifted-register forms, where ARM7TDMI reads R15 as PC+12.
//! - VFP (ARMv6K): the VFP registers (`__v6_SRead`, `__v6_SSet`,
//!   `__v6_DRead`, `__v6_DSet`), FPSCR (`__v6_FPSCR`, `__v6_SetFPSCR`),
//!   FPEXC, the short-vector registers of the lift-time vector mode
//!   (`__v6_VecLen`, `__v6_VecReg`, `__v6_VecRegM`, static values), and
//!   the floating-point functions `FPAdd`, `FPSub`, `FPMul`, `FPDiv`,
//!   `FPSqrt`, `FPCompare`, `FPConvert__1`, `FPToFixed` and `FixedToFP`,
//!   built by `rt::St::vfp` for the FPSCR value the instruction reads.
//! - CP: the coprocessor hooks, MCR and MRC (`__v5_CPWrite`,
//!   `__v5_CPRead`), MCRR and MRRC, and LDC and STC (`__v5_CPLoad` takes
//!   the word an LDC loaded, `__v5_CPStore` gives the word an STC stores;
//!   the template does the memory access). `ThisInstr` is the word.
//! - WMMX (XScale): the iWMMXt data registers (`__xs_WR`, `__xs_WRSet`)
//!   and control registers by architected number (`__xs_WC`,
//!   `__xs_WCSet`; wCID reads as the PXA27x's constant).

use std::rc::Rc;

use relift_cpu_arm32::regs::Mode;
use relift_sail::ast::Expr;
use relift_sail::eval::{Cpu, Gen, R, err, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

/// The ARMv4T layer and its per-template configuration.
#[derive(Default)]
pub struct Arm32 {
    /// The template is for a Thumb encoding.
    pub thumb: bool,
    /// The Rust expression of the condition field at lift time.
    pub cond: Option<&'static str>,
    /// The encoding is a register-shifted-register form.
    pub reg_shift: bool,
    /// The overlay is of the ARMv6K profile (the GE and E bits and the v6
    /// cut functions).
    pub v6: bool,
    /// The overlay is of the ARMv7 profile (Thumb-2 and the IT state).
    pub v7: bool,
    /// The overlay is of the XScale profile (the iWMMXt registers).
    pub xs: bool,
}

const ENV_NOOPS: &[&str] = &[
    "Hint_PreloadData",
    "Hint_PreloadDataForWrite",
    "Hint_PreloadInstr",
];

/// Stubs whose empty body is right on ARMv4T: the syndrome only matters to
/// an abort handler, and the GBA has no aborts.
const STUBS_OK: &[&str] = &["AArch32_SetLSInstructionSyndrome"];

/// The user mode's mode bits, as `Rmode_read` and `Rmode_set` take them.
const M32_USER: u128 = Mode::Usr.bits() as u128;

fn is_pstate(b: &Expr) -> bool {
    matches!(b, Expr::Id(n) if n == "PSTATE")
}

fn is_flag(b: &Expr, f: &str) -> bool {
    is_pstate(b) && matches!(f, "N" | "Z" | "C" | "V")
}

/// The ARMv5TE sticky overflow flag, kept as bit 27 of `psr_rsvd`.
fn is_q(b: &Expr, f: &str) -> bool {
    is_pstate(b) && f == "Q"
}

/// The ARMv6 fields kept in `psr_rsvd`: GE (bits 19 to 16) and E (bit 9).
fn v6_field(g: &Gen<'_, Arm32>, b: &Expr, f: &str) -> Option<(u32, &'static str)> {
    if !g.cpu.v6 || !is_pstate(b) {
        return None;
    }
    match f {
        "GE" => Some((4, "ge")),
        "E" => Some((1, "e")),
        _ => None,
    }
}

impl Cpu for Arm32 {
    fn stub_ok(name: &str) -> bool {
        STUBS_OK.contains(&name)
    }

    fn cut(g: &mut Gen<'_, Arm32>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(g: &mut Gen<'_, Arm32>, name: &str) -> Option<R<V>> {
        match name {
            "_PC" => {
                g.used_cut.insert("_PC");
                Some(Ok(V::S(K::Bits(64), "pc".into(), 0)))
            }
            "PSTATE" => Some(default_pstate(g)),
            "SEE" => Some(Ok(V::Int(-1))),
            "__BranchTaken" | "SPESampleInFlight" | "InGuardedPage" => Some(Ok(V::Bool(false))),
            "BTypeNext" => Some(Ok(V::Bits(2, 0))),
            _ => None,
        }
    }

    fn is_register(name: &str) -> bool {
        matches!(name, "SEE" | "__BranchTaken" | "BTypeNext")
    }

    fn read_field(g: &mut Gen<'_, Arm32>, b: &Expr, f: &str) -> Option<R<V>> {
        if is_pstate(b) && f == "M" {
            return Some(fail("PSTATE.M read: the mode is only known at run time"));
        }
        if is_q(b, f) {
            g.used_cut.insert("PSTATE.Q");
            return Some(Ok(g.dy(K::Bits(1), "st.q(b)".to_string())));
        }
        if let Some((w, name)) = v6_field(g, b, f) {
            g.used_cut.insert("PSTATE.v6");
            return Some(Ok(g.dy(K::Bits(w), format!("st.{name}(b)"))));
        }
        if !is_flag(b, f) {
            return None;
        }
        g.used_cut.insert("PSTATE.NZCV");
        Some(Ok(g.dy(K::Bits(1), format!("st.get(b, regs::{f})"))))
    }

    fn assign_field(g: &mut Gen<'_, Arm32>, b: &Expr, f: &str, v: &V) -> Option<R<()>> {
        if is_pstate(b) && f == "M" {
            return Some(fail("PSTATE.M write outside the PSR cut"));
        }
        if is_q(b, f) {
            g.used_cut.insert("PSTATE.Q");
            let r = (|| {
                let v = g.bitify(v)?;
                let x = g.dx(&v)?;
                let gd = g.gd();
                g.effect(format!("st.set_q(b, {x}, {gd});"));
                Ok(())
            })();
            return Some(r);
        }
        if let Some((_, name)) = v6_field(g, b, f) {
            g.used_cut.insert("PSTATE.v6");
            let r = (|| {
                let v = g.bitify(v)?;
                let x = g.dx(&v)?;
                let gd = g.gd();
                g.effect(format!("st.set_{name}(b, {x}, {gd});"));
                Ok(())
            })();
            return Some(r);
        }
        // The Thumb bit's writes go through `__v4t_SetT` wherever they can
        // change it; the model's own `PSTATE.T` write is dropped. A write
        // of any other field with no cut would vanish from the template.
        if is_pstate(b) && !is_flag(b, f) && f != "T" {
            return Some(fail(format!("PSTATE.{f} write with no cut")));
        }
        if !is_flag(b, f) {
            return None;
        }
        g.used_cut.insert("PSTATE.NZCV");
        let r = (|| {
            let v = g.bitify(v)?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::{f}, {x}, {gd});"));
            Ok(())
        })();
        Some(r)
    }

    fn field_width(b: &Expr, f: &str) -> Option<u32> {
        if CONFIG.with(|c| c.borrow().v6) && is_pstate(b) {
            match f {
                "GE" => return Some(4),
                "E" => return Some(1),
                _ => {}
            }
        }
        (is_flag(b, f) || is_q(b, f)).then_some(1)
    }

    fn decode_args(word: V) -> Vec<V> {
        vec![V::S(K::Bits(64), "pc".into(), 0), word]
    }
}

/// The PSTATE every template starts from: every field zero but the Thumb
/// bit of the template's instruction set and `nRW` (AArch32).
fn default_pstate(g: &Gen<'_, Arm32>) -> R<V> {
    let fields =
        g.m.structs
            .get("ProcState")
            .ok_or_else(|| err("no ProcState"))?;
    let mut f = Vec::new();
    for (n, _) in fields {
        let v = match n.as_str() {
            "EL" | "BTYPE" => V::Bits(2, 0),
            "GE" => V::Bits(4, 0),
            "IT" => V::Bits(8, 0),
            "M" => V::Bits(5, M32_USER),
            "T" => V::Bits(1, u128::from(g.cpu.thumb)),
            "nRW" => V::Bits(1, 1),
            _ => V::Bits(1, 0),
        };
        f.push((n.clone(), v));
    }
    Ok(V::Struct("ProcState".into(), Rc::new(f)))
}

thread_local! {
    /// The configuration of the template being generated.
    pub static CONFIG: std::cell::RefCell<Arm32> = std::cell::RefCell::new(Arm32::default());
}

impl Stage for Arm32 {
    const MAX_SPLIT: u32 = 11;
    const PURE_READS: &'static [&'static str] = &[
        "st.r_read(",
        "st.user_read(",
        "st.cpsr(",
        "st.spsr(",
        "st.s_read(",
        "st.d_read(",
        "st.fpscr(",
        "st.wr_read(",
        "st.wc_read(",
    ];

    fn merge_arms() -> bool {
        CONFIG.with(|c| c.borrow().v7)
    }

    fn setup(g: &mut Gen<'_, Arm32>) {
        CONFIG.with(|c| {
            let c = c.borrow();
            g.cpu = Arm32 {
                thumb: c.thumb,
                cond: c.cond,
                reg_shift: c.reg_shift,
                v6: c.v6,
                v7: c.v7,
                xs: c.xs,
            };
        });
    }
}

fn reg_no(v: &V) -> R<String> {
    match v {
        V::Int(i) => Ok(format!("{i}")),
        V::S(K::Int, e, _) => Ok(format!("{e} as u32")),
        _ => fail(format!("register number {v:?}")),
    }
}

/// The lift-time Rust expression of a static field such as an MSR mask.
fn static_u32(g: &mut Gen<'_, Arm32>, v: &V) -> R<String> {
    match v {
        V::Bits(_, x) => Ok(format!("{x}u32")),
        V::S(_, e, _) => Ok(format!("(({e}) as u32)")),
        _ => {
            let v = g.bitify(v)?;
            match v {
                V::Bits(_, x) => Ok(format!("{x}u32")),
                V::S(_, e, _) => Ok(format!("(({e}) as u32)")),
                _ => fail(format!("lift-time value expected, got {v:?}")),
            }
        }
    }
}

/// A banked access's static mode bits: the user mode's, or on ARMv6K
/// (SRS) any mode's.
fn banked_mode(g: &Gen<'_, Arm32>, v: &V) -> R<Option<String>> {
    match v {
        V::Bits(5, M32_USER) => Ok(None),
        V::Bits(5, m) if g.cpu.v6 => Ok(Some(format!("{m}u128"))),
        V::S(K::Bits(5), e, _) if g.cpu.v6 => Ok(Some(format!("({e})"))),
        _ => user_mode(v).map(|_| None),
    }
}

fn user_mode(v: &V) -> R<()> {
    match v {
        V::Bits(5, M32_USER) => Ok(()),
        _ => fail(format!("banked access to mode {v:?}")),
    }
}

fn cut(g: &mut Gen<'_, Arm32>, name: &str, a: &[V]) -> R<Option<V>> {
    if name == "IsFeatureImplemented" {
        g.used_cut.insert("IsFeatureImplemented");
        return Ok(Some(V::Bool(false)));
    }
    if ENV_NOOPS.contains(&name) {
        g.used_cut.insert("ENV");
        return Ok(Some(V::Unit));
    }
    let key: &'static str = match name {
        "__v4t_R" | "__v4t_RSet" | "Rmode_read" | "Rmode_set" => "REG",
        "BranchTo" | "__v4t_BranchAligned" | "__v4t_SVC" => "BRANCH",
        "ConditionPassed" => "ConditionPassed",
        "__v4t_SetT" => "__v4t_SetT",
        "__v4t_CPSR" | "__v4t_SPSR" | "__v4t_WriteCPSR" | "__v4t_WriteSPSR"
        | "__v4t_RestoreCPSR" => "PSR",
        "__v4t_read" | "__v4t_write" => "BUS",
        "__v4t_internal" | "__v4t_internal_if" | "__v4t_force_n" => "BUS",
        "__v4t_RegShiftForm" => "FORM",
        "__v5_CPWrite" | "__v5_CPRead" | "__v5_CPLoad" | "__v5_CPStore" => "CP",
        "ThisInstr" => "INSTR",
        "__v5_Exception" => "BRANCH",
        "__v6_ExclLoad" | "__v6_ExclStore" | "__v6_Clrex" if g.cpu.v6 => "EXCL",
        "__v6_Hint" | "__v6_CPWrite64" | "__v6_CPRead64" if g.cpu.v6 => "CP",
        "__v6_CPS" | "__v6_ReturnFrom" if g.cpu.v6 => "PSR",
        "__v7_Barrier" if g.cpu.v6 => "CP",
        "__v7_InIT" | "__v7_LastInIT" | "__v7_IT" if g.cpu.v7 => "IT",
        "__v7_DIn" | "__v7_SetQC" if g.cpu.v7 => "VFP",
        "__xs_WR" | "__xs_WRSet" | "__xs_WC" | "__xs_WCSet" if g.cpu.xs => "WMMX",
        "__v6_SRead" | "__v6_SSet" | "__v6_DRead" | "__v6_DSet" | "__v6_FPSCR"
        | "__v6_SetFPSCR" | "__v6_FPEXC" | "__v6_SetFPEXC" | "__v6_VecLen" | "__v6_VecReg"
        | "__v6_VecRegM"
            if g.cpu.v6 =>
        {
            "VFP"
        }
        "FPAdd" | "FPSub" | "FPMul" | "FPDiv" | "FPSqrt" | "FPCompare" | "FPConvert__1"
        | "FPToFixed" | "FixedToFP"
            if g.cpu.v6 =>
        {
            g.used_cut.insert("FP");
            return vfp_op(g, name, a).map(Some);
        }
        "FPMax"
        | "FPMin"
        | "FPCompareEQ"
        | "FPCompareGE"
        | "FPCompareGT"
        | "FPRecipStep"
        | "FPRSqrtStep"
        | "FPRecipEstimate"
        | "FPRSqrtEstimate"
        | "UnsignedRecipEstimate"
        | "UnsignedRSqrtEstimate"
            if g.cpu.v7 =>
        {
            g.used_cut.insert("FP");
            return vfp_op(g, name, a).map(Some);
        }
        _ => return Ok(None),
    };
    g.used_cut.insert(key);
    let v = match name {
        "__v4t_R" => {
            let n = reg_no(&a[0])?;
            g.dy(K::Bits(32), format!("st.r_read(b, {n})"))
        }
        "__v4t_RSet" => {
            let n = reg_no(&a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.r_set(b, {n}, {x}, {gd});"));
            V::Unit
        }
        "Rmode_read" => {
            let mode = banked_mode(g, &a[1])?;
            let n = reg_no(&a[0])?;
            match mode {
                None => g.dy(K::Bits(32), format!("st.user_read(b, {n})")),
                Some(m) => g.dy(K::Bits(32), format!("st.mode_read(b, {n}, {m})")),
            }
        }
        "Rmode_set" => {
            let mode = banked_mode(g, &a[1])?;
            let n = reg_no(&a[0])?;
            let v = g.bitify(&a[2])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            match mode {
                None => g.effect(format!("st.user_set(b, {n}, {x}, {gd});")),
                Some(m) => g.effect(format!("st.mode_set(b, {n}, {m}, {x}, {gd});")),
            }
            V::Unit
        }
        "__v4t_SetT" => {
            let v = g.bitify(&a[0])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set_thumb(b, {x}, {gd});"));
            V::Unit
        }
        "__v4t_CPSR" => g.dy(K::Bits(32), "st.cpsr(b)".to_string()),
        "__v4t_SPSR" => g.dy(K::Bits(32), "st.spsr(b)".to_string()),
        "__v4t_WriteCPSR" | "__v4t_WriteSPSR" => {
            let v = g.bitify(&a[0])?;
            let x = g.dx(&v)?;
            let mask = static_u32(g, &a[1])?;
            let gd = g.gd();
            let f = if name == "__v4t_WriteCPSR" {
                "write_cpsr"
            } else {
                "write_spsr"
            };
            g.effect(format!("st.{f}(b, {x}, {mask}, {gd});"));
            V::Unit
        }
        "__v4t_RestoreCPSR" => {
            let keep_t = match &a[0] {
                V::Bool(k) => *k,
                v => return fail(format!("RestoreCPSR with {v:?}")),
            };
            let gd = g.gd();
            g.effect(format!("st.restore_cpsr(b, {keep_t}, {gd});"));
            V::Unit
        }
        "ConditionPassed" => {
            if let Some(c) = g.cpu.cond {
                g.effect(format!("st.cond_guard(b, {c});"));
            }
            if g.cpu.v7 && g.cpu.thumb {
                g.effect("st.it_guard(b);");
            }
            V::Bool(true)
        }
        "__v7_InIT" => g.st(K::Bool, "st.in_it()", 0),
        "__v7_DIn" => {
            let n = reg_no(&a[0])?;
            g.dy(K::Bits(64), format!("st.d_in(b, {n})"))
        }
        "__v7_SetQC" => {
            let gd = g.gd();
            g.effect(format!("st.set_qc(b, {gd});"));
            V::Unit
        }
        "__v7_LastInIT" => g.st(K::Bool, "st.last_in_it()", 0),
        "__v7_IT" => {
            let x = static_u32(g, &a[0])?;
            g.effect(format!("st.it_set({x});"));
            V::Unit
        }
        "BranchTo" => {
            let t = g.bitify(&a[0])?;
            let t = if t.width() == Some(32) {
                t
            } else {
                g.extract(&t, &V::Int(0), 32)?
            };
            let flow = match &a[1] {
                V::Enum(_, i) => match g.m.enums["BranchType"][*i].as_str() {
                    "BranchType_DIRCALL" | "BranchType_INDCALL" => "Call",
                    "BranchType_RET" => "Return",
                    _ => "Jump",
                },
                _ => return fail("symbolic branch type"),
            };
            let gd = g.gd();
            let stmt = if t.is_dyn() {
                let x = g.dx(&t)?;
                format!("st.branch(b, Target::Dynamic({x}), Kind::{flow}, {gd});")
            } else {
                let x = g.sx(&t)?;
                format!("st.branch(b, Target::Const({x} as u64), Kind::{flow}, {gd});")
            };
            g.effect(stmt);
            V::Unit
        }
        "__v4t_BranchAligned" => {
            let t = g.bitify(&a[0])?;
            let x = g.dx(&t)?;
            let gd = g.gd();
            g.effect(format!("st.branch_aligned(b, {x}, {gd});"));
            V::Unit
        }
        "__v4t_SVC" => {
            let gd = g.gd();
            g.effect(format!("st.svc(b, {gd});"));
            V::Unit
        }
        "__v4t_read" => {
            let size = g.cint(&a[1])? as u32;
            let addr = g.bitify(&a[0])?;
            let x = g.dx(&addr)?;
            if g.guard.d.is_some() {
                return fail("load under a dynamic condition");
            }
            g.effect(format!("st.data(false, {size});"));
            let call = format!(
                "b.load({x}, Width::new({}), Endian::Little, Order::Plain)",
                size * 8
            );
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
        "__v4t_write" => {
            let size = g.cint(&a[1])? as u32;
            let addr = g.bitify(&a[0])?;
            let data = g.bitify(&a[2])?;
            let x = g.dx(&addr)?;
            let y = g.dx(&data)?;
            if g.guard.d.is_some() {
                return fail("store under a dynamic condition");
            }
            g.effect(format!("st.data(true, {size});"));
            g.effect(format!("b.store({x}, {y}, Endian::Little, Order::Plain);"));
            V::Unit
        }
        "__v4t_internal" => {
            let n = g.cint(&a[0])?;
            g.effect(format!("st.internal({n});"));
            V::Unit
        }
        "__v4t_internal_if" => {
            let c = g.truth(&a[0])?;
            match c {
                V::Bool(true) => g.effect("st.internal(1);"),
                V::Bool(false) => {}
                V::S(_, e, _) => g.effect(format!("if {e} {{ st.internal(1); }}")),
                _ => {
                    let c = g.bitify(&c)?;
                    let x = g.dx(&c)?;
                    g.effect(format!("st.internal_if(b, {x});"));
                }
            }
            V::Unit
        }
        "__v4t_force_n" => {
            g.effect("st.force_n();");
            V::Unit
        }
        "__v4t_RegShiftForm" => V::Bool(g.cpu.reg_shift),
        // Coprocessor register transfers: the register key (coproc bit,
        // opc1, CRn, CRm, opc2) is known at lift time; the runtime's
        // coprocessor hook does the access.
        "__v5_CPWrite" => {
            let key = static_u32(g, &a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.cp_write(b, {key}, {x}, {gd});"));
            V::Unit
        }
        "__v5_CPRead" => {
            let key = static_u32(g, &a[0])?;
            if g.guard.d.is_some() {
                return fail("coprocessor read under a dynamic condition");
            }
            g.dy(K::Bits(32), format!("st.cp_read(b, {key})"))
        }
        "__v5_CPLoad" => {
            let key = static_u32(g, &a[0])?;
            let addr = g.bitify(&a[1])?;
            let v = g.bitify(&a[2])?;
            let x = g.dx(&addr)?;
            let y = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.cp_load(b, {key}, {x}, {y}, {gd});"));
            V::Unit
        }
        "__v5_CPStore" => {
            let key = static_u32(g, &a[0])?;
            let addr = g.bitify(&a[1])?;
            let x = g.dx(&addr)?;
            let gd = g.gd();
            g.dy(K::Bits(32), format!("st.cp_store(b, {key}, {x}, {gd})"))
        }
        "ThisInstr" => g.word_bits(0, 32),
        // An exception entry: mode bits, vector, and the return address
        // as an offset from the instruction.
        "__v5_Exception" => {
            let mode = static_u32(g, &a[0])?;
            let vector = static_u32(g, &a[1])?;
            let off = g.cint(&a[2])?;
            let gd = g.gd();
            g.effect(format!("st.exception(b, {mode}, {vector}, {off}, {gd});"));
            V::Unit
        }
        "__v6_ExclLoad" => {
            let size = g.cint(&a[1])? as u32;
            let addr = g.bitify(&a[0])?;
            let x = g.dx(&addr)?;
            if g.guard.d.is_some() {
                return fail("exclusive load under a dynamic condition");
            }
            g.dy(K::Bits(64), format!("st.excl_load(b, {x}, {size})"))
        }
        "__v6_ExclStore" => {
            let size = g.cint(&a[1])? as u32;
            let addr = g.bitify(&a[0])?;
            let data = g.bitify(&a[2])?;
            let x = g.dx(&addr)?;
            let y = g.dx(&data)?;
            if g.guard.d.is_some() {
                return fail("exclusive store under a dynamic condition");
            }
            g.dy(K::Bits(32), format!("st.excl_store(b, {x}, {size}, {y})"))
        }
        "__v6_Clrex" => {
            let gd = g.gd();
            g.effect(format!("st.hint(b, \"arm.clrex\", {gd});"));
            V::Unit
        }
        "__v6_Hint" => {
            let k = match g.cint(&a[0])? {
                0 => "arm.yield",
                1 => "arm.wfe",
                2 => "arm.wfi",
                3 => "arm.sev",
                k => return fail(format!("hint {k}")),
            };
            let gd = g.gd();
            g.effect(format!("st.hint(b, \"{k}\", {gd}); st.sync();"));
            V::Unit
        }
        "__v7_Barrier" => {
            g.effect("b.fence(Order::SeqCst);");
            V::Unit
        }
        "__v6_CPWrite64" => {
            let key = static_u32(g, &a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.cp_write64(b, {key}, {x}, {gd});"));
            V::Unit
        }
        "__v6_CPRead64" => {
            let key = static_u32(g, &a[0])?;
            if g.guard.d.is_some() {
                return fail("coprocessor read under a dynamic condition");
            }
            g.dy(K::Bits(64), format!("st.cp_read64(b, {key})"))
        }
        "__v6_CPS" => {
            let set = static_u32(g, &a[0])?;
            let clear = static_u32(g, &a[1])?;
            let mode = static_u32(g, &a[2])?;
            let gd = g.gd();
            g.effect(format!("st.cps(b, {set}, {clear}, {mode}, {gd});"));
            V::Unit
        }
        "__v6_ReturnFrom" => {
            let pc = g.bitify(&a[0])?;
            let psr = g.bitify(&a[1])?;
            let x = g.dx(&pc)?;
            let y = g.dx(&psr)?;
            let gd = g.gd();
            g.effect(format!("st.return_from(b, {x}, {y}, {gd});"));
            V::Unit
        }
        "__v6_SRead" | "__v6_DRead" => {
            let n = reg_no(&a[0])?;
            let (w, f) = if name == "__v6_SRead" {
                (32, "s_read")
            } else {
                (64, "d_read")
            };
            g.dy(K::Bits(w), format!("st.{f}(b, {n})"))
        }
        "__v6_SSet" | "__v6_DSet" => {
            let n = reg_no(&a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            let f = if name == "__v6_SSet" {
                "s_set"
            } else {
                "d_set"
            };
            g.effect(format!("st.{f}(b, {n}, {x}, {gd});"));
            V::Unit
        }
        "__v6_FPSCR" => g.dy(K::Bits(32), "st.fpscr(b)".to_string()),
        "__xs_WR" => {
            let n = reg_no(&a[0])?;
            g.dy(K::Bits(64), format!("st.wr_read(b, {n})"))
        }
        "__xs_WC" => {
            let n = reg_no(&a[0])?;
            g.dy(K::Bits(32), format!("st.wc_read(b, {n})"))
        }
        "__xs_WRSet" | "__xs_WCSet" => {
            let n = reg_no(&a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            let f = if name == "__xs_WRSet" {
                "wr_set"
            } else {
                "wc_set"
            };
            g.effect(format!("st.{f}(b, {n}, {x}, {gd});"));
            V::Unit
        }
        "__v6_SetFPSCR" | "__v6_SetFPEXC" => {
            let v = g.bitify(&a[0])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            let f = if name == "__v6_SetFPSCR" {
                "set_fpscr"
            } else {
                "set_fpexc"
            };
            g.effect(format!("st.{f}(b, {x}, {gd});"));
            V::Unit
        }
        "__v6_FPEXC" => {
            if g.guard.d.is_some() {
                return fail("FPEXC read under a dynamic condition");
            }
            match g.guard.s.clone() {
                None => g.dy(K::Bits(32), "st.fpexc(b)".to_string()),
                Some((s, _)) => g.dy(
                    K::Bits(32),
                    format!("if {s} {{ st.fpexc(b) }} else {{ b.konst(Width::W32, 0) }}"),
                ),
            }
        }
        "__v6_VecLen" => {
            let d = static_int(g, &a[0])?;
            let e = static_int(g, &a[1])?;
            g.used_cut.insert("VEC");
            g.st(K::Int, format!("st.vec_len({d}, {e})"), deps(&a[..2]))
        }
        "__v6_VecReg" | "__v6_VecRegM" => {
            let r = static_int(g, &a[0])?;
            let i = static_int(g, &a[1])?;
            let e = static_int(g, &a[2])?;
            let scalar_bank0 = name == "__v6_VecRegM";
            g.st(
                K::Int,
                format!("st.vec_reg({r}, {i}, {e}, {scalar_bank0})"),
                deps(&a[..3]),
            )
        }
        _ => unreachable!(),
    };
    Ok(Some(v))
}

/// The lift-time `u32` expression of a concrete or static integer.
fn static_int(g: &Gen<'_, Arm32>, v: &V) -> R<String> {
    match v {
        V::Int(i) => Ok(format!("{i}u32")),
        V::S(K::Int, e, _) => Ok(format!("(({e}) as u32)")),
        _ => {
            let _ = g;
            fail(format!("lift-time integer expected, got {v:?}"))
        }
    }
}

/// The instruction bits the static values `a` depend on.
fn deps(a: &[V]) -> u64 {
    a.iter()
        .map(|v| match v {
            V::S(_, _, d) => *d,
            _ => 0,
        })
        .fold(0, |x, y| x | y)
}

/// The FPSCR argument of a floating-point function (an `FPCRType`) as an
/// IR value.
fn fpscr_arg(g: &mut Gen<'_, Arm32>, v: &V) -> R<String> {
    let bits = match v {
        V::Bf(_, b) => (**b).clone(),
        v => v.clone(),
    };
    let bits = g.bitify(&bits)?;
    Ok(g.dx(&bits)?.to_string())
}

/// A concrete boolean argument, or a split on the bits it depends on.
fn flag(v: &V, what: &str) -> R<bool> {
    match v {
        V::Bool(b) => Ok(*b),
        V::S(_, _, d) if *d != 0 => Err(relift_sail::eval::E::Split(*d)),
        v => fail(format!("{what} {v:?}")),
    }
}

/// The Standard FPSCR value of the Advanced SIMD step functions, which
/// take no FPSCR argument: DN and FZ set, round to nearest.
const STANDARD_FPSCR: u128 = 0x0300_0000;

/// The floating-point cut: `rt::St::vfp` computes the function for the
/// FPSCR value the instruction passes and ORs the cumulative bits it
/// raises into FPSCR (under the instruction's condition). Half precision
/// (the model's size 01 forms) is UNDEFINED on the VFP11; ARMv7 has the
/// half-precision conversions (`FPConvert` to and from 16 bits) and no
/// other half-precision arithmetic.
fn vfp_op(g: &mut Gen<'_, Arm32>, name: &str, a: &[V]) -> R<V> {
    let convert16 = g.cpu.v7 && name == "FPConvert__1";
    if !convert16 && name != "FixedToFP" && a.first().and_then(|v| v.width()) == Some(16) {
        g.throw("Undefined")?;
        let out = if name == "FPCompare" { 4 } else { 16 };
        return Ok(V::Bits(out, 0));
    }
    if g.cpu.v7 && a.first().and_then(|v| v.width()) == Some(8) {
        g.throw("Undefined")?;
        return Ok(if name.starts_with("FPCompare") {
            V::Bool(false)
        } else {
            V::Bits(8, 0)
        });
    }
    let width = |v: &V| -> R<u32> {
        match v.width() {
            Some(w @ (32 | 64)) => Ok(w),
            Some(16) if convert16 => Ok(16),
            w => fail(format!("{name} on {w:?} bits")),
        }
    };
    let mut xs = Vec::new();
    let standard = V::Bits(32, STANDARD_FPSCR);
    let (op, w, out, nops, fpscr) = match name {
        "FPAdd" | "FPSub" | "FPMul" | "FPDiv" => {
            let op = match name {
                "FPAdd" => "Add",
                "FPSub" => "Sub",
                "FPMul" => "Mul",
                _ => "Div",
            };
            let w = width(&g.bitify(&a[0])?)?;
            (op.to_string(), w, w, 2, &a[2])
        }
        "FPSqrt" => {
            let w = width(&g.bitify(&a[0])?)?;
            ("Sqrt".into(), w, w, 1, &a[1])
        }
        "FPMax" | "FPMin" => {
            let w = width(&g.bitify(&a[0])?)?;
            let op = if name == "FPMax" { "Max" } else { "Min" };
            (op.to_string(), w, w, 2, &a[2])
        }
        "FPCompareEQ" | "FPCompareGE" | "FPCompareGT" => {
            let w = width(&g.bitify(&a[0])?)?;
            let op = match name {
                "FPCompareEQ" => "CmpEq",
                "FPCompareGE" => "CmpGe",
                _ => "CmpGt",
            };
            (op.to_string(), w, 1, 2, &a[2])
        }
        "FPRecipEstimate" | "FPRSqrtEstimate" => {
            let w = width(&g.bitify(&a[0])?)?;
            let op = if name == "FPRecipEstimate" {
                "RecipEstimate"
            } else {
                "RSqrtEstimate"
            };
            (op.to_string(), w, w, 1, &a[1])
        }
        "FPRecipStep" | "FPRSqrtStep" | "UnsignedRecipEstimate" | "UnsignedRSqrtEstimate" => {
            let w = width(&g.bitify(&a[0])?)?;
            let (op, nops) = match name {
                "FPRecipStep" => ("RecipStep", 2),
                "FPRSqrtStep" => ("RSqrtStep", 2),
                "UnsignedRecipEstimate" => ("URecipEstimate", 1),
                _ => ("URSqrtEstimate", 1),
            };
            (op.to_string(), w, w, nops, &standard)
        }
        "FPCompare" => {
            let w = width(&g.bitify(&a[0])?)?;
            let signal = flag(&a[2], "FPCompare signal")?;
            (format!("Compare({signal})"), w, 4, 2, &a[3])
        }
        "FPConvert__1" => {
            let w = width(&g.bitify(&a[0])?)?;
            let to = g.cint(&a[2])? as u32;
            if to == 16 && !convert16 {
                g.throw("Undefined")?;
                return Ok(V::Bits(16, 0));
            }
            (format!("Convert({to})"), w, to, 1, &a[1])
        }
        "FPToFixed" | "FixedToFP" => {
            let fbits = match &a[1] {
                V::S(K::Int, e, _) if g.cpu.v7 => format!("{e} as u32"),
                v => format!("{}", g.cint(v)? as u32),
            };
            let unsigned = flag(&a[2], "signedness")?;
            let r = match &a[4] {
                V::Enum(_, i) => g.m.enums["FPRounding"][*i].as_str(),
                V::S(_, _, d) if *d != 0 => return Err(relift_sail::eval::E::Split(*d)),
                v => return fail(format!("rounding {v:?}")),
            };
            let (zero, nearest) = match r {
                "FPRounding_ZERO" => (true, false),
                "FPRounding_TIEAWAY" => (false, false),
                "FPRounding_TIEEVEN" if g.cpu.v7 => (false, true),
                r => return fail(format!("{name} rounding {r}")),
            };
            let to = g.cint(&a[5])? as u32;
            let x = g.bitify(&a[0])?;
            let xw = x.width().unwrap_or(0);
            let fixed = fbits != "0" || nearest || to == 16 || xw == 16;
            if to == 16 && name == "FixedToFP" {
                g.throw("Undefined")?;
                return Ok(V::Bits(16, 0));
            }
            if fixed && !g.cpu.v7 {
                return fail(format!("{name} with fraction bits"));
            }
            if name == "FPToFixed" {
                if to != 32 && to != 16 {
                    return fail(format!("{name} to {to} bits"));
                }
                let w = width(&x)?;
                let op = if fixed {
                    if !zero {
                        return fail(format!("{name} to fixed point rounding {r}"));
                    }
                    format!(
                        "ToFixed {{ signed: {}, fbits: {fbits}, size: {to} }}",
                        !unsigned
                    )
                } else {
                    format!("ToInt {{ signed: {}, zero: {zero} }}", !unsigned)
                };
                (op, w, to, 1, &a[3])
            } else if fixed {
                if !(xw == 16 || xw == 32) || zero {
                    return fail(format!("{name} from {xw} bits"));
                }
                (
                    format!(
                        "FromFixed {{ signed: {}, fbits: {fbits}, size: {xw}, nearest: {nearest} }}",
                        !unsigned
                    ),
                    to,
                    to,
                    1,
                    &a[3],
                )
            } else {
                if xw != 32 || zero {
                    return fail(format!("{name} from {xw} bits"));
                }
                (
                    format!("FromInt {{ signed: {} }}", !unsigned),
                    to,
                    to,
                    1,
                    &a[3],
                )
            }
        }
        _ => unreachable!(),
    };
    for v in &a[..nops] {
        let v = g.bitify(v)?;
        xs.push(g.dx(&v)?.to_string());
    }
    let f = fpscr_arg(g, fpscr)?;
    let gd = g.gd();
    let k = if out == 1 { K::Bool } else { K::Bits(out) };
    let call = format!(
        "st.vfp(b, rt::VfpOp::{op}, {w}, &[{}], {f}, {gd})",
        xs.join(", ")
    );
    if g.guard.dead {
        return Ok(if out == 1 {
            V::Bool(false)
        } else {
            V::Bits(out, 0)
        });
    }
    Ok(match g.guard.s.clone() {
        None => g.dy(k, call),
        Some((s, _)) => g.dy(
            k,
            format!("if {s} {{ {call} }} else {{ b.konst(Width::new({out}), 0) }}"),
        ),
    })
}

#[cfg(test)]
mod tests {
    use relift_cpu_arm32::regs;

    #[test]
    fn the_flags_the_cut_names_are_slots() {
        let file = regs::regs();
        for (f, r) in [
            ("n", regs::N),
            ("z", regs::Z),
            ("c", regs::C),
            ("v", regs::V),
        ] {
            assert_eq!(file.decl(r).name, f);
        }
    }
}
