//! The 2600 cartridge reader against synthetic images.

use relift_a2600_formats::synth::{bit, blank, lda, sta, sta_zp};
use relift_a2600_formats::{Cartridge, Error, Scheme, Source};

fn code(parts: &[&[u8]]) -> Vec<u8> {
    parts.iter().flat_map(|p| p.iter().copied()).collect()
}

fn detect(rom: &[u8]) -> relift_a2600_formats::Decision {
    Cartridge::parse(rom, None).expect("a valid image").decision
}

#[test]
fn plain_sizes() {
    let d = detect(&blank(2048, &[]));
    assert_eq!((d.scheme, d.banks, d.ram_bytes), (Scheme::Rom2k, 1, 0));
    assert!(!d.ambiguous);
    let d = detect(&blank(4096, &[]));
    assert_eq!((d.scheme, d.banks), (Scheme::Rom4k, 1));
}

#[test]
fn hotspot_schemes_by_size() {
    for (len, spot, scheme, banks) in [
        (8192, 0x1FF8u16, Scheme::F8, 2),
        (16384, 0x1FF6, Scheme::F6, 4),
        (32768, 0x1FF4, Scheme::F4, 8),
    ] {
        let c = code(&[&lda(spot), &lda(spot + 1), &bit(spot)]);
        let d = detect(&blank(len, &[(0, &c)]));
        assert_eq!(d.scheme, scheme, "{len}");
        assert_eq!(d.banks, banks);
        assert!(!d.superchip);
        assert!(!d.ambiguous, "{:?}", d.reasons);
    }
}

#[test]
fn hotspots_with_the_high_address_bits_set() {
    let c = code(&[&lda(0xFFF8), &lda(0xFFF9)]);
    assert_eq!(detect(&blank(8192, &[(0, &c)])).scheme, Scheme::F8);
}

#[test]
fn superchip_from_the_write_port() {
    let c = code(&[&lda(0x1FF8), &lda(0x1FF9), &sta(0x1000)]);
    let d = detect(&blank(8192, &[(0, &c)]));
    assert_eq!(d.scheme, Scheme::F8);
    assert!(d.superchip);
    assert_eq!(d.ram_bytes, 128);
    assert!(d.reasons.iter().any(|r| r.contains("Superchip")));
}

#[test]
fn no_evidence_is_ambiguous_for_8k() {
    let d = detect(&blank(8192, &[]));
    assert_eq!(d.scheme, Scheme::F8);
    assert!(d.ambiguous);
    assert!(d.alternatives.contains(&Scheme::Fe));
    assert!(d.reasons.iter().any(|r| r.contains("several schemes")));
}

#[test]
fn fa_has_ram() {
    let c = code(&[&lda(0x1FF8), &lda(0x1FFA)]);
    let d = detect(&blank(12288, &[(0, &c)]));
    assert_eq!((d.scheme, d.banks, d.ram_bytes), (Scheme::Fa, 3, 256));
}

#[test]
fn e0_and_e7() {
    let c = code(&[&lda(0x1FE0), &lda(0x1FE1), &lda(0x1FE2)]);
    assert_eq!(detect(&blank(8192, &[(0, &c)])).scheme, Scheme::E0);
    let d = detect(&blank(16384, &[(0, &c)]));
    assert_eq!(d.scheme, Scheme::E7);
    assert_eq!(d.ram_bytes, 2048);
}

#[test]
fn fe_from_jumps_into_both_pages() {
    let c = code(&[&[0x20, 0x00, 0xD0], &[0x20, 0x00, 0xF0]]);
    let d = detect(&blank(8192, &[(0, &c)]));
    assert_eq!(d.scheme, Scheme::Fe);
}

#[test]
fn three_f_and_three_e() {
    let f = code(&[&[0xA9, 0x01], &sta_zp(0x3F)]);
    let d = detect(&blank(8192, &[(0, &f)]));
    assert_eq!((d.scheme, d.banks), (Scheme::ThreeF, 4));
    let d = detect(&blank(6144, &[(0, &f)]));
    assert_eq!((d.scheme, d.banks), (Scheme::ThreeF, 3));
    let e = f.clone();
    let e = code(&[&e, &sta_zp(0x3E)]);
    let d = detect(&blank(8192, &[(0, &e)]));
    assert_eq!(d.scheme, Scheme::ThreeE);
    assert_eq!(d.ram_bytes, 32 * 1024);
}

#[test]
fn f0_ua_0840_cv_dpc() {
    let c = code(&[&lda(0x1FF0), &lda(0x1FF0)]);
    assert_eq!(detect(&blank(65536, &[(0, &c)])).scheme, Scheme::F0);
    let c = code(&[&lda(0x0220), &sta(0x0240)]);
    assert_eq!(detect(&blank(8192, &[(0, &c)])).scheme, Scheme::Ua);
    let c = code(&[&lda(0x0800), &lda(0x0840)]);
    assert_eq!(detect(&blank(8192, &[(0, &c)])).scheme, Scheme::Mb0840);
    let c = code(&[&sta(0x1000), &sta(0x1001)]);
    let d = detect(&blank(2048, &[(0, &c)]));
    assert_eq!((d.scheme, d.ram_bytes), (Scheme::Cv, 1024));
    let c = code(&[&lda(0x1000), &lda(0x1008)]);
    let d = detect(&blank(10240, &[(0, &c)]));
    assert_eq!(d.scheme, Scheme::Dpc);
    assert!(d.scheme.detect_only());
}

#[test]
fn x07_and_superbanking() {
    let c = code(&[&lda(0x080D), &lda(0x084D)]);
    assert_eq!(detect(&blank(65536, &[(0, &c)])).scheme, Scheme::X07);
    let c = code(&[&lda(0x0801), &lda(0x0802)]);
    let d = detect(&blank(131_072, &[(0, &c)]));
    assert_eq!((d.scheme, d.banks), (Scheme::Sb, 32));
}

#[test]
fn override_wins_and_checks_size() {
    let rom = blank(8192, &[]);
    let d = Cartridge::parse(&rom, Some("fe"))
        .expect("fe takes 8 KiB")
        .decision;
    assert_eq!((d.scheme, d.source), (Scheme::Fe, Source::Override));
    assert!(!d.ambiguous);
    let d = Cartridge::parse(&rom, Some("F8SC")).expect("f8sc").decision;
    assert!(d.superchip);
    assert_eq!(d.ram_bytes, 128);
    assert_eq!(
        Cartridge::parse(&rom, Some("f6")).unwrap_err(),
        Error::SizeMismatch {
            scheme: Scheme::F6,
            len: 8192
        }
    );
    assert!(matches!(
        Cartridge::parse(&rom, Some("zz")),
        Err(Error::UnknownScheme(_))
    ));
}

#[test]
fn errors() {
    assert_eq!(Cartridge::parse(&[], None).unwrap_err(), Error::Empty);
    assert_eq!(
        Cartridge::parse(&blank(3000, &[]), None).unwrap_err(),
        Error::UnknownSize(3000)
    );
    assert!(matches!(
        Cartridge::parse(&vec![0; (1 << 20) + 1], None),
        Err(Error::TooLarge(_))
    ));
}

#[test]
fn every_scheme_name_round_trips() {
    for s in Scheme::ALL {
        assert_eq!(Scheme::parse(s.name()).expect("a name").scheme, s);
    }
}
