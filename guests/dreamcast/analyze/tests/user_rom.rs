//! The measurement a user runs on their own boot ROM, locally: the touched
//! hardware report and the trace of the GD-ROM reply to SPI 0x71. relift
//! never ships or fetches a ROM, so the test does nothing unless the user
//! names their file:
//!
//! `RELIFT_DC_BOOT=/path/to/dc_boot.bin cargo test -p relift-dreamcast-analyze --test user_rom -- --nocapture`
//!
//! It checks the file's shape with the import's check, runs the discovery
//! and prints the report; nothing about the ROM is written anywhere.

use relift_dreamcast_analyze::{Config, analyze};
use relift_dreamcast_formats::bootrom::BootRom;

#[test]
fn report_for_the_users_boot_rom() {
    let Some(path) = std::env::var_os("RELIFT_DC_BOOT") else {
        return;
    };
    let image = std::fs::read(&path).expect("read RELIFT_DC_BOOT");
    let rom = BootRom::check(&image).expect("not a boot ROM image");
    println!(
        "boot-rom {}",
        rom.version.as_deref().unwrap_or("(no version line)")
    );
    let report = analyze(&image, Config::default());
    print!("{}", report.text());
    println!(
        "spi-0x71 verdict: {}",
        if report.reply_71.sends.is_empty() {
            "no 0x71 packet with a constant command word was found: see unresolved transfers and data-port writes"
        } else if report.reply_71.checked() {
            "the ROM compares or branches on reply data (instructions above)"
        } else {
            "the ROM reads the reply but no compare or branch on it was found"
        }
    );
}
