//! The PC Engine card reader against synthetic images.

use relift_pce_formats::synth::{card, reversed, with_copier};
use relift_pce_formats::{Card, Error, Mapper, Options, System, check_syscard};

fn parse(img: &[u8]) -> Card {
    Card::parse(img, None, Options::default()).expect("a valid image")
}

#[test]
fn plain_card_sizes() {
    for banks in [16, 32, 48, 64, 96, 128] {
        let c = parse(&card(banks));
        assert_eq!(c.banks, banks);
        assert_eq!(c.mapper, Mapper::Plain);
        assert!(!c.reversed && !c.copier_header && !c.ambiguous);
        assert_eq!(c.reset, 0xE000);
        assert_eq!(c.system, System::Pce);
    }
}

#[test]
fn copier_header_is_skipped() {
    let rom = card(32);
    let c = parse(&with_copier(&rom));
    assert!(c.copier_header);
    assert_eq!(c.banks, 32);
    assert_eq!(c.normalize(&with_copier(&rom)), rom);
}

#[test]
fn reversed_dump_is_found_and_undone() {
    let rom = card(32);
    let img = reversed(&rom);
    let c = parse(&img);
    assert!(c.reversed);
    assert_eq!(c.reset, 0xE000);
    assert_eq!(c.normalize(&img), rom);
    let both = with_copier(&img);
    let c = parse(&both);
    assert!(c.reversed && c.copier_header);
    assert_eq!(c.normalize(&both), rom);
}

#[test]
fn unclear_vectors_are_ambiguous_and_overridable() {
    let mut rom = card(16);
    rom[8192 - 10..8192].fill(0x11);
    let c = parse(&rom);
    assert!(c.ambiguous);
    let c = Card::parse(
        &rom,
        None,
        Options {
            reversed: Some(false),
            system: None,
        },
    )
    .expect("valid");
    assert!(!c.ambiguous && !c.reversed);
}

#[test]
fn sf2_mapper_windows() {
    let c = parse(&card(320));
    assert_eq!(c.mapper, Mapper::StreetFighter2);
    assert_eq!(c.bank_for(5, 3), 5);
    assert_eq!(c.bank_for(0x40, 0), 0x40);
    assert_eq!(c.bank_for(0x40, 2), 0x40 + 2 * 0x40);
    assert_eq!(c.bank_for(0x7F, 3), 0x40 + 3 * 0x40 + 0x3F);
}

#[test]
fn mirroring_of_odd_sizes() {
    let c = parse(&card(48));
    assert_eq!(c.bank_for(47, 0), 47);
    assert_eq!(c.bank_for(48, 0), 32);
    assert_eq!(c.bank_for(63, 0), 47);
    assert_eq!(c.bank_for(64, 0), 0);
    let c = parse(&card(16));
    assert_eq!(c.bank_for(16, 0), 0);
    assert_eq!(c.bank_for(127, 0), 15);
}

#[test]
fn supergrafx_by_extension_or_option() {
    let rom = card(16);
    let c = Card::parse(&rom, Some("sgx"), Options::default()).expect("valid");
    assert_eq!(c.system, System::SuperGrafx);
    let c = Card::parse(&rom, Some("pce"), Options::default()).expect("valid");
    assert_eq!(c.system, System::Pce);
    let o = Options {
        reversed: None,
        system: Some(System::SuperGrafx),
    };
    assert_eq!(
        Card::parse(&rom, None, o).expect("valid").system,
        System::SuperGrafx
    );
}

#[test]
fn bad_inputs_and_syscard_size() {
    assert_eq!(
        Card::parse(&[], None, Options::default()),
        Err(Error::Empty)
    );
    assert!(matches!(
        Card::parse(&[0; 1000], None, Options::default()),
        Err(Error::Unsupported(_))
    ));
    assert!(matches!(
        Card::parse(&card(400), None, Options::default()),
        Err(Error::Unsupported(_))
    ));
    assert_eq!(check_syscard(&vec![0; 262_144]), Ok(()));
    assert!(check_syscard(&[0; 10]).is_err());
    assert_eq!(check_syscard(&[]), Err(Error::Empty));
}
