//! Attribute addresses: `AL2P` with each destination predicate, output
//! flag and vector size.

use relift_gpu_sm53::{Op, Src};

use super::{Case, Stage, maxwell};

fn al2p(d: u64, a: u64, imm: u64, pred: u64, size: u64, out: u64) -> u64 {
    maxwell(
        Op::Al2p,
        Src::None,
        &[
            ("Dest", d),
            ("SrcA", a),
            ("Imm11", imm),
            ("DestPred", pred),
            ("AlSize", size),
            ("Aio", out),
        ],
    )
}

pub fn cases() -> Vec<Case> {
    let mut out = Vec::new();
    for (imm, pred) in [
        (0x80, 0),
        (0x80, 1),
        (0x80, 5),
        (0x84, 0),
        (0x84, 1),
        (0x84, 2),
        (0x84, 3),
        (0x84, 4),
        (0x84, 5),
    ] {
        out.push(Case {
            name: format!("AL2P {imm:#x} P{pred}"),
            stage: Stage::Fragment,
            code: vec![al2p(1, 4, imm, pred, 0, 0)],
        });
    }
    for (size, o) in [(1, 0), (3, 0), (0, 1), (2, 1)] {
        out.push(Case {
            name: format!("AL2P size {size} output {o}"),
            stage: Stage::Vertex,
            code: vec![al2p(1, 4, 0x80, 7, size, o)],
        });
    }
    out
}
