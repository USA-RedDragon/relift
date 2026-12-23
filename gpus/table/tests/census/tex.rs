//! Texture fetches with run-time offsets: an offset register an earlier `MOV` set stays known past a 32-bit
//! attribute load of the register below it, and an explicit-LOD fetch whose offsets come from a constant
//! samples with each invocation's own offsets.

use relift_gpu_sm53::{Op, Src};

use super::{Case, Stage, maxwell};

fn tex(lod: u64, offsets: u64) -> u64 {
    maxwell(
        Op::Tex,
        Src::None,
        &[
            ("Dest", 4),
            ("SrcA", 0),
            ("SrcB", offsets),
            ("TidB", 0x10),
            ("Dim", 2),
            ("Lod", lod),
            ("Aoffi", 1),
            ("WMask", 1),
            ("DestPred", 7),
        ],
    )
}

fn mov(d: u64, v: u64) -> u64 {
    maxwell(
        Op::Mov,
        Src::Imm32,
        &[("Dest", d), ("Imm32", v), ("QuadMask", 0xf)],
    )
}

pub fn cases() -> Vec<Case> {
    let ald = maxwell(
        Op::Ald,
        Src::None,
        &[("Dest", 7), ("SrcA", 255), ("SrcB", 255), ("Imm11", 0x80)],
    );
    let from_bank = maxwell(
        Op::Mov,
        Src::CBuf,
        &[
            ("Dest", 9),
            ("CbufSlot", 1),
            ("CbufOffset", 0x10),
            ("QuadMask", 0xf),
        ],
    );
    let coords = [mov(0, 0x3e80_0000), mov(1, 0x3f40_0000)];
    let mut out = Vec::new();
    for lod in [0u64, 1] {
        let mut code = vec![mov(9, 0xffff_ffff)];
        code.extend(coords);
        code.extend([ald, tex(lod, 9)]);
        out.push(Case {
            name: format!("TEX.AOFFI lod {lod} after ALD"),
            stage: Stage::Vertex,
            code,
        });
    }
    for (lod, stage) in [
        (1u64, Stage::Fragment),
        (3, Stage::Fragment),
        (0, Stage::Vertex),
    ] {
        let mut code = vec![from_bank];
        code.extend(coords);
        code.push(tex(lod, 9));
        out.push(Case {
            name: format!("TEX.AOFFI lod {lod} offsets from the bank in {stage:?}"),
            stage,
            code,
        });
    }
    out
}
