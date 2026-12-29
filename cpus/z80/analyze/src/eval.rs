use std::collections::HashMap;

use relift_cpu_z80::{PORT_IN, PORT_OUT, regs};
use relift_ir::{BinOp, Block, Endian, Flow, Next, Op, Reg, Width};

use crate::image::{Byte, Machine, MapperReg};
use crate::state::State;
use crate::val::{self, Abs};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub(crate) enum Src {
    Reg(Reg),
    Cell(u16),
}

#[derive(Default)]
pub(crate) struct Facts {
    pub cells: HashMap<u16, Abs>,
    pub irq_cells: HashMap<u16, Abs>,
    pub irq_words: HashMap<u16, Abs>,
    pub word_wild: bool,
    pub words: HashMap<u16, Abs>,
    pub bytes: HashMap<u16, Abs>,
    pub cold: std::collections::HashSet<u16>,
}

const WORD_FORK_MAX: usize = 32;

#[derive(Debug)]
pub(crate) enum Need {
    Fork(Src, Vec<u32>),
    Word([u16; 2], Vec<u32>),
    Split(Src, Vec<u32>),
}

#[derive(Clone, Debug)]
pub(crate) enum Exit {
    To(u64),
    Select {
        cond: Abs,
        taken: u64,
        not_taken: u64,
    },
    Dyn(Abs),
}

pub(crate) struct Done {
    pub state: State,
    pub exit: Exit,
    pub flow: Flow,
    pub flag_leaf: Option<Src>,
    pub wrote_flags: bool,
    pub stores: Vec<(u16, Abs, bool)>,
    pub words: Vec<(u16, Abs)>,
    pub reads: Vec<u16>,
    pub lost_store: bool,
    pub dead: bool,
    pub hint: Option<Need>,
    pub touch: bool,
}

#[derive(Clone, Copy, PartialEq, Eq)]
struct Leaves {
    n: u8,
    s: [Src; LEAVES],
}

const LEAVES: usize = 4;

impl Leaves {
    const NONE: Leaves = Leaves {
        n: 0,
        s: [Src::Cell(0); LEAVES],
    };

    fn one(s: Src) -> Leaves {
        let mut l = Leaves::NONE;
        l.s[0] = s;
        l.n = 1;
        l
    }

    fn iter(&self) -> impl Iterator<Item = &Src> {
        self.s[..usize::from(self.n)].iter()
    }

    fn len(&self) -> usize {
        usize::from(self.n)
    }
}

#[derive(Clone)]
struct V {
    a: Abs,
    leaves: Leaves,
    direct: bool,
}

fn leaves_of(vs: &[&V]) -> Leaves {
    let mut out = Leaves::NONE;
    for v in vs {
        for l in v.leaves.iter() {
            if usize::from(out.n) < LEAVES && !out.iter().any(|x| x == l) {
                out.s[usize::from(out.n)] = *l;
                out.n += 1;
            }
        }
    }
    out
}

fn is_flag(r: Reg) -> bool {
    r.index() >= regs::FS.index() && r.index() <= regs::FC.index()
}

pub(crate) fn read_cell(st: &State, facts: &Facts, c: u16, reads: &mut Vec<u16>) -> Abs {
    let live = st
        .sp()
        .is_some_and(|sp| st.in_ram(sp) && c >= st.ram_cell(sp));
    let exposed = !st.irq && !(live && st.ram.contains_key(c));
    let irq = exposed.then(|| facts.irq_cells.get(&c)).flatten();
    match st.ram.get(c) {
        Some(v) => {
            if exposed {
                reads.push(c);
            }
            match irq {
                Some(i) => v.join(i),
                None => v.clone(),
            }
        }
        None => {
            reads.push(c);
            match facts.cells.get(&c) {
                Some(v) => v.clone(),
                None if facts.cold.contains(&c) => Abs::T,
                None => Abs::B,
            }
        }
    }
}

const SPLIT_MAX: usize = 1024;

pub(crate) fn run(
    img: &dyn Machine,
    facts: &Facts,
    block: &Block,
    st: &State,
) -> Result<Done, Need> {
    let mut budget = SPLIT_MAX;
    run_split(img, facts, block, st, &mut budget)
}

fn run_split(
    img: &dyn Machine,
    facts: &Facts,
    block: &Block,
    st: &State,
    budget: &mut usize,
) -> Result<Done, Need> {
    let first = run_once(img, facts, block, st, None);
    let split = match &first {
        Ok(d) => match &d.hint {
            Some(Need::Split(src, elems)) if decorrelated(st, &d.state, elems.len()) => {
                Some((*src, elems.clone()))
            }
            _ => None,
        },
        Err(_) => None,
    };
    let first = match split {
        Some((src, elems)) => Err(Need::Split(src, elems)),
        None => first,
    };
    match first {
        Err(Need::Split(src, elems)) => {
            if elems.len() > *budget {
                let mut s = st.clone();
                force(&mut s, src, Abs::T);
                return run_split(img, facts, block, &s, budget);
            }
            *budget -= elems.len();
            let mut out: Option<Done> = None;
            for v in &elems {
                let mut s = st.clone();
                force(&mut s, src, Abs::K(*v));
                let d = run_split(img, facts, block, &s, budget)?;
                out = Some(match out {
                    None => d,
                    Some(o) => match merge(o, d) {
                        Some(m) => m,
                        None => return Err(Need::Fork(src, elems)),
                    },
                });
            }
            out.ok_or(Need::Fork(src, elems))
        }
        r => r,
    }
}

fn decorrelated(before: &State, after: &State, n: usize) -> bool {
    before
        .regs
        .iter()
        .zip(&after.regs)
        .enumerate()
        .any(|(i, (b, a))| {
            let flag = (regs::FS.index()..=regs::FC.index()).contains(&i);
            !flag && a != b && a.elems().is_some_and(|e| e.len() > n)
        })
}

pub(crate) fn force(st: &mut State, src: Src, v: Abs) {
    match src {
        Src::Reg(r) => st.regs[r.index()] = v,
        Src::Cell(c) => st.ram.insert(c, v),
    }
}

fn merge(a: Done, b: Done) -> Option<Done> {
    let exit = match (&a.exit, &b.exit) {
        (Exit::To(x), Exit::To(y)) if x == y => Exit::To(*x),
        (Exit::Dyn(x), Exit::Dyn(y)) if x.k().is_none() && y.k().is_none() => Exit::Dyn(x.join(y)),
        (
            Exit::Select {
                cond: c1,
                taken: t1,
                not_taken: n1,
            },
            Exit::Select {
                cond: c2,
                taken: t2,
                not_taken: n2,
            },
        ) if t1 == t2 && n1 == n2 => Exit::Select {
            cond: c1.join(c2),
            taken: *t1,
            not_taken: *n1,
        },
        _ => return None,
    };
    if a.state.banks != b.state.banks || a.state.ctl != b.state.ctl {
        return None;
    }
    let mut stores = a.stores;
    stores.extend(b.stores);
    let mut words = a.words;
    words.extend(b.words);
    let mut reads = a.reads;
    reads.extend(b.reads);
    Some(Done {
        state: a.state.join(&b.state),
        exit,
        flow: a.flow,
        flag_leaf: if a.flag_leaf == b.flag_leaf {
            a.flag_leaf
        } else {
            None
        },
        wrote_flags: a.wrote_flags || b.wrote_flags,
        stores,
        words,
        reads,
        lost_store: a.lost_store || b.lost_store,
        dead: a.dead || b.dead,
        hint: None,
        touch: a.touch || b.touch,
    })
}

pub(crate) fn run_with_word(
    img: &dyn Machine,
    facts: &Facts,
    block: &Block,
    st: &State,
    cells: [u16; 2],
    word: u32,
) -> Result<Done, Need> {
    run_once(img, facts, block, st, Some((cells, word)))
}

type WordRead = Option<([u16; 2], u32)>;

fn run_once(
    img: &dyn Machine,
    facts: &Facts,
    block: &Block,
    st: &State,
    word_read: WordRead,
) -> Result<Done, Need> {
    let mut vals: Vec<V> = Vec::with_capacity(block.insts.len());
    let mut out = st.clone();
    let mut writes: Vec<(Reg, V)> = Vec::new();
    let mut stores = Vec::new();
    let mut words = Vec::new();
    let mut reads = Vec::new();
    let mut lost_store = false;
    let mut dead = false;
    let mut hint: Option<Need> = None;
    let mut touch = false;
    let guarded = |at: u16, s: &State| -> bool {
        block.exit.flow != Flow::Return
            && s.guard
                .is_some_and(|g| s.in_ram(at) && g.contains(&s.ram_cell(at)))
    };
    let mut last_store: Option<(u16, Abs)> = None;
    let k = |a: Abs| V {
        a,
        leaves: Leaves::NONE,
        direct: false,
    };
    let fork_on = |v: &V, out: &State| -> Option<Need> {
        for l in v.leaves.iter() {
            let cur = match l {
                Src::Reg(r) => st.reg(*r).clone(),
                Src::Cell(c) => {
                    let mut scratch = Vec::new();
                    read_cell(out, facts, *c, &mut scratch)
                }
            };
            if let Some(e) = cur.elems().filter(|e| e.len() > 1) {
                return Some(Need::Fork(*l, e));
            }
        }
        None
    };
    let shared = |a: &V, b: &V| -> Option<Need> {
        for l in a.leaves.iter() {
            if b.leaves.iter().any(|x| x == l) {
                let cur = match l {
                    Src::Reg(r) => st.reg(*r).clone(),
                    Src::Cell(c) => {
                        let mut scratch = Vec::new();
                        read_cell(st, facts, *c, &mut scratch)
                    }
                };
                if let Some(e) = cur.elems().filter(|e| e.len() > 1) {
                    return Some(Need::Split(*l, e));
                }
            }
        }
        None
    };
    for inst in &block.insts {
        let w = inst.width.unwrap_or(Width::W8);
        let get = |x: &relift_ir::Value| -> &V { &vals[x.index()] };
        let v = match &inst.op {
            Op::Const(c) => k(Abs::K(c.get() as u32)),
            Op::Get(r) => {
                let a = st.reg(*r).clone();
                let leaves = if a.k().is_some() {
                    Leaves::NONE
                } else {
                    Leaves::one(Src::Reg(*r))
                };
                V {
                    a,
                    leaves,
                    direct: true,
                }
            }
            Op::Set(r, x) => {
                writes.push((*r, get(x).clone()));
                k(Abs::T)
            }
            Op::Un(op, x) => {
                let x = get(x);
                V {
                    a: val::un(*op, &x.a, w),
                    leaves: x.leaves,
                    direct: false,
                }
            }
            Op::Bin(op, x, y) => {
                let (a, b) = (get(x), get(y));
                if x != y && hint.is_none() {
                    hint = shared(a, b);
                }
                let same = a.a.k().is_none()
                    && (x == y
                        || (a.direct && b.direct && a.leaves == b.leaves && a.leaves.len() == 1));
                V {
                    a: if same {
                        match op {
                            BinOp::Xor | BinOp::Sub => Abs::K(0),
                            BinOp::And | BinOp::Or => a.a.clone(),
                            _ => val::bin_same(*op, &a.a, w),
                        }
                    } else {
                        val::bin(*op, &a.a, &b.a, w)
                    },
                    leaves: leaves_of(&[a, b]),
                    direct: false,
                }
            }
            Op::Cmp(op, a, b) => {
                let wa = op_width(block, a);
                let (a, b) = (get(a), get(b));
                if hint.is_none() {
                    hint = shared(a, b);
                }
                V {
                    a: val::cmp(*op, &a.a, &b.a, wa),
                    leaves: leaves_of(&[a, b]),
                    direct: false,
                }
            }
            Op::Select(c, a, b) => {
                let (c, a, b) = (get(c), get(a), get(b));
                let r = val::select(&c.a, &a.a, &b.a);
                let leaves = match c.a {
                    Abs::K(_) => leaves_of(&[a, b]),
                    _ => leaves_of(&[c, a, b]),
                };
                V {
                    a: r,
                    leaves,
                    direct: false,
                }
            }
            Op::Ext(kind, x) => {
                let from = op_width(block, x);
                let x = get(x);
                V {
                    a: val::ext(*kind, &x.a, from, w),
                    leaves: x.leaves,
                    direct: false,
                }
            }
            Op::Extract(x, lo) => {
                let x = get(x);
                V {
                    a: val::extract(&x.a, *lo, w),
                    leaves: x.leaves,
                    direct: false,
                }
            }
            Op::Concat(hi, lo) => {
                let lw = op_width(block, lo);
                let (h, l) = (get(hi), get(lo));
                if hint.is_none() {
                    hint = shared(h, l);
                }
                V {
                    a: val::concat(&h.a, &l.a, lw, w),
                    leaves: leaves_of(&[h, l]),
                    direct: false,
                }
            }
            Op::Load { addr, endian, .. } | Op::IoLoad { addr, endian, .. } => {
                let av = get(addr).clone();
                let n = w.bytes().unwrap_or(1);
                match av.a {
                    Abs::K(a) => {
                        touch |= (0..n).any(|i| guarded((a as u16).wrapping_add(i as u16), &out));
                        let v = load(
                            img,
                            facts,
                            &out,
                            (a as u16, n, *endian),
                            &mut reads,
                            word_read,
                        )?;
                        for i in 0..n {
                            if let Some(b) = img.read_select((a as u16).wrapping_add(i as u16)) {
                                out.banks[2] = Abs::K(b);
                            }
                        }
                        v
                    }
                    Abs::S(_) => match fork_on(&av, &out) {
                        Some(need) => return Err(need),
                        None => k(Abs::T),
                    },
                    Abs::T => k(Abs::T),
                    Abs::B => {
                        dead = true;
                        k(Abs::B)
                    }
                }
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
                let av = get(addr).clone();
                let x = get(value).clone();
                let n = block.width_of(*value).and_then(Width::bytes).unwrap_or(1);
                match av.a {
                    Abs::K(a) => {
                        for i in 0..n {
                            let at = (a as u16).wrapping_add(i as u16);
                            let sh = match endian {
                                Endian::Little => 8 * i,
                                Endian::Big => 8 * (n - 1 - i),
                            };
                            let byte = val::extract(&x.a, sh as u8, Width::W8);
                            let bv = V {
                                a: byte,
                                leaves: x.leaves,
                                direct: false,
                            };
                            if bv.a == Abs::B && img.mapper_write(&out, at).is_some() {
                                dead = true;
                            }
                            let bv = if bv.a.is_set() && img.mapper_write(&out, at).is_some() {
                                match fork_on(&bv, &out) {
                                    Some(need) => return Err(need),
                                    None => V { a: Abs::T, ..bv },
                                }
                            } else {
                                bv
                            };
                            touch |= guarded(at, &out);
                            store_byte(img, &mut out, at, &bv, &mut stores);
                            if out.in_ram(at) {
                                let c = out.ram_cell(at);
                                if let Some((pc, pa)) = &last_store
                                    && c == pc.wrapping_add(1)
                                    && let (Some(lo), Some(hi)) = (pa.k(), bv.a.k())
                                {
                                    words.push((*pc, Abs::K(lo | hi << 8)));
                                    let n = stores.len();
                                    if n >= 2 {
                                        stores[n - 1].2 = true;
                                        stores[n - 2].2 = true;
                                    }
                                }
                                last_store = Some((c, bv.a.clone()));
                            }
                        }
                    }
                    Abs::S(_) => match fork_on(&av, &out) {
                        Some(need) => return Err(need),
                        None => lost_store = true,
                    },
                    Abs::T => lost_store = true,
                    Abs::B => dead = true,
                }
                k(Abs::T)
            }
            Op::Intrinsic(call) if matches!(call.name, PORT_IN | PORT_OUT) => {
                let by_low = if call.name == PORT_IN {
                    img.port_read_low_byte()
                } else {
                    img.port_low_byte()
                };
                let low = |x: &relift_ir::Value| val::extract(&get(x).a, 0, Width::W8).k();
                let port = call.args.first().and_then(|x| {
                    low(x).or_else(|| match block.insts.get(x.index())?.op {
                        Op::Concat(_, lo) if by_low && op_width(block, &lo).bits() >= 8 => low(&lo),
                        _ => None,
                    })
                });
                let reg = port.and_then(|p| img.port_reg(p as u8));
                match (call.name, reg, call.args.get(1)) {
                    (PORT_OUT, Some(reg), Some(x)) => {
                        let x = get(x).clone();
                        if x.a.is_set()
                            && let Some(need) = fork_on(&x, &out)
                        {
                            return Err(need);
                        }
                        let v = if x.a.k().is_some() { x.a } else { Abs::T };
                        match reg {
                            MapperReg::Bank(s) => {
                                out.banks[s] = v;
                                out.note_bank(s);
                            }
                            MapperReg::Control => {
                                out.ctl = v;
                                out.note_bank(4);
                            }
                        }
                        k(Abs::T)
                    }
                    (PORT_OUT, None, _) if img.port_low_byte() && port.is_none() => {
                        out.banks = [Abs::T, Abs::T, Abs::T, Abs::T];
                        out.ctl = Abs::T;
                        for slot in 0..=4 {
                            out.note_bank(slot);
                        }
                        k(Abs::T)
                    }
                    (PORT_IN, Some(MapperReg::Control), _) => k(out.ctl.clone()),
                    (PORT_IN, Some(MapperReg::Bank(s)), _) => k(out.banks[s].clone()),
                    _ => k(Abs::T),
                }
            }
            _ => k(Abs::T),
        };
        vals.push(v);
    }
    let mut flag_leaf = None;
    let mut wrote_flags = false;
    for (r, v) in &mut writes {
        if v.a.is_set() && is_flag(*r) {
            v.a = Abs::T;
        }
        if is_flag(*r) {
            wrote_flags = true;
            if v.a == Abs::T {
                let t: Vec<Src> = v
                    .leaves
                    .iter()
                    .copied()
                    .filter(|l| match l {
                        Src::Reg(x) => st.reg(*x) == &Abs::T && block.regs.width(*x) == Width::W8,
                        Src::Cell(_) => true,
                    })
                    .collect();
                if t.len() == 1 && v.leaves.len() == 1 {
                    flag_leaf = Some(t[0]);
                }
            }
        }
    }
    if lost_store && !out.code_cells.is_empty() {
        out.code_cells = Default::default();
    }
    if out.eff.is_some() {
        let set: Vec<usize> = writes.iter().map(|(r, _)| r.index()).collect();
        let cells: Vec<u16> = stores.iter().map(|s: &(u16, Abs, bool)| s.0).collect();
        out.note(&set, &cells, lost_store);
    }
    for (r, v) in writes {
        out.regs[r.index()] = v.a;
    }
    let exit = match block.exit.next {
        Next::Const(n) => Exit::To(n),
        Next::Select {
            cond,
            taken,
            not_taken,
        } => {
            let c = &vals[cond.index()];
            if c.a == Abs::B {
                dead = true;
            }
            match c.a {
                Abs::K(1) => Exit::To(taken),
                Abs::K(_) => Exit::To(not_taken),
                _ => Exit::Select {
                    cond: c.a.clone(),
                    taken,
                    not_taken,
                },
            }
        }
        Next::Dynamic(x) => {
            let t = &vals[x.index()];
            if t.a.is_set()
                && let Some(need) = fork_on(t, &out)
            {
                return Err(need);
            }
            if t.a == Abs::B {
                dead = true;
            }
            match &t.a {
                Abs::K(n) => Exit::To(u64::from(*n)),
                a => Exit::Dyn(a.clone()),
            }
        }
    };
    Ok(Done {
        state: out,
        exit,
        flow: block.exit.flow,
        flag_leaf,
        wrote_flags,
        stores,
        words,
        reads,
        lost_store,
        dead,
        hint,
        touch,
    })
}

fn op_width(block: &Block, v: &relift_ir::Value) -> Width {
    block.width_of(*v).unwrap_or(Width::W8)
}

fn load(
    img: &dyn Machine,
    facts: &Facts,
    st: &State,
    access: (u16, u32, Endian),
    reads: &mut Vec<u16>,
    word_read: WordRead,
) -> Result<V, Need> {
    let (a, n, endian) = access;
    let mut acc = Abs::K(0);
    let mut leaves = Leaves::NONE;
    for i in 0..n {
        let at = a.wrapping_add(i as u16);
        let b = match img.locate(st, at) {
            Byte::Rom(off) => Abs::K(u32::from(img.rom_byte(off))),
            Byte::Cart(off) => Abs::K(u32::from(img.cart_byte(off))),
            Byte::Bios(off) => Abs::K(u32::from(img.bios_byte(off))),
            Byte::Value(v) => Abs::K(u32::from(v)),
            Byte::Ram(c) => {
                if let Some((cells, word)) = word_read
                    && let Some(i) = cells.iter().position(|cell| *cell == c)
                {
                    reads.push(c);
                    Abs::K((word >> (8 * i)) & 0xFF)
                } else {
                    if !st.ram.contains_key(c) {
                        for delta in [0, 1] {
                            let lo = c.wrapping_sub(delta);
                            let check_hi = lo.wrapping_add(1);
                            if !facts.words.contains_key(&lo) {
                                continue;
                            }
                            let hi = if img.static_copies() {
                                let word_at = at.wrapping_sub(delta);
                                if img.locate(st, word_at) != Byte::Ram(lo)
                                    || img.locate(st, word_at.wrapping_add(1))
                                        != Byte::Ram(check_hi)
                                {
                                    continue;
                                }
                                check_hi
                            } else {
                                st.ram_cell(check_hi)
                            };
                            if !st.ram.contains_key(lo)
                                && !st.ram.contains_key(check_hi)
                                && facts.cells.get(&c).is_some_and(Abs::is_set)
                                && let Some(ws) = word_values(facts, lo, hi)
                            {
                                return Err(Need::Word([lo, hi], ws));
                            }
                        }
                    }
                    let v = read_cell(st, facts, c, reads);
                    if v.k().is_none() && leaves.len() < LEAVES {
                        leaves.s[leaves.len()] = Src::Cell(c);
                        leaves.n += 1;
                    }
                    v
                }
            }
            Byte::Unknown => Abs::T,
        };
        let sh = match endian {
            Endian::Little => 8 * i,
            Endian::Big => 8 * (n - 1 - i),
        };
        let wide = Width::new(8 * n);
        let shifted = val::bin(
            relift_ir::BinOp::Shl,
            &val::ext(relift_ir::ExtKind::Zero, &b, Width::W8, wide),
            &Abs::K(sh),
            wide,
        );
        acc = val::bin(relift_ir::BinOp::Or, &acc, &shifted, wide);
    }
    Ok(V {
        a: acc,
        leaves,
        direct: n == 1,
    })
}

fn word_values(facts: &Facts, lo: u16, hi: u16) -> Option<Vec<u32>> {
    let mut out = facts.words.get(&lo)?.elems()?;
    let all = |c: u16| facts.cells.get(&c).and_then(Abs::elems);
    let only = |c: u16| facts.bytes.get(&c).map(Abs::elems);
    let mut pairs = |l: Vec<u32>, h: Vec<u32>| -> Option<()> {
        if l.len() * h.len() > WORD_FORK_MAX {
            return None;
        }
        for a in &l {
            for b in &h {
                out.push(a | b << 8);
            }
        }
        Some(())
    };
    if let Some(l) = only(lo) {
        pairs(l?, all(hi)?)?;
    }
    if let Some(h) = only(hi) {
        pairs(all(lo)?, h?)?;
    }
    out.sort_unstable();
    out.dedup();
    (out.len() <= WORD_FORK_MAX).then_some(out)
}

fn store_byte(
    img: &dyn Machine,
    st: &mut State,
    at: u16,
    v: &V,
    stores: &mut Vec<(u16, Abs, bool)>,
) {
    if let Some(reg) = img.mapper_write(st, at) {
        match reg {
            MapperReg::Bank(s) => {
                st.banks[s] = v.a.clone();
                st.note_bank(s);
            }
            MapperReg::Control => {
                st.ctl = v.a.clone();
                st.note_bank(4);
            }
        }
    }
    if st.in_ram(at) {
        let c = st.ram_cell(at);
        st.ram.insert(c, v.a.clone());
        if st.code_cells.contains(&c) {
            std::rc::Rc::make_mut(&mut st.code_cells).remove(&c);
        }
        if v.a != Abs::B {
            stores.push((c, v.a.clone(), false));
        }
    }
}
