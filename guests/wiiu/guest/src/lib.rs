//! The Wii U guest.
//!
//! The Espresso is three 750CL cores (the Wii's Broadway design, with
//! symmetric multiprocessing), so the CPU is the PowerPC crate's
//! [`Profile::Broadway`]: [`PROFILE`].

use relift_cpu_ppc::Profile;

/// The profile of every Espresso core.
pub const PROFILE: Profile = Profile::Broadway;
