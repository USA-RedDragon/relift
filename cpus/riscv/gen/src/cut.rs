//! The RISC-V cut line: the sail-riscv functions the generator replaces
//! with calls on the template state `St` (`cpus/riscv/src/lift/rt.rs`) or
//! with the profile's configuration. Everything else the templates do is
//! the model's own Sail.
//!
//! - CONFIG: `config` (the profile's configuration values),
//!   `hartSupports` and `currentlyEnabled` (the profile's extension list), `cur_privilege` (the profile's privilege), `is_fiom_active`
//!   (`menvcfg.FIOM` and `senvcfg.FIOM` are clear), `generate_event` (no
//!   hardware performance counter events), `sail_branch_announce` and
//!   `redirect_callback` (no effect).
//! - REG: `X`, the general registers (x0 reads 0 and drops writes, kept
//!   by `St`). `PC` is the instruction's address and `nextPC` starts as the
//!   next one, both known at lift time; a write of `nextPC` is the block's
//!   branch.
//! - MEM: `vmem_read_addr` and `vmem_write_addr`, plain little-endian
//!   loads and stores of the effective address the model computes (the
//!   host maps guest memory, so translation, PMP, PMA and the misaligned
//!   access rules are the host's); `transform_effective_address` is the
//!   identity (no pointer masking) and `default_access_info` the profile's
//!   privilege.
//! - TRAP: `trap` and the `ExecutionResult` constructors that raise one
//!   (`Illegal_Instruction`, `Virtual_Instruction`): the exception's cause
//!   from the model's `exceptionType_bits`, a guarded exit or the block's
//!   static trap; the path ends. `zeros()` without a width (the
//!   exception context's instruction offset, which no template reads) is
//!   undefined.
//! - FENCE: `sail_barrier`, an IR fence of the barrier's order, or the
//!   intrinsic `riscv_fence_i` for `Barrier_RISCV_i`.
//! - CSR: `check_CSR_result` (the model's `check_CSR`, an illegal
//!   instruction exception where it fails: the profiles have no virtual
//!   privileges), `is_CSR_accessible` (whether the profile's hart has the CSR,
//!   decided at lift time by `St::csr_exists`), `stateen_allows_CSR_access`
//!   (true without Smstateen), `read_CSR`, `write_CSR`,
//!   `read_mip` and `read_sip` (the CSR file is the runtime's: the
//!   intrinsics `riscv_csr_read` and `riscv_csr_write`; the value a write
//!   leaves is not read), and the CSR callbacks (no effect).

use std::cell::Cell;

use relift_sail::eval::{Cpu, E, Gen, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

use crate::profile::{self, Profile};

/// The RISC-V layer.
#[derive(Default)]
pub struct Riscv;

thread_local! {
    static PROFILE: Cell<&'static Profile> = const { Cell::new(&profile::RV64I_M) };
}

/// Generates for `p` from now on.
pub fn set_profile(p: &'static Profile) {
    PROFILE.with(|c| c.set(p));
}

/// The profile being generated.
pub fn profile() -> &'static Profile {
    PROFILE.with(Cell::get)
}

/// Every cut function with its key in the template's doc line.
const CUT: &[(&str, &str)] = &[
    ("RV_retire", "RETIRE"),
    ("config", "CONFIG"),
    ("hartSupports", "CONFIG"),
    ("currentlyEnabled", "CONFIG"),
    ("is_fiom_active", "CONFIG"),
    ("generate_event", "CONFIG"),
    ("sail_branch_announce", "CONFIG"),
    ("redirect_callback", "CONFIG"),
    ("X", "REG"),
    ("vmem_read_addr", "MEM"),
    ("vmem_write_addr", "MEM"),
    ("transform_effective_address", "MEM"),
    ("default_access_info", "MEM"),
    ("trap", "TRAP"),
    ("Illegal_Instruction", "TRAP"),
    ("Virtual_Instruction", "TRAP"),
    ("sail_barrier", "FENCE"),
    ("check_CSR_result", "CSR"),
    ("is_CSR_accessible", "CSR"),
    ("stateen_allows_CSR_access", "CSR"),
    ("read_CSR", "CSR"),
    ("write_CSR", "CSR"),
    ("read_mip", "CSR"),
    ("read_sip", "CSR"),
    ("csr_read_callback", "CSR"),
    ("csr_write_callback", "CSR"),
    ("long_csr_write_callback", "CSR"),
];

/// The width of the general registers.
fn xlen() -> u32 {
    profile().xlen
}

impl Cpu for Riscv {
    fn cut(g: &mut Gen<'_, Riscv>, name: &str, a: &[V], hint: Option<u32>) -> R<Option<V>> {
        if name == "zeros" && a.is_empty() && hint.is_none() {
            return Ok(Some(V::Undef(None)));
        }
        cut(g, name, a)
    }

    fn init_reg(g: &mut Gen<'_, Riscv>, name: &str) -> Option<R<V>> {
        let w = xlen();
        match name {
            "PC" => Some(Ok(V::S(K::Bits(w), "st.pc()".into(), 0))),
            "nextPC" => Some(Ok(V::S(K::Bits(w), "st.next_pc()".into(), 0))),
            "cur_privilege" => Some(enum_member(g, "Privilege", profile().privilege)),
            _ => None,
        }
    }

    fn assign_reg(g: &mut Gen<'_, Riscv>, name: &str, v: &V) -> Option<R<()>> {
        match name {
            "nextPC" => {
                g.used_cut.insert("REG");
                Some(jump(g, v))
            }
            "PC" | "cur_privilege" => Some(fail(format!("a write of {name}"))),
            _ => None,
        }
    }
}

impl Stage for Riscv {
    const MAX_SPLIT: u32 = 10;
    const MERGE_ARMS: bool = true;
    const PURE_READS: &'static [&'static str] = &["st.x(", "st.csr_exists("];
}

/// The member `m` of enum `ty` as a concrete value.
fn enum_member(g: &Gen<'_, Riscv>, ty: &str, m: &str) -> R<V> {
    match g.m.enum_of.get(m) {
        Some((t, i)) if t == ty => Ok(V::Enum(t.as_str().into(), *i)),
        _ => fail(format!("no member {m} of {ty}")),
    }
}

/// The name of enum member `v`.
fn member_name(g: &Gen<'_, Riscv>, v: &V) -> R<String> {
    match v {
        V::Enum(t, i) => Ok(g.m.enums[t.as_ref()][*i].clone()),
        v => fail(format!("not a concrete enum member: {v:?}")),
    }
}

/// The value a raising path gives: the model's success result, with the
/// path ended when its condition is known at lift time.
fn raised(g: &mut Gen<'_, Riscv>) -> R<V> {
    let v = g.call("Retire_Success", Vec::new(), None)?;
    if g.guard.d.is_none() {
        g.guard.dead = true;
    }
    Ok(v)
}

/// Raises the exception with cause `cause`.
fn exception(g: &mut Gen<'_, Riscv>, cause: u128) -> R<V> {
    let gd = g.gd();
    g.effect(format!("st.exception(b, {cause}, {gd});"));
    raised(g)
}

/// The cause of the `ExceptionType` value `e`, from the model's
/// `exceptionType_bits`.
fn cause_of(g: &mut Gen<'_, Riscv>, e: &V) -> R<u128> {
    match g.call("exceptionType_bits", vec![e.clone()], None)? {
        V::Bits(_, c) => Ok(c),
        v => fail(format!("exception cause {v:?}")),
    }
}

/// A write of `nextPC`: the block's branch to `v`.
fn jump(g: &mut Gen<'_, Riscv>, v: &V) -> R<()> {
    let gd = g.gd();
    let t = if v.is_dyn() {
        format!("Target::Dynamic({})", g.dx(v)?)
    } else {
        format!("Target::Const(({}) as u64)", g.sx(v)?)
    };
    g.effect(format!("st.jump(b, {t}, {gd});"));
    Ok(())
}

/// A register number: the bits of a `Regidx`.
fn reg_no(g: &mut Gen<'_, Riscv>, v: &V) -> R<String> {
    let bits = match v {
        V::Union(c, x) if c.as_ref() == "Regidx" => x.as_ref(),
        v => return fail(format!("register index {v:?}")),
    };
    Ok(format!("({}) as u8", g.sx(bits)?))
}

/// A value argument as an IR value of its own width.
fn value(g: &mut Gen<'_, Riscv>, v: &V) -> R<String> {
    let v = g.bitify(v)?;
    Ok(g.dx(&v)?.to_string())
}

/// The bits of a `Virtaddr`.
fn vaddr(v: &V) -> R<V> {
    match v {
        V::Union(c, x) if c.as_ref() == "Virtaddr" => Ok((**x).clone()),
        v => fail(format!("virtual address {v:?}")),
    }
}

/// A CSR number as a static `u16` expression and the word bits it reads.
fn csr_no(g: &Gen<'_, Riscv>, v: &V) -> R<(String, u64)> {
    match v {
        V::Bits(12, _) | V::S(K::Bits(12), _, _) => {
            Ok((format!("(({}) as u16)", g.sx(v)?), v.deps()))
        }
        V::D(..) => fail("a CSR number known only at run time"),
        v => fail(format!("CSR number {v:?}")),
    }
}

/// A read of CSR `c` (a static `u16` expression), made only on the path
/// that reads it: under a static condition the read is in the arm where it
/// holds and the other arm gives zero.
fn csr_read(g: &mut Gen<'_, Riscv>, c: &str) -> V {
    let w = xlen();
    let gd = g.gd();
    let call = format!("st.csr_read(b, {c}, {gd})");
    match g.guard.s.clone() {
        None => g.dy(K::Bits(w), call),
        Some((s, _)) => g.dy(
            K::Bits(w),
            format!("if {s} {{ {call} }} else {{ b.konst(Width::new({w}), 0) }}"),
        ),
    }
}

/// The value of the configuration entry `path` for the profile.
fn config(path: &str) -> R<V> {
    Ok(match path {
        "base.xlen" => V::Int(i128::from(xlen())),
        "base.E" => V::Bool(false),
        "extensions.Svbare.sfence_vma_illegal_if_svbare_only" => V::Bool(true),
        "platform.wfi_available_to_user_mode" => V::Bool(false),
        p => return fail(format!("the configuration value {p}")),
    })
}

/// The fence a barrier kind orders, as `St::fence`'s order.
fn barrier(kind: &str) -> R<&'static str> {
    Ok(match kind {
        "Barrier_RISCV_r_r" | "Barrier_RISCV_r_rw" => "Order::Acquire",
        "Barrier_RISCV_rw_w" | "Barrier_RISCV_w_w" => "Order::Release",
        "Barrier_RISCV_tso" => "Order::AcqRel",
        "Barrier_RISCV_rw_rw"
        | "Barrier_RISCV_w_rw"
        | "Barrier_RISCV_rw_r"
        | "Barrier_RISCV_r_w"
        | "Barrier_RISCV_w_r" => "Order::SeqCst",
        k => return fail(format!("barrier {k}")),
    })
}

fn cut(g: &mut Gen<'_, Riscv>, name: &str, a: &[V]) -> R<Option<V>> {
    let Some(&(_, key)) = CUT.iter().find(|(c, _)| *c == name) else {
        return Ok(None);
    };
    g.used_cut.insert(key);
    let v = match name {
        "hartSupports" | "currentlyEnabled" => {
            let ext = member_name(g, &a[0])?;
            V::Bool(profile().exts.contains(&ext.as_str()))
        }
        "RV_retire" => match &a[0] {
            V::Union(c, _) if c.as_ref() == "Retire_Success" => V::Unit,
            V::Undef(None) => V::Unit,
            v => return fail(format!("the instruction ends with {v:?}")),
        },
        "config" => {
            let path = match &a[0] {
                V::Str(p) => p.to_string(),
                v => return fail(format!("config of {v:?}")),
            };
            config(&path)?
        }
        "is_fiom_active" => V::Bool(false),
        "generate_event" | "sail_branch_announce" | "redirect_callback" => V::Unit,
        "csr_read_callback" | "csr_write_callback" | "long_csr_write_callback" => V::Unit,
        "X" => match a {
            [r] => {
                let n = reg_no(g, r)?;
                g.dy(K::Bits(xlen()), format!("st.x(b, {n})"))
            }
            [r, x] => {
                let n = reg_no(g, r)?;
                let x = value(g, x)?;
                let gd = g.gd();
                g.effect(format!("st.set_x(b, {n}, {x}, {gd});"));
                V::Unit
            }
            _ => return fail("X with neither one nor two arguments"),
        },
        "transform_effective_address" => a[0].clone(),
        "default_access_info" => {
            let p = enum_member(g, "Privilege", profile().privilege)?;
            V::Struct(
                "AccessInfo".into(),
                std::rc::Rc::new(vec![
                    ("eff_privilege".into(), p),
                    ("pmlen".into(), V::Undef(None)),
                    ("as_guest".into(), V::Bool(false)),
                ]),
            )
        }
        "vmem_read_addr" => {
            let addr = value(g, &vaddr(&a[0])?)?;
            let n = g.cint(&a[1])?;
            let gd = g.gd();
            let d = g.dy(
                K::Bits(8 * n as u32),
                format!("st.load(b, {addr}, {n}, {gd})"),
            );
            V::Union("Ok".into(), Box::new(d))
        }
        "vmem_write_addr" => {
            let addr = value(g, &vaddr(&a[0])?)?;
            let n = g.cint(&a[1])?;
            let d = value(g, &a[2])?;
            let gd = g.gd();
            g.effect(format!("st.store(b, {addr}, {n}, {d}, {gd});"));
            V::Union("Ok".into(), Box::new(V::Bool(true)))
        }
        "trap" => {
            let e = match &a[0] {
                V::Struct(_, fs) => fs
                    .iter()
                    .find(|(f, _)| f == "trap")
                    .map(|(_, v)| v.clone())
                    .ok_or_else(|| E::Fail("an exception context without trap".into()))?,
                v => return fail(format!("trap of {v:?}")),
            };
            let c = cause_of(g, &e)?;
            exception(g, c)?
        }
        "Illegal_Instruction" | "Virtual_Instruction" => {
            let ctor = if name == "Illegal_Instruction" {
                "E_Illegal_Instr"
            } else {
                "E_Virtual_Instr"
            };
            let e = g.call(ctor, Vec::new(), None)?;
            let c = cause_of(g, &e)?;
            exception(g, c)?
        }
        "sail_barrier" => {
            let k = member_name(g, &a[0])?;
            let gd = g.gd();
            if k == "Barrier_RISCV_i" {
                g.effect(format!("st.fence_i(b, {gd});"));
            } else {
                let o = barrier(&k)?;
                g.effect(format!("st.fence(b, {o}, {gd});"));
            }
            V::Unit
        }
        "is_CSR_accessible" => {
            let (c, d) = csr_no(g, &a[0])?;
            if let V::Bits(_, n) = &a[0] {
                g.st(K::Bool, format!("st.csr_exists({n:#x})"), 0)
            } else {
                g.st(K::Bool, format!("st.csr_exists({c})"), d)
            }
        }
        "stateen_allows_CSR_access" => V::Bool(!profile().exts.contains(&"Ext_Smstateen")),
        "check_CSR_result" => {
            let ok = g.call("check_CSR", a.to_vec(), None)?;
            let bad = g.not(&ok)?;
            g.run_if(&bad, &mut |g| {
                let e = g.call("E_Illegal_Instr", Vec::new(), None)?;
                let c = cause_of(g, &e)?;
                exception(g, c)
            })?;
            g.call("CSR_Check_OK", Vec::new(), None)?
        }
        "read_CSR" => {
            let (c, _) = csr_no(g, &a[0])?;
            csr_read(g, &c)
        }
        "read_mip" | "read_sip" => {
            let n = if name == "read_mip" { 0x344 } else { 0x144 };
            let v = csr_read(g, &format!("{n:#x}"));
            V::Bf("Minterrupts".into(), Box::new(v))
        }
        "write_CSR" => {
            let (c, _) = csr_no(g, &a[0])?;
            let x = value(g, &a[1])?;
            let gd = g.gd();
            g.effect(format!("st.csr_write(b, {c}, {x}, {gd});"));
            V::Union("Ok".into(), Box::new(V::Undef(Some(xlen()))))
        }
        _ => unreachable!("{name} is in the cut list"),
    };
    Ok(Some(v))
}
