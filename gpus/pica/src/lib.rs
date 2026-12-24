//! The DMP PICA200 GPU of the Nintendo 3DS, as relift translates it ahead
//! of time: opcode tables, decoder, a listing in devkitPro picasso's
//! spelling, the SHBIN (DVLB/DVLP/DVLE) container, translation of vertex
//! shaders to SPIR-V with the GPU's 24-bit float arithmetic, the register
//! state of texturing and the fragment stage, the fragment stage
//! (texture combiners, fog, alpha test, fragment lighting) as SPIR-V, the
//! output merger as Vulkan state with a reference in Rust, and the
//! texture and framebuffer formats.
//!
//! The references are 3dbrew's "GPU/Shader Instruction Set" and "SHBIN"
//! pages, picasso's sources and manual (MIT) and libctru's `shbin.h`
//! (zlib). See README.md for the arithmetic rules and the gaps.

pub mod cmd;
pub mod decode;
pub mod disasm;
pub mod f24;
pub mod frag;
pub mod framebuffer;
pub mod isa;
pub mod light;
pub mod merger;
pub mod proctex;
pub mod regs;
pub mod shbin;
pub mod texture;
pub mod translate;

pub use decode::{Inst, Program, decode_word};
pub use disasm::{line, listing, source};
pub use shbin::{Shbin, parse};
pub use translate::{Options, translate};
