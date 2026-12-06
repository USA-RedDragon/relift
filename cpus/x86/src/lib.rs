//! The IA-32 and x86-64 frontends: the decoder, the lifter to `relift-ir`
//! over the templates generated from the Sail x86 model (`cpus/x86/gen`),
//! one set per mode, and the `Frontend`s for the emitters and the run-time
//! code interpreter: [`X86`] for 32-bit code, [`X64`] for 64-bit mode.

pub mod features;
mod frontend;
mod frontend64;
pub mod lift;
pub mod profile;

pub use relift_cpu_x86_rt::{decode, regs, regs64};

pub use frontend::X86;
pub use frontend64::{Abi, X64};
