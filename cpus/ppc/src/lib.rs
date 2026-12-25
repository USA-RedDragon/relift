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
    /// The PlayStation 3's Cell PPE: Xenon's core design with 32 vector
    /// registers (no VMX128), a 128-byte data cache line (`dcbz` zeroes
    /// it), and user code run in 64-bit mode (MSR[SF] = 1) with 32-bit
    /// pointers.
    CellPpe,
    /// The GameCube's Gekko: a 32-bit 750CXe derivative.
    Gekko,
    /// The Wii's Broadway: a 32-bit 750CL.
    Broadway,
}

impl Profile {
    /// Whether the CPU is a 64-bit implementation: 64-bit general
    /// registers and the 64-bit-only instructions.
    pub fn is_64(self) -> bool {
        matches!(self, Profile::Xenon | Profile::CellPpe)
    }

    /// Whether the profile's games run in 64-bit mode (MSR[SF] = 1): none
    /// do. Xbox 360 titles run with SF = 0, so carries, overflows, CR0,
    /// branch counts and effective addresses use the low word while the
    /// registers keep all 64 bits (Xenia's PowerPC test corpus shows it).
    /// [`lift::Options::mode64`] overrides it for other code on Xenon.
    pub fn mode64(self) -> bool {
        matches!(self, Profile::CellPpe)
    }

    /// Whether the CPU has VMX (AltiVec) and with it VRSAVE, SPR 256: Xenon
    /// and the Cell PPE. Without it `mfspr` and `mtspr` of SPR 256 are
    /// undefined.
    pub fn has_vmx(self) -> bool {
        matches!(self, Profile::Xenon | Profile::CellPpe)
    }

    /// Whether the CPU has Xenon's VMX128 (the 128-register vector file):
    /// the Cell PPE has VMX's 32 registers only.
    pub fn has_vmx128(self) -> bool {
        matches!(self, Profile::Xenon)
    }

    /// The data cache line `dcbz` zeroes, in bytes: 32 on the 750 family and
    /// Xenon (whose `dcbz128` zeroes 128), 128 on the Cell PPE (Cell
    /// Broadband Engine Programming Handbook 1.1, "the DCache line size for
    /// the dcbz instruction is 128 bytes").
    pub fn dcbz_bytes(self) -> u32 {
        if matches!(self, Profile::CellPpe) {
            128
        } else {
            32
        }
    }
}
