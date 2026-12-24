//! The PlayStation 3 guest. A decrypted PPU program is discovered ahead
//! of time and lifted to C ([`program`]) over the PowerPC crate's
//! [`Profile::CellPpe`]: [`PROFILE`]. The end-to-end test (`tests/ps3.rs`)
//! runs an SDK sample under a small LV2 on the IR interpreter. The LV2
//! runtime and the firmware libraries are `.work/design/ps3-guest.md`.

use relift_cpu_ppc::{Ppc, Profile};

pub mod program;
pub mod spu;

/// The profile of the PPE.
pub const PROFILE: Profile = Profile::CellPpe;

/// The frontend of the PPE: user code in 64-bit mode with 32-bit pointers.
pub fn frontend() -> Ppc {
    Ppc::new(PROFILE, PROFILE.mode64())
}
