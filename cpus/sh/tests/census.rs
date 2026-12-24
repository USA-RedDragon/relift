//! Every one of the 65536 instruction words decodes to one SH-2 encoding
//! or is illegal, and the legal words are those of the 142 instruction
//! codes of the SH-1/SH-2 Programming Manual's Appendix A: 53752 legal,
//! 11784 illegal.

use relift_cpu_sh::{Variant, decode, encodings, has_template};

#[test]
fn every_word_decodes_to_at_most_one_row() {
    let rows: Vec<_> = encodings(Variant::Sh2).collect();
    let mut legal = 0u32;
    for op in 0..=u16::MAX {
        let n = rows.iter().filter(|r| op & r.2 == r.3).count();
        assert!(n <= 1, "{op:#06x} matches {n} rows");
        if let Some(e) = decode(op, Variant::Sh2) {
            legal += 1;
            assert!(has_template(Variant::Sh2, e), "{e:?} has no template");
        }
    }
    assert_eq!(rows.len(), 142);
    assert_eq!(legal, LEGAL, "legal SH-2 words");
}

/// The legal SH-2 words: the sum over the manual's 142 codes of 2 to the
/// number of operand bits.
const LEGAL: u32 = 53752;
