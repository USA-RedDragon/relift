//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_mips::{allegrex, r3000a, r5900, vr4300};

#[test]
fn the_census_is_current() {
    let a: Vec<_> = vr4300::decode::forms().iter().map(|f| f.0).collect();
    let b: Vec<_> = r3000a::decode::forms().iter().map(|f| f.0).collect();
    let c: Vec<_> = r5900::decode::forms().iter().map(|f| f.0).collect();
    let d: Vec<_> = allegrex::decode::forms().iter().map(|f| f.0).collect();
    check(
        vec![
            (
                "vr4300".to_string(),
                a.iter().filter(|e| vr4300::lift::has_template(**e)).count(),
                a.len(),
            ),
            (
                "r3000a".to_string(),
                b.iter().filter(|e| r3000a::lift::has_template(**e)).count(),
                b.len(),
            ),
            (
                "r5900".to_string(),
                c.iter().filter(|e| r5900::lift::has_template(**e)).count(),
                c.len(),
            ),
            (
                "allegrex".to_string(),
                d.iter()
                    .filter(|e| allegrex::lift::has_template(**e))
                    .count(),
                d.len(),
            ),
        ],
        "MIPS encodings of each profile's Sail model, and how many have a template",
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
