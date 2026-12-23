//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_sm83::lift::has_sail_template;
use relift_cpu_sm83::{BASE, CB, Mnemonic};

#[test]
fn the_census_is_current() {
    let (mut have, mut total) = (0, 0);
    for op in BASE.iter().chain(CB.iter()) {
        if !matches!(op.mnemonic, Mnemonic::Illegal | Mnemonic::Prefix) {
            total += 1;
            have += usize::from(has_sail_template(op.prefix, op.code));
        }
    }
    check(
        vec![("sm83".to_string(), have, total)],
        "SM83 opcodes of the Sail model (the 11 unused codes and the CB prefix are not instructions), and how many have a template",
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
