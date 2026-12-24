//! A 64-bit equality: `IADD.CC` with a negated operand (the low words' difference) then `ISETP.X` of the high
//! words, which reads only the zero flag.

use relift_gpu_sm53::{Op, Src};

use super::{Case, Stage, maxwell};

pub fn cases() -> Vec<Case> {
    let mut out = Vec::new();
    for (avg, cmp) in [(1u64, 2u64), (2, 2), (1, 5)] {
        out.push(Case {
            name: format!("IADD.CC neg {avg} then ISETP.X {cmp}"),
            stage: Stage::Fragment,
            code: vec![
                maxwell(
                    Op::Iadd,
                    Src::Reg,
                    &[
                        ("Dest", 255),
                        ("SrcA", 5),
                        ("SrcB", 2),
                        ("AvgMode", avg),
                        ("WriteCC", 1),
                    ],
                ),
                maxwell(
                    Op::Isetp,
                    Src::Reg,
                    &[
                        ("SrcA", 3),
                        ("SrcB", 8),
                        ("IComp", cmp),
                        ("X", 1),
                        ("Bop", 0),
                        ("SrcPred", 7),
                        ("DestPred", 0),
                        ("DestPredInv", 7),
                    ],
                ),
            ],
        });
    }
    let mut pair = out[0].code.clone();
    pair.extend([
        maxwell(
            Op::Iadd,
            Src::Reg,
            &[("Dest", 6), ("SrcA", 6), ("SrcB", 4), ("WriteCC", 1)],
        ),
        maxwell(
            Op::Iadd,
            Src::Reg,
            &[("Dest", 7), ("SrcA", 7), ("SrcB", 255), ("X", 1)],
        ),
    ]);
    out.push(Case {
        name: "IADD.CC neg, ISETP.X EQ, then an address carry pair".into(),
        stage: Stage::Fragment,
        code: pair,
    });
    for cmp in [1u64, 3, 4, 6] {
        out.push(Case {
            name: format!("IADD.CC then ISETP.X {cmp}"),
            stage: Stage::Compute,
            code: vec![
                maxwell(
                    Op::Iadd,
                    Src::Reg,
                    &[("Dest", 4), ("SrcA", 5), ("SrcB", 2), ("WriteCC", 1)],
                ),
                maxwell(
                    Op::Isetp,
                    Src::Reg,
                    &[
                        ("SrcA", 3),
                        ("SrcB", 8),
                        ("IComp", cmp),
                        ("Signed", 1),
                        ("X", 1),
                        ("SrcPred", 7),
                        ("DestPred", 0),
                        ("DestPredInv", 7),
                    ],
                ),
            ],
        });
    }
    out
}
