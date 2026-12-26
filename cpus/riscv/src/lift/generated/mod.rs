//! The generator's output (`cpus/riscv/gen`): one directory per profile,
//! one file per template class.

use super::GenFn;
use crate::Profile;
use crate::decode::Encoding;

mod rv64 {
    pub(super) mod branch;
    pub(super) mod csr;
    pub(super) mod int;
    pub(super) mod ldst;
    pub(super) mod mul;
    pub(super) mod privileged;
    pub(super) mod system;
}

mod rv32 {
    pub(super) mod branch;
    pub(super) mod csr;
    pub(super) mod int;
    pub(super) mod ldst;
    pub(super) mod mul;
    pub(super) mod privileged;
    pub(super) mod system;
}

/// The template of `enc` on `profile`.
pub(crate) fn template(profile: Profile, enc: Encoding) -> Option<GenFn> {
    match profile {
        Profile::Rv64IM => rv64::int::template(enc)
            .or_else(|| rv64::mul::template(enc))
            .or_else(|| rv64::ldst::template(enc))
            .or_else(|| rv64::branch::template(enc))
            .or_else(|| rv64::system::template(enc))
            .or_else(|| rv64::csr::template(enc))
            .or_else(|| rv64::privileged::template(enc)),
        Profile::Rv32IM => rv32::int::template(enc)
            .or_else(|| rv32::mul::template(enc))
            .or_else(|| rv32::ldst::template(enc))
            .or_else(|| rv32::branch::template(enc))
            .or_else(|| rv32::system::template(enc))
            .or_else(|| rv32::csr::template(enc))
            .or_else(|| rv32::privileged::template(enc)),
    }
}
