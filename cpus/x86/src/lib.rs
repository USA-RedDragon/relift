//! The IA-32 frontend: the decoder and the lifter to `relift-ir` over the
//! templates generated from the Sail x86 model (`cpus/x86/gen`).

pub mod decode;
pub mod lift;
pub mod profile;
pub mod regs;
