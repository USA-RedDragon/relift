//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_ppc::lift::has_template;
use relift_cpu_ppc::{Profile, decode::forms_for};

#[test]
fn the_census_is_current() {
    let mut rows = Vec::new();
    for (name, p) in [
        ("gekko", Profile::Gekko),
        ("broadway", Profile::Broadway),
        ("g3", Profile::G3),
        ("g4", Profile::G4),
        ("cell-ppe", Profile::CellPpe),
        ("xenon", Profile::Xenon),
    ] {
        let set = forms_for(p);
        let have = set.iter().filter(|e| has_template(**e)).count();
        rows.push((name.to_string(), have, set.len()));
    }
    check(
        rows,
        "PowerPC encodings of the Sail model that exist on each profile, and how many have a template",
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
