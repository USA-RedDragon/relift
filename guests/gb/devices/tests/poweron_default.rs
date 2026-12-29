#![cfg(not(feature = "authored-boot-fixture"))]

use relift_gb_devices::Rlgbd;

#[test]
fn fixture_titles_keep_ordinary_cartridge_startup() {
    for title in [b"RLFF50T ", b"RLA000N ", b"RLA000C "] {
        let mut rom = [0; 0x8000];
        rom[0x134..0x13C].copy_from_slice(title);
        rom[0x40] = 0xA6;
        rom[0x4000] = 0xA7;
        let gb = Rlgbd::new(0, &rom).unwrap();
        assert_eq!(gb.regs().pc, 0x0100);
        assert_eq!(gb.read_memory(0xFF50), 0xFF);
        assert_eq!(gb.read_memory(0x0040), 0xA6);
        assert_eq!(gb.read_memory(0x4000), 0xA7);
    }
}
