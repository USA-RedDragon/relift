//! One lifted block run on abstract values: registers, the bytes this path
//! wrote, and what every path ever stored to RAM.

use std::collections::{BTreeMap, HashMap};
use std::rc::Rc;

use relift_cpu_s1c88::regs;
use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{
    AddrClass, BinOp, Block, ExtKind, Flow, IoKind, IoMap, Next, Op, Reg, UnOp, Width,
};

use crate::image::{Byte, Image};
use crate::val::Abs;

/// The stack an interrupt handler root starts with: an address in the
/// BIOS area of page 0, which no code stores to, so its bytes are this
/// path's own.
pub const ROOT_STACK: u32 = 0x0C00;
const ROOT_STACK_LO: u32 = 0x0800;
const ROOT_STACK_HI: u32 = 0x1000;

const ADDRS_MAX: usize = 16;

/// A return address the path pushed, and the stack pointer after the push.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Frame {
    /// The block address the call returns to.
    pub ret: u32,
    /// The stack pointer after the call pushed CB and `ret`, when known.
    pub sp: Option<u32>,
}

/// One path's state at an instruction.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct State {
    /// The register file's slots.
    pub regs: Vec<Abs>,
    /// The bytes of RAM and the root stack this path wrote.
    pub mem: Rc<BTreeMap<u32, Abs>>,
    /// The calls this path made that have not returned.
    pub frames: Vec<Frame>,
    /// The block address (with [`relift_cpu_s1c88::HALF`] for a taken
    /// continuation).
    pub pc: u64,
    /// Calls were dropped from the bottom of `frames`.
    pub cut: bool,
    /// The path runs in an interrupt handler.
    pub irq: bool,
}

/// What merges states: the address and the calls they sit in.
pub type Key = (u64, Vec<u32>);

/// The most calls a path keeps.
pub const FRAMES_MAX: usize = 10;

impl State {
    /// Every register unknown but the stack pointer, at `pc`.
    #[must_use]
    pub fn unknown(pc: u64, sp: u32) -> State {
        let mut regs = vec![Abs::T; regs::DECLS.len()];
        regs[regs::SP.index()] = Abs::K(u64::from(sp & 0xFFFF));
        State {
            regs,
            mem: Rc::new(BTreeMap::new()),
            frames: Vec::new(),
            pc,
            cut: false,
            irq: false,
        }
    }

    /// The register `r`.
    #[must_use]
    pub fn reg(&self, r: Reg) -> &Abs {
        &self.regs[r.index()]
    }

    /// The stack pointer, when known.
    #[must_use]
    pub fn sp(&self) -> Option<u32> {
        self.reg(regs::SP).k().map(|v| v as u32)
    }

    /// The merge key.
    #[must_use]
    pub fn key(&self) -> Key {
        (self.pc, self.frames.iter().map(|f| f.ret).collect())
    }

    /// The join of both, with every value that differs reduced to its
    /// common known bits, so that a loop's states stop growing.
    #[must_use]
    pub fn widen(&self, o: &State) -> State {
        let mut j = self.join(o);
        let wide = |a: &Abs, b: &Abs, n: &Abs| {
            if a == b {
                n.clone()
            } else {
                let (m, v) = n.known();
                Abs::bits(m, v)
            }
        };
        for (i, r) in j.regs.iter_mut().enumerate() {
            *r = wide(&self.regs[i], &o.regs[i], r);
        }
        let mem = Rc::make_mut(&mut j.mem);
        for (a, v) in mem.iter_mut() {
            if let (Some(x), Some(y)) = (self.mem.get(a), o.mem.get(a)) {
                *v = wide(x, y, v);
            }
        }
        j
    }

    /// The least state holding both (same key).
    #[must_use]
    pub fn join(&self, o: &State) -> State {
        let regs = self
            .regs
            .iter()
            .zip(&o.regs)
            .map(|(a, b)| a.join(b))
            .collect();
        let mem = self
            .mem
            .iter()
            .filter_map(|(a, v)| o.mem.get(a).map(|w| (*a, v.join(w))))
            .collect();
        let frames = self
            .frames
            .iter()
            .zip(&o.frames)
            .map(|(a, b)| Frame {
                ret: a.ret,
                sp: if a.sp == b.sp { a.sp } else { None },
            })
            .collect();
        State {
            regs,
            mem: Rc::new(mem),
            frames,
            pc: self.pc,
            cut: self.cut || o.cut,
            irq: self.irq || o.irq,
        }
    }
}

/// What paths stored to each byte of RAM: all of them, and those of
/// interrupt handlers, which a path's own value of a byte does not hide.
#[derive(Clone, Debug, Default)]
pub struct Facts {
    /// Every store.
    pub all: HashMap<u32, Abs>,
    /// The stores of interrupt handlers.
    pub irq: HashMap<u32, Abs>,
}

/// How a block ended.
#[derive(Clone, Debug)]
pub enum Exit {
    /// At this address.
    To(u64),
    /// At one of two addresses, the condition unknown.
    Select {
        /// When the condition holds.
        taken: u64,
        /// When it does not.
        not_taken: u64,
    },
    /// At a computed address.
    Dyn(Abs),
}

/// A block's effects.
#[derive(Clone, Debug)]
pub struct Done {
    /// The state at the exit.
    pub state: State,
    /// Where it goes.
    pub exit: Exit,
    /// The kind of transfer.
    pub flow: Flow,
    /// RAM bytes read from the facts.
    pub reads: Vec<u32>,
    /// RAM bytes stored and their values.
    pub stores: Vec<(u32, Abs)>,
    /// Whether the block wrote a flag.
    pub wrote_flags: bool,
}

fn in_stack(a: u32) -> bool {
    (ROOT_STACK_LO..ROOT_STACK_HI).contains(&a)
}

fn width_of(b: &Block, v: relift_ir::Value) -> Width {
    b.width_of(v).unwrap_or(Width::W1)
}

fn mask(w: Width) -> u64 {
    if w.bits() >= 64 {
        u64::MAX
    } else {
        (1u64 << w.bits()) - 1
    }
}

/// The byte at bus address `a` as this path sees it.
#[must_use]
pub fn read_byte(img: &Image<'_>, facts: &Facts, st: &State, a: u32, reads: &mut Vec<u32>) -> Abs {
    byte_in(img, facts, &st.mem, a, reads)
}

fn byte_in(
    img: &Image<'_>,
    facts: &Facts,
    mem: &BTreeMap<u32, Abs>,
    a: u32,
    reads: &mut Vec<u32>,
) -> Abs {
    let a = a & 0xFF_FFFF;
    if let Some(v) = mem.get(&a) {
        if Image::in_ram(a)
            && let Some(i) = facts.irq.get(&a)
        {
            reads.push(a);
            return v.join(i);
        }
        return v.clone();
    }
    if in_stack(a) {
        return Abs::T;
    }
    match img.locate(a) {
        Byte::Cart(v) => Abs::K(u64::from(v)),
        Byte::Bios => {
            let (m, b) = Image::bios_bits(a);
            Abs::bits(!0xFF | m, b)
        }
        Byte::Ram => {
            reads.push(a);
            facts.all.get(&a).cloned().unwrap_or(Abs::T)
        }
        Byte::Device => Abs::T,
    }
}

fn read(
    img: &Image<'_>,
    facts: &Facts,
    mem: &BTreeMap<u32, Abs>,
    addr: &Abs,
    n: u32,
    device: bool,
    reads: &mut Vec<u32>,
) -> Abs {
    if device {
        return Abs::T;
    }
    if let Some(addrs) = addr.small_range(0x1000)
        && addrs
            .iter()
            .all(|a| (0..n).all(|i| img.fixed(*a as u32 + i).is_some()))
    {
        return Abs::of(addrs.iter().map(|a| {
            (0..n).rev().fold(0u64, |v, i| {
                (v << 8) | u64::from(img.fixed(*a as u32 + i).unwrap_or(0))
            })
        }));
    }
    let Some(addrs) = addr.elems().filter(|a| a.len() <= ADDRS_MAX) else {
        return Abs::T;
    };
    let mut out: Option<Abs> = None;
    for a in addrs {
        let mut v = Abs::K(0);
        for i in (0..n).rev() {
            let b = byte_in(img, facts, mem, a as u32 + i, reads).masked(0xFF);
            v = match (v.elems(), b.elems()) {
                (Some(_), Some(_)) => v.map2(&b, |hi, lo| (hi << 8) | lo),
                _ => v.shl(8).or(&b),
            };
        }
        out = Some(match out {
            None => v,
            Some(o) => o.join(&v),
        });
    }
    out.unwrap_or(Abs::T)
}

const PATH_BYTES: usize = 1024;

struct Writer<'s> {
    mem: Rc<BTreeMap<u32, Abs>>,
    stores: &'s mut Vec<(u32, Abs)>,
}

impl Writer<'_> {
    fn keep(&mut self, a: u32, v: Abs) {
        let m = Rc::make_mut(&mut self.mem);
        if m.len() < PATH_BYTES || m.contains_key(&a) || in_stack(a) {
            m.insert(a, v);
        } else {
            m.remove(&a);
        }
    }

    fn put(&mut self, a: u32, v: Abs, strong: bool, prior: Abs) {
        let a = a & 0xFF_FFFF;
        let v = if strong { v } else { prior.join(&v) };
        if Image::in_ram(a) {
            self.stores.push((a, v.clone()));
            self.keep(a, v);
        } else if in_stack(a) {
            self.keep(a, v);
        }
    }
}

/// Value numbers of a block's values: two values with the same number are
/// equal whatever the registers hold (reads of a register with no write
/// between them, and the same extensions and extracts of equal values).
#[derive(Default)]
struct Numbering {
    ids: Vec<usize>,
    seen: HashMap<(u8, usize, usize, u32), usize>,
}

impl Numbering {
    fn add(&mut self, op: &Op, width: Width) {
        let n = self.ids.len();
        let id = |v: relift_ir::Value| self.ids[v.index()];
        let key = match op {
            Op::Get(r) => Some((0, r.index(), 0, width.bits())),
            Op::Const(c) => Some((5, c.get() as usize, (c.get() >> 64) as usize, width.bits())),
            Op::Ext(ExtKind::Zero, a) => Some((1, id(*a), 0, width.bits())),
            Op::Ext(ExtKind::Sign, a) => Some((2, id(*a), 0, width.bits())),
            Op::Extract(a, lo) => Some((3, id(*a), usize::from(*lo), width.bits())),
            Op::Concat(h, l) => Some((4, id(*h), id(*l), width.bits())),
            _ => None,
        };
        if let Op::Set(r, _) = op {
            self.seen.retain(|k, _| !(k.0 == 0 && k.1 == r.index()));
        }
        let v = match key {
            Some(k) => *self.seen.entry(k).or_insert(n),
            None => n,
        };
        self.ids.push(v);
    }

    fn same(&self, a: relift_ir::Value, b: relift_ir::Value) -> bool {
        self.ids[a.index()] == self.ids[b.index()]
    }
}

/// Runs `b` on `st`.
#[must_use]
pub fn run(img: &Image<'_>, facts: &Facts, map: &IoMap, b: &Block, st: &State) -> Done {
    let mut vals: Vec<Abs> = Vec::with_capacity(b.insts.len());
    let mut writes: Vec<(usize, Abs)> = Vec::new();
    let mut reads = Vec::new();
    let mut stores = Vec::new();
    let mut wrote_flags = false;
    let mut w = Writer {
        mem: st.mem.clone(),
        stores: &mut stores,
    };
    let mut num = Numbering::default();
    for inst in &b.insts {
        let width = inst.width.unwrap_or(Width::W1);
        let m = mask(width);
        num.add(&inst.op, width);
        let v = |x: relift_ir::Value| vals[x.index()].clone();
        let same = |x: relift_ir::Value, y: relift_ir::Value| num.same(x, y);
        let wide = width.bits() > 64
            && !matches!(
                inst.op,
                Op::Const(_) | Op::Ext(ExtKind::Zero, _) | Op::Extract(..)
            );
        let r = if wide {
            Abs::T
        } else {
            match &inst.op {
                Op::Const(c) => {
                    let k = c.get();
                    if k > u128::from(u64::MAX) {
                        Abs::T
                    } else {
                        Abs::K(k as u64 & m)
                    }
                }
                Op::Get(reg) => st.regs[reg.index()].masked(m),
                Op::Set(reg, x) => {
                    if (regs::FZ.index()..=regs::FN.index()).contains(&reg.index()) {
                        wrote_flags = true;
                    }
                    writes.push((reg.index(), v(*x)));
                    Abs::K(0)
                }
                Op::Bin(BinOp::Add, a, c) if same(*a, *c) && v(*a).elems().is_some() => {
                    v(*a).map(|x| x.wrapping_add(x) & m)
                }
                Op::Bin(BinOp::Sub | BinOp::Xor, a, c) if same(*a, *c) => Abs::K(0),
                Op::Bin(BinOp::And | BinOp::Or, a, c) if same(*a, *c) => v(*a).masked(m),
                Op::Un(UnOp::Not, a) => v(*a).xor(&Abs::K(u64::MAX)).masked(m),
                Op::Un(op, a) => v(*a).map(|x| eval_un(*op, u128::from(x), width) as u64),
                Op::Bin(BinOp::And, a, c) => v(*a).and(&v(*c)).masked(m),
                Op::Bin(BinOp::Or, a, c) => v(*a).or(&v(*c)).masked(m),
                Op::Bin(BinOp::Xor, a, c) => v(*a).xor(&v(*c)).masked(m),
                Op::Bin(op @ (BinOp::Shl | BinOp::LShr), a, c)
                    if v(*a).elems().is_none() && v(*c).k().is_some() =>
                {
                    let n = v(*c).k().unwrap_or(0);
                    if n >= u64::from(width.bits()) {
                        Abs::K(0)
                    } else if *op == BinOp::Shl {
                        v(*a).shl(n as u32).masked(m)
                    } else {
                        v(*a).masked(m).shr(n as u32)
                    }
                }
                Op::Bin(BinOp::Add, a, c) => v(*a).add(&v(*c), m),
                Op::Bin(BinOp::Sub, a, c) => v(*a).sub(&v(*c), m),
                Op::Bin(op, a, c) => v(*a).map2(&v(*c), |x, y| {
                    eval_bin(*op, u128::from(x), u128::from(y), width) as u64
                }),
                Op::Cmp(op, a, c) => {
                    let aw = width_of(b, *a);
                    v(*a).map2(&v(*c), |x, y| {
                        u64::from(eval_cmp(*op, u128::from(x), u128::from(y), aw))
                    })
                }
                Op::Select(c, a, e) => match v(*c) {
                    Abs::K(0) => v(*e),
                    Abs::K(_) => v(*a),
                    _ => v(*a).join(&v(*e)),
                },
                Op::Ext(kind, a) => {
                    let aw = width_of(b, *a);
                    match kind {
                        ExtKind::Zero => v(*a).masked(mask(aw)),
                        ExtKind::Sign => v(*a).sext(mask(aw), m),
                    }
                }
                Op::Extract(a, lo) => v(*a).shr(u32::from(*lo)).masked(m),
                Op::Concat(h, l) => {
                    let lw = width_of(b, *l).bits();
                    v(*h)
                        .masked(mask(width_of(b, *h)))
                        .shl(lw)
                        .or(&v(*l).masked(mask(width_of(b, *l))))
                        .masked(m)
                }
                Op::Load { addr, .. } => read(
                    img,
                    facts,
                    &w.mem,
                    &v(*addr),
                    width.bits() / 8,
                    false,
                    &mut reads,
                ),
                Op::IoLoad { addr, kind, .. } => {
                    let n = width.bits() / 8;
                    let av = v(*addr);
                    let (lo, len) = av.range(0xFF_FFFF);
                    let device = *kind == IoKind::Device
                        || match av.elems() {
                            Some(e) => e.iter().any(|a| {
                                map.classify(*a, n, false, b.addr_width) == AddrClass::Device
                            }),
                            None => {
                                lo + len > 0xFF_FFFF
                                    || map.classify(lo, n, false, b.addr_width) == AddrClass::Device
                                    || map.classify(lo + len, n, false, b.addr_width)
                                        == AddrClass::Device
                            }
                        };
                    read(img, facts, &w.mem, &av, n, device, &mut reads)
                }
                Op::Store { addr, value, .. } | Op::IoStore { addr, value, .. } => {
                    let n = width_of(b, *value).bits() / 8;
                    let val = v(*value);
                    if let Some(addrs) = v(*addr).elems().filter(|a| a.len() <= ADDRS_MAX) {
                        let strong = addrs.len() == 1;
                        for a in addrs {
                            for i in 0..n {
                                let at = a as u32 + i;
                                let byte = val.shr(8 * i).masked(0xFF);
                                let prior = if strong {
                                    Abs::T
                                } else {
                                    byte_in(img, facts, &w.mem, at, &mut reads)
                                };
                                w.put(at, byte, strong, prior);
                            }
                        }
                    }
                    Abs::K(0)
                }
                Op::Tick(_)
                | Op::TickIf(..)
                | Op::Sync
                | Op::Fence(_)
                | Op::ClearExclusive
                | Op::Guard(..) => Abs::K(0),
                _ => Abs::T,
            }
        };
        vals.push(r);
    }
    let mut state = st.clone();
    for (i, x) in writes {
        let wm = mask(regs::DECLS[i].width);
        state.regs[i] = x.masked(wm);
    }
    state.mem = w.mem.clone();
    let exit = match b.exit.next {
        Next::Const(t) => Exit::To(t),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => match vals[cond.index()] {
            Abs::K(0) => Exit::To(not_taken),
            Abs::K(_) => Exit::To(taken),
            _ => Exit::Select { taken, not_taken },
        },
        Next::Dynamic(x) => match &vals[x.index()] {
            Abs::K(t) => Exit::To(*t),
            o => Exit::Dyn(o.clone()),
        },
    };
    Done {
        state,
        exit,
        flow: b.exit.flow,
        reads,
        stores,
        wrote_flags,
    }
}

/// [`run`], once for each value of a register that holds a small set when
/// the block reads two bytes or more, so that the bytes of a word read
/// from a table stay those of one entry; the runs' states are joined.
#[must_use]
pub fn run_split(img: &Image<'_>, facts: &Facts, map: &IoMap, b: &Block, st: &State) -> Done {
    let loads = b
        .insts
        .iter()
        .filter(|i| matches!(i.op, Op::IoLoad { .. } | Op::Load { .. }))
        .count();
    let split = (loads >= 2)
        .then(|| {
            b.insts.iter().find_map(|i| match i.op {
                Op::Get(r) => match st.reg(r) {
                    Abs::S(e) if e.len() <= ADDRS_MAX => Some((r, e.clone())),
                    _ => None,
                },
                _ => None,
            })
        })
        .flatten();
    let Some((r, elems)) = split else {
        return run(img, facts, map, b, st);
    };
    let mut done: Option<Done> = None;
    let mut targets = Vec::new();
    for e in elems.iter() {
        let mut s = st.clone();
        s.regs[r.index()] = Abs::K(*e);
        let d = run(img, facts, map, b, &s);
        match &d.exit {
            Exit::To(t) => targets.push(*t),
            Exit::Dyn(Abs::S(ts)) => targets.extend(ts.iter().copied()),
            _ => return run(img, facts, map, b, st),
        }
        done = Some(match done {
            None => d,
            Some(mut acc) => {
                acc.state = acc.state.join(&d.state);
                acc.reads.extend(d.reads);
                acc.stores.extend(d.stores);
                acc.wrote_flags |= d.wrote_flags;
                acc
            }
        });
    }
    let Some(mut d) = done else {
        return run(img, facts, map, b, st);
    };
    d.exit = match Abs::of(targets) {
        Abs::K(t) => Exit::To(t),
        t => Exit::Dyn(t),
    };
    d
}

/// The registers `b` reads with `Get`, and the narrowest width it extracts
/// from bit 0 of each.
#[must_use]
pub fn leaves(b: &Block) -> Vec<(Reg, Width)> {
    let mut out: Vec<(Reg, Width)> = Vec::new();
    for (i, inst) in b.insts.iter().enumerate() {
        let Op::Get(r) = inst.op else {
            continue;
        };
        let mut w = inst.width.unwrap_or(Width::W16);
        for user in &b.insts[i + 1..] {
            if let (Op::Extract(x, 0), Some(uw)) = (&user.op, user.width)
                && x.index() == i
                && uw.bits() < w.bits()
            {
                w = uw;
            }
        }
        if w.bits() > 1 && !out.iter().any(|(o, _)| *o == r) {
            out.push((r, w));
        }
    }
    out
}

/// The constants `b` holds.
#[must_use]
pub fn constants(b: &Block) -> Vec<u64> {
    b.insts
        .iter()
        .filter_map(|i| match &i.op {
            Op::Const(c) if c.get() <= u128::from(u64::MAX) => Some(c.get() as u64),
            _ => None,
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn lifted(bytes: &[u8], pc: u64) -> Block {
        relift_cpu_s1c88::lift_bytes(bytes, pc, &crate::options())
            .expect("lifts")
            .block
    }

    #[test]
    fn a_register_added_to_itself_doubles_each_value() {
        let rom = vec![0u8; 0x1_0000];
        let img = Image::new(&rom);
        let mut st = State::unknown(0x2200, 0x2000);
        st.regs[regs::BA.index()] = Abs::of([0, 1, 2]);
        st.regs[regs::FD.index()] = Abs::K(0);
        st.regs[regs::FU.index()] = Abs::K(0);
        let d = run(
            &img,
            &Facts::default(),
            &crate::io_map(),
            &lifted(&[0xCF, 0x00], 0x2200),
            &st,
        );
        assert_eq!(d.state.reg(regs::BA), &Abs::of([0, 2, 4]));
    }

    #[test]
    fn a_word_read_through_a_set_keeps_the_bytes_of_each_entry() {
        let mut rom = vec![0u8; 0x1_0000];
        rom[0x2400..0x2404].copy_from_slice(&[0x00, 0x25, 0x10, 0x26]);
        let img = Image::new(&rom);
        let mut st = State::unknown(0x2200, 0x2000);
        st.regs[regs::HL.index()] = Abs::of([0x2400, 0x2402]);
        st.regs[regs::EP.index()] = Abs::K(0);
        let b = lifted(&[0xCF, 0xC1], 0x2200);
        let d = run_split(&img, &Facts::default(), &crate::io_map(), &b, &st);
        assert_eq!(d.state.reg(regs::HL), &Abs::of([0x2500, 0x2610]));
        let joined = run(&img, &Facts::default(), &crate::io_map(), &b, &st);
        assert_eq!(joined.state.reg(regs::HL).count(), Some(4));
    }
}
