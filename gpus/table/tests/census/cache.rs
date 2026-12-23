//! Surface loads and stores with each cache operation: `.CG`, `.CI`, a
//! load's `.CV` and a store's `.WT` order the access instead of stopping,
//! as do global and generic loads' `.CV` and generic stores' `.WT`.

use relift_gpu_sm53::{Op, Src};

use super::{Case, Stage, maxwell};

pub fn cases() -> Vec<Case> {
    let mut out = Vec::new();
    for (op, cache_ops) in [
        (Op::SuldDB, &[0u64, 1, 2, 3][..]),
        (Op::SuldB, &[0, 1, 2, 3]),
        (Op::SustDB, &[0, 1, 2, 3]),
        (Op::SustB, &[0, 1, 2, 3]),
    ] {
        for &cache in cache_ops {
            let raw = matches!(op, Op::SuldDB | Op::SustDB);
            let mut fields = vec![
                ("Dest", 4),
                ("SrcA", 0),
                ("SrcC", 2),
                ("Dim", 3),
                ("CacheOp", cache),
            ];
            fields.push(if raw { ("Size", 4) } else { ("Rgba", 15) });
            out.push(Case {
                name: format!("{op:?} cache {cache}"),
                stage: Stage::Compute,
                code: vec![maxwell(op, Src::None, &fields)],
            });
        }
    }
    for (op, cache) in [(Op::Ldg, 3u64), (Op::Ld, 3), (Op::St, 3)] {
        let mut fields = vec![
            ("Dest", 4),
            ("SrcA", 2),
            ("E", 1),
            ("LsSize", 4),
            ("CacheOp", cache),
        ];
        if matches!(op, Op::Ld | Op::St) {
            fields.push(("SrcPred", 7));
        }
        out.push(Case {
            name: format!("{op:?} cache {cache}"),
            stage: Stage::Compute,
            code: vec![maxwell(op, Src::None, &fields)],
        });
    }
    out
}
