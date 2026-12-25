//! Straight-line constant tracking over a function's instructions: the
//! stores of code addresses to vector slots and the arguments of system
//! calls, found where the values are constants and the stack is a known
//! distance from where the run started.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::ops::Range;

use relift_analyze::{Function, Insn};
use relift_cpu_m68k::regs;
use relift_ir::{BinOp, Block, ExtKind, Flow, Next, Op, Reg, UnOp};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum V {
    K(u32),
    Sp(i32),
}

/// A system call site.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct Call {
    pub pc: u32,
    pub trap: u8,
    pub function: Option<u32>,
}

/// A store of a code address to a slot.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct Store {
    pub pc: u32,
    pub slot: u32,
    pub handler: u32,
}

/// A code address a system call is given.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct Given {
    pub pc: u32,
    pub slot: Option<u32>,
    pub handler: u32,
    pub via: &'static str,
}

/// What one function's straight runs showed.
#[derive(Default)]
pub(crate) struct Seen {
    pub calls: Vec<Call>,
    pub stores: Vec<Store>,
    pub given: Vec<Given>,
}

const LOW_SLOTS: Range<u32> = 8..0x400;
const SYSVARS: [(u32, &str); 12] = [
    (0x400, "etv_timer"),
    (0x404, "etv_critic"),
    (0x408, "etv_term"),
    (0x46A, "hdv_init"),
    (0x46E, "swv_vec"),
    (0x472, "hdv_bpb"),
    (0x476, "hdv_rw"),
    (0x47A, "hdv_boot"),
    (0x47E, "hdv_mediach"),
    (0x506, "prv_lsto"),
    (0x50A, "prv_lst"),
    (0x512, "prv_aux"),
];

/// Whether `slot` takes a code address: an exception, interrupt or trap
/// vector, or a system variable that holds a routine.
#[must_use]
pub(crate) fn takes_code(slot: u32) -> bool {
    slot.is_multiple_of(4)
        && (LOW_SLOTS.contains(&slot) || SYSVARS.iter().any(|(a, _)| *a == slot) || slot == 0x456)
}

/// The name of vector or system variable slot `slot`.
#[must_use]
pub fn slot_name(slot: u32) -> String {
    if let Some((_, n)) = SYSVARS.iter().find(|(a, _)| *a == slot) {
        return (*n).to_string();
    }
    match slot {
        0x08 => "bus-error".into(),
        0x0C => "address-error".into(),
        0x10 => "illegal".into(),
        0x14 => "zero-divide".into(),
        0x18 => "chk".into(),
        0x1C => "trapv".into(),
        0x20 => "privilege".into(),
        0x24 => "trace".into(),
        0x28 => "line-a".into(),
        0x2C => "line-f".into(),
        0x60 => "spurious".into(),
        0x68 => "hbl".into(),
        0x70 => "vbl".into(),
        0x64..=0x7C => format!("level{}", (slot - 0x60) / 4),
        0x80..=0xBC => format!("trap{}", (slot - 0x80) / 4),
        0x100..=0x13C => format!("mfp{}", (slot - 0x100) / 4),
        _ => format!("{slot:#x}"),
    }
}

fn mask(bits: u32) -> u32 {
    if bits >= 32 {
        u32::MAX
    } else {
        (1 << bits) - 1
    }
}

struct Run {
    known: HashMap<Reg, V>,
    stack: BTreeMap<i32, (u32, u32)>,
    low: HashMap<u32, u32>,
    start_s: u32,
}

impl Run {
    fn new(start_s: u32) -> Run {
        let mut r = Run {
            known: HashMap::new(),
            stack: BTreeMap::new(),
            low: HashMap::new(),
            start_s,
        };
        r.reset();
        r
    }

    fn reset(&mut self) {
        self.known.clear();
        self.stack.clear();
        self.low.clear();
        self.known.insert(regs::S, V::K(self.start_s));
        self.known.insert(regs::USP, V::Sp(0));
        self.known.insert(regs::ISP, V::Sp(0));
    }

    fn sp(&self) -> Option<i32> {
        let a = self.known.get(&regs::USP).copied();
        let b = self.known.get(&regs::ISP).copied();
        match (self.known.get(&regs::S), a, b) {
            (Some(V::K(0)), Some(V::Sp(d)), _) => Some(d),
            (Some(V::K(_)), _, Some(V::Sp(d))) => Some(d),
            _ => None,
        }
    }

    fn word(&self, at: i32, size: u32) -> Option<u32> {
        match self.stack.get(&at) {
            Some((s, v)) if *s == size => Some(*v),
            _ if size == 4 => {
                let hi = self.word(at, 2)?;
                let lo = self.word(at + 2, 2)?;
                Some(hi << 16 | lo)
            }
            _ => None,
        }
    }
}

fn eval(b: &Block, run: &Run, vals: &[Option<V>], i: usize) -> Option<V> {
    let inst = &b.insts[i];
    let w = inst.width?.bits();
    let get = |v: relift_ir::Value| vals.get(v.index()).copied().flatten();
    let r = match &inst.op {
        Op::Const(c) => V::K(u32::try_from(c.get() & u128::from(mask(w))).ok()?),
        Op::Get(r) => *run.known.get(r)?,
        Op::Un(UnOp::Not, x) => match get(*x)? {
            V::K(v) => V::K(!v & mask(w)),
            V::Sp(_) => return None,
        },
        Op::Bin(op, x, y) => match (op, get(*x)?, get(*y)?) {
            (BinOp::Add, V::K(x), V::K(y)) => V::K(x.wrapping_add(y) & mask(w)),
            (BinOp::Sub, V::K(x), V::K(y)) => V::K(x.wrapping_sub(y) & mask(w)),
            (BinOp::Add, V::Sp(d), V::K(k)) | (BinOp::Add, V::K(k), V::Sp(d)) if w == 32 => {
                V::Sp(d.wrapping_add(k as i32))
            }
            (BinOp::Sub, V::Sp(d), V::K(k)) if w == 32 => V::Sp(d.wrapping_sub(k as i32)),
            (BinOp::And, V::Sp(d), V::K(k)) if w == 32 && k >= 0x00FF_FFFF => V::Sp(d),
            (BinOp::And, V::K(x), V::K(y)) => V::K(x & y),
            (BinOp::Or, V::K(x), V::K(y)) => V::K(x | y),
            (BinOp::Xor, V::K(x), V::K(y)) => V::K(x ^ y),
            _ => return None,
        },
        Op::Ext(kind, x) => {
            let V::K(v) = get(*x)? else { return None };
            let from = b.width_of(*x)?.bits();
            match kind {
                ExtKind::Zero => V::K(v),
                ExtKind::Sign if from >= 32 => V::K(v),
                ExtKind::Sign => {
                    let s = 32 - from;
                    V::K((((v << s) as i32) >> s) as u32 & mask(w))
                }
            }
        }
        Op::Extract(x, lo) => match get(*x)? {
            V::K(v) if *lo < 32 => V::K((v >> lo) & mask(w)),
            V::Sp(d) if *lo == 0 && w == 32 => V::Sp(d),
            _ => return None,
        },
        Op::Concat(h, l) => {
            let (V::K(hv), V::K(lv)) = (get(*h)?, get(*l)?) else {
                return None;
            };
            let lw = b.width_of(*l)?.bits();
            if lw >= 32 {
                return None;
            }
            V::K(((hv << lw) | lv) & mask(w))
        }
        Op::Select(c, x, y) => match get(*c) {
            Some(V::K(0)) => get(*y)?,
            Some(V::K(_)) => get(*x)?,
            _ => {
                let (x, y) = (get(*x)?, get(*y)?);
                if x != y {
                    return None;
                }
                x
            }
        },
        _ => return None,
    };
    Some(r)
}

const GEMDOS: u8 = 1;
const GEM: u8 = 2;
const BIOS: u8 = 13;
const XBIOS: u8 = 14;

/// (offset from the function number, size) of the code pointer argument
/// of a call, and the slot it installs to when the call names one.
fn code_arg(trap: u8, function: u32) -> Option<(i32, i32, &'static str)> {
    match (trap, function) {
        (BIOS, 5) => Some((4, 2, "setexc")),
        (XBIOS, 38) => Some((2, -1, "supexec")),
        (XBIOS, 31) => Some((8, -1, "xbtimer")),
        (XBIOS, 13) => Some((4, 0, "mfpint")),
        (XBIOS, 0) => Some((8, -1, "initmouse")),
        _ => None,
    }
}

/// Reads one function's instructions in order. `module` gives opcode
/// words, `code` is the text, `supervisor` the starting mode.
pub(crate) fn scan(
    f: &Function,
    word_at: &dyn Fn(u32) -> Option<u16>,
    code: &Range<u32>,
    supervisor: bool,
) -> Seen {
    let mut targets: BTreeSet<u64> = BTreeSet::new();
    targets.insert(f.entry);
    for (&pc, i) in &f.insts {
        if let Insn::Lifted(b) = i {
            let end = pc + u64::from(b.len);
            match b.exit.next {
                Next::Const(t) if t != end => {
                    targets.insert(t);
                }
                Next::Select { taken, .. } => {
                    targets.insert(taken);
                }
                _ => {}
            }
        }
    }
    for ts in f.tables.values() {
        targets.extend(ts.iter().copied());
    }
    let mut seen = Seen::default();
    let mut run = Run::new(u32::from(supervisor));
    let mut prev_end: Option<u64> = None;
    for (&pc, i) in &f.insts {
        let Insn::Lifted(b) = i else {
            prev_end = None;
            continue;
        };
        if prev_end != Some(pc) || targets.contains(&pc) {
            run.reset();
        }
        prev_end = Some(pc + u64::from(b.len));
        let at = pc as u32;
        let mut vals: Vec<Option<V>> = Vec::with_capacity(b.insts.len());
        let mut sets: Vec<(Reg, Option<V>)> = Vec::new();
        let mut pushes: Vec<(i32, u32, u32)> = Vec::new();
        let mut lows: Vec<(u32, u32)> = Vec::new();
        for (n, inst) in b.insts.iter().enumerate() {
            let v = eval(b, &run, &vals, n);
            vals.push(v);
            let get = |x: relift_ir::Value| vals.get(x.index()).copied().flatten();
            match &inst.op {
                Op::Set(r, x) => sets.push((*r, get(*x))),
                Op::Store { addr, value, .. } | Op::IoStore { addr, value, .. } => {
                    let size = b.width_of(*value).map_or(0, |w| w.bits() / 8);
                    match (get(*addr), get(*value)) {
                        (Some(V::K(a)), Some(V::K(x))) if size == 2 && takes_code(a & !3) => {
                            if a % 4 == 2
                                && let Some(hi) = run.low.get(&(a - 2)).copied()
                            {
                                let h = hi << 16 | x;
                                if code.contains(&h) && h % 2 == 0 {
                                    seen.stores.push(Store {
                                        pc: at,
                                        slot: a - 2,
                                        handler: h,
                                    });
                                }
                            }
                            lows.push((a, x));
                        }
                        (Some(V::K(a)), Some(V::K(h)))
                            if size == 4 && takes_code(a) && code.contains(&h) && h % 2 == 0 =>
                        {
                            seen.stores.push(Store {
                                pc: at,
                                slot: a,
                                handler: h,
                            });
                        }
                        (Some(V::Sp(d)), Some(V::K(x))) => pushes.push((d, size, x)),
                        (Some(V::Sp(d)), _) => pushes.push((d, 0, 0)),
                        _ => {}
                    }
                }
                _ => {}
            }
        }
        let opcode = word_at(at);
        let is_trap = opcode.is_some_and(|w| w & 0xFFF0 == 0x4E40);
        let line_a = opcode.is_some_and(|w| w & 0xF000 == 0xA000);
        if is_trap {
            let t = (opcode.unwrap_or(0) & 0xF) as u8;
            call(&mut seen, &run, at, t, code);
        } else if line_a {
            seen.calls.push(Call {
                pc: at,
                trap: 0xA,
                function: opcode.map(|w| u32::from(w & 0xFFF)),
            });
        }
        let calls = matches!(b.exit.flow, Flow::Call { .. });
        if calls {
            for r in [0u32, 1, 2]
                .map(regs::dreg)
                .into_iter()
                .chain([0u32, 1].map(regs::areg))
            {
                run.known.remove(&r);
            }
            continue;
        }
        run.low.extend(lows);
        for (d, size, v) in pushes {
            let w = if size == 0 { 4 } else { size as i32 };
            run.stack
                .retain(|k, (s, _)| *k + *s as i32 <= d || *k >= d + w);
            if size != 0 {
                run.stack.insert(d, (size, v));
            }
        }
        for (r, v) in sets {
            match v {
                Some(v) => {
                    run.known.insert(r, v);
                }
                None => {
                    run.known.remove(&r);
                }
            }
        }
    }
    seen
}

fn call(seen: &mut Seen, run: &Run, pc: u32, trap: u8, code: &Range<u32>) {
    let mut function = None;
    if let Some(sp) = run.sp()
        && matches!(trap, GEMDOS | BIOS | XBIOS)
    {
        function = run.word(sp, 2);
        if let Some(f) = function
            && let Some((off, how, via)) = code_arg(trap, f)
            && let Some(h) = run.word(sp + off, 4)
            && code.contains(&h)
            && h % 2 == 0
        {
            let slot = match (how, via) {
                (2, _) => run.word(sp + 2, 2).map(|n| n * 4),
                (0, _) => run.word(sp + 2, 2).map(|n| 0x100 + n * 4),
                _ => None,
            };
            seen.given.push(Given {
                pc,
                slot,
                handler: h,
                via,
            });
        }
    }
    if trap == GEM {
        function = match run.known.get(&regs::dreg(0)) {
            Some(V::K(v)) => Some(*v & 0xFFFF),
            _ => None,
        };
    }
    seen.calls.push(Call { pc, trap, function });
}
