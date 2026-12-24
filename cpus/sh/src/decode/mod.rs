//! Which encoding a 16-bit instruction word is, for a [`Variant`]: the
//! generated table (`cpus/sh/gen`) of every decode clause of the variants'
//! models, each row with the variants that have it.

mod generated;

pub use generated::Encoding;
use generated::FORMS;

use crate::Variant;

/// The encoding of `op` on `variant`; `None` for an illegal instruction.
pub fn decode(op: u16, variant: Variant) -> Option<Encoding> {
    FORMS
        .iter()
        .find(|(_, mask, value, vs)| op & mask == *value && vs & variant.bit() != 0)
        .map(|f| f.0)
}

/// Every encoding of `variant` with its mnemonic, fixed bits and values.
pub fn encodings(variant: Variant) -> impl Iterator<Item = (Encoding, &'static str, u16, u16)> {
    FORMS
        .iter()
        .zip(generated::NAMES)
        .filter(move |((.., vs), _)| vs & variant.bit() != 0)
        .map(|(&(e, mask, value, _), n)| (e, *n, mask, value))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rows_are_disjoint_per_variant() {
        for v in [Variant::Sh2, Variant::Sh4] {
            let rows: Vec<_> = encodings(v).collect();
            for (i, a) in rows.iter().enumerate() {
                for b in &rows[i + 1..] {
                    assert!((a.3 ^ b.3) & a.2 & b.2 != 0, "{} and {} overlap", a.1, b.1);
                }
            }
        }
    }

    #[test]
    fn nop() {
        assert_eq!(decode(0x0009, Variant::Sh2), Some(Encoding::Nop));
    }
}
