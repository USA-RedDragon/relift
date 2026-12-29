//! AMD GCN and RDNA shader microcode: one crate for every generation, with
//! the generation in the type ([`Isa`]).
//!
//! - [`table`]: the shape of a generated ISA table (encodings, fields,
//!   opcodes, operand kinds), shared by every generation.
//! - [`decode`]: the table-driven decoder ([`Decode`], [`Inst`]).
//! - [`disasm`]: text in LLVM's AMDGPU assembler spelling, with the
//!   per-generation spellings each generation module supplies.
//! - [`lower`]: decoded RDNA 2 compute programs to SPIR-V with
//!   `relift-gpu-nv`'s module builder, in the known-answer form.
//! - [`gfx10_3`]: RDNA 2 (gfx1030), its table generated from AMD's
//!   machine-readable ISA (see README.md and NOTICE).

pub mod cfg;
pub mod decode;
pub mod disasm;
pub mod gfx10_3;
pub mod gfx7;
pub mod lower;
mod ps5;
pub mod regions;
pub mod table;

pub use decode::{Decode, Error, Inst};
pub use disasm::{Options, disassemble};
pub use table::Table;

/// A GPU ISA generation.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Isa {
    /// PS5 compute shows GFX10.1 MAC/MAD, not a plain GFX10.3 target.
    /// Shared encodings plus verified differences, not a claim of gfx1013 parity.
    Ps5,
    /// RDNA 2: gfx1030 and its relatives.
    Gfx10_3,
}

impl Isa {
    /// The generated table.
    pub fn table(self) -> &'static Table {
        match self {
            Isa::Ps5 => ps5::table(),
            Isa::Gfx10_3 => &gfx10_3::table::TABLE,
        }
    }

    /// The `-mcpu` LLVM's AMDGPU tools take for this generation.
    pub fn llvm_mcpu(self) -> &'static str {
        match self {
            Isa::Ps5 => "gfx1010",
            Isa::Gfx10_3 => "gfx1030",
        }
    }

    /// The name of the neutral table under `gen/` (`gfx10_3`).
    pub fn name(self) -> &'static str {
        match self {
            Isa::Ps5 => "ps5",
            Isa::Gfx10_3 => "gfx10_3",
        }
    }
}
