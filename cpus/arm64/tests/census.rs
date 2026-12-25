//! The instruction census of `census.tsv`: per CPU profile, the A64
//! encodings of the specification that exist on it and how many of them
//! lift. `RELIFT_BLESS=1 cargo test -p relift-cpu-arm64 --test census`
//! writes the file.

use std::collections::BTreeSet;

use relift_cpu_arm64::decode::{Encoding, Features};
use relift_cpu_arm64::lift::supported;

fn exists(e: Encoding, f: &Features) -> bool {
    let free = !e.mask();
    [
        e.value(),
        e.value() | free,
        e.value() | (free & 0x5555_5555),
        e.value() | (free & 0xaaaa_aaaa),
    ]
    .iter()
    .any(|w| e.matches_on(*w, f))
}

#[test]
fn the_census_is_current() {
    let lifts: BTreeSet<Encoding> = supported().collect();
    let mut out = String::from(
        "# title: A64 encodings of the specification (AARCHMRS) that exist on each CPU profile, and how many lift\n# profile\tlifting\tdefined\n",
    );
    for (name, f) in [
        ("cortex-a57", Features::CORTEX_A57),
        ("cortex-a78c", Features::CORTEX_A78C),
        ("apple-m2", Features::APPLE_M2),
        ("snapdragon-x", Features::SNAPDRAGON_X),
    ] {
        let on: Vec<Encoding> = Encoding::all().filter(|e| exists(*e, &f)).collect();
        let have = on.iter().filter(|e| lifts.contains(e)).count();
        out.push_str(&format!("{name}\t{have}\t{}\n", on.len()));
    }
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/census.tsv");
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(std::path::Path::new(path), out.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(path).unwrap_or_default(), out);
}
