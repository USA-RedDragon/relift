//! One lifted block run on abstract values: each register, RAM byte and IR
//! value is a known constant or unknown.

use std::collections::BTreeMap;

use relift_cpu_m6809::regs;
use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{BinOp, Block, Endian, ExtKind, Next, Op, Width};

use crate::image::{Image, RAM_LEN, VIA_FIRST, VIA_LAST, ram_offset};

/// One path's state at an instruction.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct State {
    /// The register file's slots.
    pub regs: Vec<Option<u64>>,
    /// The RAM bytes the path knows, by offset in the 1 KiB.
    pub ram: BTreeMap<u16, u8>,
    /// The cartridge bank VIA PB6 selects, when known.
    pub bank: Option<u8>,
}

impl State {
    /// Every register and RAM byte unknown, in `bank`.
    #[must_use]
    pub fn unknown(bank: Option<u8>) -> State {
        State {
            regs: vec![None; regs::DECLS.len()],
            ram: BTreeMap::new(),
            bank,
        }
    }

    /// What `self` and `o` both hold.
    #[must_use]
    pub fn join(&self, o: &State) -> State {
        let regs = self
            .regs
            .iter()
            .zip(&o.regs)
            .map(|(a, b)| if a == b { *a } else { None })
            .collect();
        let ram = self
            .ram
            .iter()
            .filter(|(k, v)| o.ram.get(k) == Some(v))
            .map(|(k, v)| (*k, *v))
            .collect();
        State {
            regs,
            ram,
            bank: if self.bank == o.bank { self.bank } else { None },
        }
    }

    /// The value of register `r`.
    #[must_use]
    pub fn reg(&self, r: relift_ir::Reg) -> Option<u64> {
        self.regs[r.index()]
    }
}

/// What running a block gave.
#[derive(Clone, Debug)]
pub struct Step {
    /// The state after the block.
    pub state: State,
    /// The successors the exit names, `None` for a target not known.
    pub next: Vec<Option<u64>>,
    /// The block wrote VIA port B with a value not known: the bank is not.
    pub bank_unknown: bool,
}

fn sext(v: u128, w: Width) -> u128 {
    let bits = w.bits();
    if bits == 0 || bits >= 128 {
        return v;
    }
    let sign = 1u128 << (bits - 1);
    if v & sign != 0 { v | !w.mask() } else { v }
}

fn byte_at(st: &State, img: &Image, addr: u16) -> Option<u8> {
    if let Some(o) = ram_offset(addr) {
        return st.ram.get(&o).copied();
    }
    let loc = img.loc(st.bank, addr)?;
    img.fixed(loc)
}

fn load(st: &State, img: &Image, addr: Option<u128>, w: Width, endian: Endian) -> Option<u128> {
    let a = u16::try_from(addr?).ok()?;
    let n = (w.bits() / 8) as u16;
    if n == 0 {
        return None;
    }
    let mut v = 0u128;
    for i in 0..n {
        let b = u128::from(byte_at(st, img, a.wrapping_add(i))?);
        match endian {
            Endian::Big => v = (v << 8) | b,
            Endian::Little => v |= b << (8 * i),
        }
    }
    Some(v)
}

fn is_port_b(addr: u16) -> bool {
    (VIA_FIRST..=VIA_LAST).contains(&addr) && addr & 0xF == 0
}

fn store(
    st: &mut State,
    addr: Option<u128>,
    w: Width,
    endian: Endian,
    value: Option<u128>,
) -> bool {
    let n = (w.bits() / 8) as u16;
    let Some(a) = addr.and_then(|a| u16::try_from(a).ok()) else {
        st.ram.clear();
        return false;
    };
    let mut bank_unknown = false;
    for i in 0..n {
        let at = a.wrapping_add(i);
        let shift = match endian {
            Endian::Big => 8 * (n - 1 - i),
            Endian::Little => 8 * i,
        };
        let byte = value.map(|v| ((v >> shift) & 0xFF) as u8);
        let off = ram_offset(at).or_else(|| {
            ((VIA_FIRST + 0x800..=VIA_LAST).contains(&at)).then(|| (at - 0xD800) % RAM_LEN)
        });
        if let Some(o) = off {
            match byte {
                Some(b) => {
                    st.ram.insert(o, b);
                }
                None => {
                    st.ram.remove(&o);
                }
            }
        }
        if is_port_b(at) {
            match byte {
                Some(b) => st.bank = Some((b >> 6) & 1),
                None => {
                    st.bank = None;
                    bank_unknown = true;
                }
            }
        }
    }
    bank_unknown
}

/// Runs `block` on `st`.
#[must_use]
pub fn step(block: &Block, st: &State, img: &Image) -> Step {
    let mut vals: Vec<Option<u128>> = Vec::with_capacity(block.insts.len());
    let mut writes: Vec<(usize, Option<u128>)> = Vec::new();
    let mut cur = st.clone();
    let mut bank_unknown = false;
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
            Op::Load { addr, endian, .. } | Op::IoLoad { addr, endian, .. } => {
                load(&cur, img, v(*addr), width, *endian)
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
                let w = block.width_of(*value).unwrap_or(width);
                bank_unknown |= store(&mut cur, v(*addr), w, *endian, v(*value));
                None
            }
            _ => None,
        };
        vals.push(r);
    }
    for (i, x) in writes {
        cur.regs[i] = x.map(|x| (x & regs::DECLS[i].width.mask()) as u64);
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
        Next::Dynamic(x) => vec![
            vals.get(x.index())
                .copied()
                .flatten()
                .map(|t| t as u64 & 0xFFFF),
        ],
    };
    Step {
        state: cur,
        next,
        bank_unknown,
    }
}
