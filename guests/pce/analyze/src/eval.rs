//! One lifted block run on abstract values: registers (the eight MPRs
//! among them), the SF2 window, the work RAM bytes this path wrote, and
//! what every path ever stored to work RAM.

use std::collections::{BTreeMap, HashMap};
use std::rc::Rc;

use relift_cpu_mos6502::regs;
use relift_ir::{Block, Flow, Next, Op, Reg, Width};

use crate::image::{Byte, Image};
use crate::val::{self, Abs, mask};

const ADDRS_MAX: usize = 64;
const STORE_ADDRS_MAX: usize = 16;
const PATH_BYTES: usize = 1024;

/// The eight MPRs, each when it is known.
pub type Mprs = [Option<u8>; 8];

/// A return address the path pushed, and the stack pointer after the push.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Frame {
    /// Where the call returns (logical).
    pub ret: u16,
    /// The stack pointer after the push, when known.
    pub sp: Option<u8>,
}

/// One path's state at an instruction.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct State {
    /// The register file's slots.
    pub regs: Vec<Abs>,
    /// The SF2 window (0 to 3).
    pub window: Abs,
    /// The work RAM bytes this path wrote, by folded physical address.
    pub mem: Rc<BTreeMap<u32, Abs>>,
    /// The calls this path made that have not returned.
    pub frames: Vec<Frame>,
    /// The logical address of the instruction, with the path bits of
    /// [`relift_cpu_mos6502::path_addr`] for a block inside one.
    pub pc: u64,
    /// Calls were dropped from the bottom of `frames`.
    pub cut: bool,
    /// The path runs in an interrupt handler.
    pub irq: bool,
}

/// What merges states: the address, the MPRs, the window and the calls.
pub type Key = (u64, Mprs, Option<u8>, Vec<u16>);

/// The most calls a path keeps.
pub const FRAMES_MAX: usize = 10;

impl State {
    /// Every register unknown, at `pc`, with the SF2 window `window`.
    #[must_use]
    pub fn unknown(pc: u64, window: Abs) -> State {
        State {
            regs: vec![Abs::T; regs::DECLS.len()],
            window,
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

    /// The MPRs.
    #[must_use]
    pub fn mprs(&self) -> Mprs {
        let mut m = [None; 8];
        for (i, r) in regs::MPR.iter().enumerate() {
            m[i] = self.reg(*r).k().map(|v| v as u8);
        }
        m
    }

    /// The SF2 window, when known.
    #[must_use]
    pub fn win(&self) -> Option<u8> {
        self.window.k().map(|v| v as u8)
    }

    /// The physical address of logical `a`, when its MPR is known.
    #[must_use]
    pub fn phys(&self, a: u16) -> Option<u32> {
        self.mprs()[usize::from(a >> 13)].map(|m| u32::from(m) << 13 | u32::from(a & 0x1FFF))
    }

    /// The merge key.
    #[must_use]
    pub fn key(&self) -> Key {
        (
            self.pc,
            self.mprs(),
            self.win(),
            self.frames.iter().map(|f| f.ret).collect(),
        )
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
            window: self.window.join(&o.window),
            mem: Rc::new(mem),
            frames,
            pc: self.pc,
            cut: self.cut || o.cut,
            irq: self.irq || o.irq,
        }
    }
}

/// What paths stored to each byte of work RAM: all of them, and those of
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
    /// Work RAM bytes read from the facts.
    pub reads: Vec<u32>,
    /// Work RAM bytes stored and their values.
    pub stores: Vec<(u32, Abs)>,
    /// Whether the block wrote a flag.
    pub wrote_flags: bool,
}

/// The byte at physical `a` as a path with `mem` and SF2 window `window`
/// sees it.
#[must_use]
pub fn byte_in(
    img: &Image<'_>,
    facts: &Facts,
    mem: &BTreeMap<u32, Abs>,
    window: Option<u8>,
    a: u32,
    reads: &mut Vec<u32>,
) -> Abs {
    match img.locate(a, window) {
        Byte::Rom(off) => Abs::K(u64::from(img.rom()[off as usize])),
        Byte::Open => Abs::K(0xFF),
        Byte::Ram(f) => {
            if let Some(v) = mem.get(&f) {
                if let Some(i) = facts.irq.get(&f) {
                    reads.push(f);
                    return v.join(i);
                }
                return v.clone();
            }
            reads.push(f);
            facts.all.get(&f).cloned().unwrap_or(Abs::T)
        }
        Byte::Device | Byte::Window => Abs::T,
    }
}

fn read(
    img: &Image<'_>,
    facts: &Facts,
    mem: &BTreeMap<u32, Abs>,
    window: Option<u8>,
    addr: &Abs,
    reads: &mut Vec<u32>,
) -> Abs {
    let Some(addrs) = addr.elems().filter(|a| a.len() <= ADDRS_MAX) else {
        return Abs::T;
    };
    let mut out: Option<Abs> = None;
    for a in addrs {
        let v = byte_in(img, facts, mem, window, a as u32, reads).masked(0xFF);
        out = Some(match out {
            None => v,
            Some(o) => o.join(&v),
        });
    }
    out.unwrap_or(Abs::T)
}

/// Runs `b` on `st`.
#[must_use]
pub fn run(img: &Image<'_>, facts: &Facts, b: &Block, st: &State) -> Done {
    let mut vals: Vec<Abs> = Vec::with_capacity(b.insts.len());
    let mut cur = st.regs.clone();
    let mut reads = Vec::new();
    let mut stores = Vec::new();
    let mut wrote_flags = false;
    let mut mem = st.mem.clone();
    let mut window = st.window.clone();
    for inst in &b.insts {
        let width = inst.width.unwrap_or(Width::W1);
        let m = mask(width);
        let v = |x: relift_ir::Value| vals[x.index()].clone();
        let r = if width.bits() > 64 {
            Abs::T
        } else {
            match &inst.op {
                Op::Get(reg) => cur[reg.index()].masked(m),
                Op::Set(reg, x) => {
                    if (regs::FN.index()..=regs::FC.index()).contains(&reg.index()) {
                        wrote_flags = true;
                    }
                    cur[reg.index()] = v(*x).masked(mask(regs::DECLS[reg.index()].width));
                    Abs::K(0)
                }
                Op::Load { addr, .. } | Op::IoLoad { addr, .. } => {
                    let win = window.k().map(|w| w as u8);
                    read(img, facts, &mem, win, &v(*addr), &mut reads)
                }
                Op::Store { addr, value, .. } | Op::IoStore { addr, value, .. } => {
                    let val = v(*value).masked(0xFF);
                    if let Some(addrs) = v(*addr).elems().filter(|a| a.len() <= STORE_ADDRS_MAX) {
                        let strong = addrs.len() == 1;
                        for a in addrs {
                            let a = a as u32;
                            if let Some(w) = img.window_store(a) {
                                window = if strong {
                                    Abs::K(u64::from(w))
                                } else {
                                    window.join(&Abs::K(u64::from(w)))
                                };
                            }
                            if let Byte::Ram(f) = img.locate(a, None) {
                                let byte = if strong {
                                    val.clone()
                                } else {
                                    byte_in(img, facts, &mem, None, a, &mut reads).join(&val)
                                };
                                stores.push((f, byte.clone()));
                                let m = Rc::make_mut(&mut mem);
                                if m.len() < PATH_BYTES || m.contains_key(&f) {
                                    m.insert(f, byte);
                                } else {
                                    m.remove(&f);
                                }
                            }
                        }
                    }
                    Abs::K(0)
                }
                _ => val::eval(b, inst, &vals),
            }
        };
        vals.push(r);
    }
    let mut state = st.clone();
    state.regs = cur;
    state.mem = mem;
    state.window = window;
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

/// The registers `b` reads with `Get` that are wider than a flag.
#[must_use]
pub fn leaves(b: &Block) -> Vec<(Reg, Width)> {
    let mut out: Vec<(Reg, Width)> = Vec::new();
    for inst in &b.insts {
        let Op::Get(r) = inst.op else {
            continue;
        };
        let w = inst.width.unwrap_or(Width::W8);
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
