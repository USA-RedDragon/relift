//! The Lynx reader against synthetic images.

use relift_lynx_formats::bll::Bll;
use relift_lynx_formats::lnx::{Eeprom, Header, Rotation};
use relift_lynx_formats::synth;
use relift_lynx_formats::{Cartridge, Error, Kind};

#[test]
fn lnx_header_decodes() {
    let img = synth::lnx(0x20000, 0, "Demo", 1, 3);
    let h = Header::parse(&img).expect("a header");
    assert_eq!(h.bank0, 0x20000);
    assert_eq!(h.bank1, 0);
    assert_eq!(h.name, "Demo");
    assert_eq!(h.manufacturer, "Test");
    assert_eq!(h.rotation, Rotation::Left);
    assert_eq!(h.eeprom, Eeprom { raw: 3 });
    assert_eq!(h.eeprom.kind(), Some("93C66"));
}

#[test]
fn lnx_regions_follow_the_header() {
    let img = synth::lnx(0x20000, 0x10000, "Two", 0, 0);
    let c = Cartridge::parse(&img, Some("lnx")).expect("a cartridge");
    assert_eq!(c.kind, Kind::Lnx);
    assert_eq!(c.banks[0].offset, 64);
    assert_eq!(c.banks[0].len, 0x20000);
    assert_eq!(c.banks[1].offset, 64 + 0x20000);
    assert_eq!(c.banks[1].len, 0x10000);
    let l = c.encrypted_loader.expect("a loader block");
    assert_eq!((l.offset, l.len), (64, 256));
}

#[test]
fn truncated_lnx_clamps_the_banks() {
    let mut img = synth::lnx(0x20000, 0, "Cut", 0, 0);
    img.truncate(64 + 0x1000);
    let c = Cartridge::parse(&img, None).expect("a cartridge");
    assert_eq!(c.banks[0].len, 0x1000);
}

#[test]
fn headerless_sizes() {
    for len in [0x20000, 0x40000, 0x80000] {
        let c = Cartridge::parse(&synth::headerless(len), Some("lyx")).expect("a cartridge");
        assert_eq!(c.kind, Kind::Headerless);
        assert_eq!(c.banks[0].len, len);
        assert_eq!(c.encrypted_loader.expect("loader").offset, 0);
    }
    assert!(matches!(
        Cartridge::parse(&synth::headerless(0x30000), Some("lyx")),
        Err(Error::Unsupported(_))
    ));
}

#[test]
fn bll_program_decodes() {
    let img = synth::bll(0x0200, 100, false);
    let b = Bll::parse(&img).expect("a program");
    assert_eq!(b.load_address, 0x0200);
    assert_eq!(b.length, 110);
    assert_eq!(b.payload, 100);
    assert!(b.length_ok);
    let c = Cartridge::parse(&img, Some("o")).expect("a cartridge");
    assert_eq!(c.kind, Kind::Bll);
    assert!(c.encrypted_loader.is_none());
    let p = c.program.expect("program data");
    assert_eq!((p.offset, p.len), (10, 100));
}

#[test]
fn bll_bad_length_is_flagged() {
    let b = Bll::parse(&synth::bll(0x0400, 8, true)).expect("a program");
    assert!(!b.length_ok);
}

#[test]
fn empty_and_short_images_fail() {
    assert_eq!(Cartridge::parse(&[], None), Err(Error::Empty));
    assert_eq!(
        Cartridge::parse(b"LYNX", None),
        Err(Error::Truncated("LNX header"))
    );
}
