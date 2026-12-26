//! One lifted block run on abstract values ([`crate::val`]): registers, the
//! RAM bytes the path wrote (by source and offset), the control state and
//! the calls the path is in. Every bus cycle of the block (dummy reads and
//! both writes of a read-modify-write included) goes through
//! [`Machine::access`].

use std::collections::{BTreeMap, HashMap};

use relift_cpu_mos6502::regs;
use relift_ir::interp::{eval_bin, eval_cmp, eval_un};
use relift_ir::{Block, ExtKind, Next, Op, Width};

use crate::machine::{BusCycle, Machine, PageMap, SourceId, SourceKind};
use crate::val::{Dom, V, lift};

/// The most calls a path keeps.
const FRAMES: usize = 16;

/// The most RAM bytes a path keeps before it forgets all but the ones at
/// CPU pages 2 and 3 (where 6502 systems keep their RAM vectors).
const MEM_MAX: usize = 512;

/// The most values a join of two register values keeps as a set; more
/// widen to unknown (a loop counter would otherwise take every value).
const JOIN_SET_MAX: usize = 12;

/// A RAM byte's home: the source and the offset there.
pub type Cell = (SourceId, u32);

/// The bytes RAM holds before the run (loads of sources that exist before
/// RESET).
pub type InitRam = HashMap<Cell, u8>;

/// One path's state at an instruction.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct State<C> {
    /// The register file's slots.
    pub regs: Vec<V>,
    /// RAM bytes the path wrote, and the CPU address it wrote each at.
    pub mem: BTreeMap<Cell, (u16, V)>,
    /// A store to an address not known happened: RAM the path did not write
    /// is not known.
    pub lost: bool,
    /// The control state.
    pub ctl: C,
    /// The values each symbol can still have.
    pub doms: BTreeMap<u32, Dom>,
    /// The next symbol number.
    pub next: u32,
    /// The return addresses of the calls the path is in (innermost last).
    pub frames: Vec<u16>,
}

impl<C: Clone> State<C> {
    /// A root's state: registers not known but S (`s`), RAM as loaded, and
    /// the control state `ctl`.
    #[must_use]
    pub fn root(s: u8, ctl: C) -> State<C> {
        let mut regs = vec![V::T; regs::DECLS.len()];
        regs[regs::S.index()] = V::K(u32::from(s));
        State {
            regs,
            mem: BTreeMap::new(),
            lost: false,
            ctl,
            doms: BTreeMap::new(),
            next: 0,
            frames: Vec::new(),
        }
    }

    fn dom(&self, s: u32) -> Dom {
        self.doms.get(&s).copied().unwrap_or(Dom::ALL)
    }

    fn fresh(&mut self, bits: u32) -> V {
        if bits > 8 {
            return V::T;
        }
        let s = self.next;
        self.next += 1;
        self.doms.insert(s, Dom::below(1 << bits));
        V::sym(s)
    }

    /// The value RAM byte `cell` holds on this path, when known.
    #[must_use]
    pub fn cell(&self, cell: Cell, init: &InitRam) -> Option<V> {
        match self.mem.get(&cell) {
            Some((_, v)) => Some(v.clone()),
            None if !self.lost => init.get(&cell).map(|b| V::K(u32::from(*b))),
            None => None,
        }
    }

    /// Renumbers symbols in order of first use and drops unused ones, so
    /// states that differ only in numbering compare equal.
    #[must_use]
    pub fn canonical(mut self) -> State<C> {
        let mut map: BTreeMap<u32, u32> = BTreeMap::new();
        let visit = |v: &mut V, map: &mut BTreeMap<u32, u32>| {
            if let V::M(s, _) = v {
                let n = map.len() as u32;
                *s = *map.entry(*s).or_insert(n);
            }
        };
        for r in &mut self.regs {
            visit(r, &mut map);
        }
        for (_, v) in self.mem.values_mut() {
            visit(v, &mut map);
        }
        let doms = map
            .iter()
            .map(|(old, new)| (*new, self.doms.get(old).copied().unwrap_or(Dom::ALL)))
            .collect();
        self.doms = doms;
        self.next = map.len() as u32;
        self
    }

    /// What `self` and `o` both hold; `ctl` is the joined control state.
    #[must_use]
    pub fn join(&self, o: &State<C>, ctl: C) -> State<C> {
        let mut s = self.clone();
        for (k, (a, b)) in s.regs.iter_mut().zip(&o.regs).enumerate() {
            if a == b {
                continue;
            }
            let narrow = regs::DECLS[k].width.bits() <= 8;
            let va = a.values(|x| self.dom(x));
            let vb = b.values(|x| o.dom(x));
            *a = match (narrow, va, vb) {
                (true, Some(x), Some(y)) if x.len() + y.len() <= JOIN_SET_MAX => {
                    let mut d = Dom::NONE;
                    for v in x.into_iter().chain(y) {
                        d.insert(v as u8);
                    }
                    let sym = s.next.max(o.next);
                    s.next = sym + 1;
                    s.doms.insert(sym, d);
                    V::sym(sym)
                }
                _ => V::T,
            };
        }
        let keys: Vec<Cell> = s.mem.keys().chain(o.mem.keys()).copied().collect();
        for k in keys {
            let v = match (self.mem.get(&k), o.mem.get(&k)) {
                (Some(a), Some(b)) if a == b => a.clone(),
                (Some((addr, _)), _) | (_, Some((addr, _))) => (*addr, V::T),
                (None, None) => continue,
            };
            s.mem.insert(k, v);
        }
        s.lost |= o.lost;
        s.ctl = ctl;
        for (k, d) in &o.doms {
            let e = s.doms.entry(*k).or_insert(*d);
            *e = e.or(*d);
        }
        s.next = s
            .next
            .max(o.next)
            .max(s.doms.keys().max().map_or(0, |m| m + 1));
        let common = s
            .frames
            .iter()
            .rev()
            .zip(o.frames.iter().rev())
            .take_while(|(a, b)| a == b)
            .count();
        s.frames.drain(..s.frames.len() - common);
        s.canonical()
    }
}

/// A RAM store a block made with a known address: the CPU address, the
/// cell and the byte when known.
pub type RamStore = (u16, Cell, Option<u8>);
type Successor<C> = (Option<u64>, State<C>);

/// What running a block gave.
#[derive(Debug)]
pub struct Step<C> {
    /// The successors: target (`None` when not known) and state.
    pub next: Vec<Successor<C>>,
    /// RAM stores with a known address.
    pub stores: Vec<RamStore>,
    /// An access switched the control state with data not known.
    pub ctl_lost: bool,
}

fn mask(w: Width) -> u32 {
    if w.bits() >= 32 {
        u32::MAX
    } else {
        (1u32 << w.bits()) - 1
    }
}

/// What a block runs against: the machine and the RAM loaded before RESET.
pub struct Cx<'a, M: Machine> {
    /// The machine.
    pub m: &'a M,
    /// RAM before RESET.
    pub init: &'a InitRam,
}

impl<M: Machine> Cx<'_, M> {
    /// The byte page `p` gives at `a` on path `st`, when discovery knows it.
    fn read_in(&self, st: &State<M::Ctl>, ctl: &M::Ctl, p: PageMap, a: u16) -> Option<V> {
        let (src, off) = p.at(a);
        match self.m.source_kind(src) {
            SourceKind::Ram => st.cell((src, off), self.init),
            SourceKind::Rom => self
                .m
                .rom(src)
                .and_then(|r| r.get(off as usize))
                .map(|b| V::K(u32::from(*b))),
            SourceKind::Io => self.m.quiet_read(ctl, a).map(|b| V::K(u32::from(b))),
            SourceKind::Open => None,
        }
    }

    fn read(&self, st: &mut State<M::Ctl>, a: u16, bits: u32) -> V {
        let ctl = st.ctl.clone();
        let vals: Vec<Option<V>> = self
            .m
            .page_candidates(&ctl, (a >> 8) as u8)
            .into_iter()
            .map(|p| self.read_in(st, &ctl, p, a))
            .collect();
        match vals.as_slice() {
            [Some(v)] => v.clone(),
            [first, ..] if first.is_some() && vals.iter().all(|v| v == first) => {
                first.clone().unwrap_or(V::T)
            }
            _ => st.fresh(bits),
        }
    }

    fn load(&self, st: &mut State<M::Ctl>, addr: &V, w: Width) -> V {
        let bits = w.bits();
        if bits != 8 {
            return V::T;
        }
        match addr {
            V::K(a) => self.read(st, *a as u16, bits),
            V::M(s, f) => {
                let d = st.dom(*s);
                let mut out = [0u32; 256];
                for i in d.iter() {
                    match self.read(st, f[usize::from(i)] as u16, bits) {
                        V::K(v) => out[usize::from(i)] = v,
                        _ => return st.fresh(bits),
                    }
                }
                lift(&[&V::M(*s, std::rc::Rc::new(out))], &|_| d, &|a| a[0])
            }
            V::T => st.fresh(bits),
        }
    }

    /// The cells a write to `a` may land in: the write page, and every RAM
    /// candidate of the page when its window is not known.
    fn write_cells(&self, ctl: &M::Ctl, a: u16) -> Vec<Cell> {
        let page = (a >> 8) as u8;
        let mut out: Vec<Cell> = self
            .m
            .write_page(ctl, page)
            .map(|p| p.at(a))
            .into_iter()
            .collect();
        let cands = self.m.page_candidates(ctl, page);
        if cands.len() > 1 {
            out.extend(
                cands
                    .into_iter()
                    .filter(|p| self.m.source_kind(p.src) == SourceKind::Ram)
                    .map(|p| p.at(a)),
            );
        }
        out.sort_unstable();
        out.dedup();
        out
    }

    /// The byte a ROM drives at `a` in `ctl`, when exactly one does.
    fn rom_byte(&self, ctl: &M::Ctl, a: u16) -> Option<u8> {
        let p = self.m.read_page(ctl, (a >> 8) as u8);
        let (src, off) = p.at(a);
        (self.m.source_kind(src) == SourceKind::Rom)
            .then(|| self.m.rom(src).and_then(|r| r.get(off as usize)).copied())
            .flatten()
    }

    fn store(&self, st: &mut State<M::Ctl>, a: u16, v: &V, out: &mut Step<M::Ctl>, strong: bool) {
        let k = if strong { v.k().map(|x| x as u8) } else { None };
        let cells = self.write_cells(&st.ctl, a);
        let sure = strong && cells.len() == 1;
        for cell in cells {
            out.stores.push((a, cell, if strong { k } else { None }));
            st.mem
                .insert(cell, (a, if sure { v.clone() } else { V::T }));
        }
    }
}

/// The bus cycles of a block so far, for [`BusCycle`]'s context.
struct Bus {
    index: u8,
    prev_write: bool,
}

impl Bus {
    fn cycle<M: Machine>(
        &mut self,
        cx: &Cx<'_, M>,
        st: &mut State<M::Ctl>,
        addr: u16,
        write: bool,
        data: Option<u8>,
        out: &mut Step<M::Ctl>,
    ) {
        let rom = if write {
            cx.rom_byte(&st.ctl, addr)
        } else {
            None
        };
        let r = cx.m.access(
            &st.ctl,
            BusCycle {
                addr,
                write,
                data,
                index: self.index,
                prev_write: self.prev_write,
                rom,
            },
        );
        out.ctl_lost |= r.lost;
        st.ctl = r.ctl;
        self.index = self.index.saturating_add(1);
        self.prev_write = write;
    }
}

/// Runs `block` on `st`.
#[must_use]
pub fn step<M: Machine>(cx: &Cx<'_, M>, block: &Block, st: &State<M::Ctl>) -> Step<M::Ctl> {
    let mut cur = st.clone();
    let mut bus = Bus {
        index: block.len.max(1) as u8,
        prev_write: false,
    };
    let mut vals: Vec<V> = Vec::with_capacity(block.insts.len());
    let mut writes: Vec<(usize, V)> = Vec::new();
    let mut out = Step {
        next: Vec::new(),
        stores: Vec::new(),
        ctl_lost: false,
    };
    for inst in &block.insts {
        let width = inst.width.unwrap_or(Width::W1);
        let wm = mask(width);
        let v = |x: relift_ir::Value| vals.get(x.index()).cloned().unwrap_or(V::T);
        let wof = |x: relift_ir::Value| block.width_of(x).unwrap_or(Width::W1);
        let doms = cur.doms.clone();
        let dom = move |s: u32| doms.get(&s).copied().unwrap_or(Dom::ALL);
        let r = match &inst.op {
            Op::Const(c) => V::K((c.get() as u32) & wm),
            Op::Get(reg) => match &cur.regs[reg.index()] {
                V::T => {
                    let f = cur.fresh(width.bits());
                    cur.regs[reg.index()] = f.clone();
                    f
                }
                x => x.clone(),
            },
            Op::Set(reg, x) => {
                writes.push((reg.index(), v(*x)));
                V::T
            }
            Op::Un(op, a) => lift(&[&v(*a)], &dom, &|a| {
                eval_un(*op, u128::from(a[0]), width) as u32
            }),
            Op::Bin(op, a, b) => lift(&[&v(*a), &v(*b)], &dom, &|a| {
                eval_bin(*op, u128::from(a[0]), u128::from(a[1]), width) as u32 & wm
            }),
            Op::Cmp(op, a, b) => {
                let w = wof(*a);
                lift(&[&v(*a), &v(*b)], &dom, &|a| {
                    u32::from(eval_cmp(*op, u128::from(a[0]), u128::from(a[1]), w))
                })
            }
            Op::Select(c, a, b) => match v(*c) {
                V::K(0) => v(*b),
                V::K(_) => v(*a),
                cv => {
                    let (x, y) = (v(*a), v(*b));
                    if x == y {
                        x
                    } else {
                        lift(&[&cv, &x, &y], &dom, &|a| {
                            if a[0] != 0 { a[1] } else { a[2] }
                        })
                    }
                }
            },
            Op::Ext(kind, a) => {
                let from = wof(*a);
                lift(&[&v(*a)], &dom, &|x| match kind {
                    ExtKind::Zero => x[0],
                    ExtKind::Sign => {
                        let s = 32 - from.bits().min(32);
                        (((x[0] << s) as i32 >> s) as u32) & wm
                    }
                })
            }
            Op::Extract(a, lo) => {
                let lo = u32::from(*lo);
                lift(&[&v(*a)], &dom, &|x| (x[0] >> lo) & wm)
            }
            Op::Concat(h, l) => {
                let lw = wof(*l).bits();
                lift(&[&v(*h), &v(*l)], &dom, &|x| ((x[0] << lw) | x[1]) & wm)
            }
            Op::Load { addr, .. } | Op::IoLoad { addr, .. } => {
                let av = v(*addr);
                let r = cx.load(&mut cur, &av, width);
                match av {
                    V::K(a) => {
                        let data = r.k().map(|x| x as u8);
                        bus.cycle(cx, &mut cur, a as u16, false, data, &mut out);
                    }
                    _ => {
                        bus.index = bus.index.saturating_add(1);
                        bus.prev_write = false;
                    }
                }
                r
            }
            Op::Store { addr, value, .. } | Op::IoStore { addr, value, .. } => {
                let (av, vv) = (v(*addr), v(*value));
                match &av {
                    V::K(a) => {
                        let a = *a as u16;
                        cx.store(&mut cur, a, &vv, &mut out, true);
                        bus.cycle(cx, &mut cur, a, true, vv.k().map(|x| x as u8), &mut out);
                    }
                    V::M(s, f) => {
                        bus.index = bus.index.saturating_add(1);
                        bus.prev_write = true;
                        let d = cur.dom(*s);
                        for i in d.iter() {
                            let at = f[usize::from(i)] as u16;
                            let value = match &vv {
                                V::K(k) => Some(*k as u8),
                                V::M(t, g) if t == s => Some(g[usize::from(i)] as u8),
                                _ => None,
                            };
                            for cell in cx.write_cells(&cur.ctl, at) {
                                out.stores.push((at, cell, value));
                                cur.mem.insert(cell, (at, V::T));
                            }
                        }
                    }
                    V::T => {
                        bus.index = bus.index.saturating_add(1);
                        bus.prev_write = true;
                        cur.mem.clear();
                        cur.lost = true;
                    }
                }
                V::T
            }
            _ => V::T,
        };
        vals.push(r);
    }
    for (i, x) in writes {
        cur.regs[i] = x;
    }
    if cur.mem.len() > MEM_MAX {
        cur.mem.retain(|_, (a, _)| (0x0200..0x0400).contains(a));
        cur.lost = true;
    }
    let get = |x: relift_ir::Value| vals.get(x.index()).cloned().unwrap_or(V::T);
    match block.exit.next {
        Next::Const(t) => out.next.push((Some(t), cur)),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => match get(cond) {
            V::K(0) => out.next.push((Some(not_taken), cur)),
            V::K(_) => out.next.push((Some(taken), cur)),
            V::M(s, f) => {
                let d = cur.dom(s);
                let (mut yes, mut no) = (Dom::NONE, Dom::NONE);
                for i in d.iter() {
                    if f[usize::from(i)] != 0 {
                        yes.insert(i);
                    } else {
                        no.insert(i);
                    }
                }
                for (t, dd) in [(taken, yes), (not_taken, no)] {
                    if !dd.is_empty() {
                        let mut c = cur.clone();
                        c.doms.insert(s, dd);
                        out.next.push((Some(t), c));
                    }
                }
            }
            V::T => {
                out.next.push((Some(taken), cur.clone()));
                out.next.push((Some(not_taken), cur));
            }
        },
        Next::Dynamic(x) => match get(x) {
            V::K(t) => out.next.push((Some(u64::from(t)), cur)),
            V::M(s, f) => {
                let d = cur.dom(s);
                let mut seen = std::collections::BTreeSet::new();
                for i in d.iter() {
                    let t = f[usize::from(i)];
                    if seen.insert(t) {
                        let mut c = cur.clone();
                        let mut one = Dom::NONE;
                        for j in d.iter() {
                            if f[usize::from(j)] == t {
                                one.insert(j);
                            }
                        }
                        c.doms.insert(s, one);
                        out.next.push((Some(u64::from(t)), c));
                    }
                }
            }
            V::T => out.next.push((None, cur)),
        },
    }
    for (_, s) in &mut out.next {
        if s.frames.len() > FRAMES {
            s.frames.remove(0);
        }
    }
    out
}
