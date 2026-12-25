//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use std::collections::BTreeSet;

use relift_cpu_m68k::{Variant, decode};

/// The constructors of words that are not 68000 instructions.
const ILLEGAL: &[&str] = &["RAW_WORD", "ALINE", "FLINE", "PMMU_FLINE"];

/// The forms of `var`'s templates that are instructions (`lifting`), and
/// the 68000 forms of the words they cover (`defined`).
fn forms(var: Variant) -> (usize, usize) {
    let mut lifting = BTreeSet::new();
    let mut defined = BTreeSet::new();
    for word in 0..=u16::MAX {
        let (mask, value, ast) = var.form_of(word);
        if !ILLEGAL.contains(&ast) {
            lifting.insert((mask, value));
        }
        if decode(word).legal() {
            defined.insert(decode(word).0);
        }
    }
    (lifting.len(), defined.len())
}

#[test]
fn the_census_is_current() {
    let mut defined = BTreeSet::new();
    for word in 0..=u16::MAX {
        let g = decode(word);
        if g.legal() {
            defined.insert(g.0);
        }
    }
    let lifting = &defined;
    let (l8, d8) = forms(Variant::M68008);
    let out = format!(
        "# title: 68000 instruction forms of the Sail model (the illegal, line-A and line-F words are not instructions), and how many have a template\n# profile\tlifting\tdefined\nm68000\t{}\t{}\nm68008\t{l8}\t{d8}\n",
        lifting.len(),
        defined.len()
    );
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/census.tsv");
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(path), out.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(path).unwrap_or_default(), out);
}
