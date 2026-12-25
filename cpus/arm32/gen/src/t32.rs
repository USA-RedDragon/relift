//! The 32-bit Thumb group of ARMv7 (`__DecodeT32`): its words are the two
//! halfwords of an instruction, the first in bits 31 to 16, and its
//! templates go to their own file (`t32_v7.rs`).

/// The Sail decode group of the 32-bit Thumb encodings.
pub const GROUP: &str = "__DecodeT32";

/// Whether the overlay's profile has the 32-bit Thumb encodings.
pub fn has_t32(profile: &str) -> bool {
    profile == "v7"
}

/// The width of a group's words: 16 for the 16-bit Thumb group, else 32.
pub fn word_bits(group: &str, thumb: bool) -> u32 {
    if thumb && group != GROUP { 16 } else { 32 }
}

/// The generated file class of an encoding: `a32`, `t16` or `t32`.
pub fn class_of(group: &str, thumb: bool) -> &'static str {
    match (thumb, group == GROUP) {
        (false, _) => "a32",
        (true, false) => "t16",
        (true, true) => "t32",
    }
}
