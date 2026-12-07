//! The Wii U guest.
//!
//! The Espresso is three 750CL cores (the Wii's Broadway design, with
//! symmetric multiprocessing), so the CPU is the PowerPC crate's
//! [`Profile::Broadway`]: [`PROFILE`]. An RPX is lifted to C
//! ([`program`]) and runs on the Cafe OS layer of `runtime/guests/wiiu`.

use relift_cpu_ppc::{Ppc, Profile};

pub mod program;

/// The profile of every Espresso core.
pub const PROFILE: Profile = Profile::Broadway;

/// The frontend of the Espresso: 32-bit mode, the 750CL's floating point.
pub fn frontend() -> Ppc {
    Ppc::new(PROFILE, false)
}
