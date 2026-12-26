//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_cp1610::{Group, lift::has_template};

fn count(group: Group, codes: impl Iterator<Item = u16>) -> (usize, usize) {
    let codes: Vec<u16> = codes.collect();
    let have = codes.iter().filter(|c| has_template(group, **c)).count();
    (have, codes.len())
}

#[test]
fn the_census_is_current() {
    let base = count(Group::Base, (0..0x400).filter(|c| *c != 0x004));
    let double = count(Group::Double, 0x280..0x400);
    let jump = count(Group::Jump, 0..0x10);
    let entries = count(Group::Accept, 0..2);
    let have = base.0 + double.0 + jump.0 + entries.0;
    let rows = vec![
        ("cp1610".to_string(), have, have),
        ("Base".to_string(), base.0, base.1),
        ("Double".to_string(), double.0, double.1),
        ("Jump".to_string(), jump.0, jump.1),
        ("Accept".to_string(), entries.0, entries.1),
    ];
    check(
        rows,
        "CP1610 decles (but 0x004, the jumps' first word), decles after SDBD, jump forms and the interrupt and reset entries, and how many have a template (the rest are undefined); cp1610 counts the defined forms and the entries",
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
