//! The Channel F cartridge and BIOS readers against synthetic images.

use relift_channelf_formats::synth::image;
use relift_channelf_formats::{Bios, Board, Cartridge, Error, Source};

#[test]
fn small_images_default_to_the_3853_board() {
    let d = Cartridge::parse(&image(0x800), None)
        .expect("valid")
        .decision;
    assert_eq!(
        (d.board, d.ram_bytes, d.source),
        (Board::Ram3853, 0x800, Source::Detected)
    );
    assert!(d.ambiguous);
    assert!(d.alternatives.contains(&Board::Ram2102Ports20));
}

#[test]
fn large_plain_rom() {
    let d = Cartridge::parse(&image(0x3000), None)
        .expect("valid")
        .decision;
    assert_eq!((d.board, d.ram_bytes, d.ambiguous), (Board::Rom, 0, false));
    assert!(Cartridge::parse(&image(0xF800), None).is_ok());
    assert_eq!(
        Cartridge::parse(&image(0xF801), None),
        Err(Error::UnknownSize(0xF801))
    );
}

#[test]
fn multicart() {
    let d = Cartridge::parse(&image(0x4_0000), None)
        .expect("valid")
        .decision;
    assert_eq!((d.board, d.ambiguous), (Board::Multi, false));
}

#[test]
fn overrides() {
    let d = Cartridge::parse(&image(0x800), Some("ram2102-24"))
        .expect("valid")
        .decision;
    assert_eq!(
        (d.board, d.source, d.ram_bytes),
        (Board::Ram2102Ports24, Source::Override, 128)
    );
    assert_eq!(
        Cartridge::parse(&image(0x3000), Some("ram3853")),
        Err(Error::SizeMismatch {
            board: Board::Ram3853,
            len: 0x3000
        })
    );
    assert_eq!(Cartridge::parse(&[], None), Err(Error::Empty));
}

#[test]
fn bios_one_or_two_psus() {
    assert_eq!(Bios::check(&image(0x400)).expect("valid").psus, 1);
    assert_eq!(Bios::check(&image(0x800)).expect("valid").psus, 2);
    assert_eq!(Bios::check(&image(0x600)), Err(Error::BiosSize(0x600)));
}

#[test]
fn names_round_trip() {
    for b in Board::ALL {
        assert_eq!(Board::parse(b.name()), Ok(b));
    }
}
