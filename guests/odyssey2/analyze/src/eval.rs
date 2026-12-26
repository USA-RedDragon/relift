//! One lifted block run on abstract values: each register, internal RAM
//! byte, the latch board's page latch and IR value is a known constant or
//! unknown. A path that discovery follows under each page because P1 or the
//! latch is not known carries the page it assumes until P1 or the latch is
//! written.

use std::collections::BTreeSet;

use relift_cpu_mcs48::regs;
use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{BinOp, Block, ExtKind, Next, Op, Width};

use relift_odyssey2_formats::Board;

use crate::image::{Image, SPACE};

/// The internal RAM bytes of the 8048.
pub const RAM_LEN: usize = 64;

/// One path's state at an instruction.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct State {
    /// The register file's slots.
    pub regs: Vec<Option<u64>>,
    /// Internal RAM.
    pub ram: [Option<u8>; RAM_LEN],
    /// The latch board's page latch.
    pub latch: Option<u8>,
    /// The cartridge page this path assumes while P1 and the latch do not
    /// name one.
    pub assumed: Option<u8>,
    /// Whether the path rests on an assumed page or A11 latch, so its
    /// bytes may not be code.
    pub guess: bool,
    /// The interrupt handlers this path runs in: [`IN_EXTERNAL`] and
    /// [`IN_TIMER`].
    pub isr: u8,
}

/// [`State::isr`]: the path runs in the external interrupt's handler.
pub const IN_EXTERNAL: u8 = 1;

/// [`State::isr`]: the path runs in the timer interrupt's handler.
pub const IN_TIMER: u8 = 2;

/// The internal RAM bytes (registers of either bank included) each
/// interrupt handler may store to, which an interrupt taken at a sync point
/// may change.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Handlers {
    /// What the external interrupt's handler may store to.
    pub external: BTreeSet<u8>,
    /// What the timer interrupt's handler may store to.
    pub timer: BTreeSet<u8>,
}

impl State {
    /// Everything unknown.
    #[must_use]
    pub fn unknown() -> State {
        State {
            regs: vec![None; regs::DECLS.len()],
            ram: [None; RAM_LEN],
            latch: None,
            assumed: None,
            guess: false,
            isr: 0,
        }
    }

    /// The state at reset: the ports high, MB 0, SP 0, bank 0, interrupts
    /// off, the latch 0.
    #[must_use]
    pub fn reset() -> State {
        let mut s = State::unknown();
        for (r, v) in [
            (regs::P1, 0xFF),
            (regs::P2, 0xFF),
            (regs::MB, 0),
            (regs::SP, 0),
            (regs::BS, 0),
            (regs::IIP, 0),
            (regs::XIE, 0),
            (regs::TIE, 0),
            (regs::F1, 0),
            (regs::F0, 0),
        ] {
            s.regs[r.index()] = Some(v);
        }
        s.latch = Some(0);
        s
    }

    /// The known value of P1.
    #[must_use]
    pub fn p1(&self) -> Option<u8> {
        self.regs[regs::P1.index()].map(|v| v as u8)
    }

    /// The A11 latch (SEL MB0, SEL MB1).
    #[must_use]
    pub fn mb(&self) -> Option<u8> {
        self.regs[regs::MB.index()].map(|v| v as u8)
    }

    /// The cartridge page this state selects in `img`.
    #[must_use]
    pub fn page(&self, img: &Image) -> Option<usize> {
        img.page(self.p1(), self.latch)
            .or_else(|| self.assumed.map(usize::from))
    }

    /// What `self` and `o` both hold.
    #[must_use]
    pub fn join(&self, o: &State) -> State {
        let j = |a: Option<u64>, b: Option<u64>| if a == b { a } else { None };
        let mut s = self.clone();
        for (a, b) in s.regs.iter_mut().zip(&o.regs) {
            *a = j(*a, *b);
        }
        for (a, b) in s.ram.iter_mut().zip(&o.ram) {
            if *a != *b {
                *a = None;
            }
        }
        if s.latch != o.latch {
            s.latch = None;
        }
        if s.assumed != o.assumed {
            s.assumed = None;
        }
        s.guess = self.guess && o.guess;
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
    /// Whether the block writes P1 or the page latch, so the page after it
    /// may differ.
    pub paged: bool,
    /// The internal RAM bytes the block may store to.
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

fn ram_of(addr: u128) -> Option<usize> {
    let a = u64::try_from(addr).ok()?;
    (regs::RAM..regs::RAM + RAM_LEN as u64)
        .contains(&a)
        .then(|| (a - regs::RAM) as usize)
}

fn xram_of(addr: u128) -> Option<u8> {
    let a = u64::try_from(addr).ok()?;
    (regs::XRAM..regs::XRAM + 0x100)
        .contains(&a)
        .then(|| (a - regs::XRAM) as u8)
}

/// Runs `block` on `st`. At a sync point an interrupt that may be enabled
/// may run its handler, so the internal RAM `handlers` say it may store to
/// is forgotten there.
#[must_use]
pub fn step(block: &Block, st: &State, img: &Image, handlers: &Handlers) -> Step {
    let page = st.page(img);
    let mut vals: Vec<Option<u128>> = Vec::with_capacity(block.insts.len());
    let mut writes: Vec<(usize, Option<u128>)> = Vec::new();
    let mut ram = st.ram;
    let mut latch = st.latch;
    let mut paged = false;
    let mut stores = BTreeSet::new();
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
                match v(*addr) {
                    Some(a) if width.bits() == 8 => match ram_of(a) {
                        Some(n) => ram[n].map(u128::from),
                        None => u16::try_from(a)
                            .ok()
                            .filter(|a| *a < SPACE)
                            .and_then(|a| img.byte(a, page))
                            .map(u128::from),
                    },
                    _ => None,
                }
            }
            Op::Store { addr, value, .. } | Op::IoStore { addr, value, .. } => {
                match v(*addr) {
                    Some(a) => {
                        if let Some(n) = ram_of(a) {
                            ram[n] = v(*value).map(|x| x as u8);
                            stores.insert(n as u8);
                        } else if let Some(x) = xram_of(a)
                            && x & 0x80 != 0
                        {
                            let p1 = writes
                                .iter()
                                .rev()
                                .find(|(i, _)| *i == regs::P1.index())
                                .map_or(st.p1().map(u128::from), |(_, v)| *v);
                            match p1 {
                                Some(p) if p & 0x10 != 0 => {}
                                Some(_) => latch = v(*value).map(|x| x as u8),
                                None => latch = None,
                            }
                            paged |=
                                img.board == Board::Latch16k && p1.is_none_or(|p| p & 0x10 == 0);
                        }
                    }
                    None => {
                        ram = [None; RAM_LEN];
                        stores.extend(0..RAM_LEN as u8);
                    }
                }
                None
            }
            _ => None,
        };
        vals.push(r);
    }
    let mut state = st.clone();
    state.ram = ram;
    state.latch = latch;
    for (i, x) in writes {
        paged |= i == regs::P1.index();
        state.regs[i] = x.map(|x| (x & regs::DECLS[i].width.mask()) as u64);
    }
    if paged {
        state.assumed = None;
    }
    if block.insts.iter().any(|i| matches!(i.op, Op::Sync)) {
        let busy = state.regs[regs::IIP.index()] == Some(1);
        for (r, set) in [
            (regs::XIE, &handlers.external),
            (regs::TIE, &handlers.timer),
        ] {
            if state.regs[r.index()] != Some(0) && !busy {
                for n in set {
                    state.ram[usize::from(*n)] = None;
                }
            }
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
        paged,
        stores,
    }
}
