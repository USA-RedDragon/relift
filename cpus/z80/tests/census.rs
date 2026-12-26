//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_z80::lift::{has_template, has_variant_template};
use relift_cpu_z80::{Group, Variant};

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

/// The opcodes whose R800 template differs from the Z80's
/// (`census_r800.tsv`); none until its overlay changes one.
#[test]
fn the_r800_census_is_current() {
    let mut out = String::from(
        "# title: R800 templates that differ from the Z80 model's\n# group\topcode\n",
    );
    for g in [
        Group::Base,
        Group::Cb,
        Group::Ed,
        Group::Dd,
        Group::Fd,
        Group::Ddcb,
        Group::Fdcb,
        Group::Accept,
        Group::Lone,
    ] {
        for code in 0..=255u8 {
            if has_variant_template(Variant::R800, g, code) {
                out.push_str(&format!("{g:?}\t{code:#04x}\n"));
            }
        }
    }
    bless("census_r800.tsv", &out);
}

fn bless(file: &str, out: &str) {
    let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join(file);
    if std::env::var_os("RELIFT_BLESS").is_some() {
        relift_cache::write_if_changed(&path, out.as_bytes()).unwrap();
    }
    assert_eq!(std::fs::read_to_string(&path).unwrap_or_default(), out);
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
