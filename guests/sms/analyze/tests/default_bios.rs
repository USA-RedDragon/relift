//! Discovery of the ColecoJam BIOS relift ships, from its reset and the
//! frame interrupt, with a cartridge whose `55 AA` header skips the title
//! and one whose `AA 55` header shows it. The counts cover every BIOS
//! address ares executes for the same images in 900 frames (151 and 422;
//! the title path has one instruction more that ares never reached).

use relift_sms_analyze::{CodeSrc, Config, analyze_with_bios};
use relift_sms_formats::MapperKind;
use relift_sms_formats::bios::COLECOJAM;

/// A cartridge that only waits for interrupts: the header's start at 0x8040
/// and an NMI hook at 0x8021 that returns.
fn cart(title: bool) -> Vec<u8> {
    let mut rom = vec![0u8; 0x8000];
    let head: [u8; 2] = if title { [0xAA, 0x55] } else { [0x55, 0xAA] };
    rom[..2].copy_from_slice(&head);
    rom[0x0A..0x0C].copy_from_slice(&[0x40, 0x80]);
    rom[0x21..0x23].copy_from_slice(&[0xED, 0x45]);
    rom[0x40..0x43].copy_from_slice(&[0x76, 0x18, 0xFD]);
    rom
}

#[test]
fn the_shipped_bios_is_discovered_with_no_open_transfers() {
    for (title, want) in [(false, 151), (true, 423)] {
        let rep = analyze_with_bios(
            &cart(title),
            COLECOJAM.bytes,
            Config::colecovision(MapperKind::None),
        );
        let bios = rep
            .instructions
            .keys()
            .filter(|l| l.src == CodeSrc::Bios)
            .count();
        let open: Vec<_> = rep
            .unresolved
            .iter()
            .filter(|(l, _)| l.src == CodeSrc::Bios)
            .collect();
        assert_eq!(bios, want, "BIOS instructions, title {title}");
        assert!(open.is_empty(), "{open:?}");
    }
}
