mod order;
use order::analyze;
use relift_c64_analyze::{Config, Image, Loc, SRC_RAM};
use relift_c64_formats::Prg;
fn prg(start: u16, code: &[u8]) -> Image {
    let bytes = [start.to_le_bytes().as_slice(), code].concat();
    Image::new().with_prg(&Prg::parse(&bytes).unwrap())
}
#[test]
fn a_mode_is_not_a_known_direction_register() {
    let img = prg(0xc000, &[0x85, 0, 0xa5, 0, 0xc9, 7, 0xd0, 1, 0x60, 0x60]);
    let report = analyze(&img, &[], Config::default());
    assert!(report.code.contains_key(&Loc {
        addr: 0xc008,
        src: SRC_RAM
    }));
    assert!(report.code.contains_key(&Loc {
        addr: 0xc009,
        src: SRC_RAM
    }));
}
#[test]
fn hidden_port() {
    let img = prg(
        0xc000,
        &[0xa9, 0, 0x85, 0, 0x85, 1, 0xa9, 7, 0x85, 0, 0x4c, 0, 0xd0],
    )
    .with_ram(0xd000, &[0x60]);
    let report = analyze(&img, &[], Config::default());
    assert!(report.code.contains_key(&Loc {
        addr: 0xd000,
        src: SRC_RAM
    }));
}
