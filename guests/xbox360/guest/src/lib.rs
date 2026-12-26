//! The Xbox 360 guest.
//!
//! The Xenon is three 64-bit PowerPC cores of two threads each, with VMX128.
//! Games run with MSR[SF] = 0: 64-bit registers, 32-bit carries, compares,
//! branch counts and effective addresses. The CPU is the PowerPC crate's
//! [`Profile::Xenon`] in that mode ([`frontend`]). A decrypted XEX is lifted
//! to C ahead of time ([`program`]) and runs on `runtime/guests/xbox360`.

use relift_cpu_ppc::{Ppc, Profile};

pub mod helpers;
pub mod program;
pub mod wrap;

/// The profile of every Xenon core.
pub const PROFILE: Profile = Profile::Xenon;

/// The frontend of the Xenon in the mode games run in (MSR[SF] = 0).
pub fn frontend() -> Ppc {
    Ppc::new(PROFILE, PROFILE.mode64())
}
