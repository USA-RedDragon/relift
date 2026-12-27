//! The cartridge reader against synthetic images.

use relift_genesis_formats::container::{SMD_BLOCK, SMD_HEADER, deinterleave, interleave};
use relift_genesis_formats::header::{Header, compute_checksum, device_name};
use relift_genesis_formats::mapper::MapperDecision;
use relift_genesis_formats::synth::{self, Spec, ram_field};
use relift_genesis_formats::{
    Cartridge, Container, Error, ExtraMemory, MapperKind, RamWidth, RegionField, RegionStyle,
    System, SystemString, VideoRegion,
};

#[test]
fn plain_rom_decodes() {
    let rom = synth::rom(&Spec::default());
    let c = Cartridge::parse(&rom, Some("bin")).expect("a valid image");
    let h = &c.header;
    assert_eq!(c.container, Container::Raw);
    assert_eq!(h.system_type, "SEGA MEGA DRIVE");
    assert_eq!(h.system_string, SystemString::MegaDrive);
    assert_eq!(h.copyright, "(C)TEST 2001.JAN");
    assert_eq!(h.publisher.as_deref(), Some("TEST"));
    assert_eq!(h.year.as_deref(), Some("2001"));
    assert_eq!(h.month.as_deref(), Some("JAN"));
    assert_eq!(h.domestic_title, "SYNTHETIC CARTRIDGE");
    assert_eq!(h.software_type.as_deref(), Some("GM"));
    assert_eq!(h.serial_number.as_deref(), Some("00000001"));
    assert_eq!(h.revision.as_deref(), Some("00"));
    assert_eq!(h.devices, "J");
    assert_eq!((h.rom_start, h.rom_end), (0, 0x7_FFFF));
    assert_eq!((h.ram_start, h.ram_end), (0xFF_0000, 0xFF_FFFF));
    assert_eq!(h.extra_memory, ExtraMemory::None);
    assert!(h.modem.is_none());
    assert!(h.checksum_ok);
    assert_eq!(c.system, System::Genesis);
    assert_eq!(c.mapper.kind, MapperKind::Plain);
}

#[test]
fn device_field_distinguishes_multitap_from_its_supported_peripherals() {
    let mut rom = synth::rom(&Spec::default());
    rom[0x190..0x194].copy_from_slice(b"J46M");
    let h = Header::parse(&rom).expect("valid device field");
    assert_eq!(h.devices, "J46M");
    assert_eq!(device_name('4'), "multitap");
    assert_eq!(device_name('6'), "6-button controller");
    assert_eq!(device_name('M'), "mouse");
}

#[test]
fn unpadded_raw_header_wins_over_copier_extension_and_marker() {
    for len in [SMD_HEADER + SMD_BLOCK, SMD_HEADER + SMD_BLOCK + 1] {
        let mut raw = synth::rom(&Spec {
            len,
            ..Spec::default()
        });
        raw[8..10].copy_from_slice(&[0xAA, 0xBB]);
        let image = Cartridge::parse(&raw, Some("smd")).expect("raw header survives");
        assert_eq!(image.container, Container::Raw);
        assert_eq!(image.rom, raw);
        assert_eq!(image.image_bytes, len);
        assert_eq!(image.header.domestic_title, "SYNTHETIC CARTRIDGE");
        assert!(image.header.checksum_ok);
    }
}

#[test]
fn checksum_sums_words_from_0x200() {
    let mut rom = vec![0u8; 0x208];
    rom[0x200..0x204].copy_from_slice(&[0x12, 0x34, 0xFF, 0xFF]);
    rom[0x204..0x208].copy_from_slice(&[0, 2, 0, 0]);
    assert_eq!(
        compute_checksum(&rom),
        0x1234u16.wrapping_add(0xFFFF).wrapping_add(2)
    );
    let mut odd = rom.clone();
    odd.push(0x80);
    assert_eq!(
        compute_checksum(&odd),
        compute_checksum(&rom).wrapping_add(0x8000)
    );
}

#[test]
fn a_bad_checksum_is_reported() {
    let mut rom = synth::rom(&Spec::default());
    rom[0x400] ^= 0xFF;
    let h = Header::parse(&rom).expect("a header");
    assert!(!h.checksum_ok);
    assert_ne!(h.checksum, h.computed_checksum);
}

#[test]
fn short_and_empty_images_fail() {
    assert_eq!(Cartridge::parse(&[], None).unwrap_err(), Error::Empty);
    assert_eq!(
        Cartridge::parse(&[0; 0x1FF], None).unwrap_err(),
        Error::TooShort(0x1FF)
    );
}

#[test]
fn smd_round_trips_and_is_detected() {
    let raw = synth::rom(&Spec::default());
    let smd = synth::rom(&Spec {
        smd: true,
        ..Spec::default()
    });
    assert_eq!(smd.len(), SMD_HEADER + raw.len());
    assert_eq!(deinterleave(&smd), raw);
    assert_eq!(interleave(&raw), smd);
    for ext in [None, Some("bin"), Some("smd")] {
        assert_eq!(Container::detect(&smd, ext), Container::Smd);
    }
    let c = Cartridge::parse(&smd, Some("smd")).expect("a valid image");
    assert_eq!(c.container, Container::Smd);
    assert_eq!(c.rom, raw);
    assert!(c.header.checksum_ok);
}

#[test]
fn smd_without_marker_is_found_by_extension_or_content() {
    let raw = synth::rom(&Spec::default());
    let mut smd = interleave(&raw);
    smd[8] = 0;
    smd[9] = 0;
    assert_eq!(Container::detect(&smd, None), Container::Smd);
    let mut blank = vec![0u8; SMD_HEADER + SMD_BLOCK];
    blank[8] = 0;
    assert_eq!(Container::detect(&blank, None), Container::Raw);
    assert_eq!(Container::detect(&blank, Some(".SMD")), Container::Smd);
}

#[test]
fn raw_image_of_odd_shape_stays_raw() {
    let rom = synth::rom(&Spec {
        len: SMD_HEADER + SMD_BLOCK,
        ..Spec::default()
    });
    assert_eq!(Container::detect(&rom, None), Container::Raw);
    let mut marked = rom.clone();
    marked[8] = 0xAA;
    marked[9] = 0xBB;
    assert_eq!(Container::detect(&marked, None), Container::Raw);
}

#[test]
fn system_strings_classify() {
    for (s, k) in [
        ("SEGA MEGA DRIVE", SystemString::MegaDrive),
        ("SEGA GENESIS", SystemString::Genesis),
        ("SEGA 32X", SystemString::Sega32x),
        ("SEGA SSF", SystemString::Ssf),
        ("SEGA PICO", SystemString::OtherSega),
        ("SEGA EVERDRIVE", SystemString::OtherSega),
        ("MEGA DRIVE", SystemString::NotSega),
        ("", SystemString::NotSega),
    ] {
        assert_eq!(SystemString::classify(s), k, "{s:?}");
    }
}

#[test]
fn thirty_two_x_is_found_by_string_or_mars_entry() {
    let by_string = synth::rom(&Spec {
        system: "SEGA 32X".into(),
        ..Spec::default()
    });
    let c = Cartridge::parse(&by_string, None).expect("a valid image");
    assert_eq!(c.system, System::Sega32x);
    let by_mars = synth::rom(&Spec {
        mars: true,
        ..Spec::default()
    });
    let c = Cartridge::parse(&by_mars, None).expect("a valid image");
    assert_eq!(c.system, System::Sega32x);
    assert!(c.system_reason.contains("MARS"));
    let plain = synth::rom(&Spec::default());
    assert_eq!(
        Cartridge::parse(&plain, None)
            .expect("a valid image")
            .system,
        System::Genesis
    );
}

fn ram(type_byte: u8, mark: u8, start: u32, end: u32) -> Header {
    let rom = synth::rom(&Spec {
        extra: Some(ram_field(type_byte, mark, start, end)),
        ..Spec::default()
    });
    Header::parse(&rom).expect("a header")
}

#[test]
fn sram_descriptors_decode() {
    for (t, saves, width) in [
        (0xA0, false, RamWidth::Word),
        (0xB0, false, RamWidth::Even),
        (0xB8, false, RamWidth::Odd),
        (0xE0, true, RamWidth::Word),
        (0xF0, true, RamWidth::Even),
        (0xF8, true, RamWidth::Odd),
    ] {
        let h = ram(t, 0x20, 0x20_0001, 0x20_FFFF);
        let d = h.ram().expect("a descriptor");
        assert_eq!(d.saves, saves, "{t:#X}");
        assert_eq!(d.width, width, "{t:#X}");
        assert!(!d.eeprom);
        assert!(d.in_sram_window());
    }
    let h = ram(0xF8, 0x20, 0x20_0001, 0x20_FFFF);
    assert_eq!(h.ram().and_then(|d| d.size_bytes), Some(0x8000));
    let h = ram(0xE0, 0x20, 0xFF_0000, 0xFF_01FF);
    assert_eq!(h.ram().and_then(|d| d.size_bytes), Some(0x200));
}

#[test]
fn eeprom_descriptor_is_hinted() {
    let h = ram(0xE8, 0x40, 0x20_0001, 0x20_0001);
    let d = h.ram().expect("a descriptor");
    assert!(d.eeprom);
    assert!(d.saves);
    let d = MapperDecision::guess(0x8_0000, &h);
    assert!(d.eeprom);
    assert_eq!(d.kind, MapperKind::Plain);
}

#[test]
fn bad_extra_memory_is_unknown() {
    let mut f = ram_field(0xF8, 0x20, 0x20_0001, 0x20_FFFF);
    f[0] = b'X';
    let rom = synth::rom(&Spec {
        extra: Some(f),
        ..Spec::default()
    });
    let h = Header::parse(&rom).expect("a header");
    assert!(matches!(h.extra_memory, ExtraMemory::Unknown(_)));
    assert!(h.ram().is_none());
}

#[test]
fn modem_field_is_read() {
    let rom = synth::rom(&Spec {
        modem: "MOTEST01,1W0".into(),
        ..Spec::default()
    });
    let h = Header::parse(&rom).expect("a header");
    assert_eq!(h.modem.as_deref(), Some("MOTEST01,1W0"));
    assert!(h.modem_supported());
}

#[test]
fn old_style_regions() {
    let f = RegionField::parse(b"JUE");
    assert_eq!(f.style, RegionStyle::Old);
    assert_eq!(
        f.supported(),
        [
            VideoRegion::Americas,
            VideoRegion::Japan,
            VideoRegion::Europe
        ]
    );
    assert_eq!(f.preferred(), VideoRegion::Americas);
    let f = RegionField::parse(b"J  ");
    assert_eq!(f.supported(), [VideoRegion::Japan]);
    assert_eq!(f.preferred(), VideoRegion::Japan);
    let f = RegionField::parse(b" E ");
    assert_eq!(f.style, RegionStyle::Old);
    assert_eq!(f.preferred(), VideoRegion::Europe);
    assert!(f.preferred().pal());
    let f = RegionField::parse(b"  U");
    assert_eq!(f.preferred(), VideoRegion::Americas);
}

#[test]
fn new_style_regions() {
    for (c, jp, jpal, am, eu) in [
        (b'1', true, false, false, false),
        (b'4', false, false, true, false),
        (b'8', false, false, false, true),
        (b'5', true, false, true, false),
        (b'A', false, true, false, true),
        (b'F', true, true, true, true),
    ] {
        let f = RegionField::parse(&[c, b' ', b' ']);
        assert_eq!(f.style, RegionStyle::New, "{}", c as char);
        assert_eq!(
            (f.japan, f.japan_pal, f.americas, f.europe),
            (jp, jpal, am, eu),
            "{}",
            c as char
        );
    }
    assert_eq!(RegionField::parse(b"8  ").preferred(), VideoRegion::Europe);
    assert_eq!(
        RegionField::parse(b"C  ").supported(),
        [VideoRegion::Americas, VideoRegion::Europe]
    );
    assert_eq!(
        RegionField::parse(b"D  ").preferred(),
        VideoRegion::Americas
    );
    assert_eq!(
        RegionField::parse(b"2  ").preferred(),
        VideoRegion::JapanPal
    );
    assert!(VideoRegion::JapanPal.domestic());
}

#[test]
fn blank_and_unknown_regions_default_to_the_americas() {
    let f = RegionField::parse(b"   ");
    assert_eq!(f.style, RegionStyle::Blank);
    assert_eq!(f.preferred(), VideoRegion::Americas);
    let f = RegionField::parse(b"?!x");
    assert_eq!(f.style, RegionStyle::Unknown);
    assert!(f.supported().is_empty());
    assert_eq!(f.preferred(), VideoRegion::Americas);
}

#[test]
fn big_rom_gets_the_ssf_mapper() {
    let rom = synth::rom(&Spec {
        len: 5 * 0x10_0000,
        ..Spec::default()
    });
    let c = Cartridge::parse(&rom, None).expect("a valid image");
    assert_eq!(c.mapper.kind, MapperKind::Ssf2);
    assert!(c.mapper.reason.contains("4 MiB"));
    let exact = synth::rom(&Spec {
        len: 0x40_0000,
        ..Spec::default()
    });
    let c = Cartridge::parse(&exact, None).expect("a valid image");
    assert_eq!(c.mapper.kind, MapperKind::Plain);
}

#[test]
fn ssf_system_string_selects_the_ssf_mapper() {
    let rom = synth::rom(&Spec {
        system: "SEGA SSF".into(),
        ..Spec::default()
    });
    let c = Cartridge::parse(&rom, None).expect("a valid image");
    assert_eq!(c.mapper.kind, MapperKind::Ssf2);
    assert_eq!(c.system, System::Genesis);
}

#[test]
fn sram_at_0x200000_selects_the_toggle_mapper() {
    let small = synth::rom(&Spec {
        extra: Some(ram_field(0xF8, 0x20, 0x20_0001, 0x20_FFFF)),
        len: 0x10_0000,
        ..Spec::default()
    });
    let c = Cartridge::parse(&small, None).expect("a valid image");
    assert_eq!(c.mapper.kind, MapperKind::Sram);
    assert!(c.mapper.sram_window);
    assert!(!c.mapper.toggle_needed);
    let large = synth::rom(&Spec {
        extra: Some(ram_field(0xF8, 0x20, 0x20_0001, 0x20_FFFF)),
        len: 0x30_0000,
        ..Spec::default()
    });
    let c = Cartridge::parse(&large, None).expect("a valid image");
    assert_eq!(c.mapper.kind, MapperKind::Sram);
    assert!(c.mapper.toggle_needed);
}

#[test]
fn text_replaces_non_ascii() {
    let mut rom = synth::rom(&Spec::default());
    rom[0x120] = 0x93;
    let h = Header::parse(&rom).expect("a header");
    assert!(h.domestic_title.starts_with('?'));
}
