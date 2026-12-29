//! The MIPS cut line: the Sail functions and registers the generator
//! replaces with calls on the profile lifter's `St` (the VR4300's is
//! `cpus/mips/src/vr4300/lift/rt.rs`). Everything CPU-specific that can be
//! said in Sail is in the profile's overlay (`vr4300.sail`, `r3000a.sail`);
//! what is here is guest state access, branches and delay slots, address
//! translation, the bus, exceptions and the FPU. A profile's `St` has the
//! methods of the cuts its templates use; a cut a profile has no state for
//! (the FPU on the R3000A) fails to compile there, so its overlay must not
//! reach it.
//!
//! - GPR: `rGPR` and `wGPR` (`r0` reads 0 and drops writes, kept by `St`);
//!   on the R3000A also `wGPR_load`, the write of a load, which lands one
//!   instruction late, and `rGPR_merge`, the read of LWL and LWR that sees
//!   a load in flight to the same register; on the R5900 also `rGPRq` and
//!   `wGPRq`, all 128 bits of a general register (`rGPR` and `wGPR` are
//!   its low 64 bits);
//!   `rFPR` and `wFPR`, the 64-bit FPU registers as the FR=1 view (the
//!   R5900's 32-bit ones in the low half).
//! - VU (R5900 COP2, `vu.sail`): `rVF` and `wVF`, the 128-bit vector
//!   registers, `rVI` and `wVI`, the 16-bit integer registers, `VU_LoadQ`
//!   and `VU_StoreQ`, a quadword of VU0 data memory, `VU_CtrlRead` and
//!   `VU_CtrlWrite`, the control registers the runtime owns, and
//!   `VU_CallMS`, the start of a VU0 microprogram.
//! - VFPU (Allegrex COP2, `vfpu.sail`): `rVR` and `wVR`, the 128 single
//!   registers by slot (matrix, column, row), and `MIPS_Cop2Usable`.
//! - SYS: every other model register (HI, LO, the CP0 registers, FCR31)
//!   through `st.reg` and `st.set_reg` by name, when the lifter's register
//!   file has a slot of that name. `PC` is the instruction's
//!   address and `InBranchDelay` is known at lift time: the frontend lifts a
//!   delay slot inside its branch's block.
//! - DELAY: `NextInBranchDelay = 1` marks a delay slot, `NextPC = PC + 8`
//!   is a likely branch's annul, and any other `NextPC` write (ERET) is a
//!   jump without a slot.
//! - BRANCH: `MIPS_Branch`, the overlay's `execute_branch`.
//! - MEM: `TLBTranslate`, the memory wrappers and `SignalException*` (a
//!   guarded exit to the exception path, or a static one).
//! - COP: `checkCP0Access` and `MIPS_Cop1Usable`, guards on the coprocessor
//!   usable bits.
//! - FPU: `MIPS_Fp` and `MIPS_FpCmp` with the operation and format known in
//!   each template, and `MIPS_FpUnimpl`, the unimplemented-operation FPE.
//!   The Allegrex calls `MIPS_Fp` for single (0x10), double (0x11, an exact
//!   intermediate) and word (0x14) operands at nearest even, and does its
//!   flags and the other rounding modes in Sail.
//! - CP0: `MIPS_Random`, `MIPS_Tlb`, `MIPS_Cache` and `MIPS_Cp0Sync`, state
//!   and effects the runtime owns.
//! - ALLEGREX: `MIPS_Syscall` (the 20-bit code of SYSCALL), `MIPS_SysRead`
//!   and `MIPS_SysWrite` (a register of a space the runtime owns: COP0
//!   registers without a slot, the interrupt controller, HALT).
//! - CYCLES: `MIPS_Cycles`, the cycles the instruction takes beyond its
//!   issue cycle (known in each template).

use std::cell::Cell;

use relift_sail::eval::{Cpu, E, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

use crate::profile::{self, Profile};

/// The MIPS layer.
#[derive(Default)]
pub struct Mips;

thread_local! {
    /// The profile of the overlay being generated.
    static PROFILE: Cell<&'static Profile> = const { Cell::new(&profile::VR4300) };
}

/// Generates for `p` from now on.
pub fn set_profile(p: &'static Profile) {
    PROFILE.with(|c| c.set(p));
}

/// The profile being generated.
pub fn profile() -> &'static Profile {
    PROFILE.with(Cell::get)
}

/// The model and overlay functions the cut replaces.
const CUT: &[&str] = &[
    "rGPR",
    "wGPR",
    "rGPR_merge",
    "wGPR_load",
    "rGPRq",
    "wGPRq",
    "rGDraw",
    "wGDraw",
    "rGCraw",
    "wGCraw",
    "MIPS_Cop2Usable",
    "rVF",
    "wVF",
    "rVR",
    "wVR",
    "rVI",
    "wVI",
    "VU_LoadQ",
    "VU_StoreQ",
    "VU_CtrlRead",
    "VU_CtrlWrite",
    "VU_CallMS",
    "rFPR",
    "wFPR",
    "MIPS_Branch",
    "MIPS_DivZero",
    "MIPS_UserSync",
    "TLBTranslate",
    "MEMr_wrapper",
    "MEMr_reserve_wrapper",
    "MEMw_wrapper",
    "MEMw_conditional_wrapper",
    "SignalException",
    "SignalExceptionBadAddr",
    "SignalExceptionTLB",
    "checkCP0Access",
    "MIPS_Cop1Usable",
    "MIPS_Fp",
    "MIPS_FpCmp",
    "MIPS_FpUnimpl",
    "MIPS_FpTrap",
    "MIPS_Div",
    "MIPS_Random",
    "MIPS_Tlb",
    "MIPS_Cache",
    "MIPS_Cp0Sync",
    "MIPS_Syscall",
    "MIPS_SysRead",
    "MIPS_SysWrite",
    "EE_Cop0Read",
    "EE_Cop0Write",
    "EE_Cpcond0",
];

/// The width of model register `name` when the template reads it as a
/// dynamic value: a bit vector, a bitfield or a boolean.
fn sys_width(g: &Gen<'_, Mips>, name: &str) -> Option<u32> {
    let (ty, _) = g.m.registers.get(name)?;
    let mut ty = ty.trim();
    if let Some(t) = g.m.types.get(ty) {
        ty = t.trim().trim_start_matches('(').trim_end_matches(')');
    }
    if let Some(n) = ty.strip_prefix("bits(").and_then(|r| r.strip_suffix(')')) {
        return n.trim().parse().ok();
    }
    if let Some((w, _)) = g.m.bitfields.get(ty) {
        return Some(*w);
    }
    (ty == "bool").then_some(1)
}

/// Refuses a model register the lifter's register file has no slot for.
fn has_slot(name: &str) -> R<()> {
    if (profile().has_slot)(name) {
        Ok(())
    } else {
        fail(format!("the register file has no slot for {name}"))
    }
}

/// The `r5900-fpu.sail` functions written once as shared helpers: the
/// adder, the multiplier, the multiply-add, the divider, the root and the
/// conversions, each with its circuits.
const OUTLINED: &[&str] = &[
    "fp_add",
    "fp_mul",
    "fp_ee_residue",
    "fp_madd",
    "fp_ee_digits",
    "fp_div",
    "fp_sqrt",
    "fp_rsqrt",
    "fp_cvt_ws",
    "fp_cvt_sw",
    "fp_max",
    "fp_min",
];

/// The `vfpu-b.sail` functions of the Allegrex's function unit written once
/// as shared helpers: each lane of VRCP, VRSQ, VSQRT, VSIN, VCOS, VEXP2,
/// VLOG2, VASIN and VROT calls one, with its coefficient tables.
const OUTLINED_ALLEGREX: &[&str] = &[
    "vt_rcp", "vt_root", "vt_sin", "vt_exp2", "vt_log2", "vt_asin",
];

/// The bitfield type of model register `name`, if it has one.
fn bitfield_of(g: &Gen<'_, Mips>, name: &str) -> Option<String> {
    let (ty, _) = g.m.registers.get(name)?;
    let ty = ty.trim().to_string();
    g.m.bitfields.contains_key(&ty).then_some(ty)
}

impl Cpu for Mips {
    fn cut(g: &mut Gen<'_, Mips>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    /// The R5900's FPU circuits (`r5900-fpu.sail`), which the FPU and every
    /// VU lane call, and the Allegrex's function unit are shared helpers
    /// instead of inline code.
    fn outline(name: &str) -> bool {
        match profile().name {
            "r5900" => OUTLINED.contains(&name),
            "allegrex" => OUTLINED_ALLEGREX.contains(&name),
            _ => false,
        }
    }

    fn init_reg(g: &mut Gen<'_, Mips>, name: &str) -> Option<R<V>> {
        match name {
            "PC" => Some(Ok(V::S(K::Bits(64), "st.pc()".into(), 0))),
            "InBranchDelay" => Some(Ok(g.st(K::Bits(1), "u128::from(st.in_delay())", 0))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, Mips>, name: &str) -> Option<R<V>> {
        if name == "PC" || name == "InBranchDelay" {
            return None;
        }
        let w = sys_width(g, name)?;
        if let Err(e) = has_slot(name) {
            return Some(Err(e));
        }
        g.used_cut.insert("SYS");
        let v = g.dy(K::Bits(w), format!("st.reg(b, \"{name}\")"));
        Some(Ok(match bitfield_of(g, name) {
            Some(t) => V::Bf(t.into(), Box::new(v)),
            None => v,
        }))
    }

    fn assign_reg(g: &mut Gen<'_, Mips>, name: &str, v: &V) -> Option<R<()>> {
        match name {
            "NextInBranchDelay" => {
                g.used_cut.insert("DELAY");
                return Some(delay_slot(g, v));
            }
            "NextPC" => {
                g.used_cut.insert("DELAY");
                return Some(next_pc(g, v));
            }
            _ => {}
        }
        sys_width(g, name)?;
        if let Err(e) = has_slot(name) {
            return Some(Err(e));
        }
        g.used_cut.insert("SYS");
        Some(set_reg(g, name, v))
    }
}

impl Stage for Mips {
    const MAX_SPLIT: u32 = 10;
    const PURE_READS: &'static [&'static str] = &[
        "st.reg(",
        "st.gpr(",
        "st.gpr_merge(",
        "st.gpr128(",
        "st.gd(",
        "st.gc(",
        "st.fpr(",
        "st.vf(",
        "st.vi(",
        "st.vr(",
    ];
}

fn delay_slot(g: &mut Gen<'_, Mips>, v: &V) -> R<()> {
    let gd = g.gd();
    match v {
        V::Bits(1, 1) => g.effect(format!("st.delay_slot(b, {gd});")),
        V::Bits(1, 0) => {}
        _ => return fail("dynamic NextInBranchDelay"),
    }
    Ok(())
}

/// A static `NextPC` is the `PC + 8` of a likely branch that annuls its
/// slot; a dynamic one is ERET's jump.
fn next_pc(g: &mut Gen<'_, Mips>, v: &V) -> R<()> {
    let gd = g.gd();
    if v.is_dyn() {
        let x = g.dx(v)?;
        g.effect(format!("st.jump_now(b, {x}, {gd});"));
    } else {
        let x = g.sx(v)?;
        g.effect(format!("st.annul(b, ({x}) as u64, {gd});"));
    }
    Ok(())
}

fn set_reg(g: &mut Gen<'_, Mips>, name: &str, v: &V) -> R<()> {
    let v = match v {
        V::Bf(_, x) => (**x).clone(),
        v => v.clone(),
    };
    let v = g.bitify(&v)?;
    let x = g.dx(&v)?;
    let gd = g.gd();
    g.effect(format!("st.set_reg(b, \"{name}\", {x}, {gd});"));
    Ok(())
}

fn enum_name(g: &Gen<'_, Mips>, v: &V, ty: &str) -> R<String> {
    match v {
        V::Enum(_, i) => Ok(g.m.enums[ty][*i].clone()),
        V::Union(c, _) => Ok(c.to_string()),
        v => fail(format!("symbolic {ty}: {v:?}")),
    }
}

/// After an exception the rest of this path does not run: a static path
/// ends, a dynamic one leaves the block at run time (a guarded exit).
fn exception(g: &mut Gen<'_, Mips>, name: &str, addr: Option<&V>) -> R<V> {
    let gd = g.gd();
    let a = match addr {
        Some(a) => format!("Some({})", g.dx(a)?),
        None => "None".into(),
    };
    g.effect(format!("st.exception(b, Exc::{name}, {a}, {gd});"));
    if g.guard.d.is_none() {
        g.guard.dead = true;
    }
    Ok(V::Undef(None))
}

/// A concrete bit-vector argument, or a split request for a symbolic one.
fn concrete(v: &V, what: &str) -> R<u128> {
    match v {
        V::Bits(_, x) => Ok(*x),
        V::S(_, _, d) if *d != 0 => Err(E::Split(*d)),
        v => fail(format!("symbolic {what}: {v:?}")),
    }
}

/// A register number argument as the Rust expression of a `u8`.
fn reg_no(g: &mut Gen<'_, Mips>, v: &V) -> R<String> {
    Ok(format!("({}) as u8", g.sx(v)?))
}

/// A value argument as an IR value.
fn value(g: &mut Gen<'_, Mips>, v: &V) -> R<String> {
    let v = g.bitify(v)?;
    Ok(g.dx(&v)?.to_string())
}

fn cut(g: &mut Gen<'_, Mips>, name: &str, a: &[V]) -> R<Option<V>> {
    if name == "addrWrapperUnaligned" && matches!(profile().name, "mips32r2" | "mips64r2") {
        let addr = g.dx(&a[0])?;
        let side = enum_name(g, &a[2], "WordTypeUnaligned")?;
        let args = match (profile().name, side.as_str()) {
            ("mips32r2", "WL") => "true",
            ("mips32r2", "WR") => "false",
            ("mips64r2", "WL") => "true, 4",
            ("mips64r2", "WR") => "false, 4",
            ("mips64r2", "DL") => "true, 8",
            ("mips64r2", "DR") => "false, 8",
            _ => return fail("Linux MIPS partial memory side"),
        };
        g.used_cut.insert("addrWrapperUnaligned");
        let pair = g.dy_name(format!("st.partial_range(b, {addr}, {args})"));
        return Ok(Some(V::tuple(vec![
            g.dy(K::Bits(64), format!("{pair}.0")),
            g.dy(K::Int, format!("{pair}.1")),
        ])));
    }
    if name == "MIPS_Cycles" {
        let n = g.cint(&a[0])?;
        if n > 0 {
            g.used_cut.insert("MIPS_Cycles");
            let gd = g.gd();
            g.effect(format!("st.cycles(b, {n}, {gd});"));
        }
        return Ok(Some(V::Unit));
    }
    let Some(&key) = CUT.iter().find(|c| **c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "rGPR" | "rFPR" | "rGPR_merge" => {
            let r = reg_no(g, &a[0])?;
            let f = match name {
                "rGPR" => "gpr",
                "rGPR_merge" => "gpr_merge",
                _ => "fpr",
            };
            g.dy(K::Bits(64), format!("st.{f}(b, {r})"))
        }
        "rGPRq" => {
            let r = reg_no(g, &a[0])?;
            g.dy(K::Bits(128), format!("st.gpr128(b, {r})"))
        }
        "wGPRq" => {
            let r = reg_no(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set_gpr128(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "rVR" => {
            let r = reg_no(g, &a[0])?;
            g.dy(K::Bits(32), format!("st.vr(b, {r})"))
        }
        "wVR" => {
            let r = reg_no(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set_vr(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "rVF" | "rVI" => {
            let r = reg_no(g, &a[0])?;
            let (f, w) = if name == "rVF" {
                ("vf", 128)
            } else {
                ("vi", 16)
            };
            g.dy(K::Bits(w), format!("st.{f}(b, {r})"))
        }
        "wVF" | "wVI" => {
            let r = reg_no(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            let f = if name == "wVF" { "set_vf" } else { "set_vi" };
            g.effect(format!("st.{f}(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "VU_LoadQ" => {
            let x = value(g, &a[0])?;
            let gd = g.gd();
            g.dy(K::Bits(128), format!("st.vu_load(b, {x}, {gd})"))
        }
        "VU_StoreQ" => {
            let x = value(g, &a[0])?;
            let v = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.vu_store(b, {x}, {v}, {gd});"));
            V::Unit
        }
        "VU_CtrlRead" => {
            let n = concrete(&a[0], "VU control register")?;
            g.dy(K::Bits(32), format!("st.vu_ctrl(b, {n})"))
        }
        "VU_CtrlWrite" => {
            let n = concrete(&a[0], "VU control register")?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.set_vu_ctrl(b, {n}, {x}, {gd});"));
            V::Unit
        }
        "VU_CallMS" => {
            let x = value(g, &a[0])?;
            let gd = g.gd();
            g.effect(format!("st.vu_callms(b, {x}, {gd});"));
            V::Unit
        }
        "rGDraw" | "rGCraw" => {
            let r = reg_no(g, &a[0])?;
            let f = if name == "rGDraw" { "gd" } else { "gc" };
            g.dy(K::Bits(32), format!("st.{f}(b, {r})"))
        }
        "wGDraw" | "wGCraw" => {
            let r = reg_no(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            let f = if name == "wGDraw" { "set_gd" } else { "set_gc" };
            g.effect(format!("st.{f}(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "wGPR" | "wFPR" | "wGPR_load" => {
            let r = reg_no(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            let f = match name {
                "wGPR" => "set_gpr",
                "wGPR_load" => "set_gpr_load",
                _ => "set_fpr",
            };
            g.effect(format!("st.{f}(b, {r}, {x}, {gd});"));
            V::Unit
        }
        "MIPS_Branch" => {
            let t = if a[0].is_dyn() {
                format!("Target::Dynamic({})", g.dx(&a[0])?)
            } else {
                format!("Target::Const(({}) as u64)", g.sx(&a[0])?)
            };
            let gd = g.gd();
            g.effect(format!("st.branch(b, {t}, {gd});"));
            V::Unit
        }
        "TLBTranslate" if matches!(profile().name, "mips32r2" | "mips64r2") => a[0].clone(),
        "MIPS_DivZero" => {
            let gd = g.gd();
            g.effect(format!("st.div_zero(b, {gd});"));
            V::Unit
        }
        "MIPS_UserSync" => {
            let gd = g.gd();
            g.effect(format!("st.sync(b, {gd});"));
            V::Unit
        }
        "TLBTranslate" => {
            let kind = enum_name(g, &a[1], "MemAccessType")?;
            let x = g.dx(&a[0])?;
            let gd = g.gd();
            g.dy(
                K::Bits(64),
                format!("st.translate(b, {x}, Access::{kind}, {gd})"),
            )
        }
        "MEMr_wrapper" | "MEMr_reserve_wrapper" => {
            let n = g.cint(&a[1])?;
            let x = g.dx(&a[0])?;
            let gd = g.gd();
            let ll = name == "MEMr_reserve_wrapper";
            g.dy(
                K::Bits(8 * n as u32),
                format!("st.load(b, {x}, {n}, {ll}, {gd})"),
            )
        }
        "MEMw_wrapper" | "MEMw_conditional_wrapper" => {
            let n = g.cint(&a[1])?;
            let x = g.dx(&a[0])?;
            let d = value(g, &a[2])?;
            let gd = g.gd();
            if name == "MEMw_wrapper" {
                g.effect(format!("st.store(b, {x}, {n}, {d}, {gd});"));
                V::Unit
            } else {
                g.dy(K::Bool, format!("st.store_cond(b, {x}, {n}, {d}, {gd})"))
            }
        }
        "SignalException" => {
            let e = enum_name(g, &a[0], "Exception")?;
            exception(g, &e, None)?
        }
        "SignalExceptionBadAddr" | "SignalExceptionTLB" => {
            let e = enum_name(g, &a[0], "Exception")?;
            exception(g, &e, Some(&a[1]))?
        }
        "MIPS_FpUnimpl" => exception(g, "FPE", None)?,
        "MIPS_FpTrap" => {
            let rt = reg_no(g, &a[0])?;
            let gd = g.gd();
            g.effect(format!("st.fp_trap(b, {rt}, {gd});"));
            V::Unit
        }
        "checkCP0Access" | "MIPS_Cop1Usable" | "MIPS_Cop2Usable" => {
            let n = match name {
                "checkCP0Access" => 0,
                "MIPS_Cop1Usable" => 1,
                _ => 2,
            };
            let gd = g.gd();
            g.effect(format!("st.check_cop(b, {n}, {gd});"));
            V::Unit
        }
        "MIPS_Fp" => {
            let op = concrete(&a[0], "fp operation")?;
            let fmt = concrete(&a[1], "fp format")?;
            let x = value(g, &a[2])?;
            let y = value(g, &a[3])?;
            let gd = g.gd();
            g.dy(
                K::Bits(64),
                format!("st.fp(b, {op:#x}, {fmt:#x}, {x}, {y}, {gd})"),
            )
        }
        "MIPS_FpCmp" => {
            let cond = concrete(&a[0], "fp condition")?;
            let test = if let Some(cc) = a.get(4) {
                let field = format!("(({}) as u32) << 4", g.sx(cc)?);
                if cond == 0 {
                    field
                } else {
                    format!("{cond:#x} | {field}")
                }
            } else {
                format!("{cond:#x}")
            };
            let fmt = concrete(&a[1], "fp format")?;
            let x = value(g, &a[2])?;
            let y = value(g, &a[3])?;
            let gd = g.gd();
            g.effect(format!("st.fp_cmp(b, {test}, {fmt:#x}, {x}, {y}, {gd});"));
            V::Unit
        }
        "MIPS_Div" => {
            let x = value(g, &a[0])?;
            let y = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.div_word(b, {x}, {y}, {gd});"));
            V::Unit
        }
        "MIPS_Random" => g.dy(K::Bits(64), "st.random(b)"),
        "MIPS_Tlb" => {
            let op = concrete(&a[0], "TLB operation")?;
            let gd = g.gd();
            g.effect(format!("st.tlb(b, {op}, {gd});"));
            V::Unit
        }
        "MIPS_Cache" => {
            let op = concrete(&a[0], "cache operation")?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.cache(b, {op:#x}, {x}, {gd});"));
            V::Unit
        }
        "MIPS_Cp0Sync" => {
            let gd = g.gd();
            g.effect(format!("st.cp0_sync(b, {gd});"));
            V::Unit
        }
        "MIPS_Syscall" => {
            let x = value(g, &a[0])?;
            let gd = g.gd();
            g.effect(format!("st.syscall(b, {x}, {gd});"));
            V::Unit
        }
        "MIPS_SysRead" => {
            let space = concrete(&a[0], "system register space")?;
            let rd = value(g, &a[1])?;
            g.dy(K::Bits(32), format!("st.sys_read(b, {space}, {rd})"))
        }
        "MIPS_SysWrite" => {
            let space = concrete(&a[0], "system register space")?;
            let rd = value(g, &a[1])?;
            let x = value(g, &a[2])?;
            let gd = g.gd();
            g.effect(format!("st.sys_write(b, {space}, {rd}, {x}, {gd});"));
            V::Unit
        }
        "EE_Cop0Read" => {
            let rd = concrete(&a[0], "COP0 register")?;
            let low = g.sx(&a[1])?;
            g.dy(
                K::Bits(32),
                format!("st.cop0_read(b, {rd}, ({low}) as u32)"),
            )
        }
        "EE_Cop0Write" => {
            let rd = concrete(&a[0], "COP0 register")?;
            let low = g.sx(&a[1])?;
            let x = value(g, &a[2])?;
            let gd = g.gd();
            g.effect(format!(
                "st.cop0_write(b, {rd}, ({low}) as u32, {x}, {gd});"
            ));
            V::Unit
        }
        "EE_Cpcond0" => g.dy(K::Bits(1), "st.cpcond0(b)"),
        _ => return fail(format!("{name} is in the cut list but has no cut")),
    };
    Ok(Some(v))
}
