//! RISC-V frontend: decoding of 32-bit RISC-V words to the encodings of
//! the official Sail RISC-V model (sail-riscv) and lifting to `relift-ir`
//! with templates generated from it (see `gen/README.md`).
//!
//! A [`Profile`] is a base width with the extensions and privilege the
//! hart has: [`Profile::Rv64IM`] and [`Profile::Rv32IM`] are RV64I and
//! RV32I with M, Zicsr and Zifencei in user mode. One decode table serves
//! both; each row names the profiles that have it.
//!
//! A block is one instruction. ECALL and EBREAK end the block with a trap
//! to the runtime, FENCE is an IR fence, FENCE.I the intrinsic
//! [`lift::FENCE_I`], and the CSR file is the runtime's (the intrinsics
//! [`lift::CSR_READ`] and [`lift::CSR_WRITE`]).

pub mod decode;
pub mod lift;
pub mod regs;

pub use decode::{Encoding, decode, forms};
pub use lift::{LiftError, Lifted, has_template, lift};

/// A RISC-V profile: which decode rows and templates apply.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Profile {
    /// RV64I with M, Zicsr and Zifencei, user mode (`rv64i_m`).
    Rv64IM,
    /// RV32I with M, Zicsr and Zifencei, user mode (`rv32i_m`).
    Rv32IM,
}

impl Profile {
    /// Every profile.
    pub const ALL: [Profile; 2] = [Profile::Rv64IM, Profile::Rv32IM];

    /// The bit of the profile in a decode row's profile set.
    pub const fn bit(self) -> u8 {
        match self {
            Profile::Rv64IM => 1,
            Profile::Rv32IM => 2,
        }
    }

    /// XLEN, the width of the general registers and addresses.
    pub const fn xlen(self) -> u32 {
        match self {
            Profile::Rv64IM => 64,
            Profile::Rv32IM => 32,
        }
    }

    /// The profile's name in `census.tsv`.
    pub const fn name(self) -> &'static str {
        match self {
            Profile::Rv64IM => "rv64i_m",
            Profile::Rv32IM => "rv32i_m",
        }
    }
}
