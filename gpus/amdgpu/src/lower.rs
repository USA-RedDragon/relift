//! The lowering entry point: decoded programs to SPIR-V through
//! `relift-gpu-nv`'s IR, as `relift-gpu-r700` and `relift-gpu-pica` do.
//!
//! Stage A defines the shape only; every generation answers
//! [`LowerError::Unsupported`] until its lowering lands. The known-answer
//! tests of that stage run the SPIR-V on `relift-gpu-spvi`.

use crate::{Inst, Isa};

/// The pipeline stage a program runs in.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stage {
    Vertex,
    Pixel,
    Compute,
    Geometry,
    Hull,
    Domain,
}

/// What a lowering needs besides the instructions.
#[derive(Clone, Debug)]
pub struct Options {
    pub stage: Stage,
    /// 32 or 64 lanes.
    pub wave64: bool,
    /// Emit the known-answer form: a compute entry point whose inputs and
    /// outputs are one storage buffer, for `relift-gpu-spvi`.
    pub known_answer: bool,
}

/// Why a program could not be lowered.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum LowerError {
    /// The generation or an instruction has no lowering yet.
    Unsupported(String),
}

impl std::fmt::Display for LowerError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            LowerError::Unsupported(what) => write!(f, "no lowering yet: {what}"),
        }
    }
}

impl std::error::Error for LowerError {}

/// A generation's lowering.
pub trait Lower {
    /// SPIR-V words for `program`.
    fn lower(&self, program: &[Inst], options: &Options) -> Result<Vec<u32>, LowerError>;
}

impl Lower for Isa {
    fn lower(&self, program: &[Inst], _options: &Options) -> Result<Vec<u32>, LowerError> {
        let first = program.first().map_or("an empty program", |i| i.name());
        Err(LowerError::Unsupported(format!(
            "{} ({first})",
            self.name()
        )))
    }
}
