//! The generator's output (`cpus/arm32/gen`), one file per instruction set
//! and profile.

mod a32;
mod a32_v3;
mod a32_v5te;
mod a32_v6k;
mod a32_v7;
mod a32_xscale;
mod t16;
mod t16_v5te;
mod t16_v6k;
mod t16_v7;
mod t16_xscale;
mod t32_v7;

use super::GenFn;
use crate::decode::{Encoding, Profile};

/// The template of `enc` on `profile`.
pub(crate) fn template(enc: Encoding, profile: Profile) -> Option<GenFn> {
    match profile {
        Profile::V4t => a32::template(enc).or_else(|| t16::template(enc)),
        Profile::V5te => a32_v5te::template(enc).or_else(|| t16_v5te::template(enc)),
        Profile::V6k => a32_v6k::template(enc).or_else(|| t16_v6k::template(enc)),
        Profile::V3 => a32_v3::template(enc),
        Profile::V7 => a32_v7::template(enc)
            .or_else(|| t16_v7::template(enc))
            .or_else(|| t32_v7::template(enc)),
        Profile::Xscale => a32_xscale::template(enc).or_else(|| t16_xscale::template(enc)),
    }
}
