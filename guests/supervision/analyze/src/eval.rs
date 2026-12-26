//! One lifted block run on abstract values: each register, zero page and
//! stack page byte, the window's bank and IR value is a known constant or
//! unknown.

use relift_cpu_mos6502::regs;
use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{BinOp, Block, ExtKind, Next, Op, Width};

use std::collections::BTreeSet;

use crate::image::{Image, SYS};

/// The RAM bytes discovery follows: zero page and the stack page.
pub const RAM_LEN: usize = 0x200;

/// One path's state at an instruction.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct State {
    /// The register file's slots.
    pub regs: Vec<Option<u64>>,
    /// Zero page and the stack page.
    pub ram: Vec<Option<u8>>,
    /// The bank the window shows.
    pub bank: Option<u8>,
    /// Whether NMI is enabled (bit 0 of the system control register).
    pub nmi: Option<bool>,
    /// The interrupt handlers this path runs in: [`IN_IRQ`] and
    /// [`IN_NMI`].
    pub isr: u8,
}

/// [`State::isr`]: the path runs in the IRQ handler.
pub const IN_IRQ: u8 = 1;

/// [`State::isr`]: the path runs in the NMI handler.
pub const IN_NMI: u8 = 2;

/// The RAM addresses (below [`RAM_LEN`]) the interrupt handlers may store
/// to, which an interrupt taken at a sync point may change.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Handlers {
    /// What the IRQ handler may store to.
    pub irq: BTreeSet<u16>,
    /// What the NMI handler may store to.
    pub nmi: BTreeSet<u16>,
}

impl State {
    /// Everything unknown.
    #[must_use]
    pub fn unknown() -> State {
        State {
            regs: vec![None; regs::DECLS.len()],
            ram: vec![None; RAM_LEN],
            bank: None,
            nmi: None,
            isr: 0,
        }
    }

    /// The state at power-on: the system control register clear, so bank
    /// 0 in the window; the registers and RAM not known.
    #[must_use]
    pub fn reset() -> State {
        let mut s = State::unknown();
        s.bank = Some(0);
        s.nmi = Some(false);
        s
    }

    /// What `self` and `o` both hold.
    #[must_use]
    pub fn join(&self, o: &State) -> State {
        let mut s = self.clone();
        for (a, b) in s.regs.iter_mut().zip(&o.regs) {
            if *a != *b {
                *a = None;
            }
        }
        for (a, b) in s.ram.iter_mut().zip(&o.ram) {
            if *a != *b {
                *a = None;
            }
        }
        if s.bank != o.bank {
            s.bank = None;
        }
        if s.nmi != o.nmi {
            s.nmi = None;
        }
        s.isr |= o.isr;
        s
    }
}

/// What running a block gave.
#[derive(Clone, Debug)]
pub struct Step {
    /// The state after the block.
    pub state: State,
    /// The successors the exit names, `None` for a target not known.
    pub next: Vec<Option<u64>>,
    /// The RAM addresses (below [`RAM_LEN`]) the block may store to.
    pub stores: BTreeSet<u16>,
}

fn sext(v: u128, w: Width) -> u128 {
    let bits = w.bits();
    if bits == 0 || bits >= 128 {
        return v;
    }
    let sign = 1u128 << (bits - 1);
    if v & sign != 0 { v | !w.mask() } else { v }
}

fn v_at(vals: &[Option<u128>], x: relift_ir::Value) -> Option<u128> {
    vals.get(x.index()).copied().flatten()
}

fn span_of(
    block: &Block,
    spans: &[Option<(u128, u128)>],
    x: relift_ir::Value,
) -> Option<(u128, u128)> {
    if let Some(s) = spans.get(x.index()).copied().flatten() {
        return Some(s);
    }
    block
        .width_of(x)
        .filter(|w| w.bits() <= 16)
        .map(|w| (0, w.mask()))
}

fn addr16(a: u128) -> Option<u16> {
    u16::try_from(a).ok()
}

/// Runs `block` on `st`. At a sync point an enabled interrupt may run its
/// handler, so the RAM `handlers` say it may store to is forgotten there.
#[must_use]
pub fn step(block: &Block, st: &State, img: &Image, handlers: &Handlers) -> Step {
    let mut vals: Vec<Option<u128>> = Vec::with_capacity(block.insts.len());
    let mut spans: Vec<Option<(u128, u128)>> = Vec::with_capacity(block.insts.len());
    let mut regs_now = st.regs.clone();
    let mut ram = st.ram.clone();
    let mut bank = st.bank;
    let mut nmi = st.nmi;
    let mut stores = BTreeSet::new();
    for inst in &block.insts {
        let width = inst.width.unwrap_or(Width::W1);
        let v = |x: relift_ir::Value| vals.get(x.index()).copied().flatten();
        let r = match &inst.op {
            Op::Const(c) => Some(c.get() & width.mask()),
            Op::Get(reg) => regs_now[reg.index()].map(|x| u128::from(x) & width.mask()),
            Op::Set(reg, x) => {
                let i = reg.index();
                regs_now[i] = v(*x).map(|x| (x & regs::DECLS[i].width.mask()) as u64);
                None
            }
            Op::Un(op, a) => v(*a).map(|a| eval_un(*op, a, width)),
            Op::Bin(op, a, b) => match (v(*a), v(*b)) {
                (Some(a), Some(b)) => Some(eval_bin(*op, a, b, width)),
                (Some(0), None) | (None, Some(0)) if matches!(op, BinOp::And | BinOp::Mul) => {
                    Some(0)
                }
                (Some(m), None) | (None, Some(m))
                    if *op == BinOp::Or && m & width.mask() == width.mask() =>
                {
                    Some(width.mask())
                }
                _ => None,
            },
            Op::Cmp(op, a, b) => match (v(*a), v(*b)) {
                (Some(x), Some(y)) => {
                    let w = block.width_of(*a).unwrap_or(Width::W1);
                    Some(u128::from(eval_cmp(*op, x, y, w)))
                }
                _ => None,
            },
            Op::Select(c, a, b) => match v(*c) {
                Some(0) => v(*b),
                Some(_) => v(*a),
                None if v(*a) == v(*b) => v(*a),
                None => None,
            },
            Op::Ext(kind, a) => v(*a).map(|x| match kind {
                ExtKind::Zero => x,
                ExtKind::Sign => sext(x, block.width_of(*a).unwrap_or(Width::W1)) & width.mask(),
            }),
            Op::Extract(a, lo) => v(*a).map(|x| (x >> lo) & width.mask()),
            Op::Concat(h, l) => match (v(*h), v(*l)) {
                (Some(h), Some(lv)) => {
                    let lw = block.width_of(*l).unwrap_or(Width::W1).bits();
                    Some(((h << lw) | lv) & width.mask())
                }
                _ => None,
            },
            Op::Load { addr, .. } | Op::IoLoad { addr, .. } | Op::LoadExclusive { addr, .. } => {
                match v(*addr).and_then(addr16) {
                    Some(a) if width.bits() == 8 => {
                        if usize::from(a) < RAM_LEN {
                            ram[usize::from(a)].map(u128::from)
                        } else {
                            img.byte(a, bank).map(u128::from)
                        }
                    }
                    _ => None,
                }
            }
            Op::Sync => {
                let mut forget = |set: &BTreeSet<u16>| {
                    for a in set {
                        if let Some(b) = ram.get_mut(usize::from(*a)) {
                            *b = None;
                        }
                    }
                };
                if regs_now[regs::FI.index()] != Some(1) {
                    forget(&handlers.irq);
                }
                if nmi != Some(false) {
                    forget(&handlers.nmi);
                }
                None
            }
            Op::Store { addr, value, .. } | Op::IoStore { addr, value, .. } => {
                match v(*addr).and_then(addr16) {
                    Some(a) if usize::from(a) < RAM_LEN => {
                        ram[usize::from(a)] = v(*value).map(|x| x as u8);
                        stores.insert(a);
                    }
                    Some(SYS) => {
                        bank = v(*value).map(|x| img.bank_of(x as u8));
                        nmi = v(*value).map(|x| x & 1 != 0);
                    }
                    Some(_) => {}
                    None => {
                        let (lo, hi) = span_of(block, &spans, *addr).unwrap_or((0, 0xFFFF));
                        for (i, b) in ram.iter_mut().enumerate() {
                            if (lo..=hi).contains(&(i as u128)) {
                                *b = None;
                                stores.insert(i as u16);
                            }
                        }
                        if (lo..=hi).contains(&u128::from(SYS)) {
                            bank = None;
                            nmi = None;
                        }
                    }
                }
                None
            }
            _ => None,
        };
        let span = match (&inst.op, r) {
            (_, Some(x)) => Some((x, x)),
            (Op::Bin(BinOp::Or | BinOp::Add, a, b), None) => {
                match (span_of(block, &spans, *a), span_of(block, &spans, *b)) {
                    (Some((al, ah)), Some((bl, bh))) => {
                        let (lo, hi) = (al + bl, ah + bh);
                        let disjoint = matches!(&inst.op, Op::Bin(BinOp::Or, ..))
                            && (al == ah && al & bh == 0 || bl == bh && bl & ah == 0);
                        let add = matches!(&inst.op, Op::Bin(BinOp::Add, ..));
                        (hi <= width.mask() && (add || disjoint)).then_some((lo, hi))
                    }
                    _ => None,
                }
            }
            (Op::Ext(ExtKind::Zero, a), None) => span_of(block, &spans, *a),
            (Op::Concat(h, l), None) => match (v_at(&vals, *h), block.width_of(*l)) {
                (Some(h), Some(lw)) => {
                    let base = h << lw.bits();
                    Some((base, base | lw.mask()))
                }
                _ => None,
            },
            _ => None,
        };
        vals.push(r);
        spans.push(span);
    }
    let state = State {
        regs: regs_now,
        ram,
        bank,
        nmi,
        isr: st.isr,
    };
    let next = match block.exit.next {
        Next::Const(t) => vec![Some(t)],
        Next::Select {
            cond,
            taken,
            not_taken,
        } => match vals.get(cond.index()).copied().flatten() {
            Some(0) => vec![Some(not_taken)],
            Some(_) => vec![Some(taken)],
            None => vec![Some(taken), Some(not_taken)],
        },
        Next::Dynamic(x) => vec![vals.get(x.index()).copied().flatten().map(|t| t as u64)],
    };
    Step {
        state,
        next,
        stores,
    }
}
