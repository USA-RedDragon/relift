use relift_ir::{Block, Next, Op};

/// The constant targets of a block's exit (a tree of selects for a
/// computed one).
#[must_use]
pub fn targets(b: &Block) -> Vec<u64> {
    match b.exit.next {
        Next::Const(t) => vec![t],
        Next::Select {
            taken, not_taken, ..
        } => vec![taken, not_taken],
        Next::Dynamic(_) => dynamic_targets(b),
    }
}

/// The constant targets of a computed exit (a tree of selects).
#[must_use]
pub fn dynamic_targets(b: &Block) -> Vec<u64> {
    let Next::Dynamic(v) = b.exit.next else {
        return Vec::new();
    };
    let mut out = Vec::new();
    let mut work = vec![v];
    while let Some(v) = work.pop() {
        match &b.insts[v.index()].op {
            Op::Select(_, x, y) => {
                work.push(*x);
                work.push(*y);
            }
            Op::Const(k) => out.push(k.get() as u64),
            _ => {}
        }
    }
    out.sort_unstable();
    out.dedup();
    out
}
