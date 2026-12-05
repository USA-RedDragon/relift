//! The CPU macOS programs are lifted for.

use relift_cpu_arm64::cpu::{Cpu, Va};
use relift_cpu_arm64::decode::Features;

/// The address layout of a macOS process on Apple silicon: 47 address bits
/// with top-byte ignore for data only ([`Va::BITS47_TBID`], measured on an
/// M2 by `runtime/tools/macos/pacbits.c`), so pointer authentication codes
/// sit where the Mac puts them and libobjc's masks strip them. The runtime
/// still reserves 39 bits: the shared cache (0x1_8000_0000 to about
/// 0x2_e500_0000), a program at 0x1_0000_0000 and the heap fit below 2^39.
pub const VA: Va = Va::BITS47_TBID;

/// The Apple M2 with the macOS layout ([`Features::APPLE_M2`]). macOS does
/// not let user code read the ID registers, so an `MRS` of them is not
/// lifted.
pub const fn apple_m2() -> Cpu {
    Cpu::new(Features::APPLE_M2, VA)
}
