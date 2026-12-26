//! The instruction census of `census.tsv`, written by `RELIFT_BLESS=1 cargo test --test census`.

use relift_cpu_mos6502::Group;
use relift_cpu_mos6502::Variant;
use relift_cpu_mos6502::lift::has_template;

#[test]
fn the_census_is_current() {
    let rows = [
        ("nmos", Variant::Nmos),
        ("6510", Variant::Mos6510),
        ("rp2a03", Variant::Rp2a03),
        ("65sc02", Variant::Sc02),
        ("synertek", Variant::Synertek),
        ("rockwell", Variant::Rockwell),
        ("wdc", Variant::Wdc),
        ("huc6280", Variant::HuC6280),
    ]
    .into_iter()
    .map(|(name, v)| {
        let have = (0..=u8::MAX)
            .filter(|&code| has_template(v, Group::Base, code))
            .count();
        (name.to_string(), have, 256)
    })
    .collect();
    check(
        rows,
        "6502 family opcodes of the Sail model per template set (all 256 opcode bytes of each, the undocumented, JAM and CMOS NOP ones included), and how many have a template",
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
