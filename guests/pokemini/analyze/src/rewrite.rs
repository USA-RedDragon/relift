//! The blocks the walk runs: each lifted S1C88 block rewritten into a form
//! the abstract values of `relift-discover` follow, with the same control
//! flow.
//!
//! The engine reasons symbolically only at the address width (24 bits),
//! while the S1C88 keeps its pointers in 16-bit registers and forms a data
//! address from an 8-bit page above one. So the rewrite carries the 16-bit
//! additions that build a register's value at 24 bits (a wrap of a 16-bit
//! register is not modelled), stores that wide value in the register, and
//! turns `page:offset` into `page << 16 + offset`. Two byte loads of one
//! word (`LD rr,[HL]`, `POP`) become one 16-bit load, so a table of words
//! read through an index is a table the engine enumerates.
//!
//! Block addresses are the lifter's ([`relift_cpu_s1c88::block_of`]); the
//! walk adds blocks of its own, which no instruction has:
//!
//! * A computed jump or call goes to the 16-bit logical address it
//!   computes plus [`DISP`], or plus [`dispb`] of the bank in a block of
//!   the bank area, whose CB is its bank: a dispatch block ([`dispatch`])
//!   that goes on at the instruction there. These stay below 24 bits, the
//!   width the engine keeps of a computed target.
//! * A call returns to [`RETB`] plus the block after it when that is in
//!   the bank area, a block that sets CB and NB to its bank as the return
//!   pops them, or to [`RETC`] plus it in the common area, which leaves CB
//!   and NB as the callee left them (the bank the caller held is not
//!   known to the engine there; a bank this misses is a miss, never a
//!   guess).
//! * [`BOOT`] enters the reset slot as the BIOS leaves the CPU and
//!   [`BOOT_RET`] is where a return from it goes.
//!
//! A return goes to the 24-bit value at the stack pointer, so the engine
//! resumes the caller at the address the call returns to. The
//! BIOS is the runtime's HLE and has no image: a call into it (`INT`,
//! `CALL [kk]`, `CARL` to a BIOS address) leaves the data registers and
//! flags unknown and goes on after the call with the stack and the banks
//! as they were, and a jump into it (`JP [kk]`, `JRL` to a BIOS address)
//! returns from the frame.

use std::collections::HashMap;

use relift_cpu_s1c88::{BANK0, block_of, logical, regs};
use relift_ir::{
    BinOp, Block, CmpOp, Endian, Exit, ExtKind, Flow, Inst, Konst, Next, Op, Order, Reg, Value,
    Width,
};

/// The base of the dispatch blocks whose CB is the slot's.
pub(crate) const DISP: u64 = 0x81_0000;

/// The base of the dispatch blocks of bank `b`'s code, 64 KiB each.
const DISPB: u64 = 0xA0_0000;

/// The banks the cartridge bus reaches (2 MiB of 32 KiB banks).
const BANKS: u8 = 64;

/// The base of the blocks a call into the bank area returns to.
pub(crate) const RETB: u64 = 0x1000_0000;

/// The base of the blocks a call from the common area returns to.
pub(crate) const RETC: u64 = 0x2000_0000;

/// The block that enters the reset slot.
pub(crate) const BOOT: u64 = 0x3000_0000;

/// The block a return from the reset slot comes back to.
pub(crate) const BOOT_RET: u64 = BOOT | 1;

/// The first address of the walk's own blocks.
pub(crate) const OWN: u64 = 0x80_8000;

/// The end of the BIOS area.
pub(crate) const BIOS_END: u64 = 0x1000;

/// An address with no memory or device: reads are unknown.
const OPEN_BUS: u128 = 0xFF_FF00;

const WIDE: [Reg; 5] = [regs::BA, regs::HL, regs::IX, regs::IY, regs::SP];

/// The base of the dispatch blocks of code in bank `b`.
pub(crate) fn dispb(b: u8) -> Option<u64> {
    (b < BANKS).then(|| DISPB + (u64::from(b) << 16))
}

/// The block a dispatch block at `pc` goes to: the 16-bit logical address
/// and the bank, when the block names it.
pub(crate) fn dispatched(pc: u64) -> Option<(u16, Option<u8>)> {
    if pc & !0xFFFF == DISP {
        return Some(((pc & 0xFFFF) as u16, None));
    }
    let b = pc.checked_sub(DISPB)? >> 16;
    (b < u64::from(BANKS)).then_some(((pc & 0xFFFF) as u16, Some(b as u8)))
}

/// The block address a dispatch block at `pc` goes to, when it is known
/// without the slots.
pub(crate) fn dispatch_target(pc: u64) -> Option<u64> {
    match dispatched(pc)? {
        (v, _) if v < 0x8000 => Some(u64::from(v)),
        (v, Some(b)) => Some(block_of(v, b)),
        (_, None) => None,
    }
}

fn wbits(inst: &Inst) -> u32 {
    inst.width.map_or(0, Width::bits)
}

fn konst(src: &[Inst], v: Value) -> Option<u128> {
    match src[v.index()].op {
        Op::Const(c) => Some(c.get()),
        _ => None,
    }
}

/// What an address is made of: a root and a constant offset.
#[derive(Clone, Debug, PartialEq, Eq)]
enum Key {
    Reg(u16),
    Val(usize),
    Abs,
    Pair(Box<Key>, Box<Key>),
}

fn norm(src: &[Inst], v: Value) -> (Key, i64) {
    match &src[v.index()].op {
        Op::Ext(ExtKind::Zero, x) | Op::Extract(x, 0) => norm(src, *x),
        Op::Bin(BinOp::Add, x, y) => match (konst(src, *x), konst(src, *y)) {
            (_, Some(c)) => {
                let (k, o) = norm(src, *x);
                (k, o + c as i64)
            }
            (Some(c), _) => {
                let (k, o) = norm(src, *y);
                (k, o + c as i64)
            }
            _ => (Key::Val(v.index()), 0),
        },
        Op::Bin(BinOp::Sub, x, y) if konst(src, *y).is_some() => {
            let (k, o) = norm(src, *x);
            (k, o - konst(src, *y).unwrap_or(0) as i64)
        }
        Op::Concat(h, l) if konst(src, *h) == Some(0) => norm(src, *l),
        Op::Concat(h, l) => {
            let (hk, ho) = norm(src, *h);
            let (lk, lo) = norm(src, *l);
            if ho == 0 {
                (Key::Pair(Box::new(hk), Box::new(lk)), lo)
            } else {
                (Key::Val(v.index()), 0)
            }
        }
        Op::Get(r) => (Key::Reg(r.0), 0),
        Op::Const(c) => (Key::Abs, c.get() as i64),
        _ => (Key::Val(v.index()), 0),
    }
}

fn load_addr(op: &Op) -> Option<Value> {
    match op {
        Op::Load { addr, .. } | Op::IoLoad { addr, .. } => Some(*addr),
        _ => None,
    }
}

/// The constant address of `v` when it is one.
fn const_addr(src: &[Inst], v: Value) -> Option<u64> {
    match norm(src, v) {
        (Key::Abs, o) => u64::try_from(o).ok(),
        (Key::Pair(h, l), o) if *h == Key::Abs && *l == Key::Abs => u64::try_from(o).ok(),
        _ => None,
    }
}

/// The values `v` is computed from, itself included.
fn deps(src: &[Inst], v: Value) -> Vec<usize> {
    let mut seen = vec![false; src.len()];
    let mut stack = vec![v.index()];
    let mut out = Vec::new();
    while let Some(i) = stack.pop() {
        if seen[i] {
            continue;
        }
        seen[i] = true;
        out.push(i);
        let deps = std::cell::RefCell::new(Vec::new());
        src[i].op.map_values(&|x: &Value| {
            deps.borrow_mut().push(x.index());
            *x
        });
        stack.extend(deps.into_inner());
    }
    out
}

/// Whether the exit of `block` names a target the instruction encodes: it
/// reads no memory and no register but NB and CB.
pub(crate) fn direct(block: &Block) -> bool {
    let Next::Dynamic(x) = block.exit.next else {
        return true;
    };
    deps(&block.insts, x)
        .into_iter()
        .all(|i| match &block.insts[i].op {
            Op::Load { .. } | Op::IoLoad { .. } => false,
            Op::Get(r) => *r == regs::NB || *r == regs::CB,
            _ => true,
        })
}

/// Where a transfer into the BIOS goes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Bios {
    /// Through the vector word at this address of the BIOS's table.
    Vector(u64),
    /// To this BIOS address.
    Direct(u64),
}

/// The transfer of `block` into the BIOS, if it is one.
pub(crate) fn bios(block: &Block) -> Option<Bios> {
    let src = &block.insts;
    match block.exit.next {
        Next::Const(t) if t < BIOS_END => Some(Bios::Direct(t)),
        Next::Dynamic(x) => deps(src, x).into_iter().find_map(|i| {
            load_addr(&src[i].op)
                .and_then(|a| const_addr(src, a))
                .filter(|a| *a < BIOS_END)
                .map(|a| Bios::Vector(a & !1))
        }),
        _ => None,
    }
}

/// The 16-bit logical address of a computed transfer's exit: the `v` of
/// `select(v[15], banked(v), zext(v))`.
fn computed(src: &[Inst], x: Value) -> Option<Value> {
    let Op::Select(c, _, b) = src[x.index()].op else {
        return None;
    };
    let (Op::Extract(v, 15), Op::Ext(ExtKind::Zero, w)) = (&src[c.index()].op, &src[b.index()].op)
    else {
        return None;
    };
    (v == w && wbits(&src[v.index()]) == 16).then_some(*v)
}

struct Tr<'a> {
    src: &'a [Inst],
    out: Vec<Inst>,
    nv: Vec<Value>,
    wide: HashMap<usize, Value>,
    merged: HashMap<usize, Value>,
}

impl Tr<'_> {
    fn new(src: &[Inst]) -> Tr<'_> {
        Tr {
            src,
            out: Vec::with_capacity(src.len() * 2),
            nv: Vec::with_capacity(src.len()),
            wide: HashMap::new(),
            merged: HashMap::new(),
        }
    }

    fn push(&mut self, op: Op, w: Option<u32>) -> Value {
        let v = Value(self.out.len() as u32);
        self.out.push(Inst {
            op,
            width: w.map(Width::new),
        });
        v
    }

    fn k(&mut self, w: u32, c: u128) -> Value {
        self.push(Op::Const(Konst::new(c & Width::new(w).mask())), Some(w))
    }

    /// `v` plus the constant `c` at 24 bits, written as a subtraction so
    /// an unknown pointer stays unknown rather than becoming an index.
    fn addk(&mut self, v: Value, c: u128) -> Value {
        let n = self.k(24, c.wrapping_neg());
        self.push(Op::Bin(BinOp::Sub, v, n), Some(24))
    }

    fn load(&mut self, addr: Value, w: u32) -> Value {
        self.push(
            Op::Load {
                addr,
                endian: Endian::Little,
                order: Order::Plain,
            },
            Some(w),
        )
    }

    fn unknown(&mut self, w: u32) -> Value {
        let a = self.k(24, OPEN_BUS);
        self.load(a, w)
    }

    /// The 24-bit value of the 16-bit (or 17-bit) value `i`.
    fn wide(&mut self, i: usize) -> Value {
        if let Some(v) = self.wide.get(&i) {
            return *v;
        }
        if let Some(v) = self.merged.get(&i) {
            return *v;
        }
        let src = self.src;
        let w = wbits(&src[i]);
        let r = match &src[i].op {
            Op::Const(c) => self.k(24, c.get()),
            Op::Bin(op @ (BinOp::Add | BinOp::Sub), a, b) if w <= 17 => {
                match (konst(src, *a), konst(src, *b)) {
                    (_, Some(c)) => {
                        let x = self.wide(a.index());
                        let c = if *op == BinOp::Sub {
                            c.wrapping_neg()
                        } else {
                            c
                        };
                        self.addk(x, c)
                    }
                    (Some(c), _) if *op == BinOp::Add => {
                        let x = self.wide(b.index());
                        self.addk(x, c)
                    }
                    _ => {
                        let x = self.wide(a.index());
                        let y = self.wide(b.index());
                        self.push(Op::Bin(*op, x, y), Some(24))
                    }
                }
            }
            Op::Concat(h, l)
                if w <= 17 && konst(src, *h) == Some(0) && wbits(&src[l.index()]) >= 16 =>
            {
                self.wide(l.index())
            }
            Op::Extract(x, 0) if w == 16 && wbits(&src[x.index()]) == 17 => self.wide(x.index()),
            Op::Ext(ExtKind::Zero, a) => self.wide(a.index()),
            Op::Select(c, a, b) if w <= 16 => {
                let x = self.wide(a.index());
                let y = self.wide(b.index());
                let c = self.nv[c.index()];
                self.push(Op::Select(c, x, y), Some(24))
            }
            _ => self.nv[i],
        };
        self.wide.insert(i, r);
        r
    }

    /// The 24-bit address of the 32-bit address operand `a`.
    fn addr(&mut self, a: Value) -> Value {
        let src = self.src;
        let mut x = a;
        if let Op::Ext(ExtKind::Zero, y) = src[x.index()].op {
            x = y;
        }
        match src[x.index()].op {
            Op::Concat(h, l) if wbits(&src[x.index()]) == 24 && wbits(&src[h.index()]) == 8 => {
                let lv = self.wide(l.index());
                match konst(src, h) {
                    Some(c) => self.addk(lv, c << 16),
                    None => {
                        let z = self.push(Op::Ext(ExtKind::Zero, self.nv[h.index()]), Some(24));
                        let sh = self.k(24, 16);
                        let hv = self.push(Op::Bin(BinOp::Shl, z, sh), Some(24));
                        let zero = self.k(24, 0);
                        let neg = self.push(Op::Bin(BinOp::Sub, zero, hv), Some(24));
                        self.push(Op::Bin(BinOp::Sub, lv, neg), Some(24))
                    }
                }
            }
            _ => self.nv[a.index()],
        }
    }

    /// The word load two byte loads of `concat(hi, lo)` at consecutive
    /// addresses make, when they are that.
    fn merge(&mut self, hi: Value, lo: Value) -> Option<Value> {
        let src = self.src;
        let (Some(ah), Some(al)) = (
            load_addr(&src[hi.index()].op),
            load_addr(&src[lo.index()].op),
        ) else {
            return None;
        };
        if wbits(&src[hi.index()]) != 8 || wbits(&src[lo.index()]) != 8 {
            return None;
        }
        let (kh, oh) = norm(src, ah);
        let (kl, ol) = norm(src, al);
        if kh != kl || oh != ol + 1 {
            return None;
        }
        let a = self.addr(al);
        Some(self.load(a, 16))
    }

    fn inst(&mut self, i: usize, bank: Option<u8>) {
        let src = self.src;
        let inst = &src[i];
        let w = inst.width.map(Width::bits);
        let v = match &inst.op {
            Op::Get(r) if *r == regs::CB && bank.is_some() => {
                self.k(8, u128::from(bank.unwrap_or(0)))
            }
            Op::Set(r, x) if WIDE.contains(r) => {
                let wv = self.wide(x.index());
                self.push(Op::Set(*r, wv), None)
            }
            Op::Load { addr, endian, .. } | Op::IoLoad { addr, endian, .. } => {
                let a = self.addr(*addr);
                self.push(
                    Op::Load {
                        addr: a,
                        endian: *endian,
                        order: Order::Plain,
                    },
                    w,
                )
            }
            Op::Store {
                addr,
                value,
                endian,
                ..
            }
            | Op::IoStore {
                addr,
                value,
                endian,
                ..
            } => {
                let a = self.addr(*addr);
                let x = self.nv[value.index()];
                self.push(
                    Op::Store {
                        addr: a,
                        value: x,
                        endian: *endian,
                        order: Order::Plain,
                    },
                    None,
                )
            }
            Op::Concat(h, l) if w == Some(16) => {
                let v = self.push(Op::Concat(self.nv[h.index()], self.nv[l.index()]), w);
                if let Some(m) = self.merge(*h, *l) {
                    self.merged.insert(i, m);
                }
                v
            }
            op => {
                let m = op.map_values(&|v: &Value| self.nv[v.index()]);
                self.push(m, w)
            }
        };
        self.nv.push(v);
    }

    /// Leaves the data registers and flags unknown, as the BIOS's HLE does.
    fn clobber(&mut self) {
        for r in [regs::BA, regs::HL, regs::IX, regs::IY] {
            let u = self.unknown(16);
            self.push(Op::Set(r, u), None);
        }
        for r in [regs::FZ, regs::FC, regs::FV, regs::FN] {
            let u = self.unknown(8);
            let b = self.push(Op::Extract(u, 0), Some(1));
            self.push(Op::Set(r, b), None);
        }
    }

    /// A return to the 24-bit value `off` bytes above the stack pointer,
    /// the stack pointer past it.
    fn ret(&mut self, off: u128) -> Next {
        let sp = self.push(Op::Get(regs::SP), Some(24));
        let at = self.addk(sp, off);
        let r = self.load(at, 24);
        let n = self.addk(sp, off + 3);
        self.push(Op::Set(regs::SP, n), None);
        Next::Dynamic(r)
    }
}

/// The address a call returns to, as the walk names it.
pub(crate) fn ret_of(ret: u64) -> u64 {
    if ret < 0x8000 { RETC | ret } else { RETB | ret }
}

/// The block a return block at `pc` goes on at.
pub(crate) fn returned(pc: u64) -> Option<u64> {
    match pc & !0xFF_FFFF {
        RETB | RETC => Some(pc & 0xFF_FFFF),
        _ => None,
    }
}

/// The analysis block of the lifted `block` at block address `pc`.
pub(crate) fn rewrite(block: &Block, pc: u64) -> Block {
    let real = pc & 0xFF_FFFF;
    let bank = (logical(real).0 >= 0x8000).then(|| logical(real).1);
    let src = &block.insts;
    let mut t = Tr::new(src);
    let sp0 = t.push(Op::Get(regs::SP), Some(24));
    let nb0 = t.push(Op::Get(regs::NB), Some(8));
    let cb0 = match bank {
        Some(b) => t.k(8, u128::from(b)),
        None => t.push(Op::Get(regs::CB), Some(8)),
    };
    for i in 0..src.len() {
        t.inst(i, bank);
    }
    let mut flow = match block.exit.flow {
        Flow::Call { ret } => Flow::Call { ret: ret_of(ret) },
        f => f,
    };
    let next = match (bios(block), block.exit.flow) {
        (Some(_), Flow::Call { ret }) => {
            t.clobber();
            t.push(Op::Set(regs::SP, sp0), None);
            t.push(Op::Set(regs::NB, nb0), None);
            t.push(Op::Set(regs::CB, cb0), None);
            flow = Flow::Jump;
            Next::Const(ret)
        }
        (Some(_), _) => {
            t.clobber();
            t.push(Op::Set(regs::SP, sp0), None);
            flow = Flow::Return;
            t.ret(0)
        }
        (None, _) => match block.exit.next {
            Next::Dynamic(x) if block.exit.flow == Flow::Return => {
                let off = computed(src, x)
                    .and_then(|v| match src[v.index()].op {
                        Op::Concat(_, l) => load_addr(&src[l.index()].op),
                        _ => None,
                    })
                    .map_or(0, |a| norm(src, a).1);
                t.push(Op::Set(regs::SP, sp0), None);
                t.ret(off as u128)
            }
            Next::Dynamic(x) => match computed(src, x) {
                Some(v) => {
                    let wv = t.wide(v.index());
                    let base = bank.and_then(dispb).unwrap_or(DISP);
                    Next::Dynamic(t.addk(wv, u128::from(base)))
                }
                None => Next::Dynamic(t.nv[x.index()]),
            },
            Next::Select {
                cond,
                taken,
                not_taken,
            } => Next::Select {
                cond: t.nv[cond.index()],
                taken,
                not_taken,
            },
            n @ Next::Const(_) => n,
        },
    };
    Block {
        regs: block.regs,
        addr_width: block.addr_width,
        pc,
        len: block.len,
        insts: t.out,
        exit: Exit { next, flow },
        bank: block.bank,
    }
}

fn own(pc: u64, insts: Vec<Inst>, next: Next) -> Block {
    Block {
        regs: regs::regs(),
        addr_width: Width::W32,
        pc,
        len: 0,
        insts,
        exit: Exit {
            next,
            flow: Flow::Jump,
        },
        bank: None,
    }
}

/// The dispatch block at `pc` ([`dispatched`]): the instruction at the
/// logical address in the bank it names, or the bank CB holds.
pub(crate) fn dispatch(pc: u64) -> Option<Block> {
    let (v, _) = dispatched(pc)?;
    if let Some(t) = dispatch_target(pc) {
        return Some(own(pc, Vec::new(), Next::Const(t)));
    }
    let lo = u64::from(v & 0x7FFF);
    let mut t = Tr::new(&[]);
    let cb = t.push(Op::Get(regs::CB), Some(8));
    let l = t.k(15, u128::from(lo));
    let c = t.push(Op::Concat(cb, l), Some(23));
    let z = t.push(Op::Ext(ExtKind::Zero, c), Some(32));
    let zero = t.k(8, 0);
    let is0 = t.push(Op::Cmp(CmpOp::Eq, cb, zero), Some(1));
    let b0 = t.k(32, u128::from(BANK0 | lo));
    let s = t.push(Op::Select(is0, b0, z), Some(32));
    Some(own(pc, t.out, Next::Dynamic(s)))
}

/// The block at [`RETB`] or [`RETC`] plus `a`: for the bank area CB and
/// NB set to `a`'s bank, then `a`.
pub(crate) fn ret_block(pc: u64) -> Option<Block> {
    let a = returned(pc)?;
    let mut t = Tr::new(&[]);
    if pc & !0xFF_FFFF == RETB {
        let b = t.k(8, u128::from(logical(a).1));
        t.push(Op::Set(regs::CB, b), None);
        t.push(Op::Set(regs::NB, b), None);
    }
    Some(own(pc, t.out, Next::Const(a)))
}

/// The base of the blocks that bound A on the taken side of a compare and
/// branch pair.
pub(crate) const CLAMP_T: u64 = 0x4000_0000;

/// The base of the blocks that bound A on the side not taken.
pub(crate) const CLAMP_N: u64 = 0x5000_0000;

/// The value of `v` in `src` with the slots `get` gives, when nothing but
/// slots and constants decide it.
fn eval(src: &[Inst], v: Value, get: &dyn Fn(Reg) -> Option<u128>) -> Option<u128> {
    use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
    let mut vals: Vec<Option<u128>> = Vec::with_capacity(v.index() + 1);
    for inst in &src[..=v.index()] {
        let w = inst.width.unwrap_or(Width::W8);
        let g = |x: &Value| vals[x.index()];
        let r = match &inst.op {
            Op::Const(c) => Some(c.get()),
            Op::Get(r) => get(*r),
            Op::Un(op, a) => g(a).map(|a| eval_un(*op, a, w) & w.mask()),
            Op::Bin(op, a, b) => g(a)
                .zip(g(b))
                .map(|(a, b)| eval_bin(*op, a, b, w) & w.mask()),
            Op::Cmp(op, a, b) => {
                let wa = src[a.index()].width.unwrap_or(Width::W8);
                g(a).zip(g(b))
                    .map(|(a, b)| u128::from(eval_cmp(*op, a, b, wa)))
            }
            Op::Select(c, a, b) => match g(c) {
                Some(1) => g(a),
                Some(_) => g(b),
                None => None,
            },
            Op::Extract(a, lo) => g(a).map(|a| (a >> lo) & w.mask()),
            Op::Ext(ExtKind::Zero, a) => g(a),
            Op::Concat(h, l) => {
                let lb = src[l.index()].width.map_or(8, Width::bits);
                g(h).zip(g(l)).map(|(h, l)| ((h << lb) | l) & w.mask())
            }
            _ => None,
        };
        vals.push(r);
    }
    vals[v.index()]
}

/// The values of A for which the branch `br` after `CP A,#n` is taken
/// and not taken, when its condition reads only the flags.
pub(crate) fn sides(br: &Block, n: u8) -> Option<[Vec<u8>; 2]> {
    let Next::Select { cond, .. } = br.exit.next else {
        return None;
    };
    if br.exit.flow != Flow::Jump {
        return None;
    }
    let mut out = [Vec::new(), Vec::new()];
    for a in 0..=255u8 {
        let d = a.wrapping_sub(n);
        let flags = |r: Reg| -> Option<u128> {
            let b = match r {
                r if r == regs::FC => a < n,
                r if r == regs::FZ => a == n,
                r if r == regs::FN => d & 0x80 != 0,
                r if r == regs::FV => ((a ^ n) & (a ^ d) & 0x80) != 0,
                _ => return None,
            };
            Some(u128::from(b))
        };
        let side = usize::from(eval(&br.insts, cond, &flags)? != 1);
        out[side].push(a);
    }
    Some(out)
}

/// The block of a `CP A,#n` at `pc` with the conditional branch `br` after
/// it: both rewritten, one after the other, each side of the branch
/// through a block that bounds A ([`clamp`]).
pub(crate) fn fused(cp: &Block, br: &Block, pc: u64) -> Block {
    let a = rewrite(cp, pc);
    let b = rewrite(br, br.pc);
    let off = a.insts.len() as u32;
    let shift = |v: &Value| Value(v.0 + off);
    let mut insts = a.insts;
    insts.extend(b.insts.iter().map(|i| Inst {
        op: i.op.map_values(&shift),
        width: i.width,
    }));
    let next = match b.exit.next {
        Next::Select { cond, .. } => Next::Select {
            cond: shift(&cond),
            taken: CLAMP_T | pc,
            not_taken: CLAMP_N | pc,
        },
        n => n,
    };
    Block {
        regs: cp.regs,
        addr_width: cp.addr_width,
        pc,
        len: cp.len + br.len,
        insts,
        exit: Exit {
            next,
            flow: Flow::Jump,
        },
        bank: cp.bank,
    }
}

/// The block at `pc` ([`CLAMP_T`] or [`CLAMP_N`] plus a compare's address)
/// that bounds A to `values` and goes on at `target`.
pub(crate) fn clamp(pc: u64, values: &[u8], target: u64) -> Block {
    let mut t = Tr::new(&[]);
    if (1..=relift_discover::val::SET_MAX).contains(&values.len()) {
        let u = t.unknown(8);
        let c = t.push(Op::Extract(u, 0), Some(1));
        let mut acc = t.k(8, u128::from(values[0]));
        for v in &values[1..] {
            let k = t.k(8, u128::from(*v));
            acc = t.push(Op::Select(c, k, acc), Some(8));
        }
        let ba = t.push(Op::Get(regs::BA), Some(16));
        let hi = t.push(Op::Extract(ba, 8), Some(8));
        let n = t.push(Op::Concat(hi, acc), Some(16));
        t.push(Op::Set(regs::BA, n), None);
    }
    own(pc, t.out, Next::Const(target))
}

/// The block at BIOS address `pc`, reached by a computed transfer: the
/// HLE leaves the data registers and flags unknown and returns.
pub(crate) fn bios_stub(pc: u64) -> Block {
    let mut t = Tr::new(&[]);
    t.clobber();
    let next = t.ret(0);
    let mut b = own(pc, t.out, next);
    b.exit.flow = Flow::Return;
    b
}

/// The block that enters the reset slot `reset` as the BIOS leaves the
/// CPU: the page registers and the code banks 0.
pub(crate) fn boot(reset: u64) -> Block {
    let mut t = Tr::new(&[]);
    for r in [regs::NB, regs::CB, regs::EP, regs::XP, regs::YP] {
        let z = t.k(8, 0);
        t.push(Op::Set(r, z), None);
    }
    let mut b = own(BOOT, t.out, Next::Const(reset));
    b.exit.flow = Flow::Call { ret: BOOT_RET };
    b
}

/// The block a return from the reset slot reaches: an unknown jump, so
/// the walk reports it.
pub(crate) fn boot_ret() -> Block {
    let mut t = Tr::new(&[]);
    let u = t.unknown(24);
    own(BOOT_RET, t.out, Next::Dynamic(u))
}
