//! The CPU macOS programs are lifted for.

use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::Features;

/// The address layout the lifter assumes: 39 bits without top-byte ignore
/// for instruction fetches, the one layout the pointer authentication
/// templates take. The shared cache (0x1_8000_0000 to about
/// 0x2_e500_0000) and a program at 0x1_0000_0000 fit it.
pub const VA: Va = Va::BITS39;

/// The Apple M2 with the macOS layout ([`Features::APPLE_M2`]). macOS does
/// not let user code read the ID registers, so an `MRS` of them is not
/// lifted.
pub const fn apple_m2() -> Cpu {
    Cpu::new(Features::APPLE_M2, VA)
}
