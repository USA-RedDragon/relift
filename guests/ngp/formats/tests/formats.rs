//! The cartridge reader against synthetic images.

use relift_ngp_formats::header::Layout;
use relift_ngp_formats::synth::{self, Spec};
use relift_ngp_formats::{Error, Header, License, System};

#[test]
fn color_header_decodes() {
    let rom = synth::rom(&Spec::default());
    let h = Header::parse(&rom).expect("a valid image");
    assert_eq!(h.license, License::Copyright);
    assert_eq!(h.startup, 0x0020_0040);
    assert_eq!(h.software_id, 0x1234);
    assert_eq!(h.version, 1);
    assert_eq!(h.system, System::Color);
    assert_eq!(h.title, "SYNTH TEST");
    assert_eq!(h.layout.mbit, 4);
}

#[test]
fn licensed_and_mono() {
    let rom = synth::rom(&Spec {
        licensed: true,
        system_flag: 0,
        ..Spec::default()
    });
    let h = Header::parse(&rom).expect("a valid image");
    assert_eq!(h.license, License::Licensed);
    assert_eq!(h.system, System::Mono);
    let rom = synth::rom(&Spec {
        system_flag: 0x42,
        ..Spec::default()
    });
    assert_eq!(
        Header::parse(&rom).expect("valid").system,
        System::Other(0x42)
    );
}

#[test]
fn flash_sizes_and_chip_split() {
    let mib = 1024 * 1024;
    for (len, mbit, c0, c1) in [
        (mib / 2, 4, mib / 2, 0),
        (mib, 8, mib, 0),
        (2 * mib, 16, 2 * mib, 0),
        (4 * mib, 32, 2 * mib, 2 * mib),
    ] {
        let l = Layout::of(len).expect("a flash size");
        assert_eq!((l.mbit, l.chip0, l.chip1), (mbit, c0, c1));
    }
}

#[test]
fn bad_sizes_are_refused() {
    for len in [
        1024 * 1024 + 512,
        3 * 1024 * 1024,
        8 * 1024 * 1024,
        256 * 1024,
    ] {
        let rom = synth::rom(&Spec {
            len,
            ..Spec::default()
        });
        assert_eq!(Header::parse(&rom), Err(Error::BadSize(len)));
    }
}

#[test]
fn bad_license_and_short_images_are_refused() {
    let rom = synth::rom(&Spec {
        no_license: true,
        ..Spec::default()
    });
    assert_eq!(Header::parse(&rom), Err(Error::BadLicense));
    assert_eq!(Header::parse(&[0; 10]), Err(Error::TooShort(10)));
}

#[test]
fn title_is_sanitised() {
    let mut rom = synth::rom(&Spec::default());
    rom[0x24..0x30].copy_from_slice(b"AB\x01CD\xFFEF\0\0\0\0");
    assert_eq!(Header::parse(&rom).expect("valid").title, "AB CD EF");
}
