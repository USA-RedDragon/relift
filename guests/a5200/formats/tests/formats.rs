//! The 5200 cartridge reader against synthetic images.

use relift_a5200_formats::synth::{blank, jmp, jsr, pattern};
use relift_a5200_formats::{Cartridge, Chips, Error, Kind, Source, check_bios};

fn parse(rom: &[u8]) -> Cartridge {
    Cartridge::parse(rom, None).expect("a valid image")
}

#[test]
fn sizes() {
    for (len, kind, addr, mirrors, banks) in [
        (4096, Kind::Rom4k, 0xB000, 4, 1),
        (8192, Kind::Rom8k, 0xA000, 4, 1),
        (32768, Kind::Rom32k, 0x4000, 1, 1),
        (40960, Kind::Bank40k, 0x4000, 1, 4),
    ] {
        let l = parse(&blank(len, &[])).layout;
        assert_eq!(
            (l.kind, l.load_addr, l.mirrors, l.banks),
            (kind, addr, mirrors, banks)
        );
        assert_eq!(l.source, Source::Size);
    }
}

#[test]
fn forty_k_has_hotspots() {
    let l = parse(&blank(40960, &[])).layout;
    assert_eq!(l.hotspots, vec![(0x4FF6, 0x4FF9), (0x5FF6, 0x5FF9)]);
}

#[test]
fn sixteen_k_two_chip_from_low_jumps() {
    let mut code = jsr(0x4100).to_vec();
    code.extend(jmp(0x6200));
    let l = parse(&pattern(16384, &[(0, &code)])).layout;
    assert_eq!(l.chips, Some(Chips::Two));
    assert_eq!((l.load_addr, l.mirrors), (0x4000, 2));
    assert_eq!(l.source, Source::Evidence);
    assert!(!l.ambiguous);
}

#[test]
fn sixteen_k_one_chip_from_high_jumps() {
    let mut code = jsr(0x8100).to_vec();
    code.extend(jmp(0xA200));
    let l = parse(&pattern(16384, &[(0, &code)])).layout;
    assert_eq!(l.chips, Some(Chips::One));
    assert_eq!(l.load_addr, 0x8000);
    assert!(!l.ambiguous);
}

#[test]
fn sixteen_k_without_evidence_is_ambiguous() {
    let l = parse(&blank(16384, &[])).layout;
    assert!(l.ambiguous);
    assert_eq!(l.chips, Some(Chips::One));
    assert!(l.reasons.iter().any(|r| r.contains("identical")));
}

#[test]
fn override_and_errors() {
    let rom = blank(16384, &[]);
    let l = Cartridge::parse(&rom, Some("two-chip"))
        .expect("fits")
        .layout;
    assert_eq!(
        (l.chips, l.source, l.ambiguous),
        (Some(Chips::Two), Source::Override, false)
    );
    assert_eq!(
        Cartridge::parse(&rom, Some("32k")),
        Err(Error::SizeMismatch {
            layout: "32k".into(),
            len: 16384
        })
    );
    assert_eq!(
        Cartridge::parse(&rom, Some("zz")),
        Err(Error::UnknownLayout("zz".into()))
    );
    assert_eq!(Cartridge::parse(&[], None), Err(Error::Empty));
    assert_eq!(
        Cartridge::parse(&blank(5000, &[]), None),
        Err(Error::UnknownSize(5000))
    );
}

#[test]
fn reset_vector_and_bios() {
    let c = parse(&blank(8192, &[(8190, &[0x34, 0xA2])]));
    assert_eq!(c.reset, 0xA234);
    assert_eq!(check_bios(&blank(2048, &[])), Ok(()));
    assert_eq!(check_bios(&blank(1024, &[])), Err(Error::BadBios(1024)));
    assert_eq!(check_bios(&[]), Err(Error::Empty));
}
