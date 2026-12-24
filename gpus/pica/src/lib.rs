//! The DMP PICA200 shader units of the Nintendo 3DS GPU, as relift
//! translates them ahead of time: opcode tables, decoder, a listing in
//! devkitPro picasso's spelling, the SHBIN (DVLB/DVLP/DVLE) container, and
//! translation of vertex shaders to SPIR-V with the GPU's 24-bit float
//! arithmetic.
//!
//! The references are 3dbrew's "GPU/Shader Instruction Set" and "SHBIN"
//! pages, picasso's sources and manual (MIT) and libctru's `shbin.h`
//! (zlib). See README.md for the arithmetic rules and the gaps.

pub mod decode;
pub mod disasm;
pub mod f24;
pub mod isa;
pub mod shbin;
pub mod translate;

pub use decode::{Inst, Program, decode_word};
pub use disasm::{line, listing, source};
pub use shbin::{Shbin, parse};
pub use translate::{Options, translate};
