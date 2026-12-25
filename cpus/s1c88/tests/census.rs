//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_s1c88::{Group, has_template, page};

#[test]
fn the_census_is_current() {
    let mut rows = Vec::new();
    for g in Group::PAGES {
        let (mut have, mut total) = (0, 0);
        for code in 0..=255u8 {
            if g == Group::Base && page(code) != Group::Base {
                continue;
            }
            total += 1;
            have += usize::from(has_template(g, code));
        }
        rows.push((format!("{g:?}"), have, total));
    }
    let all = (
        "s1c88".to_string(),
        rows.iter().map(|r| r.1).sum(),
        rows.iter().map(|r| r.2).sum(),
    );
    rows.insert(0, all);
    check(
        rows,
        "S1C88 opcode bytes per page (the prefixes 0xCE and 0xCF are not opcodes), and how many are defined and lift; s1c88 is all three pages, the profile the Pokémon Mini area counts",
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
