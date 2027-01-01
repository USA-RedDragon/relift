//! The Supervision cartridge reader against synthetic images.

use relift_supervision_formats::synth::image;
use relift_supervision_formats::{BANK, Cartridge, Error};

#[test]
fn whole_banks() {
    for banks in [2usize, 4, 8, 16, 32] {
        let c = Cartridge::parse(&image(banks * BANK, 0xC010, 0xC000, 0xC020)).expect("valid");
        assert_eq!((c.banks, c.fixed_bank), (banks, banks - 1));
        assert_eq!(
            (c.vectors.nmi, c.vectors.reset, c.vectors.irq),
            (0xC010, 0xC000, 0xC020)
        );
    }
}

#[test]
fn banking() {
    let c = Cartridge::parse(&image(4 * BANK, 0, 0xC000, 0)).expect("valid");
    assert_eq!(c.offset(0x8000, 0), Some(0));
    assert_eq!(c.offset(0x8123, 2), Some(2 * BANK + 0x123));
    assert_eq!(c.offset(0x8000, 5), Some(BANK));
    assert_eq!(c.offset(0xC000, 0), Some(3 * BANK));
    assert_eq!(c.offset(0xFFFF, 1), Some(4 * BANK - 1));
    assert_eq!(c.offset(0x7FFF, 0), None);
}

#[test]
fn small_images_mirror() {
    let c = Cartridge::parse(&image(0x2000, 0x1234, 0xE000, 0x5678)).expect("valid");
    assert_eq!(c.banks, 1);
    assert_eq!(c.vectors.reset, 0xE000);
    assert_eq!(c.offset(0x8000, 0), Some(0));
    assert_eq!(c.offset(0xE001, 0), Some(1));
}

#[test]
fn one_byte_cannot_hold_a_vector() {
    assert_eq!(Cartridge::parse(&[0x42]), Err(Error::UnknownSize(1)));
}

#[test]
fn errors() {
    assert_eq!(Cartridge::parse(&[]), Err(Error::Empty));
    assert_eq!(
        Cartridge::parse(&vec![0; 33 * BANK]),
        Err(Error::TooLarge(33 * BANK))
    );
    assert_eq!(
        Cartridge::parse(&vec![0; 0x5000]),
        Err(Error::UnknownSize(0x5000))
    );
}
