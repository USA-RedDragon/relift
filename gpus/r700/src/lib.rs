//! AMD R600/R700 shader microcode, as the Wii U GPU (Latte, an R7xx part)
//! runs it: opcode tables, decoder, a listing in the GX2 shader assembler's
//! spelling, the GFD (`.gsh`) container, and translation to SPIR-V.
//!
//! The reference is AMD's public "R700-Family Instruction Set Architecture"
//! (March 2009); section numbers in the sources are that document's. See
//! README.md for the arithmetic rules the translator follows and the gaps.

pub mod blend;
pub mod decode;
pub mod disasm;
pub mod export;
pub mod gfd;
pub mod isa;
pub mod translate;

pub use decode::{Program, decode};
pub use disasm::listing;
pub use export::ColorExport;
pub use translate::{FlowMode, FlowPath, Options, Stage, flow_path, translate, translate_with};
