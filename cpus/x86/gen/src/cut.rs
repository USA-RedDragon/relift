//! The cut line of the Sail x86 model: the functions the generator replaces
//! with calls into the template's `St` (`cpus/x86/src/lift/rt.rs`), and the
//! fixed configuration of 32-bit protected-mode user code.
//!
//! - CONFIG: protected mode, CS.D = 1, SS.B = 1, CPL 3, no system mode;
//!   flat segments, so limit checks never fail and only FS and GS have a
//!   base (`St::seg_base`). With [`MODE`] `Mode::Long` the templates are
//!   those of 64-bit mode (`cur_mode` LongMode, CS.L = 1, CS.D = 0): the
//!   REX fields come from the template word, there are sixteen
//!   general-purpose registers and the stack is 64 bits wide.
//! - DECODE: `scan_prefixes`, `fetch`, `peek_modrm`, `modrm_rm` and
//!   `resolve_seg`. The prefixes, opcode and the byte after it come from
//!   the template word; the escape bytes are the map's; other bytes are the
//!   instruction's own, read at lift time (`St::byte` before the ModR/M
//!   operand, `St::imm` after it). The ModR/M memory operand's address is
//!   computed by `St::ea` from the SIB and displacement.
//! - STATE: the general-purpose registers (`St::gpr`, with the legacy high
//!   byte registers), the flags and the other registers of `regs.rs`.
//! - MEM: `read_mem_linear` and `write_mem_linear`, little-endian loads and
//!   stores of the linear address truncated to 32 bits.
//! - CTRL: `RIP` and `insn_start` are the instruction's address,
//!   `decode_pos` (read only after the last fetch) the next instruction's;
//!   `next_rip` set to `Some(target)` is a branch.
//! - BRANCHLESS: `or_reduce`, written for the model's proofs as shifts
//!   of a 512-bit value, is a compare with zero, and `blend(a, b, sel)`,
//!   masks built from `sel`, is a select.
//! - SEG: `load_data_segment_register`, a segment register load (MOV,
//!   POP, LDS and the like), is the guest layer's intrinsic
//!   `x86.load_seg(seg, selector)`: the descriptor tables are the OS's, so
//!   it sets the selector and, for FS and GS, the base, or faults.
//! - FAULT: `throw Fault(vector, code)`: #UD refuses to lift (`Undefined`);
//!   any other vector is a trap to the runtime, under the condition it is
//!   raised.

use std::rc::Rc;

use relift_cpu_x86::decode::{Map, Mode, word};
use relift_cpu_x86::lift::fp;
use relift_cpu_x86::profile;
use relift_sail::ast::Expr;
use relift_sail::eval::{Cpu, E, Gen, Guard, R, fail};
use relift_sail::ops::Cmp;
use relift_sail::stage::Stage;
use relift_sail::value::{K, V};

thread_local! {
    /// The opcode map of the template being generated.
    pub static MAP: std::cell::Cell<Map> = const { std::cell::Cell::new(Map::Base) };
    /// The mode of the templates being generated.
    pub static MODE: std::cell::Cell<Mode> = const { std::cell::Cell::new(Mode::Protected) };
    /// Whether the template being generated is a VEX one.
    pub static VEX: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
    /// Whether the templates are the system set: CPL 0, no VMX, with the
    /// privileged instructions as the guest layer's intrinsics.
    pub static SYSTEM: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
    /// The name of the template being generated.
    pub static OPNAME: std::cell::RefCell<String> = const { std::cell::RefCell::new(String::new()) };
}

/// Where the next fetched byte is.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
enum Pos {
    /// Before the instruction: the prefixes are not scanned yet.
    #[default]
    Start,
    /// At this offset from the first byte after the prefixes.
    At(u32),
    /// At this offset after the ModR/M operand (SIB and displacement).
    AfterEa(u32),
}

/// The x86 layer of the evaluator and its per-run state.
#[derive(Default)]
pub struct X86 {
    pos: Pos,
    /// The invocation the last `undefined` was evaluated in and its
    /// ordinal there.
    undef: Option<(u64, u32)>,
}

/// The one-bit registers of the model and their slots in `regs.rs`.
const FLAGS: &[(&str, &str)] = &[
    ("CF", "CF"),
    ("PF", "PF"),
    ("AF", "AF"),
    ("ZF", "ZF"),
    ("SF", "SF"),
    ("OF", "OF"),
    ("DF", "DF"),
    ("AC_flag", "AC"),
    ("ID", "ID"),
    ("TF", "TF"),
    ("RF", "RF"),
    ("NT", "NT"),
    ("IF_flag", "IF"),
];

/// The other registers with a slot: model name, slot, the model's width
/// and the slot's (the x87 pointers are 64 bits in the model, 32 in a
/// 32-bit context and 64 in 64-bit mode; a model `bool` is width 0, a
/// one-bit slot).
const REGS: &[(&str, &str, u32, u32)] = &[
    ("IOPL", "IOPL", 2, 2),
    ("x87_cw", "FCW", 16, 16),
    ("x87_sw", "FSW", 16, 16),
    ("x87_tw", "FTW", 16, 16),
    ("x87_fip", "FIP", 64, 32),
    ("x87_fcs", "FCS", 16, 16),
    ("x87_fop", "FOP", 11, 11),
    ("x87_fdp", "FDP", 64, 32),
    ("x87_fds", "FDS", 16, 16),
    ("x87_mmx_last", "MMX_LAST", 0, 1),
];

/// Functions with no effect in this configuration.
const NOOPS: &[&str] = &[
    "check_seg_limit",
    "note_data_access",
    "note_io_access",
    "check_crossing_pages",
];

impl Cpu for X86 {
    fn cut(g: &mut Gen<'_, X86>, name: &str, a: &[V], hint: Option<u32>) -> R<Option<V>> {
        // The model leaves the vector length to an implicit argument: the
        // width the result is wanted at, else VEX.L for a VEX source, else
        // the legacy SSE forms' 128.
        match (name, a.len()) {
            ("read_simd" | "decode_vex_src", 1) => {
                let l = word::VEX_L;
                let vl =
                    match hint {
                        Some(256) => 256,
                        Some(_) => 128,
                        None if name == "decode_vex_src" && g.known & l != 0 => {
                            if g.value & l != 0 { 256 } else { 128 }
                        }
                        None if name == "decode_vex_src" => return Err(E::Split(l)),
                        None => 128,
                    };
                return g
                    .call(name, vec![V::Int(vl), a[0].clone()], Some(vl as u32))
                    .map(Some);
            }
            ("relift_bit", 1) => return g.bitify(&a[0]).map(Some),
            ("packed_widen_unop", 4) => {
                let mut v = vec![V::Int(128)];
                v.extend(a.iter().cloned());
                return g.call("packed_widen_unop", v, Some(128)).map(Some);
            }
            _ => {}
        }
        if name != "blend" || a.len() != 3 {
            return Ok(None);
        }
        let w = a[0].width().or(a[1].width());
        let fix = |v: &V| match (v, w) {
            (V::Undef(None), Some(w)) => V::Undef(Some(w)),
            _ => v.clone(),
        };
        let sel = g.truth(&a[2])?;
        Ok(Some(g.select(&sel, &fix(&a[1]), &fix(&a[0]))?))
    }

    fn cut_resolved(g: &mut Gen<'_, X86>, name: &str, a: &[V], _hint: Option<u32>) -> R<Option<V>> {
        cut(g, name, a)
    }

    fn throw(g: &mut Gen<'_, X86>, v: &V) -> Option<R<()>> {
        let V::Union(c, arg) = v else {
            return None;
        };
        if c.as_ref() != "Fault" {
            return None;
        }
        Some(fault(g, arg))
    }

    fn init_reg(g: &mut Gen<'_, X86>, name: &str) -> Option<R<V>> {
        if let Some(on) = profile::feature(name) {
            g.used_cut.insert("CONFIG");
            return Some(Ok(V::Bool(on)));
        }
        Some(Ok(match name {
            "cur_mode" if long() => return Some(enum_value(g, "ProcessorMode", "LongMode")),
            "cur_mode" => return Some(enum_value(g, "ProcessorMode", "CompatibilityMode")),
            "vendor" => return Some(enum_value(g, "Vendor", "Vendor_AMD")),
            "cur_cpl" if system() => V::Int(0),
            "cur_cpl" => V::Int(3),
            "CR0" => V::Bits(64, u128::from(profile::CR0)),
            "CR4" => V::Bits(64, u128::from(profile::CR4)),
            "XCR0" | "XCR0_SUPPORTED" => V::Bits(64, u128::from(profile::XCR0)),
            "EFER" => V::Bits(64, u128::from(profile::EFER)),
            "SegReg" => {
                g.used_cut.insert("STATE");
                let mut v = Vec::new();
                for i in 0..6 {
                    v.push(g.dy(K::Bits(16), format!("st.get(b, regs::seg({i}))")));
                }
                V::tuple(v)
            }
            "GPR" => {
                g.used_cut.insert("STATE");
                let mut v = Vec::new();
                let n = if long() { 16 } else { 8 };
                for i in 0..16 {
                    v.push(if i < n {
                        g.dy(K::Bits(64), format!("st.gpr(b, {i}, 64, false)"))
                    } else {
                        V::Bits(64, 0)
                    });
                }
                V::tuple(v)
            }
            "ZMM" => {
                g.used_cut.insert("STATE");
                let mut v = Vec::new();
                let n = if long() { 16 } else { 8 };
                for i in 0..32 {
                    v.push(if i < n {
                        let x = g.dy(K::Bits(128), format!("st.get(b, regs::xmm({i}))"));
                        let h = g.dy(K::Bits(128), format!("st.get(b, regs::ymmh({i}))"));
                        match g
                            .concat(&h, &x)
                            .and_then(|h| g.concat(&V::Bits(128, 0), &h))
                            .and_then(|h| g.concat(&V::Bits(128, 0), &h))
                        {
                            Ok(z) => z,
                            Err(e) => return Some(Err(e)),
                        }
                    } else {
                        V::Wide(Rc::new(vec![V::Bits(128, 0); 4]))
                    });
                }
                V::tuple(v)
            }
            "x87_ST" => {
                g.used_cut.insert("STATE");
                let mut v = Vec::new();
                for i in 0..8 {
                    v.push(g.dy(K::Bits(80), format!("st.get(b, regs::st({i}))")));
                }
                V::tuple(v)
            }
            "MXCSR_MASK" => V::Bits(32, u128::from(profile::MXCSR_MASK)),
            // No extended feature disable and no supervisor state: user
            // code at CPL 3 runs with IA32_XFD and IA32_XSS 0.
            "IA32_XFD" | "IA32_XFD_ERR" | "IA32_XSS" => V::Bits(64, 0),
            "xsave_comp_size" | "xsave_comp_offset" | "xsave_comp_align" => V::tuple(
                profile::XSAVE_COMPONENTS
                    .iter()
                    .map(|&(size, offset, align)| match name {
                        "xsave_comp_size" => V::Bits(32, u128::from(size)),
                        "xsave_comp_offset" => V::Bits(32, u128::from(offset)),
                        _ => V::Bool(align),
                    })
                    .collect(),
            ),
            "x87_stack_faulted" => V::Bool(false),
            "system_mode" | "rip_rel_pending" | "in_vmx_non_root" | "in_vmx_root" | "in_smm" => {
                V::Bool(false)
            }
            "RIP" | "insn_start" => V::S(K::Bits(64), "pc".into(), 0),
            _ => return None,
        }))
    }

    fn undefined(g: &mut Gen<'_, X86>, width: Option<u32>) -> Option<R<V>> {
        if g.guard.dead {
            return None;
        }
        let (site, seq) = g
            .calls
            .last()
            .map_or(("?".to_string(), 0), |(n, s)| (n.to_string(), *s));
        let site = match g.undef_target.clone() {
            Some(t) => format!("{site}:{t}"),
            None => {
                let k = match g.cpu.undef {
                    Some((s, k)) if s == seq => k + 1,
                    _ => 0,
                };
                g.cpu.undef = Some((seq, k));
                format!("{site}#{k}")
            }
        };
        let op = OPNAME.with(|o| o.borrow().clone());
        let full = format!("{op}/{site}");
        let has = |k: &str| profile::UNDEFINED.iter().any(|(s, _)| *s == k);
        let rep_dep = [&full, &site]
            .iter()
            .any(|k| has(&format!("{k}@rep")) || has(&format!("{k}@norep")));
        if rep_dep && g.known & word::REP == 0 {
            return Some(Err(E::Split(word::REP)));
        }
        let state = if g.value & word::REP != 0 {
            "@rep"
        } else {
            "@norep"
        };
        let keys = [
            format!("{full}{state}"),
            format!("{site}{state}"),
            full.clone(),
            site.clone(),
        ];
        let sys_rule = if system() {
            keys.iter()
                .find_map(|k| SYSTEM_UNDEFINED.iter().find(|(s, _)| s == k))
        } else {
            None
        };
        let rule = sys_rule.or_else(|| {
            keys.iter()
                .find_map(|k| profile::UNDEFINED.iter().find(|(s, _)| s == k))
        });
        let site = full;
        if let Some((_, rule)) = rule {
            g.used_cut.insert("UNDEF");
            return Some(
                g.m.parse_expr(rule)
                    .map_err(relift_sail::eval::err)
                    .and_then(|e| g.eval(&e, width)),
            );
        }
        Some(match width {
            Some(w) => {
                g.used_cut.insert("UNDEF");
                g.effect(format!("st.unmeasured({site:?})?;"));
                Ok(g.dy(K::Bits(w), format!("st.undefined(b, {w})")))
            }
            None => fail(format!("undefined of unknown width in {site}")),
        })
    }

    fn read_index(g: &mut Gen<'_, X86>, base: &Expr, i: &Expr) -> Option<R<V>> {
        let Expr::Id(r) = base else {
            return None;
        };
        if r != "ZMM" && r != "x87_ST" && r != "SegReg" {
            return None;
        }
        let r = r.clone();
        Some((|| {
            let iv = g.eval(i, None)?;
            match &iv {
                V::S(..) if r == "SegReg" => get_vec(g, &r, &iv),
                V::S(..) => get_vec_at(g, &r, &iv),
                _ => get_vec(g, &r, &iv),
            }
        })())
    }

    fn assign_index(g: &mut Gen<'_, X86>, base: &Expr, i: &Expr, v: &V) -> Option<R<()>> {
        let Expr::Id(r) = base else {
            return None;
        };
        let w = match r.as_str() {
            "SegReg" => 16,
            "GPR" => 64,
            "ZMM" | "x87_ST" => {
                let r = r.clone();
                return Some((|| {
                    let iv = g.eval(i, None)?;
                    match &iv {
                        V::S(..) => set_vec_at(g, &r, &iv, v),
                        V::D(..) => set_vec(g, &r, &iv, v),
                        _ => {
                            let k = g.cint(&iv)?;
                            set_vec(g, &r, &V::Int(k), v)
                        }
                    }
                })());
            }
            _ => return None,
        };
        let r = r.clone();
        Some((|| {
            let i = g.eval(i, None)?;
            if let V::S(_, _, d) = &i
                && *d != 0
            {
                return Err(E::Split(*d));
            }
            let ix = reg_index(g, &i)?;
            let v = g.bitify(v)?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.used_cut.insert("STATE");
            if r == "SegReg" {
                g.effect(format!("st.set(b, regs::seg({ix}), {x}, {gd});"));
            } else {
                g.effect(format!("st.set_gpr(b, {ix}, {x}, false, {gd});"));
            }
            let mut all = match g.reg(&r)? {
                V::Tuple(t) => (*t).clone(),
                _ => return fail("register vector"),
            };
            if let V::Int(k) = i {
                all[k as usize] = V::D(K::Bits(w), x);
            } else {
                return fail(format!("{r} at a lift-time index"));
            }
            g.set_reg(&r, V::tuple(all));
            Ok(())
        })())
    }

    fn read_reg(g: &mut Gen<'_, X86>, name: &str) -> Option<R<V>> {
        if system()
            && let Some(&(_, id, w)) = SYS_REGS.iter().find(|(n, _, _)| *n == name)
        {
            g.used_cut.insert("SYS");
            let o = g.fresh();
            g.line(format!(
                "let v{o} = {{ let a = b.konst(Width::W64, {id}u128); let z = b.konst(Width::W64, 0u128); let r = st.sys(b, 5, a, z, None); b.trunc(r, Width::new({w})) }};"
            ));
            return Some(Ok(V::D(K::Bits(w), format!("v{o}").into())));
        }
        if name == "decode_pos" {
            g.used_cut.insert("CTRL");
            return Some(Ok(g.st(K::Bits(64), "st.next_pc()", 0)));
        }
        let (slot, w, sw) = slot(name)?;
        g.used_cut.insert("STATE");
        Some(from_slot(g, format!("st.get(b, regs::{slot})"), w, sw))
    }

    fn assign_reg(g: &mut Gen<'_, X86>, name: &str, v: &V) -> Option<R<()>> {
        if system() && name == "system_state" {
            g.used_cut.insert("SYS");
            let gd = g.gd();
            g.effect(format!(
                "{{ let z = b.konst(Width::W64, 0u128); st.sys(b, 0, z, z, {gd}); }}"
            ));
            return Some(Ok(()));
        }
        if system()
            && let Some(&(_, id, _)) = SYS_REGS.iter().find(|(n, _, _)| *n == name)
        {
            g.used_cut.insert("SYS");
            return Some((|| {
                let v = g.bitify(v)?;
                let x = g.dx(&v)?;
                let gd = g.gd();
                g.effect(format!(
                    "{{ let a = b.konst(Width::W64, {id}u128); st.sys(b, 6, a, {x}, {gd}); }}"
                ));
                Ok(())
            })());
        }
        if name == "next_rip" {
            g.used_cut.insert("CTRL");
            return Some(branch(g, v));
        }
        let (slot, w, sw) = slot(name)?;
        if g.guard.dead {
            return Some(Ok(()));
        }
        g.used_cut.insert("STATE");
        Some((|| {
            let mut v = g.bitify(v)?;
            if w > sw {
                v = g.extract(&v, &V::Int(0), sw)?;
            }
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::{slot}, {x}, {gd});"));
            Ok(())
        })())
    }
}

impl Stage for X86 {
    const MAX_SPLIT: u32 = 12;
    const WORD_TYPE: &'static str = "u64";
    const PURE_READS: &'static [&'static str] = &["st.next_pc(", "st.ea_seg("];
    const MERGE_ARMS: bool = true;
}

/// The descriptor-table registers of the model that are the guest layer's
/// in the system set, read and written through `x86.sys` (codes 5 and 6
/// with the register's number) and their widths.
const SYS_REGS: &[(&str, u32, u32)] = &[
    ("GDTR_base", 0, 64),
    ("GDTR_limit", 1, 16),
    ("IDTR_base", 2, 64),
    ("IDTR_limit", 3, 16),
    ("LDTR", 4, 16),
    ("TR", 5, 16),
];

/// The undefined values of the system profile's CPU (a Pentium III) the
/// user profile's measurements do not cover, by site as
/// [`relift_cpu_x86::profile::UNDEFINED`] keys them. Not measured on a
/// Pentium III: the flags MOV to and from a control register leave
/// undefined are left as they were, AAM and AAD clear the flags they leave
/// undefined, and a 32-bit push of a segment register and SMSW of a 32-bit
/// register zero the upper half.
const SYSTEM_UNDEFINED: &[(&str, &str)] = &[
    ("finish_system_register_move:CF", "CF"),
    ("finish_system_register_move:PF", "PF"),
    ("finish_system_register_move:AF", "AF"),
    ("finish_system_register_move:ZF", "ZF"),
    ("finish_system_register_move:SF", "SF"),
    ("finish_system_register_move:OF", "OF"),
    ("OpD4/decode_execute:OF", "0b0"),
    ("OpD4/decode_execute:AF", "0b0"),
    ("OpD4/decode_execute:CF", "0b0"),
    ("OpD5/decode_execute:OF", "0b0"),
    ("OpD5/decode_execute:AF", "0b0"),
    ("OpD5/decode_execute:CF", "0b0"),
    ("push_segreg#0", "0x0000"),
    ("Op0f01/dispatch_2byte_gpr#0", "true"),
];

/// Whether the templates are the system set.
pub fn system() -> bool {
    SYSTEM.with(std::cell::Cell::get)
}

/// Functions with no effect in the system set: the profile has no VMX,
/// and at CPL 0 outside virtual-8086 mode `CPL > IOPL` never holds, so
/// the I/O permission map is never read.
const SYSTEM_NOOPS: &[&str] = &["vmx_exit_if_io", "check_io_permission"];

/// Whether the templates are 64-bit mode's.
fn long() -> bool {
    MODE.with(std::cell::Cell::get) == Mode::Long
}

fn enum_value(g: &Gen<'_, X86>, ty: &str, member: &str) -> R<V> {
    let list =
        g.m.enums
            .get(ty)
            .ok_or_else(|| relift_sail::eval::err(format!("no enum {ty}")))?;
    let i = list
        .iter()
        .position(|n| n == member)
        .ok_or_else(|| relift_sail::eval::err(format!("no {member}")))?;
    Ok(V::Enum(ty.into(), i))
}

/// The slot, the model's width (0 for a `bool`) and the slot's width of a
/// register with one.
fn slot(name: &str) -> Option<(&'static str, u32, u32)> {
    if let Some((_, s)) = FLAGS.iter().find(|(n, _)| *n == name) {
        return Some((s, 1, 1));
    }
    REGS.iter()
        .find(|(n, _, _, _)| *n == name)
        .map(|(_, s, w, sw)| (*s, *w, if long() && *w == 64 { 64 } else { *sw }))
}

/// The model's value of a slot register read as `e`, a `sw`-bit IR value.
fn from_slot(g: &mut Gen<'_, X86>, e: String, w: u32, sw: u32) -> R<V> {
    if w == 0 {
        let one = g.dy(K::Bits(1), e);
        return g.cmp(Cmp::Eq, &one, &V::Bits(1, 1));
    }
    if w > sw {
        return Ok(g.dy(
            K::Bits(w),
            format!("{{ let x = {e}; b.zext(x, Width::new({w})) }}"),
        ));
    }
    Ok(g.dy(K::Bits(w), e))
}

fn branch(g: &mut Gen<'_, X86>, v: &V) -> R<()> {
    match v {
        V::Union(c, t) if c.as_ref() == "Some" => {
            let gd = g.gd();
            let target = if t.is_dyn() {
                format!("Target::Dynamic({})", g.dx(t)?)
            } else if long() {
                format!("Target::Const64(({}) as u64)", g.sx(t)?)
            } else {
                format!("Target::Const(({}) as u32)", g.sx(t)?)
            };
            g.effect(format!("st.branch(b, {target}, {gd});"));
            Ok(())
        }
        V::Union(c, _) if c.as_ref() == "None" => Ok(()),
        _ => fail(format!("next_rip = {v:?}")),
    }
}

/// `throw Fault(vector, code)`.
fn fault(g: &mut Gen<'_, X86>, arg: &V) -> R<()> {
    let V::Tuple(parts) = arg else {
        return fail("Fault without a tuple");
    };
    let vec = g.cint(&parts[0])?;
    g.used_cut.insert("FAULT");
    if vec == 6 {
        return g.throw("Undefined");
    }
    if g.guard.dead {
        return Ok(());
    }
    let gd = g.gd();
    g.effect(format!("st.fault(b, {vec}u8, {gd});"));
    g.guard = Guard {
        dead: true,
        s: None,
        d: None,
    };
    Ok(())
}

/// Whether the template being generated is a VEX one.
fn vex() -> bool {
    VEX.with(std::cell::Cell::get)
}

/// The position of the opcode byte: after the escape bytes, or in a VEX
/// template after C5 and its payload (`decode_vex2`, which stands for
/// both VEX forms: the word holds what either gives).
fn op_pos() -> u32 {
    if vex() {
        2
    } else {
        MAP.with(std::cell::Cell::get).escape().len() as u32
    }
}

/// The address `off` bytes after the IR address `at`.
fn mem_offset(g: &mut Gen<'_, X86>, at: &str, off: u32) -> Rc<str> {
    if off == 0 {
        return at.into();
    }
    let k = g.dy(K::Bits(64), format!("b.konst(Width::new(64), {off})"));
    let k = g.dx(&k).unwrap_or_else(|_| "0".into());
    match g.dy(K::Bits(64), format!("b.bin(BinOp::Add, {at}, {k})")) {
        V::D(_, n) => n,
        _ => at.into(),
    }
}

/// A static boolean from word bits `m`.
fn flag(g: &mut Gen<'_, X86>, m: u64) -> V {
    if g.known & m == m {
        return V::Bool(g.value & m != 0);
    }
    g.st(K::Bool, format!("(w & {m:#x}) != 0"), m & !g.known)
}

/// The model's `Prefixes` for the template word: the legacy ones
/// (`scan_prefixes`), or with `from_vex` those of the VEX prefix
/// (`decode_vex2`, `decode_vex3`), whose mandatory prefix is VEX.pp. A
/// VEX instruction after a LOCK, 66, F2 or F3 prefix never reaches a
/// template (`Head::vex_ud`), so its legacy ones have none, nor a REX
/// prefix (in 64-bit mode the REX bits of the word are VEX's).
fn prefixes(g: &mut Gen<'_, X86>, from_vex: bool) -> R<V> {
    let legacy_vex = vex() && !from_vex;
    let fields =
        g.m.structs
            .get("Prefixes")
            .ok_or_else(|| relift_sail::eval::err("no Prefixes"))?
            .clone();
    let mut out = Vec::new();
    for (n, _) in fields.iter() {
        let v = match n.as_str() {
            "has_lock" | "has_repne" | "has_rep" | "has_opsize" if legacy_vex => V::Bool(false),
            "has_rex" | "rex_w" if legacy_vex => V::Bool(false),
            "rex_r" | "rex_x" | "rex_b" if legacy_vex => V::Bits(1, 0),
            "has_lock" if from_vex => V::Bool(false),
            "has_lock" => flag(g, word::LOCK),
            "has_repne" => flag(g, word::REPNE),
            "has_rep" => flag(g, word::REP),
            "has_opsize" => flag(g, word::OPSIZE),
            "vex_present" | "has_rex" if from_vex => V::Bool(true),
            "vex_l" if from_vex => flag(g, word::VEX_L),
            "vex_w" | "rex_w" if from_vex => flag(g, word::VEX_W),
            "vex_vvvv" if from_vex => {
                if g.known & word::VEX_V != 0 && g.value & word::VEX_V == 0 {
                    V::Int(0)
                } else {
                    g.used_cut.insert("DECODE");
                    g.st(K::Int, "st.vvvv()", 0)
                }
            }
            "has_adsize" => {
                if g.known & word::ADSIZE != 0 {
                    V::Bits(1, u128::from(g.value & word::ADSIZE != 0))
                } else {
                    g.st(K::Bits(1), "(w >> 17) & 1", word::ADSIZE)
                }
            }
            "seg_override" => {
                let s = g.st(K::Int, "rt::seg_or(w, 3)", word::SEG & !g.known);
                V::Union("Some".into(), Box::new(s))
            }
            "has_rex" if long() => flag(g, word::REX),
            "rex_w" if long() => flag(g, word::REX_W),
            "rex_r" if long() => g.word_bits(word::REX_R.trailing_zeros(), 1),
            "rex_x" if long() => g.word_bits(word::REX_X.trailing_zeros(), 1),
            "rex_b" if long() => g.word_bits(word::REX_B.trailing_zeros(), 1),
            "rex_w" | "has_rex" | "vex_present" | "vex_l" | "vex_w" | "evex_present" | "evex_b" => {
                V::Bool(false)
            }
            "rex_r" | "rex_x" | "rex_b" | "evex_z" | "evex_rr" => V::Bits(1, 0),
            "vex_vvvv" | "evex_ll" | "evex_vvvvv" | "evex_aaa" => V::Int(0),
            f => return fail(format!("Prefixes field {f}")),
        };
        out.push((n.clone(), v));
    }
    Ok(V::Struct("Prefixes".into(), Rc::new(out)))
}

/// The byte at offset `p` from the first byte after the prefixes.
fn byte_at(g: &mut Gen<'_, X86>, p: u32) -> V {
    if vex() {
        return match p {
            0 => V::Bits(8, 0xC5),
            1 => V::Bits(8, 0xFF),
            2 => {
                g.line("st.used_op(0);".into());
                g.word_bits(0, 8)
            }
            3 => {
                g.line("st.used_op(1);".into());
                g.word_bits(word::MODRM_SHIFT, 8)
            }
            _ => g.st(K::Bits(8), format!("st.op_byte({})", p - 2), 0),
        };
    }
    let map = MAP.with(std::cell::Cell::get);
    let esc = map.escape();
    let n = esc.len() as u32;
    if p <= n + 1 {
        g.line(format!("st.used({p});"));
    }
    if p < n {
        return V::Bits(8, u128::from(esc[p as usize]));
    }
    if p == n {
        return g.word_bits(0, 8);
    }
    if p == n + 1 {
        return g.word_bits(word::MODRM_SHIFT, 8);
    }
    g.st(K::Bits(8), format!("st.byte({p})"), 0)
}

fn fetch(g: &mut Gen<'_, X86>, n: u32) -> R<V> {
    if g.guard.dead {
        return Ok(V::Undef(Some(8 * n)));
    }
    if let Some((_, d)) = &g.guard.s {
        return Err(E::Split(*d));
    }
    if g.guard.d.is_some() {
        return fail("an instruction fetch under a run-time condition");
    }
    let mut out: Option<V> = None;
    for k in 0..n {
        let b = match g.cpu.pos {
            Pos::Start => return fail("fetch before scan_prefixes"),
            Pos::At(p) => byte_at(g, p + k),
            Pos::AfterEa(p) => g.st(K::Bits(8), format!("st.imm({})", p + k), 0),
        };
        out = Some(match out {
            None => b,
            Some(lo) => g.concat(&b, &lo)?,
        });
    }
    g.cpu.pos = match g.cpu.pos {
        Pos::At(p) => Pos::At(p + n),
        Pos::AfterEa(p) => Pos::AfterEa(p + n),
        Pos::Start => Pos::Start,
    };
    out.ok_or_else(|| relift_sail::eval::err("fetch of no bytes"))
}

/// `modrm_rm`: the ModR/M operand, a register or a memory reference whose
/// address `St::ea` computes.
fn modrm_rm(g: &mut Gen<'_, X86>) -> R<V> {
    let at = op_pos() + 2;
    if g.cpu.pos != Pos::At(at) {
        if let (true, Some((_, d))) = (system(), &g.guard.s) {
            return Err(E::Split(*d));
        }
        return fail(format!("modrm_rm at {:?}", g.cpu.pos));
    }
    let md = 0b11 << (word::MODRM_SHIFT + 6);
    if g.known & md != md {
        return Err(E::Split(md & !g.known));
    }
    if g.value & md == md {
        let mut rm = g.word_bits(word::MODRM_SHIFT, 3);
        let mut rex = V::Bool(false);
        if long() {
            let b = g.word_bits(word::REX_B.trailing_zeros(), 1);
            rm = g.concat(&b, &rm)?;
            rex = flag(g, word::REX);
        }
        let idx = g.int_of(&rm, false)?;
        let r = V::Struct(
            "GPRRef".into(),
            Rc::new(vec![
                ("gpr_idx".into(), idx),
                ("has_rex".into(), if vex() { V::Bool(true) } else { rex }),
            ]),
        );
        return Ok(V::Union("RM_reg".into(), Box::new(r)));
    }
    g.used_cut.insert("DECODE");
    let seg = g.st(K::Int, "st.ea_seg()", 0);
    let addr = g.dy(K::Bits(64), "st.ea(b)");
    g.cpu.pos = Pos::AfterEa(0);
    let m = V::Struct(
        "MemRef".into(),
        Rc::new(vec![("seg".into(), seg), ("addr".into(), addr)]),
    );
    Ok(V::Union("RM_mem".into(), Box::new(m)))
}

/// The slot of element `k` of vector register `r` (`ZMM` or `x87_ST`).
fn vec_slot(r: &str, k: usize) -> Option<String> {
    match r {
        "ZMM" if k < if long() { 16 } else { 8 } => Some(format!("regs::xmm({k})")),
        "x87_ST" => Some(format!("regs::st({k})")),
        _ => None,
    }
}

/// Element `i` of vector register `r`; a run-time `i` selects among the
/// elements.
fn get_vec(g: &mut Gen<'_, X86>, r: &str, i: &V) -> R<V> {
    let all = match g.reg(r)? {
        V::Tuple(t) => (*t).clone(),
        _ => return fail("register vector"),
    };
    if let V::S(_, _, d) = i
        && *d != 0
    {
        return Err(E::Split(*d));
    }
    if let Ok(k) = g.cint(i) {
        return all
            .get(k as usize)
            .cloned()
            .ok_or_else(|| relift_sail::eval::err("vector index"));
    }
    let mut acc = all[all.len() - 1].clone();
    for k in (0..all.len() - 1).rev() {
        let c = g.cmp(Cmp::Eq, i, &V::Int(k as i128))?;
        acc = g.select(&c, &all[k], &acc)?;
    }
    Ok(acc)
}

/// Element `i` of vector register `r` at an index known at lift time.
fn get_vec_at(g: &mut Gen<'_, X86>, r: &str, i: &V) -> R<V> {
    let ix = reg_index(g, i)?;
    g.used_cut.insert("STATE");
    if r == "x87_ST" {
        return Ok(g.dy(K::Bits(80), format!("st.get(b, regs::st({ix}))")));
    }
    let x = g.dy(K::Bits(128), format!("st.get(b, regs::xmm({ix}))"));
    let h = g.dy(K::Bits(128), format!("st.get(b, regs::ymmh({ix}))"));
    let v = g.concat(&h, &x)?;
    let v = g.concat(&V::Bits(128, 0), &v)?;
    g.concat(&V::Bits(128, 0), &v)
}

/// Writes element `i` of vector register `r`, an index known at lift time.
fn set_vec_at(g: &mut Gen<'_, X86>, r: &str, i: &V, v: &V) -> R<()> {
    let ix = reg_index(g, i)?;
    g.used_cut.insert("STATE");
    let all_bits = g.bitify(v)?;
    let gd = g.gd();
    if r == "x87_ST" {
        let low = g.extract(&all_bits, &V::Int(0), 80)?;
        let x = g.dx(&low)?;
        g.effect(format!("st.set(b, regs::st({ix}), {x}, {gd});"));
    } else {
        let low = g.extract(&all_bits, &V::Int(0), 128)?;
        let x = g.dx(&low)?;
        let hi = g.extract(&all_bits, &V::Int(128), 128)?;
        let hx = g.dx(&hi)?;
        g.effect(format!("st.set(b, regs::xmm({ix}), {x}, {gd});"));
        g.effect(format!("st.set(b, regs::ymmh({ix}), {hx}, {gd});"));
    }
    g.forget_reg(r);
    Ok(())
}

/// Writes element `i` of vector register `r` with `v`; a run-time `i`
/// writes every element with a select.
fn set_vec(g: &mut Gen<'_, X86>, r: &str, i: &V, v: &V) -> R<()> {
    let mut all = match g.reg(r)? {
        V::Tuple(t) => (*t).clone(),
        _ => return fail("register vector"),
    };
    let fixed = g.cint(i).ok();
    g.used_cut.insert("STATE");
    for (k, old) in all.iter_mut().enumerate() {
        let new = match fixed {
            Some(f) if f as usize == k => v.clone(),
            Some(_) => continue,
            None => {
                let c = g.cmp(Cmp::Eq, i, &V::Int(k as i128))?;
                g.select(&c, v, old)?
            }
        };
        if let Some(slot) = vec_slot(r, k) {
            let w = if r == "ZMM" { 128 } else { 80 };
            let all_bits = g.bitify(&new)?;
            let low = g.extract(&all_bits, &V::Int(0), w)?;
            let x = g.dx(&low)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, {slot}, {x}, {gd});"));
            let full = if r == "ZMM" {
                let hi = g.extract(&all_bits, &V::Int(128), 128)?;
                let hx = g.dx(&hi)?;
                g.effect(format!("st.set(b, regs::ymmh({k}), {hx}, {gd});"));
                let x = V::D(K::Bits(128), x);
                let h = g.concat(&V::D(K::Bits(128), hx), &x)?;
                let h = g.concat(&V::Bits(128, 0), &h)?;
                g.concat(&V::Bits(128, 0), &h)?
            } else {
                V::D(K::Bits(80), x)
            };
            *old = full;
        } else {
            *old = new;
        }
    }
    g.set_reg(r, V::tuple(all));
    Ok(())
}

fn reg_index(g: &Gen<'_, X86>, v: &V) -> R<String> {
    match v {
        V::Int(i) => Ok(format!("{i}")),
        V::S(K::Int, e, _) => Ok(format!("({e}) as u32")),
        V::S(K::Bits(_), e, _) => Ok(format!("({e}) as u32")),
        V::Bits(_, x) => Ok(format!("{x}")),
        _ => {
            let _ = g;
            fail(format!("register index {v:?}"))
        }
    }
}

/// The index and legacy-high-byte flag (a Rust `bool` expression) of a
/// `GPRRef`.
fn gpr_ref(g: &Gen<'_, X86>, r: &V) -> R<(String, String)> {
    let V::Struct(_, f) = r else {
        return fail("GPRRef");
    };
    let get = |n: &str| f.iter().find(|(k, _)| k == n).map(|(_, v)| v.clone());
    let idx = get("gpr_idx").ok_or_else(|| relift_sail::eval::err("gpr_idx"))?;
    let hi = match get("has_rex") {
        Some(V::Bool(rex)) => (!rex).to_string(),
        Some(V::S(K::Bool, e, _)) => format!("!({e})"),
        None => "true".to_string(),
        Some(v) => return fail(format!("GPRRef has_rex {v:?}")),
    };
    Ok((reg_index(g, &idx)?, hi))
}

/// The privileged operations of the system set, each a call into the
/// guest layer through `St`.
fn privileged(g: &mut Gen<'_, X86>, name: &str, a: &[V]) -> R<Option<V>> {
    match name {
        "relift_sys" => {
            let op = g.cint(&a[0])?;
            let x = g.bitify(&a[1])?;
            let x = g.dx(&x)?;
            let y = g.bitify(&a[2])?;
            let y = g.dx(&y)?;
            if g.guard.dead {
                return Ok(Some(V::Bits(64, 0)));
            }
            let gd = g.gd();
            let call = format!("st.sys(b, {op}, {x}, {y}, {gd})");
            let e = match &g.guard.s {
                Some((s, _)) => {
                    format!("{{ if {s} {{ {call} }} else {{ b.konst(Width::W64, 0) }} }}")
                }
                None => call,
            };
            let o = g.fresh();
            g.line(format!("let v{o} = {e};"));
            return Ok(Some(V::D(K::Bits(64), format!("v{o}").into())));
        }
        "relift_enter_nesting" if system() => {
            let n = g.sx(&a[0])?;
            g.effect(format!(
                "if ({n}) != 0 {{ return Err(LiftError::Unsupported(ENC)); }}"
            ));
            return Ok(Some(V::Int(0)));
        }
        "__rdmsr" => {
            let m = g.bitify(&a[0])?;
            let x = g.dx(&m)?;
            let gd = g.gd();
            let o = g.fresh();
            g.line(format!("let v{o} = st.rdmsr(b, {x}, {gd});"));
            return Ok(Some(V::D(K::Bits(64), format!("v{o}").into())));
        }
        "__rdtsc" => {
            let o = g.fresh();
            g.line(format!(
                "let v{o} = b.intrinsic(crate::lift::RDTSC, &[], Some(Width::W64));"
            ));
            return Ok(Some(V::D(K::Bits(64), format!("v{o}").into())));
        }
        "__wrmsr" => {
            let m = g.bitify(&a[0])?;
            let x = g.dx(&m)?;
            let v = g.bitify(&a[1])?;
            let y = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.wrmsr(b, {x}, {y}, {gd});"));
            return Ok(Some(V::Unit));
        }
        _ => {}
    }
    let w = match name {
        "__port_in8" | "__port_out8" => 8,
        "__port_in16" | "__port_out16" => 16,
        "__port_in32" | "__port_out32" => 32,
        _ => return Ok(None),
    };
    let port = g.bitify(&a[0])?;
    let px = g.dx(&port)?;
    let gd = g.gd();
    if name.starts_with("__port_in") {
        let read = format!("st.port_in(b, {px}, {w}, {gd})");
        let e = match &g.guard.s {
            Some((s, _)) => format!("if {s} {{ {read} }} else {{ b.konst(Width::new({w}), 0) }}"),
            None => read,
        };
        return Ok(Some(g.dy(K::Bits(w), e)));
    }
    let v = g.bitify(&a[1])?;
    let x = g.dx(&v)?;
    g.effect(format!("st.port_out(b, {px}, {x}, {w}, {gd});"));
    Ok(Some(V::Unit))
}

fn cut(g: &mut Gen<'_, X86>, name: &str, a: &[V]) -> R<Option<V>> {
    if NOOPS.contains(&name) || (system() && SYSTEM_NOOPS.contains(&name)) {
        g.used_cut.insert("CONFIG");
        return Ok(Some(V::Unit));
    }
    if system()
        && let Some(v) = privileged(g, name, a)?
    {
        g.used_cut.insert("SYS");
        return Ok(Some(v));
    }
    if name == "relift_system" {
        g.used_cut.insert("CONFIG");
        return Ok(Some(V::Bool(system())));
    }
    let v = match name {
        "get_cs_db" if long() => V::Bits(1, 0),
        "get_cs_db" => V::Bits(1, 1),
        "or_reduce" => {
            let w = a[0]
                .width()
                .ok_or_else(|| relift_sail::eval::err("or_reduce of no bits"))?;
            let nz = g.cmp(Cmp::Ne, &a[0], &V::Bits(w, 0))?;
            g.bitify(&nz)?
        }
        "stack_addr_size" => V::Int(if long() { 64 } else { 32 }),
        "scan_prefixes" => {
            g.used_cut.insert("DECODE");
            let p = prefixes(g, false)?;
            let map = MAP.with(std::cell::Cell::get);
            let op = if vex() {
                V::Bits(8, 0xC5)
            } else if map == Map::Base {
                g.word_bits(0, 8)
            } else {
                V::Bits(8, 0x0F)
            };
            g.cpu.pos = Pos::At(1);
            V::tuple(vec![p, op])
        }
        "fetch" => {
            g.used_cut.insert("DECODE");
            let n = g.cint(&a[0])?;
            fetch(g, n as u32)?
        }
        "decode_vex2" | "decode_vex3" => {
            g.used_cut.insert("DECODE");
            let p = prefixes(g, true)?;
            let map = MAP.with(std::cell::Cell::get) as i128;
            V::tuple(vec![p, V::Int(map)])
        }
        "relift_vex_v" => {
            g.used_cut.insert("DECODE");
            flag(g, word::VEX_V)
        }
        "vex_peek_modrm" => {
            g.used_cut.insert("DECODE");
            if g.cpu.pos != Pos::At(3) {
                return fail(format!("vex_peek_modrm at {:?}", g.cpu.pos));
            }
            g.word_bits(word::MODRM_SHIFT, 8)
        }
        "peek_sib" if vex() => {
            g.used_cut.insert("DECODE");
            if g.cpu.pos != Pos::At(3) {
                return fail(format!("peek_sib at {:?}", g.cpu.pos));
            }
            g.st(K::Bits(8), "st.op_byte(2)", 0)
        }
        "peek_modrm" => {
            g.used_cut.insert("DECODE");
            let at = op_pos() + 1;
            if g.cpu.pos != Pos::At(at) {
                return fail(format!("peek_modrm at {:?}", g.cpu.pos));
            }
            g.word_bits(word::MODRM_SHIFT, 8)
        }
        "modrm_rm" | "modrm_rm_16" => modrm_rm(g)?,
        "resolve_seg" => {
            g.used_cut.insert("DECODE");
            let d = g.sx(&a[1])?;
            let deps = a[1].deps() | (word::SEG & !g.known);
            g.st(K::Int, format!("rt::seg_or(w, ({d}) as i128)"), deps)
        }
        "load_data_segment_register" => {
            g.used_cut.insert("SEG");
            let s = reg_index(g, &a[0])?;
            let v = g.bitify(&a[1])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.load_seg(b, {s}, {x}, {gd});"));
            V::Unit
        }
        "relift_sse_guard" => {
            g.used_cut.insert("STATE");
            g.effect("st.fp_units |= 1;");
            V::Unit
        }
        "__stmxcsr" => {
            g.used_cut.insert("STATE");
            g.dy(K::Bits(32), "st.get(b, regs::MXCSR)")
        }
        "__ldmxcsr" => {
            g.used_cut.insert("STATE");
            let v = g.bitify(&a[0])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set(b, regs::MXCSR, {x}, {gd});"));
            V::Unit
        }
        n if n.starts_with("__") && fp::by_ext(&n[2..]).is_some() => {
            let f = fp::by_ext(&n[2..]).ok_or_else(|| relift_sail::eval::err("fp"))?;
            let idx = fp::FNS.iter().position(|x| x.name == f.name).unwrap_or(0);
            if a.len() != f.args {
                return fail(format!("{n}: {} operands", a.len()));
            }
            let mut xs = Vec::new();
            for v in a {
                let v = g.bitify(v)?;
                xs.push(g.dx(&v)?.to_string());
            }
            g.used_cut.insert("STATE");
            let gd = g.gd();
            let call = format!(
                "st.fp(b, &crate::lift::fp::FNS[{idx}], &[{}], {gd})",
                xs.join(", ")
            );
            let w = f.width;
            let e = match &g.guard.s {
                Some((s, _)) => {
                    format!("if {s} {{ {call} }} else {{ b.konst(Width::new({w}), 0) }}")
                }
                None => call,
            };
            if f.width == 2 {
                let raw = g.dy(K::Bits(2), e);
                let wide = g.extend(&raw, 128, false)?;
                let x = g.dx(&wide)?;
                V::D(K::Enum("FPCompareResult"), x)
            } else {
                g.dy(K::Bits(w), e)
            }
        }
        "relift_mf" => {
            g.used_cut.insert("CTRL");
            let c = g.bitify(&a[0])?;
            let x = g.dx(&c)?;
            let x = match g.gd() {
                d if d == "None" => x.to_string(),
                d => {
                    let d = d
                        .trim_start_matches("Some(")
                        .trim_end_matches(')')
                        .to_string();
                    let o = g.fresh();
                    g.line(format!("let v{o} = b.and({x}, {d});"));
                    format!("v{o}")
                }
            };
            g.effect(format!("st.fault(b, 16u8, Some({x}));"));
            V::Unit
        }
        "relift_x87_masked" => {
            g.used_cut.insert("STATE");
            g.effect("st.fp_units |= 2;");
            V::Unit
        }
        "relift_x87_c1" => {
            g.used_cut.insert("STATE");
            g.dy(K::Bits(1), "st.x87_c1(b)")
        }
        "relift_unsupported_f80" => {
            // Refused whatever the run-time condition: the form is not
            // lifted. Under a lift-time condition the path goes on, dead, so
            // its values keep their types.
            if g.guard.s.is_some() {
                g.effect("return Err(LiftError::Unsupported(ENC));");
            } else {
                g.guard.d = None;
                g.throw("Unsupported")?;
            }
            a[0].clone()
        }
        "relift_unmeasured_approx" => {
            g.throw("Unsupported")?;
            V::Unit
        }
        "aes_sub_bytes"
        | "aes_inv_sub_bytes"
        | "aes_mix_columns"
        | "aes_inv_mix_columns"
        | "aes_sub_word" => {
            let op = match name {
                "aes_inv_sub_bytes" => "AesInvSubBytes",
                "aes_mix_columns" => "AesMixColumns",
                "aes_inv_mix_columns" => "AesInvMixColumns",
                _ => "AesSubBytes",
            };
            let input = g.bitify(&a[0])?;
            let word = name == "aes_sub_word";
            let wide = if word {
                g.extend(&input, 128, false)?
            } else {
                input
            };
            let x = g.dx(&wide)?;
            let call = format!("b.crypto(relift_ir::CryptoOp::{op}, {x})");
            let v = g.dy(
                K::Bits(128),
                match &g.guard.s {
                    Some((s, _)) => {
                        format!("if {s} {{ {call} }} else {{ b.konst(Width::W128, 0) }}")
                    }
                    None => call,
                },
            );
            if word {
                g.extract(&v, &V::Int(0), 32)?
            } else {
                v
            }
        }
        "relift_zen2_rcp" | "relift_zen2_rsqrt" => {
            g.used_cut.insert("STATE");
            let v = g.bitify(&a[0])?;
            let x = g.dx(&v)?;
            let name = if name == "relift_zen2_rcp" {
                "ZEN2_RCP_F32"
            } else {
                "ZEN2_RSQRT_F32"
            };
            g.effect("st.requires_zen2 = true;");
            let call = format!("b.intrinsic(crate::lift::{name}, &[{x}], Some(Width::W32))");
            g.dy(
                K::Bits(32),
                match &g.guard.s {
                    Some((s, _)) => {
                        format!("if {s} {{ {call} }} else {{ b.konst(Width::W32, 0) }}")
                    }
                    None => call,
                },
            )
        }
        "relift_unsupported" => {
            // Refused whatever the run-time condition: the form is not
            // lifted. Under a lift-time condition the path goes on, dead, so
            // its values keep their types.
            if g.guard.s.is_some() {
                g.effect("return Err(LiftError::Unsupported(ENC));");
            } else {
                g.guard.d = None;
                g.throw("Unsupported")?;
            }
            V::Unit
        }
        "relift_fence" => {
            g.used_cut.insert("MEM");
            let order = match g.cint(&a[0])? {
                1 => "Acquire",
                2 => "Release",
                _ => "SeqCst",
            };
            g.effect(format!("st.fence(b, Order::{order});"));
            V::Unit
        }
        "relift_st_get" => get_vec(g, "x87_ST", &a[0])?,
        "relift_st_set" => {
            set_vec(g, "x87_ST", &a[0], &a[1])?;
            V::Unit
        }
        "__software_interrupt" => {
            g.used_cut.insert("CTRL");
            let n = g.sx(&a[0])?;
            let gd = g.gd();
            g.effect(format!("st.int(b, ({n}) as u8, {gd});"));
            V::Unit
        }
        "get_seg_base" => {
            g.used_cut.insert("CONFIG");
            let s = reg_index(g, &a[0])?;
            g.dy(K::Bits(64), format!("st.seg_base(b, {s})"))
        }
        "read_mem_linear" => {
            g.used_cut.insert("MEM");
            let n = g.cint(&a[0])? as u32;
            let at = g.dx(&a[1])?;
            let gd = g.gd();
            // A load under a static condition the template does not split
            // on runs only on its path, so a load of the other path (the
            // upper elements of a VEX.128 masked load, say) cannot fault.
            let s = g.guard.s.as_ref().map(|(s, _)| s.clone());
            let only = |load: String, w: u32| match &s {
                Some(s) => format!("if {s} {{ {load} }} else {{ b.konst(Width::new({w}), 0) }}"),
                None => load,
            };
            if n <= 128 {
                let e = only(format!("st.load(b, {at}, {n}, {gd})"), n);
                return Ok(Some(g.dy(K::Bits(n), e)));
            }
            if n == 256 {
                // A YMM operand: 128-bit loads, the value as parts low
                // first, as `concat` and `extract` hold a wide value.
                let mut parts = Vec::new();
                for k in 0..n / 128 {
                    let p = mem_offset(g, &at, 16 * k);
                    let e = only(format!("st.load(b, {p}, 128, {gd})"), 128);
                    parts.push(g.dy(K::Bits(128), e));
                }
                return Ok(Some(V::Wide(Rc::new(parts))));
            }
            // An x87 environment or state image: 128-bit parts and the
            // rest, low first as a wide value holds them.
            let mut parts = Vec::new();
            let mut off = 0u32;
            while off < n {
                let w = (n - off).min(128);
                let o = g.fresh();
                g.line(format!(
                    "let a{o} = {{ let k = b.konst(Width::new(64), {}u128); b.add({at}, k) }};",
                    off / 8
                ));
                let e = only(format!("st.load(b, a{o}, {w}, {gd})"), w);
                parts.push(g.dy(K::Bits(w), e));
                off += w;
            }
            return Ok(Some(V::Wide(Rc::new(parts))));
        }
        "write_mem_linear" => {
            g.used_cut.insert("MEM");
            let at = g.dx(&a[1])?;
            let v = g.bitify(&a[2])?;
            let gd = g.gd();
            if let V::Wide(ps) = &v
                && v.width() == Some(256)
            {
                // A YMM operand: one store per part, parts low first.
                let mut off = 0;
                for p in ps.iter() {
                    let w = p.width().unwrap_or(0);
                    if !w.is_multiple_of(8) {
                        return fail(format!("a store of a {w}-bit part"));
                    }
                    let x = g.dx(p)?;
                    let at = mem_offset(g, &at, off);
                    g.effect(format!("st.store(b, {at}, {x}, {gd});"));
                    off += w / 8;
                }
                return Ok(Some(V::Unit));
            }
            if let V::Wide(parts) = &v {
                // Over 128 bits (an x87 environment or state image): the
                // parts, low first as a wide value holds them, each at its
                // byte offset.
                let mut off = 0u32;
                for p in parts.iter() {
                    let w = p
                        .width()
                        .ok_or_else(|| relift_sail::eval::err("wide part"))?;
                    let x = g.dx(p)?;
                    let o = g.fresh();
                    g.line(format!(
                        "let a{o} = {{ let k = b.konst(Width::new(64), {}u128); b.add({at}, k) }};",
                        off / 8
                    ));
                    g.effect(format!("st.store(b, a{o}, {x}, {gd});"));
                    off += w;
                }
                return Ok(Some(V::Unit));
            }
            let x = g.dx(&v)?;
            g.effect(format!("st.store(b, {at}, {x}, {gd});"));
            V::Unit
        }
        "read_gpr" => {
            g.used_cut.insert("STATE");
            let os = g.cint(&a[0])? as u32;
            let i = reg_index(g, &a[1])?;
            g.dy(K::Bits(os), format!("st.gpr(b, {i}, {os}, false)"))
        }
        "write_gpr" => {
            g.used_cut.insert("STATE");
            let i = reg_index(g, &a[1])?;
            let v = g.bitify(&a[2])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set_gpr(b, {i}, {x}, false, {gd});"));
            g.forget_reg("GPR");
            V::Unit
        }
        "relift_udiv" => {
            let (x, y) = (g.dx(&a[0])?, g.dx(&a[1])?);
            g.dy(K::Int, format!("b.bin(BinOp::UDiv, {x}, {y})"))
        }
        "relift_uge" => {
            let (x, y) = (g.dx(&a[0])?, g.dx(&a[1])?);
            g.dy(K::Bool, format!("b.cmp(CmpOp::Ule, {y}, {x})"))
        }
        "read_gpr_ref" => {
            g.used_cut.insert("STATE");
            let os = g.cint(&a[0])? as u32;
            let (i, hi) = gpr_ref(g, &a[1])?;
            g.dy(K::Bits(os), format!("st.gpr(b, {i}, {os}, {hi})"))
        }
        "write_gpr_ref" => {
            g.used_cut.insert("STATE");
            let (i, hi) = gpr_ref(g, &a[1])?;
            let v = g.bitify(&a[2])?;
            let x = g.dx(&v)?;
            let gd = g.gd();
            g.effect(format!("st.set_gpr(b, {i}, {x}, {hi}, {gd});"));
            g.forget_reg("GPR");
            V::Unit
        }
        _ => return Ok(None),
    };
    g.used_cut.insert("CONFIG");
    Ok(Some(v))
}

#[cfg(test)]
mod tests {
    use super::{Cpu, Gen, V, X86};
    use relift_sail::model::Model;

    #[test]
    fn undefined_shrd_rule_uses_the_owning_models_precedence() {
        for (precedence, expected) in [(6, 0), (8, 1)] {
            let mut m = Model::default();
            m.load_text(&format!(
                "infixl {precedence} +\n\
                 overload operator + = {{add_int}}\n\
                 overload operator - = {{sub_int}}\n\
                 overload operator ^ = {{xor_vec}}\n\
                 register os : int\n\
                 register clamped : int\n\
                 register wide : bits(16)"
            ));
            let mut g = Gen::<X86>::new(&m, 0, 0);
            g.calls.push(("exec_shrd".into(), 1));
            g.set_reg("os", V::Int(8));
            g.set_reg("clamped", V::Int(2));
            g.set_reg("wide", V::Bits(16, 1 << 5));
            let value = X86::undefined(&mut g, Some(1)).unwrap().unwrap();
            assert!(
                matches!(value, V::Bits(1, bit) if bit == expected),
                "infixl {precedence} +: {value:?}"
            );
        }
    }
}
