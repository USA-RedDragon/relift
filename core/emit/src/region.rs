//! Bounded copies of small callees. Copy keys are labels, never guest PCs.

use std::collections::{BTreeMap, BTreeSet};
use std::sync::Arc;

use relift_guest::Frontend;
use relift_ir::{Block, Exit, Flow, Next, Op};

use crate::reuse::Targets;
use crate::{Function, GuessRange, Insn, alt_key};

const ROOT: usize = 24;
pub(crate) const MEMBER: usize = 48;
const TOTAL: usize = 72;
const DEPTH: usize = 2;

/// Extra emitter edges; keys name the particular copy, not just its guest PC.
#[derive(Default)]
pub(crate) struct Links {
    pub(crate) active: bool,
    /// Rewritten exits retain their original preemption and sync behavior.
    pub(crate) original: BTreeMap<u64, Exit>,
    /// Checked local returns, carrying their continuation and original call site.
    pub(crate) returns: BTreeMap<u64, (u64, u64)>,
    /// A guessed transfer's guarded edge to a copy.
    pub(crate) guesses: BTreeMap<u64, u64>,
    /// A copied tail that must check its result at the original caller's site.
    pub(crate) tail_calls: BTreeMap<u64, u64>,
    /// External tails must not accidentally jump into another copy or the root.
    pub(crate) external: BTreeSet<u64>,
    /// Returning guard slow paths resume at the next instruction in their own copy.
    pub(crate) guard_resume: BTreeMap<u64, u64>,
}

pub(crate) struct Region {
    code: Vec<(u64, Block, u64)>,
    guesses: BTreeMap<u64, u64>,
    pub(crate) links: Links,
    pub(crate) members: Vec<Arc<Owned>>,
}

impl Region {
    pub(crate) fn function<'a>(&'a self, root: &Function<'a>) -> Function<'a> {
        let mut f = root.clone();
        f.guesses.extend(self.guesses.iter().map(|(&k, &v)| (k, v)));
        f.insts.extend(
            self.code
                .iter()
                .map(|(key, block, raw)| (*key, Insn::Lifted { block, raw: *raw })),
        );
        f
    }
}

/// A bounded member's code, independent of the streaming lender's lifetime.
pub(crate) struct Owned {
    pub(crate) entry: u64,
    pub(crate) insts: BTreeMap<u64, (Block, u64)>,
    pub(crate) guesses: BTreeMap<u64, u64>,
}

impl Owned {
    pub(crate) fn of(fe: &dyn Frontend, f: &Function<'_>) -> Option<Self> {
        if !mergeable(fe, f) {
            return None;
        }
        let insts = f
            .insts
            .iter()
            .map(|(&pc, i)| {
                let Insn::Lifted { block, raw } = i else {
                    unreachable!()
                };
                (pc, ((*block).clone(), *raw))
            })
            .collect();
        Some(Self {
            entry: f.entry,
            insts,
            guesses: f.guesses.clone(),
        })
    }
}

pub(crate) fn mergeable(fe: &dyn Frontend, f: &Function<'_>) -> bool {
    if f.insts.len() > MEMBER || !eligible(f) || !f.insts.contains_key(&f.entry) {
        return false;
    }
    let local = |t| f.insts.contains_key(&t);
    f.insts.iter().all(|(&pc, i)| {
        let Insn::Lifted { block, raw } = i else {
            return false;
        };
        if block.pc != pc
            || block.bank.is_some()
            || block.fall_through().is_some()
            || block.insts.iter().any(|i| match i.op {
                Op::Fp(..) | Op::Intrinsic(..) | Op::Sync => true,
                Op::Guard(_, code) => {
                    code == crate::ranges::RANGE_EXIT
                        || fe.guard_exit(code, pc, *raw).is_some()
                        || fe.terminal_guard_registers(code).is_some()
                        || !local(pc + u64::from(block.len))
                }
                Op::Set(r, _) => !fe.live_after_return(f.entry, r),
                _ => false,
            })
        {
            return false;
        }
        match (block.exit.flow, block.exit.next) {
            (Flow::Call { ret }, Next::Const(_) | Next::Dynamic(_)) => local(ret),
            (Flow::Return, Next::Dynamic(_)) | (Flow::Jump, Next::Const(_) | Next::Dynamic(_)) => {
                true
            }
            (
                Flow::Jump,
                Next::Select {
                    taken, not_taken, ..
                },
            ) => local(taken) && local(not_taken),
            (Flow::Trap(_), Next::Const(t)) => local(t),
            _ => false,
        }
    })
}

/// Assemble a region without changing the standalone dispatch entries.
pub(crate) fn build(
    fe: &dyn Frontend,
    root: &Function<'_>,
    targets: &Targets<'_>,
    excluded: &dyn Fn(u64) -> bool,
    ranges: &[GuessRange],
    get: &mut dyn FnMut(u64) -> Option<Owned>,
) -> Option<Region> {
    if root.insts.len() > ROOT
        || !eligible(root)
        || excluded(root.entry)
        || root.insts.values().any(|i| {
            matches!(i, Insn::Lifted { block, .. }
            if matches!((block.exit.flow, block.exit.next), (Flow::Call { .. }, Next::Const(t))
                if targets.get(&t).is_some_and(|x| x.resume_point)))
        })
    {
        return None;
    }
    let mut build = Builder {
        fe,
        targets,
        excluded,
        ranges,
        get,
        total: root.insts.len(),
        pending: std::collections::VecDeque::new(),
        cache: BTreeMap::new(),
        region: Region {
            code: Vec::new(),
            guesses: BTreeMap::new(),
            links: Links::default(),
            members: Vec::new(),
        },
    };
    let local = |t| root.insts.contains_key(&t).then_some(t);
    for (&key, &i) in &root.insts {
        if let Insn::Lifted { block, raw } = i {
            build.place(
                key,
                (block, raw),
                &local,
                root.guesses.get(&key).copied(),
                None,
                &[root.entry],
            );
        }
    }
    // Spend the region budget on direct children before their descendants.
    while let Some((copy, f, cont, chain)) = build.pending.pop_front() {
        let local = |pc| f.insts.contains_key(&pc).then(|| alt_key(pc, copy));
        for (&pc, (b, raw)) in &f.insts {
            build.place(
                alt_key(pc, copy),
                (b, *raw),
                &local,
                f.guesses.get(&pc).copied(),
                cont,
                &chain,
            );
        }
    }
    build.region.links.active = !build.region.members.is_empty();
    build.region.links.active.then_some(build.region)
}

fn eligible(f: &Function<'_>) -> bool {
    f.entries.is_empty()
        && f.pads.is_empty()
        && f.tables.is_empty()
        && f.insts.keys().all(|&pc| pc < 1 << 40)
}

fn jump(key: u64) -> Exit {
    Exit {
        flow: Flow::Jump,
        next: Next::Const(key),
    }
}

type Continuation = Option<(u64, u64)>;
type Copy = (u64, Arc<Owned>, Continuation, Vec<u64>);

struct Builder<'a, 't> {
    fe: &'a dyn Frontend,
    targets: &'a Targets<'t>,
    excluded: &'a dyn Fn(u64) -> bool,
    ranges: &'a [GuessRange],
    get: &'a mut dyn FnMut(u64) -> Option<Owned>,
    cache: BTreeMap<u64, Option<Arc<Owned>>>,
    total: usize,
    pending: std::collections::VecDeque<Copy>,
    region: Region,
}

impl Builder<'_, '_> {
    fn child(&mut self, to: u64, cont: Continuation, chain: &[u64]) -> Option<u64> {
        if chain.len() > DEPTH
            || chain.contains(&to)
            || (self.excluded)(to)
            || !self
                .targets
                .get(&to)
                .is_some_and(|t| t.lifted && !t.resume_point && t.merge)
            || self.fe.call_statement(to).is_some()
        {
            return None;
        }
        let f = self
            .cache
            .entry(to)
            .or_insert_with(|| (self.get)(to).map(Arc::new))
            .clone()?;
        if self.total + f.insts.len() > TOTAL || f.insts.values().any(|(b, _)| matches!(
            (b.exit.flow, b.exit.next), (Flow::Call { .. } | Flow::Jump, Next::Const(t))
                if !f.insts.contains_key(&t) && self.targets.get(&t).is_some_and(|x| x.resume_point)
        )) {
            return None;
        }
        self.region.members.push(Arc::clone(&f));
        self.total += f.insts.len();
        let copy = self.region.members.len() as u64;
        let mut chain = chain.to_vec();
        chain.push(to);
        self.pending.push_back((copy, f, cont, chain));
        Some(alt_key(to, copy))
    }

    fn place(
        &mut self,
        key: u64,
        (b, raw): (&Block, u64),
        local: &dyn Fn(u64) -> Option<u64>,
        guess: Option<u64>,
        cont: Continuation,
        chain: &[u64],
    ) {
        let copied = chain.len() > 1;
        if copied && b.insts.iter().any(|i| matches!(i.op, Op::Guard(..))) {
            let to = local(b.pc + u64::from(b.len)).expect("a copied guard resumes locally");
            self.region.links.guard_resume.insert(key, to);
        }
        let ex = b.exit;
        let mut original = false;
        let mut tail = None;
        let guessed =
            |g: u64| local(g).is_none() && self.ranges.iter().any(|r| (r.lo..r.hi).contains(&g));
        if let Some(g) = guess.filter(|_| copied) {
            self.region.guesses.insert(key, g);
        }
        let exit = match (ex.flow, ex.next) {
            (Flow::Call { ret }, Next::Const(t)) if let Some(ret) = local(ret) => {
                if local(t).is_none()
                    && let Some(e) = self.child(t, Some((ret, b.pc)), chain)
                {
                    original = true;
                    jump(e)
                } else {
                    Exit {
                        flow: Flow::Call { ret },
                        next: ex.next,
                    }
                }
            }
            (Flow::Call { ret }, Next::Dynamic(_)) if let Some(ret) = local(ret) => {
                if let Some(g) = guess.filter(|&g| guessed(g))
                    && let Some(e) = self.child(g, Some((ret, b.pc)), chain)
                {
                    self.region.links.guesses.insert(key, e);
                }
                Exit {
                    flow: Flow::Call { ret },
                    next: ex.next,
                }
            }
            (Flow::Return, Next::Dynamic(_)) if let Some((ret, site)) = cont => {
                if self.fe.return_link().is_some() {
                    self.region.links.returns.insert(key, (ret, site));
                    ex
                } else {
                    original = true;
                    jump(ret)
                }
            }
            (Flow::Jump, Next::Const(t)) if let Some(t) = local(t) => jump(t),
            (Flow::Jump, Next::Const(t)) => {
                if let Some(e) = self.child(t, cont, chain) {
                    original = true;
                    jump(e)
                } else if let Some((ret, site)) = cont {
                    tail = Some(site);
                    original = true;
                    Exit {
                        flow: Flow::Call { ret },
                        next: ex.next,
                    }
                } else {
                    if copied {
                        self.region.links.external.insert(key);
                        original = true;
                    }
                    ex
                }
            }
            (Flow::Jump, Next::Dynamic(_)) => {
                if let Some(g) = guess.filter(|&g| guessed(g))
                    && let Some(e) = self.child(g, cont, chain)
                {
                    self.region.links.guesses.insert(key, e);
                }
                if let Some((ret, site)) = cont {
                    tail = Some(site);
                    original = true;
                    Exit {
                        flow: Flow::Call { ret },
                        next: ex.next,
                    }
                } else {
                    ex
                }
            }
            (
                Flow::Jump,
                Next::Select {
                    cond,
                    taken,
                    not_taken,
                },
            ) if copied => Exit {
                flow: Flow::Jump,
                next: Next::Select {
                    cond,
                    taken: local(taken).unwrap(),
                    not_taken: local(not_taken).unwrap(),
                },
            },
            (Flow::Trap(code), Next::Const(t)) if copied => Exit {
                flow: Flow::Trap(code),
                next: Next::Const(local(t).unwrap()),
            },
            _ => ex,
        };
        if original {
            self.region.links.original.insert(key, ex);
        }
        if let Some(site) = tail {
            self.region.links.tail_calls.insert(key, site);
        }
        if copied || original {
            self.region
                .code
                .push((key, Block { exit, ..b.clone() }, raw));
        }
    }
}
