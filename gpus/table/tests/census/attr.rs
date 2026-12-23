//! Attribute addresses: `AL2P` with each destination predicate, output
//! flag and vector size, and `IPA.IDX` of the address it gives, with each
//! predicate, multiplier and saturation.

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

fn ipa_idx(d: u64, a: u64, b: u64, op: u64, sat: u64, pred: u64) -> u64 {
    maxwell(
        Op::Ipa,
        Src::None,
        &[
            ("Dest", d),
            ("SrcA", a),
            ("SrcB", b),
            ("SrcC", 255),
            ("IpaOp", op),
            ("Sat", sat),
            ("Idx", 1),
            ("Imm10", 0x80),
            ("SrcPred", pred),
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
        out.push(Case {
            name: format!("AL2P {imm:#x} P{pred} then IPA.IDX.MUL"),
            stage: Stage::Fragment,
            code: vec![al2p(1, 4, imm, pred, 0, 0), ipa_idx(0, 1, 2, 1, 0, pred)],
        });
    }
    for (size, o) in [(1, 0), (3, 0), (0, 1), (2, 1)] {
        out.push(Case {
            name: format!("AL2P size {size} output {o}"),
            stage: Stage::Vertex,
            code: vec![al2p(1, 4, 0x80, 7, size, o)],
        });
    }
    for (name, word) in [
        ("IPA.IDX index as destination", ipa_idx(1, 1, 2, 1, 0, 1)),
        ("IPA.IDX without .MUL", ipa_idx(3, 4, 255, 0, 0, 0)),
        ("IPA.IDX.MUL.SAT", ipa_idx(3, 4, 2, 1, 1, 7)),
        ("IPA.IDX.CONSTANT", ipa_idx(3, 4, 255, 2, 0, 7)),
        ("IPA.IDX.SC", ipa_idx(3, 4, 255, 3, 0, 7)),
    ] {
        out.push(Case {
            name: name.into(),
            stage: Stage::Fragment,
            code: vec![word],
        });
    }
    for (name, fields) in [
        ("IPA.IDX.CENTROID", &[("Msi", 1)][..]),
        ("IPA.IDX Imm10 0", &[("Imm10", 0)]),
        ("IPA.IDX offset register", &[("SrcC", 5)]),
        ("IPA.IDX inverted predicate field", &[("SrcPredInv", 1)]),
        ("IPA.IDX of RZ", &[("SrcA", 255)]),
    ] {
        let mut f = vec![
            ("Dest", 3),
            ("SrcA", 4),
            ("SrcB", 2),
            ("SrcC", 255),
            ("IpaOp", 1),
            ("Idx", 1),
            ("Imm10", 0x80),
            ("SrcPred", 7),
        ];
        f.extend_from_slice(fields);
        out.push(Case {
            name: name.into(),
            stage: Stage::Fragment,
            code: vec![maxwell(Op::Ipa, Src::None, &f)],
        });
    }
    out
}
