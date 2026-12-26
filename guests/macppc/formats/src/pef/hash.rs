//! The export hash of PEF: the name-to-hash-word function and the
//! hash-word-to-slot function, both required by the spec.

/// The hash word of `name`: its length (up to the first NUL) in the upper
/// 16 bits, the spec's rotating hash of its bytes in the lower 16.
pub fn hash_word(name: &[u8]) -> u32 {
    let mut value: i32 = 0;
    let mut len: u32 = 0;
    for &c in name {
        if c == 0 {
            break;
        }
        len += 1;
        value = (value.wrapping_shl(1)).wrapping_sub(value >> 16) ^ i32::from(c);
    }
    (len << 16) | (((value ^ (value >> 16)) as u32) & 0xFFFF)
}

/// The hash table slot of `word` in a table of `2^power` slots.
pub fn hash_index(word: u32, power: u32) -> u32 {
    if power == 0 {
        return 0;
    }
    if power >= 32 {
        return word;
    }
    (word ^ (word >> power)) & ((1u32 << power) - 1)
}
