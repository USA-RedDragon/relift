use crate::regs64::RSP;
use relift_ir::{BinOp, Block, Flow, Next, Op, Value};
use std::collections::{BTreeMap, BTreeSet};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
enum Fact {
    #[default]
    Unknown,
    Scalar(u64),
    Stack(i64),
    Range {
        base: u64,
        stride: u64,
        count: u64,
    },
    Source(u64, u64, u64),
}

impl Fact {
    fn bin(self, op: BinOp, rhs: Self) -> Self {
        use Fact::{Range, Scalar, Stack, Unknown};
        match (self, op, rhs) {
            (Scalar(y), BinOp::Add, Stack(x)) | (Stack(x), BinOp::Add, Scalar(y)) => {
                Stack(x.wrapping_add(y as i64))
            }
            (Stack(x), BinOp::Sub, Scalar(y)) => Stack(x.wrapping_sub(y as i64)),
            (Scalar(x), BinOp::Add, Scalar(y)) => Scalar(x.wrapping_add(y)),
            (Scalar(x), BinOp::Sub, Scalar(y)) => Scalar(x.wrapping_sub(y)),
            (
                Range {
                    base,
                    stride,
                    count,
                },
                BinOp::Add,
                Scalar(k),
            )
            | (
                Scalar(k),
                BinOp::Add,
                Range {
                    base,
                    stride,
                    count,
                },
            ) => Range {
                base: base.wrapping_add(k),
                stride,
                count,
            },
            (
                Range {
                    base,
                    stride,
                    count,
                },
                BinOp::Shl,
                Scalar(k),
            ) if k < 64 => Range {
                base: base << k,
                stride: stride << k,
                count,
            },
            (
                Range {
                    base,
                    stride,
                    count,
                },
                BinOp::Mul,
                Scalar(k),
            )
            | (
                Scalar(k),
                BinOp::Mul,
                Range {
                    base,
                    stride,
                    count,
                },
            ) => Range {
                base: base.wrapping_mul(k),
                stride: stride.wrapping_mul(k),
                count,
            },
            (_, BinOp::And, Scalar(mask)) | (Scalar(mask), BinOp::And, _) if mask < 4096 => Range {
                base: 0,
                stride: 1,
                count: mask + 1,
            },
            _ => Unknown,
        }
    }
    fn narrow(self, bits: u32) -> Self {
        if bits >= 64 {
            return self;
        }
        let max = (1u64 << bits) - 1;
        match self {
            Self::Scalar(v) => Self::Scalar(v & max),
            Self::Range {
                base,
                stride,
                count,
            } if (count - 1)
                .checked_mul(stride)
                .and_then(|v| base.checked_add(v))
                .is_some_and(|v| v <= max) =>
            {
                self
            }
            _ => Self::Unknown,
        }
    }
}

#[derive(Clone, Debug)]
struct Frame {
    regs: [Fact; 16],
    returns: Vec<(u64, i64)>,
}

pub enum ImportFlow {
    Terminal,
    Scalar,
}

pub struct Closed {
    pub resume: Option<(u64, u64, i64)>,
    pub starts: BTreeSet<u64>,
    pub imports: BTreeSet<u64>,
    pub functions: BTreeSet<u64>,
    pub tables: BTreeSet<u64>,
}

impl Closed {
    pub fn require_baseline(&self, base: u64, image: &[u8]) -> Result<(), String> {
        use crate::decode::{Map, Mode, head_in};
        for &pc in &self.starts {
            let refusal = || format!("native-x64-cpu-feature at {pc:#x}");
            let offset = pc
                .checked_sub(base)
                .and_then(|v| usize::try_from(v).ok())
                .ok_or_else(refusal)?;
            let head = head_in(image.get(offset..).ok_or_else(refusal)?, Mode::Long)
                .map_err(|_| refusal())?;
            if head.vex()
                || !matches!((head.map(),head.opcode()),(Map::Base,_) | (Map::M0f,0x1f|0x40..=0x4f|0x80..=0x9f|0xaf|0xb6|0xb7|0xbe|0xbf|0xc8..=0xcf))
            {
                return Err(refusal());
            }
        }
        Ok(())
    }
}

impl Frame {
    fn step(
        &mut self,
        b: &Block,
        read: &impl Fn(u64, usize) -> Option<u64>,
    ) -> Result<Fact, String> {
        use Fact::{Range, Scalar, Source, Stack, Unknown};
        let before = self.regs;
        let mut values = Vec::<Fact>::new();
        let mut store = None;
        let bad = |kind: &str| format!("native-x64-{kind} at {:#x}", b.pc);
        for inst in &b.insts {
            let val = |v: Value| values[v.index()];
            let bits = inst.width.map_or(0, |w| w.bits());
            let fact = match &inst.op {
                Op::Const(v) => Scalar(v.get() as u64),
                Op::Get(r) if r.0 < 15 => before[r.0 as usize],
                Op::Set(r, _) | Op::Get(r) if r.0 == 15 => return Err(bad("host-frame-register")),
                Op::Set(r, v) if r.0 < 16 => {
                    self.regs[r.0 as usize] = val(*v);
                    Unknown
                }
                Op::Set(r, _) | Op::Get(r) if r.0 < 22 => Unknown,
                Op::Get(r) | Op::Set(r, _)
                    if *r == crate::regs64::FS_BASE || *r == crate::regs64::GS_BASE =>
                {
                    return Err(bad("tls"));
                }
                Op::Ext(relift_ir::ExtKind::Zero, v) | Op::Extract(v, 0) => val(*v).narrow(bits),
                Op::Bin(op, a, c) => val(*a).bin(*op, val(*c)).narrow(bits),
                Op::Store { addr, value, .. } => {
                    if store.is_some() || b.insts[value.index()].width.map(|w| w.bits()) != Some(64)
                    {
                        return Err(bad("red-zone"));
                    }
                    store = Some((val(*addr), val(*value)));
                    Unknown
                }
                Op::Load { addr, .. } => match val(*addr) {
                    Stack(d)
                        if b.exit.flow == Flow::Return && bits == 64 && before[4] == Stack(d) =>
                    {
                        Stack(d)
                    }
                    Scalar(a) if bits <= 64 && read(a, (bits / 8) as usize).is_some() => {
                        Source(a, 0, 1)
                    }
                    Range {
                        base,
                        stride: 8,
                        count,
                    } if bits == 64
                        && (0..count).all(|i| read(base.wrapping_add(i * 8), 8).is_some()) =>
                    {
                        Source(base, 8, count)
                    }
                    _ => return Err(bad("red-zone")),
                },
                Op::Guard(_, code)
                    if matches!(code.checked_sub(crate::lift::FAULT_BASE), Some(12 | 13)) =>
                {
                    Unknown
                }
                Op::Un(..)
                | Op::Cmp(..)
                | Op::Select(..)
                | Op::Ext(..)
                | Op::Extract(..)
                | Op::Concat(..) => Unknown,
                _ => return Err(bad("unsupported-state")),
            };
            values.push(fact);
        }
        let (Stack(old), Stack(new)) = (before[RSP.0 as usize], self.regs[RSP.0 as usize]) else {
            return Err(bad("stack-depth"));
        };
        if !(-4096..=0).contains(&new) {
            return Err(bad("stack-depth"));
        }
        match b.exit.flow {
            Flow::Return
                if new == old + 8
                    && store.is_none()
                    && self.returns.last().is_some_and(|&(_, sp)| sp == old) => {}
            Flow::Call { ret } if new == old - 8 && store == Some((Stack(new), Scalar(ret))) => {
                self.returns.push((ret, new))
            }
            Flow::Jump if new == old && store.is_none() => (),
            Flow::Jump if new == old - 8 && store.is_some_and(|(addr, _)| addr == Stack(new)) => (),
            Flow::Trap(_) => return Err(bad("trap")),
            _ => return Err(bad("red-zone")),
        }
        Ok(match b.exit.next {
            Next::Dynamic(v) => values[v.index()],
            _ => Unknown,
        })
    }
}

pub fn closed(
    entry: u64,
    decode: impl Fn(u64) -> Option<Block>,
    read: impl Fn(u64, usize) -> Option<u64>,
    import: impl Fn(u64) -> Option<ImportFlow>,
) -> Result<Closed, String> {
    let mut plan = Closed {
        resume: None,
        starts: BTreeSet::new(),
        imports: BTreeSet::new(),
        functions: BTreeSet::from([entry]),
        tables: BTreeSet::new(),
    };
    let mut initial = Frame {
        regs: [Fact::Unknown; 16],
        returns: Vec::new(),
    };
    initial.regs[4] = Fact::Stack(0);
    let mut pending = vec![(entry, initial)];
    let mut seen = BTreeMap::<_, [Fact; 16]>::new();
    let mut owners = BTreeMap::new();
    while let Some((pc, mut frame)) = pending.pop() {
        let stop = || format!("native-x64-unproved-edge at {pc:#x}");
        if seen.len() > 100000 || frame.returns.len() > 64 {
            return Err(stop());
        }
        let key = (pc, frame.returns.clone());
        if let Some(old) = seen.get(&key) {
            if old[4] != frame.regs[4] {
                return Err(format!("native-x64-stack-depth at {pc:#x}"));
            }
            for (dst, src) in frame.regs.iter_mut().zip(old) {
                if *dst != *src {
                    *dst = Fact::Unknown;
                }
            }
            if old == &frame.regs {
                continue;
            }
        }
        seen.insert(key, frame.regs);
        let b = decode(pc).ok_or_else(stop)?;
        if b.pc != pc || !(1..=15).contains(&b.len) {
            return Err(stop());
        }
        for a in pc..pc.checked_add(u64::from(b.len)).ok_or_else(stop)? {
            if owners.insert(a, pc).is_some_and(|old| old != pc) {
                return Err(stop());
            }
        }
        plan.starts.insert(pc);
        let value = frame.step(&b, &read)?;
        match (b.exit.flow, b.exit.next) {
            (Flow::Return, Next::Dynamic(_)) if matches!(value, Fact::Stack(_)) => {
                let (ret, _) = frame.returns.pop().ok_or_else(stop)?;
                pending.push((ret, frame));
            }
            (Flow::Call { .. }, Next::Dynamic(_)) => {
                let Fact::Source(slot, 0, 1) = value else {
                    return Err(stop());
                };
                if !matches!(frame.regs[4],Fact::Stack(d) if d%16==0) {
                    return Err(stop());
                }
                match import(slot).ok_or_else(stop)? {
                    ImportFlow::Terminal => {
                        plan.imports.insert(slot);
                    }
                    ImportFlow::Scalar => {
                        let (ret, sp) = frame.returns.pop().ok_or_else(stop)?;
                        let edge = (slot, ret, sp);
                        if plan.resume.replace(edge).is_some_and(|old| old != edge) {
                            return Err(stop());
                        }
                        frame.regs[4] = Fact::Stack(sp + 8);
                        for i in [0, 1, 2, 6, 7, 8, 9, 10, 11] {
                            frame.regs[i] = Fact::Unknown;
                        }
                        pending.push((ret, frame));
                    }
                }
            }
            (Flow::Jump, Next::Dynamic(_)) => {
                let Fact::Source(base, 8, count) = value else {
                    return Err(stop());
                };
                plan.tables.insert(pc);
                for i in 0..count {
                    let addr = base.checked_add(i * 8).ok_or_else(stop)?;
                    pending.push((read(addr, 8).ok_or_else(stop)?, frame.clone()));
                }
            }
            (
                Flow::Jump,
                Next::Select {
                    taken, not_taken, ..
                },
            ) => {
                pending.push((taken, frame.clone()));
                pending.push((not_taken, frame));
            }
            (Flow::Jump | Flow::Call { .. }, Next::Const(next)) => {
                if matches!(b.exit.flow, Flow::Call { .. }) {
                    plan.functions.insert(next);
                }
                pending.push((next, frame));
            }
            _ => return Err(stop()),
        }
    }
    if plan.imports.is_empty() {
        return Err("native-x64-no-terminal-import".into());
    }
    Ok(plan)
}
