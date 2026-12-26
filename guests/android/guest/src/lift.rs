//! Lifting every method of the program with cpus/dalvik, and the guest's
//! own blocks around the lifted instructions.
//!
//! cpus/dalvik lifts the register machine (moves, constants, branches,
//! switches over their payloads, comparisons, conversions, arithmetic,
//! returns and `move-result`) and leaves each instruction of the object
//! model as one runtime primitive with its decoded operands
//! (`rl_dvk_*`, `rl_j_*`). This module resolves those operands against the
//! linked program ([`crate::resolve`]) and replaces each primitive with
//! blocks of plain IR and calls of `relift/jobj.h`: field and element
//! loads and stores with their inline null and bounds checks, calls of
//! other methods as host calls, class initialization before static
//! accesses, and the throw and catch paths.
//!
//! Every method runs over the register file of [`regs`]: `slots` 32-bit
//! registers (the method's own `registers_size` of them used) then `res`,
//! the result register. A call writes its argument words to the callee's
//! frame from slot 0; the callee's entry block moves them to the top of its
//! registers, where the DEX calling convention has its `ins`. The
//! instruction at code unit `i` of method `m` has the address
//! [`method_addr`]`(m) + 2 * i`; the guest's other blocks sit at that
//! address with a kind in bits [`KIND_SHIFT`] and up ([`mark`]).
//!
//! Exceptions: an instruction whose call left an exception pending goes to
//! its [`PENDING_AT`] block, which records the site in the exception's
//! trace (`rl_j_unwind_site`) and goes on to its [`DISPATCH`] block; a
//! `throw` and the inline checks throw from their site (`rl_j_throw_at`
//! and the runtime's throw followed by `rl_j_unwind_site`) and go to
//! [`DISPATCH`] directly. The dispatch tests the catch clauses of the
//! code item's try that covers the instruction, in handler order, and
//! goes to the first handler whose type the exception is an instance of
//! (a catch-all ends the list), else to the method's unwind, which
//! returns with the exception pending. A handler's entry takes the
//! exception from its site (`rl_j_catch_site`) into `res`, where
//! `move-exception` reads it.

use std::collections::BTreeMap;

use relift_android_formats::dex::Code;
use relift_cpu_dalvik::TRAP_DIV_ZERO;
use relift_ir::{
    Block, Builder, CmpOp, Endian, Exit, Flow, Next, Op, Order, Reg, RegFile, Value, Width,
};

use crate::BuildError;
use crate::link::{Access, Program, STATIC_MARK, class_name, method_addr};
use crate::resolve::{Ctx, Invoke, Link, StaticField, Target};

/// The kind of a block besides an instruction's sits in bits 44 and up
/// of its address: method code is at most 2^19 bytes and method ids stay
/// below 2^23.
pub const KIND_SHIFT: u32 = 44;
/// The method's entry: moves the argument words to the `ins` registers.
pub const ENTRY: u64 = 1;
/// The entry of a handler: the exception taken into `res`.
pub const HANDLER: u64 = 2;
/// The pending-exception path of an instruction: records its site, then
/// dispatches.
pub const PENDING_AT: u64 = 3;
/// The catch dispatch of an instruction.
pub const DISPATCH: u64 = 4;
/// The block that throws `NullPointerException` for an instruction.
pub const THROW_NPE: u64 = 5;
/// The block that throws `ArrayIndexOutOfBoundsException`.
pub const THROW_INDEX: u64 = 6;
/// The block that throws `ArithmeticException`.
pub const THROW_DIV: u64 = 7;
/// The method's unwind: it returns with the exception pending.
pub const UNWIND: u64 = 8;
/// Step `k` of an instruction made of several blocks: kind `STEP + k`.
pub const STEP: u64 = 16;

/// The largest method code, in bytes, the addresses leave room for.
pub const MAX_CODE_BYTES: usize = 1 << 19;

/// The address of block `kind` of the instruction at `pc`.
pub fn mark(pc: u64, kind: u64) -> u64 {
    pc | (kind << KIND_SHIFT)
}

/// The register file every method uses.
pub fn regs(slots: u16) -> RegFile {
    relift_cpu_dalvik::regs::frame(slots)
}

/// One lifted method.
pub struct Lifted {
    /// The method id.
    pub id: u32,
    /// The entry block's address.
    pub entry: u64,
    /// The blocks by address.
    pub blocks: BTreeMap<u64, Block>,
    /// Bytes of code.
    pub span: u64,
    /// Instructions lifted.
    pub insns: usize,
}

/// What lifting gathers beyond the methods: the payloads of
/// `fill-array-data` (element width, count, bytes), which the C carries as
/// constant data.
#[derive(Default)]
pub struct Data {
    /// The payloads, by the id the `dvk.fill` intrinsic names.
    pub payloads: Vec<(u32, u32, Vec<u8>)>,
}

fn leak(s: String) -> &'static str {
    Box::leak(s.into_boxed_str())
}

/// The names of the classes whose construction loads code at run time,
/// which a closed program cannot lift.
pub const DYNAMIC_LOADERS: &[&str] = &[
    "dalvik/system/DexClassLoader",
    "dalvik/system/InMemoryDexClassLoader",
    "dalvik/system/PathClassLoader",
    "dalvik/system/BaseDexClassLoader",
    "dalvik/system/DelegateLastClassLoader",
];

struct M<'a> {
    p: &'a Program,
    ctx: Ctx<'a>,
    id: u32,
    base: u64,
    rf: RegFile,
    slots: u16,
    code: &'a Code,
    out: BTreeMap<u64, Block>,
    data: &'a mut Data,
    name: String,
}

fn konst(b: &mut Builder, w: Width, x: u64) -> Value {
    b.konst(w, u128::from(x))
}

fn jump(b: Builder, to: u64) -> Block {
    b.finish(
        0,
        Exit {
            next: Next::Const(to),
            flow: Flow::Jump,
        },
    )
}

fn branch(b: Builder, cond: Value, taken: u64, not_taken: u64) -> Block {
    b.finish(
        0,
        Exit {
            next: Next::Select {
                cond,
                taken,
                not_taken,
            },
            flow: Flow::Jump,
        },
    )
}

impl M<'_> {
    fn fail(&self, message: String) -> BuildError {
        BuildError::Lift {
            method: self.name.clone(),
            message,
        }
    }

    fn pos(&self, pc: u64) -> u64 {
        (pc - self.base) / 2
    }

    fn b(&self, at: u64) -> Builder {
        Builder::new(self.rf, Width::W64, at)
    }

    fn put(&mut self, blk: Block) {
        self.out.insert(blk.pc, blk);
    }

    fn site_name(&self, what: &str, pc: u64) -> &'static str {
        leak(format!("dvk.{what}.{}.{}", self.id, self.pos(pc)))
    }

    /// A pending-exception test: `res` of the call is whatever it was;
    /// the block leaves for the instruction's pending path when an
    /// exception is pending, else for `next`.
    fn checked(&mut self, mut b: Builder, pc: u64, next: u64) {
        let p = b.intrinsic("dvk.pending", &[], Some(Width::W1));
        let blk = branch(b, p, mark(pc, PENDING_AT), next);
        self.put(blk);
    }

    /// Writes `v` to register `r` unless an exception is pending, then
    /// leaves as [`M::checked`].
    fn set_checked(&mut self, mut b: Builder, pc: u64, regs: &[(u16, Value)], next: u64) {
        let p = b.intrinsic("dvk.pending", &[], Some(Width::W1));
        for (r, v) in regs {
            let old = b.get(Reg(*r));
            let v = b.select(p, old, *v);
            b.set(Reg(*r), v);
        }
        let blk = branch(b, p, mark(pc, PENDING_AT), next);
        self.put(blk);
    }

    fn linkage(&mut self, pc: u64, at: u64, l: Link) {
        let mut b = self.b(at);
        let k = konst(&mut b, Width::W32, u64::from(l.kind));
        let n = konst(&mut b, Width::W32, u64::from(l.name));
        b.intrinsic("rl_j_throw_linkage", &[k, n], None);
        let blk = jump(b, mark(pc, PENDING_AT));
        self.put(blk);
    }

    fn null_check(&mut self, b: &mut Builder, pc: u64, r: Value) -> Value {
        let z = konst(b, Width::W32, 0);
        let _ = pc;
        b.cmp(CmpOp::Eq, r, z)
    }

    fn throw_block(&mut self, pc: u64, kind: u64) {
        let at = mark(pc, kind);
        if self.out.contains_key(&at) {
            return;
        }
        let what = match kind {
            THROW_NPE => "throw_npe",
            _ => "throw_arith",
        };
        let mut b = self.b(at);
        let n = self.site_name(what, pc);
        b.intrinsic(n, &[], None);
        let blk = jump(b, mark(pc, DISPATCH));
        self.put(blk);
    }

    fn init(&mut self, pc: u64, at: u64, cls: Option<u32>, next: u64) -> u64 {
        match cls {
            None => at,
            Some(c) => {
                let mut b = self.b(at);
                let k = konst(&mut b, Width::W32, u64::from(c));
                b.intrinsic("rl_j_class_init", &[k], None);
                self.checked(b, pc, next);
                next
            }
        }
    }

    fn reg_name(&self, r: u64) -> Result<u16, BuildError> {
        u16::try_from(r)
            .ok()
            .filter(|r| *r < self.code.registers)
            .ok_or_else(|| self.fail(format!("register v{r} outside the frame")))
    }

    fn stop_dynamic(&self, cls: &str) -> Result<(), BuildError> {
        if DYNAMIC_LOADERS.contains(&cls) {
            return Err(BuildError::Stop(format!(
                "stop report: {} constructs {cls}: dynamic code loading cannot be lifted",
                self.name
            )));
        }
        Ok(())
    }

    /// The blocks of the object-model primitive `name` with operands
    /// `a` of the instruction at `pc`, `len` code units long.
    fn prim(&mut self, name: &str, a: &[u64], pc: u64, len: u32) -> Result<(), BuildError> {
        let after = pc + 2 * u64::from(len);
        let s1 = mark(pc, STEP + 1);
        let s2 = mark(pc, STEP + 2);
        let s3 = mark(pc, STEP + 3);
        match name {
            "rl_dvk_move_exception" => {
                let r = self.reg_name(a[0])?;
                let mut b = self.b(pc);
                let x = b.get(Reg(self.slots));
                let x = b.trunc(x, Width::W32);
                b.set(Reg(r), x);
                let blk = jump(b, after);
                self.put(blk);
            }
            "rl_dvk_const_string" => {
                let r = self.reg_name(a[0])?;
                match self.ctx.string(a[1] as u32) {
                    Ok(s) => {
                        let mut b = self.b(pc);
                        let k = konst(&mut b, Width::W32, u64::from(s));
                        let v = b.intrinsic("rl_j_string", &[k], Some(Width::W32));
                        self.set_checked(b, pc, &[(r, v)], after);
                    }
                    Err(l) => self.linkage(pc, pc, l),
                }
            }
            "rl_dvk_const_class" => {
                let r = self.reg_name(a[0])?;
                match self.ctx.class(a[1] as u32) {
                    Ok(c) => {
                        let mut b = self.b(pc);
                        let k = konst(&mut b, Width::W32, u64::from(c));
                        let v = b.intrinsic("rl_j_class_object", &[k], Some(Width::W32));
                        self.set_checked(b, pc, &[(r, v)], after);
                    }
                    Err(l) => self.linkage(pc, pc, l),
                }
            }
            "rl_j_monitor_enter" | "rl_j_monitor_exit" => {
                let r = self.reg_name(a[0])?;
                let mut b = self.b(pc);
                let o = b.get(Reg(r));
                b.intrinsic(leak(name.to_owned()), &[o], None);
                self.checked(b, pc, after);
            }
            "rl_j_checkcast" => {
                let r = self.reg_name(a[0])?;
                match self.ctx.class(a[1] as u32) {
                    Ok(c) => {
                        let mut b = self.b(pc);
                        let o = b.get(Reg(r));
                        let k = konst(&mut b, Width::W32, u64::from(c));
                        b.intrinsic("rl_j_checkcast", &[o, k], None);
                        self.checked(b, pc, after);
                    }
                    Err(l) => self.linkage(pc, pc, l),
                }
            }
            "rl_j_instanceof" => {
                let (d, s) = (self.reg_name(a[0])?, self.reg_name(a[1])?);
                match self.ctx.class(a[2] as u32) {
                    Ok(c) => {
                        let mut b = self.b(pc);
                        let o = b.get(Reg(s));
                        let k = konst(&mut b, Width::W32, u64::from(c));
                        let v = b.intrinsic("rl_j_instanceof", &[o, k], Some(Width::W32));
                        b.set(Reg(d), v);
                        let blk = jump(b, after);
                        self.put(blk);
                    }
                    Err(l) => self.linkage(pc, pc, l),
                }
            }
            "rl_dvk_array_length" => {
                let (d, s) = (self.reg_name(a[0])?, self.reg_name(a[1])?);
                let mut b = self.b(pc);
                let o = b.get(Reg(s));
                let z = self.null_check(&mut b, pc, o);
                let blk = branch(b, z, mark(pc, THROW_NPE), s1);
                self.put(blk);
                self.throw_block(pc, THROW_NPE);
                let mut b = self.b(s1);
                let o = b.get(Reg(s));
                let n = self.field_addr(&mut b, o, 8);
                let v = b.load(n, Width::W32, Endian::Little, Order::Plain);
                b.set(Reg(d), v);
                let blk = jump(b, after);
                self.put(blk);
            }
            "rl_j_new" => {
                let r = self.reg_name(a[0])?;
                let t = a[1] as u32;
                if let Some(d) = self.ctx.dex.types.get(t as usize) {
                    self.stop_dynamic(class_name(d))?;
                }
                match self.ctx.new_class(t) {
                    Ok(c) => {
                        let mut b = self.b(pc);
                        let k = konst(&mut b, Width::W32, u64::from(c));
                        let v = b.intrinsic("rl_j_new", &[k], Some(Width::W32));
                        self.set_checked(b, pc, &[(r, v)], after);
                    }
                    Err(l) => self.linkage(pc, pc, l),
                }
            }
            "rl_j_array_new" => {
                let (d, s) = (self.reg_name(a[0])?, self.reg_name(a[1])?);
                match self.ctx.class(a[2] as u32) {
                    Ok(c) => {
                        let mut b = self.b(pc);
                        let k = konst(&mut b, Width::W32, u64::from(c));
                        let n = b.get(Reg(s));
                        let v = b.intrinsic("rl_j_array_new", &[k, n], Some(Width::W32));
                        self.set_checked(b, pc, &[(d, v)], after);
                    }
                    Err(l) => self.linkage(pc, pc, l),
                }
            }
            "rl_dvk_filled_new_array" | "rl_dvk_filled_new_array_range" => {
                let count = a[1] as usize;
                let regs: Vec<u16> = if name.ends_with("_range") {
                    (0..count as u64)
                        .map(|i| self.reg_name(a[2] + i))
                        .collect::<Result<_, _>>()?
                } else {
                    a[2..2 + count.min(5)]
                        .iter()
                        .map(|r| self.reg_name(*r))
                        .collect::<Result<_, _>>()?
                };
                match self.ctx.class(a[0] as u32) {
                    Ok(c) => {
                        let es = self.p.classes[c as usize].element_size;
                        if es != 4 {
                            return Err(self.fail(format!(
                                "filled-new-array of {}",
                                self.p.classes[c as usize].name
                            )));
                        }
                        let mut b = self.b(pc);
                        let k = konst(&mut b, Width::W32, u64::from(c));
                        let n = konst(&mut b, Width::W32, count as u64);
                        let v = b.intrinsic("rl_j_array_new", &[k, n], Some(Width::W32));
                        let wide = b.zext(v, Width::W64);
                        let res = self.slots;
                        self.set_checked(b, pc, &[(res, wide)], s1);
                        let mut b = self.b(s1);
                        let arr = b.get(Reg(res));
                        let arr = b.trunc(arr, Width::W32);
                        for (i, r) in regs.iter().enumerate() {
                            let x = b.get(Reg(*r));
                            let at = self.field_addr(&mut b, arr, 16 + 4 * i as u64);
                            b.store(at, x, Endian::Little, Order::Plain);
                        }
                        let blk = jump(b, after);
                        self.put(blk);
                    }
                    Err(l) => self.linkage(pc, pc, l),
                }
            }
            "rl_dvk_fill_array_data" => {
                let r = self.reg_name(a[0])?;
                let off = a[1] as u32 as i32;
                let at = self.pos(pc) as i64 + i64::from(off);
                let code = &self.code.insns;
                let unit = |i: i64| -> Option<u16> {
                    usize::try_from(i).ok().and_then(|i| code.get(i)).copied()
                };
                let bad = || self.fail(format!("fill-array-data payload at {at}"));
                if unit(at) != Some(0x0300) {
                    return Err(bad());
                }
                let width = u32::from(unit(at + 1).ok_or_else(bad)?);
                let count = u32::from(unit(at + 2).ok_or_else(bad)?)
                    | (u32::from(unit(at + 3).ok_or_else(bad)?) << 16);
                let bytes = (width as usize) * (count as usize);
                let mut data = Vec::with_capacity(bytes);
                for i in 0..bytes.div_ceil(2) {
                    let w = unit(at + 4 + i as i64).ok_or_else(bad)?;
                    data.extend_from_slice(&w.to_le_bytes());
                }
                data.truncate(bytes);
                let id = self.data.payloads.len();
                self.data.payloads.push((width, count, data));
                let mut b = self.b(pc);
                let o = b.get(Reg(r));
                b.intrinsic(leak(format!("dvk.fill.{id}")), &[o], None);
                self.checked(b, pc, after);
            }
            "rl_j_throw" => {
                let r = self.reg_name(a[0])?;
                let mut b = self.b(pc);
                let o = b.get(Reg(r));
                let n = self.site_name("throw", pc);
                b.intrinsic(n, &[o], None);
                let blk = jump(b, mark(pc, DISPATCH));
                self.put(blk);
            }
            "rl_dvk_aget" | "rl_dvk_aput" => {
                let kind = a[0];
                let (v, arr, idx) = (
                    self.reg_name(a[1])?,
                    self.reg_name(a[2])?,
                    self.reg_name(a[3])?,
                );
                let put = name == "rl_dvk_aput";
                if put && kind == 2 {
                    let mut b = self.b(pc);
                    let o = b.get(Reg(arr));
                    let i = b.get(Reg(idx));
                    let x = b.get(Reg(v));
                    b.intrinsic("rl_j_astore_ref", &[o, i, x], None);
                    self.checked(b, pc, after);
                    return Ok(());
                }
                let size: u64 = match kind {
                    1 => 8,
                    3 | 4 => 1,
                    5 | 6 => 2,
                    _ => 4,
                };
                let mut b = self.b(pc);
                let o = b.get(Reg(arr));
                let z = self.null_check(&mut b, pc, o);
                let blk = branch(b, z, mark(pc, THROW_NPE), s1);
                self.put(blk);
                self.throw_block(pc, THROW_NPE);
                let mut b = self.b(s1);
                let o = b.get(Reg(arr));
                let i = b.get(Reg(idx));
                let la = self.field_addr(&mut b, o, 8);
                let n = b.load(la, Width::W32, Endian::Little, Order::Plain);
                let ok = b.cmp(CmpOp::Ult, i, n);
                let blk = branch(b, ok, s2, mark(pc, THROW_INDEX));
                self.put(blk);
                let mut b = self.b(mark(pc, THROW_INDEX));
                let o = b.get(Reg(arr));
                let i = b.get(Reg(idx));
                let la = self.field_addr(&mut b, o, 8);
                let n = b.load(la, Width::W32, Endian::Little, Order::Plain);
                let sn = self.site_name("throw_index", pc);
                b.intrinsic(sn, &[i, n], None);
                let blk = jump(b, mark(pc, DISPATCH));
                self.put(blk);
                let mut b = self.b(s2);
                let o = b.get(Reg(arr));
                let i = b.get(Reg(idx));
                let base = self.field_addr(&mut b, o, 16);
                let i64v = b.zext(i, Width::W64);
                let sz = konst(&mut b, Width::W64, size);
                let off = b.bin(relift_ir::BinOp::Mul, i64v, sz);
                let addr = b.add(base, off);
                self.access(&mut b, addr, kind, v, put);
                let blk = jump(b, after);
                self.put(blk);
                let _ = s3;
            }
            "rl_dvk_iget" | "rl_dvk_iput" => {
                let kind = a[0];
                let (v, obj) = (self.reg_name(a[1])?, self.reg_name(a[2])?);
                let put = name == "rl_dvk_iput";
                match self.ctx.instance_field(a[3] as u32) {
                    Ok(off) => {
                        let mut b = self.b(pc);
                        let o = b.get(Reg(obj));
                        let z = self.null_check(&mut b, pc, o);
                        let blk = branch(b, z, mark(pc, THROW_NPE), s1);
                        self.put(blk);
                        self.throw_block(pc, THROW_NPE);
                        let mut b = self.b(s1);
                        let o = b.get(Reg(obj));
                        let addr = self.field_addr(&mut b, o, u64::from(off));
                        self.access(&mut b, addr, kind, v, put);
                        let blk = jump(b, after);
                        self.put(blk);
                    }
                    Err(l) => self.linkage(pc, pc, l),
                }
            }
            "rl_dvk_sget" | "rl_dvk_sput" => {
                let kind = a[0];
                let v = self.reg_name(a[1])?;
                let put = name == "rl_dvk_sput";
                match self.ctx.static_field(a[2] as u32) {
                    Ok(StaticField { addr, init }) => {
                        let at = self.init(pc, pc, init, s1);
                        let mut b = self.b(at);
                        let k = konst(&mut b, Width::W32, addr & !STATIC_MARK);
                        let addr = b.intrinsic("dvk.pure_static", &[k], Some(Width::W64));
                        self.access(&mut b, addr, kind, v, put);
                        let blk = jump(b, after);
                        self.put(blk);
                    }
                    Err(l) => self.linkage(pc, pc, l),
                }
            }
            "rl_dvk_invoke" | "rl_dvk_invoke_range" => {
                let kind = match a[0] {
                    0 => Invoke::Virtual,
                    1 => Invoke::Super,
                    2 => Invoke::Direct,
                    3 => Invoke::Static,
                    _ => Invoke::Interface,
                };
                let method = a[1] as u32;
                let count = a[2] as usize;
                let regs: Vec<u16> = if name.ends_with("_range") {
                    (0..count as u64)
                        .map(|i| self.reg_name(a[3] + i))
                        .collect::<Result<_, _>>()?
                } else {
                    a[3..3 + count.min(5)]
                        .iter()
                        .map(|r| self.reg_name(*r))
                        .collect::<Result<_, _>>()?
                };
                if let Some((c, n, _)) = self.ctx.method_ref(method)
                    && n == "<init>"
                {
                    self.stop_dynamic(class_name(c))?;
                }
                match self.ctx.method(kind, method) {
                    Ok((target, init)) => {
                        let mut at = self.init(pc, pc, init, s1);
                        if matches!(target, Target::Direct(_))
                            && kind != Invoke::Static
                            && !regs.is_empty()
                        {
                            let mut b = self.b(at);
                            let o = b.get(Reg(regs[0]));
                            let z = self.null_check(&mut b, pc, o);
                            let blk = branch(b, z, mark(pc, THROW_NPE), s1);
                            self.put(blk);
                            self.throw_block(pc, THROW_NPE);
                            at = s1;
                        }
                        let mut b = self.b(at);
                        let mut args: Vec<Value> = Vec::new();
                        let callee: &'static str = match target {
                            Target::Direct(m) => leak(format!("dvk.call.{m}")),
                            Target::Virtual(slot) => {
                                let o = b.get(Reg(regs[0]));
                                let s = konst(&mut b, Width::W32, u64::from(slot));
                                args.push(b.intrinsic(
                                    "rl_j_vcall_target",
                                    &[o, s],
                                    Some(Width::W64),
                                ));
                                "dvk.call"
                            }
                            Target::Interface { iface, slot } => {
                                let o = b.get(Reg(regs[0]));
                                let f = konst(&mut b, Width::W32, u64::from(iface));
                                let s = konst(&mut b, Width::W32, u64::from(slot));
                                args.push(b.intrinsic(
                                    "rl_j_icall_target",
                                    &[o, f, s],
                                    Some(Width::W64),
                                ));
                                "dvk.call"
                            }
                        };
                        for r in &regs {
                            args.push(b.get(Reg(*r)));
                        }
                        let v = b.intrinsic(callee, &args, Some(Width::W64));
                        b.set(Reg(self.slots), v);
                        self.checked(b, pc, after);
                    }
                    Err(l) => self.linkage(pc, pc, l),
                }
            }
            _ => return Err(self.fail(format!("{name} is not lifted"))),
        }
        Ok(())
    }

    fn field_addr(&self, b: &mut Builder, obj: Value, off: u64) -> Value {
        let base = b.zext(obj, Width::W64);
        let k = konst(b, Width::W64, off);
        b.add(base, k)
    }

    /// The load or store of field or element kind `kind` (the order of
    /// the get and put opcodes: int, wide, object, boolean, byte, char,
    /// short) between `addr` and register `v`.
    fn access(&self, b: &mut Builder, addr: Value, kind: u64, v: u16, put: bool) {
        let w = match kind {
            1 => Width::W64,
            3 | 4 => Width::W8,
            5 | 6 => Width::W16,
            _ => Width::W32,
        };
        if put {
            let x = if kind == 1 {
                let lo = b.get(Reg(v));
                let hi = b.get(Reg(v + 1));
                b.concat(hi, lo)
            } else {
                let x = b.get(Reg(v));
                if w.bits() < 32 { b.trunc(x, w) } else { x }
            };
            b.store(addr, x, Endian::Little, Order::Plain);
        } else {
            let x = b.load(addr, w, Endian::Little, Order::Plain);
            match kind {
                1 => {
                    let lo = b.trunc(x, Width::W32);
                    let hi = b.extract(x, 32, Width::W32);
                    b.set(Reg(v), lo);
                    b.set(Reg(v + 1), hi);
                }
                4 | 6 => {
                    let x = b.sext(x, Width::W32);
                    b.set(Reg(v), x);
                }
                3 | 5 => {
                    let x = b.zext(x, Width::W32);
                    b.set(Reg(v), x);
                }
                _ => b.set(Reg(v), x),
            }
        }
    }
}

/// The names of the object-model primitives cpus/dalvik emits.
fn is_prim(name: &str) -> bool {
    name.starts_with("rl_dvk_")
        || matches!(
            name,
            "rl_j_new"
                | "rl_j_array_new"
                | "rl_j_monitor_enter"
                | "rl_j_monitor_exit"
                | "rl_j_throw"
                | "rl_j_instanceof"
                | "rl_j_checkcast"
        )
}

/// The primitive of a lifted block and its constant operands, if it has one.
fn prim_of(b: &Block) -> Option<(&'static str, Vec<u64>)> {
    for i in &b.insts {
        if let Op::Intrinsic(c) = &i.op
            && is_prim(c.name)
        {
            let args = c
                .args
                .iter()
                .map(|v| match &b.insts[v.index()].op {
                    Op::Const(k) => k.get() as u64,
                    _ => u64::MAX,
                })
                .collect();
            return Some((c.name, args));
        }
    }
    None
}

/// `b`, lifted over a frame of `n` registers, over the program's register
/// file: its result register moves from slot `n` to slot `slots`.
fn rebase(b: &Block, n: u16, rf: RegFile, slots: u16) -> Block {
    let mut nb = Builder::new(rf, b.addr_width, b.pc);
    let mv = |r: Reg| if r.0 == n { Reg(slots) } else { r };
    let mut map: Vec<Value> = Vec::with_capacity(b.insts.len());
    for inst in &b.insts {
        let v = match inst.op {
            Op::Get(r) => nb.get(mv(r)),
            Op::Set(r, x) => {
                nb.set(mv(r), map[x.index()]);
                nb.konst(Width::W1, 0)
            }
            ref op => nb.push(op.map_values(&|v| map[v.index()]), inst.width),
        };
        map.push(v);
    }
    nb.finish(b.len, remap(b.exit, &map))
}

/// `b` with a safepoint check (`dvk.poll`) after its instructions: the
/// method's entry, and every block that jumps back to an earlier
/// instruction, so a loop or a recursion stops when jobj asks (a
/// collection, a switch of the deterministic scheduler, a suspend or a
/// stop).
fn with_poll(b: &Block) -> Block {
    let mut nb = Builder::new(b.regs, b.addr_width, b.pc);
    let mut map: Vec<Value> = Vec::with_capacity(b.insts.len());
    for inst in &b.insts {
        map.push(nb.push(inst.op.map_values(&|v| map[v.index()]), inst.width));
    }
    nb.intrinsic("dvk.poll", &[], None);
    nb.finish(b.len, remap(b.exit, &map))
}

fn remap(e: Exit, map: &[Value]) -> Exit {
    let next = match e.next {
        Next::Const(t) => Next::Const(t),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => Next::Select {
            cond: map[cond.index()],
            taken,
            not_taken,
        },
        Next::Dynamic(v) => Next::Dynamic(map[v.index()]),
    };
    Exit { next, flow: e.flow }
}

/// `b` without the instructions at `drop` (guards, which give no value).
fn without(b: &Block, drop: &[usize]) -> Block {
    let mut nb = Builder::new(b.regs, b.addr_width, b.pc);
    let mut map: Vec<Value> = Vec::with_capacity(b.insts.len());
    for (n, inst) in b.insts.iter().enumerate() {
        if drop.contains(&n) {
            map.push(Value(0));
            continue;
        }
        let op = inst.op.map_values(&|v| map[v.index()]);
        map.push(nb.push(op, inst.width));
    }
    nb.finish(b.len, remap(b.exit, &map))
}

/// Puts `b` into `out`, split at its division guards: the part before a
/// guard leaves for the guard's throw when its condition holds, else for
/// the rest. Nothing before a guard has an effect, so the rest computes it
/// again.
fn split_guards(m: &mut M<'_>, b: Block) -> Result<(), BuildError> {
    let guards: Vec<usize> = b
        .insts
        .iter()
        .enumerate()
        .filter(|(_, i)| matches!(i.op, Op::Guard(..)))
        .map(|(n, _)| n)
        .collect();
    if guards.is_empty() {
        m.put(b);
        return Ok(());
    }
    let pc = b.pc;
    for (k, &g) in guards.iter().enumerate() {
        let Op::Guard(cond, code) = b.insts[g].op else {
            continue;
        };
        if code != TRAP_DIV_ZERO {
            return Err(m.fail(format!("a guard of code {code}")));
        }
        if b.insts[..g]
            .iter()
            .any(|i| matches!(i.op, Op::Set(..) | Op::Store { .. } | Op::Intrinsic(_)))
        {
            return Err(m.fail("an effect before a guard".into()));
        }
        let at = if k == 0 {
            pc
        } else {
            mark(pc, STEP + k as u64)
        };
        let mut nb = Builder::new(b.regs, b.addr_width, at);
        let mut map: Vec<Value> = Vec::with_capacity(g);
        for inst in &b.insts[..g] {
            let v = if matches!(inst.op, Op::Guard(..)) {
                Value(0)
            } else {
                nb.push(inst.op.map_values(&|v| map[v.index()]), inst.width)
            };
            map.push(v);
        }
        let rest = mark(pc, STEP + k as u64 + 1);
        let blk = branch(nb, map[cond.index()], mark(pc, THROW_DIV), rest);
        m.put(blk);
    }
    let at = mark(pc, THROW_DIV);
    let mut tb = m.b(at);
    let n = m.site_name("throw_arith", pc);
    tb.intrinsic(n, &[], None);
    let blk = jump(tb, mark(pc, DISPATCH));
    m.put(blk);
    let mut last = without(&b, &guards);
    last.pc = mark(pc, STEP + guards.len() as u64);
    m.put(last);
    Ok(())
}

/// The constant targets of a block's exit (a tree of selects for a
/// computed one).
fn targets(b: &Block) -> Vec<u64> {
    match b.exit.next {
        Next::Const(t) => vec![t],
        Next::Select {
            taken, not_taken, ..
        } => vec![taken, not_taken],
        Next::Dynamic(_) => dynamic_targets(b),
    }
}

/// The constant targets of a computed exit (a tree of selects).
pub fn dynamic_targets(b: &Block) -> Vec<u64> {
    let Next::Dynamic(v) = b.exit.next else {
        return Vec::new();
    };
    let mut out = Vec::new();
    let mut work = vec![v];
    while let Some(v) = work.pop() {
        match &b.insts[v.index()].op {
            Op::Select(_, x, y) => {
                work.push(*x);
                work.push(*y);
            }
            Op::Const(k) => out.push(k.get() as u64),
            _ => {}
        }
    }
    out.sort_unstable();
    out.dedup();
    out
}

/// Lifts method `id` of `p` over `slots` frame registers.
///
/// # Errors
///
/// An instruction does not decode or lift, or a reference stops the
/// build: the error names the method as `Lpkg/Cls;->name(desc)`.
pub fn method(
    p: &Program,
    id: u32,
    slots: u16,
    data: &mut Data,
) -> Result<Option<Lifted>, BuildError> {
    let m = &p.methods[id as usize];
    if m.access.any(Access::ABSTRACT | Access::NATIVE) {
        return Ok(None);
    }
    let name = p.method_name(id);
    let fail = |message: String| BuildError::Lift {
        method: name.clone(),
        message,
    };
    let (dex, _, dm) = p
        .method_def(id)
        .ok_or_else(|| fail("no class definition".into()))?;
    let code = dm
        .code
        .as_ref()
        .ok_or_else(|| fail("a method without code that is neither native nor abstract".into()))?;
    if code.insns.len() * 2 > MAX_CODE_BYTES {
        return Err(fail("the code is longer than 2^19 bytes".into()));
    }
    if code.registers > slots {
        return Err(fail("the frame is larger than the program's".into()));
    }
    let base = method_addr(id);
    let rf = regs(slots);
    let mut lm = M {
        p,
        ctx: Ctx {
            p,
            cls: m.class,
            dex,
        },
        id,
        base,
        rf,
        slots,
        code,
        out: BTreeMap::new(),
        data,
        name: name.clone(),
    };
    let mut insns = 0;
    let mut at = 0usize;
    while at < code.insns.len() {
        let d = relift_cpu_dalvik::decode(&code.insns, at)
            .map_err(|e| fail(format!("at code unit {at}: {e}")))?;
        let len = d.len.max(1);
        if d.payload {
            at += len as usize;
            continue;
        }
        let pc = base + 2 * at as u64;
        let l = relift_cpu_dalvik::lift(&code.insns, at, pc, code.registers)
            .map_err(|e| fail(format!("at code unit {at}: {e}")))?;
        insns += 1;
        match prim_of(&l.block) {
            Some((pname, args)) => {
                if args.contains(&u64::MAX) {
                    return Err(fail(format!(
                        "at code unit {at}: {pname} of computed operands"
                    )));
                }
                lm.prim(pname, &args, pc, l.len).map_err(|e| match e {
                    BuildError::Lift { method, message } => BuildError::Lift {
                        method,
                        message: format!("at code unit {at}: {message}"),
                    },
                    e => e,
                })?;
            }
            None => {
                if matches!(l.block.exit.flow, Flow::Trap(_)) {
                    return Err(fail(format!("at code unit {at}: a trap exit")));
                }
                let b = rebase(&l.block, code.registers, rf, slots);
                split_guards(&mut lm, b)?;
            }
        }
        at += l.len.max(1) as usize;
    }
    for b in lm.out.values_mut() {
        let at = b.pc & ((1 << KIND_SHIFT) - 1);
        if b.pc == base || targets(b).iter().any(|t| *t >= base && *t <= at) {
            *b = with_poll(b);
        }
    }
    let mut dispatch: Vec<u64> = Vec::new();
    let mut pending: Vec<u64> = Vec::new();
    for b in lm.out.values() {
        for t in targets(b) {
            match t >> KIND_SHIFT {
                PENDING_AT => pending.push(t),
                DISPATCH => dispatch.push(t),
                _ => {}
            }
        }
    }
    pending.sort_unstable();
    pending.dedup();
    for t in &pending {
        let pc = t & ((1 << KIND_SHIFT) - 1);
        let mut b = lm.b(*t);
        let n = lm.site_name("unwind", pc);
        b.intrinsic(n, &[], None);
        let blk = jump(b, mark(pc, DISPATCH));
        lm.put(blk);
        dispatch.push(mark(pc, DISPATCH));
    }
    dispatch.sort_unstable();
    dispatch.dedup();
    let unwind = mark(base, UNWIND);
    let mut handlers: Vec<u32> = Vec::new();
    for t in dispatch {
        let pc = t & ((1 << KIND_SHIFT) - 1);
        let off = ((pc - base) / 2) as u32;
        let mut chain: Vec<(Option<u32>, u64)> = Vec::new();
        if let Some(tr) = code
            .tries
            .iter()
            .find(|tr| tr.start <= off && off < tr.start + u32::from(tr.count))
        {
            for (ty, addr) in &tr.handler.catches {
                let c = p
                    .id(class_name(ty))
                    .ok_or_else(|| fail(format!("catch type {ty} is missing")))?;
                chain.push((Some(c), mark(base + 2 * u64::from(*addr), HANDLER)));
                handlers.push(*addr);
            }
            if let Some(addr) = tr.handler.catch_all {
                chain.push((None, mark(base + 2 * u64::from(addr), HANDLER)));
                handlers.push(addr);
            }
        }
        let blk = dispatch_block(t, &chain, unwind, rf);
        lm.put(blk);
    }
    handlers.sort_unstable();
    handlers.dedup();
    for h in handlers {
        let pc = base + 2 * u64::from(h);
        let at = mark(pc, HANDLER);
        let mut b = lm.b(at);
        let n = lm.site_name("catch", pc);
        let x = b.intrinsic(n, &[], Some(Width::W64));
        b.set(Reg(slots), x);
        let blk = jump(b, pc);
        lm.put(blk);
    }
    let b = lm.b(unwind);
    let blk = b.finish(
        0,
        Exit {
            next: Next::Const(0),
            flow: Flow::Return,
        },
    );
    lm.put(blk);
    let entry = mark(base, ENTRY);
    let mut b = lm.b(entry);
    let ins = code.ins;
    let first = code.registers - ins;
    if first > 0 {
        let vals: Vec<Value> = (0..ins).map(|i| b.get(Reg(i))).collect();
        for (i, v) in vals.into_iter().enumerate() {
            b.set(Reg(first + i as u16), v);
        }
    }
    let blk = jump(b, base);
    lm.put(blk);
    Ok(Some(Lifted {
        id,
        entry,
        blocks: lm.out,
        span: code.insns.len() as u64 * 2,
        insns,
    }))
}

/// The dispatch block at `at`: the first handler of `chain` whose class
/// the exception is an instance of, else `unwind`.
fn dispatch_block(at: u64, chain: &[(Option<u32>, u64)], unwind: u64, rf: RegFile) -> Block {
    let mut b = Builder::new(rf, Width::W64, at);
    let next = match chain.first() {
        None => Next::Const(unwind),
        Some((None, h)) => Next::Const(*h),
        Some(_) => {
            let mut v = match chain.last() {
                Some((None, h)) => konst(&mut b, Width::W64, *h),
                _ => konst(&mut b, Width::W64, unwind),
            };
            for (c, h) in chain.iter().rev() {
                let Some(c) = c else { continue };
                let k = konst(&mut b, Width::W32, u64::from(*c));
                let is = b.intrinsic("dvk.pure_catch", &[k], Some(Width::W1));
                let t = konst(&mut b, Width::W64, *h);
                v = b.select(is, t, v);
            }
            Next::Dynamic(v)
        }
    };
    b.finish(
        0,
        Exit {
            next,
            flow: Flow::Jump,
        },
    )
}
