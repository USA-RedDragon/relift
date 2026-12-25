//! Which encoding an instruction is, for a [`Variant`]: the generated table
//! (`cpus/v810/gen`) of every decode clause of the variants' models, each
//! row with the variants that have it and the instruction's length.
//!
//! The table's words are 32 bits: the first halfword in bits 31 to 16 and
//! the halfword after it in bits 15 to 0. A row of a 16-bit instruction
//! fixes no bit of the low half.

mod generated;

pub use generated::Encoding;
use generated::FORMS;

use crate::Variant;

/// The encoding of `word` (the first halfword in bits 31 to 16) on
/// `variant` and its length in bytes; `None` for an illegal instruction.
pub fn decode(word: u32, variant: Variant) -> Option<(Encoding, u32)> {
    FORMS
        .iter()
        .find(|(_, mask, value, vs, _)| word & mask == *value && vs & variant.bit() != 0)
        .map(|f| (f.0, u32::from(f.4)))
}

/// Every encoding of `variant` with its mnemonic, fixed bits, values and
/// length.
pub fn encodings(
    variant: Variant,
) -> impl Iterator<Item = (Encoding, &'static str, u32, u32, u32)> {
    FORMS
        .iter()
        .zip(generated::NAMES)
        .filter(move |((.., vs, _), _)| vs & variant.bit() != 0)
        .map(|(&(e, mask, value, _, len), n)| (e, *n, mask, value, u32::from(len)))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rows_are_disjoint_per_variant() {
        for v in [Variant::V810, Variant::Nvc] {
            let rows: Vec<_> = encodings(v).collect();
            for (i, a) in rows.iter().enumerate() {
                for b in &rows[i + 1..] {
                    assert!((a.3 ^ b.3) & a.2 & b.2 != 0, "{} and {} overlap", a.1, b.1);
                }
            }
        }
    }

    #[test]
    fn short_rows_fix_only_the_first_halfword() {
        for (_, n, mask, _, len) in encodings(Variant::Nvc) {
            if len == 2 {
                assert_eq!(mask & 0xFFFF, 0, "{n}");
            }
        }
    }

    #[test]
    fn mov() {
        assert_eq!(decode(0x0000_0000, Variant::V810), Some((Encoding::Mov, 2)));
    }
}
