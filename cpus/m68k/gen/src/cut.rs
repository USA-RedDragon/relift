//! The 68000 cut line: the Sail functions the generator replaces with
//! calls into the template's `St` (`cpus/m68k/src/lift/rt.rs`). Everything
//! that can be said in Sail is in the model or the overlay
//! (`cpus/m68k/sail/m68000.sail`); what is here is guest state access, the
//! bus, the instruction stream, the block end and exception sites.
//!
//! - STATE: `__m68k_D`, `__m68k_Dset`, `__m68k_A`, `__m68k_Aset` (D0-D7,
//!   A0-A6) and the model registers USP, ISP, SR_T1, SR_S, SR_IPL, CCR_X,
//!   CCR_N, CCR_Z, CCR_V, CCR_C, read and written as St slots.
//! - BUS: `__m68k_read`, `__m68k_write` (one access of 1, 2 or 4 bytes on
//!   the 24-bit bus, after the model's alignment check), `__m68k_iword`
//!   (an instruction-stream word, known when lifting), `__m68k_tas` (TAS's
//!   locked read-modify-write).
//! - CTRL: `__m68k_end` (the next PC), the PROC_STATE writes of STOP and
//!   of the double bus fault, the machine's side of STOP and RESET
//!   (`__m68k_stop`, `__m68k_reset`), the inputs of an entry block (the
//!   return address and the new mask, `__m68k_ret`, `__m68k_level`), and every `throw(E_exc(..))`: the model's
//!   exception processing (`take_exception`) is evaluated at the throw
//!   site, under a lift-time flag the St sets when it lifts the block a
//!   second time after the site's guard left the first one.
//! - TIME: `__m68k_cycles`, `__m68k_cycles_dyn` (overlay timing).
//!
//! Guest registers are the constants of `cpus/m68k/src/regs.rs`.

use std::cell::RefCell;

use relift_sail::ast::Expr;
use relift_sail::eval::{Cpu, Gen, Guard, R, fail};
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

/// The per-run state of the cut.
#[derive(Default)]
pub struct M68k {
    /// Exception sites emitted so far.
    pub sites: u32,
    /// The AST constructor the decoder chose.
    pub ast: Option<String>,
}

thread_local! {
    /// The constructor of the last finished run, for the form table.
    pub static LAST_AST: RefCell<Option<String>> = const { RefCell::new(None) };
    /// The exception sites of the last finished run.
    pub static LAST_SITES: RefCell<u32> = const { RefCell::new(0) };
    /// Set while generating the shared exception templates (`__ExcM68K`).
    pub static EXC_GROUP: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
}

/// The model state an exception site hands to the shared exception
/// template, in the order of `__m68k_xin` (m68000.sail section 3b); the
/// fault address is input 7.
const XIN: &[&str] = &[
    "INSTR_PC",
    "FAULT_POS",
    "IR",
    "PC",
    "FAULT_FC",
    "FAULT_IS_READ",
    "FAULT_IS_PROG",
];

/// Inputs after the fault address (index 8 on).
const XIN_TAIL: &[&str] = &["FAULT_IN"];

fn exc_group() -> bool {
    EXC_GROUP.with(|c| c.get())
}

/// Model registers that are guest state, with their St slot and width.
const SLOTS: &[(&str, &str, u32)] = &[
    ("USP", "USP", 32),
    ("ISP", "ISP", 32),
    ("SR_T1", "T1", 0),
    ("SR_S", "S", 0),
    ("SR_IPL", "IPL", 3),
    ("CCR_X", "X", 0),
    ("CCR_N", "N", 0),
    ("CCR_Z", "Z", 0),
    ("CCR_V", "V", 0),
    ("CCR_C", "C", 0),
];

/// Checks that every St slot the cut emits is a register of the lifter's
/// file (`relift_cpu_m68k::regs`) with the width the cut gives it.
pub fn check_slots() -> Result<(), String> {
    for (model, s, w) in SLOTS {
        let lower = s.to_ascii_lowercase();
        let decl = relift_cpu_m68k::regs::DECLS
            .iter()
            .find(|d| d.name == lower)
            .ok_or_else(|| format!("{model}: no register {lower} in relift_cpu_m68k::regs"))?;
        let want = if *w == 0 { 1 } else { *w };
        if decl.width.bits() != want {
            return Err(format!(
                "{model}: regs::{s} is {} bits, the cut writes {want}",
                decl.width.bits()
            ));
        }
    }
    Ok(())
}

fn slot(name: &str) -> Option<(&'static str, u32)> {
    SLOTS
        .iter()
        .find(|(n, _, _)| *n == name)
        .map(|(_, s, w)| (*s, *w))
}

fn kind(w: u32) -> K {
    if w == 0 { K::Bool } else { K::Bits(w) }
}

fn never() -> Guard {
    Guard {
        dead: true,
        s: None,
        d: None,
    }
}

fn reg_no(v: &V) -> R<String> {
    match v {
        V::Bits(_, x) => Ok(format!("{x}u32")),
        V::Int(i) => Ok(format!("{i}u32")),
        V::S(_, e, _) => Ok(format!("(({e}) as u32)")),
        _ => fail(format!("register number {v:?}")),
    }
}

/// Bool registers of the model with no initial value: per-instruction
/// latches (fault latches) or 020+ state the 68000 keeps false.
const FALSE_BOOLS: &[&str] = &[
    "SR_T0",
    "SR_M",
    "FAULT_IS_PROG",
    "FAULT_IS_READ",
    "FAULT_IS_ATC",
];

impl Cpu for M68k {
    /// The model's one loop with a run-time trip count is shift_op's, at
    /// most 63 iterations (a register count is taken mod 64 [PRM 4-22]).
    const LOOP_UNROLL: usize = 64;

    /// The decoder tests the whole word against constants before it looks
    /// at fields (`decode_line_4`).
    const FOLD_KNOWN_BITS: bool = true;

    fn cut(g: &mut Gen<'_, M68k>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn init_reg(_g: &mut Gen<'_, M68k>, name: &str) -> Option<R<V>> {
        match name {
            "PC" => Some(Ok(V::S(K::Bits(32), "pc".into(), 0))),
            n if FALSE_BOOLS.contains(&n) => Some(Ok(V::Bool(false))),
            _ => None,
        }
    }

    fn read_reg(g: &mut Gen<'_, M68k>, name: &str) -> Option<R<V>> {
        let (s, w) = slot(name)?;
        g.used_cut.insert("STATE");
        Some(Ok(g.dy(kind(w), format!("st.get(b, regs::{s})"))))
    }

    fn assign_reg(g: &mut Gen<'_, M68k>, name: &str, v: &V) -> Option<R<()>> {
        if name == "PROC_STATE" {
            return Some((|| {
                let i = match v {
                    V::Enum(_, i) => *i,
                    _ => return fail("symbolic PROC_STATE"),
                };
                let gd = g.gd();
                g.effect(format!("st.proc_state(b, {i}, {gd});"));
                Ok(())
            })());
        }
        let (s, _) = slot(name)?;
        g.used_cut.insert("STATE");
        Some((|| {
            let v = g.bitify(v)?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::{s}, {x}, {gd});"));
            Ok(())
        })())
    }

    fn throw(g: &mut Gen<'_, M68k>, v: &V) -> Option<R<()>> {
        match v {
            V::Union(c, arg) if c.as_ref() == "E_exc" => Some(exc(g, arg)),
            V::Union(c, _) if c.as_ref() == "E_todo" => Some(g.throw("Unsupported")),
            _ => None,
        }
    }
}

/// The model's exception processing for `E_exc(vn, addr)` at this point.
/// A throw on a lift-time path is taken inline. A throw under a run-time
/// condition is an exception site: the St leaves the block through a
/// guard when the condition holds and lifts it again with the site's flag
/// set, which runs the exception processing evaluated here.
fn exc(g: &mut Gen<'_, M68k>, arg: &V) -> R<()> {
    if g.guard.dead {
        return Ok(());
    }
    let (vn, addr) = match arg {
        V::Tuple(t) if t.len() == 2 => (t[0].clone(), t[1].clone()),
        _ => return fail("E_exc argument"),
    };
    g.used_cut.insert("EXC");
    if g.guard.d.is_none() {
        take(g, vn, addr)?;
        g.guard = never();
        return Ok(());
    }
    let k = g.cpu.sites;
    g.cpu.sites += 1;
    let s = match &g.guard.s {
        Some((e, _)) => e.to_string(),
        None => "true".into(),
    };
    let gd = g.gd();
    let f = if exc_group() { "xsite" } else { "site" };
    let c = g.st(K::Bool, format!("{s} && st.{f}(b, {k}, {gd})"), 0);
    g.run_if(&c, &mut |g| {
        take(g, vn.clone(), addr.clone())?;
        g.guard = never();
        Ok(V::Unit)
    })?;
    g.guard = never();
    Ok(())
}

fn take(g: &mut Gen<'_, M68k>, vn: V, addr: V) -> R<()> {
    if !exc_group() {
        let n = g.cint(&vn)?;
        let mut xs = Vec::new();
        for r in XIN {
            let v = g.eval(&Expr::Id((*r).into()), None)?;
            let v = g.bitify(&v)?;
            xs.push(g.dx(&v)?);
        }
        let a = g.bitify(&addr)?;
        xs.push(g.dx(&a)?);
        for r in XIN_TAIL {
            let v = g.eval(&Expr::Id((*r).into()), None)?;
            let v = g.bitify(&v)?;
            xs.push(g.dx(&v)?);
        }
        g.effect(format!("st.exc(b, {n}, &[{}])?;", xs.join(", ")));
        g.effect("st.exc_done();".to_string());
        return Ok(());
    }
    g.call("take_exception", vec![vn, addr], None)?;
    if g.guard.dead {
        return Ok(());
    }
    let pc = g.eval(&Expr::Id("PC".into()), None)?;
    let pc = g.bitify(&pc)?;
    let x = g.dx(&pc)?;
    let gd = g.gd();
    g.effect(format!("st.end(b, {x}, {gd});"));
    g.effect("st.exc_done();".to_string());
    Ok(())
}

impl Stage for M68k {
    const MAX_SPLIT: u32 = 0;
    const PURE_READS: &'static [&'static str] = &["st.d(", "st.a(", "st.iword("];

    fn finish_run(g: &Gen<'_, M68k>) -> Result<(), String> {
        LAST_AST.with(|a| *a.borrow_mut() = g.cpu.ast.clone());
        LAST_SITES.with(|a| *a.borrow_mut() = g.cpu.sites);
        Ok(())
    }
}

fn cut(g: &mut Gen<'_, M68k>, name: &str, a: &[V]) -> R<Option<V>> {
    let key: &'static str = match name {
        "__m68k_D" | "__m68k_Dset" | "__m68k_A" | "__m68k_Aset" => "REG",
        "__m68k_read" | "__m68k_write" | "__m68k_iword" => "BUS",
        "__m68k_end" | "__m68k_ast" | "__m68k_stop" | "__m68k_reset" | "__m68k_ret"
        | "__m68k_level" => "CTRL",
        "__m68k_tas" => "BUS",
        "__m68k_xin" => "EXC",
        "__m68k_cycles" | "__m68k_cycles_dyn" => "TIME",
        _ => return Ok(None),
    };
    g.used_cut.insert(key);
    let v = match name {
        "__m68k_D" | "__m68k_A" => {
            let n = reg_no(&a[0])?;
            let f = if name == "__m68k_D" { "d" } else { "a" };
            g.dy(K::Bits(32), format!("st.{f}(b, {n})"))
        }
        "__m68k_Dset" | "__m68k_Aset" => {
            let n = reg_no(&a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            let f = if name == "__m68k_Dset" {
                "set_d"
            } else {
                "set_a"
            };
            g.effect(format!("st.{f}(b, {n}, {x}, {gd});"));
            V::Unit
        }
        "__m68k_read" => {
            let size = g.cint(&a[1])? as u32;
            let addr = g.bitify(&a[0])?;
            let x = g.dx(&addr)?;
            let fc = g.bitify(&a[2])?;
            let f = g.dx(&fc)?;
            let gd = g.gd();
            let call = format!("st.read(b, {x}, {size}, {f}, {gd})");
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
        "__m68k_write" => {
            let size = g.cint(&a[1])? as u32;
            let addr = g.bitify(&a[0])?;
            let x = g.dx(&addr)?;
            let fc = g.bitify(&a[2])?;
            let f = g.dx(&fc)?;
            let data = g.bitify(&a[3])?;
            let y = g.dx(&data)?;
            let gd = g.gd();
            g.effect(format!("st.write(b, {x}, {size}, {f}, {y}, {gd});"));
            V::Unit
        }
        "__m68k_iword" => {
            let addr = g.bitify(&a[0])?;
            if addr.is_dyn() {
                return fail("instruction word at a run-time address");
            }
            let x = g.sx(&addr)?;
            let d = addr.deps();
            g.st(K::Bits(16), format!("st.iword({x})"), d)
        }
        "__m68k_end" => {
            let pc = g.bitify(&a[0])?;
            let x = g.dx(&pc)?;
            let gd = g.gd();
            g.effect(format!("st.end(b, {x}, {gd});"));
            V::Unit
        }
        "__m68k_stop" | "__m68k_reset" => {
            let f = &name[7..];
            let gd = g.gd();
            g.effect(format!("st.{f}(b, {gd});"));
            V::Unit
        }
        "__m68k_tas" => {
            let addr = g.bitify(&a[0])?;
            let x = g.dx(&addr)?;
            let gd = g.gd();
            g.dy(K::Bits(8), format!("st.tas(b, {x}, {gd})"))
        }
        "__m68k_ret" => g.dy(K::Bits(32), "st.get(b, regs::RET)".to_string()),
        "__m68k_level" => g.dy(K::Bits(3), "st.get(b, regs::LEVEL)".to_string()),
        "__m68k_xin" => {
            let k = g.cint(&a[0])?;
            g.dy(K::Bits(32), format!("st.xin(b, {k})"))
        }
        "__m68k_ast" => {
            if !g.guard.dead {
                match &a[0] {
                    V::Union(c, _) => g.cpu.ast = Some(c.to_string()),
                    v => return fail(format!("decoded instruction is not known: {v:?}")),
                }
            }
            V::Unit
        }
        "__m68k_cycles" => {
            let n = g.cint(&a[0])?;
            if n != 0 {
                if g.guard.d.is_some() {
                    let gd = g.gd();
                    g.effect(format!(
                        "{{ let k = b.konst(Width::W32, {}); st.cycles_dyn(b, k, {gd}); }}",
                        (n as u64) & 0xFFFF_FFFF
                    ));
                } else {
                    g.effect(format!("st.cycles({n});"));
                }
            }
            V::Unit
        }
        "__m68k_cycles_dyn" => {
            let v = g.bitify(&a[0])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.cycles_dyn(b, {x}, {gd});"));
            V::Unit
        }
        _ => unreachable!(),
    };
    Ok(Some(v))
}
