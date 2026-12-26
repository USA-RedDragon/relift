//! One lifted block run on abstract values: each register, each word of
//! memory a path wrote and each word of its stack is a known constant, an
//! offset from the stack pointer the path started with, or unknown.
//!
//! The stack offset lets `PSHR R5` ... `PULR R7` return to a known address
//! when the stack pointer's own value is not known. A store through an
//! address that is not known forgets the words written at constant
//! addresses, but keeps the stack words, the page of each chapter and the
//! Intellicart banks: page flips and bank writes are taken only from stores
//! to known addresses, and programs are assumed not to overwrite their own
//! return addresses through computed pointers.

use std::collections::BTreeMap;

use relift_cpu_cp1610::regs;
use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{BinOp, Block, ExtKind, Next, Op, Width};

use relift_intv_formats::map::{BANKSW, PFE};

use crate::image::{Image, Select, bank_write, flip_write};

/// The first word of the ISR vector (low byte; the high byte follows).
pub const ISR_VECTOR: u16 = 0x0100;

/// A known value.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Val {
    /// A constant.
    K(u16),
    /// The stack pointer the path started with, plus an offset.
    S(i32),
    /// The address the interrupt returns to: any interruptible point.
    Resume,
}

/// The successor of a block that returns to the interrupted code.
pub const RESUME: u64 = 0x4_0000;

/// One path's state at an instruction.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct State {
    /// The register file's slots.
    pub regs: Vec<Option<Val>>,
    /// Words written at constant addresses.
    pub mem: BTreeMap<u16, Val>,
    /// Words written on the stack, by offset.
    pub stack: BTreeMap<i32, Val>,
    /// The page of each chapter and the Intellicart banks.
    pub sel: Select,
}

impl State {
    /// A root's state: the stack pointer is the path's own base, the pages
    /// as at reset, the rest unknown.
    #[must_use]
    pub fn root() -> State {
        let mut regs = vec![None; regs::DECLS.len()];
        regs[regs::R6.index()] = Some(Val::S(0));
        State {
            regs,
            mem: BTreeMap::new(),
            stack: BTreeMap::new(),
            sel: Select::reset(),
        }
    }

    /// The constant in `r`, if known.
    #[must_use]
    pub fn konst(&self, r: relift_ir::Reg) -> Option<u16> {
        match self.regs[r.index()] {
            Some(Val::K(k)) => Some(k),
            _ => None,
        }
    }

    /// The ISR address the vector holds, if both bytes are known.
    #[must_use]
    pub fn isr(&self) -> Option<u16> {
        match (self.mem.get(&ISR_VECTOR), self.mem.get(&(ISR_VECTOR + 1))) {
            (Some(Val::K(lo)), Some(Val::K(hi))) => Some((lo & 0xFF) | ((hi & 0xFF) << 8)),
            _ => None,
        }
    }

    /// What `self` and `o` both hold.
    #[must_use]
    pub fn join(&self, o: &State) -> State {
        let mut s = self.clone();
        for (a, b) in s.regs.iter_mut().zip(&o.regs) {
            if a != b {
                *a = None;
            }
        }
        s.mem.retain(|k, v| o.mem.get(k) == Some(v));
        s.stack.retain(|k, v| o.stack.get(k) == Some(v));
        s.sel = s.sel.join(&o.sel);
        s
    }
}

/// Something a block did that discovery reports.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Note {
    /// A write of a value not known to the flip address of a paged chapter.
    Flip(u8),
    /// A write of a value not known to the register of a bankswitched
    /// half-page.
    Switch(u8),
    /// A write to the ISR vector of a value not known.
    Isr,
    /// A write to the ISR vector.
    IsrWritten,
}

/// What running a block gave.
#[derive(Clone, Debug)]
pub struct Step {
    /// The state after the block.
    pub state: State,
    /// The successors the exit names, `None` for a target not known.
    pub next: Vec<Option<u64>>,
    /// What the block did that discovery reports.
    pub notes: Vec<Note>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum V {
    K(u128),
    S(i64),
    R,
}

fn sext(v: u128, w: Width) -> u128 {
    let bits = w.bits();
    if bits == 0 || bits >= 128 {
        return v;
    }
    let sign = 1u128 << (bits - 1);
    if v & sign != 0 { v | !w.mask() } else { v }
}

fn signed(c: u128, w: Width) -> i64 {
    let bits = w.bits().min(64);
    let c = c & w.mask();
    if bits > 0 && bits < 64 && c & (1u128 << (bits - 1)) != 0 {
        c as i64 - (1i64 << bits)
    } else {
        c as i64
    }
}

fn bin(op: BinOp, a: Option<V>, b: Option<V>, w: Width) -> Option<V> {
    match (a, b) {
        (Some(V::K(a)), Some(V::K(b))) => Some(V::K(eval_bin(op, a, b, w))),
        (Some(V::S(s)), Some(V::K(c))) | (Some(V::K(c)), Some(V::S(s))) if op == BinOp::Add => {
            Some(V::S(s + signed(c, w)))
        }
        (Some(V::S(s)), Some(V::K(c))) if op == BinOp::Sub => Some(V::S(s - signed(c, w))),
        (Some(V::S(x)), Some(V::S(y))) if op == BinOp::Sub => {
            Some(V::K((x - y) as u128 & w.mask()))
        }
        (Some(V::K(0)), _) | (_, Some(V::K(0))) if matches!(op, BinOp::And | BinOp::Mul) => {
            Some(V::K(0))
        }
        (Some(V::K(m)), _) | (_, Some(V::K(m))) if op == BinOp::Or && m & w.mask() == w.mask() => {
            Some(V::K(w.mask()))
        }
        _ => None,
    }
}

fn to_val(v: Option<V>, w: Width) -> Option<Val> {
    match v? {
        V::K(k) => Some(Val::K((k & w.mask()) as u16)),
        V::S(s) if w.bits() >= 16 => i32::try_from(s).ok().map(Val::S),
        V::S(_) => None,
        V::R if w.bits() >= 16 => Some(Val::Resume),
        V::R => None,
    }
}

fn of_val(v: Val, w: Width) -> V {
    match v {
        Val::K(k) => V::K(u128::from(k) & w.mask()),
        Val::S(s) => V::S(i64::from(s)),
        Val::Resume => V::R,
    }
}

struct Mem<'a> {
    img: &'a Image,
    st: State,
    notes: Vec<Note>,
}

impl Mem<'_> {
    fn load(&self, addr: Option<V>) -> Option<V> {
        match addr? {
            V::K(a) => {
                let a = (a & 0xFFFF) as u16;
                if let Some(v) = self.st.mem.get(&a) {
                    return Some(of_val(*v, Width::W16));
                }
                self.img
                    .fixed(a)
                    .then(|| self.img.word_at(a, &self.st.sel))
                    .flatten()
                    .map(|w| V::K(u128::from(w)))
            }
            V::S(s) => {
                let s = i32::try_from(s).ok()?;
                self.st.stack.get(&s).map(|v| of_val(*v, Width::W16))
            }
            V::R => None,
        }
    }

    fn store(&mut self, addr: Option<V>, value: Option<V>) {
        let v = to_val(value, Width::W16);
        match addr {
            Some(V::K(a)) => self.store_at((a & 0xFFFF) as u16, v),
            Some(V::S(s)) => match (i32::try_from(s), v) {
                (Ok(s), Some(v)) => {
                    self.st.stack.insert(s, v);
                }
                (Ok(s), None) => {
                    self.st.stack.remove(&s);
                }
                (Err(_), _) => self.st.stack.clear(),
            },
            Some(V::R) | None => self.st.mem.clear(),
        }
    }

    fn store_at(&mut self, a: u16, v: Option<Val>) {
        let layout = self.img.layout();
        let chap = (a >> 12) as u8;
        if a & 0x0FFF == 0x0FFF && self.img.chapter_flips(chap) {
            match v {
                Some(Val::K(k)) => {
                    if let Some((c, p)) = flip_write(a, k)
                        && layout.flip[usize::from(c) << 4 | usize::from(p)] & PFE != 0
                    {
                        self.st.sel.pages[usize::from(c)] = Some(p);
                    }
                }
                _ => {
                    self.st.sel.pages[usize::from(chap)] = None;
                    self.notes.push(Note::Flip(chap));
                }
            }
        }
        if let Some(r) = bank_write(a) {
            let half = (u16::from(r & 0xF) << 12) | (u16::from(r >> 4) << 11);
            if layout.perm[usize::from(half >> 8)] & BANKSW != 0 {
                match v {
                    Some(Val::K(k)) => self.st.sel.banks[usize::from(r)] = Some(k as u8),
                    _ => {
                        self.st.sel.banks[usize::from(r)] = None;
                        self.notes.push(Note::Switch(r));
                    }
                }
            }
        }
        if a == ISR_VECTOR || a == ISR_VECTOR + 1 {
            self.notes.push(Note::IsrWritten);
            if !matches!(v, Some(Val::K(_))) {
                self.notes.push(Note::Isr);
            }
        }
        if !self.img.writable(a) {
            return;
        }
        let v = match v {
            Some(Val::K(k)) if self.img.narrow(a) => Some(Val::K(k & 0xFF)),
            Some(Val::S(_)) if self.img.narrow(a) => None,
            v => v,
        };
        match v {
            Some(v) => {
                self.st.mem.insert(a, v);
            }
            None => {
                self.st.mem.remove(&a);
            }
        }
    }
}

/// Runs `block` on `st`.
#[must_use]
pub fn step(block: &Block, st: &State, img: &Image) -> Step {
    let mut vals: Vec<Option<V>> = Vec::with_capacity(block.insts.len());
    let mut writes: Vec<(usize, Option<V>)> = Vec::new();
    let mut m = Mem {
        img,
        st: st.clone(),
        notes: Vec::new(),
    };
    for inst in &block.insts {
        let width = inst.width.unwrap_or(Width::W1);
        let v = |x: relift_ir::Value| vals.get(x.index()).copied().flatten();
        let r = match &inst.op {
            Op::Const(c) => Some(V::K(c.get() & width.mask())),
            Op::Get(reg) => st.regs[reg.index()].map(|x| of_val(x, width)),
            Op::Set(reg, x) => {
                writes.push((reg.index(), v(*x)));
                None
            }
            Op::Un(op, a) => match v(*a) {
                Some(V::K(a)) => Some(V::K(eval_un(*op, a, width))),
                _ => None,
            },
            Op::Bin(op, a, b) => bin(*op, v(*a), v(*b), width),
            Op::Cmp(op, a, b) => match (v(*a), v(*b)) {
                (Some(V::K(x)), Some(V::K(y))) => {
                    let w = block.width_of(*a).unwrap_or(Width::W1);
                    Some(V::K(u128::from(eval_cmp(*op, x, y, w))))
                }
                _ => None,
            },
            Op::Select(c, a, b) => match v(*c) {
                Some(V::K(0)) => v(*b),
                Some(V::K(_)) => v(*a),
                _ if v(*a) == v(*b) => v(*a),
                _ => None,
            },
            Op::Ext(kind, a) => match v(*a) {
                Some(V::K(x)) => Some(V::K(match kind {
                    ExtKind::Zero => x,
                    ExtKind::Sign => {
                        sext(x, block.width_of(*a).unwrap_or(Width::W1)) & width.mask()
                    }
                })),
                s => s,
            },
            Op::Extract(a, lo) => match v(*a) {
                Some(V::K(x)) => Some(V::K((x >> lo) & width.mask())),
                Some(s @ (V::S(_) | V::R)) if *lo == 0 && width.bits() >= 16 => Some(s),
                _ => None,
            },
            Op::Concat(h, l) => match (v(*h), v(*l)) {
                (Some(V::K(h)), Some(V::K(lv))) => {
                    let lw = block.width_of(*l).unwrap_or(Width::W1).bits();
                    Some(V::K(((h << lw) | lv) & width.mask()))
                }
                _ => None,
            },
            Op::Load { addr, .. } | Op::IoLoad { addr, .. } | Op::LoadExclusive { addr, .. } => {
                m.load(v(*addr)).map(|x| match x {
                    V::K(k) => V::K(k & width.mask()),
                    s => s,
                })
            }
            Op::Store { addr, value, .. } | Op::IoStore { addr, value, .. } => {
                m.store(v(*addr), v(*value));
                None
            }
            _ => None,
        };
        vals.push(r);
    }
    let mut state = m.st;
    for (i, x) in writes {
        state.regs[i] = to_val(x, regs::DECLS[i].width);
    }
    let known = |x: relift_ir::Value| vals.get(x.index()).copied().flatten();
    let next = match block.exit.next {
        Next::Const(t) => vec![Some(t)],
        Next::Select {
            cond,
            taken,
            not_taken,
        } => match known(cond) {
            Some(V::K(0)) => vec![Some(not_taken)],
            Some(V::K(_)) => vec![Some(taken)],
            _ => vec![Some(taken), Some(not_taken)],
        },
        Next::Dynamic(x) => match known(x) {
            Some(V::K(t)) => vec![Some((t & 0xFFFF) as u64)],
            Some(V::R) => vec![Some(RESUME)],
            _ => vec![None],
        },
    };
    Step {
        state,
        next,
        notes: m.notes,
    }
}
