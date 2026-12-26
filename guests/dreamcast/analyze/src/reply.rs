//! What the lifted ROM does with the data the GD-ROM drive returns after an
//! SPI packet: a flow-sensitive walk over the found code that tracks
//! constant register values (small sets), the packet the path last sent
//! through the G1 data port, and which values and RAM bytes come from that
//! packet's reply. Every comparison, conditional branch and store whose
//! operand comes from the reply is listed with its instruction.

use std::collections::{BTreeMap, BTreeSet, HashMap, VecDeque};
use std::rc::Rc;

use relift_cpu_sh::{Variant, decode, encodings, regs};
use relift_discover::arch::Arch;
use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{Block, ExtKind, Flow, Next, Op, Value, Width};

use crate::arch::{Sh4, phys};
use crate::hw::{ATA_PACKET, GD_COMMAND, GD_DATA};

const SET_MAX: usize = 256;
const VISITS: u16 = 24;
const PATHS: u64 = 2_000_000;

/// One use of reply data.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Use {
    /// The instruction address.
    pub pc: u32,
    /// Its mnemonic.
    pub insn: String,
    /// `compare`, `branch`, `store`, `store-unknown-address` or `read`.
    pub what: &'static str,
    /// The constants the instruction compares with or stores to.
    pub consts: Vec<u32>,
}

/// The reply trace of one SPI command.
#[derive(Clone, Debug, Default)]
pub struct Trace {
    /// The instructions that send the command's first packet word.
    pub sends: BTreeSet<u32>,
    /// The data port reads after it, with their sizes.
    pub reads: BTreeSet<(u32, u8)>,
    /// The uses of the reply.
    pub uses: BTreeSet<Use>,
    /// The RAM bytes (physical) the reply was stored to.
    pub cells: BTreeSet<u32>,
    /// Whether the walk ran out of steps.
    pub truncated: bool,
}

impl Trace {
    /// Whether any instruction compares or branches on the reply.
    #[must_use]
    pub fn checked(&self) -> bool {
        self.uses
            .iter()
            .any(|u| matches!(u.what, "compare" | "branch"))
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
enum K {
    Set(Rc<BTreeSet<u32>>),
    Top,
}

impl K {
    fn one(v: u32) -> K {
        K::Set(Rc::new(BTreeSet::from([v])))
    }

    fn single(&self) -> Option<u32> {
        match self {
            K::Set(s) if s.len() == 1 => s.iter().next().copied(),
            _ => None,
        }
    }

    fn join(&self, o: &K) -> K {
        match (self, o) {
            (K::Set(a), K::Set(b)) => {
                if a == b {
                    return self.clone();
                }
                let u: BTreeSet<u32> = a.union(b).copied().collect();
                if u.len() > SET_MAX {
                    K::Top
                } else {
                    K::Set(Rc::new(u))
                }
            }
            _ => K::Top,
        }
    }

    fn map2(&self, o: &K, f: &dyn Fn(u32, u32) -> u32) -> K {
        match (self, o) {
            (K::Set(a), K::Set(b)) if a.len() * b.len() <= SET_MAX => K::Set(Rc::new(
                a.iter()
                    .flat_map(|x| b.iter().map(move |y| f(*x, *y)))
                    .collect(),
            )),
            _ => K::Top,
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
struct V {
    k: K,
    t: bool,
}

impl V {
    fn top() -> V {
        V {
            k: K::Top,
            t: false,
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
enum Gd {
    Idle,
    Packet(u8, Option<u8>),
    Sent(Option<u8>),
}

#[derive(Clone, Debug, PartialEq, Eq)]
struct St {
    regs: Vec<V>,
    cells: Rc<BTreeSet<u32>>,
    gd: Gd,
    wide: bool,
}

impl St {
    fn join(&self, o: &St, widen: bool) -> St {
        let regs = self
            .regs
            .iter()
            .zip(&o.regs)
            .map(|(a, b)| {
                let k = if widen && a.k != b.k {
                    K::Top
                } else {
                    a.k.join(&b.k)
                };
                V { k, t: a.t || b.t }
            })
            .collect();
        let cells = if self.cells == o.cells {
            self.cells.clone()
        } else {
            Rc::new(self.cells.union(&o.cells).copied().collect())
        };
        let gd = if self.gd == o.gd {
            self.gd.clone()
        } else {
            match (&self.gd, &o.gd) {
                (Gd::Sent(a), Gd::Sent(b)) => Gd::Sent(if a == b { *a } else { None }),
                (Gd::Sent(a), _) | (_, Gd::Sent(a)) => Gd::Sent(*a),
                _ => Gd::Idle,
            }
        };
        St {
            regs,
            cells,
            gd,
            wide: self.wide || o.wide || widen,
        }
    }
}

fn mnemonic(arch: &Sh4, pc: u32) -> String {
    let Some(w) = arch.word(pc) else {
        return "?".into();
    };
    let Some(e) = decode(w, Variant::Sh4) else {
        return format!(".word {w:#06x}");
    };
    encodings(Variant::Sh4)
        .find(|r| r.0 == e)
        .map_or_else(|| format!("{w:#06x}"), |r| format!("{} ({w:#06x})", r.1))
}

struct Walk<'a> {
    arch: &'a Sh4,
    cmd: u8,
    indirect: &'a BTreeMap<u32, BTreeSet<u32>>,
    trace: Trace,
}

fn width_bits(b: &Block, v: Value) -> u32 {
    b.insts[v.index()].width.map_or(32, Width::bits)
}

impl Walk<'_> {
    fn load(&mut self, pc: u32, st: &mut St, a: &K, n: u32) -> V {
        let K::Set(s) = a else {
            return V::top();
        };
        let mut t = false;
        let mut out = BTreeSet::new();
        let mut known = true;
        for x in s.iter() {
            if (0..n).any(|k| {
                st.cells
                    .contains(&phys(x.wrapping_add(k)).unwrap_or(u32::MAX))
            }) {
                t = true;
            }
            match phys(*x) {
                Some(GD_DATA) => {
                    known = false;
                    if st.gd == Gd::Sent(Some(self.cmd)) {
                        t = true;
                        self.trace.reads.insert((pc, n as u8));
                    }
                }
                _ => match self.arch.rom(*x, n.max(1) as u8) {
                    Some(v) => {
                        out.insert(v);
                    }
                    None => known = false,
                },
            }
        }
        let k = if known && !out.is_empty() {
            K::Set(Rc::new(out))
        } else {
            K::Top
        };
        if t {
            self.trace.uses.insert(Use {
                pc,
                insn: mnemonic(self.arch, pc),
                what: "read",
                consts: s.iter().copied().take(8).collect(),
            });
        }
        V { k, t }
    }

    fn store(&mut self, pc: u32, st: &mut St, a: &K, v: &V, n: u32) {
        if let Some(x) = a.single() {
            match phys(x) {
                Some(GD_COMMAND) if v.k.single() == Some(ATA_PACKET) => {
                    st.gd = Gd::Packet(0, None);
                }
                Some(GD_DATA) => {
                    if let Gd::Packet(i, c) = st.gd {
                        let c = if i == 0 {
                            v.k.single().map(|x| x as u8)
                        } else {
                            c
                        };
                        if i == 0 && c == Some(self.cmd) {
                            self.trace.sends.insert(pc);
                        }
                        st.gd = if i + 1 >= 6 {
                            Gd::Sent(c)
                        } else {
                            Gd::Packet(i + 1, c)
                        };
                    }
                }
                _ => {}
            }
        }
        if !v.t {
            return;
        }
        let K::Set(s) = a else {
            self.trace.uses.insert(Use {
                pc,
                insn: mnemonic(self.arch, pc),
                what: "store-unknown-address",
                consts: Vec::new(),
            });
            return;
        };
        let mut c = (*st.cells).clone();
        for x in s.iter() {
            for k in 0..n {
                if let Some(p) = phys(x.wrapping_add(k)) {
                    c.insert(p);
                    self.trace.cells.insert(p);
                }
            }
        }
        st.cells = Rc::new(c);
        self.trace.uses.insert(Use {
            pc,
            insn: mnemonic(self.arch, pc),
            what: "store",
            consts: s.iter().copied().take(8).collect(),
        });
    }

    fn block(&mut self, pc: u32, b: &Block, st: &mut St) -> (Vec<u64>, bool) {
        let mut vals: Vec<V> = Vec::with_capacity(b.insts.len());
        let get = |vals: &Vec<V>, v: Value| vals[v.index()].clone();
        let mut consts_of_insn: Vec<u32> = Vec::new();
        for ins in &b.insts {
            let w = ins.width.map_or(32, Width::bits);
            let r = match &ins.op {
                Op::Const(k) => {
                    let v = k.get() as u32;
                    consts_of_insn.push(v);
                    V {
                        k: K::one(v),
                        t: false,
                    }
                }
                Op::Get(r) => st.regs[r.index()].clone(),
                Op::Set(r, v) => {
                    st.regs[r.index()] = get(&vals, *v);
                    V::top()
                }
                Op::Un(op, a) => {
                    let a = get(&vals, *a);
                    let k = a.k.map2(&K::one(0), &|x, _| {
                        eval_un(*op, u128::from(x), w_of(w)) as u32
                    });
                    V { k, t: a.t }
                }
                Op::Bin(op, a, c) => {
                    let aw = width_bits(b, *a);
                    let (a, c) = (get(&vals, *a), get(&vals, *c));
                    let k = a.k.map2(&c.k, &|x, y| {
                        eval_bin(*op, u128::from(x), u128::from(y), w_of(aw)) as u32
                    });
                    V { k, t: a.t || c.t }
                }
                Op::Cmp(op, a, c) => {
                    let aw = width_bits(b, *a);
                    let (a, c) = (get(&vals, *a), get(&vals, *c));
                    if a.t || c.t {
                        let other = if a.t { &c.k } else { &a.k };
                        let consts = match other {
                            K::Set(s) => s.iter().copied().take(8).collect(),
                            K::Top => consts_of_insn.clone(),
                        };
                        self.trace.uses.insert(Use {
                            pc,
                            insn: mnemonic(self.arch, pc),
                            what: "compare",
                            consts,
                        });
                    }
                    let k = a.k.map2(&c.k, &|x, y| {
                        u32::from(eval_cmp(*op, u128::from(x), u128::from(y), w_of(aw)))
                    });
                    V { k, t: a.t || c.t }
                }
                Op::Select(c, x, y) => {
                    let (c, x, y) = (get(&vals, *c), get(&vals, *x), get(&vals, *y));
                    let k = match c.k.single() {
                        Some(1) => x.k.clone(),
                        Some(0) => y.k.clone(),
                        _ => x.k.join(&y.k),
                    };
                    V {
                        k,
                        t: c.t || x.t || y.t,
                    }
                }
                Op::Ext(kind, a) => {
                    let from = width_bits(b, *a);
                    let a = get(&vals, *a);
                    let k = a.k.map2(&K::one(0), &|x, _| ext(*kind, x, from, w));
                    V { k, t: a.t }
                }
                Op::Extract(a, lo) => {
                    let a = get(&vals, *a);
                    let lo = u32::from(*lo);
                    let k =
                        a.k.map2(&K::one(0), &|x, _| x.checked_shr(lo).unwrap_or(0) & mask(w));
                    V { k, t: a.t }
                }
                Op::Concat(h, l) => {
                    let lw = width_bits(b, *l);
                    let (h, l) = (get(&vals, *h), get(&vals, *l));
                    let k = h.k.map2(&l.k, &|x, y| x.checked_shl(lw).unwrap_or(0) | y);
                    V { k, t: h.t || l.t }
                }
                Op::Load { addr, .. } | Op::IoLoad { addr, .. } => {
                    let a = get(&vals, *addr);
                    self.load(pc, st, &a.k, w / 8)
                }
                Op::Store { addr, value, .. } | Op::IoStore { addr, value, .. } => {
                    let n = width_bits(b, *value) / 8;
                    let (a, v) = (get(&vals, *addr), get(&vals, *value));
                    self.store(pc, st, &a.k, &v, n);
                    V::top()
                }
                Op::Guard(c, _) => {
                    if get(&vals, *c).t {
                        self.branch(pc);
                    }
                    V::top()
                }
                _ => V::top(),
            };
            vals.push(r);
        }
        let mut nexts = match &b.exit.next {
            Next::Const(n) => vec![*n],
            Next::Select {
                cond,
                taken,
                not_taken,
            } => {
                let c = get(&vals, *cond);
                if c.t {
                    self.branch(pc);
                }
                match c.k.single() {
                    Some(1) => vec![*taken],
                    Some(0) => vec![*not_taken],
                    _ => vec![*taken, *not_taken],
                }
            }
            Next::Dynamic(v) => match &get(&vals, *v).k {
                K::Set(s) => s.iter().map(|x| u64::from(*x)).collect(),
                K::Top => self
                    .indirect
                    .get(&pc)
                    .map(|t| t.iter().map(|x| u64::from(*x)).collect())
                    .unwrap_or_default(),
            },
        };
        if let Flow::Call { ret } = b.exit.flow {
            nexts.push(ret);
        }
        (nexts, matches!(b.exit.flow, Flow::Trap(_)))
    }

    fn branch(&mut self, pc: u32) {
        self.trace.uses.insert(Use {
            pc,
            insn: mnemonic(self.arch, pc),
            what: "branch",
            consts: Vec::new(),
        });
    }
}

fn w_of(bits: u32) -> Width {
    match bits {
        1 => Width::W1,
        8 => Width::W8,
        16 => Width::W16,
        64 => Width::W64,
        _ => Width::W32,
    }
}

fn mask(w: u32) -> u32 {
    if w >= 32 { u32::MAX } else { (1u32 << w) - 1 }
}

fn ext(kind: ExtKind, x: u32, from: u32, to: u32) -> u32 {
    let x = x & mask(from);
    let v = match kind {
        ExtKind::Zero => x,
        ExtKind::Sign => {
            let s = 32 - from.min(32);
            (((x << s) as i32) >> s) as u32
        }
    };
    v & mask(to)
}

/// Traces the reply of SPI command `cmd` over the code found from `roots`,
/// with the resolved indirect targets of the discovery.
#[must_use]
pub fn trace(
    arch: &Sh4,
    roots: &BTreeSet<u32>,
    indirect: &BTreeMap<u32, BTreeSet<u32>>,
    cmd: u8,
) -> Trace {
    let n = regs::file(Variant::Sh4).len();
    let entry = St {
        regs: vec![V::top(); n],
        cells: Rc::new(BTreeSet::new()),
        gd: Gd::Idle,
        wide: false,
    };
    let mut w = Walk {
        arch,
        cmd,
        indirect,
        trace: Trace::default(),
    };
    let mut states: HashMap<u32, St> = HashMap::new();
    let mut visits: HashMap<u32, u16> = HashMap::new();
    let mut wl: VecDeque<u32> = VecDeque::new();
    for r in roots {
        states.insert(*r, entry.clone());
        wl.push_back(*r);
    }
    let mut steps = 0u64;
    while let Some(pc) = wl.pop_front() {
        steps += 1;
        if steps > PATHS {
            w.trace.truncated = true;
            break;
        }
        let Some(ins) = arch.lift(u64::from(pc)) else {
            continue;
        };
        let mut st = states[&pc].clone();
        let (nexts, _) = w.block(pc, &ins.block, &mut st);
        for nx in nexts {
            let Ok(nx) = u32::try_from(nx) else {
                continue;
            };
            if !arch.code(nx) {
                continue;
            }
            let v = visits.entry(nx).or_insert(0);
            let ns = match states.get(&nx) {
                Some(old) => {
                    *v += 1;
                    let j = old.join(&st, *v > VISITS);
                    if j == *old {
                        continue;
                    }
                    j
                }
                None => st.clone(),
            };
            states.insert(nx, ns);
            wl.push_back(nx);
        }
    }
    w.trace
}
