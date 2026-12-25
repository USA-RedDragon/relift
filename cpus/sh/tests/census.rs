//! Every one of the 65536 instruction words decodes to one SH-2 encoding
//! or is illegal, and the legal words are those of the 142 instruction
//! codes of the SH-1/SH-2 Programming Manual's Appendix A: 53752 legal,
//! 11784 illegal. The SH-4 overlay adds 28 integer and system codes (1331
//! words) and 39 FPU codes (3918 words). The census of
//! `census.tsv` is written by `RELIFT_BLESS=1 cargo test --test census`.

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

#[test]
fn every_sh4_word_decodes_to_at_most_one_row() {
    let rows: Vec<_> = encodings(Variant::Sh4).collect();
    let mut legal = 0u32;
    for op in 0..=u16::MAX {
        let n = rows.iter().filter(|r| op & r.2 == r.3).count();
        assert!(n <= 1, "{op:#06x} matches {n} rows");
        if let Some(e) = decode(op, Variant::Sh4) {
            legal += 1;
            assert!(has_template(Variant::Sh4, e), "{e:?} has no template");
        }
    }
    assert_eq!(rows.len(), 142 + 28 + 39);
    assert_eq!(legal, LEGAL + SH4_LEGAL, "legal SH-4 words");
}

/// The words the SH-4 overlay adds: LDTLB, CLRS and SETS; STC and STC.L of
/// SSR, SPC, SGR and DBR, LDC and LDC.L of SSR, SPC and DBR, PREF, OCBI,
/// OCBP, OCBWB and MOVCA.L (16 each); the eight Rn_BANK forms of LDC,
/// LDC.L, STC and STC.L (128 each); SHAD and SHLD (256 each).
/// The FPU adds FRCHG and FSCHG; FTRV (4); FSCA, FCNVSD and FCNVDS (8
/// each); FIPR (16); LDS, LDS.L, STS and STS.L of FPUL and FPSCR, FSTS,
/// FLDS, FLOAT, FTRC, FNEG, FABS, FSQRT, FSRRA, FLDI0 and FLDI1 (16 each);
/// and the fourteen FRn, FRm forms (256 each).
const SH4_LEGAL: u32 = 3 + 16 * (8 + 6 + 5) + 128 * 4 + 256 * 2 + SH4_FPU;

const SH4_FPU: u32 = 2 + 4 + 8 * 3 + 16 + 16 * 18 + 256 * 14;

#[test]
fn the_census_is_current() {
    let mut out = "# title: SuperH encodings of the Sail model of the SH-2 (SH7604), and how many have a template; the SH-4 overlay's rows are not counted yet\n# profile\tlifting\tdefined\n".to_string();
    let rows: Vec<_> = encodings(Variant::Sh2).collect();
    let have = rows
        .iter()
        .filter(|r| has_template(Variant::Sh2, r.0))
        .count();
    out.push_str(&format!("sh2\t{have}\t{}\n", rows.len()));
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/census.tsv");
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(path), out.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(path).unwrap_or_default(), out);
}
