//! Decoding: the decode rows of sail-riscv's `encdec` mapping, generated
//! into `decode/generated.rs`, each with the profiles that have it. A word
//! decodes to the first row whose fixed bits match, in the model's order;
//! rows share words only where an earlier row is more specific (FENCE.TSO
//! within FENCE), as the model's first matching clause decides.

mod generated;

pub use generated::Encoding;

use crate::Profile;

/// The encoding of the 32-bit word `w` on `profile`, or `None` when no row
/// of the profile takes it (an illegal instruction).
pub fn decode(w: u32, profile: Profile) -> Option<Encoding> {
    generated::FORMS
        .iter()
        .find(|(_, m, v, ps, _)| w & m == *v && ps & profile.bit() != 0)
        .map(|f| f.0)
}

/// Every row: the encoding, its fixed bits and their values, the profiles
/// that have it ([`Profile::bit`]) and its template class.
pub fn forms() -> &'static [(Encoding, u32, u32, u8, &'static str)] {
    generated::FORMS
}

impl Encoding {
    /// The mnemonic, which is also the instruction's coverage id.
    pub fn name(self) -> &'static str {
        generated::NAMES[self as usize]
    }

    /// The template class: `int`, `mul`, `ldst`, `branch`, `system`, `csr`
    /// or `privileged`.
    pub fn class(self) -> &'static str {
        generated::FORMS
            .iter()
            .find(|f| f.0 == self)
            .map_or("", |f| f.4)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn earlier_rows_that_share_words_are_more_specific() {
        let rows = forms();
        for (i, a) in rows.iter().enumerate() {
            for b in &rows[i + 1..] {
                if a.3 & b.3 == 0 || (a.2 ^ b.2) & a.1 & b.1 != 0 {
                    continue;
                }
                assert!(
                    a.1 & b.1 == b.1 && a.1 != b.1,
                    "{} and {} overlap",
                    a.0.name(),
                    b.0.name()
                );
            }
        }
    }

    #[test]
    fn known_words() {
        let p = Profile::Rv64IM;
        assert_eq!(decode(0x0000_0013, p), Some(Encoding::Addi));
        assert_eq!(decode(0x0000_0073, p), Some(Encoding::Ecall));
        assert_eq!(decode(0x0010_0073, p), Some(Encoding::Ebreak));
        assert_eq!(decode(0x8330_000f, p), Some(Encoding::FenceTso));
        assert_eq!(decode(0x0ff0_000f, p), Some(Encoding::Fence));
        assert_eq!(decode(0x0000_100f, p), Some(Encoding::FenceI));
        assert_eq!(decode(0x0000_0000, p), None);
        assert_eq!(decode(0x0000_001b, p), Some(Encoding::Addiw));
        assert_eq!(decode(0x0000_001b, Profile::Rv32IM), None);
        assert_eq!(decode(0x0200_1013, p), Some(Encoding::Slli));
        assert_eq!(decode(0x0200_1013, Profile::Rv32IM), None);
        assert_eq!(decode(0x0100_1013, Profile::Rv32IM), Some(Encoding::Slli));
    }
}
