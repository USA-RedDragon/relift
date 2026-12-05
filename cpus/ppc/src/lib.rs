//! PowerPC decoder and lifter to `relift-ir`, generated from the Sail POWER
//! model and relift's own Sail (`cpus/ppc/sail`), for the profile a guest
//! names: Xenon (Xbox 360, 64-bit) or Gekko and Broadway (GameCube and
//! Wii, 32-bit): integer, branch, condition register, load and store,
//! floating point, paired singles, VMX and VMX128. [`Ppc`] is the
//! [`relift_guest::Frontend`] the emitter lifts through.

pub mod decode;
pub mod fpcore;
pub mod frontend;
pub mod lift;
pub mod regs;

pub use decode::{DecodeError, Encoding, decode};
pub use frontend::Ppc;
pub use lift::{LiftError, Lifted, Options, lift, lift_word};

/// A PowerPC CPU: what decides decoding and the mode.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Profile {
    /// The Xbox 360's Xenon: 64-bit registers, run in 64-bit mode.
    Xenon,
    /// The GameCube's Gekko: a 32-bit 750CXe derivative.
    Gekko,
    /// The Wii's Broadway: a 32-bit 750CL.
    Broadway,
}

impl Profile {
    /// Whether the CPU is a 64-bit implementation: 64-bit general
    /// registers and the 64-bit-only instructions.
    pub fn is_64(self) -> bool {
        matches!(self, Profile::Xenon)
    }

    /// Whether the profile's games run in 64-bit mode (MSR[SF] = 1): none
    /// do. Xbox 360 titles run with SF = 0, so carries, overflows, CR0,
    /// branch counts and effective addresses use the low word while the
    /// registers keep all 64 bits (Xenia's PowerPC test corpus shows it).
    /// [`lift::Options::mode64`] overrides it for other code on Xenon.
    pub fn mode64(self) -> bool {
        false
    }
}
