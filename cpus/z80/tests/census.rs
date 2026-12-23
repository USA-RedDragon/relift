//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_z80::Group;
use relift_cpu_z80::lift::has_template;

#[test]
fn the_census_is_current() {
    let (mut have, mut total) = (0, 0);
    for g in [
        Group::Base,
        Group::Cb,
        Group::Ed,
        Group::Dd,
        Group::Fd,
        Group::Ddcb,
        Group::Fdcb,
    ] {
        for code in 0..=255u8 {
            let prefix = matches!(g, Group::Base | Group::Dd | Group::Fd)
                && matches!(code, 0xcb | 0xdd | 0xed | 0xfd);
            if !prefix {
                total += 1;
                have += usize::from(has_template(g, code));
            }
        }
    }
    check(
        vec![("z80".to_string(), have, total)],
        "Z80 opcodes of the Sail model (prefix bytes are not instructions), and how many have a template",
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
