//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo
//! test --test census`: per profile, the decode rows of sail-riscv's
//! `encdec` the profile has and how many have a template.

use relift_cpu_riscv::{Profile, forms, has_template};

#[test]
fn the_census_is_current() {
    let mut out = String::from(
        "# title: RISC-V encodings of each profile's Sail model (sail-riscv encdec rows), and how many have a template\n# profile\tlifting\tdefined\n",
    );
    for p in Profile::ALL {
        let rows: Vec<_> = forms().iter().filter(|f| f.3 & p.bit() != 0).collect();
        let lifting = rows.iter().filter(|f| has_template(p, f.0)).count();
        out.push_str(&format!("{}\t{lifting}\t{}\n", p.name(), rows.len()));
    }
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/census.tsv");
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(path), out.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(path).unwrap_or_default(), out);
}
