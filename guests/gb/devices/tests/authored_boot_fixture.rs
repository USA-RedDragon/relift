use rustyboi_core_lib::cartridge::Cartridge;
use rustyboi_core_lib::gb::{GB, Hardware};

#[test]
fn reset_restores_authored_boot_map_and_clears_ff50() {
    for (model, upper) in [(Hardware::DMG, 0x8E), (Hardware::CGBE, 0x00)] {
        let mut rom = [0; 0x8000];
        rom[0x0040] = 0xA6;
        rom[0x0100] = 0x21;
        rom[0x01FF] = 0x37;
        rom[0x0200] = 0x8E;
        rom[0x08FF] = 0x7C;
        rom[0x0900] = 0xB3;
        rom[0x0143] = u8::from(model == Hardware::CGBE) << 7;
        let mut page = [0; 256];
        page[0x40] = 0x3C;
        let mut gb = GB::new(model);
        gb.insert(Cartridge::from_bytes(&rom).unwrap());
        gb.install_authored_boot_fixture(&page);
        for _ in 0..2 {
            assert_eq!(gb.read_memory(0xFF50), 0);
            assert_eq!(gb.read_memory(0x0040), 0x3C);
            assert_eq!(gb.read_memory(0x0100), 0x21);
            assert_eq!(gb.read_memory(0x01FF), 0x37);
            assert_eq!(gb.read_memory(0x0200), upper);
            assert_eq!(gb.read_memory(0x08FF), if upper == 0 { 0 } else { 0x7C });
            assert_eq!(gb.read_memory(0x0900), 0xB3);
            gb.write_memory(0xFF50, 0x80);
            assert_eq!(gb.read_memory(0xFF50), 0xFF);
            assert_eq!(gb.read_memory(0x0040), 0xA6);
            assert_eq!(gb.read_memory(0x0200), 0x8E);
            assert_eq!(gb.read_memory(0x08FF), 0x7C);
            gb.reset();
        }
    }
}
