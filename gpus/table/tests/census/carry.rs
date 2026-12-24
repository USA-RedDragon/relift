//! Forms that stopped for want of a definition and now follow Ryujinx or PTX: `VMAD` of an immediate with `.SAT` or
//! a scale, `VSETP` of a signed and an unsigned operand where one is a word, and a negated `IADD.CC` whose carry a
//! later instruction reads.

use relift_gpu_sm53::{Op, Src};

use super::{Case, Stage, maxwell};

pub fn cases() -> Vec<Case> {
    let mut out = Vec::new();
    for (bsign, imm, scale, sat) in [
        (0u64, 0x201u64, 1u64, 1u64),
        (8, 0x0601, 2, 0),
        (8, 0x8001, 0, 1),
    ] {
        out.push(Case {
            name: format!("VMAD immediate {imm:#x} sign {bsign} scale {scale} sat {sat}"),
            stage: Stage::Compute,
            code: vec![maxwell(
                Op::Vmad,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 1),
                    ("BSelect", bsign),
                    ("Imm16", imm),
                    ("SrcC", 3),
                    ("ASelect", 0),
                    ("VideoScale", scale),
                    ("Sat", sat),
                ],
            )],
        });
    }
    for (asel, bsel) in [(14u64, 2u64), (6, 8), (14, 6)] {
        out.push(Case {
            name: format!("VSETP {asel} against {bsel}"),
            stage: Stage::Fragment,
            code: vec![maxwell(
                Op::Vsetp,
                Src::None,
                &[
                    ("SrcA", 1),
                    ("SrcB", 2),
                    ("ASelect", asel),
                    ("BSelect", bsel),
                    ("VComp", 1),
                    ("SrcPred", 7),
                    ("DestPred", 0),
                    ("DestPredInv", 7),
                    ("BVideo", 1),
                ],
            )],
        });
    }
    let negated = |avg: u64| {
        maxwell(
            Op::Iadd,
            Src::Reg,
            &[
                ("Dest", 4),
                ("SrcA", 5),
                ("SrcB", 2),
                ("AvgMode", avg),
                ("WriteCC", 1),
            ],
        )
    };
    for avg in [1u64, 2] {
        out.push(Case {
            name: format!("IADD.CC neg {avg} then IADD.X"),
            stage: Stage::Compute,
            code: vec![
                negated(avg),
                maxwell(
                    Op::Iadd,
                    Src::Reg,
                    &[("Dest", 6), ("SrcA", 6), ("SrcB", 7), ("X", 1)],
                ),
            ],
        });
        out.push(Case {
            name: format!("IADD.CC neg {avg} then ISETP.X LT"),
            stage: Stage::Fragment,
            code: vec![
                negated(avg),
                maxwell(
                    Op::Isetp,
                    Src::Reg,
                    &[
                        ("SrcA", 3),
                        ("SrcB", 8),
                        ("IComp", 1),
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
