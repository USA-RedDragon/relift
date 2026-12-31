//! RDNA 2 §§12.4–5: an integer SOPC repeated on unchanged ordinary
//! operands sets the same SCC, even across unrelated writes to SCC.

use super::{BTreeMap, BTreeSet, Contract, Inst, Register};
use Register::{Scalar, Scc};

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
struct Test {
    words: [u32; 2],
    inputs: u128,
}

impl Test {
    fn decode(i: &Inst) -> Option<Self> {
        if !matches!(
            i.name(),
            "S_CMP_EQ_I32"
                | "S_CMP_LG_I32"
                | "S_CMP_GT_I32"
                | "S_CMP_GE_I32"
                | "S_CMP_LT_I32"
                | "S_CMP_LE_I32"
                | "S_CMP_EQ_U32"
                | "S_CMP_LG_U32"
                | "S_CMP_GT_U32"
                | "S_CMP_GE_U32"
                | "S_CMP_LT_U32"
                | "S_CMP_LE_U32"
        ) {
            return None;
        }
        let mut inputs = 0;
        for src in [i.raw[0] & 255, (i.raw[0] >> 8) & 255] {
            match src {
                0..=105 => inputs |= 1_u128 << src,
                128..=208 => (),
                255 if i.words() == 2 => (),
                _ => return None,
            }
        }
        Some(Self {
            words: [i.raw[0], i.raw[1]],
            inputs,
        })
    }
}

/// At most one abstract path per node, with at most 32 live predicates.
/// Keep only facts true on every incoming path without a definition.
#[derive(Clone, Default)]
struct Path {
    scc: Option<Test>,
    known: BTreeMap<Test, bool>,
}

impl Path {
    fn merge(self, slot: &mut Option<Self>) {
        if let Some(old) = slot {
            if self.scc != old.scc {
                old.scc = None;
            }
            old.known
                .retain(|test, value| self.known.get(test) == Some(value));
        } else {
            *slot = Some(self);
        }
    }

    fn write(&mut self, i: &Inst, writes: &BTreeSet<Register>) {
        for &reg in writes {
            if let Scalar(n @ 0..=105) = reg {
                let bit = 1_u128 << n;
                self.known.retain(|test, _| test.inputs & bit == 0);
                if self.scc.is_some_and(|test| test.inputs & bit != 0) {
                    self.scc = None;
                }
            }
        }
        if writes.contains(&Scc) {
            self.scc = Test::decode(i);
        }
    }

    fn edge(&mut self, name: &str, taken: bool) -> Result<bool, &'static str> {
        let Some(test) = self.scc else {
            return Ok(true);
        };
        let result = match name {
            "S_CBRANCH_SCC0" => !taken,
            "S_CBRANCH_SCC1" => taken,
            _ => return Ok(true),
        };
        let previous = self.known.insert(test, result);
        if self.known.len() > 32 {
            return Err("FAST scalar predicate limit");
        }
        Ok(previous.is_none_or(|v| v == result))
    }
}

/// A path ends at the first write, but a read at the same site precedes
/// that write. A reachable use without a write defeats the whole candidate.
fn covered(c: &Contract<'_>, reg: Register, end: usize) -> Result<bool, &'static str> {
    let nodes = &c.graph().graph().nodes;
    let mut pending = vec![None; nodes.len()];
    pending[0] = Some(Path::default());
    for (k, (node, row)) in nodes.iter().zip(c.access()).take(end).enumerate() {
        let Some(mut path) = pending[k].take() else {
            continue;
        };
        if row.read.contains(&reg) {
            return Ok(false);
        }
        if row.write.contains(&reg) {
            continue;
        }
        path.write(&node.inst, &row.write);
        for (edge, to) in node.flow.successors().enumerate() {
            let mut out = path.clone();
            if out.edge(node.inst.name(), edge == 0)? {
                out.merge(&mut pending[to]);
            }
        }
    }
    Ok(true)
}

/// Every back edge in an OrdinaryGraph has a guard. Before the least
/// header all predecessors are earlier, so no path can revisit a test.
/// Beyond that cut rely only on independently converged readiness. Root
/// and bound reads in the loop machinery do not pass through issue.
pub(super) fn refine(
    c: &Contract<'_>,
    scalars: &mut BTreeSet<u8>,
    proven: &mut BTreeMap<usize, u128>,
) -> Result<Option<u8>, &'static str> {
    let count = c.controls().users() as usize;
    if scalars.len() <= count {
        return Ok(None);
    }
    if scalars.len() != count + 1 {
        return Err("FAST user capacity");
    }
    let nodes = &c.graph().graph().nodes;
    let guards = &c.graph().guards;
    let end = guards.iter().map(|g| g.header).min().unwrap_or(nodes.len());
    for r in scalars.clone() {
        let reg = Scalar(u32::from(r));
        if guards
            .iter()
            .any(|g| matches!(g.limit, crate::lower::fast_graph::Limit::Snapshot {root,bound,..} if bound == u32::from(r) || root == r || root + 1 == r))
            || nodes.iter().zip(c.access()).skip(end).any(|(node, row)| {
                row.read.contains(&reg)
                    && proven.get(&node.word).copied().unwrap_or_default() & (1_u128 << r) == 0
            })
        {
            continue;
        }
        if covered(c, reg, end)? {
            for (node, row) in nodes.iter().zip(c.access()).take(end) {
                if row.read.contains(&reg) {
                    *proven.entry(node.word).or_default() |= 1_u128 << r;
                }
            }
            scalars.remove(&r);
            return Ok(Some(r));
        }
    }
    Err("FAST user capacity")
}
