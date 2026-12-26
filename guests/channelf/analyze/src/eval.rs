//! One lifted block run on abstract values: each register, scratchpad byte,
//! the multicart's bank register and IR value is a known constant or
//! unknown.

use std::collections::BTreeSet;

use relift_cpu_f8::regs;
use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{BinOp, Block, ExtKind, Next, Op, Width};

use relift_channelf_formats::Board;

use crate::image::{BANK_REGISTER, Image};

/// The scratchpad bytes.
pub const SCRATCH_LEN: usize = 64;

/// One path's state at an instruction.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct State {
    /// The register file's slots.
    pub regs: Vec<Option<u64>>,
    /// The scratchpad.
    pub scratch: [Option<u8>; SCRATCH_LEN],
    /// The multicart's bank register (bits 0-5).
    pub bank: Option<u8>,
    /// Whether the path rests on an assumed bank, so its bytes may not be
    /// code.
    pub guess: bool,
    /// Whether the path runs in an interrupt handler.
    pub isr: bool,
}

/// The scratchpad bytes the interrupt handlers may store to, which an
/// interrupt taken at a sync point may change.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Handlers {
    /// What the handlers may store to.
    pub scratch: BTreeSet<u8>,
}

impl State {
    /// Every register and scratchpad byte unknown.
    #[must_use]
    pub fn unknown() -> State {
        State {
            regs: vec![None; regs::DECLS.len()],
            scratch: [None; SCRATCH_LEN],
            bank: None,
            guess: false,
            isr: false,
        }
    }

    /// The state at power on: everything unknown but the bank register,
    /// which is 0.
    #[must_use]
    pub fn reset() -> State {
        State {
            bank: Some(0),
            ..State::unknown()
        }
    }

    /// What `self` and `o` both hold.
    #[must_use]
    pub fn join(&self, o: &State) -> State {
        let j = |a: Option<u64>, b: Option<u64>| if a == b { a } else { None };
        let mut s = self.clone();
        for (a, b) in s.regs.iter_mut().zip(&o.regs) {
            *a = j(*a, *b);
        }
        for (a, b) in s.scratch.iter_mut().zip(&o.scratch) {
            if *a != *b {
                *a = None;
            }
        }
        if s.bank != o.bank {
            s.bank = None;
        }
        s.guess = self.guess && o.guess;
        s.isr |= o.isr;
        s
    }
}

/// A port write with a known port.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PortOut {
    /// The port.
    pub port: u8,
    /// The byte, when known.
    pub value: Option<u8>,
}

/// What running a block gave.
#[derive(Clone, Debug)]
pub struct Step {
    /// The state after the block.
    pub state: State,
    /// The successors the exit names, `None` for a target not known.
    pub next: Vec<Option<u64>>,
    /// The port writes with a known port.
    pub outs: Vec<PortOut>,
    /// Whether the block may write the multicart's bank register.
    pub banked: bool,
    /// The scratchpad bytes the block may store to.
    pub stores: BTreeSet<u8>,
}

fn sext(v: u128, w: Width) -> u128 {
    let bits = w.bits();
    if bits == 0 || bits >= 128 {
        return v;
    }
    let sign = 1u128 << (bits - 1);
    if v & sign != 0 { v | !w.mask() } else { v }
}

fn scratch_of(addr: u128) -> Option<usize> {
    let a = u64::try_from(addr).ok()?;
    (regs::SCRATCH..regs::SCRATCH + SCRATCH_LEN as u64)
        .contains(&a)
        .then(|| (a - regs::SCRATCH) as usize)
}

fn port_of(addr: u128) -> Option<u8> {
    let a = u64::try_from(addr).ok()?;
    (regs::PORT..regs::PORT + 0x100)
        .contains(&a)
        .then(|| (a - regs::PORT) as u8)
}

fn load(st: &State, img: &Image, addr: Option<u128>, w: Width) -> Option<u128> {
    let a = addr?;
    if w.bits() != 8 {
        return None;
    }
    if let Some(n) = scratch_of(a) {
        return st.scratch[n].map(u128::from);
    }
    let a = u16::try_from(a).ok()?;
    img.byte(a, st.bank).map(u128::from)
}

/// Runs `block` on `st`. At a sync point where interrupts may be enabled
/// on a board with a 3853, a handler may run, so the scratchpad bytes
/// `handlers` say it may store to are forgotten there.
#[must_use]
pub fn step(block: &Block, st: &State, img: &Image, handlers: &Handlers) -> Step {
    let mut vals: Vec<Option<u128>> = Vec::with_capacity(block.insts.len());
    let mut writes: Vec<(usize, Option<u128>)> = Vec::new();
    let mut scratch = st.scratch;
    let mut outs = Vec::new();
    let mut bank = st.bank;
    let mut banked = false;
    let mut stores = BTreeSet::new();
    let multi = img.board == Board::Multi;
    for inst in &block.insts {
        let width = inst.width.unwrap_or(Width::W1);
        let v = |x: relift_ir::Value| vals.get(x.index()).copied().flatten();
        let r = match &inst.op {
            Op::Const(c) => Some(c.get() & width.mask()),
            Op::Get(reg) => st.regs[reg.index()].map(|x| u128::from(x) & width.mask()),
            Op::Set(reg, x) => {
                writes.push((reg.index(), v(*x)));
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
                let cur = State {
                    regs: st.regs.clone(),
                    scratch,
                    bank,
                    guess: st.guess,
                    isr: st.isr,
                };
                load(&cur, img, v(*addr), width)
            }
            Op::Store { addr, value, .. } | Op::IoStore { addr, value, .. } => {
                match v(*addr) {
                    Some(a) => {
                        if let Some(n) = scratch_of(a) {
                            scratch[n] = v(*value).map(|x| x as u8);
                            stores.insert(n as u8);
                        } else if let Some(p) = port_of(a) {
                            outs.push(PortOut {
                                port: p,
                                value: v(*value).map(|x| x as u8),
                            });
                        } else if multi && a == u128::from(BANK_REGISTER) {
                            banked = true;
                            bank = v(*value).map(|x| (x & 0x3F) as u8);
                        }
                    }
                    None => {
                        scratch = [None; SCRATCH_LEN];
                        stores.extend(0..SCRATCH_LEN as u8);
                        if multi {
                            banked = true;
                            bank = None;
                        }
                    }
                }
                None
            }
            _ => None,
        };
        vals.push(r);
    }
    let mut state = st.clone();
    state.scratch = scratch;
    state.bank = bank;
    for (i, x) in writes {
        state.regs[i] = x.map(|x| (x & regs::DECLS[i].width.mask()) as u64);
    }
    if matches!(img.board, Board::Ram3853 | Board::Multi)
        && state.regs[regs::ICB.index()] != Some(0)
        && block.insts.iter().any(|i| matches!(i.op, Op::Sync))
    {
        for n in &handlers.scratch {
            state.scratch[usize::from(*n)] = None;
        }
    }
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
        outs,
        banked,
        stores,
    }
}
