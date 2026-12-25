//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_x86_v30mz::{Group, has_template, is_prefix};

#[test]
fn the_census_is_current() {
    let base = (0..=255u8).filter(|c| !is_prefix(*c));
    let rows = vec![
        (
            "Base".to_string(),
            base.clone()
                .filter(|c| has_template(Group::Base, *c))
                .count(),
            base.count(),
        ),
        (
            "Accept".to_string(),
            (0..=255u8)
                .filter(|c| has_template(Group::Accept, *c))
                .count(),
            256,
        ),
    ];
    let all = (
        "v30mz".to_string(),
        rows.iter().map(|r| r.1).sum(),
        rows.iter().map(|r| r.2).sum(),
    );
    let mut rows = rows;
    rows.insert(0, all);
    check(
        rows,
        "V30MZ opcode bytes (prefix bytes are not opcodes) and interrupt entries, and how many lift",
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
