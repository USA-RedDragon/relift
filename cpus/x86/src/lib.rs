//! The IA-32 and x86-64 frontends: the decoder, the lifter to `relift-ir`
//! over the templates generated from the Sail x86 model (`cpus/x86/gen`),
//! one set per mode, and the `Frontend`s for the emitters and the run-time
//! code interpreter: [`X86`] for 32-bit code, [`X64`] for 64-bit mode.

mod arithmetic_flags;
pub mod features;
mod frontend;
mod frontend64;
pub mod lift;
pub mod native;
pub mod profile;

pub use relift_cpu_x86_rt::{decode, regs, regs64};

pub use frontend::{X86, X86Sys};
pub use frontend64::{Abi, X64};

use relift_guest::IntrinsicSig;

/// `base` followed by every floating-point intrinsic (`lift::fp::FNS`),
/// each taking its operands and then the control register: the list a
/// frontend gives, so code written at run time can call them as lifted code
/// does.
fn with_fp(base: &[IntrinsicSig]) -> Vec<IntrinsicSig> {
    base.iter()
        .copied()
        .chain(lift::fp::FNS.iter().map(|f| IntrinsicSig {
            name: f.name,
            args: f.args + 1,
            result: true,
        }))
        .collect()
}
