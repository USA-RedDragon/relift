//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo
//! test --test census`: every one of the 65536 first halfwords of each
//! variant is a 16-bit instruction, the first half of a 32-bit one, a
//! format VII first half (whose sub-opcode in the second half decides), or
//! illegal; and every decode row of each variant has a template. Its
//! profile row (`nvc`, the Virtual Boy's CPU: decode rows with a template, decode rows)
//! are what the coverage meter's `census:` areas read.

use relift_cpu_v810::{Variant, decode, encodings, has_template};

/// The classes of a first halfword: 16-bit, 32-bit, format VII (with the
/// number of sub-opcodes it defines summed over its halfwords), illegal.
fn classify(v: Variant) -> (u32, u32, u32, u32, u32) {
    let (mut short, mut long, mut ext, mut subops, mut illegal) = (0, 0, 0, 0, 0);
    for h in 0..=u16::MAX {
        let w = u32::from(h) << 16;
        if h >> 10 == 0x3E {
            let n = (0..64u32)
                .filter(|s| decode(w | (s << 10), v).is_some())
                .count() as u32;
            ext += 1;
            subops += n;
            continue;
        }
        match decode(w, v) {
            Some((_, 2)) => short += 1,
            Some((_, _)) => long += 1,
            None => illegal += 1,
        }
        for low in [0x0000u32, 0xFFFF, 0x1234] {
            assert_eq!(
                decode(w | low, v),
                decode(w, v),
                "{h:#06x} depends on its second half"
            );
        }
    }
    (short, long, ext, subops, illegal)
}

#[test]
fn every_row_has_a_template() {
    for v in [Variant::V810, Variant::Nvc] {
        for (e, n, ..) in encodings(v) {
            assert!(has_template(v, e), "{v:?} {n} has no template");
        }
    }
}

#[test]
fn the_census_is_current() {
    let mut out = String::from(
        "# title: V810 first halfwords per variant: 16-bit, 32-bit, format VII (sub-opcode in the second half), illegal; and decode rows\n# variant\tshort\tlong\text\text_subops\tillegal\trows\n",
    );
    for v in [Variant::V810, Variant::Nvc] {
        let (s, l, e, n, i) = classify(v);
        assert_eq!(s + l + e + i, 65536);
        let rows = encodings(v).count();
        out.push_str(&format!("{v:?}\t{s}\t{l}\t{e}\t{n}\t{i}\t{rows}\n"));
    }
    out.push_str("# profile\tlifting\tdefined\n");
    let rows: Vec<_> = encodings(Variant::Nvc).collect();
    let lifting = rows
        .iter()
        .filter(|(e, ..)| has_template(Variant::Nvc, *e))
        .count();
    out.push_str(&format!("nvc\t{lifting}\t{}\n", rows.len()));
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/census.tsv");
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(path), out.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(path).unwrap_or_default(), out);
}

#[test]
fn the_counts_are_the_manuals() {
    let (s, l, e, n, i) = classify(Variant::V810);
    assert_eq!(s, 28 * 1024 + 32 * 12 + 8 * 1024);
    assert_eq!(l, 21 * 1024);
    assert_eq!(e, 1024);
    assert_eq!(n, 1024 * 8);
    assert_eq!(i, 65536 - s - l - e);
    let (s2, _, _, n2, _) = classify(Variant::Nvc);
    assert_eq!(s2, s + 2 * 1024);
    assert_eq!(n2, 1024 * 12);
}
