use std::collections::{BTreeMap, BTreeSet};

use relift_ir::{Flow, Next};

use super::{Engine, Site};

impl Engine<'_> {
    /// Half-open instruction ranges split at roots, functions, projected
    /// indirect targets, control transfers and gaps in the discovered code.
    #[must_use]
    pub fn block_ranges(
        &self,
        roots: &BTreeSet<u32>,
        indirect: &BTreeMap<u32, Site>,
    ) -> Vec<(u32, u32)> {
        let mut leaders = roots.clone();
        leaders.extend(self.funcs.keys().copied());
        for s in indirect.values() {
            leaders.extend(s.targets.iter().copied());
        }
        for (&pc, &len) in &self.found {
            let Some(i) = self.arch.lift(u64::from(pc)) else {
                continue;
            };
            let end = pc + u32::from(len);
            let jump = matches!(i.block.exit.flow, Flow::Jump);
            match i.block.exit.next {
                Next::Const(n) if jump && n == u64::from(end) => continue,
                Next::Const(n) => {
                    leaders.insert(n as u32);
                }
                Next::Select {
                    taken, not_taken, ..
                } => {
                    for t in [taken, not_taken] {
                        if let Some(a) = self.arch.insn_addr(t) {
                            leaders.insert(a);
                        }
                    }
                }
                Next::Dynamic(_) => {}
            }
            leaders.insert(end);
        }
        let mut blocks = Vec::new();
        for (&pc, &len) in &self.found {
            let end = pc + u32::from(len);
            match blocks.last_mut() {
                Some((_, prev)) if *prev == pc && !leaders.contains(&pc) => *prev = end,
                _ => blocks.push((pc, end)),
            }
        }
        blocks
    }
}
