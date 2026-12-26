//! The blocks the walk runs: each lifted 65C816 block rewritten into a
//! form the abstract values of `relift-discover` follow, with the same
//! control flow.
//!
//! The engine reasons symbolically only at the address width (24 bits),
//! while the 65C816 forms its addresses from an 8-bit bank above a 16-bit
//! offset, so the rewrite turns `bank:offset` into `bank << 16 + offset`
//! with the offset's additions done at 24 bits (a wrap inside a bank is
//! not modelled), and keeps the stack pointer as a 24-bit value one above
//! S, so the bytes a call pushes sit at the frame's entry stack as the
//! engine expects. A store to the stack also stores bits 5 and 4 of the
//! byte (M and X when it is P) at a shadow offset, so `PLP` restores a
//! mode the walk knows even when the other flags are unknown. `TXS` and
//! `TCS` keep the walk's stack pointer.
//!
//! Every block writes `fe`, `fm` and `fx` with the mode it ran in, and a
//! block address without a mode field is a dispatch block that names the
//! instruction there in the mode those slots hold: indirect targets, the
//! instruction after a call and the entries of frames reached through a
//! table carry no mode, as the engine keeps only 24 bits of them.
//!
//! A subroutine call's return address is the 16-bit value `JSR` pushes
//! (24 bits for `JSL`) with a tag bit above the address, so the engine
//! resumes the caller at what `RTS` computes (the pushed value plus one,
//! in the bank of the `RTS`) and never assumes a return into the middle of
//! the call.

use std::collections::HashMap;

use relift_cpu_w65c816::{Mode, regs};
use relift_ir::interp::{eval_bin, eval_cmp};
use relift_ir::{
    BinOp, Block, Endian, Exit, ExtKind, Flow, Inst, Konst, Next, Op, Order, Reg, UnOp, Value,
    Width,
};

/// The offset of the shadow byte of a stack byte.
pub(crate) const SHADOW: u32 = 0x4000;

/// The tag bit of a subroutine call's return address.
pub(crate) const TAG: u64 = 1 << 29;

const MODE_REGS: [Reg; 3] = [regs::FE, regs::FM, regs::FX];

fn mask(bits: u32) -> u128 {
    Width::new(bits.max(1)).mask()
}

fn wbits(inst: &Inst) -> u32 {
    inst.width.map_or(0, Width::bits)
}

/// The known bits of each value of `insts`: which, and their values.
fn known_bits(insts: &[Inst]) -> Vec<(u128, u128)> {
    let mut kb: Vec<(u128, u128)> = Vec::with_capacity(insts.len());
    for inst in insts {
        let w = wbits(inst);
        let full = mask(w);
        let k = |v: &Value| kb[v.index()];
        let wid = |v: &Value| wbits(&insts[v.index()]);
        let whole = |v: &Value| {
            let (m, x) = k(v);
            (m == mask(wid(v))).then_some(x)
        };
        let r = match &inst.op {
            Op::Const(c) => (full, c.get() & full),
            Op::Un(UnOp::Not, a) => {
                let (m, x) = k(a);
                (m, !x & m)
            }
            Op::Bin(BinOp::And, a, b) => {
                let ((ma, xa), (mb, xb)) = (k(a), k(b));
                let zero = (ma & !xa) | (mb & !xb);
                let one = ma & xa & mb & xb;
                ((zero | one) & full, one)
            }
            Op::Bin(BinOp::Or, a, b) => {
                let ((ma, xa), (mb, xb)) = (k(a), k(b));
                let one = (ma & xa) | (mb & xb);
                let zero = ma & !xa & mb & !xb;
                ((zero | one) & full, one & full)
            }
            Op::Bin(BinOp::Xor, a, b) => {
                let ((ma, xa), (mb, xb)) = (k(a), k(b));
                (ma & mb, (xa ^ xb) & ma & mb)
            }
            Op::Bin(op, a, b) => match (whole(a), whole(b)) {
                (Some(x), Some(y)) => (full, eval_bin(*op, x, y, Width::new(w)) & full),
                _ => (0, 0),
            },
            Op::Cmp(op, a, b) => match (whole(a), whole(b)) {
                (Some(x), Some(y)) => (1, u128::from(eval_cmp(*op, x, y, Width::new(wid(a))))),
                _ => (0, 0),
            },
            Op::Select(c, a, b) => match whole(c) {
                Some(1) => k(a),
                Some(_) => k(b),
                None => {
                    let ((ma, xa), (mb, xb)) = (k(a), k(b));
                    let m = ma & mb & !(xa ^ xb);
                    (m, xa & m)
                }
            },
            Op::Ext(ExtKind::Zero, a) => {
                let (m, x) = k(a);
                ((m | (full & !mask(wid(a)))) & full, x)
            }
            Op::Ext(ExtKind::Sign, a) => match whole(a) {
                Some(x) => {
                    let s = 128 - wid(a);
                    (full, ((((x << s) as i128) >> s) as u128) & full)
                }
                None => (0, 0),
            },
            Op::Extract(a, lo) => {
                let (m, x) = k(a);
                ((m >> lo) & full, (x >> lo) & full)
            }
            Op::Concat(h, l) => {
                let ((mh, xh), (ml, xl)) = (k(h), k(l));
                let lb = wid(l);
                (((mh << lb) | ml) & full, ((xh << lb) | xl) & full)
            }
            _ => (0, 0),
        };
        kb.push(r);
    }
    kb
}

/// Replaces every pure value whose bits are all known by a constant.
fn fold(block: &Block, mode: Mode) -> Block {
    let mut b = block.clone();
    for inst in &mut b.insts {
        if let Op::Get(r) = inst.op {
            let bit = match r {
                r if r == regs::FE => Some(mode.e),
                r if r == regs::FM => Some(mode.m),
                r if r == regs::FX => Some(mode.x),
                _ => None,
            };
            if let Some(v) = bit {
                inst.op = Op::Const(Konst::new(u128::from(v)));
            }
        }
    }
    let kb = known_bits(&b.insts);
    for (inst, (m, x)) in b.insts.iter_mut().zip(kb) {
        let pure = !inst.op.has_effect() && !matches!(inst.op, Op::Fp(..) | Op::Intrinsic(_));
        if pure && inst.width.is_some_and(|w| m == w.mask()) {
            inst.op = Op::Const(Konst::new(x));
        }
    }
    relift_ir::dce(&relift_ir::simplify(&b))
}

/// What a lifted block is, for the rewrite.
pub(crate) struct Shape {
    /// The block address.
    pub pc: u64,
    /// The mode it runs in.
    pub mode: Mode,
    /// The opcode byte.
    pub opcode: u8,
}

struct Tr<'a> {
    src: &'a [Inst],
    kb: Vec<(u128, u128)>,
    out: Vec<Inst>,
    nv: Vec<Value>,
    sd: Vec<bool>,
    wide: HashMap<usize, (Value, bool)>,
    loads: Vec<usize>,
}

impl Tr<'_> {
    fn push(&mut self, op: Op, w: Option<u32>) -> Value {
        let v = Value(self.out.len() as u32);
        self.out.push(Inst {
            op,
            width: w.map(Width::new),
        });
        v
    }

    fn k(&mut self, w: u32, c: u128) -> Value {
        self.push(Op::Const(Konst::new(c & mask(w))), Some(w))
    }

    /// `v` plus the constant `c` at 24 bits, written as a subtraction so
    /// an unknown pointer stays unknown rather than becoming an index.
    fn addk(&mut self, v: Value, c: u128) -> Value {
        let n = self.k(24, c.wrapping_neg());
        self.push(Op::Bin(BinOp::Sub, v, n), Some(24))
    }

    fn ow(&self, v: Value) -> u32 {
        wbits(&self.out[v.index()])
    }

    fn to24(&mut self, v: Value) -> Value {
        match self.ow(v) {
            24 => v,
            w if w > 24 => self.push(Op::Extract(v, 0), Some(24)),
            _ => self.push(Op::Ext(ExtKind::Zero, v), Some(24)),
        }
    }

    fn wide(&mut self, i: usize) -> (Value, bool) {
        if let Some(x) = self.wide.get(&i) {
            return *x;
        }
        let src = self.src;
        let w = wbits(&src[i]);
        let konst = |v: &Value| match src[v.index()].op {
            Op::Const(c) => Some(c.get()),
            _ => None,
        };
        let index = |v: &Value| {
            let mut v = *v;
            loop {
                match src[v.index()].op {
                    Op::Extract(x, 0) | Op::Ext(_, x) => v = x,
                    Op::Concat(h, l) if konst(&h) == Some(0) => v = l,
                    Op::Get(r) => return r == regs::X || r == regs::Y || r == regs::A,
                    _ => return false,
                }
            }
        };
        let r = match &src[i].op {
            Op::Const(c) => (self.k(24, c.get()), false),
            Op::Bin(BinOp::Add, a, b) | Op::Bin(BinOp::Add, b, a)
                if w <= 16 && konst(b).is_some() && !index(a) =>
            {
                let (x, s) = self.wide(a.index());
                let c = konst(b).unwrap_or(0);
                (self.addk(x, c), s)
            }
            Op::Bin(BinOp::Sub, a, b) if w <= 16 && konst(b).is_some() => {
                let (x, s) = self.wide(a.index());
                let c = konst(b).unwrap_or(0);
                (self.addk(x, c.wrapping_neg()), s)
            }
            Op::Bin(op @ (BinOp::Add | BinOp::Sub), a, b) if w <= 16 => {
                let (x, sa) = self.wide(a.index());
                let (y, sb) = self.wide(b.index());
                (self.push(Op::Bin(*op, x, y), Some(24)), sa || sb)
            }
            Op::Concat(h, l) if w <= 16 && konst(h) == Some(0) => self.wide(l.index()),
            Op::Concat(h, l) if w == 16 && konst(h) == Some(1) && self.sd[l.index()] => {
                self.wide(l.index())
            }
            Op::Extract(x, 0) if self.sd[x.index()] => self.wide(x.index()),
            Op::Ext(ExtKind::Zero, a) => self.wide(a.index()),
            Op::Select(c, a, b) if w <= 16 => {
                let (x, sa) = self.wide(a.index());
                let (y, sb) = self.wide(b.index());
                let c = self.nv[c.index()];
                (self.push(Op::Select(c, x, y), Some(24)), sa || sb)
            }
            _ => {
                let v = self.nv[i];
                (self.to24(v), self.sd[i])
            }
        };
        self.wide.insert(i, r);
        r
    }

    fn shadow_value(&mut self, value: Value) -> Value {
        let (m, x) = self.kb[value.index()];
        if m >> 4 & 3 == 3 {
            return self.k(8, x >> 4 & 3);
        }
        let v = self.nv[value.index()];
        let e = self.push(Op::Extract(v, 4), Some(2));
        self.push(Op::Ext(ExtKind::Zero, e), Some(8))
    }

    fn shadow_addr(&mut self, addr: Value) -> Value {
        let a = self.nv[addr.index()];
        let a = self.to24(a);
        self.addk(a, u128::from(SHADOW))
    }

    fn inst(&mut self, i: usize) {
        let src = self.src;
        let inst = &src[i];
        let w = wbits(inst);
        let nv = |t: &Tr<'_>, v: &Value| t.nv[v.index()];
        let any_sd = |t: &Tr<'_>, op: &Op| values_of(op).iter().any(|v| t.sd[v.index()]);
        let (v, sd) = match &inst.op {
            Op::Tick(_) | Op::TickIf(..) | Op::Sync => (self.k(1, 0), false),
            Op::Get(r) if *r == regs::S => {
                let g = self.push(Op::Get(regs::S), Some(24));
                let one = self.k(24, 1);
                let s = self.push(Op::Bin(BinOp::Sub, g, one), Some(24));
                self.wide.insert(i, (s, true));
                (self.push(Op::Extract(s, 0), Some(16)), true)
            }
            Op::Set(r, x) if *r == regs::S => {
                let (wv, s) = self.wide(x.index());
                if s {
                    let n = self.addk(wv, 1);
                    self.push(Op::Set(regs::S, n), None);
                }
                (self.k(1, 0), false)
            }
            Op::Concat(h, l) if w == 24 && wbits(&src[h.index()]) == 8 => {
                let (lv, s) = self.wide(l.index());
                let v = match src[h.index()].op {
                    Op::Const(c) => self.addk(lv, c.get() << 16),
                    _ => {
                        let z = self.push(Op::Ext(ExtKind::Zero, nv(self, h)), Some(24));
                        let sh = self.k(24, 16);
                        let hv = self.push(Op::Bin(BinOp::Shl, z, sh), Some(24));
                        let zero = self.k(24, 0);
                        let neg = self.push(Op::Bin(BinOp::Sub, zero, hv), Some(24));
                        self.push(Op::Bin(BinOp::Sub, lv, neg), Some(24))
                    }
                };
                self.wide.insert(i, (v, s));
                (v, s)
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
                let a = nv(self, addr);
                let x = nv(self, value);
                let v = self.push(
                    Op::Store {
                        addr: a,
                        value: x,
                        endian: *endian,
                        order: Order::Plain,
                    },
                    None,
                );
                if self.sd[addr.index()] && wbits(&src[value.index()]) == 8 {
                    let sa = self.shadow_addr(*addr);
                    let sv = self.shadow_value(*value);
                    self.push(
                        Op::Store {
                            addr: sa,
                            value: sv,
                            endian: Endian::Little,
                            order: Order::Plain,
                        },
                        None,
                    );
                }
                (v, false)
            }
            Op::Load { addr, endian, .. } | Op::IoLoad { addr, endian, .. } => {
                self.loads.push(i);
                let a = nv(self, addr);
                let v = self.push(
                    Op::Load {
                        addr: a,
                        endian: *endian,
                        order: Order::Plain,
                    },
                    inst.width.map(Width::bits),
                );
                (v, false)
            }
            op => {
                let s = any_sd(self, op);
                let m = op.map_values(&|v: &Value| self.nv[v.index()]);
                (self.push(m, inst.width.map(Width::bits)), s)
            }
        };
        self.nv.push(v);
        self.sd.push(sd);
    }

    fn load(&self, n: usize) -> Option<Value> {
        self.loads.get(n).map(|i| self.nv[*i])
    }
}

fn values_of(op: &Op) -> Vec<Value> {
    let out = std::cell::RefCell::new(Vec::new());
    op.map_values(&|v: &Value| {
        out.borrow_mut().push(*v);
        *v
    });
    out.into_inner()
}

/// The analysis block of the lifted `block` of `shape`.
pub(crate) fn rewrite(block: &Block, shape: &Shape) -> Block {
    let f = fold(block, shape.mode);
    let mut t = Tr {
        src: &f.insts,
        kb: known_bits(&f.insts),
        out: Vec::with_capacity(f.insts.len() * 2),
        nv: Vec::with_capacity(f.insts.len()),
        sd: Vec::with_capacity(f.insts.len()),
        wide: HashMap::new(),
        loads: Vec::new(),
    };
    let plp = shape.opcode == 0x28 && !shape.mode.e;
    let writes_mode = f
        .insts
        .iter()
        .any(|i| matches!(i.op, Op::Set(r, _) if MODE_REGS.contains(&r)));
    for (i, inst) in f.insts.iter().enumerate() {
        if plp && matches!(inst.op, Op::Set(r, _) if r == regs::FM || r == regs::FX) {
            let v = t.k(1, 0);
            t.nv.push(v);
            t.sd.push(false);
            continue;
        }
        t.inst(i);
    }
    let a24 = shape.pc & 0xFF_FFFF;
    let bank = (a24 >> 16) as u128;
    let custom = match shape.opcode {
        0x60 => t.load(0).zip(t.load(1)).map(|(lo, hi)| {
            let w = t.push(Op::Concat(hi, lo), Some(16));
            let e = t.push(Op::Extract(w, 16), Some(8));
            let c = t.push(Op::Concat(e, w), Some(24));
            t.addk(c, bank << 16 | 1)
        }),
        0x6B => match (t.load(0), t.load(1), t.load(2)) {
            (Some(lo), Some(hi), Some(bk)) => {
                let w = t.push(Op::Concat(hi, lo), Some(16));
                let c = t.push(Op::Concat(bk, w), Some(24));
                Some(t.addk(c, 1))
            }
            _ => None,
        },
        0x40 if !shape.mode.e => match (t.load(0), t.load(1), t.load(2)) {
            (Some(p), Some(lo), Some(hi)) => {
                let w = t.push(Op::Concat(lo, p), Some(16));
                Some(t.push(Op::Concat(hi, w), Some(24)))
            }
            _ => None,
        },
        0x28 if plp => t.loads.first().copied().map(|li| {
            let addr = match f.insts[li].op {
                Op::Load { addr, .. } | Op::IoLoad { addr, .. } => addr,
                _ => Value(0),
            };
            let sa = t.shadow_addr(addr);
            let sh = t.push(
                Op::Load {
                    addr: sa,
                    endian: Endian::Little,
                    order: Order::Plain,
                },
                Some(8),
            );
            let m = t.push(Op::Extract(sh, 1), Some(1));
            let x = t.push(Op::Extract(sh, 0), Some(1));
            t.push(Op::Set(regs::FM, m), None);
            t.push(Op::Set(regs::FX, x), None);
            let mx = t.push(Op::Extract(sh, 0), Some(2));
            let hi = t.k(2, 2);
            let nib = t.push(Op::Concat(hi, mx), Some(4));
            let after = t.k(
                24,
                u128::from((a24 as u32 & 0xFF_0000) | ((a24 as u32 + 1) & 0xFFFF)),
            );
            let c = t.push(Op::Concat(nib, after), Some(28));
            t.push(Op::Ext(ExtKind::Zero, c), Some(32))
        }),
        _ => None,
    };
    if !writes_mode {
        for (r, bit) in MODE_REGS
            .iter()
            .zip([shape.mode.e, shape.mode.m, shape.mode.x])
        {
            let v = t.k(1, u128::from(bit));
            t.push(Op::Set(*r, v), None);
        }
    }
    let next = match (custom, f.exit.next) {
        (Some(v), _) => Next::Dynamic(v),
        (None, Next::Const(n)) => Next::Const(n),
        (
            None,
            Next::Select {
                cond,
                taken,
                not_taken,
            },
        ) => Next::Select {
            cond: t.nv[cond.index()],
            taken,
            not_taken,
        },
        (None, Next::Dynamic(x)) => dynamic_exit(&f.insts, &t.nv, x),
    };
    let flow = match f.exit.flow {
        Flow::Call { .. } if matches!(shape.opcode, 0x20 | 0xFC) => Flow::Call {
            ret: TAG | ((a24 + 2) & 0xFFFF),
        },
        Flow::Call { .. } if shape.opcode == 0x22 => Flow::Call {
            ret: TAG | ((a24 & 0xFF_0000) | ((a24 + 3) & 0xFFFF)),
        },
        fl => fl,
    };
    Block {
        regs: f.regs,
        addr_width: f.addr_width,
        pc: shape.pc,
        len: f.len,
        insts: t.out,
        exit: Exit { next, flow },
        bank: f.bank,
    }
}

/// A computed exit: a constant, the address under a constant mode field
/// (the field dropped, so the target is a dispatch block), or as lifted.
fn dynamic_exit(src: &[Inst], nv: &[Value], x: Value) -> Next {
    match &src[x.index()].op {
        Op::Const(c) => Next::Const(c.get() as u64),
        Op::Bin(BinOp::Or, y, m) => match src[m.index()].op {
            Op::Const(c) if c.get() & 0xFF_FFFF == 0 => Next::Dynamic(nv[y.index()]),
            _ => Next::Dynamic(nv[x.index()]),
        },
        _ => Next::Dynamic(nv[x.index()]),
    }
}

/// The dispatch block at the 24-bit address `a`: the instruction there in
/// the mode `fe`, `fm` and `fx` hold.
pub(crate) fn dispatch(a: u32) -> Block {
    let mut t = Tr {
        src: &[],
        kb: Vec::new(),
        out: Vec::new(),
        nv: Vec::new(),
        sd: Vec::new(),
        wide: HashMap::new(),
        loads: Vec::new(),
    };
    let e = t.push(Op::Get(regs::FE), Some(1));
    let m = t.push(Op::Get(regs::FM), Some(1));
    let x = t.push(Op::Get(regs::FX), Some(1));
    let mx = t.push(Op::Concat(m, x), Some(2));
    let emx = t.push(Op::Concat(e, mx), Some(3));
    let one = t.k(1, 1);
    let nib = t.push(Op::Concat(one, emx), Some(4));
    let ad = t.k(24, u128::from(a & 0xFF_FFFF));
    let c = t.push(Op::Concat(nib, ad), Some(28));
    let z = t.push(Op::Ext(ExtKind::Zero, c), Some(32));
    Block {
        regs: regs::regs(),
        addr_width: Width::W32,
        pc: u64::from(a),
        len: 0,
        insts: t.out,
        exit: Exit {
            next: Next::Dynamic(z),
            flow: Flow::Jump,
        },
        bank: None,
    }
}
