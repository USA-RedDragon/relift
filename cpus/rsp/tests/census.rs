//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_rsp::decode::forms;
use relift_cpu_rsp::lift::has_template;

#[test]
fn the_census_is_current() {
    let set: Vec<_> = forms().iter().map(|f| f.0).collect();
    let have = set.iter().filter(|e| has_template(**e)).count();
    check(
        vec![("rsp".to_string(), have, set.len())],
        "RSP encodings of the Sail model, and how many have a template",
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
