//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_mcs48::{Group, has_template};

#[test]
fn the_census_is_current() {
    let have = (0..=255u8)
        .filter(|c| has_template(Group::Base, *c))
        .count();
    let entries = (0..2u8).filter(|c| has_template(Group::Accept, *c)).count();
    let all = ("i8048".to_string(), have + entries, have + 2);
    let rows = vec![
        all,
        ("Base".to_string(), have, 256),
        ("Accept".to_string(), entries, 2),
    ];
    check(
        rows,
        "MCS-48 opcode bytes and interrupt entries, and how many have a template (the rest are undefined); i8048 counts the defined opcodes and the entries",
    );
}

fn check(rows: Vec<(String, usize, usize)>, title: &str) {
    let mut out = format!("# title: {title}\n# profile\tlifting\tdefined\n");
    for (name, have, total) in rows {
        out.push_str(&format!("{name}\t{have}\t{total}\n"));
    }
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/census.tsv");
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(path), out.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(path).unwrap_or_default(), out);
}
