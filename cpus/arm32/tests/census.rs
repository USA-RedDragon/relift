//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_arm32::decode::{Profile, forms_for};
use relift_cpu_arm32::lift::has_template_for;

#[test]
fn the_census_is_current() {
    let mut rows = Vec::new();
    for (name, p) in [
        ("armv4t", Profile::V4t),
        ("armv5te", Profile::V5te),
        ("armv6k", Profile::V6k),
        ("armv3", Profile::V3),
        ("xscale", Profile::Xscale),
    ] {
        let set: Vec<_> = forms_for(p).iter().map(|f| f.0).collect();
        let have = set.iter().filter(|e| has_template_for(**e, p)).count();
        rows.push((name.to_string(), have, set.len()));
    }
    check(
        rows,
        "ARM and Thumb encodings of each profile's Sail model, and how many have a template",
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
