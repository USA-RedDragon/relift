mod order;
use order::analyze;
use relift_c64_analyze::{Config, Image, Loc, SRC_RAM};
use relift_c64_formats::Prg;
fn prg(start: u16, code: &[u8]) -> Image {
    let bytes = [start.to_le_bytes().as_slice(), code].concat();
    Image::new().with_prg(&Prg::parse(&bytes).unwrap())
}
#[test]
fn unrelated_writers_do_not_complete_a_synchronous_jump() {
    let mut img = prg(0xc000, &[0x6c, 0, 3]);
    for (start, lo, hi) in [(0xc010, 0x40, 0xc0), (0xc020, 0x50, 0xc1)] {
        img = img.with_ram(
            start,
            &[
                0xa9,
                lo,
                0x8d,
                0,
                3,
                0xa9,
                hi,
                0x8d,
                1,
                3,
                0x4c,
                (start + 10) as u8,
                0xc0,
            ],
        );
    }
    for at in [0xc040, 0xc050, 0xc140, 0xc150] {
        img = img.with_ram(at, &[0x60]);
    }
    let report = analyze(&img, &[0xc010, 0xc020], Config::default());
    let false_entries = [0xc050, 0xc140]
        .into_iter()
        .filter(|addr| {
            report.code.contains_key(&Loc {
                addr: *addr,
                src: SRC_RAM,
            })
        })
        .count();
    assert_eq!(false_entries, 0);
    assert!(!report.complete());
    assert!(report.vectors.is_empty());
}
