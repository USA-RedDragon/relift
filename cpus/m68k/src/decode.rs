//! The decoder: an operation word's form among the generated ones.

use std::sync::OnceLock;

use crate::lift::{FORMS, GenFn};

/// The constructors of words that are not 68000 instructions.
const ILLEGAL: &[&str] = &["RAW_WORD", "ALINE", "FLINE", "PMMU_FLINE"];

/// The form of an operation word: one generated template, which covers
/// every word `w` with `w & mask == value`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Group(pub u16);

impl Group {
    /// The form's mask of fixed bits.
    #[must_use]
    pub fn mask(self) -> u16 {
        FORMS[usize::from(self.0)].0
    }

    /// The value of the fixed bits.
    #[must_use]
    pub fn value(self) -> u16 {
        FORMS[usize::from(self.0)].1
    }

    /// The model's instruction constructor (`MOVE`, `BCC`, `RAW_WORD`).
    #[must_use]
    pub fn ast(self) -> &'static str {
        FORMS[usize::from(self.0)].2
    }

    /// The number of exception sites in the template.
    #[must_use]
    pub fn sites(self) -> u32 {
        FORMS[usize::from(self.0)].3
    }

    /// Whether the words of the form are 68000 instructions; the others
    /// take the illegal-instruction, line-A or line-F exception.
    #[must_use]
    pub fn legal(self) -> bool {
        !ILLEGAL.contains(&self.ast())
    }

    /// The form's template.
    #[must_use]
    pub fn template(self) -> GenFn {
        FORMS[usize::from(self.0)].4
    }
}

/// The form of every operation word.
fn table() -> &'static [u16] {
    static TABLE: OnceLock<Vec<u16>> = OnceLock::new();
    TABLE.get_or_init(|| table_of(FORMS))
}

/// The form index of every operation word in `forms`.
pub(crate) fn table_of(forms: &[(u16, u16, &str, u32, GenFn)]) -> Vec<u16> {
    let mut t = vec![u16::MAX; 1 << 16];
    for (i, (mask, value, ..)) in forms.iter().enumerate() {
        let free = !*mask;
        let mut sub = 0u16;
        loop {
            t[usize::from(value | sub)] = i as u16;
            sub = sub.wrapping_sub(free) & free;
            if sub == 0 {
                break;
            }
        }
    }
    t
}

/// The form of operation word `word`; the forms partition all words.
#[must_use]
pub fn decode(word: u16) -> Group {
    Group(table()[usize::from(word)])
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_forms_partition_every_word() {
        let mut seen = vec![0u8; 1 << 16];
        for (mask, value, ..) in FORMS {
            for w in 0..=u16::MAX {
                if w & mask == *value {
                    seen[usize::from(w)] += 1;
                }
            }
        }
        assert!(seen.iter().all(|n| *n == 1));
        for w in [0x4e75u16, 0x6000, 0x2040, 0xffff] {
            let g = decode(w);
            assert_eq!(w & g.mask(), g.value());
        }
    }

    #[test]
    fn known_words_decode_to_their_instructions() {
        assert_eq!(decode(0x4e75).ast(), "RTS");
        assert_eq!(decode(0x4e71).ast(), "NOP");
        assert_eq!(decode(0x2200).ast(), "MOVE");
        assert!(!decode(0xa000).legal());
        assert_eq!(decode(0x4afc).ast(), "ILLEGAL");
        assert!(decode(0xd281).legal());
    }

    #[test]
    fn legal_words_match_the_68000_opcode_map() {
        let n = (0..=u16::MAX).filter(|w| decode(*w).legal()).count();
        assert_eq!(n, 45816);
    }
}
