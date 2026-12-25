//! The cartridge reader against synthetic images.

use relift_ws_formats::footer::sum;
use relift_ws_formats::synth::{self, Spec};
use relift_ws_formats::{Error, Footer, Mapper, RomSize, Save};

/// coverage-test: ws/formats footer.jump footer.publisher footer.color footer.game_id footer.version footer.checksum flags.bus16
#[test]
fn default_footer_decodes() {
    let rom = synth::rom(&Spec::default());
    let f = Footer::parse(&rom).expect("a valid image");
    assert_eq!((f.entry_segment, f.entry_offset), (0x4000, 0x0000));
    assert_eq!(f.entry(), 0x4_0000);
    assert_eq!(f.publisher, 0xFF);
    assert!(f.color);
    assert_eq!(f.game_id, 0x42);
    assert_eq!(f.version, 0x80);
    assert_eq!(f.rom_size, RomSize::from_code(0));
    assert_eq!(f.rom_size.bytes, Some(128 * 1024));
    assert_eq!(f.save, Save::Eeprom(128));
    assert!(!f.vertical && f.rom_16bit && !f.rom_wait);
    assert_eq!(f.mapper, Mapper::Bandai2001);
    assert!(!f.rtc);
    assert!(f.checksum_ok());
    assert_eq!(f.banks(), 2);
}

/// coverage-test: ws/formats footer.checksum
#[test]
fn checksum_is_the_sum_of_all_but_its_bytes() {
    let rom = synth::rom(&Spec {
        bad_checksum: true,
        ..Spec::default()
    });
    let f = Footer::parse(&rom).expect("parses");
    assert!(!f.checksum_ok());
    assert_eq!(f.computed, sum(&rom[..rom.len() - 2]));
    assert_eq!(f.checksum, f.computed.wrapping_add(1));
}

/// coverage-test: ws/formats save.00 save.01 save.02 save.03 save.04 save.05 save.10 save.20 save.50
#[test]
fn save_codes() {
    for (code, want) in [
        (0x00, Save::None),
        (0x01, Save::Sram(32 * 1024)),
        (0x02, Save::Sram(32 * 1024)),
        (0x03, Save::Sram(128 * 1024)),
        (0x04, Save::Sram(256 * 1024)),
        (0x05, Save::Sram(512 * 1024)),
        (0x10, Save::Eeprom(128)),
        (0x20, Save::Eeprom(2048)),
        (0x50, Save::Eeprom(1024)),
        (0x33, Save::Other(0x33)),
    ] {
        let rom = synth::rom(&Spec {
            save: code,
            ..Spec::default()
        });
        assert_eq!(Footer::parse(&rom).expect("parses").save, want, "{code:#x}");
    }
}

/// coverage-test: ws/formats rom.00 rom.01 rom.02 rom.03 rom.04 rom.05 rom.06 rom.07 rom.08 rom.09
#[test]
fn rom_size_codes() {
    let kib = [128, 256, 512, 1024, 2048, 3072, 4096, 6144, 8192, 16384];
    for (code, k) in kib.iter().enumerate() {
        assert_eq!(RomSize::from_code(code as u8).bytes, Some(k * 1024));
    }
    assert_eq!(RomSize::from_code(0x0A).bytes, None);
}

/// coverage-test: ws/formats flags.vertical flags.wait mapper.2003 footer.maintenance
#[test]
fn flags_and_mapper() {
    let rom = synth::rom(&Spec {
        flags: 0x09,
        mapper: 0x01,
        maintenance: 0x80,
        ..Spec::default()
    });
    let f = Footer::parse(&rom).expect("parses");
    assert!(f.vertical && !f.rom_16bit && f.rom_wait);
    assert_eq!(f.mapper, Mapper::Bandai2003);
    assert!(f.rtc);
    assert_eq!(f.maintenance, 0x80);
    let rom = synth::rom(&Spec {
        mapper: 0x07,
        ..Spec::default()
    });
    assert_eq!(
        Footer::parse(&rom).expect("parses").mapper,
        Mapper::Other(7)
    );
}

/// coverage-test: ws/formats map.linear map.bank0 map.bank1
#[test]
fn banks_sit_at_the_top() {
    let rom = synth::rom(&Spec {
        len: 4 * 0x1_0000,
        ..Spec::default()
    });
    let f = Footer::parse(&rom).expect("parses");
    assert_eq!(f.bank_offset(0xFF), Some(3 * 0x1_0000));
    assert_eq!(f.bank_offset(0xFC), Some(0));
    assert_eq!(f.bank_offset(0x00), Some(0));
    assert_eq!(f.bank_offset(0x01), Some(0x1_0000));
    let odd = synth::rom(&Spec {
        len: 3 * 0x1_0000,
        ..Spec::default()
    });
    let f = Footer::parse(&odd).expect("parses");
    assert_eq!(f.bank_offset(0xFF), Some(2 * 0x1_0000));
    assert_eq!(f.bank_offset(0xFD), Some(0));
    assert_eq!(f.bank_offset(0xFC), None);
    for b in 0..=255u8 {
        if let Some(o) = f.bank_offset(b) {
            assert_eq!(usize::from(odd[o]), o / 0x1_0000);
        }
    }
}

#[test]
fn bad_images() {
    assert_eq!(Footer::parse(&[0; 100]), Err(Error::TooShort(100)));
    assert_eq!(
        Footer::parse(&vec![0; 0x1_0001]),
        Err(Error::NotBanks(0x1_0001))
    );
    assert_eq!(
        Footer::parse(&vec![0; 257 * 0x1_0000]),
        Err(Error::TooLong(257 * 0x1_0000))
    );
    let rom = synth::rom(&Spec {
        jump: 0x90,
        ..Spec::default()
    });
    assert_eq!(Footer::parse(&rom), Err(Error::NoJump(0x90)));
}
