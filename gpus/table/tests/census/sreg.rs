//! `S2R` of `SR_THREAD_KILL`: whether a fragment invocation is a helper, zero in other stages.

use relift_gpu_sm53::{Op, Src};

use super::{Case, Stage, maxwell};

pub fn cases() -> Vec<Case> {
    [Stage::Fragment, Stage::Vertex, Stage::Compute]
        .into_iter()
        .map(|stage| Case {
            name: format!("S2R SR_THREAD_KILL in {stage:?}"),
            stage,
            code: vec![maxwell(Op::S2r, Src::None, &[("Dest", 2), ("SReg", 19)])],
        })
        .collect()
}
