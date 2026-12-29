#[path = "../src/reset.rs"]
mod reset;

use rustyboi_core_lib::{cartridge::Cartridge, memory::Addressable};

fn cartridge() -> Cartridge {
    let mut rom = vec![0; 0x1_0000];
    rom[0x147..=0x149].copy_from_slice(&[0x20, 1, 3]);
    rom[0x4000] = 0x42;
    rom[0xa000] = 0x99;
    let mut cart = Cartridge::from_bytes(&rom).unwrap();
    cart.write(0x2000, 5);
    assert_eq!(cart.read(0x4000), 0x99);
    cart
}

#[test]
fn reset_runs_even_when_flash_export_fails() {
    let mut cart = cartridge();
    let status = reset::preserve(
        &mut cart,
        |c, bytes| c.export_save_flash(&mut bytes[1..]),
        |_, _| panic!("no valid snapshot"),
    );
    assert_eq!(cart.read(0x4000), 0x42);
    assert_eq!(status, -1);
}

#[test]
fn reset_reports_failed_flash_restore() {
    let mut cart = cartridge();
    let status = reset::preserve(&mut cart, Cartridge::export_save_flash, |c, bytes| {
        c.import_save_flash(&bytes[1..])
    });
    assert_eq!(cart.read(0x4000), 0x42);
    assert_eq!(status, -2);
}
