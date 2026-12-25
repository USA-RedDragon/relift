//! The cartridge reader against synthetic images.

use relift_pokemini_formats::header::{END, VECTORS};
use relift_pokemini_formats::synth::{self, Spec};
use relift_pokemini_formats::{Error, Header, Layout, Marker, Region};

#[test]
fn header_decodes() {
    let rom = synth::rom(&Spec::default());
    let h = Header::parse(&rom).expect("a valid image");
    assert_eq!(h.marker, Marker::Mn);
    assert_eq!(h.code, "SYNT");
    assert_eq!(h.title, "SYNTH TEST");
    assert_eq!(&h.tag, b"2P");
    assert!(h.reserved_zero);
    assert_eq!(h.vectors.len(), 27);
    assert_eq!(h.reset().addr, 0x2102);
    assert_eq!(h.reset().key(), "reset");
    assert_eq!(h.vectors[26].addr, 0x219E);
    assert_eq!(h.vectors[26].key(), "cart");
    assert_eq!(h.layout.bytes, 64 * 1024);
}

#[test]
fn reset_slot_jumps_to_code() {
    let rom = synth::rom(&Spec::default());
    let h = Header::parse(&rom).expect("valid");
    let v = h.reset();
    assert_eq!(v.code, synth::jump(0x2102, END));
    let rel = u16::from_le_bytes([v.code[4], v.code[5]]);
    assert_eq!(u32::from(rel) + 0x2102 + 5, END);
    assert!(!v.is_blank());
}

#[test]
fn markers() {
    for (m, want) in [
        (*b"MN", Marker::Mn),
        (*b"PM", Marker::Pm),
        (*b"\0\0", Marker::Other([0, 0])),
    ] {
        let rom = synth::rom(&Spec {
            marker: m,
            ..Spec::default()
        });
        assert_eq!(Header::parse(&rom).expect("valid").marker, want);
    }
}

#[test]
fn blank_slots() {
    let mut v = vec![[0u8; 6]; VECTORS.len()];
    v[0] = synth::jump(0x2102, END);
    v[1] = [0xFF; 6];
    let rom = synth::rom(&Spec {
        vectors: Some(v),
        ..Spec::default()
    });
    let h = Header::parse(&rom).expect("valid");
    assert!(!h.vectors[0].is_blank());
    assert!(h.vectors[1].is_blank());
    assert!(h.vectors[2].is_blank());
}

#[test]
fn refusals() {
    let rom = synth::rom(&Spec {
        no_maker: true,
        ..Spec::default()
    });
    assert_eq!(Header::parse(&rom), Err(Error::NoMaker));
    assert_eq!(Header::parse(&[0; 0x21CF]), Err(Error::TooShort(0x21CF)));
    let big = vec![0; 2 * 1024 * 1024 + 1];
    assert_eq!(Header::parse(&big), Err(Error::TooLarge(big.len())));
    assert!(Error::NoMaker.to_string().starts_with("malformed"));
}

#[test]
fn text_is_sanitised() {
    let mut rom = synth::rom(&Spec::default());
    rom[0x21B0..0x21BC].copy_from_slice(b"AB\x01CD\xFFEF\0XYZ");
    rom[0x21C0] = 1;
    let h = Header::parse(&rom).expect("valid");
    assert_eq!(h.title, "AB CD EF");
    assert!(!h.reserved_zero);
}

#[test]
fn bus_map() {
    let l = Layout::of(512 * 1024).expect("a size");
    assert_eq!(l.region(0x0000), Region::Bios);
    assert_eq!(l.region(0x0FFF), Region::Bios);
    assert_eq!(l.region(0x1000), Region::Ram);
    assert_eq!(l.region(0x2000), Region::Io);
    assert_eq!(l.region(0x20FF), Region::Io);
    assert_eq!(l.region(0x2100), Region::Cart(0x2100));
    assert_eq!(l.region(0x08_2100), Region::Cart(0x2100));
    assert_eq!(l.region(0x1F_FFFF), Region::Cart(0x07_FFFF));
    assert_eq!(l.region(0x20_0000), Region::Open);
    assert_eq!(l.region(0xFF_FFFF), Region::Open);
}

#[test]
fn mirrors_and_odd_sizes() {
    let rom = synth::rom(&Spec {
        len: 48 * 1024,
        ..Spec::default()
    });
    let l = Layout::of(rom.len()).expect("a size");
    assert_eq!(l.span, 64 * 1024);
    assert_eq!(l.read(&rom, 0x1_0000 + 0x21A4), b'N');
    assert_eq!(l.read(&rom, 0xC000), 0xFF);
    assert_eq!(l.offset(0x1F_0010), 0x10);
    let full = Layout::of(2 * 1024 * 1024).expect("the bus size");
    assert_eq!(full.offset(0x1F_FFFF), 0x1F_FFFF);
}
