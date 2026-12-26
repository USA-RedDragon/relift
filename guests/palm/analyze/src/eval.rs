//! One lifted 68000 block run on constants: each slot and each value is a
//! known number or not known, and the path keeps the bytes it stored at
//! known addresses (the stack it pushed: arguments, saved registers).

use std::collections::BTreeMap;

use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{Block, Endian, ExtKind, Flow, Next, Op, Value};

/// The most bytes a path keeps.
const MEM_MAX: usize = 512;

/// The constant state of a path.
#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) struct State {
    pub regs: Vec<Option<u128>>,
    pub mem: BTreeMap<u32, u8>,
}

impl State {
    /// What both states hold.
    pub(crate) fn meet(&self, o: &State) -> State {
        State {
            regs: self
                .regs
                .iter()
                .zip(&o.regs)
                .map(|(a, b)| if a == b { *a } else { None })
                .collect(),
            mem: self
                .mem
                .iter()
                .filter(|(k, v)| o.mem.get(k) == Some(v))
                .map(|(k, v)| (*k, *v))
                .collect(),
        }
    }

    /// The `n` bytes at `addr` the path stored, big-endian.
    pub(crate) fn read(&self, addr: u32, n: u32) -> Option<u128> {
        let mut v = 0u128;
        for i in 0..n {
            v = (v << 8) | u128::from(*self.mem.get(&addr.wrapping_add(i))?);
        }
        Some(v)
    }
}

/// Where a block goes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Exit {
    To(u32),
    Select { taken: u32, not_taken: u32 },
    Unknown,
}

/// The run of one block.
pub(crate) struct Done {
    pub state: State,
    pub exit: Exit,
    pub flow: Flow,
    pub fault: bool,
    pub stores: Vec<(u32, u32, Option<u128>)>,
}

/// Read-only bytes outside the path: the code images.
pub(crate) trait Rom {
    fn byte(&self, addr: u32) -> Option<u8>;
}

fn mask(w: u32) -> u128 {
    if w >= 128 {
        u128::MAX
    } else {
        (1u128 << w) - 1
    }
}

fn width_of(block: &Block, v: Value) -> u32 {
    block.width_of(v).map_or(32, relift_ir::Width::bits)
}

/// The 24-bit bus address of `a`.
pub(crate) fn bus(a: u128) -> u32 {
    (a as u32) & 0x00FF_FFFF
}

/// Runs `block` from `st`.
pub(crate) fn run(block: &Block, st: &State, rom: &dyn Rom) -> Done {
    let mut vals: Vec<Option<u128>> = Vec::with_capacity(block.insts.len());
    let mut out = st.clone();
    let mut writes = Vec::new();
    let mut fault = false;
    let mut stores = Vec::new();
    for inst in &block.insts {
        let w = inst.width.map_or(32, relift_ir::Width::bits);
        let g = |x: &Value| vals[x.index()];
        let v = match &inst.op {
            Op::Const(c) => Some(c.get() & mask(w)),
            Op::Get(r) => st.regs.get(r.index()).copied().flatten(),
            Op::Set(r, x) => {
                writes.push((r.index(), g(x)));
                None
            }
            Op::Un(op, x) => g(x).map(|a| eval_un(*op, a, relift_ir::Width::new(w)) & mask(w)),
            Op::Bin(op, x, y) => match (g(x), g(y)) {
                (Some(a), Some(b)) => Some(eval_bin(*op, a, b, relift_ir::Width::new(w)) & mask(w)),
                _ => None,
            },
            Op::Cmp(op, x, y) => match (g(x), g(y)) {
                (Some(a), Some(b)) => Some(u128::from(eval_cmp(
                    *op,
                    a,
                    b,
                    relift_ir::Width::new(width_of(block, *x)),
                ))),
                _ => None,
            },
            Op::Select(c, x, y) => match g(c) {
                Some(1) => g(x),
                Some(_) => g(y),
                None if g(x) == g(y) => g(x),
                None => None,
            },
            Op::Ext(kind, x) => {
                let from = width_of(block, *x);
                g(x).map(|a| {
                    let a = a & mask(from);
                    if *kind == ExtKind::Sign && from < 128 && a >> (from - 1) & 1 == 1 {
                        (a | !mask(from)) & mask(w)
                    } else {
                        a
                    }
                })
            }
            Op::Extract(x, lo) => g(x).map(|a| (a >> lo) & mask(w)),
            Op::Concat(h, l) => match (g(h), g(l)) {
                (Some(a), Some(b)) => Some(((a << width_of(block, *l)) | b) & mask(w)),
                _ => None,
            },
            Op::Load { addr, endian, .. } | Op::IoLoad { addr, endian, .. } => {
                g(addr).and_then(|a| load(&out, rom, bus(a), w / 8, *endian == Endian::Big))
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
                let n = width_of(block, *value) / 8;
                if let Some(a) = g(addr) {
                    let a = bus(a);
                    let x = g(value);
                    stores.push((a, n, x));
                    for i in 0..n {
                        let k = a.wrapping_add(i);
                        let sh = if *endian == Endian::Big {
                            8 * (n - 1 - i)
                        } else {
                            8 * i
                        };
                        match x {
                            Some(x) if out.mem.len() < MEM_MAX || out.mem.contains_key(&k) => {
                                out.mem.insert(k, (x >> sh) as u8);
                            }
                            _ => {
                                out.mem.remove(&k);
                            }
                        }
                    }
                }
                None
            }
            Op::Guard(c, _) => {
                if g(c) == Some(1) {
                    fault = true;
                }
                None
            }
            Op::Intrinsic(call) => {
                if call.name == relift_cpu_m68k::STOP {
                    fault = true;
                }
                None
            }
            _ => None,
        };
        vals.push(v);
    }
    for (r, v) in writes {
        if let Some(s) = out.regs.get_mut(r) {
            *s = v;
        }
    }
    let exit = match block.exit.next {
        Next::Const(n) => Exit::To(n as u32),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => match vals[cond.index()] {
            Some(1) => Exit::To(taken as u32),
            Some(_) => Exit::To(not_taken as u32),
            None => Exit::Select {
                taken: taken as u32,
                not_taken: not_taken as u32,
            },
        },
        Next::Dynamic(x) => match vals[x.index()] {
            Some(n) => Exit::To(n as u32),
            None => Exit::Unknown,
        },
    };
    Done {
        state: out,
        exit,
        flow: block.exit.flow,
        fault,
        stores,
    }
}

fn load(st: &State, rom: &dyn Rom, a: u32, n: u32, big: bool) -> Option<u128> {
    let mut v = 0u128;
    for i in 0..n {
        let k = if big { i } else { n - 1 - i };
        let at = a.wrapping_add(k);
        let b = match st.mem.get(&at) {
            Some(b) => *b,
            None => rom.byte(at)?,
        };
        v = (v << 8) | u128::from(b);
    }
    Some(v)
}
