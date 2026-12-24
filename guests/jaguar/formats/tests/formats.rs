//! The Jaguar reader against synthetic images.

use relift_jaguar_formats::abs::Abs;
use relift_jaguar_formats::coff::Coff;
use relift_jaguar_formats::synth;
use relift_jaguar_formats::{Error, Image, Kind};

#[test]
fn rom_maps_at_800000_with_entry_802000() {
    let img = synth::rom(0x20_0000, true);
    let i = Image::parse(&img, Some("j64"), None).expect("an image");
    assert_eq!(i.kind, Kind::Rom);
    let r = i.rom.expect("rom facts");
    assert_eq!((r.base, r.entry, r.len), (0x80_0000, 0x80_2000, 0x20_0000));
    assert!(r.header_marker);
    assert_eq!(i.entry, Some(0x80_2000));
}

#[test]
fn rom_without_marker_is_still_a_rom() {
    let i = Image::parse(&synth::rom(0x10_0000, false), Some("rom"), None).expect("an image");
    assert!(!i.rom.expect("rom facts").header_marker);
}

#[test]
fn oversize_rom_is_refused() {
    assert!(matches!(
        Image::parse(&vec![0u8; 0x60_0001], Some("j64"), None),
        Err(Error::Unsupported(_))
    ));
}

#[test]
fn abs_601a_decodes() {
    let img = synth::abs(false, 100, 20, 0x4000);
    let a = Abs::parse(&img).expect("a header");
    assert!(!a.long_header);
    assert_eq!((a.text, a.data, a.bss), (100, 20, 16));
    assert_eq!(a.text_start, 0x4000);
    assert_eq!(a.payload_offset, 28);
    assert!(a.fits);
    let i = Image::parse(&img, Some("jag"), None).expect("an image");
    assert_eq!((i.kind, i.entry), (Kind::Abs, Some(0x4000)));
}

#[test]
fn abs_601b_has_data_and_bss_starts() {
    let img = synth::abs(true, 64, 32, 0x5000);
    let a = Abs::parse(&img).expect("a header");
    assert!(a.long_header);
    assert_eq!(a.payload_offset, 36);
    assert_eq!(a.data_start, Some(0x5040));
    assert_eq!(a.bss_start, Some(0x5060));
}

#[test]
fn abs_cut_short_is_flagged() {
    let mut img = synth::abs(false, 100, 20, 0x4000);
    img.truncate(60);
    assert!(!Abs::parse(&img).expect("a header").fits);
    assert_eq!(Abs::parse(&img[..10]), Err(Error::Truncated("ABS header")));
}

#[test]
fn coff_decodes_sections_and_entry() {
    let img = synth::coff(0x4000, 48, 0x4010);
    let c = Coff::parse(&img).expect("a header");
    assert_eq!(c.entry, Some(0x4010));
    assert_eq!(c.sections.len(), 1);
    let s = &c.sections[0];
    assert_eq!((s.name.as_str(), s.address, s.size), (".text", 0x4000, 48));
    assert!(s.fits);
    let i = Image::parse(&img, Some("cof"), None).expect("an image");
    assert_eq!((i.kind, i.entry), (Kind::Coff, Some(0x4010)));
}

#[test]
fn coff_cut_short_fails_or_flags() {
    let img = synth::coff(0x4000, 48, 0x4010);
    assert!(
        !Coff::parse(&img[..img.len() - 8])
            .expect("headers")
            .sections[0]
            .fits
    );
    assert_eq!(
        Coff::parse(&img[..40]),
        Err(Error::Truncated("COFF section headers"))
    );
}

#[test]
fn raw_needs_a_load_address() {
    let bytes = [1u8, 2, 3, 4];
    assert!(matches!(
        Image::parse(&bytes, Some("bin"), None),
        Err(Error::Unsupported(_))
    ));
    let i = Image::parse(&bytes, Some("bin"), Some(0x4000)).expect("an image");
    assert_eq!(
        (i.kind, i.raw_load, i.entry),
        (Kind::Raw, Some(0x4000), Some(0x4000))
    );
}

#[test]
fn empty_fails() {
    assert_eq!(Image::parse(&[], None, None), Err(Error::Empty));
}
