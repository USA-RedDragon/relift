//! ATI Xenos shader microcode, as the Xbox 360 GPU runs it: opcode tables,
//! a decoder of control-flow, ALU and fetch instructions into typed
//! structures, and a stable one-line-per-instruction disassembly.
//!
//! Xenos runs the instruction set of Qualcomm Adreno 2xx (a2xx), which
//! Mesa's freedreno documents under the MIT licence; README.md lists the
//! sources and every place where Xenos differs from a2xx.

pub mod decode;
pub mod disasm;
pub mod isa;

pub use decode::{Error, Instr, Program, Slot, decode, words_from_be_bytes};
pub use disasm::listing;
pub use isa::Stage;
