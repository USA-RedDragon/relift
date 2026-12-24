//! The vendored default BIOS images: sizes, notices and the per-console
//! defaults. Their SHA-256 pins are checked in `relift` (`sms::tests`).

use relift_sms_formats::System;
use relift_sms_formats::bios::{self, CBIOS_MSX1, COLECOJAM, Image};

#[test]
fn vendored_images_match_their_pins() {
    for (image, sha256, len) in [
        (
            &COLECOJAM,
            "0124841d4b50e7b2262dd2c077a79dfbf77dd1212ae3b49a587bffa1d83d9df4",
            0x2000,
        ),
        (
            &CBIOS_MSX1,
            "921d35edf143f1fde8e53570f92f85e05854610d6a5ea76cce881f2f9040cd9c",
            0x8000,
        ),
    ] {
        assert_eq!(image.sha256, sha256, "{}", image.name);
        assert_eq!(image.bytes.len(), len, "{}", image.name);
    }
}

#[test]
fn notices_name_their_images() {
    for image in [&COLECOJAM, &CBIOS_MSX1] {
        let notice = std::str::from_utf8(image.notice).expect("a UTF-8 notice");
        assert!(notice.contains(image.sha256), "{}", image.name);
        assert!(!image.license_text.is_empty(), "{}", image.name);
    }
}

#[test]
fn defaults_are_per_console() {
    let by = |s| bios::default_image(s).map(|i: &Image| i.name);
    assert_eq!(by(System::Coleco), Some(COLECOJAM.name));
    assert_eq!(by(System::Msx1), Some(CBIOS_MSX1.name));
    for s in [System::Sms, System::Gg, System::Sg1000] {
        assert_eq!(by(s), None);
    }
}

#[test]
fn colecojam_starts_at_reset_and_cbios_is_an_msx_main_rom() {
    assert_eq!(COLECOJAM.bytes[0], 0x31);
    assert_eq!(CBIOS_MSX1.bytes[0], 0xF3);
}
