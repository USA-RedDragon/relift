//! Video multiply-add and compare of selected bytes, halves and words: `VMAD` of a byte by a byte with a
//! register or immediate B, `VSETP` of a byte against a byte, an immediate or a word, each signed or unsigned.

use relift_gpu_sm53::{Op, Src};

use super::{Case, Stage, maxwell};

pub fn cases() -> Vec<Case> {
    let mut out = Vec::new();
    for (imm, c) in [(0x201u64, 0u64), (0x203, 255), (0x205, 3)] {
        out.push(Case {
            name: format!("VMAD U8B0 x U8B2 c {c} b {imm:#x}"),
            stage: Stage::Fragment,
            code: vec![maxwell(
                Op::Vmad,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 1),
                    ("SrcB", 1),
                    ("SrcC", c),
                    ("ASelect", 0),
                    ("BSelect", 2),
                    ("BVideo", 1),
                ],
            )],
        });
    }
    for (asel, bsel, avg, scale, sat) in [
        (14u64, 9u64, 2u64, 2u64, 1u64),
        (8, 12, 1, 1, 0),
        (4, 5, 3, 0, 1),
    ] {
        out.push(Case {
            name: format!("VMAD {asel} x {bsel} avg {avg} scale {scale} sat {sat}"),
            stage: Stage::Compute,
            code: vec![maxwell(
                Op::Vmad,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 1),
                    ("SrcB", 2),
                    ("SrcC", 3),
                    ("ASelect", asel),
                    ("BSelect", bsel),
                    ("AvgMode", avg),
                    ("VideoScale", scale),
                    ("Sat", sat),
                    ("BVideo", 1),
                ],
            )],
        });
    }
    for bsign in [0u64, 8] {
        out.push(Case {
            name: format!("VMAD immediate sign {bsign}"),
            stage: Stage::Compute,
            code: vec![maxwell(
                Op::Vmad,
                Src::None,
                &[
                    ("Dest", 7),
                    ("SrcA", 1),
                    ("BSelect", bsign),
                    ("Imm16", 0x8001),
                    ("SrcC", 3),
                    ("ASelect", 1 | bsign),
                ],
            )],
        });
    }
    let vsetp = |bsel: u64, b: (&'static str, u64), bvideo: u64, asel: u64| {
        maxwell(
            Op::Vsetp,
            Src::None,
            &[
                ("SrcA", 1),
                ("BSelect", bsel),
                b,
                ("ASelect", asel),
                ("VComp", 3),
                ("SrcPred", 7),
                ("DestPred", 0),
                ("DestPredInv", 7),
                ("BVideo", bvideo),
            ],
        )
    };
    for (name, w) in [
        ("VSETP U8B2 <= immediate 1", vsetp(0, ("Imm16", 1), 0, 2)),
        ("VSETP U8B2 <= immediate 3", vsetp(0, ("Imm16", 3), 0, 2)),
        ("VSETP U8B2 <= U32", vsetp(6, ("SrcB", 1), 1, 2)),
        ("VSETP S8B2 <= S16H1", vsetp(13, ("SrcB", 2), 1, 10)),
        ("VSETP S8B0 <= U8B3", vsetp(3, ("SrcB", 2), 1, 8)),
    ] {
        out.push(Case {
            name: name.into(),
            stage: Stage::Fragment,
            code: vec![w],
        });
    }
    out
}
