//! The 7800 cartridge reader against synthetic images.

use relift_a7800_formats::header::build;
use relift_a7800_formats::synth::blank;
use relift_a7800_formats::{Cartridge, Error, Mapper, Source};

fn with_header(version: u8, rom: &[u8], cart_type: u16) -> Vec<u8> {
    let mut v = build(version, "synthetic", rom.len() as u32, cart_type);
    v.extend_from_slice(rom);
    v
}

#[test]
fn headerless_linear_sizes() {
    for (len, addr) in [
        (8192, 0xE000),
        (16384, 0xC000),
        (32768, 0x8000),
        (49152, 0x4000),
    ] {
        let c = Cartridge::parse(&blank(len, &[]), None).expect("valid");
        assert!(c.header.is_none());
        assert_eq!(c.layout.mapper, Mapper::Linear);
        assert_eq!(c.layout.load_addr, Some(addr));
        assert_eq!(c.layout.source, Source::Size);
        assert!(!c.layout.ambiguous);
    }
}

#[test]
fn headerless_banked_sizes_are_ambiguous() {
    let c = Cartridge::parse(&blank(131_072, &[]), None).expect("valid");
    assert_eq!(c.layout.mapper, Mapper::SuperGame);
    assert_eq!((c.layout.banks, c.layout.bank_size), (8, 16384));
    assert!(c.layout.ambiguous);
    assert_eq!(c.layout.alternatives, vec![Mapper::Activision]);
    assert_eq!(c.layout.window, Some((0x8000, 0xC000)));
    let c = Cartridge::parse(&blank(65536, &[]), None).expect("valid");
    assert_eq!(c.layout.mapper, Mapper::Absolute);
    assert!(c.layout.ambiguous);
    let c = Cartridge::parse(&blank(147_456, &[]), None).expect("valid");
    assert_eq!((c.layout.mapper, c.layout.banks), (Mapper::SuperGame, 9));
}

#[test]
fn override_picks_among_fitting_mappers() {
    let rom = blank(131_072, &[]);
    let c = Cartridge::parse(&rom, Some("activision")).expect("fits");
    assert_eq!(c.layout.mapper, Mapper::Activision);
    assert_eq!(c.layout.source, Source::Override);
    assert!(!c.layout.ambiguous);
    assert_eq!(
        Cartridge::parse(&rom, Some("absolute")),
        Err(Error::SizeMismatch {
            mapper: "absolute".into(),
            len: 131_072
        })
    );
    assert_eq!(
        Cartridge::parse(&rom, Some("nope")),
        Err(Error::UnknownMapper("nope".into()))
    );
}

#[test]
fn header_fields_v3() {
    let rom = blank(32768, &[]);
    let img = with_header(3, &rom, 0x0140);
    let c = Cartridge::parse(&img, None).expect("valid");
    let h = c.header.expect("header");
    assert_eq!(
        (h.version, h.title.as_str(), h.rom_size),
        (3, "synthetic", 32768)
    );
    assert!(h.flags.pokey_4000 || h.flags.pokey_450);
    assert_eq!((c.rom_offset, c.rom_len), (128, 32768));
    assert_eq!(c.layout.source, Source::Header);
    assert_eq!(c.layout.mapper, Mapper::Linear);
}

#[test]
fn header_mapper_bits_and_v4_byte() {
    let rom = blank(131_072, &[]);
    let sg = Cartridge::parse(&with_header(3, &rom, 0x0200), None).expect("valid");
    assert_eq!(sg.layout.mapper, Mapper::SuperGame);
    assert!(!sg.layout.ambiguous);
    let act = Cartridge::parse(&with_header(3, &rom, 0x0002), None).expect("valid");
    assert_eq!(act.layout.mapper, Mapper::Activision);
    let mut v4 = with_header(4, &rom, 0);
    v4[64] = 2;
    let c = Cartridge::parse(&v4, None).expect("valid");
    assert_eq!(c.layout.mapper, Mapper::Activision);
}

#[test]
fn header_flags_ram_and_ym() {
    let rom = blank(131_072, &[]);
    let img = with_header(3, &rom, 0x0A00 | 0x0004 | 0x0800);
    let h = Cartridge::parse(&img, None)
        .expect("valid")
        .header
        .expect("h");
    assert!(h.flags.ram_6000 || h.flags.ym2151 || h.flags.pokey_800);
}

#[test]
fn header_controllers_tv_and_title() {
    let rom = blank(16384, &[]);
    let mut img = with_header(4, &rom, 0);
    img[55] = 1;
    img[56] = 3;
    img[57] = 1;
    img[58] = 2;
    let h = Cartridge::parse(&img, None)
        .expect("valid")
        .header
        .expect("h");
    assert_eq!(h.controllers, [1, 3]);
    assert!(h.pal);
    assert_eq!(h.save_device, 2);
}

#[test]
fn truncated_and_trailing() {
    let mut img = build(3, "t", 32768, 0);
    img.extend(blank(16384, &[]));
    assert_eq!(
        Cartridge::parse(&img, None),
        Err(Error::Truncated {
            declared: 32768,
            present: 16384
        })
    );
    let mut img = build(3, "t", 16384, 0);
    img.extend(blank(16384 + 256, &[]));
    let c = Cartridge::parse(&img, None).expect("valid");
    assert_eq!(c.rom_len, 16384);
    assert!(c.layout.reasons.iter().any(|r| r.contains("trailing")));
}

#[test]
fn bad_inputs() {
    assert_eq!(Cartridge::parse(&[], None), Err(Error::Empty));
    assert_eq!(
        Cartridge::parse(&blank(1000, &[]), None),
        Err(Error::UnknownSize(1000))
    );
}
