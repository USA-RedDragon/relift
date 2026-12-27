use relift_nds_formats::{Header, Rom};

#[test]
fn decoded_header_exposes_decrypted_cartridge_metadata() {
    let mut bytes = vec![0u8; 0x8500];
    bytes[0x1d] = 0x40;
    for (at, word) in [
        (0x60, 0x0058_6000u32),
        (0x64, 0x0018_08f8),
        (0x70, 0x0201_5430),
        (0x74, 0x0380_a468),
        (0x160, 0x8200),
        (0x164, 4),
        (0x168, 0x0240_1000),
    ] {
        bytes[at..at + 4].copy_from_slice(&word.to_le_bytes());
    }
    bytes[0x94..0x98].copy_from_slice(&[0x01, 0x02, 0x03, 0x04]);
    bytes[0x8200..0x8204].copy_from_slice(b"TEST");
    let rom = Rom::parse(&bytes).unwrap();
    let header = &rom.header;
    assert_eq!(header.region, 0x40);
    assert_eq!(header.romctrl_normal, 0x0058_6000);
    assert_eq!(header.romctrl_key1, 0x0018_08f8);
    assert_eq!(header.arm9_autoload_hook, 0x0201_5430);
    assert_eq!(header.arm7_autoload_hook, 0x0380_a468);
    assert_eq!(header.nand_rom_end_units, 0x0201);
    assert_eq!(header.nand_rw_start_units, 0x0403);
    assert_eq!(header.debug_rom_ram, 0x0240_1000);
    assert_eq!(header.debug_rom.offset, 0x8200);
    assert_eq!(header.debug_rom.size, 4);
    assert_eq!(rom.debug_rom_bytes().unwrap(), Some(&b"TEST"[..]));
    assert!(
        Rom::parse(&bytes[..0x8203])
            .unwrap()
            .debug_rom_bytes()
            .is_err()
    );

    bytes[0x160..0x16c].fill(0);
    let rom = Rom::parse(&bytes).unwrap();
    assert!(rom.debug_rom_bytes().unwrap().is_none());
    assert!(Header::parse(&bytes[..0x1ff]).is_err());
}
