//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_m6809::{Group, has_template};

const PREFIXES: [u8; 2] = [0x10, 0x11];

fn count(group: Group) -> usize {
    (0..=255u8)
        .filter(|c| group != Group::Base || !PREFIXES.contains(c))
        .filter(|c| has_template(group, *c))
        .count()
}

#[test]
fn the_prefix_bytes_are_not_instructions() {
    for p in PREFIXES {
        assert!(!has_template(Group::Base, p), "{p:#04x}");
        let (group, _, len) =
            relift_cpu_m6809::decode(&[p, 0x83, 0x12, 0x34]).expect("a prefixed opcode decodes");
        assert_ne!(group, Group::Base, "{p:#04x}");
        assert_eq!(len, 1, "{p:#04x}");
    }
}

#[test]
fn the_census_is_current() {
    let base = count(Group::Base);
    let page2 = count(Group::Page2);
    let page3 = count(Group::Page3);
    let entries = (0..5u8).filter(|c| has_template(Group::Accept, *c)).count();
    let rows = vec![
        (
            "m6809".to_string(),
            base + page2 + page3 + entries,
            254 + page2 + page3 + 5,
        ),
        ("Base".to_string(), base, 254),
        ("Page2".to_string(), page2, page2),
        ("Page3".to_string(), page3, page3),
        ("Accept".to_string(), entries, 5),
    ];
    check(
        rows,
        "6809 opcode bytes of page 0 (the prefix bytes 0x10 and 0x11 are not instructions: they select page 2 or 3), the opcodes of pages 2 and 3 the model defines (any other byte after a prefix runs as page 0) and the five interrupt entries, and how many have a template; m6809 counts them all",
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
