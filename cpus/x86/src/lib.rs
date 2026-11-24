//! The IA-32 frontend: the decoder, the lifter to `relift-ir` over the
//! templates generated from the Sail x86 model (`cpus/x86/gen`) and the
//! `Frontend` for the emitters and the run-time code interpreter.

pub mod decode;
mod frontend;
pub mod lift;
pub mod profile;
pub mod regs;

pub use frontend::X86;
