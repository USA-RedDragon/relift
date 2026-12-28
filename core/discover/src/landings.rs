use std::collections::{BTreeMap, BTreeSet};

use relift_ir::{Block, Flow, Next};

/// The instructions of a function that neither its entry nor its jump
/// tables reach by falling through or by constant branches: where its
/// computed jumps can land inside it (the analysis follows them; the
/// emitter turns each into a case of the jump's switch, with dispatch for
/// any other target). A block that only branches to itself is a landing.
#[must_use]
pub fn landings<E>(
    blocks: &BTreeMap<u64, (Result<Block, E>, u64)>,
    entry: u32,
    tables: &BTreeMap<u64, Vec<u64>>,
) -> Vec<u64> {
    let succ = |pc: u64| -> Vec<u64> {
        let Some((Ok(b), _)) = blocks.get(&pc) else {
            return Vec::new();
        };
        let mut out = match b.exit.next {
            Next::Const(t) => vec![t],
            Next::Select {
                taken, not_taken, ..
            } => vec![taken, not_taken],
            Next::Dynamic(_) => Vec::new(),
        };
        if !matches!(b.exit.flow, Flow::Jump)
            || b.insts
                .iter()
                .any(|i| matches!(i.op, relift_ir::Op::Guard(..)))
        {
            out.push(pc + u64::from(b.len));
        }
        out
    };
    let mut reached: BTreeSet<u64> = tables.values().flatten().copied().collect();
    reached.insert(u64::from(entry));
    let mut todo: Vec<u64> = reached.iter().copied().collect();
    while let Some(pc) = todo.pop() {
        for t in succ(pc) {
            if blocks.contains_key(&t) && reached.insert(t) {
                todo.push(t);
            }
        }
    }
    blocks
        .keys()
        .copied()
        .filter(|pc| !reached.contains(pc))
        .collect()
}
