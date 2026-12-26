//! One lifted block run on abstract values: each register, each byte of
//! zero page, the stack page and the OS vector page, the 6510 port and each
//! IR value is a known constant or unknown.

use relift_cpu_mos6502::regs;
use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{BinOp, Block, ExtKind, Next, Op, Width};

use crate::image::{Image, LINES_ALL, lines_of};

/// The RAM bytes discovery follows: zero page, the stack page and the OS
/// vector page (`$0200-$03FF`).
pub const RAM_LEN: usize = 0x400;

/// Whether `a` is where a vector lives that discovery follows across
/// stores: the OS vector page and the hardware vectors at `$FFFA-$FFFF`.
#[must_use]
pub fn is_vector(a: u16) -> bool {
    (0x0300..0x0400).contains(&a) || a >= 0xFFFA
}

/// A store that can change a vector.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Write {
    /// A store to one vector address, of a known or unknown value.
    Byte(u16, Option<u8>),
    /// A store through an address known to lie in a range.
    Span(u16, u16),
}

/// One path's state at an instruction.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct State {
    /// The register file's slots.
    pub regs: Vec<Option<u64>>,
    /// Zero page, the stack page and the OS vector page.
    pub ram: Vec<Option<u8>>,
    /// The 6510's direction register at `$0000`.
    pub ddr: Option<u8>,
    /// The 6510's data register at `$0001`.
    pub port: Option<u8>,
}

impl State {
    /// Everything unknown.
    #[must_use]
    pub fn unknown() -> State {
        State {
            regs: vec![None; regs::DECLS.len()],
            ram: vec![None; RAM_LEN],
            ddr: None,
            port: None,
        }
    }

    /// The state at power-on: both port registers clear, so every line
    /// reads high; the registers and RAM not known.
    #[must_use]
    pub fn reset() -> State {
        State::unknown().with_lines(Some(LINES_ALL))
    }

    /// The state with the port holding `lines` (all three bits driven), or
    /// the port not known.
    #[must_use]
    pub fn with_lines(mut self, lines: Option<u8>) -> State {
        match lines {
            Some(l) => {
                self.ddr = Some(0x07);
                self.port = Some(l & 7);
            }
            None => {
                self.ddr = None;
                self.port = None;
            }
        }
        self
    }

    /// The state after the KERNAL's boot: the port as it leaves it
    /// (`$2F` and `$37`, so the ROMs show).
    #[must_use]
    pub fn booted() -> State {
        let mut s = State::unknown();
        s.ddr = Some(0x2F);
        s.port = Some(0x37);
        s
    }

    /// The lines LORAM, HIRAM and CHAREN the port gives, when its
    /// registers say.
    #[must_use]
    pub fn lines(&self) -> Option<u8> {
        match (self.ddr, self.port) {
            (Some(d), Some(p)) => Some(lines_of(d, p)),
            (Some(d), None) if d & 7 == 0 => Some(LINES_ALL),
            _ => None,
        }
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
        if s.ddr != o.ddr {
            s.ddr = None;
        }
        if s.port != o.port {
            s.port = None;
        }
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
    /// The stores that can change a vector.
    pub writes: Vec<Write>,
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

/// Runs `block` on `st`.
#[must_use]
pub fn step(block: &Block, st: &State, img: &Image) -> Step {
    let mut vals: Vec<Option<u128>> = Vec::with_capacity(block.insts.len());
    let mut spans: Vec<Option<(u128, u128)>> = Vec::with_capacity(block.insts.len());
    let mut regs_now = st.regs.clone();
    let mut ram = st.ram.clone();
    let mut ddr = st.ddr;
    let mut port = st.port;
    let mut writes = Vec::new();
    let lines = st.lines();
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
                    Some(a) if width.bits() == 8 => match a {
                        0 => ddr.map(u128::from),
                        1 => None,
                        _ if usize::from(a) < RAM_LEN => ram[usize::from(a)].map(u128::from),
                        _ => img.rom_byte(a, lines).map(u128::from),
                    },
                    _ => None,
                }
            }
            Op::Store { addr, value, .. } | Op::IoStore { addr, value, .. } => {
                match v(*addr).and_then(addr16) {
                    Some(0) => ddr = v(*value).map(|x| x as u8),
                    Some(1) => port = v(*value).map(|x| x as u8),
                    Some(a) => {
                        let known = v(*value).map(|x| x as u8);
                        if usize::from(a) < RAM_LEN {
                            ram[usize::from(a)] = known;
                        }
                        if is_vector(a) {
                            writes.push(Write::Byte(a, known));
                        }
                    }
                    None => {
                        let (lo, hi) = span_of(block, &spans, *addr).unwrap_or((0, 0xFFFF));
                        for (i, b) in ram.iter_mut().enumerate() {
                            if (lo..=hi).contains(&(i as u128)) {
                                *b = None;
                            }
                        }
                        if (lo, hi) != (0, 0xFFFF) {
                            if lo == 0 {
                                ddr = None;
                            }
                            if lo <= 1 && hi >= 1 {
                                port = None;
                            }
                            writes.push(Write::Span(lo as u16, hi.min(0xFFFF) as u16));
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
        ddr,
        port,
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
        writes,
    }
}
