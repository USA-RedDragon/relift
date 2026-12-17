//! Bounded local copies of small direct callees for the plain call ABI.

use std::collections::BTreeMap;

use relift_guest::Frontend;
use relift_ir::{Block, Exit, Flow, Next, Op};

use crate::reuse::Targets;
use crate::{Function, Insn, alt_key};

const ROOT: usize = 24;
const MEMBER: usize = 48;
const TOTAL: usize = 72;
const DEPTH: usize = 2;

pub(crate) struct Region(Vec<(u64, Block, u64)>);

impl Region {
    pub(crate) fn function<'a>(&'a self, root: &Function<'a>) -> Function<'a> {
        let mut f = root.clone();
        f.insts.extend(
            self.0
                .iter()
                .map(|(key, block, raw)| (*key, Insn::Lifted { block, raw: *raw })),
        );
        f
    }
}

/// Keep dispatch entries unchanged. A member is copied only when all of
/// its exits can be represented as local edges; otherwise keep the call.
pub(crate) fn build<'a>(
    fe: &dyn Frontend,
    root: &Function<'a>,
    index: &BTreeMap<u64, &Function<'a>>,
    targets: &Targets<'_>,
    excluded: &dyn Fn(u64) -> bool,
) -> Option<Region> {
    if root.insts.len() > ROOT || !eligible(root) {
        return None;
    }
    let mut code = Vec::new();
    let mut copies = 0;
    let mut budget = TOTAL.checked_sub(root.insts.len())?;
    for (&pc, &i) in &root.insts {
        let Insn::Lifted { block, raw } = i else {
            continue;
        };
        let (Flow::Call { ret }, Next::Const(to)) = (block.exit.flow, block.exit.next) else {
            continue;
        };
        if !root.insts.contains_key(&ret) || root.insts.contains_key(&to) {
            continue;
        }
        let mut build = Builder {
            fe,
            index,
            targets,
            excluded,
            copies,
            budget,
            code: Vec::new(),
        };
        if let Some(entry) = build.place(to, ret, &[root.entry]) {
            let mut b = block.clone();
            b.exit = jump(entry);
            code.push((pc, b, raw));
            code.extend(build.code);
            copies = build.copies;
            budget = build.budget;
        }
    }
    (!code.is_empty()).then_some(Region(code))
}

fn eligible(f: &Function<'_>) -> bool {
    f.entries.is_empty()
        && f.pads.is_empty()
        && f.tables.is_empty()
        && f.guesses.is_empty()
        && f.insts.keys().all(|pc| *pc < 1 << 40)
}

fn jump(key: u64) -> Exit {
    Exit {
        flow: Flow::Jump,
        next: Next::Const(key),
    }
}

struct Builder<'a, 'b> {
    fe: &'b dyn Frontend,
    index: &'b BTreeMap<u64, &'a Function<'a>>,
    targets: &'b Targets<'b>,
    excluded: &'b dyn Fn(u64) -> bool,
    copies: u64,
    budget: usize,
    code: Vec<(u64, Block, u64)>,
}

impl Builder<'_, '_> {
    fn place(&mut self, to: u64, ret: u64, chain: &[u64]) -> Option<u64> {
        let f = *self.index.get(&to)?;
        if chain.len() > DEPTH
            || chain.contains(&to)
            || (self.excluded)(to)
            || self.fe.call_statement(to).is_some()
            || !self
                .targets
                .get(&to)
                .is_some_and(|t| t.lifted && !t.resume_point)
            || !eligible(f)
            || !f.insts.contains_key(&to)
            || f.insts.len() > MEMBER
        {
            return None;
        }
        self.budget = self.budget.checked_sub(f.insts.len())?;
        self.copies += 1;
        let copy = self.copies;
        let key = |pc| alt_key(pc, copy);
        let local = |pc| f.insts.contains_key(&pc).then(|| key(pc));
        let mut chain = chain.to_vec();
        chain.push(to);
        for (&pc, &insn) in &f.insts {
            let Insn::Lifted { block, raw } = insn else {
                return None;
            };
            if block.bank.is_some()
                || block.fall_through().is_some()
                || block.insts.iter().any(|i| {
                    matches!(
                        i.op,
                        Op::Fp(..) | Op::Intrinsic(..) | Op::Guard(..) | Op::Sync
                    )
                })
            {
                return None;
            }
            let mut b = block.clone();
            b.exit = match (b.exit.flow, b.exit.next) {
                (Flow::Return, Next::Dynamic(_)) => jump(ret),
                (Flow::Jump, Next::Const(t)) => jump(local(t)?),
                (
                    Flow::Jump,
                    Next::Select {
                        cond,
                        taken,
                        not_taken,
                    },
                ) => Exit {
                    flow: Flow::Jump,
                    next: Next::Select {
                        cond,
                        taken: local(taken)?,
                        not_taken: local(not_taken)?,
                    },
                },
                (Flow::Call { ret: resume }, Next::Const(t)) => {
                    jump(self.place(t, local(resume)?, &chain)?)
                }
                _ => return None,
            };
            self.code.push((key(pc), b, raw));
        }
        Some(key(to))
    }
}
